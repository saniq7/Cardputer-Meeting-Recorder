#include <unity.h>

#include "recorder/app/meeting_views.h"

using namespace cardputer_recorder;

void test_delivery_status_tracks_server_and_hermes_separately()
{
    MeetingStatusFacts facts;
    facts.done = true;
    facts.segmentCount = 2;
    TEST_ASSERT_EQUAL_INT(static_cast<int>(MeetingStatus::kLocal),
                          static_cast<int>(meetingStatus(facts)));

    facts.acknowledgedCount = 1;
    TEST_ASSERT_EQUAL_INT(static_cast<int>(MeetingStatus::kPartial),
                          static_cast<int>(meetingStatus(facts)));

    facts.acknowledgedCount = 2;
    TEST_ASSERT_EQUAL_INT(static_cast<int>(MeetingStatus::kPartial),
                          static_cast<int>(meetingStatus(facts)));

    facts.activeNexara = true;
    TEST_ASSERT_EQUAL_INT(static_cast<int>(MeetingStatus::kNexara),
                          static_cast<int>(meetingStatus(facts)));

    facts.activeNexara = false;
    facts.synced = true;
    TEST_ASSERT_EQUAL_INT(static_cast<int>(MeetingStatus::kServer),
                          static_cast<int>(meetingStatus(facts)));

    facts.hermes = true;
    TEST_ASSERT_EQUAL_INT(static_cast<int>(MeetingStatus::kHermes),
                          static_cast<int>(meetingStatus(facts)));
}

void test_incomplete_and_error_states_take_precedence()
{
    MeetingStatusFacts facts;
    facts.done = true;
    facts.synced = true;
    facts.hermes = true;
    facts.recovered = true;
    TEST_ASSERT_EQUAL_INT(static_cast<int>(MeetingStatus::kHermes),
                          static_cast<int>(meetingStatus(facts)));

    facts.hermes = false;
    facts.synced = false;
    TEST_ASSERT_EQUAL_INT(static_cast<int>(MeetingStatus::kRecovery),
                          static_cast<int>(meetingStatus(facts)));
    facts.partial = true;
    TEST_ASSERT_EQUAL_INT(static_cast<int>(MeetingStatus::kPartial),
                          static_cast<int>(meetingStatus(facts)));

    facts.activeError = true;
    TEST_ASSERT_EQUAL_INT(static_cast<int>(MeetingStatus::kError),
                          static_cast<int>(meetingStatus(facts)));
}

void test_remote_delete_status_overrides_old_delivery_markers()
{
    MeetingStatusFacts facts;
    facts.synced = true;
    facts.hermes = true;
    facts.remoteDeletePending = true;
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(MeetingStatus::kRemoteDeletePending),
        static_cast<int>(meetingStatus(facts)));
    TEST_ASSERT_EQUAL_STRING("DELETE",
                             meetingStatusText(meetingStatus(facts)));

    facts.remoteDeleted = true;
    TEST_ASSERT_EQUAL_INT(static_cast<int>(MeetingStatus::kRemoteDeleted),
                          static_cast<int>(meetingStatus(facts)));
    TEST_ASSERT_EQUAL_STRING("DELETED",
                             meetingStatusText(meetingStatus(facts)));

    facts.remoteDeleted = false;
    facts.remoteDeletePending = false;
    facts.hermes = false;
    facts.synced = false;
    facts.localOnly = true;
    TEST_ASSERT_EQUAL_INT(static_cast<int>(MeetingStatus::kLocalOnly),
                          static_cast<int>(meetingStatus(facts)));
    TEST_ASSERT_EQUAL_STRING("ON DEVICE",
                             meetingStatusText(meetingStatus(facts)));
}

void test_legacy_and_missing_metadata_have_honest_labels()
{
    MeetingStatusFacts facts;
    facts.legacy = true;
    facts.synced = true;
    TEST_ASSERT_EQUAL_INT(static_cast<int>(MeetingStatus::kLocal),
                          static_cast<int>(meetingStatus(facts)));
    TEST_ASSERT_EQUAL_STRING("LOCAL",
                             meetingStatusText(meetingStatus(facts)));

    TEST_ASSERT_EQUAL_STRING(
        "Planning",
        meetingFallbackTitle("Planning", "0123456789ABCDEF", 4).c_str());
    TEST_ASSERT_EQUAL_STRING(
        "Meeting #4",
        meetingFallbackTitle("", "0123456789ABCDEF", 4).c_str());
    TEST_ASSERT_EQUAL_STRING(
        "Session ABCDEF",
        meetingFallbackTitle("", "0123456789ABCDEF", 0).c_str());
    TEST_ASSERT_EQUAL_STRING("#4", meetingSequenceLabel(4).c_str());
    TEST_ASSERT_EQUAL_STRING("NO DATE", meetingSequenceLabel(0).c_str());
}

void test_moscow_date_label_applies_utc_plus_three_across_midnight()
{
    TEST_ASSERT_EQUAL_STRING(
        "02.01 01:30 MSK",
        meetingMoscowDateLabel(1704148200ULL).c_str());
    TEST_ASSERT_EQUAL_STRING("", meetingMoscowDateLabel(0).c_str());
}

void test_home_tiles_wrap_as_a_two_by_two_grid()
{
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(HomeTile::kMeetings),
        static_cast<int>(moveHomeTile(HomeTile::kRecord, -1, 0)));
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(HomeTile::kWifi),
        static_cast<int>(moveHomeTile(HomeTile::kRecord, 0, -1)));
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(HomeTile::kSettings),
        static_cast<int>(moveHomeTile(HomeTile::kMeetings, 0, 1)));
}

void test_action_menu_wraps_without_invalid_indexes()
{
    TEST_ASSERT_EQUAL_UINT32(3, moveMenuSelection(0, -1, 4));
    TEST_ASSERT_EQUAL_UINT32(0, moveMenuSelection(3, 1, 4));
    TEST_ASSERT_EQUAL_UINT32(0, moveMenuSelection(99, 1, 0));
}

void test_destructive_actions_never_fall_back_to_selected_index()
{
    std::vector<MeetingEntry> meetings(3);
    meetings[0].sessionId = "OLD";
    meetings[1].sessionId = "NEW";
    meetings[2].sessionId = "NEXT";
    TEST_ASSERT_EQUAL_UINT32(1, findExactMeetingIndex(meetings, "NEW"));
    TEST_ASSERT_EQUAL_UINT32(meetings.size(),
                             findExactMeetingIndex(meetings, "MISSING"));
    TEST_ASSERT_EQUAL_UINT32(meetings.size(),
                             findExactMeetingIndex(meetings, ""));
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_delivery_status_tracks_server_and_hermes_separately);
    RUN_TEST(test_incomplete_and_error_states_take_precedence);
    RUN_TEST(test_remote_delete_status_overrides_old_delivery_markers);
    RUN_TEST(test_legacy_and_missing_metadata_have_honest_labels);
    RUN_TEST(test_moscow_date_label_applies_utc_plus_three_across_midnight);
    RUN_TEST(test_home_tiles_wrap_as_a_two_by_two_grid);
    RUN_TEST(test_action_menu_wraps_without_invalid_indexes);
    RUN_TEST(test_destructive_actions_never_fall_back_to_selected_index);
    return UNITY_END();
}
