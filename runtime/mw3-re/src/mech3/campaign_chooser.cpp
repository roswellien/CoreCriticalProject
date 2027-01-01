#include "mech3/campaign_chooser.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "gamez/zimage/zimg_library.h"
#include "gamez/ztwod/twod_host.h"
#include "mech3/mainmenu.h"
#include "mech3/mods_menu.h"
#include "platform/prepared_hud.h"
#include "upgrades/mods/campaign_entries.h"
#include "upgrades/mods/entry_run.h"
#include "upgrades/mods/screen_fit.h"

namespace mech3 {

Handle& campaign_chooser_state() {
  static Handle h = 0;
  return h;
}

CampaignChooserPlay& campaign_chooser_play() {
  static CampaignChooserPlay play;
  return play;
}

CampaignChooserPlayOriginal& campaign_chooser_play_original() {
  static CampaignChooserPlayOriginal play;
  return play;
}

bool campaign_chooser_has_custom(const std::string& write_dir) {
  for (const CampaignCard& card : campaign_cards(write_dir))
    if (!card.original) return true;
  return false;
}

std::string campaign_chooser_row_text(const CampaignCard& card) {
  if (card.original) return card.title;
  return card.title + (card.problem.empty() ? "" : " !");
}

std::string campaign_chooser_meta_line(const CampaignCard& card) {
  std::string out;
  if (!card.original) {
    if (!card.author.empty()) out = card.author;
    if (!card.version.empty()) out += (out.empty() ? "version " : ", version ") + card.version;
  }
  if (card.mission_count >= 0) {
    const std::string missions =
        std::to_string(card.mission_count) + (card.mission_count == 1 ? " mission" : " missions");
    out += (out.empty() ? "" : " - ") + missions;
  }
  return out;
}

std::vector<std::string> campaign_chooser_wrap_lines(
    const std::string& text, size_t max_lines,
    const std::function<bool(const std::string&)>& fits) {
  if (text.empty() || max_lines == 0) return {};
  std::vector<std::string> wrapped = mods_text_wrap(text, fits);
  if (wrapped.size() <= max_lines) return wrapped;
  wrapped.resize(max_lines);
  std::string last = wrapped.back();
  while (!last.empty() && last.back() == ' ') last.pop_back();
  while (!last.empty() && !fits(last + "...")) {
    last.pop_back();
    while (!last.empty() && last.back() == ' ') last.pop_back();
  }
  wrapped.back() = last.empty() ? (fits("...") ? "..." : std::string()) : last + "...";
  return wrapped;
}

namespace {
uint16_t pack_rgb565(int r, int g, int b) {
  const uint32_t cr = static_cast<uint32_t>(std::clamp(r, 0, 255)) >> 3;
  const uint32_t cg = static_cast<uint32_t>(std::clamp(g, 0, 255)) >> 2;
  const uint32_t cb = static_cast<uint32_t>(std::clamp(b, 0, 255)) >> 3;
  return static_cast<uint16_t>((cr << 11) | (cg << 5) | cb);
}

void unpack_rgb565(uint16_t p, int& r, int& g, int& b) {
  const int r5 = (p >> 11) & 31;
  const int g6 = (p >> 5) & 63;
  const int b5 = p & 31;
  r = (r5 << 3) | (r5 >> 2);
  g = (g6 << 2) | (g6 >> 4);
  b = (b5 << 3) | (b5 >> 2);
}

void compute_cover_crop(int sub_x0, int sub_y0, int sub_w, int sub_h, int dst_w, int dst_h,
                        int& crop_x, int& crop_y, int& crop_w, int& crop_h) {
  crop_w = sub_w;
  crop_h = sub_h;
  if (int64_t(sub_w) * dst_h > int64_t(sub_h) * dst_w) {
    crop_w = std::max(1, static_cast<int>(int64_t(sub_h) * dst_w / dst_h));
  } else if (int64_t(sub_w) * dst_h < int64_t(sub_h) * dst_w) {
    crop_h = std::max(1, static_cast<int>(int64_t(sub_w) * dst_h / dst_w));
  }
  crop_x = sub_x0 + (sub_w - crop_w) / 2;
  crop_y = sub_y0 + (sub_h - crop_h) / 2;
}

bool hud_image_valid_for_crop(const platform::HudImage& img) {
  return img.width > 0 && img.height > 0 &&
         img.pixels.size() == size_t(img.width) * img.height &&
         std::isfinite(img.u0) && std::isfinite(img.v0) &&
         std::isfinite(img.u1) && std::isfinite(img.v1) &&
         img.u0 >= 0.0f && img.v0 >= 0.0f && img.u0 < img.u1 && img.v0 < img.v1 &&
         img.u1 <= 1.0f && img.v1 <= 1.0f;
}

void hud_image_uv_bounds(const platform::HudImage& img, int& x0, int& y0, int& w, int& h) {
  const int iw = static_cast<int>(img.width);
  const int ih = static_cast<int>(img.height);
  x0 = std::clamp(static_cast<int>(std::floor(double(img.u0) * iw)), 0, iw - 1);
  y0 = std::clamp(static_cast<int>(std::floor(double(img.v0) * ih)), 0, ih - 1);
  const int x1 = std::clamp(static_cast<int>(std::ceil(double(img.u1) * iw)), x0 + 1, iw);
  const int y1 = std::clamp(static_cast<int>(std::ceil(double(img.v1) * ih)), y0 + 1, ih);
  w = x1 - x0;
  h = y1 - y0;
}

// Reuses MODS's left-box composition of pilot_bg_lines, and clears the old
// right box (378,33, 241x210) and the card box footprint (292,33..619,263) so
// our wider card box stands cleanly on its own.
zimg::Texture* chooser_lines(zimg::Texture* src) {
  zimg::Texture* dst = mods_screen_lines(src, true);
  if (!dst || !dst->pixels || !dst->alpha) return dst;
  const int w = dst->width, h = dst->height;
  auto* out = static_cast<uint16_t*>(dst->pixels);
  auto clear_rect = [&](int x0, int y0, int x1, int y1) {
    const int cx0 = std::max(0, x0), cy0 = std::max(0, y0);
    const int cx1 = std::min(w, x1), cy1 = std::min(h, y1);
    for (int y = cy0; y < cy1; ++y)
      for (int x = cx0; x < cx1; ++x) out[y * w + x] = 0, dst->alpha[y * w + x] = 0;
  };
  clear_rect(374, 24, w, 248);
  clear_rect(CampaignChooserScreen::kCardX, CampaignChooserScreen::kCardY, w,
             CampaignChooserScreen::kCardY + CampaignChooserScreen::kCardH);
  return dst;
}

// Draws the campaign card's translucent framed box into a texture of our own.
zimg::Texture* make_card_box_texture(int w, int h) {
  zimg::Texture* tex = ztwod::host().image_new(w, h);
  if (!tex || !tex->pixels) return nullptr;
  tex->alpha = static_cast<uint8_t*>(std::calloc(size_t(w) * h, 1));
  if (!tex->alpha) {
    ztwod::host().image_release(tex);
    return nullptr;
  }
  tex->flags = zimg::kTwoBytes | zimg::kPixelsOwned | zimg::kAlphaOwned;
  auto* px = static_cast<uint16_t*>(tex->pixels);
  const uint16_t fill = pack_rgb565(8, 16, 12);
  const uint16_t border = pack_rgb565(68, 148, 92);
  const uint16_t inner = pack_rgb565(22, 52, 34);
  const uint16_t divider = pack_rgb565(42, 92, 58);
  const int div_y = (CampaignChooserScreen::kPicY - CampaignChooserScreen::kCardY) +
                    CampaignChooserScreen::kPicH + 2;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const size_t at = size_t(y) * w + x;
      const bool outer_edge = x == 0 || y == 0 || x == w - 1 || y == h - 1;
      const bool inner_edge = !outer_edge && (x == 1 || y == 1 || x == w - 2 || y == h - 2);
      if (outer_edge) {
        px[at] = border;
        tex->alpha[at] = 240;
      } else if (inner_edge) {
        px[at] = inner;
        tex->alpha[at] = 220;
      } else if (y == div_y && x >= 6 && x < w - 6) {
        px[at] = divider;
        tex->alpha[at] = 210;
      } else {
        px[at] = fill;
        tex->alpha[at] = 192;
      }
    }
  }
  return tex;
}
}  // namespace

std::shared_ptr<const platform::HudImage> campaign_chooser_cover_crop_hud_image(
    const std::shared_ptr<const platform::HudImage>& src, int dst_w, int dst_h) {
  if (!src || dst_w <= 0 || dst_h <= 0 || !hud_image_valid_for_crop(*src)) return {};
  int sub_x0 = 0, sub_y0 = 0, sub_w = 0, sub_h = 0;
  hud_image_uv_bounds(*src, sub_x0, sub_y0, sub_w, sub_h);
  int crop_x = 0, crop_y = 0, crop_w = 0, crop_h = 0;
  compute_cover_crop(sub_x0, sub_y0, sub_w, sub_h, dst_w, dst_h, crop_x, crop_y, crop_w, crop_h);
  if (crop_x == 0 && crop_y == 0 && crop_w == static_cast<int>(src->width) &&
      crop_h == static_cast<int>(src->height) && src->u0 == 0.0f && src->v0 == 0.0f &&
      src->u1 == 1.0f && src->v1 == 1.0f) {
    return src;
  }
  auto out = std::make_shared<platform::HudImage>();
  out->width = static_cast<uint32_t>(crop_w);
  out->height = static_cast<uint32_t>(crop_h);
  out->pixels.resize(size_t(crop_w) * crop_h);
  for (int y = 0; y < crop_h; ++y) {
    const uint32_t* src_row = src->pixels.data() + size_t(crop_y + y) * src->width + crop_x;
    uint32_t* dst_row = out->pixels.data() + size_t(y) * crop_w;
    std::memcpy(dst_row, src_row, size_t(crop_w) * sizeof(uint32_t));
  }
  return out;
}

bool campaign_chooser_cover_crop_rgba_to_rgb565(const platform::HudImage& src,
                                                uint16_t* dst, int dst_w, int dst_h) {
  if (!dst || dst_w <= 0 || dst_h <= 0 || !hud_image_valid_for_crop(src)) return false;
  int sub_x0 = 0, sub_y0 = 0, sub_w = 0, sub_h = 0;
  hud_image_uv_bounds(src, sub_x0, sub_y0, sub_w, sub_h);
  int crop_x = 0, crop_y = 0, crop_w = 0, crop_h = 0;
  compute_cover_crop(sub_x0, sub_y0, sub_w, sub_h, dst_w, dst_h, crop_x, crop_y, crop_w, crop_h);
  const int src_w = static_cast<int>(src.width);
  const int src_h = static_cast<int>(src.height);
  const double scale_x = double(crop_w) / double(dst_w);
  const double scale_y = double(crop_h) / double(dst_h);
  constexpr double kBgR = 8.0, kBgG = 16.0, kBgB = 12.0;
  for (int oy = 0; oy < dst_h; ++oy) {
    const double fy0 = double(crop_y) + double(oy) * scale_y;
    const double fy1 = double(crop_y) + double(oy + 1) * scale_y;
    const int sy0 = std::clamp(static_cast<int>(std::floor(fy0)), 0, src_h - 1);
    const int sy1 = std::clamp(static_cast<int>(std::ceil(fy1)) - 1, sy0, src_h - 1);
    for (int ox = 0; ox < dst_w; ++ox) {
      const double fx0 = double(crop_x) + double(ox) * scale_x;
      const double fx1 = double(crop_x) + double(ox + 1) * scale_x;
      const int sx0 = std::clamp(static_cast<int>(std::floor(fx0)), 0, src_w - 1);
      const int sx1 = std::clamp(static_cast<int>(std::ceil(fx1)) - 1, sx0, src_w - 1);
      double r = 0.0, g = 0.0, b = 0.0, weight = 0.0;
      for (int sy = sy0; sy <= sy1; ++sy) {
        const double wy = std::min(fy1, double(sy + 1)) - std::max(fy0, double(sy));
        if (wy <= 0.0) continue;
        const size_t row_off = size_t(sy) * src_w;
        for (int sx = sx0; sx <= sx1; ++sx) {
          const double wx = std::min(fx1, double(sx + 1)) - std::max(fx0, double(sx));
          if (wx <= 0.0) continue;
          const double w = wx * wy;
          const uint32_t p = src.pixels[row_off + sx];
          // Premultiplied RGBA8 composited over the card's dark backdrop.
          const double pr = double(p & 0xffu);
          const double pg = double((p >> 8) & 0xffu);
          const double pb = double((p >> 16) & 0xffu);
          const double inv_a = double(255u - ((p >> 24) & 0xffu)) / 255.0;
          r += w * (pr + kBgR * inv_a);
          g += w * (pg + kBgG * inv_a);
          b += w * (pb + kBgB * inv_a);
          weight += w;
        }
      }
      const int cr = weight > 0.0 ? static_cast<int>(std::lround(r / weight)) : 0;
      const int cg = weight > 0.0 ? static_cast<int>(std::lround(g / weight)) : 0;
      const int cb = weight > 0.0 ? static_cast<int>(std::lround(b / weight)) : 0;
      dst[size_t(oy) * dst_w + ox] = pack_rgb565(cr, cg, cb);
    }
  }
  return true;
}

bool campaign_chooser_cover_crop_texture_to_rgb565(const zimg::Texture& src,
                                                   uint16_t* dst, int dst_w, int dst_h) {
  if (!dst || dst_w <= 0 || dst_h <= 0 || !src.pixels || src.width <= 0 || src.height <= 0 ||
      src.width_again < src.width || (src.palette && src.palette_count <= 0)) {
    return false;
  }
  const int src_w = src.width, src_h = src.height;
  int crop_x = 0, crop_y = 0, crop_w = 0, crop_h = 0;
  compute_cover_crop(0, 0, src_w, src_h, dst_w, dst_h, crop_x, crop_y, crop_w, crop_h);
  const double scale_x = double(crop_w) / double(dst_w);
  const double scale_y = double(crop_h) / double(dst_h);
  for (int oy = 0; oy < dst_h; ++oy) {
    const double fy0 = double(crop_y) + double(oy) * scale_y;
    const double fy1 = double(crop_y) + double(oy + 1) * scale_y;
    const int sy0 = std::clamp(static_cast<int>(std::floor(fy0)), 0, src_h - 1);
    const int sy1 = std::clamp(static_cast<int>(std::ceil(fy1)) - 1, sy0, src_h - 1);
    for (int ox = 0; ox < dst_w; ++ox) {
      const double fx0 = double(crop_x) + double(ox) * scale_x;
      const double fx1 = double(crop_x) + double(ox + 1) * scale_x;
      const int sx0 = std::clamp(static_cast<int>(std::floor(fx0)), 0, src_w - 1);
      const int sx1 = std::clamp(static_cast<int>(std::ceil(fx1)) - 1, sx0, src_w - 1);
      double r = 0.0, g = 0.0, b = 0.0, weight = 0.0;
      for (int sy = sy0; sy <= sy1; ++sy) {
        const double wy = std::min(fy1, double(sy + 1)) - std::max(fy0, double(sy));
        if (wy <= 0.0) continue;
        const size_t row_off = size_t(sy) * src.width_again;
        for (int sx = sx0; sx <= sx1; ++sx) {
          const double wx = std::min(fx1, double(sx + 1)) - std::max(fx0, double(sx));
          if (wx <= 0.0) continue;
          uint16_t p = 0;
          if (src.palette) {
            const unsigned idx = static_cast<const uint8_t*>(src.pixels)[row_off + sx];
            p = idx < static_cast<unsigned>(src.palette_count) ? src.palette[idx] : 0;
          } else {
            p = static_cast<const uint16_t*>(src.pixels)[row_off + sx];
          }
          int pr = 0, pg = 0, pb = 0;
          unpack_rgb565(p, pr, pg, pb);
          const double w = wx * wy;
          r += w * pr;
          g += w * pg;
          b += w * pb;
          weight += w;
        }
      }
      const int cr = weight > 0.0 ? static_cast<int>(std::lround(r / weight)) : 0;
      const int cg = weight > 0.0 ? static_cast<int>(std::lround(g / weight)) : 0;
      const int cb = weight > 0.0 ? static_cast<int>(std::lround(b / weight)) : 0;
      dst[size_t(oy) * dst_w + ox] = pack_rgb565(cr, cg, cb);
    }
  }
  return true;
}

void campaign_chooser_fill_panel_rgb565(uint16_t* dst, int width, int height) {
  if (!dst || width <= 0 || height <= 0) return;
  const uint16_t frame = pack_rgb565(56, 128, 76);
  const uint16_t accent = pack_rgb565(96, 196, 120);
  const uint16_t rule = pack_rgb565(32, 76, 48);
  for (int y = 0; y < height; ++y) {
    // Subtle dark tactical gradient from deep olive-slate to charcoal.
    const int base_r = 10 + (y * 8) / std::max(1, height);
    const int base_g = 22 + (y * 16) / std::max(1, height);
    const int base_b = 16 + (y * 10) / std::max(1, height);
    const uint16_t bg = pack_rgb565(base_r, base_g, base_b);
    const uint16_t scan = pack_rgb565(base_r - 2, base_g - 4, base_b - 3);
    const bool stripe = (y % 4) == 0;
    for (int x = 0; x < width; ++x) {
      const bool outer = x == 0 || y == 0 || x == width - 1 || y == height - 1;
      const bool inner_frame = (x == 4 || x == width - 5) && y >= 4 && y <= height - 5;
      const bool inner_h = (y == 4 || y == height - 5) && x >= 4 && x <= width - 5;
      const bool corner =
          ((x <= 12 || x >= width - 13) && (y == 1 || y == height - 2)) ||
          ((y <= 12 || y >= height - 13) && (x == 1 || x == width - 2));
      uint16_t px = stripe ? scan : bg;
      if (outer) px = frame;
      else if (corner) px = accent;
      else if (inner_frame || inner_h) px = rule;
      dst[size_t(y) * width + x] = px;
    }
  }
}

CampaignChooserScreen::CampaignChooserScreen(Engine& e, Handle s)
    : MenuScreen(e, s), play_btn(e, kPlay), back_btn(e, kBack), campaign_list(e, kCampaigns) {
  mods_screen_target(e);
  const bool moving = !e.fast_menu();
  const bool bake_menu = bake_fast_menu();  // ours (#552): live layers only for ready HD presentation
  if (load("dialog.zrd", "CHOOSERDIALOG", moving || !bake_menu)) {
    zimg::Texture* img = nullptr;
    uint8_t bg_moving = 0;
    e.main_menu_background(&img, &bg_moving);
    background.set_image(img);
    background.moving = bg_moving;
    if (!bg_moving) {
      background.set_pos(0, 0);
      background.src = &background.view;
    }
    add(&background);
    bind_primitive(&lines, "LINES");
    bind_primitive(&lines2, "LINES2");
    if ((own_lines = chooser_lines(lines2.image))) lines2.set_image(own_lines);
    card_box_tex = make_card_box_texture(kCardW, kCardH);
    if (card_box_tex) {
      card_box.set_image(card_box_tex);
      card_box.set_pos(kCardX, kCardY);
      add(&card_box);
    }
    bind_button(&play_btn, "ENTER");
    bind_button(&back_btn, "BACK");
    if (bake_menu) {
      bake();
      remove(&background);
      remove(&lines);
      remove(&lines2);
      if (card_box_tex) remove(&card_box);
      play_btn.set_baked(true);
      back_btn.set_baked(true);
    }
    bind_button(&campaign_list, "CAMPAIGNLIST");
    unload();
  }

  // Card picture: its own separate opaque RGB565 texture so text drawn beside
  // or over it never alters its platform::hud_identity.
  picture_tex = ztwod::host().image_new(kPicW, kPicH);
  if (picture_tex) {
    picture_tex->alpha = nullptr;
    picture_tex->flags = zimg::kTwoBytes | zimg::kPixelsOwned;
    card_picture.set_image(picture_tex);
    card_picture.set_pos(kPicX, kPicY);
    add(&card_picture);
  }

  // Top-left title box (same coordinates as MODS's DETAILS box).
  mods_text_put(header_label, "main_red", 71, 21);
  mods_text_put(title_text, "main_green", 81, 38);
  mods_text_put(subtitle_text, "ia_dark_grey", 81, 54);
  mods_text_say(header_label, "C A M P A I G N");
  add(&header_label), add(&title_text), add(&subtitle_text);

  // Centered title overlay shown only when the drawn title panel is active.
  mods_text_put(panel_title, "main_green", kPicX + 12, kPicY + (kPicH / 2) - 8);
  add(&panel_title);

  // Card metadata and wrapped description below the picture inside the card box.
  mods_text_put(meta_text, "main_green", kCardTextX, 199);
  add(&meta_text);
  for (size_t i = 0; i < kDescLines; ++i) {
    mods_text_put(desc_lines[i], "ia_dark_grey", kCardTextX, 217 + static_cast<int32_t>(i) * 13);
    add(&desc_lines[i]);
  }

  // Status / failure note below the left campaign list (open space where MODS
  // places its tabs; clear of PLAY and BACK on the right).
  mods_text_put(note_text, "ia_dark_grey", kNoteX, kNoteY);
  mods_text_put(note_text2, "ia_dark_grey", kNoteX, kNoteY + 13);
  add(&note_text), add(&note_text2);

  set_flags_all(0);
  set_active(1);

  cards = campaign_cards(mods_menu_write_dir());
  campaign_list.clear_items();
  int32_t at = 0;
  for (size_t i = 0; i < cards.size(); ++i) {
    if (cards[i].original) at = static_cast<int32_t>(i);
  }
  const std::string& want = chooser_run().entry;
  for (size_t i = 0; i < cards.size(); ++i) {
    const std::string label =
        mods_text_fit(campaign_chooser_row_text(cards[i]), &title_text, kModsRowPx, kModsRowChars);
    campaign_list.add_item(label.c_str(), static_cast<int32_t>(i));
    if (!want.empty() && cards[i].entry == want) at = static_cast<int32_t>(i);
  }
  campaign_list.layout();

  if (!chooser_run().failed.empty()) active_note = chooser_failure_message(chooser_run().failed);
  if (!cards.empty()) {
    campaign_list.FileList::select(at);
    select_row(at, false);
  }
  show_note(active_note);

  std::printf("mw3: campaign chooser: opened on %s (%zu rows)\n",
              cards.empty() ? "none" : cards[static_cast<size_t>(at)].entry.c_str(), cards.size());
}

CampaignChooserScreen::~CampaignChooserScreen() {
  engine().clear_transient_menu_artwork();
  campaign_card_picture_cache_clear();
  chooser_run().failed.clear();
  if (picture_tex) {
    card_picture.set_image(static_cast<zimg::Texture*>(nullptr));
    ztwod::host().image_release(picture_tex);
    picture_tex = nullptr;
  }
  if (card_box_tex) {
    card_box.set_image(static_cast<zimg::Texture*>(nullptr));
    ztwod::host().image_release(card_box_tex);
    card_box_tex = nullptr;
  }
  if (own_lines) {
    // A wide menu stretched it into a new texture (stretch_image, app_menus.cpp) that nothing else owns.
    zimg::Texture* const shown_lines = lines2.image;
    const bool was_widened = shown_lines && shown_lines != own_lines;
    if (was_widened) ztwod::host().image_release(shown_lines);
    lines2.set_image(static_cast<zimg::Texture*>(nullptr));
    ztwod::host().image_release(own_lines);
    own_lines = nullptr;
  }
}

const CampaignCard* CampaignChooserScreen::chosen_card() const {
  if (selected_index < 0 || selected_index >= static_cast<int32_t>(cards.size())) return nullptr;
  return &cards[static_cast<size_t>(selected_index)];
}

void CampaignChooserScreen::show_note(const std::string& text) {
  active_note = text;
  const auto lines_out = mods_note_lines(active_note, [this](const std::string& t) {
    return mods_text_fits(t, &note_text, kNotePx, kNoteChars);
  });
  mods_text_say(note_text, lines_out.first);
  mods_text_say(note_text2, lines_out.second);
}

void CampaignChooserScreen::update_picture(const CampaignCard& card) {
  engine().clear_transient_menu_artwork();
  showing_panel = false;
  if (!picture_tex || !picture_tex->pixels) {
    showing_panel = !card.picture_from_background && card.picture_path.empty();
    return;
  }
  auto* dst = static_cast<uint16_t*>(picture_tex->pixels);
  std::shared_ptr<const platform::HudImage> transient_hd;
  bool filled = false;

  if (card.picture_from_background) {
    transient_hd = engine().hd_menu_background_crop(kPicW, kPicH);
    if (transient_hd) {
      filled = campaign_chooser_cover_crop_rgba_to_rgb565(*transient_hd, dst, kPicW, kPicH);
    }
    if (!filled) {
      zimg::Texture* bg = nullptr;
      uint8_t bg_moving = 0;
      if (engine().main_menu_background(&bg, &bg_moving) && bg) {
        filled = campaign_chooser_cover_crop_texture_to_rgb565(*bg, dst, kPicW, kPicH);
      }
    }
  } else if (!card.picture_path.empty()) {
    if (const auto decoded = campaign_card_picture(card)) {
      transient_hd = campaign_chooser_cover_crop_hud_image(decoded, kPicW, kPicH);
      if (transient_hd) {
        filled = campaign_chooser_cover_crop_rgba_to_rgb565(*transient_hd, dst, kPicW, kPicH);
      }
    }
  }

  if (!filled) {
    campaign_chooser_fill_panel_rgb565(dst, kPicW, kPicH);
    transient_hd.reset();
    showing_panel = true;
  } else if (transient_hd) {
    // Register the full-res cover-cropped picture under the exact RGB565
    // content identity of the opaque card picture texture.
    std::vector<uint16_t> id_pixels(size_t(kPicW) * kPicH);
    std::memcpy(id_pixels.data(), dst, id_pixels.size() * sizeof(uint16_t));
    const uint64_t identity = platform::hud_identity(kPicW, kPicH, id_pixels);
    engine().set_transient_menu_artwork(identity, std::move(transient_hd));
  }
  card_picture.dirty();
}

void CampaignChooserScreen::update_card_text(const CampaignCard& card) {
  mods_text_say(title_text, mods_text_fit(card.title, &title_text, kModsDetailPx, kModsDetailChars));
  const std::string sub = card.original ? "The game's own campaign"
                          : !card.copy_of.empty() ? "Copy of " + card.copy_of
                                                  : std::string();
  mods_text_say(subtitle_text, mods_text_fit(sub, &subtitle_text, kModsDetailPx, kModsDetailChars));

  if (showing_panel) {
    const std::string panel_label =
        mods_text_fit(card.title, &panel_title, kPicW - 24, 28);
    mods_text_say(panel_title, panel_label);
    const int32_t px = card_picture.get_x() + std::max<int32_t>(8, (kPicW - panel_title.width) / 2);
    const int32_t py =
        card_picture.get_y() + std::max<int32_t>(8, (kPicH - panel_title.text_height()) / 2);
    panel_title.set_pos(px, py);
    if (panel_title.flags & ztwod::kHidden) panel_title.show_for(-1.0f);
  } else {
    mods_text_say(panel_title, "");
    panel_title.hide();
  }

  const std::string meta = campaign_chooser_meta_line(card);
  mods_text_say(meta_text, mods_text_fit(meta, &meta_text, kCardTextPx, kCardMetaChars));

  const std::string body = !card.original && !card.problem.empty() ? card.problem : card.description;
  const std::vector<std::string> wrapped = campaign_chooser_wrap_lines(
      body, kDescLines,
      [this](const std::string& t) { return mods_text_fits(t, &desc_lines[0], kCardTextPx, kCardDescChars); });
  for (size_t i = 0; i < kDescLines; ++i)
    mods_text_say(desc_lines[i], i < wrapped.size() ? wrapped[i] : std::string());
}

void CampaignChooserScreen::select_row(int32_t index, bool clear_note) {
  if (index < 0 || index >= static_cast<int32_t>(cards.size()) || index == selected_index) return;
  selected_index = index;
  const CampaignCard& card = cards[static_cast<size_t>(index)];
  chooser_run().entry = card.entry;
  if (clear_note) {
    chooser_run().failed.clear();
    show_note("");
  }
  update_picture(card);
  update_card_text(card);
  dirty_all();
}

void CampaignChooserScreen::play_selected() {
  const CampaignCard* card = chosen_card();
  if (!card) return;
  if (!card->original && !card->problem.empty()) {
    std::printf("mw3: campaign chooser: PLAY %s refused: %s\n", card->entry.c_str(),
                card->problem.c_str());
    show_note("Cannot be played: " + card->problem);
    dirty_all();
    return;
  }
  std::printf("mw3: campaign chooser: PLAY %s\n", card->entry.c_str());
  if (card->original) {
    // Launcher run: let mode switch run first with the from-chooser flag.
    if (LauncherRun& run = launcher_run();
        run.enabled && run.select && run.select(LauncherRun::kCampaign, true)) {
      return;
    }
    if (campaign_chooser_play_original() && campaign_chooser_play_original()()) return;
    // Exact order without a main-menu update between: keep session, pop
    // chooser, push Campaign state.
    ChooserRun& cr = chooser_run();
    cr.session = true;
    cr.open = false;
    cr.entry = card->entry;
    cr.failed.clear();
    engine().pop_state(0);
    engine().push_state(engine().peek32(menu_global(MainMenuButton::kNewCampaign)), 0);
    return;
  }
  std::string why = "the game cannot start again from here";
  if (!campaign_chooser_play() || !campaign_chooser_play()(card->entry, &why)) {
    show_note("Not started: " + why);
    dirty_all();
  }
}

void CampaignChooserScreen::back_out() {
  ChooserRun& cr = chooser_run();
  cr.session = false;
  cr.open = false;
  cr.failed.clear();
  state_escape();
}

void CampaignChooserScreen::on_button(int32_t id, int32_t, int32_t) {
  switch (id) {
    case kCampaigns:
      select_row(campaign_list.selected, true);
      return;
    case kPlay:
      play_selected();
      return;
    case kBack:
      back_out();
      return;
    default:
      return;
  }
}

bool CampaignChooserState::enter() {
  Engine& en = e();
  screen_ = en.construct(kCampaignChooserScreenCtor, {addr()});
  ShellState::enter();
  return true;
}

void CampaignChooserState::leave() {
  e().shell_clear(addr());
  ShellState::leave();
}

void CampaignChooserState::escape() {
  ChooserRun& cr = chooser_run();
  cr.session = false;
  cr.open = false;
  cr.failed.clear();
  MenuState::escape();
}

}  // namespace mech3
