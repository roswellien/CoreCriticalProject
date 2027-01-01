#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

#include "check.h"
#include "server/server_settings.h"

namespace {

using mw3server::parse_settings;
using mw3server::ServerSettings;

// The error for this text, which must leave the settings alone; "" if it is accepted.
std::string error_of(const std::string& text) {
  ServerSettings settings;
  settings.name = "Unchanged";
  settings.port = 1;
  std::string error;
  const bool is_accepted = parse_settings(text, &settings, &error);
  EXPECT(is_accepted == error.empty());
  if (!is_accepted) EXPECT(settings.name == "Unchanged" && settings.port == 1);
  return error;
}

bool mentions(const std::string& error, const std::vector<std::string>& words) {
  for (const std::string& word : words) {
    if (error.find(word) == std::string::npos) return false;
  }
  return true;
}

}  // namespace

TEST(server_settings_an_empty_file_changes_nothing) {
  ServerSettings settings;
  std::string error;
  EXPECT(parse_settings("", &settings, &error) && error.empty());
  EXPECT(parse_settings("# only a comment\n", &settings, &error));
  EXPECT(settings.address == "127.0.0.1" && settings.port == 27930 && settings.max_players == 2);
  EXPECT(settings.name == "MW3 Server");
  EXPECT(settings.starts_automatically && settings.start.min_players == 2);
  EXPECT(settings.start.timer == std::chrono::seconds(60));
  EXPECT(settings.start.ready_timer == std::chrono::seconds(5));
  EXPECT(settings.load_patience.stall == std::chrono::seconds(30));
  EXPECT(settings.load_patience.limit == std::chrono::minutes(5));
  EXPECT(settings.rules.kill_limit == 5 && settings.rules.minutes == 10);
  EXPECT(settings.rules.has_respawn);
  EXPECT(settings.mech_rules == znet::DedicatedMechRules{});
  EXPECT(settings.mech_rules.max_tons == 100 && settings.mech_rules.allows_custom);
  EXPECT(settings.rotation.maps == mw3server::all_dedicated_maps());
  EXPECT(settings.rotation.maps.size() == 10 && !settings.rotation.is_random);
  EXPECT(!settings.has_address && !settings.has_max_players && !settings.has_round_settings);
}

TEST(server_settings_reads_every_setting) {
  const std::string text = R"(
[server]
address = "192.168.1.20"
port = 28000
name = "Friday Night"
max_players = 8

[start]
automatic = false
min_players = 4
timer_seconds = 90
ready_seconds = 10
load_stall_seconds = 45
load_limit_minutes = 7
late_join = "next-round"

[rules]
game_type = "free-for-all"
kill_limit = "unlimited"
time_limit_minutes = 30
respawn = false

[mechs]
max_tons = 75
custom_variants = false
stock_variants = ["Mad Cat: Primary", "thor: alternate b", "Madcat:Primary"]

[maps]
rotation = ["c3mp4", "c1mp1", "c3mp4"]
order = "random"
fit_players = true
)";
  ServerSettings settings;
  std::string error;
  EXPECT(parse_settings(text, &settings, &error));
  EXPECT(settings.address == "192.168.1.20" && settings.port == 28000);
  EXPECT(settings.name == "Friday Night" && settings.max_players == 8);
  EXPECT(settings.has_address && settings.has_max_players && settings.has_round_settings);
  EXPECT(!settings.starts_automatically && settings.start.min_players == 4);
  EXPECT(settings.start.timer == std::chrono::seconds(90));
  EXPECT(settings.start.ready_timer == std::chrono::seconds(10));
  EXPECT(settings.load_patience.stall == std::chrono::seconds(45));
  EXPECT(settings.load_patience.limit == std::chrono::minutes(7));
  EXPECT(settings.rules.kill_limit == znet::kDedicatedNoLimit);
  EXPECT(settings.rules.minutes == 30 && !settings.rules.has_respawn);
  EXPECT(settings.mech_rules.max_tons == 75 && !settings.mech_rules.allows_custom);
  const std::vector<znet::DedicatedStockVariant> wanted = {{9, 0}, {17, 2}};
  EXPECT(settings.mech_rules.stock_variants == wanted);
  const std::vector<const mech3::DedicatedMap*> maps = {mech3::find_dedicated_map("c3mp4"),
                                                        mech3::find_dedicated_map("c1mp1"),
                                                        mech3::find_dedicated_map("c3mp4")};
  EXPECT(settings.rotation.maps == maps && settings.rotation.is_random);
  EXPECT(!settings.has_late_join && settings.fits_maps_to_players);
  const ServerSettings defaults;
  EXPECT(defaults.has_late_join && !defaults.fits_maps_to_players);
}

TEST(server_settings_wrong_values_are_errors_with_their_line) {
  const std::vector<std::string> wrong_lines = {
      "[server]\naddress = \"localhost\"",     "[server]\naddress = \"0.0.0.0\"",
      "[server]\nport = 0",                    "[server]\nport = 65536",
      "[server]\nport = \"27930\"",            "[server]\nport = 27930.0",
      "[server]\nname = \"\"",                 "[server]\nname = 5",
      "[server]\nmax_players = 1",             "[server]\nmax_players = 9",
      "[start]\nautomatic = 1",                "[start]\nmin_players = 1",
      "[start]\ntimer_seconds = 4",            "[start]\ntimer_seconds = -60",
      "[start]\nready_seconds = 0",            "[start]\nload_stall_seconds = 9",
      "[start]\nload_limit_minutes = 0",       "[rules]\ngame_type = \"team\"",
      "[rules]\nkill_limit = 2",               "[rules]\nkill_limit = 100",
      "[rules]\nkill_limit = \"5\"",           "[rules]\ntime_limit_minutes = 1",
      "[rules]\ntime_limit_minutes = 4294967306", "[rules]\nrespawn = \"yes\"",
      "[mechs]\nmax_tons = 25",                "[mechs]\nmax_tons = 105",
      "[mechs]\nmax_tons = 72",                "[mechs]\ncustom_variants = 1",
      "[mechs]\nstock_variants = []",          "[mechs]\nstock_variants = \"none\"",
      "[maps]\nrotation = []",                "[maps]\nrotation = \"c1mp1\"",
      "[maps]\norder = \"shuffled\"",
      "[start]\nlate_join = true",
      "[start]\nlate_join = \"later\"",
      "[maps]\nfit_players = \"yes\"",
  };
  for (const std::string& text : wrong_lines) {
    const size_t key_begin = text.find('\n') + 1;
    const std::string key = text.substr(key_begin, text.find(' ', key_begin) - key_begin);
    EXPECT(mentions(error_of(text), {"line 2: ", key, "must be"}));
  }
}

TEST(server_settings_nothing_unknown_goes_unnoticed) {
  EXPECT(mentions(error_of("[mech]\nmax_tons = 100"), {"line 1", "unknown setting mech"}));
  EXPECT(mentions(error_of("[mechs]\nmax_ton = 100"), {"line 2", "max_ton", "[mechs]"}));
  EXPECT(mentions(error_of("port = 5"), {"line 1", "unknown setting port"}));
  EXPECT(mentions(error_of("[server]\nport = 5\nprot = 6"), {"line 3", "prot", "[server]"}));
  EXPECT(mentions(error_of("[Rules]\nrespawn = true"), {"line 1", "Rules"}));
  EXPECT(mentions(error_of("server = 5"), {"line 1", "[server] must be a table"}));
  // The first of several errors is the one that counts.
  EXPECT(mentions(error_of("[server]\nport = 0\n[rules]\nkill_limit = 3"), {"line 2", "port"}));
}

TEST(server_settings_text_that_is_no_toml_is_an_error) {
  EXPECT(mentions(error_of("[server]\nport ="), {"line "}));
  EXPECT(mentions(error_of("[server\nport = 5"), {"line 1"}));
  EXPECT(mentions(error_of("[server]\nport = 5\nport = 6"), {"line 3"}));
  EXPECT(!error_of(std::string("[server]\nname = \"a\0b\"", 21)).empty());
  EXPECT(!error_of("\xff\xfe[\x01").empty());
  EXPECT(!error_of(std::string(20000, '[')).empty());
  EXPECT(!error_of("a = " + std::string(20000, '[')).empty());
}

TEST(server_settings_that_contradict_each_other_are_errors) {
  EXPECT(mentions(error_of("[start]\ntimer_seconds = 5\nready_seconds = 6"),
                  {"ready_seconds", "timer_seconds"}));
  EXPECT(mentions(error_of("[start]\nload_stall_seconds = 61\nload_limit_minutes = 1"),
                  {"load_stall_seconds", "load_limit_minutes"}));
}

TEST(server_settings_mechs_must_be_the_games_and_light_enough) {
  const auto error_with = [](const std::string& settings) {
    return error_of("[mechs]\n" + settings);
  };
  const std::vector<std::string> unknown_names = {"Mad Cat: Alternate E", "Mad Cat",
                                                  "Elemental: Primary", "", "Atlas: Primary"};
  for (const std::string& name : unknown_names) {
    EXPECT(mentions(error_with("stock_variants = [\"Thor: Primary\",\n \"" + name + "\"]"),
                    {"line 3", "stock_variants", "\"" + name + "\"", "none of the game's"}));
  }
  EXPECT(mentions(error_with("stock_variants = [5]"), {"line 2", "none of the game's"}));
  EXPECT(mentions(error_with("max_tons = 70\n"
                             "stock_variants = [\"Thor: Primary\", \"Daishi: Primary\"]"),
                  {"Daishi: Primary", "100 tons", "max_tons"}));
  EXPECT(error_with("max_tons = 70\nstock_variants = [\"Thor: Primary\"]").empty());
}

TEST(server_settings_maps_must_be_the_games) {
  ServerSettings settings;
  std::string error;
  EXPECT(parse_settings("[maps]\nrotation = \"all\"", &settings, &error));
  EXPECT(settings.rotation.maps.size() == 10 && settings.has_round_settings);
  for (const std::string id : {"\"c1mp3\"", "\"C1MP1\"", "\"\"", "5"}) {
    EXPECT(mentions(error_of("[maps]\nrotation = [\"c1mp1\",\n " + id + "]"),
                    {"line 3", "rotation", "none of the game's"}));
  }
  EXPECT(mentions(error_of("[maps]\nmaps = \"all\""), {"line 2", "unknown setting maps"}));
}

TEST(server_settings_a_missing_file_is_an_error) {
  ServerSettings settings;
  std::string error;
  EXPECT(!mw3server::read_settings_file("no_such_directory/none.toml", &settings, &error));
  EXPECT(mentions(error, {"no_such_directory/none.toml"}));
}
