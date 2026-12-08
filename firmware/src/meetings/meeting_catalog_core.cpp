#include "recorder/meetings/meeting_catalog_core.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <utility>

#include "recorder/media/session_format.h"
#include "recorder/media/wav_format.h"
#include "recorder/network/remote_index.h"

namespace cardputer_recorder {
namespace {

constexpr std::uint64_t kEarliestValidEpoch = 1704067200ULL;
constexpr std::uint64_t kLatestValidEpoch = 4102444800ULL;

std::string basenameOf(const std::string& filename)
{
    return !filename.empty() && filename[0] == '/'
               ? filename.substr(1)
               : filename;
}

std::string pathOf(const std::string& filename)
{
    return !filename.empty() && filename[0] == '/'
               ? filename
               : "/" + filename;
}

bool isUpperHex(char character)
{
    return (character >= '0' && character <= '9') ||
           (character >= 'A' && character <= 'F');
}

bool isLowerHex(char character)
{
    return (character >= '0' && character <= '9') ||
           (character >= 'a' && character <= 'f');
}

bool parseUnsigned(const std::string& text, std::uint64_t& value)
{
    if (text.empty()) return false;
    value = 0;
    for (char character : text) {
        if (character < '0' || character > '9') return false;
        const std::uint64_t digit = static_cast<unsigned>(character - '0');
        if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
    }
    return true;
}

bool decodeCodepoint(const std::string& text, std::size_t& offset,
                     std::uint32_t& codepoint)
{
    const auto first = static_cast<unsigned char>(text[offset]);
    std::size_t count = 0;
    if (first <= 0x7f) {
        count = 1;
        codepoint = first;
    } else if (first >= 0xc2 && first <= 0xdf) {
        count = 2;
        codepoint = first & 0x1f;
    } else if (first >= 0xe0 && first <= 0xef) {
        count = 3;
        codepoint = first & 0x0f;
    } else if (first >= 0xf0 && first <= 0xf4) {
        count = 4;
        codepoint = first & 0x07;
    } else {
        return false;
    }
    if (offset + count > text.size()) return false;
    for (std::size_t index = 1; index < count; ++index) {
        const auto continuation =
            static_cast<unsigned char>(text[offset + index]);
        if ((continuation & 0xc0) != 0x80) return false;
        codepoint = (codepoint << 6) | (continuation & 0x3f);
    }
    if ((count == 3 && codepoint < 0x800) ||
        (count == 4 && codepoint < 0x10000) ||
        codepoint > 0x10ffff ||
        (codepoint >= 0xd800 && codepoint <= 0xdfff)) {
        return false;
    }
    offset += count;
    return true;
}

enum class TextKind {
    kUnknown,
    kOpen,
    kDone,
    kAck,
    kSync,
    kStt,
    kMetaBackup,
    kMetaTemporary,
    kMeta,
    kHold,
    kRemoteDelete,
    kRemoteGone,
    kRemote,
};

struct TextName {
    std::string sessionId;
    std::uint32_t segmentNumber = 0;
    TextKind kind = TextKind::kUnknown;
};

bool parseManagedPrefix(const std::string& name, std::string& sessionId)
{
    if (name.size() < 17 || name[0] != 'H') return false;
    for (std::size_t index = 1; index < 17; ++index) {
        if (!isUpperHex(name[index])) return false;
    }
    sessionId = name.substr(1, 16);
    return true;
}

bool parseTextName(const std::string& filename, TextName& output)
{
    const std::string name = basenameOf(filename);
    TextName parsed;
    if (!parseManagedPrefix(name, parsed.sessionId)) return false;
    if (name.size() == 22 && name.compare(17, 5, ".OPEN") == 0) {
        parsed.kind = TextKind::kOpen;
    } else if (name.size() == 22 && name.compare(17, 5, ".DONE") == 0) {
        parsed.kind = TextKind::kDone;
    } else if (name.size() == 22 && name.compare(17, 5, ".SYNC") == 0) {
        parsed.kind = TextKind::kSync;
    } else if (name.size() == 22 && name.compare(17, 5, ".META") == 0) {
        parsed.kind = TextKind::kMeta;
    } else if (name.size() == 22 && name.compare(17, 5, ".MBAK") == 0) {
        parsed.kind = TextKind::kMetaBackup;
    } else if (name.size() == 22 && name.compare(17, 5, ".MTMP") == 0) {
        parsed.kind = TextKind::kMetaTemporary;
    } else if (name.size() == 21 && name.compare(17, 4, ".STT") == 0) {
        parsed.kind = TextKind::kStt;
    } else if (name.size() == 22 && name.compare(17, 5, ".HOLD") == 0) {
        parsed.kind = TextKind::kHold;
    } else if (name.size() == 22 && name.compare(17, 5, ".RDEL") == 0) {
        parsed.kind = TextKind::kRemoteDelete;
    } else if (name.size() == 23 && name.compare(17, 6, ".RGONE") == 0) {
        parsed.kind = TextKind::kRemoteGone;
    } else if (name.size() == 24 && name.compare(17, 7, ".REMOTE") == 0) {
        parsed.kind = TextKind::kRemote;
    } else if (name.size() == 27 && name[17] == '_' &&
               name.compare(23, 4, ".ACK") == 0) {
        for (std::size_t index = 18; index < 23; ++index) {
            if (name[index] < '0' || name[index] > '9') return false;
            parsed.segmentNumber = parsed.segmentNumber * 10 +
                                   static_cast<unsigned>(name[index] - '0');
        }
        if (parsed.segmentNumber == 0) return false;
        parsed.kind = TextKind::kAck;
    } else {
        return false;
    }
    output = parsed;
    return true;
}

bool parseLegacyName(const std::string& filename, std::string& id)
{
    const std::string name = basenameOf(filename);
    if (name.size() != 11 || name.compare(0, 3, "REC") != 0 ||
        name[7] != '.' || (name[8] != 'W' && name[8] != 'w') ||
        (name[9] != 'A' && name[9] != 'a') ||
        (name[10] != 'V' && name[10] != 'v')) return false;
    for (std::size_t index = 3; index < 7; ++index) {
        if (name[index] < '0' || name[index] > '9') return false;
    }
    id = name;
    return true;
}

struct AckState {
    std::uint32_t segment = 0;
    std::uint64_t fileBytes = 0;
};

bool parseAck(const char* text, std::size_t size, AckState& ack)
{
    if (text == nullptr || size < 67 || size > 96 || text[size - 1] != '\n') {
        return false;
    }
    for (std::size_t index = 0; index < 64; ++index) {
        if (!isLowerHex(text[index])) return false;
    }
    if (text[64] != ' ') return false;
    std::uint64_t bytes = 0;
    const std::string number(text + 65, size - 66);
    if (!parseUnsigned(number, bytes) || bytes == 0) return false;
    ack.fileBytes = bytes;
    return true;
}

struct ManifestSegment {
    std::uint32_t number = 0;
    std::uint64_t fileBytes = 0;
};

struct Manifest {
    std::vector<ManifestSegment> segments;
    bool recovered = false;
};

class ManifestParser {
public:
    ManifestParser(const char* text, std::size_t size)
        : text_(text), size_(size) {}

    bool parse(Manifest& manifest)
    {
        if (!take("{\"segments\":[")) return false;
        std::uint32_t expected = 1;
        do {
            ManifestSegment segment;
            if (!take("{\"id\":\"") || offset_ + 5 > size_) {
                return false;
            }
            for (unsigned index = 0; index < 5; ++index) {
                const char character = text_[offset_++];
                if (character < '0' || character > '9') return false;
                segment.number = segment.number * 10 +
                                 static_cast<unsigned>(character - '0');
            }
            if (segment.number != expected++ ||
                !take("\",\"sha256\":\"")) return false;
            for (unsigned index = 0; index < 64; ++index) {
                if (offset_ >= size_ ||
                    !isLowerHex(text_[offset_++])) return false;
            }
            if (!take("\",\"bytes\":")) return false;
            std::uint64_t bytes = 0;
            bool hasDigit = false;
            while (offset_ < size_ && text_[offset_] >= '0' &&
                   text_[offset_] <= '9') {
                hasDigit = true;
                const std::uint64_t digit =
                    static_cast<unsigned>(text_[offset_++] - '0');
                if (bytes >
                    (std::numeric_limits<std::uint64_t>::max() - digit) / 10) {
                    return false;
                }
                bytes = bytes * 10 + digit;
            }
            if (!hasDigit || bytes == 0 || !take("}")) return false;
            segment.fileBytes = bytes;
            manifest.segments.push_back(segment);
            if (manifest.segments.size() > kMeetingCatalogMaxSegmentsPerEntry) {
                return false;
            }
            if (peek(']')) break;
            if (!take(",")) return false;
        } while (true);
        if (!take("],\"recovered\":")) return false;
        if (take("true")) {
            manifest.recovered = true;
        } else if (take("false")) {
            manifest.recovered = false;
        } else {
            return false;
        }
        return take("}\n") && offset_ == size_ &&
               !manifest.segments.empty();
    }

private:
    bool take(const char* literal)
    {
        const std::size_t size = std::strlen(literal);
        if (offset_ + size > size_ ||
            std::memcmp(text_ + offset_, literal, size) != 0) return false;
        offset_ += size;
        return true;
    }

    bool peek(char character) const
    {
        return offset_ < size_ && text_[offset_] == character;
    }

    const char* text_;
    std::size_t size_;
    std::size_t offset_ = 0;
};

bool parseManifest(const char* text, std::size_t size, Manifest& manifest)
{
    if (text == nullptr || size < 40 || size > kMeetingSyncMaxBytes) {
        return false;
    }
    Manifest parsed;
    ManifestParser parser(text, size);
    if (!parser.parse(parsed)) return false;
    manifest = std::move(parsed);
    return true;
}

}  // namespace

bool isMeetingAudioFilename(const std::string& filename)
{
    const std::string basename = basenameOf(filename);
    ManagedSessionFile managed;
    if (parseManagedSessionFile(basename.c_str(), managed)) {
        return managed.kind == SessionFileKind::kWav ||
               managed.kind == SessionFileKind::kPart;
    }
    std::string legacy;
    return parseLegacyName(basename, legacy);
}

bool isLegacyMeetingAudioPath(const std::string& path, const std::string& sessionId)
{
    std::string id;
    return path.size() == 12 && path.front() == '/' &&
           parseLegacyName(path, id) && id == sessionId;
}

bool isValidMeetingTitle(const std::string& title)
{
    if (title.empty() || title.size() > kMeetingTitleMaxBytes ||
        title.front() == ' ' || title.back() == ' ') return false;
    std::size_t offset = 0;
    std::size_t codepoints = 0;
    while (offset < title.size()) {
        std::uint32_t codepoint = 0;
        if (!decodeCodepoint(title, offset, codepoint) ||
            ++codepoints > kMeetingTitleMaxCodepoints ||
            codepoint < 0x20 || codepoint == 0x7f ||
            (codepoint >= 0x80 && codepoint <= 0x9f) ||
            codepoint == '/' || codepoint == '\\') {
            return false;
        }
    }
    return true;
}

std::string encodeMeetingMetadata(const MeetingMetadata& metadata)
{
    if (metadata.sequence == 0 || !isValidMeetingTitle(metadata.title) ||
        (metadata.startedEpoch != 0 &&
         (metadata.startedEpoch < kEarliestValidEpoch ||
          metadata.startedEpoch > kLatestValidEpoch))) {
        return {};
    }
    std::string encoded = "version=1\nsequence=" +
                          std::to_string(metadata.sequence) + "\n";
    if (metadata.startedEpoch != 0) {
        encoded += "started_epoch=" + std::to_string(metadata.startedEpoch) +
                   "\n";
    }
    encoded += "title=" + metadata.title + "\n";
    return encoded.size() <= kMeetingMetadataMaxBytes ? encoded : std::string{};
}

bool parseMeetingMetadata(const std::string& text, MeetingMetadata& metadata)
{
    if (text.empty() || text.size() > kMeetingMetadataMaxBytes ||
        text.compare(0, 19, "version=1\nsequence=") != 0 ||
        text.back() != '\n') return false;
    const std::size_t sequenceStart = 19;
    const std::size_t sequenceEnd = text.find('\n', sequenceStart);
    if (sequenceEnd == std::string::npos) return false;
    MeetingMetadata parsed;
    if (!parseUnsigned(text.substr(sequenceStart,
                                   sequenceEnd - sequenceStart),
                       parsed.sequence) || parsed.sequence == 0) return false;
    std::size_t titleStart = sequenceEnd + 1;
    constexpr const char* kStarted = "started_epoch=";
    if (text.compare(titleStart, std::strlen(kStarted), kStarted) == 0) {
        const std::size_t valueStart = titleStart + std::strlen(kStarted);
        const std::size_t valueEnd = text.find('\n', valueStart);
        if (valueEnd == std::string::npos ||
            !parseUnsigned(text.substr(valueStart, valueEnd - valueStart),
                           parsed.startedEpoch) ||
            parsed.startedEpoch < kEarliestValidEpoch ||
            parsed.startedEpoch > kLatestValidEpoch) return false;
        titleStart = valueEnd + 1;
    }
    constexpr const char* kTitle = "title=";
    if (text.compare(titleStart, std::strlen(kTitle), kTitle) != 0) return false;
    const std::size_t valueStart = titleStart + std::strlen(kTitle);
    parsed.title = text.substr(valueStart, text.size() - valueStart - 1);
    if (!isValidMeetingTitle(parsed.title)) return false;
    metadata = std::move(parsed);
    return true;
}

struct MeetingCatalogIndex::Impl {
    struct Segment {
        std::uint32_t number = 0;
        std::uint64_t fileBytes = 0;
        std::uint64_t pcmBytes = 0;
        std::string filename;
        bool partial = false;
        bool valid = false;
    };

    struct Session {
        std::string id;
        std::vector<Segment> segments;
        std::vector<AckState> acks;
        Manifest manifest;
        MeetingMetadata metadata;
        bool metadataValid = false;
        std::uint8_t metadataPriority = 0;
        bool openMarker = false;
        bool doneNormal = false;
        bool doneRecovered = false;
        bool sttComplete = false;
        bool manifestValid = false;
        bool invalidAudio = false;
        bool segmentOverflow = false;
        bool legacy = false;
        bool localOnly = false;
        bool remoteDeletePending = false;
        bool remoteDeleted = false;
        bool remoteValid = false;
        RemoteMeetingInfo remote;
    };

    Session* find(const std::string& id)
    {
        for (auto& session : sessions) {
            if (session.id == id) return &session;
        }
        return nullptr;
    }

    Session* findOrAdd(const std::string& id, bool legacy)
    {
        if (Session* existing = find(id)) return existing;
        if (sessions.size() >= kMeetingCatalogMaxEntries) {
            truncated = true;
            ++omittedFiles;
            return nullptr;
        }
        Session session;
        session.id = id;
        session.legacy = legacy;
        sessions.push_back(std::move(session));
        return &sessions.back();
    }

    std::vector<Session> sessions;
    std::size_t audioFiles = 0;
    std::size_t sidecarFacts = 0;
    bool truncated = false;
    std::uint32_t omittedFiles = 0;
};

MeetingCatalogIndex::MeetingCatalogIndex() : impl_(new Impl) {}
MeetingCatalogIndex::~MeetingCatalogIndex() = default;
MeetingCatalogIndex::MeetingCatalogIndex(MeetingCatalogIndex&&) noexcept = default;
MeetingCatalogIndex& MeetingCatalogIndex::operator=(MeetingCatalogIndex&&) noexcept = default;

void MeetingCatalogIndex::observeAudio(const std::string& filename,
                                       std::uint64_t fileSize,
                                       const std::uint8_t* header,
                                       std::size_t headerSize)
{
    const std::string basename = basenameOf(filename);
    ManagedSessionFile managed;
    std::string id;
    bool legacy = false;
    std::uint32_t segmentNumber = 1;
    bool partial = false;
    if (parseManagedSessionFile(basename.c_str(), managed) &&
        (managed.kind == SessionFileKind::kWav ||
         managed.kind == SessionFileKind::kPart)) {
        id = managed.sessionId;
        segmentNumber = managed.segmentNumber;
        partial = managed.kind == SessionFileKind::kPart;
    } else if (parseLegacyName(basename, id)) {
        legacy = true;
    } else {
        return;
    }

    Impl::Session* session = impl_->findOrAdd(id, legacy);
    if (session == nullptr) return;
    if (impl_->audioFiles >= kMeetingCatalogMaxAudioFiles ||
        session->segments.size() >= kMeetingCatalogMaxSegmentsPerEntry) {
        session->segmentOverflow = true;
        impl_->truncated = true;
        ++impl_->omittedFiles;
        return;
    }
    ++impl_->audioFiles;

    Impl::Segment segment;
    segment.number = segmentNumber;
    segment.fileBytes = fileSize;
    segment.filename = pathOf(filename);
    segment.partial = partial;
    if (fileSize <= std::numeric_limits<std::uint32_t>::max()) {
        WavInfo info;
        segment.valid = parsePcmWavHeader(
                            header, headerSize,
                            static_cast<std::uint32_t>(fileSize), info) ==
                            WavError::kNone &&
                        info.spec.sampleRate == 16000 &&
                        info.spec.channels == 1 &&
                        info.spec.bitsPerSample == 16 &&
                        static_cast<std::uint64_t>(info.dataOffset) +
                                info.dataSize ==
                            fileSize;
        if (segment.valid) segment.pcmBytes = info.dataSize;
    }
    if (!segment.valid) session->invalidAudio = true;

    for (auto& existing : session->segments) {
        if (existing.number != segment.number) continue;
        if (existing.partial && !segment.partial) existing = std::move(segment);
        else session->invalidAudio = true;
        return;
    }
    session->segments.push_back(std::move(segment));
}

void MeetingCatalogIndex::observeText(const std::string& filename,
                                      const char* text,
                                      std::size_t textSize, bool complete)
{
    TextName name;
    if (!parseTextName(filename, name)) return;
    RemoteMeetingInfo remote;
    if (!complete || text == nullptr) return;
    if (name.kind == TextKind::kHold &&
        !(textSize == 5 && std::memcmp(text, "hold\n", 5) == 0)) return;
    if (name.kind == TextKind::kRemoteDelete &&
        !(textSize == 7 && std::memcmp(text, "delete\n", 7) == 0)) return;
    if (name.kind == TextKind::kRemoteGone &&
        !(textSize == 8 && std::memcmp(text, "deleted\n", 8) == 0)) return;
    if (name.kind == TextKind::kRemote &&
        !parseRemoteMetadata(text, textSize, remote)) return;
    Impl::Session* session = impl_->findOrAdd(name.sessionId, false);
    if (session == nullptr) return;
    switch (name.kind) {
        case TextKind::kOpen:
            session->openMarker = textSize == 10 &&
                                  std::memcmp(text, "recording\n", 10) == 0;
            break;
        case TextKind::kDone:
            session->doneNormal = textSize == 7 &&
                                  std::memcmp(text, "normal\n", 7) == 0;
            session->doneRecovered = textSize == 10 &&
                                     std::memcmp(text, "recovered\n", 10) == 0;
            break;
        case TextKind::kAck: {
            AckState ack;
            ack.segment = name.segmentNumber;
            if (parseAck(text, textSize, ack)) {
                const auto duplicate = std::find_if(
                    session->acks.begin(), session->acks.end(),
                    [&ack](const AckState& item) {
                        return item.segment == ack.segment;
                    });
                if (duplicate == session->acks.end()) {
                    if (session->acks.size() >=
                            kMeetingCatalogMaxSegmentsPerEntry ||
                        impl_->sidecarFacts >=
                            kMeetingCatalogMaxSidecarFacts) {
                        impl_->truncated = true;
                        ++impl_->omittedFiles;
                    } else {
                        session->acks.push_back(ack);
                        ++impl_->sidecarFacts;
                    }
                }
            }
            break;
        }
        case TextKind::kSync: {
            Manifest manifest;
            session->manifestValid = parseManifest(text, textSize, manifest);
            if (session->manifestValid &&
                impl_->sidecarFacts + manifest.segments.size() >
                    kMeetingCatalogMaxSidecarFacts) {
                session->manifestValid = false;
                impl_->truncated = true;
                ++impl_->omittedFiles;
            } else if (session->manifestValid) {
                impl_->sidecarFacts += manifest.segments.size();
                session->manifest = std::move(manifest);
            }
            break;
        }
        case TextKind::kStt:
            session->sttComplete = textSize == 9 &&
                                   std::memcmp(text, "complete\n", 9) == 0;
            break;
        case TextKind::kHold:
            session->localOnly = textSize == 5 &&
                                 std::memcmp(text, "hold\n", 5) == 0;
            break;
        case TextKind::kRemoteDelete:
            session->remoteDeletePending = textSize == 7 &&
                                           std::memcmp(text, "delete\n", 7) == 0;
            break;
        case TextKind::kRemoteGone:
            session->remoteDeleted = textSize == 8 &&
                                     std::memcmp(text, "deleted\n", 8) == 0;
            break;
        case TextKind::kRemote:
            remote.sessionId = name.sessionId;
            session->remote = std::move(remote);
            session->remoteValid = true;
            break;
        case TextKind::kMetaBackup:
        case TextKind::kMetaTemporary:
        case TextKind::kMeta: {
            const std::uint8_t priority =
                name.kind == TextKind::kMeta
                    ? 3
                    : (name.kind == TextKind::kMetaTemporary ? 2 : 1);
            MeetingMetadata metadata;
            if (priority >= session->metadataPriority &&
                textSize <= kMeetingMetadataMaxBytes &&
                parseMeetingMetadata(std::string(text, textSize), metadata)) {
                session->metadata = std::move(metadata);
                session->metadataValid = true;
                session->metadataPriority = priority;
            }
            break;
        }
        case TextKind::kUnknown:
            break;
    }
}

std::vector<MeetingEntry> MeetingCatalogIndex::finish()
{
    std::vector<MeetingEntry> entries;
    entries.reserve(impl_->sessions.size());
    for (auto& session : impl_->sessions) {
        std::sort(session.segments.begin(), session.segments.end(),
                  [](const Impl::Segment& left, const Impl::Segment& right) {
                      return left.number < right.number;
                  });
        MeetingEntry entry;
        entry.sessionId = std::move(session.id);
        entry.legacy = session.legacy;
        entry.remoteDeleted = session.remoteDeleted;
        entry.remoteDeletePending = session.remoteDeletePending &&
                                    !session.remoteDeleted;
        entry.localOnly = session.localOnly;
        entry.segmentCount = static_cast<std::uint32_t>(session.segments.size());
        for (auto& segment : session.segments) {
            entry.pcmBytes += segment.pcmBytes;
            entry.filenames.push_back(std::move(segment.filename));
        }
        if (session.metadataValid) {
            entry.title = std::move(session.metadata.title);
            entry.sequence = session.metadata.sequence;
            entry.startedEpoch = session.metadata.startedEpoch;
        } else if (entry.legacy) {
            entry.title = entry.sessionId.substr(0, entry.sessionId.size() - 4);
        } else if (session.remoteValid) {
            entry.title = u8"Встреча в Hermes";
            entry.startedEpoch = session.remote.epoch;
        } else if (entry.remoteDeletePending) {
            entry.title = u8"Удаление из Hermes";
        } else if (entry.remoteDeleted) {
            entry.title = u8"Удалено из Hermes";
        } else {
            entry.title = "Meeting " + entry.sessionId.substr(0, 8);
        }

        if (entry.filenames.empty() && session.remoteValid) {
            entry.pcmBytes = session.remote.pcmBytes;
        }
        if (entry.startedEpoch == 0 && session.remoteValid) {
            entry.startedEpoch = session.remote.epoch;
        }
        entry.remoteOnly = entry.filenames.empty() &&
                           (session.remoteValid ||
                            entry.remoteDeletePending || entry.remoteDeleted);
        entry.remoteStatus = session.remoteValid ? session.remote.status
                                                  : std::string();
        if (entry.remoteDeleted && entry.filenames.empty()) continue;

        if (entry.legacy) {
            entry.done = !session.invalidAudio && !session.segments.empty();
            entry.partial = !entry.done;
            entries.push_back(std::move(entry));
            continue;
        }

        entry.done = session.doneNormal || session.doneRecovered ||
                     session.remoteValid;
        entry.recovered = session.doneRecovered;
        entry.open = session.openMarker && !entry.done;
        bool hasPartialSegment = false;
        std::vector<const Impl::Segment*> finalSegments;
        for (const auto& segment : session.segments) {
            hasPartialSegment = hasPartialSegment || segment.partial;
            if (!segment.partial && segment.valid) finalSegments.push_back(&segment);
        }
        bool consecutiveAudio = !finalSegments.empty();
        for (std::size_t index = 0;
             consecutiveAudio && index < finalSegments.size(); ++index) {
            consecutiveAudio = finalSegments[index]->number == index + 1;
        }
        entry.partial = session.invalidAudio || session.segmentOverflow ||
                        hasPartialSegment || entry.open || !entry.done ||
                        !consecutiveAudio;
        if (entry.remoteOnly && session.remoteValid) entry.partial = false;

        for (const auto& ack : session.acks) {
            const auto segment = std::find_if(
                finalSegments.begin(), finalSegments.end(),
                [&ack](const Impl::Segment* item) {
                    return item->number == ack.segment &&
                           item->fileBytes == ack.fileBytes;
                });
            if (segment != finalSegments.end()) ++entry.ackCount;
        }

        bool manifestMatches = entry.done && !entry.partial &&
                               session.manifestValid &&
                               session.manifest.recovered == entry.recovered &&
                               session.manifest.segments.size() ==
                                   finalSegments.size();
        if (manifestMatches) {
            for (std::size_t index = 0; index < finalSegments.size(); ++index) {
                if (session.manifest.segments[index].number !=
                        finalSegments[index]->number ||
                    session.manifest.segments[index].fileBytes !=
                        finalSegments[index]->fileBytes) {
                    manifestMatches = false;
                    break;
                }
            }
        }
        entry.synced = manifestMatches || session.remoteValid;
        entry.hermes = (manifestMatches && session.sttComplete) ||
                       (session.remoteValid &&
                        session.remote.status == "complete");
        entries.push_back(std::move(entry));
    }
    std::sort(entries.begin(), entries.end(),
              [](const MeetingEntry& left, const MeetingEntry& right) {
                  if (left.sequence != right.sequence) {
                      return left.sequence > right.sequence;
                  }
                  if (left.startedEpoch != right.startedEpoch) {
                      return left.startedEpoch > right.startedEpoch;
                  }
                  return left.sessionId > right.sessionId;
              });
    return entries;
}

bool MeetingCatalogIndex::truncated() const
{
    return impl_->truncated;
}

std::uint32_t MeetingCatalogIndex::omittedFiles() const
{
    return impl_->omittedFiles;
}

}  // namespace cardputer_recorder
