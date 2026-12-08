#include "recorder/meetings/meeting_metadata.h"

#include <Preferences.h>
#include <cstdio>
#include <ctime>
#include <limits>
#include <string>

#include "recorder/hardware/storage_service.h"
#include "recorder/media/session_format.h"
#include "recorder/meetings/meeting_catalog_core.h"

namespace cardputer_recorder {
namespace {

constexpr std::uint64_t kEarliestValidEpoch = 1704067200ULL;
constexpr std::uint64_t kLatestValidEpoch = 4102444800ULL;

bool metadataPath(const char* sessionId, const char* suffix,
                  char* output, std::size_t capacity)
{
    if (!isSessionId(sessionId) || output == nullptr || capacity == 0) {
        return false;
    }
    const int written = std::snprintf(output, capacity, "/H%s.%s",
                                      sessionId, suffix);
    return written > 0 && static_cast<std::size_t>(written) < capacity;
}

}  // namespace

std::uint64_t reserveMeetingSequence()
{
    Preferences preferences;
    if (!preferences.begin("meeting-cat", false)) return 0;
    const std::uint64_t sequence = preferences.getULong64("next_seq", 1);
    const bool valid = sequence > 0 &&
                       sequence < std::numeric_limits<std::uint64_t>::max();
    const bool saved = valid &&
                       preferences.putULong64("next_seq", sequence + 1) ==
                           sizeof(std::uint64_t);
    preferences.end();
    return saved ? sequence : 0;
}

bool saveMeetingMetadata(StorageService& storage, const char* sessionId,
                         const MeetingMetadata& metadata)
{
    const std::string encoded = encodeMeetingMetadata(metadata);
    if (encoded.empty()) return false;
    char destination[40], temporary[40], backup[40];
    if (!metadataPath(sessionId, "META", destination, sizeof(destination)) ||
        !metadataPath(sessionId, "MTMP", temporary, sizeof(temporary)) ||
        !metadataPath(sessionId, "MBAK", backup, sizeof(backup))) {
        return false;
    }

    // Complete or roll back an interrupted prior update before starting a new
    // one. At every step at least one durable old/new metadata copy remains.
    if (!storage.exists(destination)) {
        if (storage.exists(backup)) {
            if (!storage.rename(backup, destination)) return false;
        } else if (storage.exists(temporary) &&
                   !storage.rename(temporary, destination)) {
            return false;
        }
    }
    if (storage.exists(temporary) && !storage.remove(temporary)) return false;
    if (storage.exists(backup) && !storage.remove(backup)) return false;
    if (!storage.writeDurableText(temporary, encoded.c_str(), true)) return false;

    const bool hadDestination = storage.exists(destination);
    if (hadDestination && !storage.rename(destination, backup)) {
        storage.remove(temporary);
        return false;
    }
    if (!storage.rename(temporary, destination)) {
        if (hadDestination) storage.rename(backup, destination);
        storage.remove(temporary);
        return false;
    }
    if (storage.exists(backup)) storage.remove(backup);
    return true;
}

bool createRecordingMetadata(StorageService& storage, const char* sessionId)
{
    const std::uint64_t sequence = reserveMeetingSequence();
    if (sequence == 0) return false;
    MeetingMetadata metadata;
    metadata.sequence = sequence;
    const std::time_t now = ::time(nullptr);
    if (now >= static_cast<std::time_t>(kEarliestValidEpoch) &&
        static_cast<std::uint64_t>(now) <= kLatestValidEpoch) {
        metadata.startedEpoch = static_cast<std::uint64_t>(now);
    }
    metadata.title = "Meeting #" + std::to_string(sequence);
    return saveMeetingMetadata(storage, sessionId, metadata);
}

}  // namespace cardputer_recorder
