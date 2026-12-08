#pragma once

#include <cstddef>
#include <cstring>

#include "recorder/media/session_format.h"

namespace cardputer_recorder {

constexpr const char* kRemoteIndexLimitMarkerPath = "/HERMES.LIMIT";
constexpr const char* kRemoteIndexLimitMarkerContents = "64\n";

struct SessionSyncFacts {
    bool completed = false;
    bool held = false;
    bool manualSend = false;
    bool committedManifest = false;
    bool transcriptComplete = false;
    bool remoteDeleteRequested = false;
    bool remoteGone = false;
};

inline bool isValidRemoteDeleteIntent(const char* text, std::size_t size)
{
    return text != nullptr && size == 7 &&
           std::memcmp(text, "delete\n", 7) == 0;
}

inline bool isValidRemoteGoneReceipt(const char* text, std::size_t size)
{
    return text != nullptr && size == 8 &&
           std::memcmp(text, "deleted\n", 8) == 0;
}

inline bool sessionNeedsUpload(const SessionSyncFacts& facts)
{
    return facts.completed && !facts.held && !facts.transcriptComplete &&
           !facts.remoteDeleteRequested && !facts.remoteGone;
}

inline bool sessionNeedsRemoteDelete(const SessionSyncFacts& facts)
{
    return facts.remoteDeleteRequested && !facts.remoteGone;
}

inline bool responseConfirmsRemoteGone(int status, const char* compactBody)
{
    if (status == 410) return true;
    return status == 200 && compactBody != nullptr &&
           (std::strstr(compactBody, "\"deleted\":true") != nullptr ||
            std::strstr(compactBody, "\"status\":\"deleted\"") != nullptr);
}

inline bool responseSaysRemoteDeletePending(int status,
                                            const char* compactBody)
{
    return status == 202 && compactBody != nullptr &&
           std::strstr(compactBody, "\"status\":\"deleting\"") != nullptr;
}

inline bool parseSessionSidecarName(const char* path, const char* suffix,
                                    char* sessionId)
{
    if (path == nullptr || suffix == nullptr || sessionId == nullptr) {
        return false;
    }
    if (*path == '/') ++path;
    const std::size_t suffixLength = std::strlen(suffix);
    if (std::strlen(path) != 17 + suffixLength || path[0] != 'H' ||
        std::memcmp(path + 17, suffix, suffixLength) != 0) {
        return false;
    }
    std::memcpy(sessionId, path + 1, 16);
    sessionId[16] = '\0';
    return isSessionId(sessionId);
}

}  // namespace cardputer_recorder
