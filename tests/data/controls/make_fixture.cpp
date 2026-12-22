// BT-167: the controls fixture, written by a build from before CMD_GYRO_PAUSE (docs/controls.md, "Ours: GYRO PAUSE").
// Linked against that build's libmw3core.a; it does what the game's start and the controls screen do:
//   c++ -std=c++17 -I src tests/data/controls/make_fixture.cpp build/libmw3core.a -o make_fixture
//   ./make_fixture OUT_DIR
// OUT_DIR gets settings.reg (the DefaultCmdMap block), keys/pre-bt167.zrd and want.txt: each slot's bindings in the
// block (reg) and as that build reads the file back over the defaults (slot), each name's command, the axes.
#include <cstdio>
#include <string>

#include "gamez/zinput/zinput.h"
#include "gamez/zutil/zfix.h"
#include "gamez/zutil/zutl_path.h"
#include "gamez/zutil/zutl_reg.h"
#include "mech3/controls_cfg.h"
#include "platform/reg_file.h"

namespace {
struct Host : zin::Host {
  uint32_t* settings_block(const char* name, uint32_t size) override {
    zreg::Entry* e = zreg::create(name, zreg::kBlock, size, zreg::kUser);
    return e ? reinterpret_cast<uint32_t*>(e->data) : nullptr;
  }
};

struct Bind {
  int32_t cmd;
  uint32_t key1, key2, joy, mouse;
};
const Bind kBinds[] = {
    {0x18, 0xc8, 0x11, 0, 0},      // THROTTLE_UP: Up and W
    {0x3d, 0x1d, 0, 17, 1},        // TRIGGER1: Left Ctrl, pad button 17, the left mouse button
    {0x0c, 0, 0, 0x80, 0},         // JJ_UP: button 128
    {0x17, 0x26, 0, 0, 3},         // FREELOOK: L, the middle button
    {0x06, 0x2e, 0, 0, 0},         // CENTER_TORSO: C, taken from CROUCH
    {0x46, 0x12, 0, 12, 0},        // TARGET_NEXT_E: E, button 12
    {0x15, 0x52, 0, 16, 0},        // ZOOM_LOCK: Keypad 0, button 16
    {0x6e, 0, 0, 0, 0},            // MASC: nothing
    {0x67, 0x153, 0x430, 0, 0},    // LOOK_REAR: Alt+Keypad ., Shift+B
    {0xa5, 0x413, 0x22, 0, 0},     // RADAR_MAP_TOGGLE: Shift+R, G
    {0x70, 0x29, 0, 9, 0},         // MESSAGE_TOGGLE: `, button 9
};
}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) return 2;
  const std::string out = argv[1];
  zfix::options().fixed = true;  // as a player's game
  platform::RegFile reg(out + "/settings.reg");
  zreg::set_settings(&reg);
  zreg::init("MicroProse", "MechWarrior 3", "1.0", zreg::Machine{}, 0);
  static Host host;
  zin::set_host(&host);
  zin::init(0xa7, "DefaultCmdMap");
  zutl::set_write_dir(out);
  mech3::controls_set_defaults();
  for (const Bind& b : kBinds) zin::bind(b.cmd, nullptr, b.key1, b.key2, b.joy, b.mouse);
  zin::map_refresh();
  mech3::AxisTable& t = mech3::axis_table();
  t.axes[0] = {7, -0.5f, 0.5f, 0.1f};  // throttle on Slider0
  t.axes[1] = {9, 1.25f, 0.0f, 0.0f};  // twist on the mouse's X
  t.axes[2] = {10, -1.0f, 0.0f, 0.02f};
  t.axes[3] = {1, -1.0f, 0.0f, 0.0f};
  mech3::controls_save("keys\\pre-bt167.zrd");
  mech3::controls_keep_saved();
  mech3::controls_write_settings();
  std::FILE* f = std::fopen((out + "/want.txt").c_str(), "w");
  if (!f) return 1;
  for (int32_t c = 0; c < 0xa7; ++c)  // the block saved: what the registry's read gives back
    std::fprintf(f, "reg %x %x %x %x %x\n", c, zin::key1_of(c), zin::key2_of(c), zin::joy_of(c), zin::mouse_of(c));

  // What this build reads back: the file over the defaults, as the start does after the registry.
  mech3::controls_set_defaults();
  mech3::controls_load("keys\\pre-bt167.zrd");
  for (int32_t c = 0; c < 0xa7; ++c)
    std::fprintf(f, "slot %x %x %x %x %x\n", c, zin::key1_of(c), zin::key2_of(c), zin::joy_of(c), zin::mouse_of(c));
  for (const auto& n : mech3::controls_setup().names) std::fprintf(f, "name %s %x\n", n.first.c_str(), n.second);
  for (const mech3::AxisBinding& a : t.axes)
    std::fprintf(f, "axis %d %.6f %.6f %.6f\n", static_cast<int>(a.source), a.scale, a.offset, a.deadzone);
  std::fclose(f);
  zreg::shutdown();  // last: the map's bindings are its DefaultCmdMap entry
  return 0;
}
