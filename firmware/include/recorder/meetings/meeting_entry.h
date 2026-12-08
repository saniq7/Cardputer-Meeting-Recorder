#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace cardputer_recorder {

struct MeetingEntry {
    std::string sessionId;
    std::string title;
    std::uint64_t pcmBytes = 0;
    std::uint64_t startedEpoch = 0;
    std::uint64_t sequence = 0;
    std::uint32_t segmentCount = 0;
    std::uint32_t ackCount = 0;
    bool done = false;
    bool open = false;
    bool partial = false;
    bool synced = false;
    bool hermes = false;
    bool recovered = false;
    bool legacy = false;
    bool remoteDeletePending = false;
    bool remoteDeleted = false;
    bool localOnly = false;
    bool remoteOnly = false;
    std::string remoteStatus;
    std::vector<std::string> filenames;
};

}  // namespace cardputer_recorder
