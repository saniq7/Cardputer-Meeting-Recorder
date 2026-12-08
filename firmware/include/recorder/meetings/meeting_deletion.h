#pragma once

#include <string>

namespace cardputer_recorder {

class StorageService;
struct MeetingEntry;

struct MeetingDeleteResult {
    bool success = false;
    bool pending = false;
    std::string error;
};

// Caller must stop recording/playback/sync before invoking deletion. Legacy
// recordings are intentionally unsupported by this managed-session API.
MeetingDeleteResult deleteLocalMeeting(StorageService& storage, const MeetingEntry& meeting);
bool deleteMeeting(StorageService& storage, const char* sessionId, std::string& error);

// Run before ordinary recording recovery, catalog scans and sync on each mount.
// Only a published .DELETE is intent; an interrupted .DTMP alone is ignored.
// A false result means deletion intent remains unresolved: keep those services
// gated until recovery succeeds (gating all SD work is the conservative option).
bool recoverPendingMeetingDeletions(StorageService& storage, std::string& error);
bool isMeetingDeletionPending(StorageService& storage, const char* sessionId);

}  // namespace cardputer_recorder
