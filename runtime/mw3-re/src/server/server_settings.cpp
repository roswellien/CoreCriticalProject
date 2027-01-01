#include "server/server_settings.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <vector>

#include "frontend/sdl/dedicated_session.h"
#include "mech3/mp_stock.h"
#include "server/stock_variants.h"

#define TOML_EXCEPTIONS 0
#define TOML_ENABLE_FORMATTERS 0
#include "toml++/toml.hpp"

namespace mw3server {
namespace {

constexpr size_t kMaxFileBytes = 64 * 1024;

std::string at_line(const toml::source_region& source, const std::string& message) {
  return "line " + std::to_string(source.begin.line) + ": " + message;
}

// Takes the settings out of one [table]. Remembers the first error only.
class TableReader {
 public:
  TableReader(toml::table& file, const char* table_name) : name_(table_name) {
    toml::node* node = file.get(table_name);
    if (node == nullptr) return;
    table_ = node->as_table();
    if (table_ == nullptr) fail(*node, std::string("[") + table_name + "] must be a table");
  }

  bool is_present() const { return table_ != nullptr; }

  std::optional<int64_t> whole_number(const char* key, int64_t low, int64_t high) {
    toml::node* node = take(key);
    if (node == nullptr) return std::nullopt;
    const std::optional<int64_t> value = node->value_exact<int64_t>();
    if (value && *value >= low && *value <= high) return value;
    refuse(*node, key,
           "a whole number from " + std::to_string(low) + " to " + std::to_string(high));
    return std::nullopt;
  }

  std::optional<int64_t> whole_number_in_steps(const char* key, int64_t low, int64_t high,
                                               int64_t step) {
    toml::node* node = table_ != nullptr ? table_->get(key) : nullptr;
    const std::optional<int64_t> value = whole_number(key, low, high);
    if (!value || *value % step == 0) return value;
    refuse(*node, key, "a multiple of " + std::to_string(step));
    return std::nullopt;
  }

  std::optional<std::chrono::seconds> seconds(const char* key, int64_t low, int64_t high) {
    const std::optional<int64_t> value = whole_number(key, low, high);
    if (!value) return std::nullopt;
    return std::chrono::seconds(*value);
  }

  std::optional<bool> yes_or_no(const char* key) {
    toml::node* node = take(key);
    if (node == nullptr) return std::nullopt;
    const std::optional<bool> value = node->value_exact<bool>();
    if (!value) refuse(*node, key, "true or false");
    return value;
  }

  // A text that `is_allowed` accepts; `wanted` tells the operator which ones do.
  template <class IsAllowed>
  std::optional<std::string> text(const char* key, const char* wanted, IsAllowed is_allowed) {
    toml::node* node = take(key);
    if (node == nullptr) return std::nullopt;
    const std::optional<std::string> value = node->value_exact<std::string>();
    if (value && is_allowed(*value)) return value;
    refuse(*node, key, wanted);
    return std::nullopt;
  }

  // "all" (an empty list), or the names of some of the game's own variants.
  std::optional<std::vector<StockVariant>> stock_variants(const char* key) {
    toml::node* node = take(key);
    if (node == nullptr) return std::nullopt;
    std::vector<StockVariant> variants;
    if (node->value_exact<std::string>() == "all") return variants;
    const toml::array* names = node->as_array();
    if (names == nullptr || names->empty()) {
      refuse(*node, key, "\"all\" or a list like [\"Mad Cat: Primary\"]");
      return std::nullopt;
    }
    for (const toml::node& item : *names) {
      const std::string name = item.value_exact<std::string>().value_or("");
      const std::optional<StockVariant> variant = find_stock_variant_by_name(name);
      if (!variant) {
        fail(item, std::string(key) + " in [" + name_ + "] has \"" + name +
                       "\", which is none of the game's variants");
        return std::nullopt;
      }
      const bool is_repeated =
          std::any_of(variants.begin(), variants.end(),
                      [&](const StockVariant& other) { return other.id == variant->id; });
      if (!is_repeated) variants.push_back(*variant);
    }
    return variants;
  }

  // "all", or the ids of some of the game's maps. One may be there more than once.
  std::optional<std::vector<const mech3::DedicatedMap*>> maps(const char* key) {
    toml::node* node = take(key);
    if (node == nullptr) return std::nullopt;
    if (node->value_exact<std::string>() == "all") return all_dedicated_maps();
    const toml::array* ids = node->as_array();
    if (ids == nullptr || ids->empty()) {
      refuse(*node, key, "\"all\" or a list like [\"c1mp1\", \"c2mp2\"]");
      return std::nullopt;
    }
    std::vector<const mech3::DedicatedMap*> maps;
    for (const toml::node& item : *ids) {
      const std::string id = item.value_exact<std::string>().value_or("");
      const mech3::DedicatedMap* const map = mech3::find_dedicated_map(id);
      if (map == nullptr) {
        fail(item, std::string(key) + " in [" + name_ + "] has \"" + id +
                       "\", which is none of the game's multiplayer maps");
        return std::nullopt;
      }
      maps.push_back(map);
    }
    return maps;
  }

  // One of the values in the original's lobby, or "unlimited".
  template <size_t kCount>
  std::optional<uint8_t> stock_limit(const char* key, const char* wanted,
                                     const std::array<int32_t, kCount>& stock_limits) {
    static_assert(znet::kDedicatedNoLimit == mech3::kStockUnlimitedLimit);
    toml::node* node = take(key);
    if (node == nullptr) return std::nullopt;
    if (node->value_exact<std::string>() == "unlimited") return znet::kDedicatedNoLimit;
    const int64_t value = node->value_exact<int64_t>().value_or(0);
    const bool is_stock =
        value != znet::kDedicatedNoLimit &&
        std::find(stock_limits.begin(), stock_limits.end(), value) != stock_limits.end();
    if (is_stock) return static_cast<uint8_t>(value);
    refuse(*node, key, wanted);
    return std::nullopt;
  }

  // To be called last: whatever nobody asked for is unknown.
  void finish(std::string* error) {
    if (table_ != nullptr) {
      for (const auto& [key, node] : *table_) {
        const std::string name(key.str());
        if (known_keys_.count(name) == 0) {
          fail(node, "unknown setting " + name + " in [" + name_ + "]");
        }
      }
    }
    if (error->empty()) *error = error_;
  }

 private:
  toml::node* take(const char* key) {
    known_keys_.insert(key);
    return table_ != nullptr ? table_->get(key) : nullptr;
  }
  void refuse(const toml::node& node, const char* key, const std::string& wanted) {
    fail(node, std::string(key) + " in [" + name_ + "] must be " + wanted);
  }
  void fail(const toml::node& node, const std::string& message) {
    if (error_.empty()) error_ = at_line(node.source(), message);
  }

  std::string name_;
  toml::table* table_ = nullptr;
  std::set<std::string> known_keys_;
  std::string error_;
};

template <class Value, class Setting>
void set_if_given(const std::optional<Value>& value, Setting* setting) {
  if (value) *setting = static_cast<Setting>(*value);
}

void read_server_table(toml::table& file, ServerSettings* settings, std::string* error) {
  TableReader table(file, "server");
  const auto is_address = [](const std::string& text) { return is_valid_unicast_ipv4(text); };
  set_if_given(table.text("address", "an IPv4 address of this computer", is_address),
               &settings->address);
  const auto is_folder_name = [](const std::string& text) { return !text.empty(); };
  set_if_given(table.text("game_dir", "the folder of the game's files", is_folder_name),
               &settings->game_dir);
  set_if_given(table.whole_number("port", 1, 65535), &settings->port);
  const auto is_name = [](const std::string& text) {
    return sdlfe::validate_dedicated_name(text, nullptr);
  };
  set_if_given(table.text("name", "a name of at most 63 bytes", is_name), &settings->name);
  set_if_given(table.whole_number("max_players", kMinMaxPlayers, kMaxMaxPlayers),
               &settings->max_players);
  table.finish(error);
}

void read_start_table(toml::table& file, ServerSettings* settings, std::string* error) {
  TableReader table(file, "start");
  if (table.is_present()) settings->has_round_settings = true;
  StartSettings& start = settings->start;
  LoadPatience& patience = settings->load_patience;
  set_if_given(table.yes_or_no("automatic"), &settings->starts_automatically);
  set_if_given(table.whole_number("min_players", kMinMaxPlayers, kMaxMaxPlayers),
               &start.min_players);
  set_if_given(table.seconds("timer_seconds", 5, 3600), &start.timer);
  set_if_given(table.seconds("ready_seconds", 1, 60), &start.ready_timer);
  set_if_given(table.seconds("load_stall_seconds", 10, 600), &patience.stall);
  const auto limit_minutes = table.whole_number("load_limit_minutes", 1, 60);
  if (limit_minutes) patience.limit = std::chrono::minutes(*limit_minutes);
  const auto late_join =
      table.text("late_join", "\"immediate\" or \"next-round\"", [](const std::string& text) {
        return text == "immediate" || text == "next-round";
      });
  if (late_join) settings->has_late_join = *late_join == "immediate";
  table.finish(error);
}

void read_rules_table(toml::table& file, ServerSettings* settings, std::string* error) {
  TableReader table(file, "rules");
  if (table.is_present()) settings->has_round_settings = true;
  znet::DedicatedRules& rules = settings->rules;
  // The only one so far, so there is nothing to keep.
  table.text("game_type", "\"free-for-all\"",
             [](const std::string& text) { return text == "free-for-all"; });
  set_if_given(table.stock_limit("kill_limit", "1, 5, 10, 20, 40 or \"unlimited\"",
                                 mech3::kStockKillsLimits),
               &rules.kill_limit);
  set_if_given(table.stock_limit("time_limit_minutes", "5, 10, 20, 30 or \"unlimited\"",
                                 mech3::kStockTimeLimitsMinutes),
               &rules.minutes);
  set_if_given(table.yes_or_no("respawn"), &rules.has_respawn);
  table.finish(error);
}

void read_mechs_table(toml::table& file, ServerSettings* settings, std::string* error) {
  using Rules = znet::DedicatedMechRules;
  TableReader table(file, "mechs");
  if (table.is_present()) settings->has_round_settings = true;
  Rules& rules = settings->mech_rules;
  set_if_given(table.whole_number_in_steps("max_tons", Rules::kLeastTons, Rules::kMostTons,
                                           Rules::kTonsStep),
               &rules.max_tons);
  set_if_given(table.yes_or_no("custom_variants"), &rules.allows_custom);
  const auto variants = table.stock_variants("stock_variants");
  if (variants) {
    rules.stock_variants.clear();
    for (const StockVariant& variant : *variants) {
      rules.stock_variants.push_back(variant.id);
      // It would never be offered, and the operator would wonder why.
      if (error->empty() && variant.tons > rules.max_tons) {
        *error = "\"" + variant.name + "\" in [mechs] weighs " + std::to_string(variant.tons) +
                 " tons, more than max_tons";
      }
    }
  }
  table.finish(error);
}

void read_maps_table(toml::table& file, ServerSettings* settings, std::string* error) {
  TableReader table(file, "maps");
  if (table.is_present()) settings->has_round_settings = true;
  set_if_given(table.maps("rotation"), &settings->rotation.maps);
  const auto order =
      table.text("order", "\"sequential\" or \"random\"", [](const std::string& text) {
        return text == "sequential" || text == "random";
      });
  if (order) settings->rotation.is_random = *order == "random";
  set_if_given(table.yes_or_no("fit_players"), &settings->fits_maps_to_players);
  table.finish(error);
}

std::string find_unknown_table(const toml::table& file) {
  for (const auto& [key, node] : file) {
    const std::string name(key.str());
    const bool is_known = name == "server" || name == "start" || name == "rules" ||
                          name == "mechs" || name == "maps";
    if (!is_known) return at_line(node.source(), "unknown setting " + name);
  }
  return "";
}

// What no single setting can show to be wrong.
std::string find_conflict(const ServerSettings& settings) {
  if (settings.start.ready_timer > settings.start.timer) {
    return "ready_seconds in [start] must not be above timer_seconds";
  }
  if (settings.load_patience.stall > settings.load_patience.limit) {
    return "load_stall_seconds in [start] must not be above load_limit_minutes";
  }
  return "";
}

}  // namespace

bool parse_settings(std::string_view toml_text, ServerSettings* settings, std::string* error) {
  toml::parse_result parsed = toml::parse(toml_text);
  if (!parsed) {
    *error = at_line(parsed.error().source(), std::string(parsed.error().description()));
    return false;
  }
  toml::table& file = parsed.table();
  ServerSettings next = *settings;
  std::string first_error = find_unknown_table(file);
  read_server_table(file, &next, &first_error);
  read_start_table(file, &next, &first_error);
  read_rules_table(file, &next, &first_error);
  read_mechs_table(file, &next, &first_error);
  read_maps_table(file, &next, &first_error);
  if (first_error.empty()) first_error = find_conflict(next);
  if (!first_error.empty()) {
    *error = first_error;
    return false;
  }
  *settings = next;
  return true;
}

bool read_settings_file(const std::string& path, ServerSettings* settings, std::string* error) {
  std::ifstream file(std::filesystem::u8path(path), std::ios::binary);
  if (!file) {
    *error = "Cannot read the settings file: " + path;
    return false;
  }
  std::string text(kMaxFileBytes + 1, '\0');
  file.read(text.data(), static_cast<std::streamsize>(text.size()));
  text.resize(static_cast<size_t>(file.gcount()));
  if (file.bad() || text.size() > kMaxFileBytes) {
    *error = "Cannot read the settings file, or it is larger than 64 KiB: " + path;
    return false;
  }
  std::string reason;
  if (parse_settings(text, settings, &reason)) return true;
  *error = "Invalid settings file " + path + ": " + reason;
  return false;
}

bool parse_strict_uint(std::string_view text, uint32_t low, uint32_t high, uint32_t* out) {
  if (text.empty()) return false;
  if (text.size() > 1 && text[0] == '0') return false;
  for (char ch : text) {
    if (ch < '0' || ch > '9') return false;
  }

  uint32_t value = 0;
  const char* begin = text.data();
  const char* end = begin + text.size();
  const auto [ptr, ec] = std::from_chars(begin, end, value);
  if (ec != std::errc() || ptr != end) return false;
  if (value < low || value > high) return false;

  *out = value;
  return true;
}

bool is_valid_unicast_ipv4(std::string_view text) {
  uint32_t octets[4] = {};
  size_t start = 0;
  for (int i = 0; i < 4; ++i) {
    std::string_view part;
    if (i < 3) {
      const size_t dot = text.find('.', start);
      if (dot == std::string_view::npos) return false;
      part = text.substr(start, dot - start);
      start = dot + 1;
    } else {
      part = text.substr(start);
    }
    if (!parse_strict_uint(part, 0, 255, &octets[i])) return false;
  }

  const uint32_t first_octet = octets[0];
  if (first_octet == 0 || first_octet >= 224) return false;
  return true;
}

}  // namespace mw3server
