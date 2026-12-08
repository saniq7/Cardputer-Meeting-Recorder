#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "recorder/meetings/meeting_entry.h"

namespace cardputer_recorder {

enum class MeetingStatus : std::uint8_t {
    kLocal,
    kPartial,
    kServer,
    kNexara,
    kHermes,
    kRecovery,
    kError,
    kRemoteDeletePending,
    kRemoteDeleted,
    kLocalOnly,
};

enum class HomeTile : std::uint8_t {
    kRecord,
    kMeetings,
    kWifi,
    kSettings,
};

struct MeetingStatusFacts {
    bool legacy = false;
    bool open = false;
    bool partial = false;
    bool done = false;
    bool synced = false;
    bool hermes = false;
    bool recovered = false;
    bool activeNexara = false;
    bool activeError = false;
    bool remoteDeletePending = false;
    bool remoteDeleted = false;
    bool localOnly = false;
    std::uint32_t segmentCount = 0;
    std::uint32_t acknowledgedCount = 0;
};

MeetingStatus meetingStatus(const MeetingStatusFacts& facts);
const char* meetingStatusText(MeetingStatus status);
std::string meetingFallbackTitle(const std::string& title,
                                 const std::string& sessionId,
                                 std::uint64_t sequence);
std::string meetingSequenceLabel(std::uint64_t sequence);
std::string meetingMoscowDateLabel(std::uint64_t epochSeconds);
HomeTile moveHomeTile(HomeTile current, int horizontal, int vertical);
std::size_t moveMenuSelection(std::size_t current, int offset,
                              std::size_t count);
std::size_t findExactMeetingIndex(const std::vector<MeetingEntry>& meetings,
                                  const std::string& target);

}  // namespace cardputer_recorder
