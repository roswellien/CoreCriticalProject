// mech3's controls setup on the real zInput map, and the fixes the
// differential test cannot reach (the original crashes or hangs there).
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "check.h"
#include "frontend/sdl/input_bindings.h"
#include "gamez/zutil/zfix.h"
#include "gamez/zinput/zinput.h"
#include "gamez/zreader/zreader.h"
#include "gamez/zutil/zfix.h"
#include "gamez/zutil/zutl_path.h"
#include "mech3/controls_cfg.h"
#include "mech3/mech.h"
#include "mech3/mech_control.h"
#include "gamez/zutil/zutl_reg.h"
#include "platform/reg_file.h"

namespace {
const std::string kDir = std::string(MW3_TEST_TMP) + "/test_controls";

void fresh() {
  zin::init(0xa7, "DefaultCmdMap");
  mech3::controls_setup() = mech3::ControlsSetup{};
  mech3::controls_setup_calls() = mech3::ControlsSetupCalls{};
  mech3::axis_table() = mech3::AxisTable{};
  zutl::mounts().read.clear();
  zutl::set_write_dir(kDir);
}

void write(const char* path, const std::string& text) {
  std::FILE* f = zutl::open(path, "wb");
  std::fwrite(text.data(), 1, text.size(), f);
  std::fclose(f);
}

std::string hex_value(const uint8_t* bytes, size_t size, const std::string& eol, bool wrapped) {
  std::ostringstream out;
  out << "hex:";
  for (size_t i = 0; i < size; ++i) {
    if (i) out << ',';
    if (wrapped && i && i % 24 == 0) out << "\\" << eol << "  ";
    out << std::hex << std::setw(2) << std::setfill('0') << static_cast<unsigned>(bytes[i]);
  }
  return out.str();
}

class SettingsMapHost final : public zin::Host {
 public:
  explicit SettingsMapHost(uint32_t* map) : map_(map) {}
  uint32_t* settings_block(const char* name, uint32_t size) override {
    return std::strcmp(name, "DefaultCmdMap") == 0 && size == 167 * sizeof(uint32_t) ? map_ : nullptr;
  }

 private:
  uint32_t* map_;
};

constexpr int kZoomLock = 0x15, kNextWeapon = 0x25, kPreviousWeapon = 0x26;
constexpr int kLanceSelect1 = 167;  // the first command past the saved map (#693)
std::array<int, 167 + zin::kExtraCommands> calls{};
void count_command(int32_t cmd) { ++calls[cmd]; }

class ScopedInput final : public platform::Input {
 public:
  explicit ScopedInput(bool attach = true) : saved_(std::move(zin::state())) {
    zin::reset_state();
    zin::init(167, "DefaultCmdMap");
    if (attach) zin::state().di = this;
    zin::state().events.resize(128);
    zin::state().mouse_open = true;
    zin::state().mouse_acquired = 1;
    zin::state().mouse_flags = zin::state().kbd_flags = 1;
    zin::state().mouse_users = zin::state().kbd_users = 1;
    calls.fill(0);
    zfix::set_all(true);
  }
  ~ScopedInput() override {
    zin::state() = std::move(saved_);
    zfix::set_all(true);
    zfix::options() = saved_fixes_;
  }
  bool open(Device) override { return true; }
  void close(Device) override {}
  int32_t acquire(Device) override { return 0; }
  int32_t unacquire(Device) override { return 0; }
  void begin_poll(bool text, bool enabled) override {
    saw_text = text;
    saw_enabled = enabled;
    snapshot_mouse = mouse;
  }
  int32_t mouse_state(platform::MouseState* out) override {
    *out = snapshot_mouse;
    return 0;
  }
  bool mouse_carry(float* x, float* y) override {
    *x = carry_x, *y = 0.0f;
    return has_carry;
  }
  bool mouse_pending(float* x, float* y, int32_t* whole_x, int32_t* whole_y) override {
    *x = pending_x, *y = 0.0f;
    *whole_x = static_cast<int32_t>(carry_x + pending_x), *whole_y = 0;
    return true;
  }
  int32_t keyboard_data(platform::KeyEvent* out, uint32_t* count) override {
    *count = static_cast<uint32_t>(events.size());
    std::copy(events.begin(), events.end(), out);
    events.clear();
    return 0;
  }
  int32_t joystick_state(platform::JoyState*) override { return 0; }
  bool command_has_extended_binding(int32_t cmd) const override { return cmd == 0x3d && extended_fire; }
  bool extended_command_pressed(int32_t cmd) const override {
    return (weapon_edges && (cmd == kNextWeapon || cmd == kPreviousWeapon)) ||
           (lancemate_edge && cmd == kLanceSelect1);
  }
  uint32_t command_state(int32_t cmd) override { return cmd == kNextWeapon ? overlay : 0; }
  bool key_suppressed(uint32_t scan) const override { return suppress && scan == 0x11; }
  bool mouse_suppressed(int32_t id) const override { return suppress && id == 3; }

  bool extended_fire = false, weapon_edges = false, lancemate_edge = false, suppress = false;
  bool saw_text = false, saw_enabled = false;
  bool has_carry = false;
  float carry_x = 0.0f, pending_x = 0.0f;  // counts
  uint32_t overlay = 0;
  platform::MouseState mouse{}, snapshot_mouse{};
  std::vector<platform::KeyEvent> events;

 private:
  zin::State saved_;
  zfix::Options saved_fixes_ = zfix::options();
};

const std::string kInputHeader = "CC_MW3_INPUT_V1\n";
sdlfe::InputBindingConfig read_fixture(const std::string& bytes) {
  std::filesystem::create_directories(kDir);
  const auto path = kDir + "/input.txt";
  {
    std::ofstream file(path, std::ios::binary);
    file.exceptions(std::ios::badbit | std::ios::failbit);
    file << bytes;
  }
  return sdlfe::InputBindingConfig::read_file(path);
}

template <class Read>
bool rejects(Read read) {
  try {
    read();
    return false;
  } catch (const std::runtime_error&) {
    return true;
  }
}

std::string parse(const std::string& text) {
  write("parse.zrd", text);
  zrdr::Node* root = zrdr::load("parse.zrd");
  if (!root) return "null";
  std::string out;
  for (int32_t i = 1; i < root->list[0].i; ++i) {
    const zrdr::Node& n = root->list[i];
    out += n.type == zrdr::String ? n.s : n.type == zrdr::List ? "(list)" : "#";
    out += ' ';
  }
  zrdr::free_node(root);
  return out;
}
}  // namespace

TEST(controls_defaults_save_and_load_round_trip) {
  fresh();
  EXPECT(mech3::controls_set_defaults() == 1);
  EXPECT(zin::key1_of(0x3d) == 0x39 && zin::joy_of(0x3d) == 1 && zin::mouse_of(0x3d) == 1);  // fire: Space
  EXPECT(zin::key1_of(1) == 0x13e);       // Quick Exit: Alt-F4
  EXPECT(zin::key1_of(0x71) == 0x210);    // Exit Mission: Ctrl-Q
  EXPECT(zin::key2_of(2) == 0xd2 && zin::key2_of(3) == 0xc9);  // Insert, Page Up: also the jets' rotations
  EXPECT(zin::key1_of(0x11) == 0xd2 && zin::key1_of(0x12) == 0xc9);
  EXPECT(mech3::controls_group_count() == 7);
  EXPECT(mech3::controls_command("CMD_TRIGGER1") == 0x3d);
  EXPECT(mech3::controls_setup().commands[0x18].axis_key == 1);
  mech3::axis_table().set(1, 9, 1.0f, 0.0f, 0.0f);  // twist on the mouse
  mech3::controls_save("keys\\mine.zrd");
  zin::bind(0x3d, nullptr, 0x1c, 0, 0, 0);
  mech3::axis_table() = mech3::AxisTable{};
  mech3::controls_load("keys\\mine.zrd");
  EXPECT(zin::key1_of(0x3d) == 0x39 && zin::joy_of(0x3d) == 1);
  EXPECT(zin::key1_of(1) == 0);  // not in the file: unbound, as in the original
  EXPECT(mech3::axis_table().axes[1].source == 9 && mech3::axis_table().axes[0].source == 3);
  EXPECT(mech3::axis_table().ready == 0 && mech3::axis_table().stock == 0);
}

// mw3-re #14: a pad's d-pad and triggers are buttons 11..16 (SdlInput); 16
// does not fit the binding word's four bits, so it takes bit 28. Saved and
// loaded with the controls file; the original's reader (and an older
// rebuild's) takes joybtn(0x10) as no button and the rest as before.
TEST(controls_issue14_pad_buttons_saved_and_loaded) {
  fresh();
  const zfix::Options saved = zfix::options();
  EXPECT(mech3::controls_set_defaults() == 1);
  const int32_t fire = 0x3d, jump = mech3::controls_command("CMD_COOLANTFLUSH"), next = mech3::controls_command("CMD_NEXT_WEAPON");
  EXPECT(jump > 0 && next > 0);
  zin::bind_joy(16, fire);  // the right trigger
  zin::bind_joy(15, jump);  // the left trigger
  zin::bind_joy(13, next);  // the d-pad's down
  std::printf("  joy_of: fire %u, jump %u, next %u; button 16 runs %#x\n", zin::joy_of(fire), zin::joy_of(jump),
              zin::joy_of(next), zin::joy_command(16));
  EXPECT(zin::joy_of(fire) == 16 && zin::joy_of(jump) == 15 && zin::joy_of(next) == 13);
  EXPECT(zin::joy_command(16) == fire && zin::joy_command(0) == 0);
  EXPECT(zin::key1_of(fire) == 0x39 && zin::mouse_of(fire) == 1);  // the rest of the word kept
  zin::bind_joy(16, next);  // moved: off fire, and next's d-pad given up
  EXPECT(zin::joy_of(fire) == 0 && zin::joy_of(next) == 16 && zin::joy_command(13) == 0);
  zin::bind_joy(13, fire);
  zin::bind_joy(16, fire);  // back: fire 16, next none
  EXPECT(zin::joy_of(fire) == 16 && zin::joy_of(next) == 0 && zin::joy_command(13) == 0);
  zin::bind_joy(13, next);
  mech3::controls_save("keys\pad.zrd");
  std::FILE* f = zutl::open("keys\pad.zrd", "rb");
  std::string text(1 << 16, '\0');
  text.resize(f ? std::fread(&text[0], 1, text.size(), f) : 0);
  if (f) std::fclose(f);
  EXPECT(text.find("joybtn(0x10)") != std::string::npos && text.find("joybtn(0xf)") != std::string::npos);
  zin::bind_joy(0, fire), zin::bind_joy(0, jump), zin::bind_joy(0, next);
  zin::bind_joy(1, fire);
  mech3::controls_load("keys\pad.zrd");
  EXPECT(zin::joy_of(fire) == 16 && zin::joy_of(jump) == 15 && zin::joy_of(next) == 13);
  EXPECT(zin::joy_command(16) == fire && zin::joy_command(1) == 0);
  // The original's reading (fixes off, as the probes and an older rebuild):
  // 16 is no button, 15 and 13 stay, the keys and mouse as they were.
  zfix::options().fixed = false;
  mech3::controls_load("keys\pad.zrd");
  std::printf("  read as the original: fire %u (key %#x, mouse %u), jump %u, next %u\n", zin::joy_of(fire),
              zin::key1_of(fire), zin::mouse_of(fire), zin::joy_of(jump), zin::joy_of(next));
  EXPECT(zin::joy_of(fire) == 0 && zin::key1_of(fire) == 0x39 && zin::mouse_of(fire) == 1);
  EXPECT(zin::joy_of(jump) == 15 && zin::joy_of(next) == 13);
  zfix::options() = saved;
  zin::bind_joy(16, fire);
  zin::map_reset(false);  // every binding cleared: button 16 runs nothing after the rebuild
  EXPECT(zin::joy_of(fire) == 0 && zin::joy_command(16) == 0);
}

// A HOTAS's buttons past 16 (BT-41: a stick with add-on modules has more than
// 63): the field is eight bits (bits 28-31 the high four), 1..128, saved and
// loaded with the controls file. Fixes off: 10 and four bits.
TEST(controls_joy_buttons_to_128_bound_saved_and_loaded) {
  fresh();
  const zfix::Options saved = zfix::options();
  EXPECT(mech3::controls_set_defaults() == 1);
  const int32_t fire = 0x3d, jump = mech3::controls_command("CMD_COOLANTFLUSH"), next = mech3::controls_command("CMD_NEXT_WEAPON");
  EXPECT(jump > 0 && next > 0 && zin::joy_command(1) == fire);
  EXPECT(zin::joy_last_button() == 128);
  zin::bind_joy(17, fire);   // low four bits 1: button 1 given up, not shared
  zin::bind_joy(100, jump);  // 0x64: bits 28-30
  zin::bind_joy(128, next);  // 0x80: bit 31 alone, low four bits 0
  std::printf("  joy_of: fire %u, jump %u, next %u; words %#x %#x %#x\n", zin::joy_of(fire), zin::joy_of(jump),
              zin::joy_of(next), zin::pack(0, 0, 17, 0), zin::pack(0, 0, 100, 0), zin::pack(0, 0, 128, 0));
  EXPECT(zin::pack(0, 0, 100, 0) == (6u << 28 | 4u << 22) && zin::pack(0, 0, 128, 0) == 1u << 31);
  EXPECT(zin::joy_of(fire) == 17 && zin::joy_of(jump) == 100 && zin::joy_of(next) == 128);
  EXPECT(zin::joy_command(17) == fire && zin::joy_command(100) == jump && zin::joy_command(128) == next);
  EXPECT(zin::joy_command(1) == 0 && zin::joy_command(0) == 0 && zin::joy_command(36) == 0);
  EXPECT(zin::joy_command(4) == 0x2a && zin::joy_of(0x2a) == 4);  // WEPGRP_NEXT's default keeps 100's low bits
  EXPECT(zin::key1_of(fire) == 0x39 && zin::mouse_of(fire) == 1 && zin::mouse_command(1) == fire);
  zin::bind_joy(128, fire);  // moved: off next, and fire's 17 given up
  EXPECT(zin::joy_of(fire) == 128 && zin::joy_of(next) == 0 && zin::joy_command(17) == 0);
  EXPECT(zin::joy_command(128) == fire && zin::key1_of(fire) == 0x39 && zin::mouse_of(fire) == 1);
  zin::bind_joy(17, next);
  mech3::controls_save("keys\\hotas.zrd");
  std::FILE* f = zutl::open("keys\\hotas.zrd", "rb");
  std::string text(1 << 16, '\0');
  text.resize(f ? std::fread(&text[0], 1, text.size(), f) : 0);
  if (f) std::fclose(f);
  EXPECT(text.find("joybtn(0x80)") != std::string::npos && text.find("joybtn(0x64)") != std::string::npos &&
         text.find("joybtn(0x11)") != std::string::npos);
  zin::bind_joy(0, fire), zin::bind_joy(0, jump), zin::bind_joy(0, next);
  zin::bind_joy(1, fire);
  mech3::controls_load("keys\\hotas.zrd");
  EXPECT(zin::joy_of(fire) == 128 && zin::joy_of(jump) == 100 && zin::joy_of(next) == 17);
  EXPECT(zin::joy_command(128) == fire && zin::joy_command(100) == jump && zin::joy_command(17) == next);
  EXPECT(zin::joy_command(1) == 0 && zin::key1_of(fire) == 0x39 && zin::mouse_of(fire) == 1);
  // The original: ten buttons read, a four-bit field (100 wraps to 4, 128 to
  // none), and bits 28-31 neither written nor read.
  zfix::options().fixed = false;
  EXPECT(zin::joy_last_button() == 10);
  EXPECT(zin::pack(0, 0, 100, 0) == 4u << 22 && zin::pack(0, 0, 128, 0) == 0);
  EXPECT(zin::joy_field(0xfu << 28 | 0xfu << 22) == 15);
  zfix::options() = saved;
  // A word of the 63 rebuild (bits 28-29) reads the same; past 128 is none.
  EXPECT(zin::joy_field(3u << 28 | 0xfu << 22) == 63 && zin::joy_field(1u << 31) == 128);
  EXPECT(zin::pack(0, 0, 129, 0) == 0 && zin::pack(0, 0, 0xff, 0) == 0 && zin::pack(0, 0, 0x181, 0) == 0);
}

// Playtest W40: a map saved with the quit box up (mouse button 1 on nothing,
// TRIGGER1 without a mouse button) gets the button back on TRIGGER1; maps the
// player rebound on purpose stay as they are.
TEST(controls_repair_mouse_fire_only_mends_the_quit_boxs_damage) {
  ScopedInput input;
  fresh();
  mech3::controls_set_defaults();
  EXPECT(!mech3::controls_repair_mouse_fire());  // the defaults: nothing to mend
  zin::bind_mouse(0, 0x3d);                       // as the quit box (0x0048e2d0) unbinds it
  EXPECT(zin::mouse_of(0x3d) == 0 && zin::mouse_command(1) == 0);
  input.extended_fire = true;
  EXPECT(!mech3::controls_repair_mouse_fire());
  EXPECT(zin::mouse_of(0x3d) == 0 && zin::mouse_command(1) == 0);
  input.extended_fire = false;
  EXPECT(mech3::controls_repair_mouse_fire());
  EXPECT(zin::mouse_of(0x3d) == 1 && zin::mouse_command(1) == 0x3d);
  EXPECT(zin::mouse_of(0x17) == 2 && zin::key1_of(0x3d) == 0x39);  // the rest untouched
  zin::bind_mouse(2, 0x3d);  // fire moved to the right button: button 1 on nothing
  EXPECT(!mech3::controls_repair_mouse_fire());
  EXPECT(zin::mouse_of(0x3d) == 2 && zin::mouse_command(1) == 0);
  mech3::controls_set_defaults();
  zin::bind_mouse(1, 0x17);  // button 1 on free look: fire has none
  EXPECT(!mech3::controls_repair_mouse_fire());
  EXPECT(zin::mouse_of(0x3d) == 0 && zin::mouse_command(1) == 0x17);
}

TEST(controls_repair_mouse_fire_uses_platform_input_before_zinput_starts) {
  ScopedInput mock_input(false);
  fresh();
  mech3::controls_set_defaults();
  constexpr int32_t kTrigger1 = 0x3d;
  zin::bind_mouse(0, kTrigger1);
  EXPECT(zin::state().di == nullptr);
  EXPECT(zin::mouse_of(kTrigger1) == 0 && zin::mouse_command(1) == 0);

  mock_input.extended_fire = true;
  EXPECT(!mech3::controls_repair_mouse_fire(&mock_input));
  EXPECT(zin::mouse_of(kTrigger1) == 0 && zin::mouse_command(1) == 0);

  mock_input.extended_fire = false;
  EXPECT(mech3::controls_repair_mouse_fire(&mock_input));
  EXPECT(zin::mouse_of(kTrigger1) == 1 && zin::mouse_command(1) == kTrigger1);
  EXPECT(zin::state().di == nullptr);
}

TEST(controls_stock_axes_and_missing_files) {
  fresh();
  mech3::controls_set_defaults();
  mech3::controls_save("keys\\stock.zrd");  // the table as it starts: the joystick's defaults
  mech3::controls_load("keys\\stock.zrd");
  EXPECT(mech3::axis_table().stock == 1);
  mech3::controls_load("keys\\nothing.zrd");  // no file: nothing changes
  EXPECT(mech3::axis_table().stock == 1 && zin::key1_of(0x3d) == 0x39);
}

TEST(launcher_settings_and_control_preset_match_runtime_readers) {
  struct EolCase { const char* eol; bool wrapped; };
  for (const EolCase fixture : {EolCase{"\r\n", true}, EolCase{"\r\n", false},
                                EolCase{"\n", true}, EolCase{"\n", false}}) {
    fresh();
    zreg::shutdown();
    const std::string eol = fixture.eol;
    uint32_t map[167] = {};
    const uint32_t command_binding = zin::pack(0x2c, 0x33, 4, 2);
    map[0x3d] = command_binding;
    std::array<uint8_t, sizeof map> map_bytes{};
    std::memcpy(map_bytes.data(), map, sizeof map);
    std::array<uint8_t, 260> active_bytes{};
    const std::string active_path = "keys\\CC-runtime-fixture.zrd";
    std::memcpy(active_bytes.data(), active_path.c_str(), active_path.size() + 1);

    const std::string reg_path = kDir + "/settings.reg";
    std::filesystem::create_directories(kDir);
    {
      std::ofstream reg(reg_path, std::ios::binary);
      reg << "Windows Registry Editor Version 5.00" << eol << eol
          << "[HKEY_CURRENT_USER\\SOFTWARE\\MicroProse\\MechWarrior 3\\1.0]" << eol
          << "\"DefaultCmdMap\"=" << hex_value(map_bytes.data(), map_bytes.size(), eol, fixture.wrapped) << eol
          << "\"ActiveCtlCfg\"=" << hex_value(active_bytes.data(), active_bytes.size(), eol, fixture.wrapped) << eol;
    }
    platform::RegFile settings(reg_path);
    zreg::init("MicroProse", "MechWarrior 3", "1.0", zreg::Machine{}, 0);
    zreg::set_settings(&settings);
    auto* map_entry = zreg::create("DefaultCmdMap", zreg::kBuffer, sizeof map, zreg::kUser,
                                   reinterpret_cast<uint8_t*>(map));
    uint8_t active_read[260] = {};
    zreg::create("ActiveCtlCfg", zreg::kBuffer, sizeof active_read, zreg::kUser, active_read);
    EXPECT(map_entry != nullptr);

    SettingsMapHost host(map);
    zin::reset_state();
    zin::set_host(&host);
    zin::init(0xa7, "DefaultCmdMap");
    EXPECT(zreg::read_all() == 1);
    EXPECT(map[0x3d] == zin::pack(0x2c, 0x33, 4, 2));
    EXPECT(zin::key1_of(0x3d) == 0x2c && zin::key2_of(0x3d) == 0x33 &&
           zin::joy_of(0x3d) == 4 && zin::mouse_of(0x3d) == 2);

    const std::string active_from_registry(reinterpret_cast<char*>(active_read));
    EXPECT(active_from_registry == active_path);  // ActiveCtlCfg already contains the keys\ prefix.
    write("keys\\CC-runtime-fixture.zrd",
          "(\n KEYS ((CMD_TRIGGER1 keya(0x2c) keyb(0x33) joybtn(0x4) mousebtn(0x2)))\n"
          " AXES ((Throttle joystick(Z) slope(-0.5) intercept(0.5) deadzone(0.05))\n"
          "       (Twist joystick(Rz) slope(-1) intercept(0) deadzone(0))\n"
          "       (Pitch joystick(Y) slope(1) intercept(0) deadzone(0))\n"
          "       (LR joystick(X) slope(-1) intercept(0) deadzone(0)))\n)\n");
    mech3::controls_setup() = mech3::ControlsSetup{};
    mech3::controls_setup_calls() = mech3::ControlsSetupCalls{};
    mech3::axis_table() = mech3::AxisTable{};
    EXPECT(mech3::controls_set_defaults() == 1);
    mech3::controls_load(active_from_registry.c_str());
    EXPECT(zin::key1_of(0x3d) == 0x2c && zin::key2_of(0x3d) == 0x33 &&
           zin::joy_of(0x3d) == 4 && zin::mouse_of(0x3d) == 2);
    EXPECT(mech3::axis_table().axes[0].source == 3 && mech3::axis_table().axes[0].scale == -0.5f &&
           mech3::axis_table().axes[0].offset == 0.5f && mech3::axis_table().axes[0].deadzone == 0.05f);
    EXPECT(mech3::axis_table().axes[1].source == 6 && mech3::axis_table().axes[2].source == 2 &&
           mech3::axis_table().axes[3].source == 1);
    zin::set_host(nullptr);
    zreg::set_settings(nullptr);
    zreg::shutdown();
  }
}

TEST(controls_file_fixes_skip_what_crashed_the_original) {
  fresh();
  mech3::controls_set_defaults();
  write("keys\\bad.zrd",
        "( KEYS ( 5 (7 keya(0x10)) () (CMD_JJ_UP keya(0x24)) )\n"
        "  AXES ( (Yaw joystick(Y) slope(2.0) deadzone(0.2)) (LR mouse(X)) x ) )\n");
  mech3::controls_load("keys\\bad.zrd");
  EXPECT(zin::key1_of(0xc) == 0x24);
  EXPECT(mech3::controls_group_count() == 7);  // the original wrote the Yaw entry over the groups' list
  EXPECT(mech3::axis_table().axes[3].source == 9);
  EXPECT(mech3::axis_table().axes[2].source == 0);
}

TEST(zreader_text_files) {
  fresh();
  EXPECT(parse("(a ; comment (\n b \"c d\" 5 e\"f\"g)") == "(list) ");
  EXPECT(parse("a (b") == "null");
  EXPECT(parse("x\n#ifdef DEBUG\ny\n#else\nz\n#endif\nw") == "x z ");  // w: the end of file drops it
  // FIX (bug): a token of 256 characters or more is dropped (the original
  // overwrote its return address), an open quote or #ifdef ends at the end.
  EXPECT(parse(std::string(300, 'q') + " k ") == "");  // the list ends there
  EXPECT(parse("a \"open") == "a ");
  EXPECT(parse("a\n#ifdef X\nb c ") == "a ");
  zrdr::state().if_depth = 0;
}

TEST(controls_input_file_format) {
  // Ours (#781): frontend rows do not change original or extra command dimensions.
  static_assert(sdlfe::InputBindingConfig::kOriginalCommands == 167);
  static_assert(zin::kExtraCommands == 4);
  static_assert(sdlfe::InputBindingConfig::kCommandCount == 171);
  const auto config = read_fixture("\r\n CC_MW3_INPUT_V1\r\nMOUSE 1 4\nMOUSE 166 5\n"
                                   "MOUSE 37 6\nMOUSE 38 7\nCOMBO 13 1 2 K:11 K:0x39\r\n"
                                   "COMBO 15 0 3 M:1 K:01 K:FF");
  EXPECT(config.binding_count() == 6 && config.mouse_wheel_mask() == 3);
  for (int cmd : {1, 13, 15, 37, 38, 166}) EXPECT(config.has_command_binding(cmd));
  for (int cmd : {-1, 0, 165, 167}) EXPECT(!config.has_command_binding(cmd));
  EXPECT(read_fixture(kInputHeader + "COMBO 13 1 2 M:6 K:11").mouse_wheel_mask() == 1);
  EXPECT(read_fixture(kInputHeader + "COMBO 13 0 2 M:7 K:11").mouse_wheel_mask() == 2);
  auto boundary = kInputHeader + "MOUSE 37 6";
  boundary.resize(65536, ' ');
  EXPECT(read_fixture(boundary).binding_count() == 1);
  EXPECT(rejects([&] { read_fixture(boundary + " "); }));
  EXPECT(rejects([] { sdlfe::InputBindingConfig::read_file(kDir + "/missing-input"); }));
  EXPECT(rejects([] { sdlfe::InputBindingConfig::read_file(kDir); }));
  for (const auto* invalid : {"", " \n", "CC_MW3_INPUT_V2", "CC_MW3_INPUT_V1 extra",
                              "#comment\nCC_MW3_INPUT_V1"})
    EXPECT(rejects([&] { read_fixture(invalid); }));
  for (const auto* row : {
           "#comment", "KEY 1 4", "MOUSE", "MOUSE 1", "MOUSE 0 4", "MOUSE 171 4", "MOUSE -1 4",
           "MOUSE +1 4", "MOUSE 4294967296 4", "MOUSE 1x 4", "MOUSE 1 3", "MOUSE 1 8",
           "MOUSE 1 5x", "MOUSE 1 4 extra", "MOUSE 1\n4", "MOUSE 1 4\nMOUSE 2 4",
           "COMBO 0 1 2 M:1 M:2", "COMBO 167 1 2 M:1 M:2", "COMBO 1 2 2 M:1 M:2",
           "COMBO 1 1 1 M:1", "COMBO 1 1 4 M:1 M:2 M:3 M:4", "COMBO 1 1 3 M:1 M:2",
           "COMBO 1 1 2 M:1 M:2 M:3", "COMBO 1 1 2 K:0 M:1", "COMBO 1 1 2 K:0x100 M:1",
           "COMBO 1 1 2 K:0x43 M:1", "COMBO 1 1 2 K:0x44 M:1", "COMBO 1 1 2 K:0x57 M:1",
           "COMBO 1 1 2 K:0x M:1", "COMBO 1 1 2 K:1g M:1", "COMBO 1 1 2 X:2 M:1",
           "COMBO 1 1 2 K:100000000 M:1", "COMBO 1 1 2 M:0 M:1", "COMBO 1 1 2 M:1 M:8",
           "COMBO 1 1 2 K:11 K:0x11", "COMBO 1 1 2 M:1 M:1", "COMBO 1 1 3 M:7 K:11 M:6"})
    EXPECT(rejects([&] { read_fixture(kInputHeader + row); }));
  std::string rows = kInputHeader;
  for (int i = 1; i <= 64; ++i) {
    std::ostringstream row;
    row << "COMBO 1 0 2 M:1 K:" << std::hex << i << '\n';
    rows += row.str();
  }
  EXPECT(read_fixture(rows).binding_count() == 64);
  EXPECT(rejects([&] { read_fixture(rows + "COMBO 2 0 2 M:4 M:5"); }));

  // Ours (#781): each omitted frontend row retains its own default in V1.
  using Config = sdlfe::InputBindingConfig;
  for (const Config& defaults : {Config{}, read_fixture(kInputHeader), config}) {
    const auto& hotkeys = defaults.photo_hotkeys();
    EXPECT(hotkeys.photo.scan == 0x57 && hotkeys.photo.mods == 0);
    EXPECT(hotkeys.screenshot.scan == 0x43 && hotkeys.screenshot.mods == 0);
  }
  const auto photo_only = read_fixture(kInputHeader + "HOTKEY PHOTO 4 K:0x58\n");
  EXPECT(photo_only.photo_hotkeys().photo.scan == 0x58 &&
         photo_only.photo_hotkeys().photo.mods == 4);
  EXPECT(photo_only.photo_hotkeys().screenshot.scan == 0x43 &&
         photo_only.photo_hotkeys().screenshot.mods == 0);
  EXPECT(photo_only.binding_count() == 0 && photo_only.mouse_wheel_mask() == 0);
  for (int command = 0; command < 171; ++command) EXPECT(!photo_only.has_command_binding(command));
  const auto screenshot_only = read_fixture(kInputHeader + "HOTKEY SCREENSHOT 2 K:58\n");
  EXPECT(screenshot_only.photo_hotkeys().photo.scan == 0x57 &&
         screenshot_only.photo_hotkeys().photo.mods == 0);
  EXPECT(screenshot_only.photo_hotkeys().screenshot.scan == 0x58 &&
         screenshot_only.photo_hotkeys().screenshot.mods == 2);
  for (unsigned modifiers = 0; modifiers <= 7; ++modifiers) {
    const auto custom = read_fixture(kInputHeader + "HOTKEY PHOTO " + std::to_string(modifiers) +
                                     " K:58\nHOTKEY SCREENSHOT 0 K:3B\n");
    EXPECT(custom.photo_hotkeys().photo.scan == 0x58 && custom.photo_hotkeys().photo.mods == modifiers);
    EXPECT(custom.photo_hotkeys().screenshot.scan == 0x3b);
  }
  for (const auto* row : {
           "HOTKEY", "HOTKEY PHOTO", "HOTKEY PHOTO 0", "HOTKEY UNKNOWN 0 K:58",
           "HOTKEY photo 0 K:58", "HOTKEY PHOTO NONE", "HOTKEY PHOTO -1 K:58",
           "HOTKEY PHOTO +1 K:58", "HOTKEY PHOTO 8 K:58", "HOTKEY PHOTO 1x K:58",
           "HOTKEY PHOTO 4294967296 K:58", "HOTKEY PHOTO 0 M:4", "HOTKEY PHOTO 0 K:0",
           "HOTKEY PHOTO 0 K:100", "HOTKEY PHOTO 0 K:0x", "HOTKEY PHOTO 0 K:1g",
           "HOTKEY PHOTO 0 K:44", "HOTKEY SCREENSHOT 7 K:44", "HOTKEY PHOTO 0 K:58 extra",
           "HOTKEY SCREENSHOT 0 K:58\r", "HOTKEY PHOTO 0 K:58\nHOTKEY PHOTO 0 K:58",
           "HOTKEY SCREENSHOT 0 K:58\nHOTKEY SCREENSHOT 2 K:3B",
           "HOTKEY PHOTO 0 K:43", "HOTKEY SCREENSHOT 0 K:57",
           "HOTKEY PHOTO 2 K:58\nHOTKEY SCREENSHOT 2 K:58"})
    EXPECT(rejects([&] { read_fixture(kInputHeader + row); }));

  // The final configuration determines conflicts, regardless of row order.
  struct ConflictCase { const char* hotkey; const char* binding; const char* message; };
  for (const ConflictCase conflict : {
           ConflictCase{"HOTKEY PHOTO 0 K:02\n", "", "PHOTO hotkey conflicts with lancemate"},
           ConflictCase{"HOTKEY SCREENSHOT 4 K:58\n", "KEY 167 4 K:58\n",
                        "SCREENSHOT hotkey conflicts with lancemate"},
           ConflictCase{"HOTKEY PHOTO 2 K:58\n", "COMBO 13 1 2 K:1D K:58\n",
                        "PHOTO hotkey conflicts with game combo"},
           ConflictCase{"HOTKEY SCREENSHOT 6 K:58\n", "COMBO 13 0 3 K:58 K:9D K:36\n",
                        "SCREENSHOT hotkey conflicts with game combo"},
           ConflictCase{"HOTKEY PHOTO 1 K:58\n", "COMBO 13 0 3 K:B8 M:1 K:58\n",
                        "PHOTO hotkey conflicts with game combo"}}) {
    for (bool hotkey_first : {false, true}) {
      try {
        read_fixture(kInputHeader + (hotkey_first ? std::string(conflict.hotkey) + conflict.binding
                                                 : std::string(conflict.binding) + conflict.hotkey));
        EXPECT(false);
      } catch (const std::runtime_error& error) {
        EXPECT(std::string(error.what()).find(conflict.message) != std::string::npos);
      }
    }
  }
  const auto mixed = read_fixture(kInputHeader + "COMBO 13 1 2 K:43 M:1\nKEY 167 0 K:57\n"
                                  "JOY 168 3\nMOUSE 169 6\nHOTKEY PHOTO 0 K:58\n"
                                  "HOTKEY SCREENSHOT 4 K:58\nKEY 170 NONE\n");
  EXPECT(mixed.binding_count() == 4 && mixed.mouse_wheel_mask() == 1);
  EXPECT(mixed.lancemate_keys(0).keys[0].scan == 0x57);
  // Sharing a scan with different explicit modifiers is not the same binding.
  EXPECT(read_fixture(kInputHeader + "HOTKEY PHOTO 2 K:58\nKEY 167 4 K:58\n"
                       "COMBO 13 0 2 K:58 K:38\n").binding_count() == 2);
}

// #693: KEY, JOY and MOUSE rows for the lancemate select commands 167-170.
TEST(controls_input_lancemate_rows) {
  using Config = sdlfe::InputBindingConfig;
  auto key_is = [](const Config& config, size_t index, size_t k, unsigned scan, unsigned mods) {
    const Config::LancemateKeys keys = config.lancemate_keys(index);
    return k < keys.count && keys.keys[k].scan == scan && keys.keys[k].mods == mods;
  };
  // No file rows, or an old file: each lancemate keeps its default 1 to 4.
  for (const Config& config : {Config{}, read_fixture(kInputHeader + "MOUSE 37 6")}) {
    for (size_t i = 0; i < Config::kLancemates; ++i) {
      EXPECT(config.lancemate_keys(i).count == 1 &&
             key_is(config, i, 0, static_cast<unsigned>(0x02 + i), 0));
      EXPECT(config.lancemate_joystick_button(i) == 0);
    }
    for (int cmd = 167; cmd <= 170; ++cmd) EXPECT(!config.has_command_binding(cmd));
  }
  const auto config = read_fixture(kInputHeader +
                                   "KEY 167 0 K:3B\nKEY 167 4 K:0x02\nKEY 168 NONE\n"
                                   "JOY 169 3\nMOUSE 170 6\nMOUSE 27 6\n");
  EXPECT(config.lancemate_keys(0).count == 2 && key_is(config, 0, 0, 0x3b, 0) && key_is(config, 0, 1, 0x02, 4));
  EXPECT(config.lancemate_keys(1).count == 0);                // KEY NONE: no default
  EXPECT(key_is(config, 2, 0, 0x04, 0) && key_is(config, 3, 0, 0x05, 0));  // defaults kept
  EXPECT(config.lancemate_joystick_button(2) == 3);
  EXPECT(config.mouse_wheel_mask() == 1);  // the lancemate's wheel and THROTTLE1's share button 6
  EXPECT(config.binding_count() == 5);     // NONE is not a binding
  for (int cmd : {167, 169, 170}) EXPECT(config.has_command_binding(cmd));
  EXPECT(!config.has_command_binding(168));
  for (const auto* row : {
           "KEY 166 0 K:02", "JOY 166 3", "KEY 171 0 K:02", "COMBO 167 0 2 M:1 K:02",
           "KEY 167", "KEY 167 8 K:02", "KEY 167 0 K:0", "KEY 167 0 K:0x100", "KEY 167 0 M:4",
           "KEY 167 0 K:0x43", "KEY 167 0 K:0x44", "KEY 167 0 K:0x57", "KEY 167 0 K:02 extra",
           "KEY 167 0 K:02\nKEY 167 0 K:03\nKEY 167 0 K:04", "KEY 167 NONE\nKEY 167 0 K:02",
           "KEY 167 0 K:02\nKEY 167 NONE", "KEY 167 NONE\nKEY 167 NONE", "JOY 167 0", "JOY 167 16",
           "JOY 167 3\nJOY 167 4", "MOUSE 167 3", "MOUSE 167 6\nMOUSE 168 6", "TAP 167 1",
           "JOY 167 3\nJOY 168 3", "KEY 167 0 K:3B\nKEY 167 0 K:3B", "KEY 167 0 K:3B\nKEY 168 0 K:3B",
           "KEY 168 0 K:02"})  // key 1 is lancemate 1's default
    EXPECT(rejects([&] { read_fixture(kInputHeader + row); }));
}

TEST(controls_input_lancemate_presses) {
  using State = sdlfe::InputBindingState;
  const auto config = read_fixture(kInputHeader + "KEY 167 4 K:3B\nMOUSE 168 5\nMOUSE 27 5\nJOY 169 3\n");
  State state;
  State::KeyPresses presses{};
  // Bit m is a press made with modifiers m; Shift alone is 4.
  presses[0x3b] = 1u << 0;  // F1 with no modifier: not Shift+F1
  presses[0x04] = 1u << 4;  // Shift+3: not plain 3
  state.evaluate_lancemate_keys(config, presses, true);
  EXPECT(!state.lancemate_key_pressed(167) && !state.lancemate_key_pressed(169));
  presses[0x3b] |= 1u << 4;  // Shift+F1
  presses[0x05] = 1u << 0;   // plain 4: lancemate 4's default
  state.evaluate_lancemate_keys(config, presses, true);
  EXPECT(state.lancemate_key_pressed(167) && state.lancemate_key_pressed(170));
  state.evaluate_lancemate_keys(config, presses, false);
  EXPECT(!state.lancemate_key_pressed(167));
  EXPECT(!state.lancemate_key_pressed(166) && !state.lancemate_key_pressed(171));

  // Mouse button 5 picks lancemate 2 and is THROTTLE1's too; joystick button 3 lancemate 3.
  State::Keys keys{};
  State::Buttons buttons{};
  State::JoyButtons joy{};
  buttons[5] = true;
  joy[3] = true;
  state.evaluate(config, keys, buttons, false, true, joy);
  EXPECT(state.extended_command_pressed(168) && state.extended_command_pressed(27));
  EXPECT(state.extended_command_pressed(169));
  state.evaluate(config, keys, buttons, false, true, joy);  // held: no new press
  EXPECT(!state.extended_command_pressed(168) && !state.extended_command_pressed(169));
}

TEST(controls_input_lancemate_chords_and_resets) {
  using State = sdlfe::InputBindingState;
  const auto config = read_fixture(kInputHeader + "COMBO 13 1 2 K:11 K:02\nCOMBO 13 1 2 K:11 M:5\n"
                                   "MOUSE 168 5\nJOY 169 3\n");
  State state;
  State::Keys keys{};
  State::Buttons buttons{};
  State::JoyButtons joy{};
  State::KeyPresses presses{};
  // W+1 is a suppressing chord: 1 doesn't pick lancemate 1 while it's held.
  keys[0x11] = keys[0x02] = true;
  presses[0x02] = 1u << 0;
  state.evaluate(config, keys, buttons, false, true, joy);
  state.evaluate_lancemate_keys(config, presses, true);
  EXPECT(!state.lancemate_key_pressed(167));
  keys = {};

  // W+Mouse 5, then W let go with Mouse 5 still held: no new press of lancemate 2.
  keys[0x11] = true;
  buttons[5] = true;
  state.evaluate(config, keys, buttons, false, true, joy);
  EXPECT(!state.extended_command_pressed(168));
  keys[0x11] = false;
  state.evaluate(config, keys, buttons, false, true, joy);
  EXPECT(!state.extended_command_pressed(168));
  buttons[5] = false;

}

// #693: the host reads the joystick for the lancemates from the game's
// previous read, so after a reset or an unplug that read may be stale. Each
// poll here is the host's order: the stale read (apply), evaluate, then the
// game's fresh read (observe).
TEST(controls_input_lancemate_joystick_needs_a_fresh_release) {
  using State = sdlfe::InputBindingState;
  const auto config = read_fixture(kInputHeader + "JOY 169 3\n");
  State::Keys keys{};
  State::Buttons buttons{};
  // fresh: the game's read after evaluate, 1 down, 0 up, -1 none (unplugged:
  // the read returns centered without sampling the buttons).
  auto run = [&](State& state, sdlfe::JoyReleaseGate& gate, bool stale, int fresh) {
    State::JoyButtons joy{};
    joy[3] = stale;
    gate.apply(joy);
    state.evaluate(config, keys, buttons, false, true, joy);
    if (fresh >= 0) {
      State::JoyButtons now{};
      now[3] = fresh == 1;
      gate.observe(now);
    }
    return state.extended_command_pressed(169);
  };
  // Up before loading, pressed during it and held after: no pick until let go.
  {
    State state;
    sdlfe::JoyReleaseGate gate;
    state.reset_transients();
    gate.block_all();
    EXPECT(!run(state, gate, false, 1));  // the stale read had it up
    EXPECT(!run(state, gate, true, 1));   // still held
    EXPECT(!run(state, gate, true, 0));   // let go
    EXPECT(!run(state, gate, false, 1));
    EXPECT(run(state, gate, true, 1));    // a new press
  }
  // Held, unplugged, plugged back in with it up: the stale "down" picks nothing.
  {
    State state;
    sdlfe::JoyReleaseGate gate;
    EXPECT(run(state, gate, true, 1));
    gate.block_all();                      // unplugged
    EXPECT(!run(state, gate, false, -1));  // a poll while unplugged
    EXPECT(!run(state, gate, true, 0));    // back: the stale read says down
    EXPECT(!run(state, gate, false, 1));
    EXPECT(run(state, gate, true, 1));     // a real press
  }
  // Held, focus lost, let go while away: nothing on return.
  {
    State state;
    sdlfe::JoyReleaseGate gate;
    EXPECT(run(state, gate, true, 1));
    state.reset_transients();
    gate.block_all();
    EXPECT(!run(state, gate, true, 0));
    EXPECT(!run(state, gate, false, 0));
  }
}

TEST(controls_input_chords_share_one_snapshot) {
  auto config = read_fixture(kInputHeader + "COMBO 13 1 2 K:11 K:39\nCOMBO 15 1 2 K:39 K:1E\n"
                             "COMBO 13 0 2 M:1 M:2\nMOUSE 13 4\nMOUSE 16 5\n"
                             "COMBO 17 1 3 M:5 K:39 K:1E");
  for (unsigned first : {0x11u, 0x39u}) {
    sdlfe::InputBindingState state;
    sdlfe::InputBindingState::Keys keys{};
    sdlfe::InputBindingState::Buttons mouse{};
    auto poll = [&] { state.evaluate(config, keys, mouse, false, true); };
    keys[first] = true;
    poll();
    EXPECT(state.actions[13] == 0 && !state.key_suppressed(first));
    keys[0x11] = keys[0x39] = keys[0x1e] = mouse[5] = true;
    poll();
    EXPECT(state.actions[13] == zin::kPressed && state.actions[15] == zin::kPressed);
    EXPECT(state.actions[17] == zin::kPressed && state.actions[16] == 0);
    EXPECT(state.key_suppressed(0x11) && state.key_suppressed(0x39) && state.key_suppressed(0x1e));
    EXPECT(state.mouse_suppressed(5) && state.mouse_input_down(5));
    poll();
    EXPECT(!state.extended_command_pressed(13));
    mouse[1] = mouse[2] = true;
    poll();
    EXPECT(state.actions[13] == zin::kHeld && state.extended_command_pressed(13));
    EXPECT(!state.mouse_suppressed(1) && !state.mouse_suppressed(2));
    mouse[4] = true;
    poll();
    EXPECT(state.actions[13] == zin::kHeld && state.extended_command_pressed(13));
    poll();
    EXPECT(!state.extended_command_pressed(13));
    keys.fill(false);
    mouse[1] = mouse[2] = mouse[4] = false;
    poll();
    EXPECT(state.actions[13] == zin::kReleased && !state.mouse_suppressed(5));
    EXPECT(state.actions[16] == zin::kPressed && !state.extended_command_pressed(16));
    EXPECT(!state.key_suppressed(0x39) && !state.extended_command_pressed(13));
    poll();
    EXPECT(state.actions[13] == 0);
  }
}

TEST(controls_input_wheel_edges_and_reset) {
  auto config = read_fixture(kInputHeader + "MOUSE 37 6\nMOUSE 38 7\nCOMBO 13 1 2 K:11 M:1");
  sdlfe::InputBindingState state;
  sdlfe::InputBindingState::Keys keys{};
  sdlfe::InputBindingState::Buttons buttons{};
  auto poll = [&] { state.evaluate(config, keys, buttons, false, true); };
  state.enqueue_wheel(6, ~0u);
  for (int i = 0; i < 9; ++i) {
    if (i == 1) state.enqueue_wheel(7);
    poll();
    const bool up = i < 8 && i % 2 == 0;
    EXPECT(state.mouse_input_down(6) == up && state.extended_command_pressed(37) == up);
    EXPECT(state.actions[37] == (up ? zin::kPressed : (i < 8 ? zin::kReleased : 0)));
    EXPECT(state.mouse_input_down(7) == (i == 1));
    EXPECT(state.actions[38] == (i == 1 ? zin::kPressed : (i == 2 ? zin::kReleased : 0)));
  }
  for (int reset = 0; reset < 3; ++reset) {
    keys[0x11] = buttons[1] = true;
    state.enqueue_wheel(6, 4);
    state.enqueue_wheel(7, 4);
    poll();
    EXPECT(state.extended_command_pressed(13) && state.mouse_suppressed(1));
    if (reset == 0) state.reset_transients();
    else state.evaluate(config, keys, buttons, reset == 1, reset != 2);
    EXPECT(state.actions[13] == 0 && !state.extended_command_pressed(13));
    EXPECT(!state.key_suppressed(0x11) && !state.mouse_suppressed(1));
    EXPECT(!state.mouse_input_down(6) && !state.mouse_input_down(7));
    poll();
    EXPECT(state.actions[13] == zin::kPressed && state.extended_command_pressed(13));
    EXPECT(state.actions[37] == 0 && state.actions[38] == 0);
    keys[0x11] = buttons[1] = false;
    poll();
  }
}

TEST(controls_input_callback_registration_and_dispatch) {
  ScopedInput input;
  zin::bind_mouse(3, kZoomLock);
  for (bool fixed : {false, true}) {
    zfix::set_all(fixed);
    EXPECT(zin::set_callback(kZoomLock, count_command) == static_cast<unsigned>(fixed));
    input.mouse.buttons[2] = 0x80;
    zin::poll(true);
    EXPECT(calls[kZoomLock] == static_cast<int>(fixed));
    EXPECT(zin::command(kZoomLock) == zin::kPressed);
    input.mouse.buttons[2] = 0;
    zin::poll(true);
    EXPECT(zin::command(kZoomLock) == zin::kReleased);
  }
  EXPECT(zin::set_callback(-1, count_command) == 0);
  EXPECT(zin::set_callback(167 + zin::kExtraCommands, count_command) == 0);
  EXPECT(zin::set_callback(kNextWeapon, count_command) && zin::set_callback(kPreviousWeapon, count_command));
  input.weapon_edges = true;
  zin::poll(false);
  zin::state().map->enabled = 0;
  input.overlay = zin::kHeld;
  zin::poll(true);
  EXPECT(!input.saw_enabled && zin::command(kNextWeapon) == 0);
  zin::state().map->enabled = 1;
  zin::set_char_callback([](int32_t, int32_t, uintptr_t) {}, 0);
  zin::poll(true);
  EXPECT(input.saw_text && input.saw_enabled);
  EXPECT(calls[kNextWeapon] == 0 && calls[kPreviousWeapon] == 0);
  zin::set_char_callback(nullptr, 0);
  zin::poll(true);
  EXPECT(calls[kNextWeapon] == 1 && calls[kPreviousWeapon] == 1);
  EXPECT(zin::command(kNextWeapon) == zin::kHeld);
  EXPECT(zin::set_callback(kPreviousWeapon, nullptr) == 1);
  zin::poll(true);
  EXPECT(calls[kNextWeapon] == 2 && calls[kPreviousWeapon] == 1);

  // A callback can pop and destroy its own map mid-dispatch.
  zin::set_callback(kPreviousWeapon, count_command);
  zin::push_map(nullptr);
  zin::set_callback(kNextWeapon, [](int32_t) { zin::pop_map(); });
  zin::poll(true);
  EXPECT(zin::current_map() == zin::state().base.get() && calls[kPreviousWeapon] == 1);

  // A device callback (the mouse read's) can pop and free the map too: the
  // extended dispatch after it must not read the freed map.
  zin::push_map(nullptr);
  zin::bind_mouse(3, kZoomLock);
  zin::set_callback(kZoomLock, [](int32_t) { zin::pop_map(); });
  input.mouse.buttons[2] = 0x80;
  zin::poll(true);
  input.mouse.buttons[2] = 0;
  EXPECT(zin::current_map() == zin::state().base.get());
}

// #693: the commands past the saved map take a callback (only with fixes on),
// fire it from the input bindings file's press, and never touch `bindings`.
TEST(controls_input_extra_commands_have_callbacks_but_no_saved_keys) {
  ScopedInput input;
  const std::vector<uint32_t> saved(zin::state().map->bindings, zin::state().map->bindings + 167);
  zfix::set_all(false);
  EXPECT(zin::set_callback(kLanceSelect1, count_command) == 0);
  zfix::set_all(true);
  EXPECT(zin::set_callback(kLanceSelect1, count_command) == 1);
  input.lancemate_edge = true;
  zin::poll(true);
  EXPECT(calls[kLanceSelect1] == 1);
  zin::bind(kLanceSelect1, "CMD_LANCE_SELECT1", 0x02, 0, 1, 1);  // ignored: no saved slot
  EXPECT(std::equal(saved.begin(), saved.end(), zin::state().map->bindings));
  zin::push_map(nullptr);  // a pushed copy keeps the callback
  zin::poll(true);
  EXPECT(calls[kLanceSelect1] == 2);
  zin::pop_map();
  zin::map_reset(true);
  zin::poll(true);
  EXPECT(calls[kLanceSelect1] == 2);
}

TEST(controls_cfg_skips_an_unknown_command_name) {
  for (bool fixed : {true, false}) {
    fresh();
    mech3::controls_set_defaults();
    zfix::set_all(fixed);
    write("keys\\unknown.zrd", "( KEYS ( 3 (CMD_THROTTLE1 keya(0x02)) (CMD_LANCE_SELECT1 keya(0x02)) ) )\n");
    mech3::controls_load("keys\\unknown.zrd");
    // The original binds the unknown name's 1 to command 0, which takes it
    // from THROTTLE1; fixed, the row is skipped and THROTTLE1 keeps 1.
    EXPECT(zin::key1_of(0x1b) == (fixed ? 0x02u : 0u));
    zfix::set_all(true);
  }
}

TEST(controls_input_suppresses_only_constituent_sources) {
  ScopedInput input;
  zin::bind(kZoomLock, nullptr, zin::kCtrl | 0x11, 0x39, 1, 3);
  zin::set_callback(kZoomLock, count_command);
  input.suppress = true;
  input.mouse.buttons[2] = 0x80;
  input.events = {{0x1d, 0x80}, {0x11, 0x80}};
  zin::poll(true);
  EXPECT(zin::key_state(zin::kCtrl | 0x11) == zin::kPressed);
  EXPECT(calls[kZoomLock] == 0 && zin::command(kZoomLock) == 0);
  input.events = {{0x1d, 0}, {0x39, 0x80}};
  zin::poll(true);
  EXPECT(calls[kZoomLock] == 1 && zin::command(kZoomLock) == zin::kPressed);
  zin::state().joy.buttons[0] = 0x80;
  zin::poll(true);
  EXPECT(zin::command(kZoomLock) == (zin::kHeld | zin::kPressed));
}

// BT-167 (controls.md, "Ours: GYRO PAUSE"): CMD_GYRO_PAUSE takes command 0x0a, which nothing used, so a controls file
// and a DefaultCmdMap block saved before it (tests/data/controls, by make_fixture.cpp on the build before, main
// 845f590cb) give every command the same bindings, names and axes as that build read them; the new command unbound.
namespace {
const std::string kFixture = std::string(MW3_SOURCE_DIR) + "/tests/data/controls";
std::string slurp(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  std::ostringstream s;
  s << f.rdbuf();
  // Ours (#766): Core Critical's .gitattributes checks the fixtures out with LF
  // line ends on every platform, while controls_save writes text mode as the
  // original does (CRLF on Windows), so line ends are left out of the compare.
  std::string text = s.str();
  text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
  return text;
}
struct Want {
  std::map<std::string, std::vector<uint32_t>> slots;  // "reg 5" / "slot 5" -> key1 key2 joy mouse
  std::map<std::string, int32_t> names;
  std::vector<std::string> axes;
};
Want read_want() {
  Want w;
  std::istringstream in(slurp(kFixture + "/want.txt"));
  std::string kind;
  while (in >> kind) {
    if (kind == "name") {
      std::string n, c;
      in >> n >> c;
      w.names[n] = static_cast<int32_t>(std::stoul(c, nullptr, 16));
    } else if (kind == "axis") {
      std::string line;
      std::getline(in, line);
      w.axes.push_back(line);
    } else {
      std::string c, v[4];
      in >> c >> v[0] >> v[1] >> v[2] >> v[3];
      for (const std::string& x : v) w.slots[kind + " " + c].push_back(static_cast<uint32_t>(std::stoul(x, nullptr, 16)));
    }
  }
  return w;
}
int slots_differing(const Want& w, const char* kind, bool joy = true, int32_t skip = -1) {
  int bad = 0;
  for (int32_t c = 0; c < mech3::kCommandCount; ++c) {
    if (c == skip) continue;
    char key[16];
    std::snprintf(key, sizeof key, "%s %x", kind, c);
    auto it = w.slots.find(key);
    const std::vector<uint32_t> got = {zin::key1_of(c), zin::key2_of(c), joy ? zin::joy_of(c) : 0, zin::mouse_of(c)};
    std::vector<uint32_t> want = it == w.slots.end() ? std::vector<uint32_t>{} : it->second;
    if (!joy && want.size() == 4) want[2] = 0;
    if (want != got) {
      if (++bad <= 4)
        std::printf("  %s: %x %x %x %x\n", key, got[0], got[1], got[2], got[3]);
    }
  }
  return bad;
}
struct BlockHost : zin::Host {
  uint32_t* settings_block(const char* name, uint32_t size) override {
    zreg::Entry* e = zreg::create(name, zreg::kBlock, size, zreg::kUser);
    return e ? reinterpret_cast<uint32_t*>(e->data) : nullptr;
  }
};
}  // namespace

TEST(controls_bt167_gyro_pause_keeps_files_and_blocks_saved_before_it) {
  const zfix::Options saved = zfix::options();
  zfix::options().fixed = true;
  const Want w = read_want();
  EXPECT(w.names.size() == 105 && w.axes.size() == 4 && w.names.count("CMD_GYRO_PAUSE") == 0);
  const std::string before = slurp(kFixture + "/keys/pre-bt167.zrd");

  // The file, read over the defaults as the start does.
  fresh();
  write("keys\\pre-bt167.zrd", before);
  mech3::controls_set_defaults();
  mech3::controls_load("keys\\pre-bt167.zrd");
  const int file_bad = slots_differing(w, "slot");
  int names_bad = 0;
  for (const auto& n : w.names) names_bad += mech3::controls_command(n.first.c_str()) != n.second;
  const auto& names = mech3::controls_setup().names;
  std::printf("  the file: %d slot(s) and %d name(s) differ; %zu names, CMD_GYRO_PAUSE %#x\n", file_bad, names_bad,
              names.size(), names.count("CMD_GYRO_PAUSE") ? names.at("CMD_GYRO_PAUSE") : -1);
  EXPECT(file_bad == 0 && names_bad == 0);
  EXPECT(names.size() == w.names.size() + 1 && names.count("CMD_GYRO_PAUSE") && names.at("CMD_GYRO_PAUSE") == mech3::kGyroPause);
  EXPECT(zin::key1_of(mech3::kGyroPause) == 0 && zin::joy_of(mech3::kGyroPause) == 0 && zin::mouse_of(mech3::kGyroPause) == 0);
  int axes_bad = 0;
  for (int i = 0; i < 4; ++i) {
    const mech3::AxisBinding& a = mech3::axis_table().axes[i];
    char line[96];
    std::snprintf(line, sizeof line, " %d %.6f %.6f %.6f", static_cast<int>(a.source), a.scale, a.offset, a.deadzone);
    axes_bad += w.axes[i] != line;
  }
  EXPECT(axes_bad == 0);
  // The Cockpit group lists it last; no other group or row moved.
  const mech3::ControlGroup& cockpit = mech3::controls_setup().groups[4];
  EXPECT(mech3::controls_group_count() == 7 && cockpit.commands.size() == 12 && cockpit.commands.back() == mech3::kGyroPause &&
         cockpit.commands[10] == 0x3a);

  // Saved again: the file before plus one line, (CMD_GYRO_PAUSE), in its strcmp place.
  mech3::controls_save("keys\\now.zrd");
  std::string now = slurp(kDir + "/keys/now.zrd");
  const std::string line = "\t\t(CMD_GYRO_PAUSE)\n";
  const size_t at = now.find(line);
  EXPECT(at != std::string::npos && now.find("\t\t(CMD_HUD_TOGGLE") == at + line.size());
  if (at != std::string::npos) now.erase(at, line.size());
  EXPECT(now == before);
  // Bound and saved: read back, bound, the rest as before; read the original's way (fixes off), an unknown name, so
  // its keys go to command 0 (none), and every other command reads as before.
  zin::bind(mech3::kGyroPause, nullptr, 0x15, 0, 11, 0);  // Y, the d-pad's up
  mech3::controls_save("keys\\bound.zrd");
  EXPECT(slurp(kDir + "/keys/bound.zrd").find("\t\t(CMD_GYRO_PAUSE\tkeya(0x15)\tjoybtn(0xb))\n") != std::string::npos);
  mech3::controls_set_defaults();
  mech3::controls_load("keys\\bound.zrd");
  EXPECT(zin::key1_of(mech3::kGyroPause) == 0x15 && zin::joy_of(mech3::kGyroPause) == 11 &&
         slots_differing(w, "slot", true, mech3::kGyroPause) == 0);
  // The original's buttons stop at 10 (FIX (B) past it), so its reading is compared on the keys and mouse.
  zfix::options().fixed = false;
  mech3::controls_setup() = mech3::ControlsSetup{};
  mech3::controls_set_defaults();
  mech3::controls_load("keys\\bound.zrd");
  std::printf("  read as the original: CMD_GYRO_PAUSE -> %#x, Y runs %#x\n", mech3::controls_command("CMD_GYRO_PAUSE"),
              zin::key1_command(0x15));
  EXPECT(mech3::controls_command("CMD_GYRO_PAUSE") == 0 && zin::key1_command(0x15) == 0 && slots_differing(w, "slot", false) == 0);
  zfix::options().fixed = true;

  // The DefaultCmdMap block, read back by the settings store as the start does: the same size, every slot the same.
  const std::string reg_dir = kDir + "/reg";
  std::error_code ec;
  std::filesystem::create_directories(reg_dir, ec);
  { std::ofstream(reg_dir + "/settings.reg", std::ios::binary) << slurp(kFixture + "/settings.reg"); }
  {
    platform::RegFile reg(reg_dir + "/settings.reg");
    BlockHost host;
    zreg::set_settings(&reg);
    zreg::init("MicroProse", "MechWarrior 3", "1.0", zreg::Machine{}, 0);
    zin::set_host(&host);
    zin::init(mech3::kCommandCount, "DefaultCmdMap");
    mech3::controls_setup() = mech3::ControlsSetup{};
    mech3::controls_set_defaults();
    EXPECT(zreg::read_all() == 1);
    zin::map_refresh();
    const int reg_bad = slots_differing(w, "reg");
    std::printf("  the block: %d slot(s) differ\n", reg_bad);
    EXPECT(reg_bad == 0);
    zin::set_host(nullptr);
    zin::init(mech3::kCommandCount, "DefaultCmdMap");  // off the store's block before it is freed
    zreg::shutdown();
    zreg::set_settings(nullptr);
  }
  zfix::options() = saved;
}

// Issue 1156: the pointer's scaled place keeps the part of a pixel the reads
// carry, at the mouse's old speed: its whole pixel is the same as before.
TEST(mouse_pointer_place_keeps_the_carried_fraction) {
  ScopedInput input;
  zfix::options().precise_mouse = false;
  zin::State& s = zin::state();
  s.width = 640, s.height = 480;
  s.centre_x = 320, s.centre_y = 240;
  s.scale_x = 1.0f / 320.0f, s.scale_y = 1.0f / 240.0f;
  s.accel_x = s.accel_y = 0.5f;
  s.mouse.x = 320, s.mouse.y = 240;
  auto close_to = [](float a, float b) { return std::fabs(a - b) < 1e-5f; };

  input.mouse.x = 3;  // 1.5 pixels, and half a count the host kept back: 0.25 more
  input.snapshot_mouse = input.mouse;
  input.carry_x = 0.5f;
  zin::mouse_read(false);
  EXPECT(s.mouse.x == 321 && close_to(s.mouse.fx, 1.0f / 320.0f));  // a host without fractions: the whole pixel

  s.mouse.x = 320, s.frac_x = 0.0f;
  input.has_carry = true;
  zin::mouse_read(false);
  EXPECT(s.mouse.x == 321 && close_to(s.mouse.fx, 1.75f / 320.0f));

  // What the next read will give, shown before it is taken: 0.7 counts more.
  input.pending_x = 0.7f;
  zin::MouseInfo preview;
  EXPECT(zin::mouse_preview(&preview));
  input.snapshot_mouse.x = 1;  // 0.5 kept back + 0.7: one whole count and 0.2
  input.carry_x = 0.2f;
  zin::mouse_read(false);
  EXPECT(close_to(preview.fx, s.mouse.fx) && close_to(s.mouse.fx, 2.1f / 320.0f));

  // Put somewhere: exactly there, whatever fractions the motion before left
  // carried, and only motion after that moves it.
  EXPECT(s.frac_x != 0.0f || input.carry_x != 0.0f);
  input.snapshot_mouse.x = 0;
  zin::mouse_set(100.6f / 320.0f, 0.0f);
  zin::mouse_read(false);
  EXPECT(close_to(s.mouse.fx, 100.6f / 320.0f));
  zin::mouse_centre();
  zin::mouse_read(false);
  EXPECT(close_to(s.mouse.fx, 0.0f));
  input.snapshot_mouse.x = 1;  // half a pixel
  zin::mouse_read(false);
  EXPECT(close_to(s.mouse.fx, 0.5f / 320.0f));
  input.snapshot_mouse.x = 100;

  // Held at the screen's edge, no fraction past it.
  s.mouse.x = 639;
  zin::mouse_read(false);
  EXPECT(s.mouse.x == 639 && close_to(s.mouse.fx, 319.0f / 320.0f));

  // With the fixes off, the original's whole pixel.
  zfix::options().fixed = false;
  s.mouse.x = 320;
  zin::mouse_read(false);
  EXPECT(close_to(s.mouse.fx * 320.0f, static_cast<float>(s.mouse.x - 320)));
}

// #1265: a shut-down or dead mech's step does not read the pointer, so its motion is not drawn ahead of the step.
TEST(pointer_preview_stops_while_the_mech_is_shut_down_or_dead) {
  constexpr int kMouseX = 9, kMouseY = 10, kPointerView = 2;
  constexpr int kDead = 10, kFallenFront = 13;
  ScopedInput input;
  input.pending_x = 5.0f;
  static mech3::Mech m;
  static mech3::PlayerControls c;
  m = mech3::Mech{};
  c = mech3::PlayerControls{};
  c.owner = &m;
  c.view = kPointerView;
  mech3::AxisTable& table = mech3::axis_table();
  const mech3::AxisTable saved_table = table;
  table.axes[1] = {kMouseX, 1.0f, 0.0f, 0.0f};
  table.axes[2] = {kMouseY, 1.0f, 0.0f, 0.0f};
  float x = 0.0f, y = 0.0f;
  EXPECT(c.preview_pointer(&x, &y, 1.0f));
  m.power_down_pending = true;
  EXPECT(!c.preview_pointer(&x, &y, 1.0f));
  m.power_down_pending = false, m.powered_down = true;
  EXPECT(!c.preview_pointer(&x, &y, 1.0f));
  m.powered_down = false;
  EXPECT(c.preview_pointer(&x, &y, 1.0f));
  m.anim_state = kDead;
  EXPECT(!c.preview_pointer(&x, &y, 1.0f));
  m.anim_state = kFallenFront;  // the step still reads the pointer
  EXPECT(c.preview_pointer(&x, &y, 1.0f));
  table = saved_table;
}
