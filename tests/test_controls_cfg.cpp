// mech3's controls setup on the real zInput map, and the fixes the
// differential test cannot reach (the original crashes or hangs there).
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "check.h"
#include "gamez/zinput/zinput.h"
#include "gamez/zreader/zreader.h"
#include "gamez/zutil/zfix.h"
#include "gamez/zutil/zutl_path.h"
#include "gamez/zutil/zutl_reg.h"
#include "mech3/controls_cfg.h"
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

// BT-167 (controls.md, "Ours: GYRO PAUSE"): CMD_GYRO_PAUSE takes command 0x0a, which nothing used, so a controls file
// and a DefaultCmdMap block saved before it (tests/data/controls, by make_fixture.cpp on the build before, main
// 845f590cb) give every command the same bindings, names and axes as that build read them; the new command unbound.
namespace {
const std::string kFixture = std::string(MW3_SOURCE_DIR) + "/tests/data/controls";
std::string slurp(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  std::ostringstream s;
  s << f.rdbuf();
  return s.str();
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
