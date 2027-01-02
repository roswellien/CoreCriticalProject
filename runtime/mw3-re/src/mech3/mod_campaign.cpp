#include "mech3/mod_campaign.h"
#include "mech3/pilot_menu.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>

#include "gamez/zutil/zutl_path.h"
#include "mech3/mission.h"
#include "mech3/pilot.h"
#include "upgrades/mods/campaign_entries.h"
#include "upgrades/mods/content_io.h"
#include "upgrades/mods/pack_manifest.h"
#include "upgrades/reference/reference.h"

namespace mech3 {

namespace fs = std::filesystem;

namespace {
std::string trim(const std::string& s) {
  size_t a = 0, b = s.size();
  while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return s.substr(a, b - a);
}
std::string lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}
// A whole decimal number in [lo, hi], else -1.
int32_t number(const std::string& s, int32_t lo, int32_t hi) {
  if (s.empty() || s.size() > 4) return -1;
  for (char c : s)
    if (!std::isdigit(static_cast<unsigned char>(c))) return -1;
  const int32_t v = std::atoi(s.c_str());
  return v >= lo && v <= hi ? v : -1;
}
// bases=N: 0..3, the most the original ever holds (0x00434e00 sets 3).
bool take_bases(std::vector<std::string>& words, int32_t* bases, std::string* why) {
  for (size_t i = 0; i < words.size(); ++i) {
    if (lower(words[i]).rfind("bases=", 0) != 0) continue;
    if ((*bases = number(words[i].substr(6), 0, 3)) < 0) return *why = words[i] + ": the field bases are 0 to 3", false;
    words.erase(words.begin() + static_cast<long>(i));
    return true;
  }
  return true;
}
// id=<word> on a mission= line, read the way bases= is: the line's name for
// next=/branch= to aim at. Letters, digits, _ and -, up to 64, never "end"
// (any case), once in the file (#1020).
bool take_id(std::vector<std::string>& words, std::string* id, std::string* why) {
  for (size_t i = 0; i < words.size(); ++i) {
    if (lower(words[i]).rfind("id=", 0) != 0) continue;
    const std::string word = words[i], value = word.substr(3);
    words.erase(words.begin() + static_cast<long>(i));
    for (const std::string& other : words)
      if (lower(other).rfind("id=", 0) == 0) return *why = other + ": a second id", false;
    if (value.empty() || value.size() > 64)
      return *why = word + ": an id is 1 to 64 letters, digits, _ or -", false;
    for (char c : value)
      if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-')
        return *why = word + ": an id is letters, digits, _ or -", false;
    if (lower(value) == "end") return *why = word + ": an id is never end", false;
    *id = value;
    return true;
  }
  return true;
}
bool plain_name(const std::string& s) { return !s.empty() && s.find_first_of("/\\. \t") == std::string::npos; }
// A safe pack-relative path to a .rgba file that has a name before the extension.
bool picture_path_valid(const std::string& path) {
  const std::string extension = ".rgba";
  if (!pack_relative_path_valid(path) || path.size() <= extension.size()) return false;
  const size_t stem_end = path.size() - extension.size();
  return path.compare(stem_end, extension.size(), extension) == 0 && path[stem_end - 1] != '/';
}
// The card keys (description=, picture=, author=), each at most once: for the
// campaign's card in the chooser. The texts hold no control character and stay
// within their byte limits; the picture is a safe pack-relative .rgba file.
bool take_card_key(const std::string& key, const std::string& value, ModCampaign* out, std::string* why) {
  std::string* field = key == "description" ? &out->description : key == "picture" ? &out->picture : &out->author;
  const size_t limit = key == "description" ? 300 : key == "author" ? 80 : 0;
  if (value.empty()) {
    *why = "no value";
    return false;
  }
  if (!field->empty()) {
    *why = "a second " + key + "= line";
    return false;
  }
  if (limit != 0 && value.size() > limit) {
    *why = key + "= is over " + std::to_string(limit) + " bytes";
    return false;
  }
  for (unsigned char c : value)
    if (c < 0x20 || c == 0x7f) {
      *why = "a control character in the value";
      return false;
    }
  if (key == "picture" && !picture_path_valid(value)) {
    *why = "the picture is a file in the mod ending in .rgba";
    return false;
  }
  *field = value;
  return true;
}
}  // namespace

bool campaign_parse(const std::string& text, ModCampaign* out) {
  std::istringstream in(text);
  std::string op;
  int n = 0, op_line = 0;  // an op= waiting for its first mission
  int32_t op_bases = -1;
  int pending = -1;  // the last mission= line's index, for next=/branch= (-1 none yet)
  struct Target {    // a next=/branch= line, resolved after the whole file is read
    size_t mission;   // the mission the line belongs to
    int line;         // its line, for refusals
    std::string raw;  // the line as written
    std::string word; // the target id, or "end"
    int which;        // 0 next=, 1 branch=secondary_complete, 2 branch=secondary_failed
  };
  std::vector<Target> targets;
  auto refuse = [&](const std::string& line, const std::string& why) {
    out->error = "line " + std::to_string(n) + ": " + line + ": " + why;
    return false;
  };
  for (std::string raw; std::getline(in, raw);) {
    ++n;
    if (n == 1 && raw.rfind("\xef\xbb\xbf", 0) == 0) raw.erase(0, 3);  // a UTF-8 mark
    const std::string line = trim(raw);
    if (line.empty() || line[0] == '#') continue;
    const size_t eq = line.find('=');
    if (eq == std::string::npos) return refuse(line, "no key=value here");
    const std::string key = lower(trim(line.substr(0, eq))), value = trim(line.substr(eq + 1));
    if (upgrades::reference::key_is(key, "name") || upgrades::reference::key_is(key, "movie_start") || upgrades::reference::key_is(key, "movie_end") || upgrades::reference::key_is(key, "stock")) {
      std::string& field = key == "name" ? out->name : key == "movie_start" ? out->movie_start : key == "movie_end" ? out->movie_end : out->stock;
      if (value.empty()) return refuse(line, "no value");
      if (key != "stock" && !field.empty()) return refuse(line, "a second " + key + "= line");
      if (key == "stock" && lower(value) != "default") return refuse(line, "only stock=default (the original's new-campaign stock) for now");
      if (key != "name" && !plain_name(value)) return refuse(line, "a movie is fmv.zrd's name, one word");
      field = key == "stock" ? "default" : value;
    } else if (upgrades::reference::key_is(key, "description") || upgrades::reference::key_is(key, "picture") || upgrades::reference::key_is(key, "author")) {
      std::string why;
      if (!take_card_key(key, value, out, &why)) return refuse(line, why);
    } else if (upgrades::reference::key_is(key, "op")) {
      std::istringstream ws(value);
      std::vector<std::string> words;
      for (std::string w; ws >> w;) words.push_back(w);
      int32_t bases = -1;
      std::string why;
      if (!take_bases(words, &bases, &why)) return refuse(line, why);
      op.clear();
      for (const std::string& w : words) op += (op.empty() ? "" : " ") + w;
      if (op.empty()) return refuse(line, "an operation needs its heading");
      if (op_line) return out->error = "line " + std::to_string(op_line) + ": an op= with no mission after it", false;
      op_line = n, op_bases = bases;
      pending = -1;  // an op= heading takes the missions after it; a next=/branch= there has none above it
    } else if (upgrades::reference::key_is(key, "mission")) {
      std::istringstream ws(value);
      std::vector<std::string> words;
      for (std::string w; ws >> w;) words.push_back(w);
      CampaignMission m;
      std::string why;
      if (!take_bases(words, &m.bases, &why)) return refuse(line, why);
      if (!take_id(words, &m.id, &why)) return refuse(line, why);
      if (words.size() < 2 || words.size() > 4) return refuse(line, "mission=<world> <number> [briefing] [movie] [bases=N] [id=]");
      if (!plain_name(words[0])) return refuse(line, "the world is a folder's name, one word");
      if ((m.number = number(words[1], 1, 99)) < 0) return refuse(line, words[1] + ": the mission's number is 1 to 99 (its m<n> block)");
      for (size_t i = 2; i < words.size(); ++i) {
        if (words[i] != "-" && !plain_name(words[i])) return refuse(line, words[i] + ": a briefing or movie is one word, - for none");
        (i == 2 ? m.briefing : m.movie) = words[i] == "-" ? "" : words[i];
      }
      m.world = words[0];
      m.op = op;
      m.line = n;
      // The op's first mission: its bases reset here unless the line sets its own.
      if (op_line && m.bases < 0) m.bases = op_bases;
      op_line = 0;
      if (out->missions.size() >= 99) return refuse(line, "more than 99 missions");
      for (const CampaignMission& prev : out->missions)
        if (!m.id.empty() && lower(prev.id) == lower(m.id))
          return refuse(line, "the id " + m.id + " is already a mission's above");
      pending = static_cast<int>(out->missions.size());
      out->missions.push_back(m);
    } else if (upgrades::reference::key_is(key, "next") || upgrades::reference::key_is(key, "branch")) {
      // next= and branch= belong to the mission= above them; before any
      // mission (or after an op=, which takes the missions after it) there is
      // none: refused like every other line that does not read.
      if (pending < 0)
        return refuse(line, key == "next" ? "a next= with no mission= above it" : "a branch= with no mission= above it");
      std::istringstream ws(value);
      std::vector<std::string> words;
      for (std::string w; ws >> w;) words.push_back(w);
      if (key == "next") {
        if (words.size() != 1) return refuse(line, "next=<id|end>");
        for (const Target& t : targets)
          if (t.mission == static_cast<size_t>(pending) && t.which == 0)
            return refuse(line, "a second next= line for this mission");
        targets.push_back({static_cast<size_t>(pending), n, line, words[0], 0});
      } else {
        if (words.size() != 2) return refuse(line, "branch=<condition> <id|end>");
        const std::string condition = lower(words[0]);
        int which = 0;
        if (condition == "secondary_complete") which = 1;
        else if (condition == "secondary_failed") which = 2;
        else return refuse(line, words[0] + ": the condition is secondary_complete or secondary_failed");
        for (const Target& t : targets)
          if (t.mission == static_cast<size_t>(pending) && t.which == which)
            return refuse(line, "a second branch=" + condition + " line for this mission");
        targets.push_back({static_cast<size_t>(pending), n, line, words[1], which});
      }
    } else {
      return refuse(line, "no such key (name, stock, movie_start, movie_end, op, mission, next, branch, description, picture, author)");
    }
  }
  if (out->error.empty())
    // The targets resolve only after the whole file is read: a name may be
    // given below, and a target must be a later mission (the saves are filed
    // by place, so a loop cannot be held).
    for (const Target& t : targets) {
      int32_t place = 0;  // "end"
      if (lower(t.word) != "end") {
        int32_t found = 0;
        for (size_t i = 0; i < out->missions.size(); ++i)
          if (!out->missions[i].id.empty() && lower(out->missions[i].id) == lower(t.word))
            found = static_cast<int32_t>(i + 1);
        if (!found) {
          out->error = "line " + std::to_string(t.line) + ": " + t.raw + ": no mission has the id " + t.word;
          return false;
        }
        if (found <= static_cast<int32_t>(t.mission) + 1) {
          out->error = "line " + std::to_string(t.line) + ": " + t.raw + ": the target " + t.word +
                       " is not a later mission";
          return false;
        }
        place = found;
      }
      (t.which == 0 ? out->missions[t.mission].next
                    : t.which == 1 ? out->missions[t.mission].branch_complete
                                   : out->missions[t.mission].branch_failed) = place;
    }
  if (op_line) {
    out->error = "line " + std::to_string(op_line) + ": an op= with no mission after it";
  } else if (out->name.empty()) {
    out->error = "no name= line";
  } else if (out->missions.empty()) {
    out->error = "no mission= line";
  }
  return out->error.empty();
}

bool campaign_load(const std::string& mod_path, const std::string& mod, const std::string& file, ModCampaign* out, size_t text_limit, content_io::Budget* budget) {
  out->mod = mod;
  out->file = file;
  // The report opts into native UTF-8 paths and a bounded reader. Ordinary
  // startup retains its existing read and filename interpretation below.
  const fs::path rel = (text_limit ? fs::u8path(file) : fs::path(file)).lexically_normal();
  std::string stem = text_limit ? content_io::utf8(rel.filename()) : rel.filename().string();
  if (lower(stem).size() > 4 && lower(stem).compare(stem.size() - 4, 4, ".txt") == 0) stem.resize(stem.size() - 4);
  out->id = stem;
  bool ok_id = !stem.empty() && stem.size() <= 32;
  for (char c : stem) ok_id = ok_id && (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-');
  if (file.empty() || rel.is_absolute() || rel.has_root_name() || file.find("..") != std::string::npos) {
    out->error = "campaign=" + file + ": a file inside the mod";
    return false;
  }
  if (!ok_id) {
    out->error = "campaign=" + file + ": its name (its pilots' folder) is letters, digits, _ and -, up to 32";
    return false;
  }
  if (text_limit) {
    fs::path path = fs::u8path(mod_path);
    for (const auto& part : rel) {
      path /= part;
      if (content_io::is_link(path)) { out->error = "A campaign path is a link."; return false; }
    }
    std::string text;
    if (!content_io::read_text(path, text_limit, &text, &out->error, budget)) return false;
    return campaign_parse(text, out);
  }
  std::ifstream f(fs::path(mod_path) / rel);
  if (!f) {
    out->error = "campaign=" + file + ": no such file in the mod";
    return false;
  }
  std::stringstream ss;
  ss << f.rdbuf();
  return campaign_parse(ss.str(), out);
}

const CampaignMission* campaign_missing_world(const ModCampaign& c, const std::function<bool(const std::string&)>& known) {
  for (const CampaignMission& m : c.missions)
    if (!known(m.world)) return &m;
  return nullptr;
}

int32_t campaign_next_place(const ModCampaign& c, int32_t place, SecondaryOutcome outcome, const char** why) {
  if (place < 1 || static_cast<size_t>(place) > c.missions.size()) {
    if (why) *why = "no such place";
    return 0;  // the campaign's end
  }
  const CampaignMission& m = c.missions[static_cast<size_t>(place) - 1];
  // A matching branch= first, else next=, else the next line. A mission with
  // no secondary objectives shown matches neither branch.
  int32_t branch = -1;
  if (outcome == SecondaryOutcome::kAllDone) branch = m.branch_complete;
  else if (outcome == SecondaryOutcome::kNotAllDone) branch = m.branch_failed;
  if (branch >= 0) {
    if (why) *why = outcome == SecondaryOutcome::kAllDone ? "secondary_complete" : "secondary_failed";
    return branch;
  }
  if (m.next >= 0) {
    if (why) *why = "next";
    return m.next;
  }
  if (place < static_cast<int32_t>(c.missions.size())) {
    if (why) *why = "the next line";
    return place + 1;
  }
  if (why) *why = "the end";
  return 0;
}

bool campaign_world_start(const ModCampaign& c, int32_t place) {
  if (place < 1 || static_cast<size_t>(place) > c.missions.size() || place == 1) return true;
  // Every mission that can lead to this one (by branch, by next, or by
  // following on) on the same world: else it starts its world afresh.
  const std::string& world = c.missions[static_cast<size_t>(place) - 1].world;
  const SecondaryOutcome outcomes[3] = {SecondaryOutcome::kNone, SecondaryOutcome::kAllDone, SecondaryOutcome::kNotAllDone};
  bool any = false, same = true;
  for (int32_t q = 1; q < place; ++q)
    for (SecondaryOutcome o : outcomes)
      if (campaign_next_place(c, q, o) == place) {
        any = true;
        same = same && lower(c.missions[static_cast<size_t>(q) - 1].world) == lower(world);
      }
  return !any || !same;
}

std::vector<ModCampaign>& mod_campaigns() {
  static std::vector<ModCampaign> c;
  return c;
}

std::string campaign_pilots_dir(const ModCampaign& c) { return std::string(kEntriesFolder) + "/" + c.mod + "~" + c.id + "/pilots"; }

namespace {
std::unique_ptr<ModCampaign> g_entered;
std::string g_entered_entry;  // the entry it was entered as: its own, or a copy's (#1365)

// Its entry (upgrades/mods/campaign_entries.h), and an entry's folder on disk, our marker in it.
std::string entry_id(const ModCampaign& c) { return c.mod + "~" + c.id; }
fs::path disk_folder(const std::string& entry) { return fs::path(zutl::write_path((std::string(kEntriesFolder) + "\\" + entry).c_str())); }

// Every pilot let go, each saved while dirty (its destructor), as a new start finds them. Nothing of ours keeps
// a pointer to one: the current pilot and every pilot screen's chosen are cleared first (FIX (bug): the screen's
// was left, and the games list was filled from the deleted pilot when a mission ended inside a campaign).
void drop_pilots() {
  current_pilot() = nullptr;
  pilot_screens_forget_pilots();
  for (Pilot* p : pilots()) delete p;
  pilots().clear();
}
}  // namespace

const ModCampaign* entered_campaign() { return g_entered.get(); }

bool campaign_enter(const ModCampaign& c, std::string* why, const std::string& entry) {
  CampaignEntry e;
  e.kind = CampaignEntry::kImported, e.id = entry.empty() ? entry_id(c) : entry, e.name = c.name, e.mod = c.mod, e.campaign = c.id;
  const fs::path dir = disk_folder(e.id);
  if (!entry_ensure(dir.parent_path().parent_path().string(), e, why)) return false;  // the write dir, two up
  // Entered again (the main menu comes back after each mission and opens the entry anew): the pilots are read
  // again from their files, as written at the mission's end, and the pilot who flew it is found again by name.
  const bool again = g_entered && g_entered_entry == e.id && current_pilot();
  const std::string flying = again ? current_pilot()->name : "";
  drop_pilots();
  g_entered = std::make_unique<ModCampaign>(c);
  g_entered_entry = e.id;
  set_pilots_folder(entry_pilots_folder(e.id));
  load_pilots();
  if (!flying.empty()) current_pilot() = find_pilot(flying.c_str());
  return true;
}

void campaign_leave() {
  drop_pilots();
  g_entered.reset();
  g_entered_entry.clear();
  set_pilots_folder("pilots");
  load_pilots();
}

bool campaign_pilots_remove(const ModCampaign& c, const std::function<bool()>& confirm, std::string* why) {
  const fs::path dir = disk_folder(entry_id(c));
  std::error_code ec;
  auto refuse = [&](const std::string& w) {
    if (why) *why = w;
    return false;
  };
  if (g_entered && lower(g_entered_entry) == lower(entry_id(c))) return refuse("the campaign is entered");
  if (!fs::is_directory(dir, ec)) return refuse("no pilots for it");
  if (!fs::is_regular_file(dir / kCampaignMarker, ec)) return refuse(dir.generic_string() + " has no " + kCampaignMarker + ": not the game's");
  if (!confirm || !confirm()) return refuse("not confirmed");
  fs::remove_all(dir, ec);
  return !ec || refuse(ec.message());
}

// ---- the campaign game on the list (pilot.h) ----

CampaignGame* new_campaign_game(Pilot* p, int32_t campaign, int32_t mission) {
  if (g_entered) return new ModCampaignGame(p, mission);
  return new CampaignGame(p, campaign, mission);
}
CampaignGame* read_campaign_game(Pilot* p) {
  if (g_entered) return new ModCampaignGame(p);
  return new CampaignGame(p);
}

ModCampaignGame::ModCampaignGame(Pilot* p, int32_t place) : CampaignGame(p, 1, place) {
  if (const CampaignMission* e = entry(); e && place == 1 && e->bases >= 0) a8 = ac = e->bases;
}

const CampaignMission* ModCampaignGame::entry() const {
  if (!g_entered || mission < 1 || static_cast<size_t>(mission) > g_entered->missions.size()) return nullptr;
  return &g_entered->missions[static_cast<size_t>(mission) - 1];
}

int32_t ModCampaignGame::operation() const {
  const CampaignMission* e = entry();
  if (!e) return 0;
  const std::string w = lower(e->world);
  return w == "c1" ? 1 : w == "c2" ? 2 : w == "c3" ? 3 : 4;
}

int32_t ModCampaignGame::mission_number() const {
  const CampaignMission* e = entry();
  return e ? e->number : 0;
}

int32_t ModCampaignGame::world_index() const {
  const CampaignMission* e = entry();
  return e ? mission_dir_index(e->world.c_str()) : -1;
}

const char* ModCampaignGame::name() {
  const CampaignMission* e = entry();
  if (!e) return (text = "Mission " + std::to_string(mission)).c_str();
  int32_t n = 1;
  for (const CampaignMission* m = e; m != &g_entered->missions.front() && (m - 1)->op == e->op; --m) ++n;
  text = (e->op.empty() ? "" : e->op + ", ") + "Mission " + std::to_string(n);
  return text.c_str();
}

// Where a won mission goes: the win's outcome (set_win_outcome) when the win
// gave one, else next=, else the next line; with its bases= when it sets them
// (an op= heading's first line takes the heading's), else carried; the
// campaign's end or past the last line, over.
bool ModCampaignGame::advance(int32_t& op, int32_t& m, int32_t& bases, SecondaryOutcome secondary) const {
  op = 1;
  const int32_t place = g_entered ? (win_next_ >= 0 ? win_next_ : campaign_next_place(*g_entered, mission, secondary)) : 0;
  m = place > 0 ? place : mission + 1;
  if (!g_entered || place < 1 || static_cast<size_t>(place) > g_entered->missions.size()) return true;
  const int32_t b = g_entered->missions[static_cast<size_t>(place) - 1].bases;
  bases = b >= 0 ? b : a8;
  return false;
}

const char* ModCampaignGame::intro_movie() const {
  return mission == 1 && g_entered && !g_entered->movie_start.empty() ? g_entered->movie_start.c_str() : nullptr;
}

const char* ModCampaignGame::briefing() const {
  const CampaignMission* e = entry();
  return e && !e->briefing.empty() ? e->briefing.c_str() : nullptr;
}

const char* ModCampaignGame::movie() const {
  const CampaignMission* e = entry();
  return e && !e->movie.empty() ? e->movie.c_str() : nullptr;
}

// A world's start on the list (the original's Op N Mission 1 and Op 4
// Mission 4): the first mission and any that several worlds can lead to. 0x004352d0's
// restore skips it; a replay loads its world afresh.
bool ModCampaignGame::world_start() const {
  const CampaignMission* e = entry();
  return !e || campaign_world_start(*g_entered, mission);
}

bool ModCampaignGame::last() const {
  if (!g_entered) return false;
  if (win_next_ >= 0) return win_next_ == 0;  // the win's choice was the end
  return campaign_next_place(*g_entered, mission, SecondaryOutcome::kNone) == 0;  // as advance() without an outcome
}

// Ours (#1020): the win's outcome, handed over while the mission's objectives
// are still loaded (WinState::enter, the same read the debriefing makes), so
// last() and advance() give the same answer for the one win.
void ModCampaignGame::set_win_outcome(SecondaryOutcome outcome) {
  const CampaignMission* e = entry();
  if (!e) return;  // a mission won again chooses again
  const char* why = nullptr;
  win_next_ = campaign_next_place(*g_entered, mission, outcome, &why);
  const CampaignMission* to = win_next_ >= 1 && static_cast<size_t>(win_next_) <= g_entered->missions.size()
                                  ? &g_entered->missions[static_cast<size_t>(win_next_) - 1]
                                  : nullptr;
  std::printf("mw3: campaign branch: %s -> %s (%s)\n",
              !e->id.empty() ? e->id.c_str() : ("mission " + std::to_string(mission)).c_str(),
              to ? (!to->id.empty() ? to->id.c_str() : ("mission " + std::to_string(win_next_)).c_str()) : "end", why);
}

bool ModCampaignGame::restore() {
  if (b0 || world_start() || !readable()) return false;
  return pilot_hooks().load_world(path(), 2);
}

}  // namespace mech3
