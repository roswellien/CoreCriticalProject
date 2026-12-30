// The saves as one ZIP and back (upgrades/saves/save_archive.h; docs/web-trial.md, Saves), in the test's folders.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "check.h"
#include "rekit/zip.h"
#include "upgrades/saves/save_archive.h"

namespace {
namespace fs = std::filesystem;

std::string tmp(const char* name) {
  const std::string d = std::string(MW3_TEST_TMP) + "/" + name;
  std::error_code ec;
  fs::remove_all(d, ec);
  fs::create_directories(d, ec);
  return d;
}
void put(const fs::path& p, const std::string& text) {
  std::error_code ec;
  fs::create_directories(p.parent_path(), ec);
  std::ofstream(p, std::ios::binary) << text;
}
std::map<std::string, std::string> snapshot(const std::string& dir) {
  std::map<std::string, std::string> m;
  std::error_code ec;
  for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
    if (it->is_regular_file()) {
      std::ifstream f(it->path(), std::ios::binary);
      m[fs::relative(it->path(), dir).generic_string()] = std::string(std::istreambuf_iterator<char>(f), {});
    }
  return m;
}
void write_bytes(const std::string& path, const std::vector<uint8_t>& b) {
  std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

// A ZIP made here: each entry stored, or (deflate) as deflate's own stored block, so the reader's method 8 path
// runs; `bad_crc` spoils one entry's CRC.
struct Entry {
  std::string name, data;
  bool deflate = false, bad_crc = false;
};
std::vector<uint8_t> make_zip(const std::vector<Entry>& entries) {
  std::vector<uint8_t> out, dir;
  auto p16 = [](std::vector<uint8_t>& o, uint32_t v) { o.push_back(v & 0xff), o.push_back((v >> 8) & 0xff); };
  auto p32 = [&](std::vector<uint8_t>& o, uint32_t v) { p16(o, v & 0xffff), p16(o, v >> 16); };
  for (const Entry& e : entries) {
    std::vector<uint8_t> body(e.data.begin(), e.data.end());
    const uint32_t crc = rekit::zip_crc(body.data(), body.size()) ^ (e.bad_crc ? 1u : 0u);
    const uint32_t usize = static_cast<uint32_t>(body.size());
    if (e.deflate) {  // BFINAL, BTYPE 00, LEN, NLEN, the bytes
      std::vector<uint8_t> d{1};
      p16(d, usize), p16(d, ~usize & 0xffff);
      d.insert(d.end(), body.begin(), body.end());
      body = d;
    }
    const uint32_t at = static_cast<uint32_t>(out.size());
    auto head = [&](std::vector<uint8_t>& o, bool central) {
      p32(o, central ? 0x02014b50 : 0x04034b50);
      if (central) p16(o, 20);
      p16(o, 20), p16(o, 0), p16(o, e.deflate ? 8 : 0), p16(o, 0), p16(o, 0x21);
      p32(o, crc), p32(o, static_cast<uint32_t>(body.size())), p32(o, usize);
      p16(o, static_cast<uint32_t>(e.name.size())), p16(o, 0);
      if (central) p16(o, 0), p16(o, 0), p16(o, 0), p32(o, 0), p32(o, at);
      o.insert(o.end(), e.name.begin(), e.name.end());
    };
    head(out, false);
    out.insert(out.end(), body.begin(), body.end());
    head(dir, true);
  }
  const uint32_t dir_at = static_cast<uint32_t>(out.size());
  out.insert(out.end(), dir.begin(), dir.end());
  p32(out, 0x06054b50), p16(out, 0), p16(out, 0);
  p16(out, static_cast<uint32_t>(entries.size())), p16(out, static_cast<uint32_t>(entries.size()));
  p32(out, static_cast<uint32_t>(dir.size())), p32(out, dir_at), p16(out, 0);
  return out;
}

}  // namespace

// A write folder out and into an empty one: the same files, less the logs and the kit's backups; the mark first.
TEST(save_archive_round_trip) {
  const std::string a = tmp("save_archive_a"), b = tmp("save_archive_b"), z = tmp("save_archive_zip") + "/saves.zip";
  put(fs::path(a) / "pilots/Bob.mw3", std::string("pilot\0bytes", 11));
  put(fs::path(a) / "pilots/games/Bob0102.mw3", "a saved game");
  put(fs::path(a) / "settings.reg", "[HKEY]\nx=1\n");
  put(fs::path(a) / "keys/default.cfg", "keys");
  put(fs::path(a) / "mw3.log", "a log");
  put(fs::path(a) / "Backups/2026-11-30 10.00.00 settings/settings.reg", "old");
  const upgrades::SaveExport x = upgrades::export_saves(a);
  std::printf("  export: %d files, %zu bytes%s\n", x.files, x.zip.size(), x.error.c_str());
  EXPECT(x.ok && x.files == 4);
  write_bytes(z, x.zip);
  rekit::Zip zip;
  EXPECT(zip.open(z) && zip.entries.size() == 5 && zip.entries[0].name == upgrades::kSavesMark);
  const upgrades::SaveImport i = upgrades::import_saves(z, b);
  std::printf("  import: %d files, %d replaced%s\n", i.files, i.replaced, i.error.c_str());
  EXPECT(i.ok && i.files == 4 && i.replaced == 0 && i.backup.empty());
  auto want = snapshot(a);
  want.erase("mw3.log");
  want.erase("Backups/2026-11-30 10.00.00 settings/settings.reg");
  EXPECT(snapshot(b) == want);
}

// Into a folder that has saves: a different file backed up before it is replaced, the same one left, nothing
// deleted; the player's own re-zip (in a folder, deflated) read the same.
TEST(save_archive_import_backs_up_what_it_replaces) {
  const std::string b = tmp("save_archive_into"), z = tmp("save_archive_zip2") + "/saves.zip";
  put(fs::path(b) / "settings.reg", "mine");
  put(fs::path(b) / "pilots/Alice.mw3", "alice");
  put(fs::path(b) / "pilots/Bob.mw3", "bob");
  write_bytes(z, make_zip({{"MW3 saves/", ""},
                           {"MW3 saves/settings.reg", "theirs", true},
                           {"MW3 saves/pilots/Bob.mw3", "bob", true},
                           {"MW3 saves/pilots/Carol.mw3", "carol"},
                           {"__MACOSX/MW3 saves/._settings.reg", "x"}}));
  const upgrades::SaveImport i = upgrades::import_saves(z, b);
  std::printf("  import: %d files, %d replaced, backup %s%s\n", i.files, i.replaced, i.backup.c_str(), i.error.c_str());
  EXPECT(i.ok && i.files == 3 && i.replaced == 1 && !i.backup.empty());
  const auto now = snapshot(b);
  EXPECT(now.at("settings.reg") == "theirs" && now.at("pilots/Alice.mw3") == "alice" && now.at("pilots/Bob.mw3") == "bob" &&
         now.at("pilots/Carol.mw3") == "carol");
  std::ifstream old(fs::path(i.backup) / "settings.reg");
  EXPECT(std::string(std::istreambuf_iterator<char>(old), {}) == "mine");
}

// Refused, the folder unchanged: names out of the folder, no saves in it, a spoiled CRC, not a ZIP.
TEST(save_archive_import_refusals) {
  const std::string b = tmp("save_archive_refuse"), dir = tmp("save_archive_zip3");
  put(fs::path(b) / "pilots/Alice.mw3", "alice");
  const auto before = snapshot(b);
  struct Case {
    const char* what;
    std::vector<uint8_t> zip;
  } cases[] = {
      {"up and out", make_zip({{"settings.reg", "x"}, {"../evil.txt", "x"}})},
      {"absolute", make_zip({{"settings.reg", "x"}, {"/tmp/evil.txt", "x"}})},
      {"a drive", make_zip({{"settings.reg", "x"}, {"C:/evil.txt", "x"}})},
      {"no saves", make_zip({{"readme.txt", "x"}, {"pictures/a.png", "x"}})},
      {"spoiled CRC", make_zip({{"settings.reg", "x"}, {"pilots/Alice.mw3", "evil", false, true}})},
      {"not a ZIP", std::vector<uint8_t>{'h', 'e', 'l', 'l', 'o'}},
  };
  for (const Case& c : cases) {
    const std::string z = dir + "/case.zip";
    write_bytes(z, c.zip);
    const upgrades::SaveImport i = upgrades::import_saves(z, b);
    std::printf("  %s: %s\n", c.what, i.ok ? "taken" : i.error.c_str());
    EXPECT(!i.ok && !i.error.empty());
    EXPECT(snapshot(b) == before);
  }
}
