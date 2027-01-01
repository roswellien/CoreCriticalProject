// The player's performance monitor (#1262): the figures and the painted panel,
// without a GPU. The drawing step is checked by mw3ccvulkan_wsi_checks.
#include "frontend/core_critical/renderer/performance_monitor.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>

namespace {

using namespace mw34::performance;

int failures = 0;

#define TEST_CHECK(condition)                                                                      \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);              \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

bool near(double value, double expected) { return std::abs(value - expected) < 1e-6; }

void test_figures() {
    FrameWindow window;
    TEST_CHECK(window.metrics().samples == 0);
    double now = 100;
    window.sample(now);
    TEST_CHECK(window.metrics().samples == 0); // one time is not an interval yet
    for (int i = 0; i < 99; ++i)
        window.sample(now += .01);
    window.sample(now += .05);
    auto metrics = window.metrics();
    TEST_CHECK(metrics.samples == 100);
    TEST_CHECK(near(metrics.average_fps, 100 / 1.04) && near(metrics.average_ms, 10.4));
    TEST_CHECK(near(metrics.low_fps, 20) && near(metrics.high_fps, 100));
    // Repeated, backward and broken clock readings are no frames.
    window.sample(now);
    window.sample(now - 1);
    window.sample(std::numeric_limits<double>::infinity());
    TEST_CHECK(window.metrics().samples == 100);
    // 101 frames: the slowest 1% is two frames, averaged.
    window.sample(now += .02);
    TEST_CHECK(near(window.metrics().low_fps, 2 / .07));
}

void test_window_length() {
    FrameWindow window;
    double now = 0;
    window.sample(now);
    for (int i = 0; i < 1000; ++i)
        window.sample(now += .05);
    for (int i = 0; i < 1000; ++i)
        window.sample(now += .02);
    // Twenty seconds at 50 fps: none of the older 20 fps frames is left.
    const auto metrics = window.metrics();
    TEST_CHECK(metrics.samples >= 499 && metrics.samples <= 501);
    TEST_CHECK(near(metrics.low_fps, 50));
    // Not presenting for longer than the window is not a slow frame.
    window.sample(now += 11);
    TEST_CHECK(window.metrics().samples == 0);
    window.sample(now += .02);
    TEST_CHECK(near(window.metrics().average_fps, 50));
    // Neither is a short time minimized; the frames before it still count.
    window.interrupted();
    window.sample(now += 5);
    window.sample(now += .02);
    TEST_CHECK(window.metrics().samples == 2 && near(window.metrics().low_fps, 50));
    // After a long one, the first frame back must not show the old figures.
    window.interrupted();
    window.sample(now += 11);
    TEST_CHECK(window.metrics().samples == 0);
}

void test_text() {
    TEST_CHECK(format_metrics({}) == "AVG FPS: --  1% LOW: --  HIGH: --  FRAME: -- MS");
    const std::string text = format_metrics({143.24, 98.06, 201, 6.981, 500});
    TEST_CHECK(text == "AVG FPS: 143.2  1% LOW: 98.1  HIGH: 201.0  FRAME: 6.98 MS");
    // A character without a glyph would silently show as a gap.
    for (const char character : text + "0123456789-") {
        unsigned lit = 0;
        for (unsigned row = 0; row < kGlyphRows; ++row)
            lit += glyph_rows(character)[row] != 0;
        TEST_CHECK((lit != 0) == (character != ' '));
    }
}

unsigned text_pixels(const Panel &panel) {
    return unsigned(std::count(panel.pixels.begin(), panel.pixels.end(), kTextColor));
}

void test_panel() {
    const std::string text = format_metrics({143.2, 98.1, 201, 6.98, 500});
    const Panel at_1080 = paint_panel(text, 1920, 1080);
    const Panel at_2160 = paint_panel(text, 3840, 2160);
    // The same share of the picture at any size.
    TEST_CHECK(at_2160.width == 2 * at_1080.width && at_2160.height == 2 * at_1080.height);
    TEST_CHECK(text_pixels(at_1080) > 0 && text_pixels(at_2160) == 4 * text_pixels(at_1080));
    // Small, narrow and very wide windows: always whole panels inside the image.
    for (const auto &[width, height] : {std::pair{1u, 1u},
                                        {32u, 32u},
                                        {200u, 1000u},
                                        {640u, 480u},
                                        {1280u, 960u},
                                        {5120u, 1440u},
                                        {1080u, 1920u}}) {
        const Panel panel = paint_panel(text, width, height);
        TEST_CHECK(panel.width && panel.height);
        TEST_CHECK(panel.x + panel.width <= width && panel.y + panel.height <= height);
        TEST_CHECK(panel.pixels.size() == std::size_t(panel.width) * panel.height);
        // From the original's smallest screen up, no figure is cut off.
        if (width >= 640)
            TEST_CHECK(text_pixels(panel) % text_pixels(paint_panel(text, 640, 480)) == 0);
    }
    TEST_CHECK(paint_panel(text, 0, 480).pixels.empty() &&
               paint_panel("", 640, 480).pixels.empty());
}

void test_repaint() {
    Monitor monitor;
    TEST_CHECK(monitor.frame(1.00, 1280, 960)); // the first frame shows the panel at once
    TEST_CHECK(!monitor.frame(1.01, 1280, 960));
    TEST_CHECK(!monitor.frame(1.24, 1280, 960));
    TEST_CHECK(monitor.frame(1.25, 1280, 960));
    // A new output size needs a new panel without waiting for new figures.
    const unsigned small_height = monitor.panel().height;
    TEST_CHECK(small_height && text_pixels(monitor.panel()));
    TEST_CHECK(monitor.frame(1.26, 3840, 2160));
    TEST_CHECK(monitor.panel().height > small_height && text_pixels(monitor.panel()));
}

} // namespace

int main() {
    test_figures();
    test_window_length();
    test_text();
    test_panel();
    test_repaint();
    if (failures)
        return 1;
    std::puts("mw3performance_monitor_checks passed");
    return 0;
}
