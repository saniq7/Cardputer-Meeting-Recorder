#include "recorder/media/recording_session.h"

#include <algorithm>
#include <esp_system.h>
#include <unistd.h>
#include <vector>

#include "recorder/media/session_recovery.h"
#include "recorder/meetings/meeting_metadata.h"

namespace cardputer_recorder {
namespace {

constexpr std::uint32_t kCheckpointBytes = 16000U * 2U * 5U;

bool validFinalizedFile(StorageService& storage, const char* path)
{
    File file = storage.open(path, FILE_READ);
    if (!file) return false;
    const std::uint32_t size = file.size();
    std::uint8_t header[kPcmWavHeaderSize];
    const std::size_t count = file.read(header, sizeof(header));
    file.close();
    WavInfo info;
    return count == sizeof(header) &&
           parsePcmWavHeader(header, sizeof(header), size, info) == WavError::kNone &&
           info.spec.sampleRate == 16000 && info.spec.channels == 1 &&
           info.spec.bitsPerSample == 16 && info.dataSize > 0 &&
           info.dataSize <= kSessionSegmentBytes && (info.dataSize & 1U) == 0 &&
           size == kPcmWavHeaderSize + info.dataSize &&
           // Streaming sentinel headers have not yet been committed.
           !(header[40] == 0xFF && header[41] == 0xFF &&
             header[42] == 0xFF && header[43] == 0xFF);
}

bool markCompleted(StorageService& storage, const char* id, bool recovered)
{
    char done[kSessionPathCapacity], open[kSessionPathCapacity];
    makeSessionMarkerPath(id, true, done, sizeof(done));
    makeSessionMarkerPath(id, false, open, sizeof(open));
    if (!storage.exists(done)) {
        const String temporary = String("/H") + id + ".CLOSE";
        if (!storage.writeDurableText(temporary.c_str(),
                                       recovered ? "recovered\n" : "normal\n") ||
            !storage.rename(temporary.c_str(), done)) return false;
    }
    // DONE is durable before OPEN is removed, so a reset between these
    // operations can only repeat cleanup, never change a session identity.
    if (storage.exists(open)) storage.remove(open);
    return true;
}

bool recoverPart(StorageService& storage, const char* path,
                 const ManagedSessionFile& name, bool& recoveredAudio)
{
    recoveredAudio = false;
    const int descriptor = storage.openUpdateDescriptor(path);
    if (descriptor < 0) return false;
    const SessionRepairResult repair = repairSessionDescriptor(descriptor);
    if (::close(descriptor) != 0) return false;
    if (repair == SessionRepairResult::kEmpty) return storage.remove(path);
    if (repair != SessionRepairResult::kRecovered ||
        !validFinalizedFile(storage, path)) return false;
    char finalPath[kSessionPathCapacity];
    makeSessionSegmentPath(name.sessionId, name.segmentNumber, false,
                            finalPath, sizeof(finalPath));
    if (storage.exists(finalPath) || !storage.rename(path, finalPath)) return false;
    recoveredAudio = true;
    return true;
}

bool sessionIdExists(StorageService& storage, const char* id)
{
    File directory = storage.open("/", FILE_READ);
    if (!directory || !directory.isDirectory()) return true;
    File entry = directory.openNextFile();
    bool found = false;
    while (entry) {
        ManagedSessionFile name;
        if (parseManagedSessionFile(entry.name(), name) &&
            std::strcmp(name.sessionId, id) == 0) found = true;
        entry.close();
        if (found) break;
        entry = directory.openNextFile();
    }
    directory.close();
    return found;
}

}  // namespace

bool RecordingSession::begin(StorageService& storage)
{
    storage_ = &storage;
    writer_.abort();
    activePath_[0] = '\0';
    completedBytes_ = 0;
    activeBytes_ = 0;
    segmentNumber_ = 1;
    error_ = "Session creation failed.";
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        std::snprintf(sessionId_, sizeof(sessionId_), "%08lX%08lX",
            static_cast<unsigned long>(esp_random()),
            static_cast<unsigned long>(esp_random()));
        if (sessionIdExists(storage, sessionId_)) continue;
        char marker[kSessionPathCapacity];
        makeSessionMarkerPath(sessionId_, false, marker, sizeof(marker));
        if (!storage.writeDurableText(marker, "recording\n", true)) return false;
        if (!openSegment()) return false;
        // Metadata enriches the catalog but never controls audio retention.
        // OPEN/PART remain sufficient for recovery if NVS or metadata I/O fails.
        createRecordingMetadata(storage, sessionId_);
        return true;
    }
    return false;
}

bool RecordingSession::openSegment()
{
    activeBytes_ = 0;
    if (!makeSessionSegmentPath(sessionId_, segmentNumber_, true,
                                 activePath_, sizeof(activePath_))) {
        error_ = "Segment number exhausted.";
        return false;
    }
    const int descriptor = storage_->openWriteDescriptor(activePath_, true);
    if (descriptor < 0 || !writer_.beginStreaming(descriptor, {16000, 1, 16}) ||
        !writer_.checkpoint()) {
        writer_.abort();
        error_ = "Could not open or sync segment.";
        return false;
    }
    checkpointBytes_ = 0;
    return true;
}

bool RecordingSession::finalizeSegment()
{
    if (!writer_.isOpen()) return activePath_[0] == '\0';
    if (writer_.dataSize() == 0) {
        writer_.abort();
        if (!storage_->remove(activePath_)) return false;
        activePath_[0] = '\0';
        activeBytes_ = 0;
        return true;
    }
    if (!writer_.closeData() || !validFinalizedFile(*storage_, activePath_)) {
        activeBytes_ = writer_.dataSize();
        error_ = "Partial recording retained for recovery.";
        return false;
    }
    char finalPath[kSessionPathCapacity];
    makeSessionSegmentPath(sessionId_, segmentNumber_, false,
                            finalPath, sizeof(finalPath));
    if (storage_->exists(finalPath) || !storage_->rename(activePath_, finalPath)) {
        error_ = "Segment rename failed; PART retained.";
        return false;
    }
    completedBytes_ += writer_.dataSize();
    activeBytes_ = 0;
    activePath_[0] = '\0';
    ++segmentNumber_;
    return true;
}

bool RecordingSession::writeSamples(const std::int16_t* samples, std::size_t count)
{
    if (storage_ == nullptr || samples == nullptr) return false;
    while (count > 0) {
        if (!writer_.isOpen() && !openSegment()) return false;
        const std::size_t take = sessionWriteSampleCount(writer_.dataSize() / 2, count);
        const bool written = take != 0 && writer_.writeSamples(samples, take);
        activeBytes_ = writer_.dataSize();
        if (!written) {
            error_ = "SD write failed; partial recording retained.";
            return false;
        }
        samples += take;
        count -= take;
        if (writer_.dataSize() == kSessionSegmentBytes) {
            if (!finalizeSegment()) return false;
        } else if (writer_.dataSize() - checkpointBytes_ >= kCheckpointBytes) {
            if (!writer_.checkpoint()) {
                error_ = "SD checkpoint failed; partial recording retained.";
                return false;
            }
            checkpointBytes_ = writer_.dataSize();
        }
    }
    return true;
}

bool RecordingSession::finish(bool recovered)
{
    if (storage_ == nullptr) return false;
    if (!finalizeSegment()) return false;
    if (completedBytes_ == 0) {
        char marker[kSessionPathCapacity];
        makeSessionMarkerPath(sessionId_, false, marker, sizeof(marker));
        storage_->remove(marker);
        error_ = "No audio captured.";
        return false;
    }
    if (!markCompleted(*storage_, sessionId_, recovered)) {
        error_ = "Audio saved; completion marker needs recovery.";
        return false;
    }
    error_ = "";
    return true;
}

std::uint64_t RecordingSession::dataSize() const
{
    return completedBytes_ + activeBytes_;
}

SessionRecoveryResult RecordingSession::recover(StorageService& storage)
{
    SessionRecoveryResult result;
    std::vector<String> sessions;
    File directory = storage.open("/", FILE_READ);
    if (!directory || !directory.isDirectory()) {
        result.unresolvedFiles = 1;
        return result;
    }
    for (File entry = directory.openNextFile(); entry; entry = directory.openNextFile()) {
        ManagedSessionFile name;
        if (!entry.isDirectory() && parseManagedSessionFile(entry.name(), name) &&
            (name.kind == SessionFileKind::kOpen || name.kind == SessionFileKind::kPart) &&
            std::find(sessions.begin(), sessions.end(), String(name.sessionId)) == sessions.end()) {
            sessions.emplace_back(name.sessionId);
        }
        entry.close();
    }
    directory.close();
    for (const String& id : sessions) {
        std::vector<String> parts;
        bool hasAudio = false;
        directory = storage.open("/", FILE_READ);
        if (!directory || !directory.isDirectory()) {
            ++result.unresolvedFiles;
            continue;
        }
        for (File entry = directory.openNextFile(); entry; entry = directory.openNextFile()) {
            ManagedSessionFile name;
            if (!entry.isDirectory() && parseManagedSessionFile(entry.name(), name) &&
                id == name.sessionId) {
                if (name.kind == SessionFileKind::kPart) {
                    char path[kSessionPathCapacity];
                    makeSessionSegmentPath(id.c_str(), name.segmentNumber, true, path, sizeof(path));
                    parts.emplace_back(path);
                } else if (name.kind == SessionFileKind::kWav) {
                    hasAudio = true;
                }
            }
            entry.close();
        }
        directory.close();
        bool complete = true;
        for (const String& path : parts) {
            ManagedSessionFile name;
            parseManagedSessionFile(path.c_str(), name);
            bool audio = false;
            if (!recoverPart(storage, path.c_str(), name, audio)) {
                complete = false;
                ++result.unresolvedFiles;
            } else if (audio) {
                ++result.recoveredSegments;
                hasAudio = true;
            }
        }
        if (complete) {
            if (hasAudio) {
                if (!markCompleted(storage, id.c_str(), true)) ++result.unresolvedFiles;
            } else {
                char marker[kSessionPathCapacity];
                makeSessionMarkerPath(id.c_str(), false, marker, sizeof(marker));
                if (storage.exists(marker) && !storage.remove(marker)) ++result.unresolvedFiles;
            }
        }
    }
    return result;
}

}  // namespace cardputer_recorder
