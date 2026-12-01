// mech3's controls setup on the real zInput map, and the fixes the
// differential test cannot reach (the original crashes or hangs there).
#include <cstdio>
#include <cstring>
#include <string>

#include "check.h"
#include "gamez/zinput/zinput.h"
#include "gamez/zreader/zreader.h"
#include "gamez/zutil/zfix.h"
#include "gamez/zutil/zutl_path.h"
#include "mech3/controls_cfg.h"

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

// Playtest W40: a map saved with the quit box up (mouse button 1 on nothing,
// TRIGGER1 without a mouse button) gets the button back on TRIGGER1; maps the
// player rebound on purpose stay as they are.
TEST(controls_repair_mouse_fire_only_mends_the_quit_boxs_damage) {
  fresh();
  mech3::controls_set_defaults();
  EXPECT(!mech3::controls_repair_mouse_fire());  // the defaults: nothing to mend
  zin::bind_mouse(0, 0x3d);                       // as the quit box (0x0048e2d0) unbinds it
  EXPECT(zin::mouse_of(0x3d) == 0 && zin::mouse_command(1) == 0);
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

TEST(controls_stock_axes_and_missing_files) {
  fresh();
  mech3::controls_set_defaults();
  mech3::controls_save("keys\\stock.zrd");  // the table as it starts: the joystick's defaults
  mech3::controls_load("keys\\stock.zrd");
  EXPECT(mech3::axis_table().stock == 1);
  mech3::controls_load("keys\\nothing.zrd");  // no file: nothing changes
  EXPECT(mech3::axis_table().stock == 1 && zin::key1_of(0x3d) == 0x39);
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
