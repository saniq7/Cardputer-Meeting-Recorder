#include "recorder/meetings/meeting_catalog.h"

#include <FS.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <string>

#include "recorder/hardware/storage_service.h"
#include "recorder/media/session_format.h"
#include "recorder/media/wav_format.h"
#include "recorder/meetings/meeting_catalog_core.h"
#include "recorder/meetings/meeting_metadata.h"

namespace cardputer_recorder {
namespace {

bool endsWith(const std::string& value, const char* suffix)
{
    const std::size_t suffixSize = std::strlen(suffix);
    return value.size() >= suffixSize &&
           value.compare(value.size() - suffixSize, suffixSize, suffix) == 0;
}

std::size_t textLimit(const std::string& filename)
{
    if (endsWith(filename, ".SYNC")) return kMeetingSyncMaxBytes;
    if (endsWith(filename, ".META") || endsWith(filename, ".MTMP") ||
        endsWith(filename, ".MBAK")) return kMeetingMetadataMaxBytes;
    if (endsWith(filename, ".ACK")) return 96;
    if (endsWith(filename, ".OPEN") || endsWith(filename, ".DONE") ||
        endsWith(filename, ".STT") || endsWith(filename, ".HOLD") ||
        endsWith(filename, ".RDEL") || endsWith(filename, ".RGONE")) return 16;
    if (endsWith(filename, ".REMOTE")) return 96;
    return 0;
}

}  // namespace

bool MeetingCatalog::refresh(StorageService& storage)
{
    error_.clear();
    if (!storage.isMounted()) {
        error_ = "SD unavailable";
        return false;
    }
    File directory = storage.open("/", FILE_READ);
    if (!directory || !directory.isDirectory()) {
        if (directory) directory.close();
        error_ = "Could not read SD directory";
        return false;
    }

    // Release the previous snapshot before building the next bounded index;
    // retaining both graphs is too expensive on the ESP32-S3 heap.
    std::vector<MeetingEntry>().swap(entries_);
    MeetingCatalogIndex index;
    for (File file = directory.openNextFile(); file;
         file = directory.openNextFile()) {
        if (file.isDirectory()) {
            file.close();
            continue;
        }
        const std::string filename = file.name();
        const std::uint64_t fileSize = file.size();
        if (isMeetingAudioFilename(filename)) {
            std::array<std::uint8_t, kPcmWavHeaderSize> header{};
            const std::size_t count = file.read(header.data(), header.size());
            index.observeAudio(filename, fileSize, header.data(), count);
        } else {
            const std::size_t limit = textLimit(filename);
            if (limit > 0 && fileSize <= limit) {
                std::string text(static_cast<std::size_t>(fileSize), '\0');
                const std::size_t count = text.empty()
                                              ? 0
                                              : file.read(
                                                    reinterpret_cast<std::uint8_t*>(
                                                        &text[0]),
                                                    text.size());
                index.observeText(filename, text.c_str(), count,
                                  count == fileSize);
            } else if (limit > 0) {
                index.observeText(filename, nullptr, 0, false);
            }
        }
        file.close();
    }
    directory.close();
    entries_ = index.finish();
    truncated_ = index.truncated();
    omittedFiles_ = index.omittedFiles();
    return true;
}

bool MeetingCatalog::rename(StorageService& storage, const std::string& id,
                            const std::string& title)
{
    error_.clear();
    if (!isSessionId(id.c_str())) {
        error_ = "Legacy recordings cannot be renamed";
        return false;
    }
    if (!isValidMeetingTitle(title)) {
        error_ = "Title must be 1-48 characters without controls or paths";
        return false;
    }
    auto entry = std::find_if(entries_.begin(), entries_.end(),
                              [&id](const MeetingEntry& candidate) {
                                  return candidate.sessionId == id &&
                                         !candidate.legacy;
                              });
    if (entry == entries_.end()) {
        error_ = "Meeting not found";
        return false;
    }
    MeetingMetadata metadata;
    metadata.sequence = entry->sequence != 0
                            ? entry->sequence
                            : reserveMeetingSequence();
    if (metadata.sequence == 0) {
        error_ = "Could not reserve meeting sequence";
        return false;
    }
    metadata.startedEpoch = entry->startedEpoch;
    metadata.title = title;
    if (!saveMeetingMetadata(storage, id.c_str(), metadata)) {
        error_ = "Could not save meeting title";
        return false;
    }
    entry->title = title;
    entry->sequence = metadata.sequence;
    return true;
}

}  // namespace cardputer_recorder
