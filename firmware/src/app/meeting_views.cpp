#include "recorder/app/meeting_views.h"

#include <cstdio>
#include <ctime>

namespace cardputer_recorder {

MeetingStatus meetingStatus(const MeetingStatusFacts& facts)
{
    if (facts.activeError) return MeetingStatus::kError;
    if (facts.remoteDeleted) return MeetingStatus::kRemoteDeleted;
    if (facts.remoteDeletePending) return MeetingStatus::kRemoteDeletePending;
    if (facts.partial || facts.open) return MeetingStatus::kPartial;
    if (facts.legacy) return MeetingStatus::kLocal;
    if (facts.localOnly) return MeetingStatus::kLocalOnly;
    if (facts.hermes) return MeetingStatus::kHermes;
    if (facts.activeNexara) return MeetingStatus::kNexara;
    if (facts.synced) return MeetingStatus::kServer;
    if (facts.acknowledgedCount > 0) return MeetingStatus::kPartial;
    if (facts.recovered) return MeetingStatus::kRecovery;
    return MeetingStatus::kLocal;
}

const char* meetingStatusText(MeetingStatus status)
{
    switch (status) {
        case MeetingStatus::kPartial: return "PARTIAL";
        case MeetingStatus::kServer: return "SERVER";
        case MeetingStatus::kNexara: return "NEXARA";
        case MeetingStatus::kHermes: return "HERMES";
        case MeetingStatus::kRecovery: return "RECOVERY";
        case MeetingStatus::kError: return "ERROR";
        case MeetingStatus::kRemoteDeletePending: return "DELETE";
        case MeetingStatus::kRemoteDeleted: return "DELETED";
        case MeetingStatus::kLocalOnly: return "ON DEVICE";
        default: return "LOCAL";
    }
}

std::string meetingFallbackTitle(const std::string& title,
                                 const std::string& sessionId,
                                 std::uint64_t sequence)
{
    if (!title.empty()) return title;
    if (sequence != 0) return "Meeting #" + std::to_string(sequence);
    const std::size_t suffix = sessionId.size() > 6 ? sessionId.size() - 6 : 0;
    return "Session " + sessionId.substr(suffix);
}

std::string meetingSequenceLabel(std::uint64_t sequence)
{
    return sequence == 0 ? "NO DATE" : "#" + std::to_string(sequence);
}

std::string meetingMoscowDateLabel(std::uint64_t epochSeconds)
{
    if (epochSeconds == 0) return {};
    constexpr std::uint64_t kMoscowUtcOffsetSeconds = 3ULL * 60ULL * 60ULL;
    const std::time_t moscowTime = static_cast<std::time_t>(
        epochSeconds + kMoscowUtcOffsetSeconds);
    struct tm calendar {};
    if (gmtime_r(&moscowTime, &calendar) == nullptr) return {};
    char text[24];
    if (std::strftime(text, sizeof(text), "%d.%m %H:%M MSK", &calendar) ==
        0) {
        return {};
    }
    return text;
}

HomeTile moveHomeTile(HomeTile current, int horizontal, int vertical)
{
    const int index = static_cast<int>(current);
    int column = index % 2;
    int row = index / 2;
    if (horizontal != 0) column = (column + 1) % 2;
    if (vertical != 0) row = (row + 1) % 2;
    return static_cast<HomeTile>(row * 2 + column);
}

std::size_t moveMenuSelection(std::size_t current, int offset,
                              std::size_t count)
{
    if (count == 0) return 0;
    current %= count;
    if (offset < 0) return current == 0 ? count - 1 : current - 1;
    if (offset > 0) return (current + 1) % count;
    return current;
}

std::size_t findExactMeetingIndex(const std::vector<MeetingEntry>& meetings,
                                  const std::string& target)
{
    if (target.empty()) return meetings.size();
    for (std::size_t index = 0; index < meetings.size(); ++index) {
        if (meetings[index].sessionId == target) return index;
    }
    return meetings.size();
}

}  // namespace cardputer_recorder
