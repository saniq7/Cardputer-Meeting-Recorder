#include "recorder/visuals/visual_renderers.h"

#include <algorithm>

namespace cardputer_recorder {
namespace visuals {
namespace {

constexpr std::uint16_t rgb332(std::uint8_t color)
{
    return static_cast<std::uint16_t>(
        (((color >> 5) & 0x07U) * 31U / 7U << 11) |
        (((color >> 2) & 0x07U) * 63U / 7U << 5) |
        ((color & 0x03U) * 31U / 3U));
}

constexpr std::uint16_t kBackground = rgb332(0x01);
constexpr std::uint16_t kPanel = rgb332(0x2D);
constexpr std::uint16_t kMuted = rgb332(0x5D);
constexpr std::uint16_t kCyan = rgb332(0x1F);
constexpr std::uint16_t kYellow = rgb332(0xFC);
constexpr std::uint16_t kRed = rgb332(0xE0);
constexpr std::uint16_t kWhite = rgb332(0xFF);

struct CanvasRect {
    int x;
    int y;
    int width;
    int height;
};

CanvasRect boundedRect(M5Canvas& canvas, VisualRect rect)
{
    const int left = std::max(0, static_cast<int>(rect.x));
    const int top = std::max(0, static_cast<int>(rect.y));
    const int requestedRight =
        static_cast<int>(rect.x) + std::max(0, static_cast<int>(rect.width));
    const int requestedBottom =
        static_cast<int>(rect.y) + std::max(0, static_cast<int>(rect.height));
    const int right = std::min(static_cast<int>(canvas.width()),
                               requestedRight);
    const int bottom = std::min(static_cast<int>(canvas.height()),
                                requestedBottom);
    return {left, top, std::max(0, right - left),
            std::max(0, bottom - top)};
}

int triangleWave(std::uint32_t step, int halfSpan)
{
    const int period = halfSpan * 2;
    const int phase = static_cast<int>(step % period);
    return phase < halfSpan ? phase : period - phase;
}

void drawBattery(M5Canvas& canvas, const CanvasRect& rect,
                 std::uint8_t percent, bool valid)
{
    if (rect.width < 34 || rect.height < 16) return;
    const int x = rect.x + rect.width - 27;
    const int y = rect.y + 7;
    canvas.drawRect(x, y, 20, 9, kMuted);
    canvas.fillRect(x + 20, y + 3, 2, 3, kMuted);
    if (!valid) {
        canvas.drawLine(x + 3, y + 6, x + 16, y + 2, kMuted);
        return;
    }
    const int boundedPercent = std::min(100, static_cast<int>(percent));
    const int fill = 16 * boundedPercent / 100;
    const std::uint16_t color = boundedPercent <= 15 ? kRed : kCyan;
    if (fill > 0) canvas.fillRect(x + 2, y + 2, fill, 5, color);
}

}  // namespace

void drawRecordingHistogram(M5Canvas& canvas,
                            const AudioHistogramSnapshot& snapshot,
                            VisualRect requestedRect)
{
    const CanvasRect rect = boundedRect(canvas, requestedRect);
    if (rect.width <= 0 || rect.height <= 0) return;

    canvas.setClipRect(rect.x, rect.y, rect.width, rect.height);
    canvas.fillRect(rect.x, rect.y, rect.width, rect.height, kBackground);

    const int chartTop = rect.y + 3;
    const int chartBottom = rect.y + rect.height - 3;
    const int chartHeight = std::max(1, chartBottom - chartTop);
    for (int line = 1; line <= 3; ++line) {
        const int y = chartBottom - chartHeight * line / 4;
        for (int x = rect.x + 1; x < rect.x + rect.width; x += 4) {
            canvas.drawPixel(x, y, kPanel);
        }
    }

    const std::size_t activeCount = std::min<std::size_t>(
        snapshot.count, kAudioHistogramBarCount);
    const std::size_t firstActive = kAudioHistogramBarCount - activeCount;
    for (std::size_t index = 0;
         index < kAudioHistogramBarCount; ++index) {
        const int slotLeft = rect.x +
            static_cast<int>(index * rect.width / kAudioHistogramBarCount);
        const int slotRight = rect.x + static_cast<int>(
            (index + 1) * rect.width / kAudioHistogramBarCount);
        const int barWidth = std::max(1, slotRight - slotLeft - 1);
        if (index < firstActive || snapshot.rms[index] == 0) {
            canvas.fillRect(slotLeft, chartBottom - 1, barWidth, 2, kPanel);
            continue;
        }

        const int level = std::min(100, static_cast<int>(snapshot.rms[index]));
        const int barHeight = std::max(2, chartHeight * level / 100);
        const std::uint16_t color = level >= 85
                                        ? kRed
                                        : (level >= 65 ? kYellow : kCyan);
        canvas.fillRoundRect(slotLeft, chartBottom - barHeight, barWidth,
                             barHeight, std::min(2, barWidth / 2), color);

        const int peakLevel = std::min(
            100, std::max(level, static_cast<int>(snapshot.peaks[index])));
        const int peakY = chartBottom - chartHeight * peakLevel / 100;
        canvas.drawFastHLine(slotLeft, peakY, barWidth, kWhite);
    }

    if (snapshot.clipping && rect.width >= 12 && rect.height >= 12) {
        const int x = rect.x + rect.width - 8;
        const int y = rect.y + 7;
        canvas.fillCircle(x, y, 5, kRed);
        canvas.drawFastVLine(x, y - 3, 4, kWhite);
        canvas.drawPixel(x, y + 3, kWhite);
    }
    canvas.clearClipRect();
}

void drawIdleMascot(M5Canvas& canvas, std::uint32_t nowMs,
                    std::uint8_t batteryPercent, bool batteryValid,
                    VisualRect requestedRect)
{
    const CanvasRect rect = boundedRect(canvas, requestedRect);
    if (rect.width <= 0 || rect.height <= 0) return;

    canvas.setClipRect(rect.x, rect.y, rect.width, rect.height);
    canvas.fillRect(rect.x, rect.y, rect.width, rect.height, kBackground);

    const std::uint32_t slowFrame = nowMs / 240U;
    const int drift = triangleWave(slowFrame, 16) - 8;
    const int breathSequence[] = {0, 1, 1, 0, -1, -1};
    const int breath = breathSequence[(nowMs / 420U) % 6U];
    const bool blink = (nowMs % 6200U) < 240U;

    // Sparse deterministic pixels keep the screen alive without pretending
    // to visualize microphone data.
    const int starXs[] = {12, 39, 70, 173, 202, 224};
    const int starYs[] = {25, 69, 38, 31, 78, 51};
    for (int index = 0; index < 6; ++index) {
        if (((slowFrame / 3U) + index) % 3U == 0U) continue;
        const int x = rect.x + starXs[index] * rect.width / 240;
        const int y = rect.y + starYs[index] * rect.height / 111;
        canvas.drawPixel(x, y, index % 2 == 0 ? kMuted : kPanel);
    }

    drawBattery(canvas, rect, batteryPercent, batteryValid);

    if (rect.width >= 68 && rect.height >= 64) {
        int centerX = rect.x + rect.width / 2 + drift;
        const int minCenterX = rect.x + 31;
        const int maxCenterX = rect.x + rect.width - 31;
        centerX = std::max(minCenterX, std::min(maxCenterX, centerX));
        const int bodyY = rect.y + rect.height / 2 - 14 + breath;

        canvas.fillEllipse(centerX, bodyY + 42, 25, 4, kPanel);

        // Antenna and a tiny recorder light.
        canvas.fillRect(centerX - 1, bodyY - 13, 3, 8, kMuted);
        canvas.fillRect(centerX - 5, bodyY - 17, 11, 5, kPanel);
        canvas.fillRect(centerX - 2, bodyY - 16, 5, 3, kRed);

        // Ears, case, and face are drawn in chunky pixel shapes so the
        // character remains legible on the 240x135 display.
        canvas.fillRect(centerX - 29, bodyY + 2, 6, 20, kPanel);
        canvas.fillRect(centerX + 24, bodyY + 2, 6, 20, kPanel);
        canvas.fillRoundRect(centerX - 24, bodyY - 6, 49, 42, 8, kMuted);
        canvas.fillRoundRect(centerX - 20, bodyY - 2, 41, 24, 5, kBackground);

        if (blink) {
            canvas.fillRect(centerX - 13, bodyY + 8, 8, 2, kCyan);
            canvas.fillRect(centerX + 6, bodyY + 8, 8, 2, kCyan);
        } else {
            canvas.fillRect(centerX - 12, bodyY + 5, 6, 7, kCyan);
            canvas.fillRect(centerX + 7, bodyY + 5, 6, 7, kCyan);
            canvas.drawPixel(centerX - 10, bodyY + 6, kWhite);
            canvas.drawPixel(centerX + 9, bodyY + 6, kWhite);
        }
        canvas.drawFastHLine(centerX - 5, bodyY + 16, 11, kMuted);
        canvas.drawPixel(centerX - 6, bodyY + 15, kMuted);
        canvas.drawPixel(centerX + 6, bodyY + 15, kMuted);

        // Three measured-looking slots identify it as a pocket recorder,
        // without showing fake live audio while the device is idle.
        canvas.fillRect(centerX - 9, bodyY + 26, 4, 6, kPanel);
        canvas.fillRect(centerX - 2, bodyY + 24, 4, 8, kPanel);
        canvas.fillRect(centerX + 5, bodyY + 27, 4, 5, kPanel);

        const int footLift = (slowFrame / 2U) % 2U;
        canvas.fillRect(centerX - 17, bodyY + 36 - footLift, 12, 4, kMuted);
        canvas.fillRect(centerX + 6, bodyY + 35 + footLift, 12, 4, kMuted);
    }

    canvas.clearClipRect();
}

}  // namespace visuals
}  // namespace cardputer_recorder
