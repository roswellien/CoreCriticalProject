// The player's performance monitor (--cc-performance-monitor, #1262): figures
// for the last ten seconds of presented frames, painted as a small panel of
// text. No Vulkan here, so CTest checks it without a GPU; vk_scene.hpp copies
// the finished panel onto the presented image.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace mw34::performance {

struct Metrics {
    double average_fps{}, low_fps{}, high_fps{}, average_ms{};
    std::size_t samples{};
};

// Times between presented frames. Every time passed in is in seconds, from any
// steady clock.
class FrameWindow {
  public:
    void sample(double now) {
        if (!std::isfinite(now))
            return;
        while (!intervals_.empty() && now - intervals_.front().end >= kWindowSeconds)
            intervals_.pop_front();
        if (!started_) {
            previous_ = now;
            started_ = true;
            return;
        }
        const double seconds = now - previous_;
        if (seconds <= 0)
            return;
        previous_ = now;
        // Older than every figure shown, whatever the reason was.
        if (seconds > kWindowSeconds) {
            intervals_.clear();
            return;
        }
        intervals_.push_back({now, seconds});
        if (intervals_.size() > kMaxIntervals)
            intervals_.pop_front();
    }

    // Nothing was presented for a while on purpose (a minimized window): the
    // time up to the next frame is a pause, not a slow frame.
    void interrupted() { started_ = false; }

    Metrics metrics() const {
        if (intervals_.empty())
            return {};
        std::vector<double> slowest_first;
        slowest_first.reserve(intervals_.size());
        double total_seconds = 0;
        for (const auto &interval : intervals_) {
            total_seconds += interval.seconds;
            slowest_first.push_back(interval.seconds);
        }
        std::sort(slowest_first.begin(), slowest_first.end(), std::greater<double>());
        const double count = double(slowest_first.size());
        // The average of the slowest 1% of frames, at least one frame.
        const std::size_t slow_count = (slowest_first.size() + 99) / 100;
        double slow_seconds = 0;
        for (std::size_t i = 0; i < slow_count; ++i)
            slow_seconds += slowest_first[i];
        return {count / total_seconds, double(slow_count) / slow_seconds,
                1.0 / slowest_first.back(), total_seconds * 1000.0 / count, slowest_first.size()};
    }

  private:
    static constexpr double kWindowSeconds = 10.0;
    static constexpr std::size_t kMaxIntervals = 65536;
    struct Interval {
        double end, seconds;
    };
    std::deque<Interval> intervals_;
    double previous_{};
    bool started_{};
};

inline std::string format_metrics(const Metrics &metrics) {
    if (!metrics.samples)
        return "AVG FPS: --  1% LOW: --  HIGH: --  FRAME: -- MS";
    char text[128];
    std::snprintf(text, sizeof text, "AVG FPS: %.1f  1%% LOW: %.1f  HIGH: %.1f  FRAME: %.2f MS",
                  metrics.average_fps, metrics.low_fps, metrics.high_fps, metrics.average_ms);
    return text;
}

inline constexpr unsigned kGlyphColumns = 5, kGlyphRows = 7;

// Seven rows, top first; bit 4 is the left column. Only the characters
// format_metrics writes; anything else is a space.
inline const std::uint8_t *glyph_rows(char character) {
    struct Glyph {
        char character;
        std::uint8_t rows[kGlyphRows];
    };
    static constexpr Glyph kGlyphs[] = {{'0', {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}},
                                        {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}},
                                        {'2', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}},
                                        {'3', {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}},
                                        {'4', {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}},
                                        {'5', {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}},
                                        {'6', {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}},
                                        {'7', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}},
                                        {'8', {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}},
                                        {'9', {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}},
                                        {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
                                        {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},
                                        {'F', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}},
                                        {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}},
                                        {'H', {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
                                        {'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}},
                                        {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
                                        {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}},
                                        {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
                                        {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}},
                                        {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
                                        {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}},
                                        {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}},
                                        {'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A}},
                                        {'%', {0x19, 0x19, 0x02, 0x04, 0x08, 0x13, 0x13}},
                                        {':', {0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00}},
                                        {'.', {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C}},
                                        {'-', {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}}};
    static constexpr std::uint8_t kSpace[kGlyphRows]{};
    for (const auto &glyph : kGlyphs)
        if (glyph.character == character)
            return glyph.rows;
    return kSpace;
}

// Both colours read the same in BGRA and RGBA images (equal red and blue), so
// one panel suits every 8-bit output format.
inline constexpr std::uint32_t kTextColor = 0xffe0ffe0u, kPanelColor = 0xff101010u;

struct Panel {
    unsigned x{}, y{}, width{}, height{};
    std::vector<std::uint32_t> pixels; // rows top first, `width` apart
};

// The panel for an output image of this size, clipped to it. Text grows with
// the image height in whole steps, so its pixels stay sharp.
inline Panel paint_panel(std::string_view text, unsigned image_width, unsigned image_height) {
    Panel panel;
    if (text.empty() || !image_width || !image_height)
        return panel;
    constexpr unsigned kAdvance = kGlyphColumns + 1, kPadding = 3;
    const unsigned columns = unsigned(text.size()) * kAdvance - 1 + 2 * kPadding;
    const unsigned rows = kGlyphRows + 2 * kPadding;
    const unsigned scale_for_height = std::max(1u, (image_height + 270) / 540);
    const unsigned scale_for_width = std::max(1u, image_width / columns);
    const unsigned scale = std::min(scale_for_height, scale_for_width);
    panel.width = std::min(columns * scale, image_width);
    panel.height = std::min(rows * scale, image_height);
    // Centred just below the compass, between the radar and the weapon list. The
    // screen edges belong to the off-screen target arrow.
    panel.x = (image_width - panel.width) / 2;
    panel.y = std::min(image_height * 9 / 100, image_height - panel.height);
    panel.pixels.assign(std::size_t(panel.width) * panel.height, kPanelColor);
    for (unsigned y = 0; y < panel.height; ++y) {
        const unsigned row = y / scale;
        if (row < kPadding || row >= kPadding + kGlyphRows)
            continue;
        for (unsigned x = 0; x < panel.width; ++x) {
            const unsigned column = x / scale;
            if (column < kPadding || column >= columns - kPadding)
                continue;
            const unsigned character = (column - kPadding) / kAdvance;
            const unsigned glyph_column = (column - kPadding) % kAdvance;
            if (glyph_column >= kGlyphColumns)
                continue;
            const std::uint8_t bits = glyph_rows(text[character])[row - kPadding];
            if (bits & (0x10u >> glyph_column))
                panel.pixels[std::size_t(y) * panel.width + x] = kTextColor;
        }
    }
    return panel;
}

// One session's monitor: samples every presented frame and repaints four times
// a second, so the figures can be read.
class Monitor {
  public:
    // True when the panel changed and must be uploaded again.
    bool frame(double now, unsigned image_width, unsigned image_height) {
        window_.sample(now);
        const bool resized = image_width != image_width_ || image_height != image_height_;
        const bool text_due = !painted_ || now - painted_at_ >= kRepaintSeconds;
        if (!resized && !text_due)
            return false;
        if (text_due) {
            text_ = format_metrics(window_.metrics());
            painted_at_ = now;
            painted_ = true;
        }
        image_width_ = image_width;
        image_height_ = image_height;
        panel_ = paint_panel(text_, image_width, image_height);
        return true;
    }
    void interrupted() { window_.interrupted(); }
    const Panel &panel() const { return panel_; }

  private:
    static constexpr double kRepaintSeconds = 0.25;
    FrameWindow window_;
    Panel panel_;
    std::string text_;
    double painted_at_{};
    bool painted_{};
    unsigned image_width_{}, image_height_{};
};

} // namespace mw34::performance
