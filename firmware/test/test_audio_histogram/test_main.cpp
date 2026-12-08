#include <unity.h>

#include <array>
#include <cstdint>

#include "recorder/visuals/audio_histogram.h"

using cardputer_recorder::visuals::AudioHistogram;
using cardputer_recorder::visuals::kAudioHistogramBarCount;

namespace {

std::array<std::int16_t, 256> alternating(std::int16_t amplitude)
{
    std::array<std::int16_t, 256> samples{};
    for (std::size_t index = 0; index < samples.size(); ++index) {
        samples[index] = index % 2 == 0 ? amplitude : -amplitude;
    }
    return samples;
}

std::uint8_t measuredLevel(std::int16_t amplitude)
{
    AudioHistogram histogram;
    const auto samples = alternating(amplitude);
    histogram.pushSamples(samples.data(), samples.size());
    return histogram.snapshot().rms.back();
}

}  // namespace

void test_silence_stays_at_zero()
{
    AudioHistogram histogram;
    const std::array<std::int16_t, 256> silence{};

    histogram.pushSamples(silence.data(), silence.size());
    const auto snapshot = histogram.snapshot();

    TEST_ASSERT_EQUAL_UINT8(1, snapshot.count);
    TEST_ASSERT_EQUAL_UINT8(0, snapshot.rms.back());
    TEST_ASSERT_EQUAL_UINT8(0, snapshot.peaks.back());
    TEST_ASSERT_FALSE(snapshot.clipping);
}

void test_rms_level_is_monotonic_with_pcm_amplitude()
{
    const std::uint8_t quiet = measuredLevel(256);
    const std::uint8_t speech = measuredLevel(2048);
    const std::uint8_t loud = measuredLevel(8192);

    TEST_ASSERT_LESS_THAN_UINT8(speech, quiet);
    TEST_ASSERT_LESS_THAN_UINT8(loud, speech);
    TEST_ASSERT_GREATER_THAN_UINT8(0, quiet);
}

void test_dc_offset_is_removed_from_rms()
{
    AudioHistogram histogram;
    std::array<std::int16_t, 256> offset{};
    offset.fill(12000);

    histogram.pushSamples(offset.data(), offset.size());
    const auto snapshot = histogram.snapshot();

    TEST_ASSERT_EQUAL_UINT8(0, snapshot.rms.back());
    TEST_ASSERT_EQUAL_UINT8(0, snapshot.peaks.back());
}

void test_clipping_tracks_the_latest_pcm_block()
{
    AudioHistogram histogram;
    auto clipped = alternating(32767);
    auto safe = alternating(12000);

    histogram.pushSamples(clipped.data(), clipped.size());
    TEST_ASSERT_TRUE(histogram.snapshot().clipping);

    histogram.pushSamples(safe.data(), safe.size());
    TEST_ASSERT_FALSE(histogram.snapshot().clipping);
}

void test_history_keeps_latest_28_real_windows()
{
    AudioHistogram histogram;
    for (std::size_t index = 0;
         index < kAudioHistogramBarCount + 4; ++index) {
        const auto samples = alternating(
            static_cast<std::int16_t>(512 + index * 120));
        histogram.pushSamples(samples.data(), samples.size());
    }
    const auto snapshot = histogram.snapshot();

    TEST_ASSERT_EQUAL_UINT8(kAudioHistogramBarCount, snapshot.count);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT8(snapshot.rms.front(),
                                       snapshot.rms.back());
}

void test_values_are_bounded_and_reset_clears_history()
{
    AudioHistogram histogram;
    const auto samples = alternating(32767);
    histogram.pushSamples(samples.data(), samples.size());
    auto snapshot = histogram.snapshot();
    for (std::size_t index = 0; index < kAudioHistogramBarCount; ++index) {
        TEST_ASSERT_LESS_OR_EQUAL_UINT8(100, snapshot.rms[index]);
        TEST_ASSERT_LESS_OR_EQUAL_UINT8(100, snapshot.peaks[index]);
    }

    histogram.reset();
    snapshot = histogram.snapshot();
    TEST_ASSERT_EQUAL_UINT8(0, snapshot.count);
    TEST_ASSERT_FALSE(snapshot.clipping);
    for (std::size_t index = 0; index < kAudioHistogramBarCount; ++index) {
        TEST_ASSERT_EQUAL_UINT8(0, snapshot.rms[index]);
        TEST_ASSERT_EQUAL_UINT8(0, snapshot.peaks[index]);
    }
}

void test_empty_input_does_not_add_a_window()
{
    AudioHistogram histogram;
    histogram.pushSamples(nullptr, 0);
    TEST_ASSERT_EQUAL_UINT8(0, histogram.snapshot().count);
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_silence_stays_at_zero);
    RUN_TEST(test_rms_level_is_monotonic_with_pcm_amplitude);
    RUN_TEST(test_dc_offset_is_removed_from_rms);
    RUN_TEST(test_clipping_tracks_the_latest_pcm_block);
    RUN_TEST(test_history_keeps_latest_28_real_windows);
    RUN_TEST(test_values_are_bounded_and_reset_clears_history);
    RUN_TEST(test_empty_input_does_not_add_a_window);
    return UNITY_END();
}
