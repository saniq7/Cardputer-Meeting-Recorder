#pragma once

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>

#include "recorder/media/session_format.h"
#include "recorder/meetings/meeting_catalog_core.h"

namespace cardputer_recorder {

constexpr std::size_t kMeetingDeletionPathSize = 40;
constexpr std::size_t kMeetingDeletionBatchSize = 16;
constexpr const char* kMeetingDeletionMarker = "delete-v1\n";

inline bool makeMeetingDeletionMarker(const char* id, char* path, std::size_t capacity)
{
    if (!isSessionId(id) || path == nullptr || capacity == 0) return false;
    const int length = std::snprintf(path, capacity, "/H%s.DELETE", id);
    return length > 0 && static_cast<std::size_t>(length) < capacity;
}

inline bool parseMeetingDeletionMarker(const char* path, char* id)
{
    if (path == nullptr || id == nullptr) return false;
    if (*path == '/') ++path;
    if (std::strlen(path) != 24 || path[0] != 'H' ||
        std::strcmp(path + 17, ".DELETE") != 0) return false;
    char parsed[17] = {};
    std::memcpy(parsed, path + 1, 16);
    if (!isSessionId(parsed)) return false;
    std::memcpy(id, parsed, sizeof(parsed));
    return true;
}

inline bool isMeetingDeletionFile(const char* path, const char* id)
{
    if (path == nullptr || !isSessionId(id)) return false;
    if (*path == '/') ++path;
    const std::size_t length = std::strlen(path);
    if (length <= 17 || length >= kMeetingDeletionPathSize - 1 ||
        path[0] != 'H' || std::memcmp(path + 1, id, 16) != 0) return false;
    if (path[17] == '.') {
        for (const char* suffix : {".META", ".MTMP", ".MBAK", ".OPEN", ".DONE",
                                   ".SYNC", ".STT", ".SEND", ".HOLD",
                                   ".CLOSE", ".DTMP", ".SYNC.TMP", ".STT.TMP",
                                   ".SEND.TMP", ".HOLD.TMP"}) {
            if (std::strcmp(path + 17, suffix) == 0) return true;
        }
        return false;
    }
    if (path[17] != '_' || length < 27) return false;
    unsigned segment = 0;
    for (std::size_t index = 18; index < 23; ++index) {
        if (path[index] < '0' || path[index] > '9') return false;
        segment = segment * 10 + path[index] - '0';
    }
    if (segment == 0) return false;
    for (const char* suffix : {".WAV", ".PART", ".ACK", ".ACK.TMP"}) {
        if (std::strcmp(path + 23, suffix) == 0) return true;
    }
    return false;
}

template <class Store>
bool deleteLegacyMeetingCore(Store& store, const MeetingEntry& meeting,
                             std::string& error)
{
    error.clear();
    if (meeting.filenames.size() != 1 ||
        !isLegacyMeetingAudioPath(meeting.filenames.front(), meeting.sessionId)) {
        error = "Некорректный файл записи";
        return false;
    }
    if (!store.mounted()) { error = "Карта памяти недоступна"; return false; }
    const char* path = meeting.filenames.front().c_str();
    bool locked = false;
    if (!store.recordingLocked(path + 1, locked)) {
        error = "Не удалось проверить защиту записи";
        return false;
    }
    if (locked) { error = "Запись защищена от удаления"; return false; }
    if (!store.remove(path)) { error = "Не удалось удалить запись"; return false; }
    return true;
}

// The narrow store adapter makes actual removal ordering/failure recovery
// testable without Arduino or a real card. Each pass holds at most 16 paths.
template <class Store>
bool deleteMeetingCore(Store& store, const char* id, std::string& error)
{
    error.clear();
    if (!isSessionId(id)) { error = "Invalid managed meeting ID"; return false; }
    if (!store.mounted()) { error = "SD unavailable"; return false; }
    bool locked = false;
    if (!store.sessionLocked(id, locked)) { error = "Cannot verify recording locks"; return false; }
    if (locked) { error = "Meeting contains a locked recording"; return false; }
    char marker[kMeetingDeletionPathSize];
    makeMeetingDeletionMarker(id, marker, sizeof(marker));
    if (!store.exists(marker)) {
        char temporary[kMeetingDeletionPathSize];
        std::snprintf(temporary, sizeof(temporary), "/H%s.DTMP", id);
        // A torn temporary is not published intent. A subsequent explicit
        // delete can overwrite it; boot recovery only discovers .DELETE.
        if (!store.writeTombstone(temporary) || !store.validTombstone(temporary) ||
            !store.publishTombstone(temporary, marker)) {
            error = "Could not publish deletion intent; files retained";
            return false;
        }
    }
    if (!store.validTombstone(marker)) {
        error = "Deletion marker is unreadable; files retained";
        return false;
    }
    // Withdraw the local send request before removing any audio or DONE marker.
    for (const char* suffix : {".SEND", ".SEND.TMP"}) {
        char path[kMeetingDeletionPathSize];
        std::snprintf(path, sizeof(path), "/H%s%s", id, suffix);
        if (store.exists(path) && !store.remove(path)) {
            error = "Could not withdraw send request; deletion remains pending";
            return false;
        }
    }
    for (unsigned pass = 0; pass < 128; ++pass) {
        char paths[kMeetingDeletionBatchSize][kMeetingDeletionPathSize] = {};
        std::size_t count = 0;
        if (!store.ownedBatch(id, paths, kMeetingDeletionBatchSize, count) ||
            count > kMeetingDeletionBatchSize) {
            error = "SD directory read failed; deletion remains pending";
            return false;
        }
        if (count == 0) {
            if (!store.remove(marker)) {
                error = "Files deleted; could not clear deletion marker";
                return false;
            }
            return true;
        }
        for (std::size_t index = 0; index < count; ++index) {
            if (!isMeetingDeletionFile(paths[index], id)) {
                error = "Unsafe deletion path rejected";
                return false;
            }
            if (store.exists(paths[index]) && !store.remove(paths[index])) {
                error = "SD removal failed; deletion remains pending";
                return false;
            }
        }
    }
    error = "Deletion work limit reached; resume on next recovery";
    return false;
}

template <class Store>
bool recoverMeetingDeletionsCore(Store& store, std::string& error)
{
    error.clear();
    if (!store.mounted()) { error = "SD unavailable"; return false; }
    for (unsigned session = 0; session <= 64; ++session) {
        char ids[1][17] = {};
        std::size_t count = 0;
        if (!store.pendingBatch(ids, 1, count) || count > 1) {
            error = "Cannot scan pending deletions";
            return false;
        }
        if (count == 0) return true;
        if (session == 64) break;
        if (!deleteMeetingCore(store, ids[0], error)) return false;
    }
    error = "Deletion recovery work limit reached";
    return false;
}

}  // namespace cardputer_recorder
