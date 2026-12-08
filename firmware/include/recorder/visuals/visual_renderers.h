#pragma once

#include <M5Unified.h>

#include <cstdint>

#include "recorder/visuals/audio_histogram.h"

namespace cardputer_recorder {
namespace visuals {

struct VisualRect {
    constexpr VisualRect(std::int16_t xValue = 0,
                         std::int16_t yValue = 0,
                         std::int16_t widthValue = 0,
                         std::int16_t heightValue = 0)
        : x(xValue), y(yValue), width(widthValue), height(heightValue)
    {
    }

    std::int16_t x;
    std::int16_t y;
    std::int16_t width;
    std::int16_t height;
};

void drawRecordingHistogram(M5Canvas& canvas,
                            const AudioHistogramSnapshot& snapshot,
                            VisualRect rect);

// Stateless, deterministic animation intended for a roughly 4 FPS refresh.
// The mascot is an original pocket recorder robot; it uses no external asset.
void drawIdleMascot(M5Canvas& canvas, std::uint32_t nowMs,
                    std::uint8_t batteryPercent, bool batteryValid,
                    VisualRect rect);

}  // namespace visuals
}  // namespace cardputer_recorder
