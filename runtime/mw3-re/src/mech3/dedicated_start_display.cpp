#include "mech3/dedicated_start_display.h"

#include "mech3/dedicated_lobby_view.h"

namespace mech3 {

void DedicatedStartDisplay::load(int32_t x, int32_t y) {
  constexpr int32_t kWarningHeight = 26, kWarningWeight = 700;
  constexpr uint32_t kWarningColor = 0x1e28ff;  // red, as 0xBBGGRR
  if (const ztwod::Handle font = ztwod::host().font_find("main_red")) line.set_font(font);
  warning.create_font("Lucida Console", kWarningHeight, kWarningWeight, 0, 0, 0, 2);
  warning.color_top = warning.color_bottom = kWarningColor;
  warning.shadow = 1;
  line.set_pos(x, y);
  warning.set_pos(x, y);
  hide();
}

void DedicatedStartDisplay::hide() {
  line.hide();
  warning.hide();
  warned_second_ = 0;
}

void DedicatedStartDisplay::update(const znet::DedicatedLobbyState& state) {
  const DedicatedStartLine start = dedicated_start_line(state);
  ztwod::Text& shown = start.is_warning ? warning : line;
  ztwod::Text& other = start.is_warning ? line : warning;
  other.hide();
  if (start.text.empty()) {
    shown.hide();
  } else {
    shown.set_text("%s", start.text.c_str());
    shown.show_for(-1.0f);
  }

  if (!start.is_warning) {
    warned_second_ = 0;
  } else if (start.seconds_left != 0 &&
             (warned_second_ == 0 || start.seconds_left < warned_second_)) {
    // Only downwards: a late message can set the time back a little.
    warned_second_ = start.seconds_left;
    ztwod::Host& host = ztwod::host();
    if (const int32_t sound = host.sound_find("menu_select")) host.sound_play(sound, 1.0f);
  }
}

}  // namespace mech3
