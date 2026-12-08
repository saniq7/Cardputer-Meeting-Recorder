#pragma once

#include <cstdint>

namespace cardputer_recorder {

class StorageService;
struct MeetingMetadata;

// Best effort: a recording is allowed to continue if metadata storage or NVS
// is unavailable. The OPEN/PART/WAV files remain the source of audio truth.
bool createRecordingMetadata(StorageService& storage, const char* sessionId);
bool saveMeetingMetadata(StorageService& storage, const char* sessionId,
                         const MeetingMetadata& metadata);
std::uint64_t reserveMeetingSequence();

}  // namespace cardputer_recorder
