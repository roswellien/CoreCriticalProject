#include "mech3/dedicated_return_file.h"

#include <charconv>
#include <cstdio>
#include <filesystem>
#include <fstream>

#include "gamez/zutil/zutl_path.h"

namespace mech3 {

namespace {
// Two lines: the server's address, then the key in hexadecimal.
struct StoredKey {
  std::string server_address;
  znet::DedicatedReturnKey key = {};
};

std::filesystem::path key_path() {
  return std::filesystem::u8path(zutl::write_path("dedicated-return-key.txt"));
}

std::string to_hex(const znet::DedicatedReturnKey& key) {
  std::string text;
  for (const uint8_t byte : key) {
    char digits[3] = {};
    std::snprintf(digits, sizeof(digits), "%02x", static_cast<unsigned>(byte));
    text += digits;
  }
  return text;
}

bool parse_hex(const std::string& text, znet::DedicatedReturnKey* out) {
  if (text.size() != out->size() * 2) return false;
  for (size_t i = 0; i < out->size(); ++i) {
    const char* begin = text.data() + i * 2;
    const auto [end, error] = std::from_chars(begin, begin + 2, (*out)[i], 16);
    if (error != std::errc() || end != begin + 2) return false;
  }
  return true;
}

// Empty when there is no file, or not a whole one.
StoredKey read_stored_key() {
  std::ifstream file(key_path());
  StoredKey stored;
  std::string key_text;
  const bool has_both_lines = std::getline(file, stored.server_address) &&
                              std::getline(file, key_text);
  if (!has_both_lines || !parse_hex(key_text, &stored.key)) return {};
  return stored;
}
}  // namespace

void save_dedicated_return_key(const std::string& server_address,
                               const znet::DedicatedReturnKey& key) {
  if (server_address.empty()) return;
  std::ofstream file(key_path(), std::ios::trunc);
  file << server_address << '\n' << to_hex(key) << '\n';
  file.close();
  if (!file) {
    std::printf("mw3: dedicated round: the return key could not be saved\n");
    std::fflush(stdout);
  }
}

znet::DedicatedReturnKey load_dedicated_return_key(const std::string& server_address) {
  const StoredKey stored = read_stored_key();
  const bool is_for_server = !server_address.empty() && stored.server_address == server_address;
  return is_for_server ? stored.key : znet::DedicatedReturnKey{};
}

void delete_dedicated_return_key(const std::string& server_address,
                                 const znet::DedicatedReturnKey& key) {
  const StoredKey stored = read_stored_key();
  const bool is_this_key = !server_address.empty() && stored.server_address == server_address &&
                           stored.key == key;
  if (!is_this_key) return;
  std::error_code ignored;
  std::filesystem::remove(key_path(), ignored);
}

}  // namespace mech3
