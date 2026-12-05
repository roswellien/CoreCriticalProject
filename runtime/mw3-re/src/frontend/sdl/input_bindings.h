#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "gamez/zinput/zinput.h"

namespace sdlfe {

class InputBindingConfig {
 public:
  static constexpr size_t kOriginalCommands = 167;  // the saved command map's
  static constexpr size_t kCommandCount = kOriginalCommands + zin::kExtraCommands;
  static constexpr size_t kMaxCombos = 64;
  // The lancemate select commands (#693), past the original map: picked in the
  // lance command panel. Their keys live only in this file (KEY rows); a
  // command with no KEY row keeps its default key, 1 to 4.
  static constexpr unsigned kFirstLancemate = 167;
  static constexpr size_t kLancemates = 4;
  static constexpr size_t kMaxLancemateKeys = 2;  // a primary and a secondary
  static_assert(kFirstLancemate + kLancemates == kCommandCount);
  struct LancemateKey {
    unsigned scan = 0;  // a DirectInput scan code
    unsigned mods = 0;  // held modifiers, exactly: bit 0 Alt, bit 1 Ctrl, bit 2 Shift
  };
  struct LancemateKeys {
    std::array<LancemateKey, kMaxLancemateKeys> keys{};
    size_t count = 0;
  };

  // Ours (#781): frontend settings stay outside the saved game command map.
  struct Hotkey {
    unsigned scan = 0;  // a DirectInput scan code
    unsigned mods = 0;  // exactly: bit 0 Alt, bit 1 Ctrl, bit 2 Shift
  };
  struct PhotoHotkeys {
    Hotkey photo{0x57, 0};       // F11
    Hotkey screenshot{0x43, 0};  // F9
  };

  static InputBindingConfig read_file(const std::string& path) {
    constexpr size_t limit = 65536;
    std::ifstream file(std::filesystem::u8path(path), std::ios::binary);
    if (!file) throw std::runtime_error("Cannot open MW3 input bindings: " + path);
    std::string bytes(limit + 1, '\0');
    file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (file.bad() || (!file.eof() && file.fail()))
      throw std::runtime_error("Cannot read MW3 input bindings: " + path);
    if (file.gcount() > static_cast<std::streamsize>(limit))
      throw std::runtime_error("MW3 input bindings exceed 64 KiB");
    bytes.resize(static_cast<size_t>(file.gcount()));

    InputBindingConfig config;
    std::string_view remaining(bytes);
    bool header = false;
    while (!remaining.empty()) {
      const size_t end = remaining.find('\n');
      auto line = remaining.substr(0, end);
      if (end != remaining.npos && !line.empty() && line.back() == '\r') line.remove_suffix(1);
      remaining.remove_prefix(end == remaining.npos ? remaining.size() : end + 1);
      const auto kind = token(line);
      if (kind.empty()) continue;
      if (!header) {
        if (kind != "CC_MW3_INPUT_V1") throw std::runtime_error("Unknown MW3 input header");
        header = true;
      } else {
        config.read_binding(kind, line);
      }
      if (!token(line).empty()) throw std::runtime_error("Unexpected MW3 input fields");
    }
    if (!header) throw std::runtime_error("Missing MW3 input header");
    config.require_distinct_lancemate_keys();
    config.require_distinct_photo_hotkeys();  // Ours (#781): validate the final keys, in any row order.
    return config;
  }

  size_t binding_count() const { return combos_.size() + mouse_count_ + lancemate_rows_; }
  uint32_t mouse_wheel_mask() const { return wheel_mask_; }
  bool has_command_binding(int32_t cmd) const {
    return cmd > 0 && static_cast<size_t>(cmd) < commands_.size() && commands_[cmd];
  }
  // Lancemate `index` (0 to 3): its keys, the default 1 to 4 (DirectInput
  // 0x02 to 0x05) when the file gave no KEY row for it, none after KEY NONE.
  LancemateKeys lancemate_keys(size_t index) const {
    if (lancemate_keys_given_[index]) return lancemate_keys_[index];
    LancemateKeys defaults;
    defaults.keys[0] = {static_cast<unsigned>(0x02 + index), 0};
    defaults.count = 1;
    return defaults;
  }
  unsigned lancemate_joystick_button(size_t index) const { return lancemate_joy_[index]; }
  // Ours (#781): callers observe the configuration loaded with the game bindings.
  const PhotoHotkeys& photo_hotkeys() const { return photo_hotkeys_; }

 private:
  friend class InputBindingState;
  struct Input {
    bool mouse = false;
    unsigned id = 0;
  };
  struct Combo {
    unsigned command, count;
    bool suppress;
    std::array<Input, 3> inputs{};
  };
  std::vector<Combo> combos_;
  std::array<unsigned, 8> mouse_commands_{};
  std::array<bool, kCommandCount> commands_{};
  size_t mouse_count_ = 0;
  uint32_t wheel_mask_ = 0;
  // Lancemates, by index 0 to 3. Their mouse buttons are apart from the
  // original commands' (mouse_commands_), so one button may serve a lancemate
  // and THROTTLE1-4, which the panel ignores.
  std::array<LancemateKeys, kLancemates> lancemate_keys_{};
  std::array<bool, kLancemates> lancemate_keys_given_{};  // a KEY row (or NONE) replaced the default
  std::array<unsigned, kLancemates> lancemate_joy_{};     // a joystick button 1 to 15, 0 none
  std::array<unsigned, 8> lancemate_mouse_{};             // by mouse id 4 to 7: lancemate index + 1
  size_t lancemate_rows_ = 0;
  // Ours (#781): omitted rows retain their own default, including in old V1 files.
  PhotoHotkeys photo_hotkeys_;
  std::array<bool, 2> photo_hotkeys_given_{};

  // Only space and tab separate fields. Comments and inline CR are invalid.
  static std::string_view token(std::string_view& line) {
    const size_t start = line.find_first_not_of(" \t");
    if (start == line.npos) return {};
    line.remove_prefix(start);
    auto field = line.substr(0, line.find_first_of(" \t"));
    line.remove_prefix(field.size());
    return field;
  }

  static unsigned number(std::string_view field, unsigned low, unsigned high, int base = 10) {
    if (base == 16 && (field.substr(0, 2) == "0x" || field.substr(0, 2) == "0X"))
      field.remove_prefix(2);
    if (field.empty()) throw std::runtime_error("Missing MW3 input number");
    unsigned value = 0;
    const auto end = field.data() + field.size();
    const auto result = std::from_chars(field.data(), end, value, base);
    if (result.ec != std::errc{} || result.ptr != end || value < low || value > high)
      throw std::runtime_error("Invalid MW3 input number: " + std::string(field));
    return value;
  }

  static Input physical_input(std::string_view field) {
    if (field.substr(0, 2) == "M:") return {true, number(field.substr(2), 1, 7)};
    if (field.substr(0, 2) != "K:") throw std::runtime_error("Expected K: or M: in MW3 combo");
    return {false, key_scan(field)};
  }

  // Ours (#781): F10 remains reserved for replay; F9/F11 use ordinary conflict checks.
  static unsigned key_scan(std::string_view field) {
    if (field.substr(0, 2) != "K:") throw std::runtime_error("Expected K: in MW3 input key");
    const unsigned scan = number(field.substr(2), 1, 255, 16);
    if (scan == 0x44)
      throw std::runtime_error("Reserved scan code in MW3 input key");
    return scan;
  }

  static uint32_t wheel_bit(unsigned id) { return id >= 6 ? 1u << (id - 6) : 0u; }

  void read_binding(std::string_view kind, std::string_view& line) {
    // Ours (#781): frontend hotkeys have names rather than game command numbers.
    if (kind == "HOTKEY") {
      read_photo_hotkey(line);
      return;
    }
    const unsigned command = number(token(line), 1, kCommandCount - 1);
    const bool lancemate = command >= kFirstLancemate;
    if (lancemate) {
      read_lancemate_binding(kind, command - kFirstLancemate, line);
      return;
    }
    commands_[command] = true;
    if (kind == "MOUSE") {
      const unsigned id = number(token(line), 4, 7);
      if (mouse_commands_[id]) throw std::runtime_error("Duplicate MW3 mouse binding");
      mouse_commands_[id] = command;
      ++mouse_count_;
      wheel_mask_ |= wheel_bit(id);
      return;
    }
    if (kind != "COMBO") throw std::runtime_error("Unknown MW3 input row");
    if (combos_.size() == kMaxCombos) throw std::runtime_error("Too many MW3 combos");
    const auto flag = token(line);
    if (flag != "0" && flag != "1") throw std::runtime_error("Expected MW3 suppression flag 0 or 1");
    const bool suppress = flag == "1";
    Combo combo{command, number(token(line), 2, 3), suppress};
    uint32_t wheels = 0;
    for (unsigned i = 0; i < combo.count; ++i) {
      const Input input = physical_input(token(line));
      for (unsigned j = 0; j < i; ++j) {
        if (combo.inputs[j].id == input.id && combo.inputs[j].mouse == input.mouse)
          throw std::runtime_error("Repeated physical input in MW3 combo");
      }
      combo.inputs[i] = input;
      if (input.mouse) wheels |= wheel_bit(input.id);
    }
    if (wheels == 3) throw std::runtime_error("Opposing wheels in MW3 combo");
    wheel_mask_ |= wheels;
    combos_.push_back(combo);
  }

  // Ours (#781): use the same modifier and scan grammar as the lancemate keys.
  void read_photo_hotkey(std::string_view& line) {
    const auto name = token(line);
    size_t index = 0;
    if (name == "SCREENSHOT") index = 1;
    else if (name != "PHOTO") throw std::runtime_error("Unknown MW3 hotkey: " + std::string(name));
    if (photo_hotkeys_given_[index])
      throw std::runtime_error("Duplicate MW3 hotkey: " + std::string(name));
    const unsigned modifiers = number(token(line), 0, 7);
    const unsigned scan = key_scan(token(line));
    Hotkey& hotkey = index == 0 ? photo_hotkeys_.photo : photo_hotkeys_.screenshot;
    hotkey = {scan, modifiers};
    photo_hotkeys_given_[index] = true;
  }

  // Ours (#781): extra ordinary keys or mouse buttons do not prevent the
  // hotkey from firing. Compare the combo's key and explicit modifiers,
  // accepting either side of each modifier as the hotkey encoding does.
  static bool combo_matches_hotkey(const Combo& combo, const Hotkey& hotkey) {
    bool has_scan = false;
    unsigned modifiers = 0;
    for (unsigned i = 0; i < combo.count; ++i) {
      const Input& input = combo.inputs[i];
      if (input.mouse) continue;
      if (input.id == hotkey.scan) {
        has_scan = true;
        continue;
      }
      unsigned modifier = 0;
      if (input.id == 0x38 || input.id == 0xb8) modifier = 1;
      else if (input.id == 0x1d || input.id == 0x9d) modifier = 2;
      else if (input.id == 0x2a || input.id == 0x36) modifier = 4;
      modifiers |= modifier;
    }
    return has_scan && modifiers == hotkey.mods;
  }

  // Ours (#781): check after all rows so defaults and later replacements
  // participate equally, without adding hotkeys to command state or callbacks.
  void require_distinct_photo_hotkeys() const {
    if (photo_hotkeys_.photo.scan == photo_hotkeys_.screenshot.scan &&
        photo_hotkeys_.photo.mods == photo_hotkeys_.screenshot.mods)
      throw std::runtime_error("MW3 PHOTO and SCREENSHOT hotkeys are equal");
    const Hotkey hotkeys[] = {photo_hotkeys_.photo, photo_hotkeys_.screenshot};
    const char* names[] = {"PHOTO", "SCREENSHOT"};
    for (size_t index = 0; index < 2; ++index) {
      const Hotkey& hotkey = hotkeys[index];
      for (const Combo& combo : combos_)
        if (combo_matches_hotkey(combo, hotkey))
          throw std::runtime_error(std::string("MW3 ") + names[index] +
                                   " hotkey conflicts with game combo " + std::to_string(combo.command));
      for (size_t lancemate = 0; lancemate < kLancemates; ++lancemate) {
        const LancemateKeys keys = lancemate_keys(lancemate);
        for (size_t key = 0; key < keys.count; ++key)
          if (keys.keys[key].scan == hotkey.scan && keys.keys[key].mods == hotkey.mods)
            throw std::runtime_error(std::string("MW3 ") + names[index] +
                                     " hotkey conflicts with lancemate key " +
                                     std::to_string(kFirstLancemate + lancemate));
      }
    }
  }

  // One key picks one lancemate, as the launcher allows (and as MOUSE rows),
  // counting the default 1 to 4 of a lancemate with no KEY row: a file giving
  // lancemate 2 key 1 alone would have key 1 pick lancemates 1 and 2.
  void require_distinct_lancemate_keys() const {
    for (size_t a = 0; a < kLancemates; ++a)
      for (size_t b = a; b < kLancemates; ++b) {
        const LancemateKeys first = lancemate_keys(a), second = lancemate_keys(b);
        for (size_t i = 0; i < first.count; ++i)
          for (size_t j = a == b ? i + 1 : 0; j < second.count; ++j)
            if (first.keys[i].scan == second.keys[j].scan && first.keys[i].mods == second.keys[j].mods)
              throw std::runtime_error("Duplicate MW3 lancemate key");
      }
  }

  // KEY <cmd> <mods> K:<scan> | KEY <cmd> NONE, JOY <cmd> <button> and
  // MOUSE <cmd> <id> for a lancemate command (#693); COMBO is not taken.
  void read_lancemate_binding(std::string_view kind, size_t index, std::string_view& line) {
    if (kind == "KEY") {
      LancemateKeys& keys = lancemate_keys_[index];
      std::string_view rest = line;
      if (token(rest) == "NONE") {
        line = rest;
        if (lancemate_keys_given_[index]) throw std::runtime_error("MW3 lancemate keys given twice");
        lancemate_keys_given_[index] = true;
        return;
      }
      if (lancemate_keys_given_[index] && keys.count == 0)
        throw std::runtime_error("MW3 lancemate keys given twice");
      if (keys.count == kMaxLancemateKeys) throw std::runtime_error("Too many MW3 lancemate keys");
      const unsigned mods = number(token(line), 0, 7);
      const unsigned scan = key_scan(token(line));
      keys.keys[keys.count++] = {scan, mods};
      lancemate_keys_given_[index] = true;
    } else if (kind == "JOY") {
      if (lancemate_joy_[index]) throw std::runtime_error("Duplicate MW3 lancemate joystick binding");
      const unsigned button = number(token(line), 1, 15);
      for (const unsigned other : lancemate_joy_)
        if (other == button) throw std::runtime_error("Duplicate MW3 lancemate joystick binding");
      lancemate_joy_[index] = button;
    } else if (kind == "MOUSE") {
      const unsigned id = number(token(line), 4, 7);
      if (lancemate_mouse_[id]) throw std::runtime_error("Duplicate MW3 mouse binding");
      lancemate_mouse_[id] = static_cast<unsigned>(index) + 1;
      wheel_mask_ |= wheel_bit(id);
    } else {
      throw std::runtime_error("Unknown MW3 input row for a lancemate");
    }
    commands_[kFirstLancemate + index] = true;
    ++lancemate_rows_;
  }
};

class WheelNotchQueue {
 public:
  static constexpr unsigned kMaxWheelNotches = 4;
  void enqueue(unsigned count) { pending_ += std::min(count, kMaxWheelNotches - pending_); }
  bool poll() {
    down_ = !down_ && pending_ != 0;
    if (down_) --pending_;
    return down_;
  }

 private:
  unsigned pending_ = 0;
  bool down_ = false;
};

// Reset when replacing the configuration: held history is indexed by binding.
class InputBindingState {
 public:
  using Keys = std::array<bool, 256>;
  using Buttons = std::array<bool, 6>;  // physical buttons 1..5
  using JoyButtons = std::array<bool, 16>;  // joystick buttons 1..15, as the game numbers them
  // Per scan code, the keys pressed since the last poll: bit m set for a press
  // made with modifiers m, the 0 to 7 of LancemateKey::mods (Shift alone sets
  // bit 4), so a tap between two polls still counts once.
  using KeyPresses = std::array<uint8_t, 256>;
  // A stale joystick read after a reset is the host's JoyReleaseGate's (below).
  void reset_transients() { *this = {}; }
  void enqueue_wheel(unsigned mouse_id, unsigned count = 1) {
    if (mouse_id == 6 || mouse_id == 7) wheel_[mouse_id - 6].enqueue(count);
  }
  bool key_suppressed(uint32_t scan) const { return scan < 256 && key_suppressed_[scan]; }
  bool mouse_suppressed(unsigned id) const { return id < 8 && mouse_suppressed_[id]; }
  bool mouse_input_down(unsigned id) const { return id < 8 && mouse_down_[id]; }
  bool extended_command_pressed(unsigned cmd) const {
    return cmd < extended_pressed_.size() && extended_pressed_[cmd];
  }
  // A lancemate command pressed by one of its keys this poll (#693). Kept
  // apart from extended_command_pressed: the host reads keys whenever the
  // window has keyboard focus, mouse and joystick only while they are captured.
  bool lancemate_key_pressed(unsigned cmd) const {
    const unsigned index = cmd - InputBindingConfig::kFirstLancemate;
    return cmd >= InputBindingConfig::kFirstLancemate && index < lancemate_key_pressed_.size() &&
           lancemate_key_pressed_[index];
  }
  std::array<uint32_t, InputBindingConfig::kCommandCount> actions{};

  void evaluate_lancemate_keys(const InputBindingConfig& config, const KeyPresses& presses,
                               bool eligible) {
    lancemate_key_pressed_.fill(false);
    if (!eligible) return;
    for (size_t index = 0; index < InputBindingConfig::kLancemates; ++index) {
      const InputBindingConfig::LancemateKeys keys = config.lancemate_keys(index);
      for (size_t k = 0; k < keys.count; ++k) {
        const InputBindingConfig::LancemateKey& key = keys.keys[k];
        // A chord that suppresses its keys (evaluate, same poll) holds this one.
        if (key_suppressed_[key.scan]) continue;
        const bool pressed_with_these_mods = (presses[key.scan] >> key.mods & 1u) != 0;
        if (pressed_with_these_mods) lancemate_key_pressed_[index] = true;
      }
    }
  }

  void evaluate(const InputBindingConfig& config, const Keys& keys, const Buttons& buttons,
                bool text_entry, bool commands_enabled, const JoyButtons& joy = {}) {
    if (text_entry || !commands_enabled) {
      reset_transients();
      return;
    }
    std::copy(buttons.begin() + 1, buttons.end(), mouse_down_.begin() + 1);
    mouse_down_[6] = wheel_[0].poll();
    mouse_down_[7] = wheel_[1].poll();
    key_suppressed_.fill(false);
    mouse_suppressed_.fill(false);
    extended_pressed_.fill(false);
    std::array<bool, InputBindingConfig::kCommandCount> down{};
    auto record = [&](unsigned cmd, bool active, bool& was_down) {
      if (active) {
        down[cmd] = true;
        if (!was_down) extended_pressed_[cmd] = true;
      }
      was_down = active;
    };

    // Finish every chord before filtering any single button.
    for (size_t i = 0; i < config.combos_.size(); ++i) {
      const auto& combo = config.combos_[i];
      const auto end = combo.inputs.begin() + combo.count;
      const bool active = std::all_of(combo.inputs.begin(), end, [&](const auto& input) {
        return input.mouse ? mouse_down_[input.id] : keys[input.id];
      });
      record(combo.command, active, combo_was_down_[i]);
      if (active && combo.suppress) {
        for (auto it = combo.inputs.begin(); it != end; ++it) {
          if (it->mouse) mouse_suppressed_[it->id] = true;
          else key_suppressed_[it->id] = true;
        }
      }
    }
    for (unsigned id = 4; id <= 7; ++id) {
      const unsigned cmd = config.mouse_commands_[id];
      if (!cmd) continue;
      // A button held through a chord's release has no new physical press.
      if (mouse_suppressed_[id]) mouse_was_down_[id] = mouse_down_[id];
      else record(cmd, mouse_down_[id], mouse_was_down_[id]);
    }
    // The lancemates' mouse and joystick buttons (#693), each with its own
    // edge, so a button that also has an original command fires both.
    for (unsigned id = 4; id <= 7; ++id) {
      const unsigned lancemate = config.lancemate_mouse_[id];
      if (!lancemate) continue;
      // As above: a button held through a chord's release has no new press.
      if (mouse_suppressed_[id]) lancemate_mouse_was_down_[id] = mouse_down_[id];
      else
        record(InputBindingConfig::kFirstLancemate + lancemate - 1, mouse_down_[id],
               lancemate_mouse_was_down_[id]);
    }
    for (size_t index = 0; index < InputBindingConfig::kLancemates; ++index) {
      const unsigned button = config.lancemate_joy_[index];
      if (!button) continue;
      const auto cmd = static_cast<unsigned>(InputBindingConfig::kFirstLancemate + index);
      record(cmd, joy[button], lancemate_joy_was_down_[index]);
    }
    for (size_t cmd = 1; cmd < actions.size(); ++cmd) {
      const bool held = actions[cmd] == zin::kHeld || actions[cmd] == zin::kPressed;
      if (down[cmd]) actions[cmd] = held ? zin::kHeld : zin::kPressed;
      else actions[cmd] = held ? zin::kReleased : 0;
    }
  }

 private:
  std::array<WheelNotchQueue, 2> wheel_{};
  std::array<bool, InputBindingConfig::kMaxCombos> combo_was_down_{};
  std::array<bool, 8> mouse_down_{}, mouse_was_down_{}, mouse_suppressed_{};
  std::array<bool, 8> lancemate_mouse_was_down_{};
  std::array<bool, InputBindingConfig::kLancemates> lancemate_joy_was_down_{}, lancemate_key_pressed_{};
  Keys key_suppressed_{};
  std::array<bool, InputBindingConfig::kCommandCount> extended_pressed_{};
};

// #693: which joystick buttons may count for a lancemate's JOY row. The host
// reads them at the start of a poll from the game's previous joystick read, so
// after a reset (focus loss, loading) or an unplug that read is stale: every
// button is blocked until a fresh read (observe, after the game's read) sees
// it up. A button held across, or pressed while away, then needs a release
// and a new press to pick, whichever way the stale read had it.
class JoyReleaseGate {
 public:
  void block_all() { blocked_.fill(true); }
  void observe(const InputBindingState::JoyButtons& down) {
    for (size_t b = 0; b < down.size(); ++b)
      if (!down[b]) blocked_[b] = false;
  }
  void apply(InputBindingState::JoyButtons& down) const {
    for (size_t b = 0; b < down.size(); ++b) down[b] = down[b] && !blocked_[b];
  }

 private:
  InputBindingState::JoyButtons blocked_{};
};

}  // namespace sdlfe
