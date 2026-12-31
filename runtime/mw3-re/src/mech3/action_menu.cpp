#include "upgrades/mods/screen_fit.h"
#include "mech3/action_menu.h"

#include <cstdio>
#include <string>

#include "gamez/zimage/zimg_library.h"
#include "gamez/zreader/zreader.h"
#include "gamez/zutil/zutl_path.h"
#include "mech3/mission.h"
#include "mech3/mods.h"
#include "upgrades/mods/ia_mods_menu.h"
#include "upgrades/mods/entry_run.h"
#include "mech3/mech_config.h"
#include "mech3/mech_reader.h"
#include "mech3/mech_skin.h"
#include "mech3/pilot.h"
#include "mech3/player.h"
#include "mech3/mech_names.h"

namespace mech3 {

// 0x005e6fb0
const ActionScenario kActionScenarios[6] = {
    {0, -1, 0x27f, 0x27f},   // None
    {1, 0, 0x282, 0x283},    // Battle
    {1, 1, 0xdaf, 0xdb0},    // Battle Waves
    {1, 2, 0x284, 0x285},    // Battle Progression
    {2, 3, 0x286, 0x287},    // Attack
    {3, 4, 0x288, 0x289},    // Defend
};

namespace {
ActionScreen* screen_of(ztwod::Layer* owner) { return dynamic_cast<ActionScreen*>(owner); }
constexpr int32_t kPaintUnit = 6;
constexpr int32_t kPaintSkin = 7;

int32_t mode_of(int32_t scenario) {
  return scenario >= 0 && scenario < kActionScenarioCount ? kActionScenarios[scenario].mode : -1;
}

// 0x00484670: a mech's shown name, "notmech" out of range.
const char* mech_label(Engine& e, int32_t mech) {
  if (const char* t = mech_title(mech)) return t;  // ours: a mod's row
  if (mech < 0 || mech >= 19) return "notmech";
  const char* s = e.message(mech_name_message(mech));
  return s ? s : "";
}

// The render target from zVideo's buffers (0x00558290), as the other menus'.
void target_buffers(Engine& e) {
  const Handle a = e.video_back_buffer();
  const Handle b = e.video_buffer_da0();
  const Handle r = e.video_buffer_d90();
  e.render_set_target2(e.video_target(), r, b, a);
}

// The pilot's game's slot 0 (vt+0x34(0): +0x20 in every game), null without one.
GameSlot* player_slot() {
  Pilot* p = current_pilot();
  return p && p->current ? &p->current->slot : nullptr;
}

// The LABEL's `font` (both fonts) and `inactive_font`.
void read_fonts(zrdr::Node* node, Handle* font, Handle* inactive) {
  zrdr::Node* label = zrdr::find_flat(node, "LABEL", 1);
  if (!label) return;
  *font = *inactive = ztwod::host().font_find(zrdr::get_string(label, "font"));
  if (const char* s = zrdr::get_string(label, "inactive_font")) *inactive = ztwod::host().font_find(s);
}
}  // namespace

// ---- the cycles ----

// Mech3.exe 1.2 @ 0x00489320
bool ActionCycle::read_control(zrdr::Node* node, ztwod::Dialog* dialog) {
  const bool r = CycleButton::read_control(node, dialog);
  read_fonts(node, &font, &inactive_font);
  return r;
}

// Mech3.exe 1.2 @ 0x00489580: OFFSET's two values read as ints whatever their type.
bool LineupCycle::read_control(zrdr::Node* node, ztwod::Dialog* dialog) {
  const bool r = CycleButton::read_control(node, dialog);
  read_fonts(node, &font, &inactive_font);
  if (zrdr::Node* o = zrdr::find_flat(node, "OFFSET", 1)) {
    offset_x = o->list[1].i;
    offset_y = o->list[2].i;
  }
  return r;
}

void LineupCycle::step(int32_t by) {
  const Item* previous = item(index);
  CycleButton::step(by);
  if (skin_position < 0 || !previous || previous == item(index)) return;
  if (ActionScreen* screen = screen_of(owner)) screen->lineup_chassis_changed(skin_position);
}

// Mech3.exe 1.2 @ 0x00489390. The old scenario's line-up is kept unless it was
// None or Progression; the test for Progression inside reads this same cycle,
// so the wave is never kept here (only by ACCEPT).
void ScenarioList::step(int32_t by) {
  ActionScreen* s = screen_of(owner);
  const int32_t old = mode_of(value_at(index));
  if (s && old != -1 && old != 2) s->keep_lineup();
  CycleButton::step(by);
  if (!s) return;
  s->descriptions.step(by);  // the cycle after this one in the screen (+0x42c)
  if (mode_of(value_at(index)) == 2) {
    int32_t best = 0;
    if (Pilot* p = current_pilot()) {
      if (ActionGame* a = p->action()) best = a->waves < 0x14 ? a->waves : 0x13;
    }
    for (EnemyList& l : s->enemies) {
      l.show_for(-1.0f);
      l.step(0);
    }
    s->waves.fill(best);
    s->show_wave(best);
    return;
  }
  for (EnemyList& l : s->enemies) {
    l.show_for(-1.0f);
    l.step(0);
  }
  s->show_custom();
}

// Mech3.exe 1.2 @ 0x00489660
void AllyList::select(int32_t i) {
  CycleButton::select(i);
  Item* it = item(index);
  set_label_font(!it || it->value != -1 ? font : inactive_font);
}

const Config* ConfigCycle::config_at(int32_t i) {
  Item* it = item(i);
  if (!it || it->value < 0 || it->value >= static_cast<int32_t>(configs.size())) return nullptr;
  return configs[static_cast<size_t>(it->value)];
}

// Mech3.exe 1.2 @ 0x00489c10. No choice reads as mech 0 (the value of none),
// so an empty list lists the Annihilator's loadouts. A wave's enemy shows only
// the wave's loadout; training loadouts are never listed.
void EnemyList::select(int32_t i) {
  CycleButton::select(i);
  const int32_t mech = value_at(index);
  set_label_font(mech != -1 ? font : inactive_font);  // 0x00489e40
  ConfigCycle& c = *configs;
  const ConfigList* loadouts = e_.mech_loadouts(mech);
  if (!loadouts || mech == -1) {
    c.clear_items();
    c.configs.clear();
    c.hide();
    return;
  }
  c.show_for(-1.0f);
  c.clear_items();
  c.configs.clear();
  ActionScreen* s = screen_of(owner);
  const std::vector<Config*>* list = &loadouts->configs;
  const int32_t n = static_cast<int32_t>(list->size());
  auto add = [&c](const Config* cfg) {
    c.configs.push_back(cfg);
    c.add_item(cfg->name, static_cast<int32_t>(c.configs.size()) - 1);
  };
  if (s && !s->fixed) {
    const ActionWaveSlot* row = action_wave(s->wave);  // past the table: none (the exe reads on)
    const int32_t k = row && s->filling >= 0 && s->filling < 6 ? row[s->filling].config : -1;
    const Config* cfg = k >= 0 && k < n ? (*list)[static_cast<size_t>(k)] : nullptr;
    if (!cfg || cfg->training) return;
    add(cfg);
  } else {
    for (int32_t k = 0; k < n; ++k) {
      const Config* cfg = (*list)[static_cast<size_t>(k)];
      if (cfg && !cfg->training) add(cfg);
    }
  }
  if (c.count() <= 0) return;
  c.show_for(-1.0f);
  if (c.count() != 1) {
    c.set_arrows(1, 1, 1);
    c.set_label_font(c.font);
  } else {
    c.set_arrows(0, 0, 0);
    c.set_label_font(c.inactive_font);
  }
}

// Mech3.exe 1.2 @ 0x00489710
void WaveList::step(int32_t by) {
  CycleButton::step(by);
  Item* it = item(index);
  if (ActionScreen* s = screen_of(owner)) s->show_wave(it ? it->value : 0);
}

// Mech3.exe 1.2 @ 0x004897b0
void WaveList::fill(int32_t best) {
  clear_items();
  if (best > 0x13) best = 0x13;
  for (int32_t i = 0; i <= best; ++i) add_item(e_.message_format_ints(0xdb8, {i + 1}).c_str(), i);
  if (ActionScreen* s = screen_of(owner)) s->wave = best;
  select(best);
  if (count() < 2) {
    set_arrows(0, 0, 0);
    set_label_font(inactive_font);
  } else {
    set_arrows(1, 1, 1);
    set_label_font(font);
  }
}

// ---- the screen ----

// Mech3.exe 1.2 @ 0x00488bc0. The five ALLY_LIST, six ENEMY_LIST and six
// ENEMY_CONFIG_LIST are one control each, the copies placed OFFSET apart.
ActionScreen::ActionScreen(Engine& e, Handle s)
    : MenuScreen(e, s),
      worlds(e),
      scenarios(e),
      descriptions(e),
      ally_title(e, -1),
      allies{AllyList(e), AllyList(e), AllyList(e), AllyList(e), AllyList(e)},
      enemy_title(e),
      enemies{EnemyList(e), EnemyList(e), EnemyList(e), EnemyList(e), EnemyList(e), EnemyList(e)},
      enemy_configs{ConfigCycle(e), ConfigCycle(e), ConfigCycle(e), ConfigCycle(e), ConfigCycle(e), ConfigCycle(e)},
      waves(e),
      cancel_btn(e, 3),
      accept_btn(e, 4),
      title(e) {
  for (int i = 0; i < 6; ++i) enemies[i].configs = &enemy_configs[i];
  target_buffers(e);
  const bool moving = !e.fast_menu();
  const bool bake_menu = bake_fast_menu();  // ours (#552): live layers only for ready HD presentation
  if (load_from(e.main_menu_definition(), "ACTIONDIALOG", moving || !bake_menu)) {
    zimg::Texture* img = nullptr;
    uint8_t bg_moving = 0;
    e.main_menu_background(&img, &bg_moving);
    add(&background);
    background.set_image(img);
    background.moving = bg_moving;
    if (!bg_moving) {
      background.set_pos(0, 0);
      background.src = &background.view;
    }
    bind_primitive(&lines, "LINES");
    bind_primitive(&lines1, "LINES1");
    bind_primitive(&lines2, "LINES2");
    bind_primitive(&lines3, "LINES3");
    bind_button(&ally_title, "ALLY_TITLE");
    bind_button(&cancel_btn, "CANCEL");
    bind_button(&accept_btn, "ACCEPT");
    if (bake_menu) {
      bake();
      remove(&background);
      remove(&lines);
      remove(&lines1);
      remove(&lines2);
      remove(&lines3);
      remove(&ally_title);
      cancel_btn.set_baked(true);
      accept_btn.set_baked(true);
    }
    bind_button(&worlds, "DATABASE_LIST");
    bind_button(&scenarios, "SCENARIO_LIST");
    bind_button(&descriptions, "SCENARIO_DESC");
    bind_button(&enemy_title, "ENEMY_TITLE");
    for (int i = 0; i < 5; ++i) {
      AllyList& l = allies[i];
      bind_button(&l, "ALLY_LIST");
      if (i != 1) l.skin_position = i;
      const int32_t dx = l.offset_x, dy = l.offset_y;
      const int32_t y = allies[0].get_y() + dy * i;
      l.set_pos(allies[0].get_x() + dx * i, y);
      l.set_arrows(1, 1, 1);
    }
    for (int i = 0; i < 6; ++i) {
      EnemyList& l = enemies[i];
      bind_button(&l, "ENEMY_LIST");
      l.skin_position = 5 + i;
      int32_t dx = l.offset_x, dy = l.offset_y;
      int32_t y = enemies[0].get_y() + dy * i;
      l.set_pos(enemies[0].get_x() + dx * i, y);
      ConfigCycle& c = enemy_configs[i];
      bind_button(&c, "ENEMY_CONFIG_LIST");
      dx = c.offset_x, dy = c.offset_y;
      y = enemy_configs[0].get_y() + dy * i;
      c.set_pos(enemy_configs[0].get_x() + dx * i, y);
      c.hide();
    }
    bind_button(&waves, "ENEMY_WAVE");
    paint_ = std::make_unique<PaintControls>(e);
    if (bind_button(&paint_->unit, "ENEMY_CONFIG_LIST") && bind_button(&paint_->skin, "ENEMY_CONFIG_LIST")) {
      paint_->unit.cycle_id = kPaintUnit;
      paint_->skin.cycle_id = kPaintSkin;
      paint_->unit.set_pos(422, 236);
      paint_->skin.set_pos(422, 270);
      paint_->unit.set_arrows(1, 1, 1);
      paint_->skin.set_arrows(1, 1, 1);
      mods_text_put(paint_->unit_label, "ia_dark_grey", 422, 223);
      mods_text_put(paint_->skin_label, "ia_dark_grey", 422, 257);
      mods_text_say(paint_->unit_label, "Unit");
      mods_text_say(paint_->skin_label, "Skin");
      add(&paint_->unit_label);
      add(&paint_->skin_label);
    } else {
      remove(&paint_->unit);
      remove(&paint_->skin);
      paint_.reset();
    }
    if (ia_mods_page()) {  // ours
      mods_tab = std::make_unique<ModsTab>(e);
      if (bind_button(&mods_tab->btn, "IAMODS")) {
        mods_text_put(mods_tab->line, "ia_dark_grey", 504, 175);
        add(&mods_tab->line);
        mods_text_put(mods_tab->hint, "ia_dark_grey", 420, 203);
        mods_text_put(mods_tab->hint2, "ia_dark_grey", 420, 216);
        add(&mods_tab->hint), add(&mods_tab->hint2);
        mods_text_say(mods_tab->line, ia_mods_line(mods_menu_write_dir()));
      }
    }
  }
  for (int32_t i = 0; i < 4; ++i) worlds.add_item(e.message(0xe33 + i), i);  // c1..c4
  // Ours: the worlds mods add (ia_world= in mod.txt, docs/modding.md), after them.
  for (const ModIaWorld& w : mod_ia_worlds()) {
    std::string name;
    if (!zutl::game_text(w.name, &name)) name = w.folder;
    worlds.add_item(name.c_str(), mission_dir_index(w.folder.c_str()));
  }
  for (int32_t i = 1; i < kActionScenarioCount; ++i) {
    scenarios.add_item(e.message(kActionScenarios[i].name), i);
    descriptions.add_item(e.message(kActionScenarios[i].desc), i);
  }
  worlds.set_arrows(1, 1, 1);
  scenarios.set_arrows(1, 1, 1);
  set_flags_all(0);
  set_active(1);
}

// Ours: with the mouse over the MODS tab, what a press does, in two rows under the mission's box.
void ActionScreen::update(float dt) {
  MenuScreen::update(dt);
  int32_t wide = 0;  // ours: what its images show (a stretched look put back unstretched changes it; W6)
  for (ztwod::Object2D* o = head; o; o = o->next)
    if (auto* im = dynamic_cast<ztwod::Image*>(o); im && im->image && !(o->flags & ztwod::kHidden)) wide += im->image->width;
  if (wide != pictures_wide) pictures_wide = wide, std::printf("mw3: Instant Action's pictures: %d wide in all\n", wide);
  if (!mods_tab) return;
  ModsTab& t = *mods_tab;
  const bool over = cursor && !(t.btn.flags & ztwod::kHidden) && t.btn.hit(cursor->get_x(), cursor->get_y());
  if (over == t.hinted) return;
  t.hinted = over;
  const char* note = launcher_run().enabled && !launcher_run().mounted.empty()
      ? "Play Instant Action with mods. These mods are on now."
      : launcher_run().enabled ? "Play Instant Action with mods. Loading them takes a few seconds."
                               : "Play Instant Action with mods. The game starts again to load them.";
  const auto lines = over ? mods_note_lines(note,
                                            [&](const std::string& s) { return mods_text_fits(s, &t.hint, 210, 50); })
                          : std::pair<std::string, std::string>{};
  mods_text_say(t.hint, lines.first);
  mods_text_say(t.hint2, lines.second);
  if (over) std::printf("mw3: Instant Action: hover: %s | %s\n", t.hint.text, t.hint2.text);  // for the checks
  dirty_all();
}

// Mech3.exe 1.2 @ 0x0048a680: CANCEL back to the pilot screen's state (1),
// ACCEPT on to the briefing; everything drawn again either way.
void ActionScreen::on_button(int32_t id, int32_t a, int32_t b) {
  (void)a, (void)b;
  if (id == 3) {
    engine().pop_state(1);
  } else if (id == 4) {
    accept();
  } else if (id == 5) {  // ours: MODS, its screen over this one (upgrades/mods/ia_mods_menu.h)
    Engine& e = engine();
    if (!ia_mods_state()) ia_mods_state() = e.construct(kIaModsStateCtor, {});
    if (ia_mods_state()) keep_lineup(), e.push_state(ia_mods_state(), 0);
  } else if (id == kPaintUnit) {
    refresh_skin_choices();
  } else if (id == kPaintSkin) {
    keep_skin_choice();
  }
  dirty_all();
}

void ActionScreen::lineup_chassis_changed(int32_t position) {
  draft_skin_choices_[static_cast<size_t>(position)] = {mech_name(lineup_mech(position)), {}};
  refresh_paint_units();
}

LineupCycle* ActionScreen::lineup_cycle(int32_t position) {
  if (position >= 0 && position < 5 && position != 1) return &allies[position];
  if (fixed && position >= 5 && position < 11) return &enemies[position - 5];
  return nullptr;
}

int32_t ActionScreen::lineup_mech(int32_t position) {
  LineupCycle* cycle = lineup_cycle(position);
  const CycleButton::Item* item = cycle ? cycle->item(cycle->index) : nullptr;
  return item && item->value >= 0 && item->value < mech_count() ? item->value : -1;
}

void ActionScreen::apply_slot_skin(ActionGame& game, GameSlot& slot, int32_t position) {
  slot.action_position = position;
  const auto& choice = game.lineup_skins[static_cast<size_t>(position)];
  if (choice.mech == mech_name(slot.mech)) {
    slot.skin_choice = choice.id;
    slot.skin = 0;
  }
}

void ActionScreen::restore_lineup_skin_mechs(int32_t begin, int32_t end) {
  for (int32_t position = begin; position < end; ++position) {
    LineupCycle* cycle = lineup_cycle(position);
    const auto& choice = draft_skin_choices_[static_cast<size_t>(position)];
    if (!cycle || choice.id.empty()) continue;
    const int32_t mech = mech_index(choice.mech.c_str());
    if (mech >= 0 && mech < mech_count() && lineup_mech(position) != mech) cycle->select_value(mech);
  }
}

void ActionScreen::refresh_paint_units() {
  if (!paint_) return;
  const int32_t previous = paint_->unit.selected_value();
  paint_->unit.clear_items();
  for (int32_t position = 0; position < 11; ++position) {
    if (lineup_mech(position) < 0) continue;
    const std::string name = position == 0 ? "Commander"
        : position < 5 ? "Lancemate " + std::to_string(position - 1) : "Enemy " + std::to_string(position - 4);
    paint_->unit.add_item(name.c_str(), position);
  }
  paint_->unit.select_value(previous);
  refresh_skin_choices();
}

void ActionScreen::refresh_skin_choices() {
  if (!paint_) return;
  paint_->skin.clear_items();
  paint_->skin.set_arrows(0, 0, 0);
  const int32_t position = paint_->unit.selected_value();
  const int32_t mech = lineup_mech(position);
  MechDfn* dfn = mech >= 0 ? mech_dfn(mech) : nullptr;
  if (!dfn || !dfn->skins) return;
  const Pilot* pilot = current_pilot();
  const ActionGame* game = pilot ? pilot->action_game : nullptr;
  const auto& choice = draft_skin_choices_[static_cast<size_t>(position)];
  Skin* selected = nullptr;
  if (choice.mech == mech_name(mech)) {
    selected = dfn->skins->resolve_selection(choice.id);
  } else if (position == 0 && game && game->slot.mech == mech) {
    selected = game->slot.selected_skin(*dfn->skins);
  }
  int32_t item = 0;
  const auto& skins = dfn->skins->skins;
  for (int32_t row = 0; row < static_cast<int32_t>(skins.size()); ++row) {
    const Skin* skin = skins[static_cast<size_t>(row)];
    if (!skin) continue;
    const int32_t added = paint_->skin.add_item(row == 0 ? "Default" : (skin->name ? skin->name : "Paint"), row);
    if (skin == selected) item = added;
  }
  if (paint_->skin.count()) paint_->skin.select(item);
  paint_->skin.set_arrows(paint_->skin.count() > 1, paint_->skin.count() > 1, paint_->skin.count() > 1);
}

void ActionScreen::keep_skin_choice() {
  if (!paint_) return;
  const int32_t position = paint_->unit.selected_value();
  const int32_t mech = lineup_mech(position);
  MechDfn* dfn = mech >= 0 ? mech_dfn(mech) : nullptr;
  if (!dfn || !dfn->skins || !paint_->skin.item(paint_->skin.index)) return;
  const int32_t row = paint_->skin.selected_value();
  const auto& skins = dfn->skins->skins;
  if (row < 0 || static_cast<size_t>(row) >= skins.size() || !skins[static_cast<size_t>(row)]) return;
  auto& choice = draft_skin_choices_[static_cast<size_t>(position)];
  choice = {mech_name(mech), row == 0 ? std::string{} : skins[static_cast<size_t>(row)]->selection_id};
}

// Inline in 0x00489390 and 0x0048a140: the allies' choices, and the wave in
// Progression or else the enemies' and their loadouts'.
void ActionScreen::keep_lineup() {
  ActionSetup& k = action_setup();
  for (int i = 0; i < 5; ++i) k.g820[i] = allies[i].index;
  if (mode_of(scenarios.value_at(scenarios.index)) == 2) {
    k.g87c = waves.index;
  } else {
    for (int i = 0; i < 6; ++i) {
      k.g838[i] = enemies[i].index;
      k.g858[i] = enemy_configs[i].index;
    }
  }
}

// Mech3.exe 1.2 @ 0x0048a810: the wave's enemies (-1 none), each with only its
// loadout, nothing to choose.
void ActionScreen::show_wave(int32_t w) {
  Engine& e = engine();
  fixed = 0;
  wave = w;
  waves.show_for(-1.0f);
  for (EnemyList& l : enemies) l.clear_items();
  // FIX (bug): past the table (the best wave 20, from the reset) the exe reads
  // the strings after it as mechs; here none (the wave shown goes back to the
  // first at once either way).
  const ActionWaveSlot* row = action_wave(w);
  for (int32_t i = 0; i < 6; ++i) {
    filling = i;
    const int32_t mech = row ? row[i].mech : -1;
    const std::string text =
        mech == -1 ? e.message_format_ints(0x28e, {}) : std::string(e.message_format(0x28f, mech_label(e, mech)));
    EnemyList& l = enemies[i];
    l.add_item(text.c_str(), mech);
    l.select(0);
    l.set_arrows(0, 0, 0);
    l.set_label_font(l.inactive_font);
  }
  refresh_paint_units();
}

// Mech3.exe 1.2 @ 0x0048a930: every mech for each enemy (the first without
// none, the player's mech chosen; the others none), then the kept choices.
void ActionScreen::show_custom() {
  Engine& e = engine();
  fixed = 1;
  waves.hide();
  GameSlot* slot = player_slot();
  for (EnemyList& l : enemies) l.clear_items();
  for (int i = 0; i < 6; ++i) {
    EnemyList& l = enemies[i];
    int32_t chosen = 0, n = 0;
    for (int32_t mech = -1; mech < mech_count(); ++mech) {  // ours: the mods' mechs after the exe's
      if (mech == 0x13) continue;  // none
      if (i == 0) {
        if (slot && mech == slot->mech) chosen = n;
        if (mech == -1) continue;
        ++n;
      }
      const std::string text =
          mech == -1 ? e.message_format_ints(0x28e, {}) : std::string(e.message_format(0x28f, mech_label(e, mech)));
      l.add_item(text.c_str(), mech);
    }
    l.set_arrows(1, 1, 1);
    l.set_label_font(l.font);
    l.select(chosen);
  }
  const ActionSetup& k = action_setup();
  for (int i = 0; i < 6; ++i) {
    if (k.g838[i] < 0) continue;
    enemies[i].select(k.g838[i]);
  }
  restore_lineup_skin_mechs(5, 11);
  for (int i = 0; i < 6; ++i) {
    if (k.g838[i] >= 0) enemy_configs[i].select(k.g858[i]);
  }
  refresh_paint_units();
}

// Mech3.exe 1.2 @ 0x0048aac0. Quirk: the commander's mech is chosen by its
// number, not its row (mech 7 has no row), so past it the next mech shows;
// the kept choice ([0x00605820]) replaces it when there is one.
void ActionScreen::reset() {
  Engine& e = engine();
  Pilot* pilot = current_pilot();
  const ActionGame* game = pilot ? pilot->action() : nullptr;
  draft_skin_choices_ = game ? game->lineup_skins : ActionGame::LineupSkins{};
  if (mods_tab) {  // ours: the line as this run stands, said in the log as the screen opens
    const std::string line = ia_mods_line(mods_menu_write_dir());
    mods_text_say(mods_tab->line, line);
    std::printf("mw3: Instant Action open, %s, %d maps\n", line.c_str(), worlds.count());
  }
  const ActionSetup& k = action_setup();
  GameSlot* slot = player_slot();
  worlds.select(k.g874 < worlds.count() ? k.g874 : 0);  // ours: a mod's world kept by a pilot, the mod since gone
  scenarios.select(k.g878);
  descriptions.select(k.g878);
  for (AllyList& l : allies) l.clear_items();
  for (EnemyList& l : enemies) l.clear_items();
  int32_t chosen = 0, row = 0;
  for (int32_t mech = 0; mech < mech_count(); ++mech, ++row) {  // ours: the mods' mechs after the exe's
    if (mech == 7 || mech == 0x13) {
      --row;
      continue;
    }
    allies[0].add_item(e.message_format(0x18b, mech_label(e, mech)), mech);
    if (slot && mech == slot->mech) chosen = mech < 0x13 ? mech : row;  // ours: a mod's mech by its row
  }
  allies[0].select(chosen);
  allies[1].add_item(e.message(0x28a), -1);  // Mobile Field Base: off
  allies[1].add_item(e.message(0x28b), 10);  // on
  for (int i = 2; i < 5; ++i) {
    for (int32_t mech = -1; mech < mech_count(); ++mech) {
      if (mech == 7 || mech == 0x13) continue;
      const std::string text =
          mech == -1 ? e.message_format_ints(0x28c, {}) : std::string(e.message_format(0x28d, mech_label(e, mech)));
      allies[i].add_item(text.c_str(), mech);
    }
    allies[i].select(0);
  }
  if (mode_of(scenarios.value_at(scenarios.index)) == 2) {
    if (Pilot* p = current_pilot()) {
      if (ActionGame* a = p->action()) wave = a->waves;
    }
    const int32_t best = wave;
    waves.fill(best);  // inline here: the same lines
    show_wave(best);
  } else {
    show_custom();
  }
  for (int i = 0; i < 5; ++i) {
    if (k.g820[i] >= 0) allies[i].select(k.g820[i]);
  }
  restore_lineup_skin_mechs(0, 5);
  if (mode_of(scenarios.value_at(scenarios.index)) == 2) {
    ActionGame* a = current_pilot() ? current_pilot()->action() : nullptr;
    const int32_t best = a ? a->waves : 0;  // (the exe reads the pilot's unchecked)
    waves.select(k.g87c < best ? best : k.g87c);
    waves.step(0);
  }
  refresh_paint_units();
  if (paint_) {
    paint_->unit.select_value(0);
    refresh_skin_choices();
  }
}

// Mech3.exe 1.2 @ 0x0048a140. The scenario's mission is looked for (its AI
// paths or reader); without one an earlier scenario is taken, whose reader is
// looked for without ".zbd" (never found). Then the line-up: the commander's
// mech, the field base, the lancemates on the player's side and, unless in
// Progression, the enemies with their loadouts; the choices kept, the pilot
// saved, the briefing.
void ActionScreen::accept() {
  Engine& e = engine();
  Pilot* p = current_pilot();
  ActionGame* g = p ? p->action() : nullptr;
  if (!g) return;  // (the exe goes on unchecked)
  g->lineup_skins = draft_skin_choices_;
  g->count = 0;  // 0x00436a80(0)
  int32_t sc = scenarios.value_at(scenarios.index);
  const char* dir = e.mission_dir(static_cast<uint32_t>(worlds.value_at(worlds.index)));
  char paths[2][0x100];
  std::snprintf(paths[0], sizeof paths[0], "..\\data\\%s\\zrdr\\aipath\\ia%d", dir, kActionScenarios[sc].mission);
  std::snprintf(paths[1], sizeof paths[1], ".\\zbd\\%s\\readeria%d.zbd", dir, kActionScenarios[sc].mission);
  while (!e.file_exists(paths[0]) && !e.file_exists(paths[1]) && sc > 1) {
    --sc;
    std::snprintf(paths[0], sizeof paths[0], "..\\data\\%s\\zrdr\\aipath\\ia%d", dir, kActionScenarios[sc].mission);
    std::snprintf(paths[1], sizeof paths[1], ".\\zbd\\%s\\readeria%d", dir, kActionScenarios[sc].mission);
  }
  g->mode = kActionScenarios[sc].mode;
  if (CycleButton::Item* it = worlds.item(worlds.index)) g->set_text(&g->x38, it->text);  // (the exe reads it unchecked)
  g->set_text(&g->x3c, e.message(kActionScenarios[sc].name));
  g->set_text(&g->x40, e.message(kActionScenarios[sc].desc));
  g->field_bases = allies[1].value_at(allies[1].index) != -1;
  if (GameSlot* s = player_slot()) {
    const int32_t mech = allies[0].value_at(allies[0].index);
    if (s->mech != mech) {
      s->mech = mech;
      s->skin = 0;
      s->skin_choice.clear();
    }
    apply_slot_skin(*g, *s, 0);
  }
  for (int i = 2; i < 5; ++i) {
    const int32_t mech = allies[i].value_at(allies[i].index);
    if (mech != -1) {
      if (GameSlot* s = g->add(mech, 1, nullptr, 0)) apply_slot_skin(*g, *s, i);
    }
  }
  g->x6c = g->mode == 2 ? action_setup().g87c + 1 : 1;
  g->x70 = 0;
  if (kActionScenarios[sc].mode == 2) {
    CycleButton::Item* it = waves.item(waves.index);
    g->x6c = (it ? it->value : 0) + 1;
  } else {
    for (int i = 0; i < 6; ++i) {
      const int32_t mech = enemies[i].value_at(enemies[i].index);
      if (mech == -1) continue;
      if (GameSlot* s = g->add(mech, 0, enemy_configs[i].config_at(enemy_configs[i].index), 0)) {
        apply_slot_skin(*g, *s, 5 + i);
      }
    }
  }
  g->x74 = worlds.value_at(worlds.index);
  g->x78 = kActionScenarios[sc].mission;
  ActionSetup& k = action_setup();
  k.g874 = worlds.index;
  k.g878 = scenarios.index;
  keep_lineup();
  p->save();
  e.pop_state(0);
  e.replace_state(6);
}

}  // namespace mech3
