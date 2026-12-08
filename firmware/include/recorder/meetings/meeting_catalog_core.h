#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "recorder/meetings/meeting_entry.h"

namespace cardputer_recorder {

constexpr std::size_t kMeetingCatalogMaxEntries = 64;
constexpr std::size_t kMeetingCatalogMaxSegmentsPerEntry = 96;
constexpr std::size_t kMeetingCatalogMaxAudioFiles = 256;
constexpr std::size_t kMeetingCatalogMaxSidecarFacts = 256;
constexpr std::size_t kMeetingMetadataMaxBytes = 256;
constexpr std::size_t kMeetingTitleMaxCodepoints = 48;
constexpr std::size_t kMeetingTitleMaxBytes = 192;
constexpr std::size_t kMeetingSyncMaxBytes = 16384;

struct MeetingMetadata {
    std::uint64_t sequence = 0;
    std::uint64_t startedEpoch = 0;
    std::string title;
};

bool isValidMeetingTitle(const std::string& title);
bool isMeetingAudioFilename(const std::string& filename);
bool isLegacyMeetingAudioPath(const std::string& path, const std::string& sessionId);
std::string encodeMeetingMetadata(const MeetingMetadata& metadata);
bool parseMeetingMetadata(const std::string& text, MeetingMetadata& metadata);

// Incrementally indexes bounded observations from an SD directory. Audio
// payloads are never retained; callers provide only the WAV header and file
// size. Text observations must indicate whether the whole bounded sidecar was
// read so a truncated marker can never be treated as valid.
class MeetingCatalogIndex {
public:
    MeetingCatalogIndex();
    ~MeetingCatalogIndex();
    MeetingCatalogIndex(MeetingCatalogIndex&&) noexcept;
    MeetingCatalogIndex& operator=(MeetingCatalogIndex&&) noexcept;
    MeetingCatalogIndex(const MeetingCatalogIndex&) = delete;
    MeetingCatalogIndex& operator=(const MeetingCatalogIndex&) = delete;

    void observeAudio(const std::string& filename, std::uint64_t fileSize,
                      const std::uint8_t* header, std::size_t headerSize);
    void observeText(const std::string& filename, const char* text,
                     std::size_t textSize, bool complete);
    std::vector<MeetingEntry> finish();
    bool truncated() const;
    std::uint32_t omittedFiles() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace cardputer_recorder
