#pragma once

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <vector>

// Minimal host-only raster canvas used to execute the production renderers.
// It intentionally implements only the M5Canvas primitives those renderers use.
class M5Canvas {
public:
    M5Canvas(int width = 240, int height = 135)
        : width_(width), height_(height), clipX_(0), clipY_(0),
          clipWidth_(width), clipHeight_(height),
          pixels_(static_cast<std::size_t>(width * height), 0)
    {
    }

    int width() const { return width_; }
    int height() const { return height_; }

    void setClipRect(int x, int y, int width, int height)
    {
        clipX_ = std::max(0, x);
        clipY_ = std::max(0, y);
        const int right = std::min(width_, x + std::max(0, width));
        const int bottom = std::min(height_, y + std::max(0, height));
        clipWidth_ = std::max(0, right - clipX_);
        clipHeight_ = std::max(0, bottom - clipY_);
    }

    void clearClipRect() { setClipRect(0, 0, width_, height_); }

    void drawPixel(int x, int y, std::uint16_t color)
    {
        if (x < clipX_ || y < clipY_ || x >= clipX_ + clipWidth_ ||
            y >= clipY_ + clipHeight_ || x < 0 || y < 0 ||
            x >= width_ || y >= height_) {
            return;
        }
        pixels_[static_cast<std::size_t>(y * width_ + x)] = color;
    }

    void fillRect(int x, int y, int width, int height, std::uint16_t color)
    {
        const int left = std::max(x, clipX_);
        const int top = std::max(y, clipY_);
        const int right = std::min(x + std::max(0, width),
                                   clipX_ + clipWidth_);
        const int bottom = std::min(y + std::max(0, height),
                                    clipY_ + clipHeight_);
        for (int row = top; row < bottom; ++row) {
            for (int column = left; column < right; ++column) {
                drawPixel(column, row, color);
            }
        }
    }

    void drawFastHLine(int x, int y, int width, std::uint16_t color)
    {
        fillRect(x, y, width, 1, color);
    }

    void drawFastVLine(int x, int y, int height, std::uint16_t color)
    {
        fillRect(x, y, 1, height, color);
    }

    void drawRect(int x, int y, int width, int height, std::uint16_t color)
    {
        if (width <= 0 || height <= 0) return;
        drawFastHLine(x, y, width, color);
        drawFastHLine(x, y + height - 1, width, color);
        drawFastVLine(x, y, height, color);
        drawFastVLine(x + width - 1, y, height, color);
    }

    void drawLine(int x0, int y0, int x1, int y1, std::uint16_t color)
    {
        const int dx = std::abs(x1 - x0);
        const int stepX = x0 < x1 ? 1 : -1;
        const int dy = -std::abs(y1 - y0);
        const int stepY = y0 < y1 ? 1 : -1;
        int error = dx + dy;
        for (;;) {
            drawPixel(x0, y0, color);
            if (x0 == x1 && y0 == y1) break;
            const int doubled = error * 2;
            if (doubled >= dy) {
                error += dy;
                x0 += stepX;
            }
            if (doubled <= dx) {
                error += dx;
                y0 += stepY;
            }
        }
    }

    void fillCircle(int centerX, int centerY, int radius,
                    std::uint16_t color)
    {
        if (radius < 0) return;
        for (int y = -radius; y <= radius; ++y) {
            for (int x = -radius; x <= radius; ++x) {
                if (x * x + y * y <= radius * radius) {
                    drawPixel(centerX + x, centerY + y, color);
                }
            }
        }
    }

    void fillEllipse(int centerX, int centerY, int radiusX, int radiusY,
                     std::uint16_t color)
    {
        if (radiusX <= 0 || radiusY <= 0) return;
        const std::int64_t radiusXSquared =
            static_cast<std::int64_t>(radiusX) * radiusX;
        const std::int64_t radiusYSquared =
            static_cast<std::int64_t>(radiusY) * radiusY;
        const std::int64_t limit = radiusXSquared * radiusYSquared;
        for (int y = -radiusY; y <= radiusY; ++y) {
            for (int x = -radiusX; x <= radiusX; ++x) {
                const std::int64_t distance =
                    static_cast<std::int64_t>(x) * x * radiusYSquared +
                    static_cast<std::int64_t>(y) * y * radiusXSquared;
                if (distance <= limit) {
                    drawPixel(centerX + x, centerY + y, color);
                }
            }
        }
    }

    void fillRoundRect(int x, int y, int width, int height, int radius,
                       std::uint16_t color)
    {
        if (width <= 0 || height <= 0) return;
        radius = std::max(0, std::min(radius, std::min(width, height) / 2));
        if (radius == 0) {
            fillRect(x, y, width, height, color);
            return;
        }
        fillRect(x + radius, y, width - radius * 2, height, color);
        fillRect(x, y + radius, width, height - radius * 2, color);
        fillCircle(x + radius, y + radius, radius, color);
        fillCircle(x + width - radius - 1, y + radius, radius, color);
        fillCircle(x + radius, y + height - radius - 1, radius, color);
        fillCircle(x + width - radius - 1, y + height - radius - 1,
                   radius, color);
    }

    bool writePpm(const char* path) const
    {
        std::ofstream output(path, std::ios::binary);
        if (!output) return false;
        output << "P6\n" << width_ << ' ' << height_ << "\n255\n";
        for (std::uint16_t pixel : pixels_) {
            const unsigned char rgb[3] = {
                static_cast<unsigned char>(((pixel >> 11) & 0x1FU) * 255U /
                                           31U),
                static_cast<unsigned char>(((pixel >> 5) & 0x3FU) * 255U /
                                           63U),
                static_cast<unsigned char>((pixel & 0x1FU) * 255U / 31U),
            };
            output.write(reinterpret_cast<const char*>(rgb), sizeof(rgb));
        }
        return output.good();
    }

private:
    int width_;
    int height_;
    int clipX_;
    int clipY_;
    int clipWidth_;
    int clipHeight_;
    std::vector<std::uint16_t> pixels_;
};
