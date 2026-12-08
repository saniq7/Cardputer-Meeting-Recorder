#include <unity.h>

#include "recorder/app/playback_sequence.h"

using namespace cardputer_recorder;

void setUp() {}
void tearDown() {}

void test_selected_part_advances_to_meeting_end_without_wrapping()
{
    MeetingPlaybackSequence sequence;
    TEST_ASSERT_TRUE(sequence.begin(1, 4));
    TEST_ASSERT_EQUAL_UINT32(1, sequence.index());
    TEST_ASSERT_EQUAL_UINT32(4, sequence.count());
    TEST_ASSERT_TRUE(sequence.finish(PlaybackFinishReason::kEof));
    TEST_ASSERT_EQUAL_UINT32(2, sequence.index());
    TEST_ASSERT_TRUE(sequence.finish(PlaybackFinishReason::kEof));
    TEST_ASSERT_EQUAL_UINT32(3, sequence.index());
    TEST_ASSERT_FALSE(sequence.finish(PlaybackFinishReason::kEof));
    TEST_ASSERT_FALSE(sequence.active());
    TEST_ASSERT_FALSE(sequence.finish(PlaybackFinishReason::kEof));
}

void test_manual_stop_and_errors_cannot_start_next_part()
{
    MeetingPlaybackSequence sequence;
    TEST_ASSERT_TRUE(sequence.begin(0, 3));
    TEST_ASSERT_FALSE(sequence.finish(PlaybackFinishReason::kStopped));
    TEST_ASSERT_FALSE(sequence.active());
    TEST_ASSERT_FALSE(sequence.finish(PlaybackFinishReason::kEof));

    TEST_ASSERT_TRUE(sequence.begin(0, 3));
    TEST_ASSERT_FALSE(sequence.finish(PlaybackFinishReason::kError));
    TEST_ASSERT_FALSE(sequence.active());
    TEST_ASSERT_FALSE(sequence.finish(PlaybackFinishReason::kEof));
}

void test_single_part_and_final_part_complete_without_transition()
{
    MeetingPlaybackSequence sequence;
    TEST_ASSERT_TRUE(sequence.begin(0, 1));
    TEST_ASSERT_FALSE(sequence.finish(PlaybackFinishReason::kEof));
    TEST_ASSERT_TRUE(sequence.begin(4, 5));
    TEST_ASSERT_FALSE(sequence.finish(PlaybackFinishReason::kEof));
    TEST_ASSERT_FALSE(sequence.active());
}

void test_invalid_or_unbounded_playlist_clears_previous_intent()
{
    MeetingPlaybackSequence sequence;
    TEST_ASSERT_TRUE(sequence.begin(0, kMeetingCatalogMaxSegmentsPerEntry));
    TEST_ASSERT_FALSE(sequence.begin(0, kMeetingCatalogMaxSegmentsPerEntry + 1));
    TEST_ASSERT_FALSE(sequence.active());
    TEST_ASSERT_FALSE(sequence.begin(0, 0));
    TEST_ASSERT_FALSE(sequence.begin(2, 2));
    TEST_ASSERT_FALSE(sequence.finish(PlaybackFinishReason::kEof));
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_selected_part_advances_to_meeting_end_without_wrapping);
    RUN_TEST(test_manual_stop_and_errors_cannot_start_next_part);
    RUN_TEST(test_single_part_and_final_part_complete_without_transition);
    RUN_TEST(test_invalid_or_unbounded_playlist_clears_previous_intent);
    return UNITY_END();
}
