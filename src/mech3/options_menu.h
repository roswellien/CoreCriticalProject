#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "mech3/menu_widgets.h"

// The option screens of the main menu and the pause screen (docs/menus.md):
// dlgOptions.zrd's GAME_OPTION_DIALOG and GFX_AUDIO_OPTIONDIALOG. Each reads
// the options into its buttons on entering (+0x10 with 0) and writes them back
// on ACCEPT (+0x10 with 1). Original file unknown: 0x00437f60..0x0043a710,
// between mech3\mech_data.cpp and mech3\mech_map.cpp.
namespace mech3 {

// BACK on the option screens (vtables 0x005bf5a8, 0x005bf7f8; +0x30 0x00428c60):
// the state's +0x28 only, no press sound.
class StateBackButton : public SlideButton {
 public:
  explicit StateBackButton(Engine& e) : SlideButton(e, -1) {}
  void on_left_up() override;        // 0x00428c60
};

// The CAMERA cycle (vtable 0x005bf458, +0x88 0x00437f90): 1st person (1),
// 3rd person high (0), 3rd person low (2).
class CameraCycle : public CycleButton {
 public:
  explicit CameraCycle(Engine& e) : CycleButton(e, -1) {}
  void after_bind() override;        // 0x00437f90
};

// The game options (vtable 0x005bee60), 0x1407c bytes.
// The game options' MouseAccelY for the invert box (0x00438100's ACCEPT).
float mouse_y_accel(float current, bool inverted);

// Ours (2026-11-02; moved 11-07 to the game options under INVERT
// MOUSE Y, where a player meets it first): MOUSE SENSITIVITY, MouseAccelX and Y's magnitude (Y keeping its sign, the game
// options' invert box), 0.1 to 5.0 in tenths, the original's 1.3 by default;
// its slider (our record edit, patch12::apply_ours) bound only where the
// program turns it on (the probes run the original's screens).
constexpr float kSensitivityLow = 0.1f, kSensitivityHigh = 5.0f;  // 0.5 to 3.0 until the raw mouse (issue #15)
float sensitivity_of_slider(float v);   // the slider's 0..1 to a magnitude, in tenths
float slider_of_sensitivity(float s);   // and back
bool& options_sensitivity_slider();     // on in the program (GameEngine)

// Ours: a press on the bar sets it there, as the volumes' (VolumeSlider), with their +0x8c (set_value,
// 0x0059e350) so the fill follows the press; zTwoD's own (0x0059fad0) stores the value only (W18).
class SensitivitySlider : public ztwod::Slider {
 public:
  void on_left_up() override { set_from_mouse(); }
  void set_raw(float v) override { set_value(v); }
};

// Ours (2026-11-07): the UPGRADES page, one press from the options (its
// button under CONTROLS), our record edits (patch12::apply_ours): the rebuild's
// own switches, today the bug fixes and wide menus, saved to mw3.cfg through
// options_upgrades_saver (the program sets it). Bound only where the program
// turns it on (options_upgrades_page): the probes run the original's screens.
constexpr uint32_t kUpgradesScreenCtor = 0xf0000001;  // ours: not the exe's addresses
constexpr uint32_t kUpgradesStateCtor = 0xf0000002;
bool& options_upgrades_page();
Handle& options_upgrades_state();  // its menu object, made beside the option menus
std::function<void(const char* key, bool on)>& options_upgrades_saver();
// Ours (BT-26): a mw3.cfg line with a value of its own (gyrospeed=); the program sets it.
std::function<void(const char* key, const std::string& value)>& options_text_saver();
std::string gyro_speed_text(float speed);  // "0.25", "1", "1.5"

class GameOptionsScreen : public MenuScreen {
 public:
  GameOptionsScreen(Engine& e, Handle state);  // 0x004379f0
  ~GameOptionsScreen() override = default;  // 0x00438490 (deleting 0x00438470)
  void apply(int32_t to_options) override;  // +0x10  0x00438100

  // ACCEPT (vtable 0x005bf648, +0x30 0x00437f60): applied, the settings
  // written to the registry, then the state's +0x28.
  class AcceptButton : public SlideButton {
   public:
    explicit AcceptButton(Engine& e) : SlideButton(e, -1) {}
    void on_left_up() override;      // 0x00437f60
  };
  // GFX_AUDIO_OPTIONS and CONTROLS_CFG (vtables 0x005bef20, 0x005bee80; +0x30
  // 0x004380c0, 0x004380e0): push their menu object, no press sound.
  class PushButton : public SlideButton {
   public:
    PushButton(Engine& e, uint32_t global) : SlideButton(e, -1), target(global) {}
    void on_left_up() override;      // 0x004380c0 / 0x004380e0
    uint32_t target;                 // [0x0060986c] or [0x00609870]
  };
  // Ours: UPGRADES pushes the upgrades page's menu object.
  class UpgradesButton : public SlideButton {
   public:
    explicit UpgradesButton(Engine& e) : SlideButton(e, -1) {}
    void on_left_up() override;
  };

  AcceptButton accept;               // +0x111ec  ACCEPT
  StateBackButton back;              // +0x113d8  BACK
  LevelCycle difficulty;             // +0x115c4  DIFFICULTY: GameIntensity
  CameraCycle camera;                // +0x119e8  CAMERA
  AlertCycle invincible;             // +0x11e0c  INVINCIBLE (ON in red)
  AlertCycle infinite_ammo;          // +0x1223c  INFINITE_AMMO (ON in red)
  AlertCycle heat;                   // +0x1266c  HEAT_MGMT (OFF in red)
  OnOffCycle torso;                  // +0x12a9c  TORSO_AUTO_RTN
  OnOffCycle throttle;               // +0x12ec0  THROTTLE_CONST
  OnOffCycle jump_jets;              // +0x132e4  MW2JJETS
  OnOffCycle invert_y;               // +0x13708  CMD_INVERT_MOUSE_Y: MouseAccelY's sign
  PushButton gfx_audio;              // +0x13b2c  GFX_AUDIO_OPTIONS
  PushButton controls;               // +0x13d18  CONTROLS_CFG
  ztwod::Image lines{0};             // +0x13f04  LINES
  ztwod::Image lines1{0};            // +0x13fc0  LINES1
  SensitivitySlider sensitivity;     // ours: MOUSE_SENSITIVITY (options_sensitivity_slider)
  bool has_sensitivity = false;      // bound
  OnOffCycle raw_mouse;              // ours: RAW_MOUSE under it (issue #15; with options_sensitivity_slider)
  ztwod::Image raw_mouse_box{0};     // RAW_MOUSE_BOX, the row's box
  bool has_raw_mouse = false;        // bound
  OnOffCycle rumble;                 // ours: RUMBLE under RAW_MOUSE (issue #22, upgrades/settings/rumble.h)
  ztwod::Image rumble_box{0};        // RUMBLE_BOX, the row's box
  bool has_rumble = false;           // bound
  UpgradesButton upgrades;           // ours: UPGRADES (options_upgrades_page)
  bool has_upgrades = false;         // bound
};

// Ours: the upgrades page (UPGRADES_DIALOG), the game options' look: the five
// switches (upgrades/settings, docs/upgrades-sort.md) and wide menus, applied
// on ACCEPT and saved, with the Small fixes list to read. In a network game a
// joiner's show the host's, greyed (upgrades::hosts()).
// Ours (BT-26): GYRO SPEED's steps, the gyro's turn per turn of the pad (zfix gyro_speed).
const std::vector<float>& gyro_speeds();
int32_t gyro_speed_step(float speed);  // the step nearest
// Ours (BT-167): GYRO AIM's OFF, ON and WHILE HELD (zfix gyro_aim 0, 1, 2).
class GyroAimCycle : public CycleButton {
 public:
  explicit GyroAimCycle(Engine& e) : CycleButton(e, -1) {}
  void after_bind() override;
};

class GyroSpeedCycle : public CycleButton {
 public:
  explicit GyroSpeedCycle(Engine& e) : CycleButton(e, -1) {}
  void after_bind() override;
};

class UpgradesScreen : public MenuScreen {
 public:
  UpgradesScreen(Engine& e, Handle state);
  void apply(int32_t to_options) override;
  class AcceptButton : public SlideButton {
   public:
    explicit AcceptButton(Engine& e) : SlideButton(e, -1) {}
    void on_left_up() override;
  };
  // Ours (BT-154): SWITCH_UP, SWITCH_DOWN
  class SwitchArrow : public ShellButton {
   public:
    SwitchArrow(Engine& e, UpgradesScreen* s, int32_t step) : ShellButton(e, -1), screen(s), by(step) {}
    void on_left_up() override;
    void after_bind() override { flags &= ztwod::kHidden; }
    UpgradesScreen* screen;
    int32_t by;
  };
  // Ours (BT-154; docs/menus.md)
  static constexpr int32_t kShown = 7;
  static constexpr int32_t kRows = 11;  // the switches (rows)
  void scroll_switches(int32_t by);
  void update(float dt) override;
  // The list: read only, no row lit or picked.
  class ReadList : public FileList {
   public:
    explicit ReadList(Engine& e) : FileList(e, -1) {}
    bool can_light(int32_t) override { return false; }
    void select(int32_t) override {}
  };
  AcceptButton accept;
  StateBackButton back;
  OnOffCycle water, mfb_regroup, improved_ai, artemis, small_fixes;  // the five, upgrades::switches()' order
  OnOffCycle wide_menus;             // WIDE_MENUS
  OnOffCycle precise_mouse;          // PRECISE_MOUSE (issue #10): local, like WIDE_MENUS
  OnOffCycle mouse_vector;           // MOUSE_VECTOR (BT-61): local too
  OnOffCycle lab_drag;               // LAB_DRAG (BT-60): local too
  GyroAimCycle gyro_aim;             // GYRO_AIM (BT-26, BT-167): local too
  GyroSpeedCycle gyro_speed;         // GYRO_SPEED (BT-26): gyro_speeds()' steps
  ReadList small_list;               // SMALL_LIST: upgrades::small_fixes_list()
  ztwod::Image lines{0};             // LINES
  ztwod::Image lines1{0};            // LINES1
  ztwod::Image box[9] = {ztwod::Image{0}, ztwod::Image{0}, ztwod::Image{0}, ztwod::Image{0}, ztwod::Image{0},
                         ztwod::Image{0}, ztwod::Image{0}, ztwod::Image{0}, ztwod::Image{0}};  // BOX1..BOX9: each switch's box
  ztwod::Text note;                  // what off means, or that they are the host's
  OnOffCycle* five[5] = {&water, &mfb_regroup, &improved_ai, &artemis, &small_fixes};
  CycleButton* rows[kRows] = {&water, &mfb_regroup, &improved_ai, &artemis, &small_fixes, &wide_menus,
                              &precise_mouse, &mouse_vector, &lab_drag, &gyro_aim, &gyro_speed};  // top to bottom
  SwitchArrow switch_up, switch_down;  // SWITCH_UP, SWITCH_DOWN
  int32_t row_y[kRows] = {};           // each row's y as bound: the slots (the first kShown used)
  int32_t top = 0;                     // the first switch shown
  int32_t wheel_z = 0;                 // platform::list_wheel_notch's
  bool wheel_read = false;
};

// MUSICSLIDER and SFXSLIDER (vtables 0x005bffb0, 0x005bff20), 0x18c bytes: a
// press sets the volume (+0x30 0x00439470: CDVolume, 0x00439490: SoundVolume).
class VolumeSlider : public ztwod::Slider {
 public:
  VolumeSlider(Engine& e, bool music) : e_(e), music_(music) {}
  ztwod::Rect* get_rect() override;  // +0x2c  0x0043a6f0
  void on_left_up() override;        // +0x30
  bool read_control(zrdr::Node* node, ztwod::Dialog* dialog) override;  // +0x84  0x0043a6c0
  void set_raw(float v) override { set_value(v); }  // +0x8c  0x0059e350

  uint8_t reading = 0;               // +0x188  !FastMenu inside read_control (get_rect: none)

 private:
  Engine& e_;
  bool music_;                       // which subclass (its vtable)
};

// RESOLUTION (vtable 0x005bfc80, +0x88 0x004394b0): the modes the device can
// run, by 0x004ab860's range.
class ResolutionCycle : public CycleButton {
 public:
  explicit ResolutionCycle(Engine& e) : CycleButton(e, -1) {}
  void after_bind() override;        // 0x004394b0
  void rebuild(int32_t device);      // 0x0043a470
};

// TEXTURES (vtable 0x005bfb30, +0x88 0x00439550): the texture memory sizes.
class TextureCycle : public CycleButton {
 public:
  explicit TextureCycle(Engine& e) : CycleButton(e, -1) {}
  void after_bind() override;        // 0x00439550
  void rebuild(int32_t device);      // 0x0043a310
};

// VIDEO_DEVICE (vtable 0x005bfbd8): Software Render (-1) and the 3D cards.
class DeviceCycle : public CycleButton {
 public:
  explicit DeviceCycle(Engine& e) : CycleButton(e, -1) {}
  void on_left_up() override;        // +0x30  0x0043a0d0: then the screen follows the device
  void after_bind() override;        // +0x88  0x004394d0
};

// SOUND_QUALITY (vtable 0x005bfa88, +0x88 0x00439570): HIGH (0), LOW (2).
class SoundCycle : public CycleButton {
 public:
  explicit SoundCycle(Engine& e) : CycleButton(e, -1) {}
  void after_bind() override;        // 0x00439570
};

// The graphics and audio options (vtable 0x005bf7d8), 0x13f9c bytes.
class GfxAudioScreen : public MenuScreen {
 public:
  GfxAudioScreen(Engine& e, Handle state);  // 0x00438f60
  ~GfxAudioScreen() override = default;  // 0x00439ce0 (deleting 0x00439cc0)
  void apply(int32_t to_options) override;  // +0x10  0x004395c0
  void device_changed(int32_t device);  // 0x00439a90 (and inline in 0x0043a0d0)

  // ACCEPT (vtable 0x005bf898, +0x30 0x00439440): the pop queued, then the
  // state's screen applied.
  class AcceptButton : public SlideButton {
   public:
    explicit AcceptButton(Engine& e) : SlideButton(e, -1) {}
    void on_left_up() override;      // 0x00439440
  };

  VolumeSlider music;                // +0x111ec  MUSICSLIDER: CDVolume
  VolumeSlider sfx;                  // +0x11378  SFXSLIDER: SoundVolume
  OnOffCycle shadows;                // +0x11504  SHADOWS: Shadow
  OnOffCycle self_shadows;           // +0x11928  SELF_SHADOWS: ShadowParts
  OnOffCycle lighting;               // +0x11d4c  LIGHTING: GfxFlags bit 0
  ResolutionCycle resolution;        // +0x12170  RESOLUTION: InGameVMode
  DeviceCycle device;                // +0x12594  VIDEO_DEVICE: HWCardDev
  TextureCycle textures;             // +0x129b8  TEXTURES: TextureMemory
  SoundCycle sound;                  // +0x12ddc  SOUND_QUALITY: SoundLOD
  LevelCycle detail;                 // +0x13200  OBJECT_DETAIL: ObjectLOD (2 - level)
  LevelCycle effects;                // +0x13624  SPECIAL_EFFECTS: EffectsLevel (2 - level)
  AcceptButton accept;               // +0x13a48  ACCEPT
  StateBackButton back;              // +0x13c34  BACK
  ztwod::Image lines{0};             // +0x13e20  LINES
  ztwod::Image lines1{0};            // +0x13edc  LINES1
  int32_t device_on_entry = 0;       // +0x13f98  VIDEO_DEVICE's when the screen was read
};

}  // namespace mech3
