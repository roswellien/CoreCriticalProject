// #751 stage 1, the live view test build: its preview of the next step must be
// exactly what the step will compute. These tests pin the pieces against the
// step's own code.
#include <utility>

#include "check.h"
#include "gamez/zinput/zinput.h"

namespace {

// A mouse that hands out whole counts once, as SdlInput does: mouse_state
// consumes them, peek_mouse_motion only looks.
class PendingMouse final : public platform::Input {
 public:
  PendingMouse() : saved_(std::move(zin::state())) {
    zin::reset_state();
    zin::state().di = this;
    zin::state().mouse_open = true;
    zin::state().mouse_acquired = 1;
    zin::mouse_set_screen(640, 480);
  }
  ~PendingMouse() override { zin::state() = std::move(saved_); }
  bool open(Device) override { return true; }
  void close(Device) override {}
  int32_t acquire(Device) override { return 0; }
  int32_t unacquire(Device) override { return 0; }
  void set_cooperative_level(Device, uint32_t) override {}
  int32_t keyboard_data(platform::KeyEvent*, uint32_t* count) override { return *count = 0, 0; }
  int32_t joystick_state(platform::JoyState*) override { return kNotAcquired; }
  int32_t mouse_state(platform::MouseState* out) override {
    *out = platform::MouseState{};
    out->x = pending_x, out->y = pending_y;
    pending_x = pending_y = 0;
    return 0;
  }
  int32_t peek_mouse_motion(platform::MouseState* out) override {
    *out = platform::MouseState{};
    out->x = pending_x, out->y = pending_y;
    return 0;
  }
  int32_t pending_x = 0, pending_y = 0;

 private:
  zin::State saved_;
};

struct PeekCase {
  int32_t counts_x, counts_y;
  float accel, carried_x, carried_y;
};

}  // namespace

TEST(live_view_mouse_peek_matches_the_next_read_and_changes_nothing) {
  const PeekCase cases[] = {
      {0, 0, 1.3f, 0.0f, 0.0f},   {1, -1, 1.3f, 0.0f, 0.0f},   {1, 1, 0.6f, 0.0f, 0.0f},
      {1, 1, 0.6f, 0.5f, -0.5f},  {12, 0, 1.3f, 0.7f, 0.0f},   {-30, 4, 1.3f, -0.9f, 0.3f},
      {3, -7, 2.25f, 0.99f, -0.99f}, {0, 0, 1.3f, 0.95f, -0.95f},
  };
  for (const PeekCase& c : cases) {
    PendingMouse mouse;
    zin::State& s = zin::state();
    zin::mouse_set_accel(c.accel, c.accel);
    s.frac_x = c.carried_x, s.frac_y = c.carried_y;
    mouse.pending_x = c.counts_x, mouse.pending_y = c.counts_y;
    const zin::MouseInfo before = s.mouse;
    zin::MouseInfo first, second;
    zin::mouse_peek(&first);
    zin::mouse_peek(&second);
    // Nothing the next read depends on moved.
    EXPECT(s.frac_x == c.carried_x && s.frac_y == c.carried_y);
    EXPECT(s.mouse.x == before.x && s.mouse.dx == before.dx && s.mouse.fdx == before.fdx);
    EXPECT(mouse.pending_x == c.counts_x && mouse.pending_y == c.counts_y);
    zin::mouse_read(false);
    for (const zin::MouseInfo* peek : {&first, &second}) {
      EXPECT(peek->dx == s.mouse.dx && peek->dy == s.mouse.dy);
      EXPECT(peek->fdx == s.mouse.fdx && peek->fdy == s.mouse.fdy);
    }
  }
}

TEST(live_view_mouse_peek_is_zero_without_the_mouse) {
  PendingMouse mouse;
  mouse.pending_x = 5;
  zin::state().mouse_acquired = 0;
  zin::MouseInfo peek;
  zin::mouse_peek(&peek);
  EXPECT(peek.dx == 0 && peek.fdx == 0.0f);
  zin::state().mouse_acquired = 1;
  zin::state().mouse_open = false;
  zin::mouse_peek(&peek);
  EXPECT(peek.dx == 0 && peek.fdx == 0.0f);
}
