#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>

#include "recorder/visuals/audio_histogram.h"
#include "recorder/visuals/visual_renderers.h"

namespace {

constexpr double kPi = 3.14159265358979323846;

void addMeasuredPreviewBlocks(
    cardputer_recorder::visuals::AudioHistogram& histogram)
{
    constexpr std::size_t kSamplesPerBlock = 4096;
    constexpr double kSampleRate = 16000.0;
    const int amplitudes[] = {
        0, 180, 300, 520, 900, 1700, 3900, 7600,
        4300, 2300, 900, 500, 2800, 8500, 12500, 6300,
        2600, 800, 300, 1400, 4200, 9800, 15200, 11000,
        5100, 1700, 600, 32767,
    };
    std::array<std::int16_t, kSamplesPerBlock> samples{};
    std::uint64_t sampleOffset = 0;

    for (std::size_t block = 0;
         block < cardputer_recorder::visuals::kAudioHistogramBarCount;
         ++block) {
        for (std::size_t index = 0; index < samples.size(); ++index) {
            if (block + 1 ==
                cardputer_recorder::visuals::kAudioHistogramBarCount) {
                samples[index] = index % 2 == 0 ? 32767 : -32767;
                continue;
            }
            const double time =
                static_cast<double>(sampleOffset + index) / kSampleRate;
            const double waveform =
                std::sin(2.0 * kPi * 173.0 * time) * 0.78 +
                std::sin(2.0 * kPi * 346.0 * time) * 0.22;
            samples[index] = static_cast<std::int16_t>(
                waveform * static_cast<double>(amplitudes[block]));
        }
        sampleOffset += samples.size();
        histogram.pushSamples(samples.data(), samples.size());
    }
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc != 3) {
        std::fprintf(stderr,
                     "usage: visual-preview HISTOGRAM.ppm MASCOT.ppm\n");
        return 2;
    }

    cardputer_recorder::visuals::AudioHistogram histogram;
    addMeasuredPreviewBlocks(histogram);

    M5Canvas histogramCanvas(240, 135);
    cardputer_recorder::visuals::drawRecordingHistogram(
        histogramCanvas, histogram.snapshot(), {8, 28, 224, 96});

    M5Canvas mascotCanvas(240, 135);
    cardputer_recorder::visuals::drawIdleMascot(
        mascotCanvas, 2400, 73, true, {0, 24, 240, 111});

    if (!histogramCanvas.writePpm(argv[1]) ||
        !mascotCanvas.writePpm(argv[2])) {
        std::fprintf(stderr, "failed to write preview\n");
        return 1;
    }
    return 0;
}
