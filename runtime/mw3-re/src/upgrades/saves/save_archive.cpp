#include "upgrades/saves/save_archive.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "rekit/backup.h"
#include "rekit/zip.h"

namespace upgrades {
namespace {
namespace fs = std::filesystem;

constexpr size_t kMaxEntries = 4096;
constexpr uint64_t kMaxBytes = 256ull * 1024 * 1024;  // a campaign's saves are a few MB

bool skipped(const std::string& rel) {
  if (rel == kSavesMark || rel == rekit::kBackupMark) return true;
  if (rel.rfind("Backups/", 0) == 0 || rel.rfind("__MACOSX/", 0) == 0) return true;
  const std::string name = rel.substr(rel.rfind('/') + 1);
  if (name == ".DS_Store" || name == "Thumbs.db") return true;
  return name.size() > 4 && name.compare(name.size() - 4, 4, ".log") == 0;
}

// A name that stays inside the folder: relative, no "..", no drive, no empty part.
bool safe_name(const std::string& rel) {
  if (rel.empty() || rel.front() == '/' || rel.find(':') != std::string::npos) return false;
  size_t at = 0;
  while (at <= rel.size()) {
    const size_t end = std::min(rel.find('/', at), rel.size());
    const std::string part = rel.substr(at, end - at);
    if (part.empty() || part == "." || part == "..") return false;
    at = end + 1;
  }
  return true;
}

void put16(std::vector<uint8_t>& o, uint32_t v) { o.push_back(v & 0xff), o.push_back((v >> 8) & 0xff); }
void put32(std::vector<uint8_t>& o, uint32_t v) { put16(o, v & 0xffff), put16(o, v >> 16); }

// MS-DOS date and time, as ZIP keeps them.
void dos_time(std::time_t t, uint16_t* date, uint16_t* time) {
  std::tm m{};
#if defined(_WIN32)
  localtime_s(&m, &t);
#else
  localtime_r(&t, &m);
#endif
  const int year = std::max(1980, m.tm_year + 1900);
  *date = static_cast<uint16_t>(((year - 1980) << 9) | ((m.tm_mon + 1) << 5) | m.tm_mday);
  *time = static_cast<uint16_t>((m.tm_hour << 11) | (m.tm_min << 5) | (m.tm_sec / 2));
}

struct Stored {
  std::string name;
  std::vector<uint8_t> bytes;
  std::time_t when;
};

std::vector<uint8_t> zip_of(const std::vector<Stored>& files) {
  std::vector<uint8_t> out, dir;
  for (const Stored& f : files) {
    const uint32_t crc = rekit::zip_crc(f.bytes.data(), f.bytes.size()), at = static_cast<uint32_t>(out.size());
    const uint32_t n = static_cast<uint32_t>(f.bytes.size());
    uint16_t date, time;
    dos_time(f.when, &date, &time);
    auto head = [&](std::vector<uint8_t>& o, bool central) {
      put32(o, central ? 0x02014b50 : 0x04034b50);
      if (central) put16(o, 20);  // made by
      put16(o, 20), put16(o, 0x0800), put16(o, 0);  // needed; UTF-8 names; stored
      put16(o, time), put16(o, date), put32(o, crc), put32(o, n), put32(o, n);
      put16(o, static_cast<uint32_t>(f.name.size())), put16(o, 0);
      if (central) put16(o, 0), put16(o, 0), put16(o, 0), put32(o, 0), put32(o, at);
      o.insert(o.end(), f.name.begin(), f.name.end());
    };
    head(out, false);
    out.insert(out.end(), f.bytes.begin(), f.bytes.end());
    head(dir, true);
  }
  const uint32_t dir_at = static_cast<uint32_t>(out.size());
  out.insert(out.end(), dir.begin(), dir.end());
  put32(out, 0x06054b50), put16(out, 0), put16(out, 0);
  put16(out, static_cast<uint32_t>(files.size())), put16(out, static_cast<uint32_t>(files.size()));
  put32(out, static_cast<uint32_t>(dir.size())), put32(out, dir_at), put16(out, 0);
  return out;
}

bool read_all(const fs::path& p, std::vector<uint8_t>* out) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return !f.bad();
}

// A pilot, a saved game or the game's settings: the archive is saves, not some other ZIP.
bool a_save(const std::string& rel) {
  auto ends = [&](const char* s) {
    const size_t n = std::char_traits<char>::length(s);
    return rel.size() >= n && rel.compare(rel.size() - n, n, s) == 0;
  };
  return rel == "settings.reg" || rel == "mw3.cfg" || (rel.rfind("pilots/", 0) == 0 && ends(".mw3"));
}

}  // namespace

SaveExport export_saves(const std::string& folder) {
  SaveExport r;
  std::vector<Stored> files;
  std::error_code ec;
  uint64_t total = 0;
  for (auto it = fs::recursive_directory_iterator(folder, ec); !ec && it != fs::recursive_directory_iterator();
       it.increment(ec)) {
    if (!it->is_regular_file(ec)) continue;
    const std::string rel = fs::relative(it->path(), folder, ec).generic_string();
    if (ec || skipped(rel)) continue;
    Stored s{rel, {}, std::time(nullptr)};
    if (!read_all(it->path(), &s.bytes)) {
      r.error = rel + " could not be read";
      return r;
    }
    const auto mtime = fs::last_write_time(it->path(), ec);
    if (!ec) {
      const auto sys = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
          mtime - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
      s.when = std::chrono::system_clock::to_time_t(sys);
    }
    total += s.bytes.size();
    files.push_back(std::move(s));
  }
  if (ec) {
    r.error = "the saves folder could not be read: " + ec.message();
    return r;
  }
  if (files.size() > kMaxEntries || total > kMaxBytes) {
    r.error = "too much in the saves folder to export (" + std::to_string(files.size()) + " files)";
    return r;
  }
  std::sort(files.begin(), files.end(), [](const Stored& a, const Stored& b) { return a.name < b.name; });
  r.files = static_cast<int>(files.size());
  const std::string mark = "MechWarrior 3 saves: " + std::to_string(r.files) + " files.\n";
  files.insert(files.begin(), Stored{kSavesMark, std::vector<uint8_t>(mark.begin(), mark.end()), std::time(nullptr)});
  r.zip = zip_of(files);
  r.ok = true;
  return r;
}

SaveImport import_saves(const std::string& zip_path, const std::string& folder) {
  SaveImport r;
  rekit::Zip zip;
  if (!zip.open(zip_path)) {
    r.error = "not a ZIP file, or a damaged one";
    return r;
  }
  if (zip.entries.size() > kMaxEntries) {
    r.error = "too many files in it (" + std::to_string(zip.entries.size()) + ")";
    return r;
  }
  // The files may sit in one folder (the player zipped the folder itself): its name taken off.
  std::string prefix;
  for (const auto& e : zip.entries) {
    std::string n = e.name;
    std::replace(n.begin(), n.end(), '\\', '/');
    const size_t at = n.rfind(std::string("/") + kSavesMark);
    if (at != std::string::npos && at + 1 + std::char_traits<char>::length(kSavesMark) == n.size()) {
      prefix = n.substr(0, at + 1);
      break;
    }
  }
  if (prefix.empty()) {
    std::string first;
    bool one = true, any = false;
    for (const auto& e : zip.entries) {
      std::string n = e.name;
      std::replace(n.begin(), n.end(), '\\', '/');
      if (n.rfind("__MACOSX/", 0) == 0) continue;
      const size_t slash = n.find('/');
      const std::string top = slash == std::string::npos ? std::string() : n.substr(0, slash + 1);
      if (!any) first = top, any = true;
      else if (top != first) one = false;
    }
    if (any && one && !first.empty() && first != "pilots/" && first != "keys/" && first != "Mods/") prefix = first;
  }
  struct Item {
    std::string rel;
    std::vector<uint8_t> bytes;
  };
  std::vector<Item> items;
  uint64_t total = 0;
  bool saves = false;
  for (const auto& e : zip.entries) {
    std::string n = e.name;
    std::replace(n.begin(), n.end(), '\\', '/');
    if (n.empty() || n.back() == '/') continue;  // a folder
    if (!prefix.empty()) {
      if (n.rfind(prefix, 0) != 0) {
        if (n.rfind("__MACOSX/", 0) == 0) continue;
        r.error = n + " is outside the saves' folder";
        return r;
      }
      n = n.substr(prefix.size());
    }
    if (!safe_name(n)) {
      r.error = "a name that would land outside the saves folder: " + e.name;
      return r;
    }
    if (skipped(n)) continue;
    total += e.usize;
    if (total > kMaxBytes) {
      r.error = "too large for saves";
      return r;
    }
    Item it{n, {}};
    std::string why;
    if (!zip.read(e, &it.bytes, &why)) {
      r.error = why.empty() ? n + " could not be read" : why;
      return r;
    }
    saves = saves || a_save(n);
    items.push_back(std::move(it));
  }
  if (!saves) {
    r.error = "no pilot, settings.reg or mw3.cfg in it: not MechWarrior 3 saves";
    return r;
  }
  // What it would replace, copied first.
  std::vector<std::string> replacing;
  for (const Item& it : items) {
    std::vector<uint8_t> now;
    const fs::path p = fs::path(folder) / it.rel;
    std::error_code ec;
    if (fs::exists(p, ec) && (!read_all(p, &now) || now != it.bytes)) replacing.push_back(p.string());
  }
  if (!replacing.empty()) {
    const rekit::Backup b = rekit::back_up(folder, replacing, "before import", 5);
    if (!b.ok) {
      r.error = "the saves it would replace could not be backed up first: " + b.error;
      return r;
    }
    r.backup = b.folder;
  }
  for (const Item& it : items) {
    const fs::path p = fs::path(folder) / it.rel, part = p.string() + ".import";
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    {
      std::ofstream f(part, std::ios::binary | std::ios::trunc);
      f.write(reinterpret_cast<const char*>(it.bytes.data()), static_cast<std::streamsize>(it.bytes.size()));
      if (!f) {
        fs::remove(part, ec);
        r.error = it.rel + " could not be written" + (r.files ? " (" + std::to_string(r.files) + " already were)" : "");
        return r;
      }
    }
    fs::rename(part, p, ec);
    if (ec) {
      fs::remove(part, ec);
      r.error = it.rel + " could not be put in place";
      return r;
    }
    ++r.files;
  }
  r.replaced = static_cast<int>(replacing.size());
  r.ok = true;
  return r;
}

}  // namespace upgrades
