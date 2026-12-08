#pragma once

#include "recorder/hardware/storage_service.h"
#include "recorder/media/session_format.h"
#include "recorder/media/wav_file.h"

namespace cardputer_recorder {

struct SessionRecoveryResult {
    std::uint32_t recoveredSegments = 0;
    std::uint32_t unresolvedFiles = 0;
};

// Owned by the SD writer task between begin() and finish(). No networking or
// audio reconfiguration is performed while rotating files.
class RecordingSession {
public:
    bool begin(StorageService& storage);
    bool writeSamples(const std::int16_t* samples, std::size_t count);
    bool finish(bool recovered);
    std::uint64_t dataSize() const;
    const char* id() const { return sessionId_; }
    const char* lastError() const { return error_; }
    static SessionRecoveryResult recover(StorageService& storage);

private:
    bool openSegment();
    bool finalizeSegment();
    StorageService* storage_ = nullptr;
    WavWriter writer_;
    char sessionId_[17] = {};
    char activePath_[kSessionPathCapacity] = {};
    std::uint32_t segmentNumber_ = 1;
    std::uint64_t completedBytes_ = 0;
    std::uint32_t activeBytes_ = 0;
    std::uint32_t checkpointBytes_ = 0;
    const char* error_ = "";
};

}  // namespace cardputer_recorder
