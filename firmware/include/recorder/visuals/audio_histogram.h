#pragma once

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace cardputer_recorder {
namespace visuals {

constexpr std::size_t kAudioHistogramBarCount = 28;

struct AudioHistogramSnapshot {
    std::array<std::uint8_t, kAudioHistogramBarCount> rms{};
    std::array<std::uint8_t, kAudioHistogramBarCount> peaks{};
    std::uint8_t count = 0;
    bool clipping = false;
};

// Single-producer, multi-reader PCM level history. The producer only retains
// the RMS and peak of each submitted block; PCM data is never copied or kept.
class AudioHistogram {
public:
    AudioHistogram() { reset(); }

    void pushSamples(const std::int16_t* samples, std::size_t count)
    {
        if (samples == nullptr || count == 0) return;

        std::int64_t total = 0;
        bool clipping = false;
        for (std::size_t index = 0; index < count; ++index) {
            const std::int32_t sample = samples[index];
            total += sample;
            const std::int32_t magnitude = sample < 0 ? -sample : sample;
            if (magnitude >= kClippingThreshold) clipping = true;
        }

        const std::int32_t mean =
            static_cast<std::int32_t>(total / static_cast<std::int64_t>(count));
        std::uint64_t squaredTotal = 0;
        std::int32_t peakAmplitude = 0;
        for (std::size_t index = 0; index < count; ++index) {
            const std::int32_t centered =
                static_cast<std::int32_t>(samples[index]) - mean;
            const std::int32_t magnitude =
                centered < 0 ? -centered : centered;
            if (magnitude > peakAmplitude) peakAmplitude = magnitude;
            squaredTotal += static_cast<std::uint64_t>(
                static_cast<std::int64_t>(centered) * centered);
        }

        const float rmsAmplitude = std::sqrt(
            static_cast<float>(squaredTotal) / static_cast<float>(count));
        const std::uint8_t rawRms = amplitudeToLevel(rmsAmplitude);
        const std::uint8_t peak =
            amplitudeToLevel(static_cast<float>(peakAmplitude));

        // A fast attack and a short release suppress distracting one-frame
        // jumps while preserving the direction of the measured PCM level.
        if (writerCount_ == 0) {
            writerEnvelope_ = rawRms;
        } else if (rawRms >= writerEnvelope_) {
            writerEnvelope_ = static_cast<std::uint8_t>(
                (writerEnvelope_ + 3U * rawRms + 2U) / 4U);
        } else {
            writerEnvelope_ = static_cast<std::uint8_t>(
                (3U * writerEnvelope_ + rawRms + 2U) / 4U);
        }

        for (std::size_t index = 1; index < kAudioHistogramBarCount; ++index) {
            writerRms_[index - 1] = writerRms_[index];
            writerPeaks_[index - 1] = writerPeaks_[index];
        }
        writerRms_.back() = writerEnvelope_;
        writerPeaks_.back() = peak;
        if (writerCount_ < kAudioHistogramBarCount) ++writerCount_;

        publish(clipping);
    }

    // Call reset while the single producer is stopped.
    void reset()
    {
        writerRms_.fill(0);
        writerPeaks_.fill(0);
        writerCount_ = 0;
        writerEnvelope_ = 0;
        publish(false);
    }

    AudioHistogramSnapshot snapshot() const
    {
        AudioHistogramSnapshot result;
        // Three attempts keep UI reads bounded even if the audio task is
        // preempted halfway through publishing. Every field is atomic, so the
        // last collected result remains safe (at worst it blends two adjacent
        // 256 ms windows, which is acceptable for a visual meter).
        for (std::uint8_t attempt = 0; attempt < 3; ++attempt) {
            const std::uint32_t before =
                generation_.load(std::memory_order_acquire);

            for (std::size_t index = 0;
                 index < kAudioHistogramBarCount; ++index) {
                result.rms[index] =
                    publishedRms_[index].load(std::memory_order_relaxed);
                result.peaks[index] =
                    publishedPeaks_[index].load(std::memory_order_relaxed);
            }
            result.count = publishedCount_.load(std::memory_order_relaxed);
            result.clipping =
                publishedClipping_.load(std::memory_order_relaxed);

            std::atomic_thread_fence(std::memory_order_acquire);
            const std::uint32_t after =
                generation_.load(std::memory_order_acquire);
            if ((before & 1U) == 0U && after == before) {
                return result;
            }
        }
        return result;
    }

private:
    static constexpr std::int32_t kClippingThreshold = 32700;

    static std::uint8_t amplitudeToLevel(float amplitude)
    {
        if (amplitude <= 0.0F) return 0;
        const float dbfs = 20.0F * std::log10(amplitude / 32768.0F);
        float level = (dbfs + 60.0F) * (100.0F / 60.0F);
        if (level <= 0.0F) return 0;
        if (level >= 100.0F) return 100;
        return static_cast<std::uint8_t>(level + 0.5F);
    }

    void publish(bool clipping)
    {
        generation_.fetch_add(1U, std::memory_order_acq_rel);
        for (std::size_t index = 0;
             index < kAudioHistogramBarCount; ++index) {
            publishedRms_[index].store(writerRms_[index],
                                       std::memory_order_relaxed);
            publishedPeaks_[index].store(writerPeaks_[index],
                                         std::memory_order_relaxed);
        }
        publishedCount_.store(writerCount_, std::memory_order_relaxed);
        publishedClipping_.store(clipping, std::memory_order_relaxed);
        generation_.fetch_add(1U, std::memory_order_release);
    }

    std::array<std::uint8_t, kAudioHistogramBarCount> writerRms_{};
    std::array<std::uint8_t, kAudioHistogramBarCount> writerPeaks_{};
    std::uint8_t writerCount_ = 0;
    std::uint8_t writerEnvelope_ = 0;

    mutable std::array<std::atomic<std::uint8_t>,
                       kAudioHistogramBarCount>
        publishedRms_{};
    mutable std::array<std::atomic<std::uint8_t>,
                       kAudioHistogramBarCount>
        publishedPeaks_{};
    mutable std::atomic<std::uint8_t> publishedCount_{0};
    mutable std::atomic<bool> publishedClipping_{false};
    mutable std::atomic<std::uint32_t> generation_{0};
};

}  // namespace visuals
}  // namespace cardputer_recorder
