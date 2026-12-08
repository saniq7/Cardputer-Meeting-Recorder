#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "recorder/media/wav_format.h"

namespace cardputer_recorder {

constexpr std::uint32_t kSessionSegmentSamples = 16000U * 300U;
constexpr std::uint32_t kSessionSegmentBytes = kSessionSegmentSamples * 2U;
constexpr std::size_t kSessionPathCapacity = 40;

enum class SessionFileKind : std::uint8_t { kPart, kWav, kOpen, kDone };

struct ManagedSessionFile {
    char sessionId[17] = {};
    char segmentId[6] = {};
    std::uint32_t segmentNumber = 0;
    SessionFileKind kind = SessionFileKind::kPart;
};

inline bool isSessionId(const char* id)
{
    if (id == nullptr || std::strlen(id) != 16) return false;
    for (std::size_t index = 0; index < 16; ++index) {
        if (!((id[index] >= '0' && id[index] <= '9') ||
              (id[index] >= 'A' && id[index] <= 'F'))) return false;
    }
    return true;
}

inline bool makeSessionSegmentPath(const char* id, std::uint32_t segment,
                                   bool partial, char* output,
                                   std::size_t capacity)
{
    if (!isSessionId(id) || segment == 0 || segment > 99999 ||
        output == nullptr || capacity == 0) return false;
    const int size = std::snprintf(output, capacity, "/H%s_%05lu.%s", id,
        static_cast<unsigned long>(segment), partial ? "PART" : "WAV");
    return size > 0 && static_cast<std::size_t>(size) < capacity;
}

inline bool makeSessionMarkerPath(const char* id, bool completed,
                                  char* output, std::size_t capacity)
{
    if (!isSessionId(id) || output == nullptr || capacity == 0) return false;
    const int size = std::snprintf(output, capacity, "/H%s.%s", id,
                                  completed ? "DONE" : "OPEN");
    return size > 0 && static_cast<std::size_t>(size) < capacity;
}

inline bool makeSessionSendPath(const char* id, char* output,
                                std::size_t capacity)
{
    if (!isSessionId(id) || output == nullptr || capacity == 0) return false;
    const int size = std::snprintf(output, capacity, "/H%s.SEND", id);
    return size > 0 && static_cast<std::size_t>(size) < capacity;
}

inline bool isValidSendIntent(const char* text, std::size_t size,
                              bool complete)
{
    return complete && text != nullptr && size == 5 &&
           std::memcmp(text, "send\n", 5) == 0;
}

inline bool makeSessionHoldPath(const char* id, char* output,
                                std::size_t capacity)
{
    if (!isSessionId(id) || output == nullptr || capacity == 0) return false;
    const int size = std::snprintf(output, capacity, "/H%s.HOLD", id);
    return size > 0 && static_cast<std::size_t>(size) < capacity;
}

inline bool isValidHoldIntent(const char* text, std::size_t size,
                              bool complete)
{
    return complete && text != nullptr && size == 5 &&
           std::memcmp(text, "hold\n", 5) == 0;
}

inline bool sessionAutoEligibleForUpload(bool completed, bool hold,
                                         bool remoteDeletePending,
                                         bool remoteDeleted,
                                         bool transcriptComplete)
{
    return completed && !hold && !remoteDeletePending && !remoteDeleted &&
           !transcriptComplete;
}

inline bool parseManagedSessionFile(const char* path, ManagedSessionFile& output)
{
    if (path == nullptr) return false;
    if (*path == '/') ++path;
    const std::size_t length = std::strlen(path);
    if (length < 22 || path[0] != 'H') return false;
    ManagedSessionFile parsed;
    std::memcpy(parsed.sessionId, path + 1, 16);
    if (!isSessionId(parsed.sessionId)) return false;
    if (length == 22 && (std::strcmp(path + 17, ".OPEN") == 0 ||
                        std::strcmp(path + 17, ".DONE") == 0)) {
        parsed.kind = path[18] == 'O' ? SessionFileKind::kOpen
                                      : SessionFileKind::kDone;
    } else {
        if ((length != 27 && length != 28) || path[17] != '_') return false;
        for (std::size_t index = 18; index < 23; ++index) {
            if (path[index] < '0' || path[index] > '9') return false;
            parsed.segmentNumber = parsed.segmentNumber * 10 + path[index] - '0';
        }
        if (parsed.segmentNumber == 0) return false;
        std::memcpy(parsed.segmentId, path + 18, 5);
        if (std::strcmp(path + 23, ".PART") == 0) {
            parsed.kind = SessionFileKind::kPart;
        } else if (std::strcmp(path + 23, ".WAV") == 0) {
            parsed.kind = SessionFileKind::kWav;
        } else {
            return false;
        }
    }
    output = parsed;
    return true;
}

inline std::size_t sessionWriteSampleCount(std::uint32_t inSegment,
                                          std::size_t requested)
{
    if (inSegment >= kSessionSegmentSamples) return 0;
    const std::size_t remaining = kSessionSegmentSamples - inSegment;
    return requested < remaining ? requested : remaining;
}

// Recover only the canonical format produced by this recorder. Header sizes
// may be stale after power loss; the durable file length is authoritative.
inline bool makeRecoveredSessionHeader(const std::uint8_t* original,
                                       std::size_t headerSize,
                                       std::uint32_t fileSize,
                                       std::uint8_t* repaired,
                                       std::uint32_t& dataBytes)
{
    dataBytes = 0;
    if (original == nullptr || repaired == nullptr ||
        headerSize < kPcmWavHeaderSize || fileSize < kPcmWavHeaderSize + 2 ||
        fileSize > kPcmWavHeaderSize + kSessionSegmentBytes + 1) return false;
    std::uint8_t expected[kPcmWavHeaderSize];
    encodeStreamingPcmWavHeader(expected, {16000, 1, 16});
    if (std::memcmp(original, expected, 4) != 0 ||
        std::memcmp(original + 8, expected + 8, 32) != 0) return false;
    dataBytes = (fileSize - kPcmWavHeaderSize) & ~1U;
    encodePcmWavHeader(repaired, {16000, 1, 16}, dataBytes);
    return true;
}

}  // namespace cardputer_recorder
