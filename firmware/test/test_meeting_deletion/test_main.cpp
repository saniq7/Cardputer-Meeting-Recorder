#include <unity.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "recorder/meetings/meeting_deletion_core.h"

using namespace cardputer_recorder;

void setUp() {}
void tearDown() {}

namespace {
constexpr const char* kId = "0123456789ABCDEF";

struct FakeStore {
    std::map<std::string, std::string> files;
    std::vector<std::string> removals;
    bool locked = false;
    bool failLockRead = false;
    bool failMarker = false;
    bool tornMarker = false;
    bool failPublish = false;
    bool failAfterPublish = false;
    bool failScan = false;
    std::string failRemove;
    bool mounted() const { return true; }
    bool sessionLocked(const char*, bool& value) { value = locked; return true; }
    bool recordingLocked(const char*, bool& value)
    {
        value = locked;
        return !failLockRead;
    }
    bool exists(const char* path) const { return files.count(path) != 0; }
    bool validTombstone(const char* path) const
    {
        const auto found = files.find(path);
        return found != files.end() && found->second == kMeetingDeletionMarker;
    }
    bool writeTombstone(const char* path)
    {
        if (failMarker) return false;
        if (tornMarker) { files[path] = "del"; return false; }
        files[path] = kMeetingDeletionMarker;
        return true;
    }
    bool publishTombstone(const char* temporary, const char* marker)
    {
        if (failPublish || exists(marker) || !exists(temporary)) return false;
        files[marker] = files[temporary];
        files.erase(temporary);
        return !failAfterPublish;
    }
    bool ownedBatch(const char* id, char paths[][kMeetingDeletionPathSize],
                    std::size_t capacity, std::size_t& count)
    {
        count = 0;
        if (failScan) return false;
        for (const auto& item : files) {
            if (isMeetingDeletionFile(item.first.c_str(), id)) {
                std::snprintf(paths[count++], kMeetingDeletionPathSize, "%s", item.first.c_str());
                if (count == capacity) break;
            }
        }
        return true;
    }
    bool pendingBatch(char ids[][17], std::size_t capacity, std::size_t& count)
    {
        count = 0;
        if (failScan) return false;
        for (const auto& item : files) {
            char id[17];
            if (parseMeetingDeletionMarker(item.first.c_str(), id)) {
                std::memcpy(ids[count++], id, 17);
                if (count == capacity) break;
            }
        }
        return true;
    }
    bool remove(const char* path)
    {
        if (failRemove == path) return false;
        removals.emplace_back(path);
        return files.erase(path) == 1;
    }
};
}

void test_scope_accepts_only_exact_owned_names()
{
    for (const char* name : {"/H0123456789ABCDEF_00001.WAV",
                             "H0123456789ABCDEF_00001.PART",
                             "/H0123456789ABCDEF_00001.ACK.TMP",
                             "/H0123456789ABCDEF.META", "/H0123456789ABCDEF.MTMP",
                             "/H0123456789ABCDEF.MBAK", "/H0123456789ABCDEF.DONE",
                             "/H0123456789ABCDEF.OPEN", "/H0123456789ABCDEF.SYNC",
                             "/H0123456789ABCDEF.STT", "/H0123456789ABCDEF.SEND",
                             "/H0123456789ABCDEF.HOLD",
                             "/H0123456789ABCDEF.CLOSE", "/H0123456789ABCDEF.SYNC.TMP"}) {
        TEST_ASSERT_TRUE_MESSAGE(isMeetingDeletionFile(name, kId), name);
    }
    for (const char* name : {"/H0123456789ABCDE0_00001.WAV",
                             "/H0123456789ABCDEF0_00001.WAV",
                             "/H0123456789ABCDEF_00000.WAV",
                             "/H0123456789ABCDEF_000001.WAV",
                             "/H0123456789ABCDEF_00001.WAV.bak",
                             "/H0123456789ABCDEF.NOTES", "/H0123456789ABCDEF.DELETE",
                             "/H0123456789ABCDEF.RDEL",
                             "/H0123456789ABCDEF.RGONE",
                             "/elsewhere/H0123456789ABCDEF_00001.WAV",
                             "/../H0123456789ABCDEF_00001.WAV", "/REC0001.WAV"}) {
        TEST_ASSERT_FALSE_MESSAGE(isMeetingDeletionFile(name, kId), name);
    }
    TEST_ASSERT_FALSE(isMeetingDeletionFile("/H0123456789ABCDEF.META", "../"));
    TEST_ASSERT_FALSE(isMeetingDeletionFile("/H0123456789ABCDEF.META", "0123456789abcdef"));
}

void test_legacy_delete_removes_only_the_selected_unlocked_recording()
{
    FakeStore store;
    store.files["/REC0042.WaV"] = "selected";
    store.files["/REC0043.WAV"] = "neighbor";
    MeetingEntry meeting;
    meeting.legacy = true;
    meeting.sessionId = "REC0042.WaV";
    std::string error;

    for (const char* invalid : {"/REC0043.WAV", "//REC0042.WaV",
                                "/dir/REC0042.WaV", "/../REC0042.WaV"}) {
        meeting.filenames = {invalid};
        TEST_ASSERT_FALSE(deleteLegacyMeetingCore(store, meeting, error));
    }
    meeting.filenames = {"/REC0042.WaV"};
    store.locked = true;
    TEST_ASSERT_FALSE(deleteLegacyMeetingCore(store, meeting, error));
    store.locked = false;
    store.failLockRead = true;
    TEST_ASSERT_FALSE(deleteLegacyMeetingCore(store, meeting, error));
    TEST_ASSERT_TRUE(store.removals.empty());

    store.failLockRead = false;
    TEST_ASSERT_TRUE(deleteLegacyMeetingCore(store, meeting, error));
    TEST_ASSERT_FALSE(store.exists("/REC0042.WaV"));
    TEST_ASSERT_TRUE(store.exists("/REC0043.WAV"));
    TEST_ASSERT_EQUAL_UINT32(1, store.removals.size());
}

void test_torn_unpublished_temp_keeps_audio_and_later_confirmed_delete_retries()
{
    FakeStore store;
    store.files["/H0123456789ABCDEF_00001.WAV"] = "audio";
    store.tornMarker = true;
    std::string error;
    TEST_ASSERT_FALSE(deleteMeetingCore(store, kId, error));
    TEST_ASSERT_TRUE(store.exists("/H0123456789ABCDEF.DTMP"));
    TEST_ASSERT_FALSE(store.exists("/H0123456789ABCDEF.DELETE"));
    TEST_ASSERT_TRUE(store.removals.empty());
    TEST_ASSERT_TRUE(recoverMeetingDeletionsCore(store, error));
    TEST_ASSERT_TRUE(store.exists("/H0123456789ABCDEF_00001.WAV"));
    store.tornMarker = false;
    TEST_ASSERT_TRUE(deleteMeetingCore(store, kId, error));
    TEST_ASSERT_TRUE(store.files.empty());
}

void test_publish_failure_leaves_only_unpublished_intent_and_no_audio_removal()
{
    FakeStore store;
    store.files["/H0123456789ABCDEF_00001.WAV"] = "audio";
    store.failPublish = true;
    std::string error;
    TEST_ASSERT_FALSE(deleteMeetingCore(store, kId, error));
    TEST_ASSERT_TRUE(store.validTombstone("/H0123456789ABCDEF.DTMP"));
    TEST_ASSERT_FALSE(store.exists("/H0123456789ABCDEF.DELETE"));
    TEST_ASSERT_TRUE(store.removals.empty());
    TEST_ASSERT_TRUE(recoverMeetingDeletionsCore(store, error));
    TEST_ASSERT_TRUE(store.exists("/H0123456789ABCDEF_00001.WAV"));
    store.failPublish = false;
    TEST_ASSERT_TRUE(deleteMeetingCore(store, kId, error));
    TEST_ASSERT_TRUE(store.files.empty());
}

void test_published_intent_survives_ambiguous_rename_failure()
{
    FakeStore store;
    store.files["/H0123456789ABCDEF_00001.WAV"] = "audio";
    store.failAfterPublish = true;
    std::string error;
    TEST_ASSERT_FALSE(deleteMeetingCore(store, kId, error));
    TEST_ASSERT_TRUE(store.validTombstone("/H0123456789ABCDEF.DELETE"));
    TEST_ASSERT_TRUE(store.removals.empty());
    // Power loss in FAT rename may also leave the old temporary entry.
    store.files["/H0123456789ABCDEF.DTMP"] = kMeetingDeletionMarker;
    TEST_ASSERT_TRUE(isMeetingDeletionFile("/H0123456789ABCDEF.DTMP", kId));
    TEST_ASSERT_FALSE(isMeetingDeletionFile("/H0123456789ABCDE0.DTMP", kId));
    TEST_ASSERT_TRUE(recoverMeetingDeletionsCore(store, error));
    TEST_ASSERT_TRUE(store.files.empty());
}

void test_success_deletes_marker_last_and_preserves_neighbors_and_unknowns()
{
    FakeStore store;
    store.files["/H0123456789ABCDEF_00001.WAV"] = "audio";
    store.files["/H0123456789ABCDEF.META"] = "title";
    store.files["/H0123456789ABCDEF.SEND"] = "send\n";
    store.files["/H0123456789ABCDEF.HOLD"] = "hold\n";
    store.files["/H0123456789ABCDEF.RDEL"] = "delete\n";
    store.files["/H0123456789ABCDEF.RGONE"] = "deleted\n";
    store.files["/H0123456789ABCDE0_00001.WAV"] = "other audio";
    store.files["/H0123456789ABCDEF.NOTES"] = "unknown";
    std::string error;
    TEST_ASSERT_TRUE(deleteMeetingCore(store, kId, error));
    TEST_ASSERT_EQUAL_UINT32(4, store.files.size());
    TEST_ASSERT_TRUE(store.exists("/H0123456789ABCDE0_00001.WAV"));
    TEST_ASSERT_TRUE(store.exists("/H0123456789ABCDEF.NOTES"));
    TEST_ASSERT_TRUE(store.exists("/H0123456789ABCDEF.RDEL"));
    TEST_ASSERT_TRUE(store.exists("/H0123456789ABCDEF.RGONE"));
    TEST_ASSERT_EQUAL_STRING("/H0123456789ABCDEF.SEND", store.removals.front().c_str());
    TEST_ASSERT_EQUAL_STRING("/H0123456789ABCDEF.DELETE", store.removals.back().c_str());
    TEST_ASSERT_TRUE(deleteMeetingCore(store, kId, error));
    TEST_ASSERT_EQUAL_UINT32(4, store.files.size());
}

void test_partial_failure_keeps_tombstone_and_boot_recovery_finishes()
{
    FakeStore store;
    store.files["/H0123456789ABCDEF_00001.WAV"] = "first";
    store.files["/H0123456789ABCDEF_00002.WAV"] = "second";
    store.files["/H0123456789ABCDEF.DONE"] = "normal\n";
    store.failRemove = "/H0123456789ABCDEF_00002.WAV";
    std::string error;
    TEST_ASSERT_FALSE(deleteMeetingCore(store, kId, error));
    TEST_ASSERT_TRUE(store.validTombstone("/H0123456789ABCDEF.DELETE"));
    TEST_ASSERT_FALSE(store.exists("/H0123456789ABCDEF_00001.WAV"));
    store.failRemove.clear();
    TEST_ASSERT_TRUE(recoverMeetingDeletionsCore(store, error));
    TEST_ASSERT_TRUE(store.files.empty());
    TEST_ASSERT_TRUE(recoverMeetingDeletionsCore(store, error));
}

void test_no_audio_is_removed_without_a_durable_marker_or_when_locked()
{
    FakeStore store;
    store.files["/H0123456789ABCDEF_00001.WAV"] = "audio";
    std::string error;
    store.failMarker = true;
    TEST_ASSERT_FALSE(deleteMeetingCore(store, kId, error));
    TEST_ASSERT_TRUE(store.removals.empty());
    store.failMarker = false;
    store.locked = true;
    TEST_ASSERT_FALSE(deleteMeetingCore(store, kId, error));
    TEST_ASSERT_TRUE(store.removals.empty());
    TEST_ASSERT_FALSE(store.exists("/H0123456789ABCDEF.DELETE"));
    store.locked = false;
    store.files["/H0123456789ABCDEF.DELETE"] = "broken";
    TEST_ASSERT_FALSE(recoverMeetingDeletionsCore(store, error));
    TEST_ASSERT_TRUE(store.removals.empty());
}

void test_directory_error_retains_delete_intent()
{
    FakeStore store;
    store.files["/H0123456789ABCDEF_00001.WAV"] = "audio";
    store.failScan = true;
    std::string error;
    TEST_ASSERT_FALSE(deleteMeetingCore(store, kId, error));
    TEST_ASSERT_TRUE(store.validTombstone("/H0123456789ABCDEF.DELETE"));
    TEST_ASSERT_TRUE(store.exists("/H0123456789ABCDEF_00001.WAV"));
}

void test_tombstone_clear_failure_resumes_without_recreating_audio()
{
    FakeStore store;
    store.files["/H0123456789ABCDEF_00001.WAV"] = "audio";
    store.failRemove = "/H0123456789ABCDEF.DELETE";
    std::string error;
    TEST_ASSERT_FALSE(deleteMeetingCore(store, kId, error));
    TEST_ASSERT_EQUAL_UINT32(1, store.files.size());
    TEST_ASSERT_TRUE(store.validTombstone("/H0123456789ABCDEF.DELETE"));
    store.failRemove.clear();
    TEST_ASSERT_TRUE(recoverMeetingDeletionsCore(store, error));
    TEST_ASSERT_TRUE(store.files.empty());
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_scope_accepts_only_exact_owned_names);
    RUN_TEST(test_legacy_delete_removes_only_the_selected_unlocked_recording);
    RUN_TEST(test_success_deletes_marker_last_and_preserves_neighbors_and_unknowns);
    RUN_TEST(test_partial_failure_keeps_tombstone_and_boot_recovery_finishes);
    RUN_TEST(test_no_audio_is_removed_without_a_durable_marker_or_when_locked);
    RUN_TEST(test_directory_error_retains_delete_intent);
    RUN_TEST(test_tombstone_clear_failure_resumes_without_recreating_audio);
    RUN_TEST(test_torn_unpublished_temp_keeps_audio_and_later_confirmed_delete_retries);
    RUN_TEST(test_publish_failure_leaves_only_unpublished_intent_and_no_audio_removal);
    RUN_TEST(test_published_intent_survives_ambiguous_rename_failure);
    return UNITY_END();
}
