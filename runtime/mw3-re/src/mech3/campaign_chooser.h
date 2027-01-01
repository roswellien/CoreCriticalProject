#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "mech3/menu_states.h"
#include "mech3/menu_widgets.h"
#include "mech3/mods_widgets.h"
#include "upgrades/mods/campaign_cards.h"

// Ours (#1017): the main menu's in-game campaign chooser, CHOOSERDIALOG
// (patch12::apply_ours) on the pilot screen's look. Opened from CAMPAIGN when
// at least one non-original campaign row exists: the campaign list in MODS's
// left box, one larger card on the right with a cover-cropped picture (or drawn
// title panel), metadata line and wrapped description, plus PLAY and BACK.
namespace mech3 {

constexpr uint32_t kCampaignChooserScreenCtor = 0xf000000b;
constexpr uint32_t kCampaignChooserStateCtor = 0xf000000c;

// Its menu object, made and deleted beside the main menu's others.
Handle& campaign_chooser_state();

// PLAY on a custom row: starts the program again into that entry with
// --from-chooser (false with `why` when it cannot; on true the game is closing).
using CampaignChooserPlay = std::function<bool(const std::string& entry, std::string* why)>;
CampaignChooserPlay& campaign_chooser_play();

// PLAY on the original in a run started inside an entry (--entry ia): starts the program again
// plain, so the original never plays with that entry's mods, pilots and saved games. Returns false
// when this run is plain already.
using CampaignChooserPlayOriginal = std::function<bool()>;
CampaignChooserPlayOriginal& campaign_chooser_play_original();

// True when campaign_cards(write_dir) has at least one row besides the original.
bool campaign_chooser_has_custom(const std::string& write_dir);

// Pure card formatting and raster helpers (tested directly without fonts/GPU).
std::string campaign_chooser_row_text(const CampaignCard& card);
std::string campaign_chooser_meta_line(const CampaignCard& card);
std::vector<std::string> campaign_chooser_wrap_lines(
    const std::string& text, size_t max_lines,
    const std::function<bool(const std::string&)>& fits);

// Cover-crops a decoded premultiplied RGBA8 HudImage to the target aspect ratio
// (no copy when already matching).
std::shared_ptr<const platform::HudImage> campaign_chooser_cover_crop_hud_image(
    const std::shared_ptr<const platform::HudImage>& src, int dst_w, int dst_h);
// Cover-crops a decoded premultiplied RGBA8 HudImage into an opaque RGB565 buffer.
bool campaign_chooser_cover_crop_rgba_to_rgb565(const platform::HudImage& src,
                                                uint16_t* dst, int dst_w, int dst_h);
// Cover-crops a native RGB565/paletted zimg::Texture into an opaque RGB565 buffer.
bool campaign_chooser_cover_crop_texture_to_rgb565(const zimg::Texture& src,
                                                   uint16_t* dst, int dst_w, int dst_h);
// Fills an opaque RGB565 buffer with the styled drawn title panel backdrop.
void campaign_chooser_fill_panel_rgb565(uint16_t* dst, int width, int height);

class CampaignChooserScreen : public MenuScreen {
 public:
  enum Id : int32_t { kPlay = 1, kBack, kCampaigns };
  static constexpr int32_t kCardX = 292, kCardY = 33, kCardW = 327, kCardH = 230;
  static constexpr int32_t kPicX = 299, kPicY = 40, kPicW = 312, kPicH = 156;
  static constexpr int32_t kCardTextX = 300, kCardTextPx = 310;
  static constexpr size_t kCardMetaChars = 42, kCardDescChars = 56, kDescLines = 3;
  static constexpr int32_t kNoteX = 28, kNoteY = 338, kNotePx = 336;
  static constexpr size_t kNoteChars = 60;

  CampaignChooserScreen(Engine& e, Handle state);
  ~CampaignChooserScreen() override;
  void on_button(int32_t id, int32_t a, int32_t b) override;

  const CampaignCard* chosen_card() const;
  void select_row(int32_t index, bool clear_note);
  void play_selected();
  void back_out();
  void show_note(const std::string& text);

  ModsSlideButton play_btn, back_btn;
  ModsList campaign_list;
  ztwod::Image lines{0}, lines2{0};
  ztwod::Image card_box{0};
  ztwod::Image card_picture{0};
  zimg::Texture* own_lines = nullptr;  // a wide menu shows its own widened copy of it in lines2
  zimg::Texture* card_box_tex = nullptr;
  zimg::Texture* picture_tex = nullptr;
  ztwod::Text header_label, title_text, subtitle_text;
  ztwod::Text panel_title;
  ztwod::Text meta_text;
  ztwod::Text desc_lines[kDescLines];
  ztwod::Text note_text, note_text2;

  std::vector<CampaignCard> cards;
  int32_t selected_index = -1;
  std::string active_note;
  bool showing_panel = false;

 private:
  void update_picture(const CampaignCard& card);
  void update_card_text(const CampaignCard& card);
};

class CampaignChooserState : public MenuState {
 public:
  explicit CampaignChooserState(Handle addr) : MenuState("Campaign Chooser State", addr) {}
  bool enter() override;
  void leave() override;
  void escape() override;
};

}  // namespace mech3
