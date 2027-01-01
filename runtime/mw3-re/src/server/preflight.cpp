#include "server/preflight.h"

#include <cstddef>
#include <filesystem>
#include <sstream>
#include <string_view>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace mw3server {
namespace {

constexpr size_t kMaxDirectoryEntries = 4096;
constexpr size_t kMaxRootPathLength = 4096;
constexpr size_t kMaxPathComponents = 256;

char ascii_to_lower(char ch) {
  if (ch >= 'A' && ch <= 'Z') {
    return static_cast<char>(ch - 'A' + 'a');
  }
  return ch;
}

bool ascii_iequals(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (ascii_to_lower(a[i]) != ascii_to_lower(b[i])) return false;
  }
  return true;
}

#if defined(_WIN32)
bool is_path_sep(char ch) { return ch == '/' || ch == '\\'; }

bool is_ascii_alpha(char ch) {
  return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
}

bool is_unsafe_root_path(std::string_view root_dir) {
  if (root_dir.size() > kMaxRootPathLength) return true;
  // Reject UNC (\\server\share, //server/share), Win32 device (\\.\), and
  // extended-length (\\?\) prefixes before touching the filesystem.
  if (root_dir.size() >= 2 && is_path_sep(root_dir[0]) && is_path_sep(root_dir[1])) {
    return true;
  }
  // Reject NT object namespace prefix (\??\ or /??/).
  if (root_dir.size() >= 4 && is_path_sep(root_dir[0]) && root_dir[1] == '?' &&
      root_dir[2] == '?' && is_path_sep(root_dir[3])) {
    return true;
  }
  // Reject any colon except a normal absolute drive prefix "X:\" or "X:/".
  // This rejects alternate data streams, drive-relative paths, and DOS devices.
  const size_t first_colon = root_dir.find(':');
  if (first_colon != std::string_view::npos) {
    if (first_colon != 1 || !is_ascii_alpha(root_dir[0]) || root_dir.size() < 3 ||
        !is_path_sep(root_dir[2])) {
      return true;
    }
    if (root_dir.find(':', 2) != std::string_view::npos) {
      return true;
    }
  }
  return false;
}

bool is_windows_reserved_device_component(const std::filesystem::path& component) {
  const std::wstring wide = component.wstring();
  size_t end = wide.size();
  while (end > 0 && (wide[end - 1] == L'.' || wide[end - 1] == L' ')) {
    --end;
  }
  if (end == 0) return false;
  const size_t dot = wide.find(L'.');
  if (dot != std::wstring::npos && dot < end) {
    end = dot;
  }
  if (end < 3 || end > 4) return false;
  char stem[5] = {};
  for (size_t i = 0; i < end; ++i) {
    if (wide[i] > 0x7F) return false;
    stem[i] = ascii_to_lower(static_cast<char>(wide[i]));
  }
  const std::string_view name(stem, end);
  if (name == "con" || name == "prn" || name == "aux" || name == "nul") {
    return true;
  }
  if (end == 4 && (name.substr(0, 3) == "com" || name.substr(0, 3) == "lpt") && name[3] >= '1' &&
      name[3] <= '9') {
    return true;
  }
  return false;
}
#else
bool is_unsafe_root_path(std::string_view root_dir) {
  if (root_dir.size() > kMaxRootPathLength) return true;
  // Reject POSIX implementation-defined leading double-slash paths.
  if (root_dir.size() >= 2 && root_dir[0] == '/' && root_dir[1] == '/') {
    return true;
  }
  return false;
}
#endif

// Rejects symlinks, junctions, mount points, and other reparse points without
// following them.
bool is_link_or_reparse(const std::filesystem::path& path, bool* missing_out, bool* error_out) {
  *missing_out = false;
  *error_out = false;
#if defined(_WIN32)
  const DWORD attrs = GetFileAttributesW(path.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES) {
    const DWORD err = GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
      *missing_out = true;
    } else {
      *error_out = true;
    }
    return false;
  }
  return (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
  struct stat st {};
  if (lstat(path.c_str(), &st) != 0) {
    if (errno == ENOENT || errno == ENOTDIR) {
      *missing_out = true;
    } else {
      *error_out = true;
    }
    return false;
  }
  return S_ISLNK(st.st_mode);
#endif
}

ReaderStatus inspect_directory_node(const std::filesystem::path& path) {
  bool missing = false;
  bool io_error = false;
  if (is_link_or_reparse(path, &missing, &io_error)) {
    return ReaderStatus::kRejectedLink;
  }
  if (missing) return ReaderStatus::kMissing;
  if (io_error) return ReaderStatus::kUnreadable;

  std::error_code ec;
  const std::filesystem::file_status st = std::filesystem::symlink_status(path, ec);
  if (ec) return ReaderStatus::kUnreadable;
  if (st.type() == std::filesystem::file_type::not_found) return ReaderStatus::kMissing;
  if (std::filesystem::is_symlink(st)) return ReaderStatus::kRejectedLink;
  if (!std::filesystem::is_directory(st)) return ReaderStatus::kRejectedSpecial;
  return ReaderStatus::kPresentUnverified;
}

// Steps through each component of `relative_components` appended to `current`,
// checking every intermediate and final directory node without following links
// or reparse points. Enforces a bounded component step count.
ReaderStatus walk_directory_components(const std::filesystem::path& relative_components,
                                       std::filesystem::path* current, size_t* steps) {
  for (const std::filesystem::path& part : relative_components) {
    if (part.empty()) continue;
    ++(*steps);
    if (*steps > kMaxPathComponents) {
      return ReaderStatus::kRejectedSpecial;
    }
    if (part == ".") {
      continue;
    }
    if (part == "..") {
      if (current->has_relative_path()) {
        *current = current->parent_path();
      }
      continue;
    }
#if defined(_WIN32)
    if (is_windows_reserved_device_component(part)) {
      return ReaderStatus::kRejectedSpecial;
    }
#endif
    *current /= part;
    const ReaderStatus status = inspect_directory_node(*current);
    if (status != ReaderStatus::kPresentUnverified) {
      return status;
    }
  }
  return ReaderStatus::kPresentUnverified;
}

// Validates that `root_dir` is a safe local path and rejects links/reparse
// points anywhere along its ancestor chain or target (including trailing-slash
// and '.'/'..' forms) before accessing any children.
ReaderStatus resolve_and_validate_root_dir(const std::string& root_dir,
                                           std::filesystem::path* resolved_out) {
  if (is_unsafe_root_path(root_dir)) {
    return ReaderStatus::kRejectedSpecial;
  }

  const std::filesystem::path raw_path = std::filesystem::u8path(root_dir);
  std::filesystem::path current;
  size_t steps = 0;

#if defined(_WIN32)
  if (raw_path.has_root_name()) {
    if (!raw_path.has_root_directory()) {
      return ReaderStatus::kRejectedSpecial;
    }
    current = raw_path.root_name();
    current += std::filesystem::path::preferred_separator;
    const ReaderStatus root_status = inspect_directory_node(current);
    if (root_status != ReaderStatus::kPresentUnverified) {
      return root_status;
    }
  } else {
    std::error_code ec;
    const std::filesystem::path cwd = std::filesystem::current_path(ec);
    if (ec || !cwd.has_root_name() || !cwd.has_root_directory()) {
      return ReaderStatus::kUnreadable;
    }
    if (is_unsafe_root_path(cwd.u8string())) {
      return ReaderStatus::kRejectedSpecial;
    }
    current = cwd.root_name();
    current += std::filesystem::path::preferred_separator;
    const ReaderStatus drive_status = inspect_directory_node(current);
    if (drive_status != ReaderStatus::kPresentUnverified) {
      return drive_status;
    }
    if (!raw_path.has_root_directory()) {
      const ReaderStatus cwd_status =
          walk_directory_components(cwd.relative_path(), &current, &steps);
      if (cwd_status != ReaderStatus::kPresentUnverified) {
        return cwd_status;
      }
    }
  }
#else
  if (raw_path.has_root_directory()) {
    current = raw_path.root_directory();
    const ReaderStatus root_status = inspect_directory_node(current);
    if (root_status != ReaderStatus::kPresentUnverified) {
      return root_status;
    }
  } else {
    std::error_code ec;
    const std::filesystem::path cwd = std::filesystem::current_path(ec);
    if (ec || !cwd.has_root_directory()) {
      return ReaderStatus::kUnreadable;
    }
    if (is_unsafe_root_path(cwd.u8string())) {
      return ReaderStatus::kRejectedSpecial;
    }
    current = cwd.root_directory();
    const ReaderStatus root_status = inspect_directory_node(current);
    if (root_status != ReaderStatus::kPresentUnverified) {
      return root_status;
    }
    const ReaderStatus cwd_status =
        walk_directory_components(cwd.relative_path(), &current, &steps);
    if (cwd_status != ReaderStatus::kPresentUnverified) {
      return cwd_status;
    }
  }
#endif

  const ReaderStatus walk_status =
      walk_directory_components(raw_path.relative_path(), &current, &steps);
  if (walk_status != ReaderStatus::kPresentUnverified) {
    return walk_status;
  }

  if (resolved_out != nullptr) {
    *resolved_out = current;
  }
  return ReaderStatus::kPresentUnverified;
}

// Verifies a regular, non-link, non-empty, readable file by rejecting links and
// non-regular special files before opening, then opening without following
// links, re-checking the opened handle/descriptor, and reading a single byte
// (which is immediately discarded).
ReaderStatus inspect_regular_file(const std::filesystem::path& path) {
#if defined(_WIN32)
  const DWORD attrs = GetFileAttributesW(path.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES) {
    const DWORD err = GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
      return ReaderStatus::kMissing;
    }
    return ReaderStatus::kUnreadable;
  }
  if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    return ReaderStatus::kRejectedLink;
  }
  if ((attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE)) != 0) {
    return ReaderStatus::kRejectedSpecial;
  }

  std::error_code ec;
  const std::filesystem::file_status st = std::filesystem::symlink_status(path, ec);
  if (ec) return ReaderStatus::kUnreadable;
  if (st.type() == std::filesystem::file_type::not_found) return ReaderStatus::kMissing;
  if (std::filesystem::is_symlink(st)) return ReaderStatus::kRejectedLink;
  if (!std::filesystem::is_regular_file(st)) return ReaderStatus::kRejectedSpecial;

  const HANDLE handle =
      CreateFileW(path.c_str(), GENERIC_READ,
                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                  FILE_FLAG_OPEN_REPARSE_POINT | FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    const DWORD err = GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
      return ReaderStatus::kMissing;
    }
    return ReaderStatus::kUnreadable;
  }

  ReaderStatus status = ReaderStatus::kPresentUnverified;
  if (GetFileType(handle) != FILE_TYPE_DISK) {
    status = ReaderStatus::kRejectedSpecial;
  } else {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info)) {
      status = ReaderStatus::kUnreadable;
    } else if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
      status = ReaderStatus::kRejectedLink;
    } else if ((info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE)) != 0) {
      status = ReaderStatus::kRejectedSpecial;
    } else if (info.nFileSizeHigh == 0 && info.nFileSizeLow == 0) {
      status = ReaderStatus::kEmpty;
    } else {
      unsigned char probe = 0;
      DWORD bytes_read = 0;
      if (!ReadFile(handle, &probe, 1, &bytes_read, nullptr)) {
        status = ReaderStatus::kUnreadable;
      } else if (bytes_read == 0) {
        status = ReaderStatus::kEmpty;
      }
      probe = 0;
    }
  }
  CloseHandle(handle);
  return status;
#else
  struct stat pre_st {};
  if (lstat(path.c_str(), &pre_st) != 0) {
    if (errno == ENOENT || errno == ENOTDIR) {
      return ReaderStatus::kMissing;
    }
    return ReaderStatus::kUnreadable;
  }
  if (S_ISLNK(pre_st.st_mode)) {
    return ReaderStatus::kRejectedLink;
  }
  if (!S_ISREG(pre_st.st_mode)) {
    return ReaderStatus::kRejectedSpecial;
  }

  const int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
  if (fd < 0) {
    if (errno == ELOOP) return ReaderStatus::kRejectedLink;
    if (errno == ENOENT) return ReaderStatus::kMissing;
    if (errno == EISDIR) return ReaderStatus::kRejectedSpecial;
    return ReaderStatus::kUnreadable;
  }

  ReaderStatus status = ReaderStatus::kPresentUnverified;
  struct stat st {};
  if (fstat(fd, &st) != 0) {
    status = ReaderStatus::kUnreadable;
  } else if (!S_ISREG(st.st_mode)) {
    status = ReaderStatus::kRejectedSpecial;
  } else if (st.st_size <= 0) {
    status = ReaderStatus::kEmpty;
  } else {
    unsigned char probe = 0;
    ssize_t bytes_read = -1;
    for (int attempt = 0; attempt < 4; ++attempt) {
      bytes_read = read(fd, &probe, 1);
      if (bytes_read >= 0 || errno != EINTR) break;
    }
    if (bytes_read < 0) {
      status = ReaderStatus::kUnreadable;
    } else if (bytes_read == 0) {
      status = ReaderStatus::kEmpty;
    }
    probe = 0;
  }
  close(fd);
  return status;
#endif
}

// Performs a bounded, non-recursive, case-insensitive lookup of one direct
// child in `parent`. Rejects ambiguous case-variant matches.
ReaderStatus find_direct_child_ci(const std::filesystem::path& parent,
                                  std::string_view target_name, bool expect_dir,
                                  std::filesystem::path* matched_out) {
  std::error_code ec;
  std::filesystem::directory_iterator it(parent, std::filesystem::directory_options::none, ec);
  if (ec) return ReaderStatus::kUnreadable;

  std::filesystem::path matched;
  size_t match_count = 0;
  size_t scanned = 0;
  const std::filesystem::directory_iterator end;
  while (it != end) {
    ++scanned;
    if (scanned > kMaxDirectoryEntries) {
      return ReaderStatus::kDirectoryLimitExceeded;
    }

    const std::string entry_name = it->path().filename().u8string();
    if (ascii_iequals(entry_name, target_name)) {
      ++match_count;
      if (match_count > 1) {
        return ReaderStatus::kAmbiguous;
      }
      matched = it->path();
    }

    it.increment(ec);
    if (ec) return ReaderStatus::kUnreadable;
  }

  if (match_count == 0) return ReaderStatus::kMissing;

  const ReaderStatus node_status =
      expect_dir ? inspect_directory_node(matched) : inspect_regular_file(matched);
  if (node_status == ReaderStatus::kPresentUnverified && matched_out != nullptr) {
    *matched_out = matched;
  }
  return node_status;
}

}  // namespace

MatchEligibilityDecision evaluate_match_eligibility(const MatchEligibilityInput& input) {
  MatchEligibilityDecision decision;
  decision.can_start = false;

  const bool valid_map = mech3::find_stock_mp_map(input.map_world_key) != nullptr;
  const bool valid_players =
      input.max_players >= mech3::kStockMinPlayers && input.max_players <= mech3::kStockMaxPlayers;
  if (!input.requirements_compatible || !valid_map || !valid_players) {
    decision.cause = MatchEligibilityCause::kIncompatibleRequirements;
    return decision;
  }

  if (!input.stock_inputs_present) {
    decision.cause = MatchEligibilityCause::kMissingInputs;
    return decision;
  }

  decision.cause = MatchEligibilityCause::kSimulationUnavailable;
  return decision;
}

ContentInspectionResult inspect_stock_content(const std::string& root_dir) {
  ContentInspectionResult result;
  for (size_t i = 0; i < mech3::kStockMpMapCount; ++i) {
    result.maps[i].id = mech3::kStockMpMaps[i].id;
    result.maps[i].world_key = mech3::kStockMpMaps[i].world_key;
    result.maps[i].status = ReaderStatus::kMissing;
  }

  if (root_dir.empty() || root_dir.find('\0') != std::string::npos) {
    result.root_valid = false;
    result.root_status = ReaderStatus::kMissing;
    result.complete = false;
    result.decision = evaluate_match_eligibility(
        MatchEligibilityInput{mech3::kStockMpMaps[0].world_key, mech3::kStockMinPlayers, true, false});
    return result;
  }

  std::filesystem::path root_path;
  result.root_status = resolve_and_validate_root_dir(root_dir, &root_path);
  result.root_valid = (result.root_status == ReaderStatus::kPresentUnverified);
  if (!result.root_valid) {
    for (StockMapInspection& map : result.maps) {
      map.status = result.root_status;
    }
    result.complete = false;
    result.decision = evaluate_match_eligibility(
        MatchEligibilityInput{mech3::kStockMpMaps[0].world_key, mech3::kStockMinPlayers, true, false});
    return result;
  }

  std::filesystem::path zbd_path;
  const ReaderStatus zbd_status = find_direct_child_ci(root_path, "zbd", true, &zbd_path);
  if (zbd_status != ReaderStatus::kPresentUnverified) {
    for (StockMapInspection& map : result.maps) {
      map.status = zbd_status;
    }
    result.complete = false;
    result.decision = evaluate_match_eligibility(
        MatchEligibilityInput{mech3::kStockMpMaps[0].world_key, mech3::kStockMinPlayers, true, false});
    return result;
  }

  constexpr std::array<const char*, 4> kFolders = {"c1", "c2", "c3", "c4"};
  std::array<ReaderStatus, 4> folder_statuses{};
  std::array<std::filesystem::path, 4> folder_paths{};
  for (size_t f = 0; f < kFolders.size(); ++f) {
    folder_statuses[f] = find_direct_child_ci(zbd_path, kFolders[f], true, &folder_paths[f]);
  }

  bool all_present = true;
  for (size_t i = 0; i < mech3::kStockMpMapCount; ++i) {
    const mech3::StockMpMap& spec = mech3::kStockMpMaps[i];
    const size_t folder_idx = static_cast<size_t>(spec.folder_index);
    if (folder_statuses[folder_idx] != ReaderStatus::kPresentUnverified) {
      result.maps[i].status = folder_statuses[folder_idx];
      all_present = false;
      continue;
    }

    const ReaderStatus file_status =
        find_direct_child_ci(folder_paths[folder_idx], spec.reader_file, false, nullptr);
    result.maps[i].status = file_status;
    if (file_status != ReaderStatus::kPresentUnverified) {
      all_present = false;
    }
  }

  result.complete = all_present;
  result.decision = evaluate_match_eligibility(MatchEligibilityInput{
      mech3::kStockMpMaps[0].world_key, mech3::kStockMinPlayers, true, all_present});
  return result;
}

bool has_common_game_files(const std::string& root_dir) {
  constexpr ReaderStatus kThere = ReaderStatus::kPresentUnverified;
  std::filesystem::path root, zbd;
  return resolve_and_validate_root_dir(root_dir, &root) == kThere &&
         find_direct_child_ci(root, "Mech3Msg.dll", false, nullptr) == kThere &&
         find_direct_child_ci(root, "zbd", true, &zbd) == kThere &&
         find_direct_child_ci(zbd, "reader.zbd", false, nullptr) == kThere;
}

bool has_map_files(const std::string& root_dir, const mech3::StockMpMap& map) {
  constexpr ReaderStatus kThere = ReaderStatus::kPresentUnverified;
  std::filesystem::path root, zbd, folder;
  if (resolve_and_validate_root_dir(root_dir, &root) != kThere) return false;
  if (find_direct_child_ci(root, "zbd", true, &zbd) != kThere) return false;
  if (find_direct_child_ci(zbd, map.folder, true, &folder) != kThere) return false;
  for (const char* file : {"gamez.zbd", "anim.zbd", "reader.zbd", map.reader_file}) {
    if (find_direct_child_ci(folder, file, false, nullptr) != kThere) return false;
  }
  return true;
}

const char* reader_status_text(ReaderStatus status) {
  switch (status) {
    case ReaderStatus::kPresentUnverified:
      return "present (unverified)";
    case ReaderStatus::kMissing:
      return "missing";
    case ReaderStatus::kAmbiguous:
      return "ambiguous";
    case ReaderStatus::kRejectedLink:
      return "rejected (link)";
    case ReaderStatus::kRejectedSpecial:
      return "rejected (special file)";
    case ReaderStatus::kEmpty:
      return "empty";
    case ReaderStatus::kUnreadable:
      return "unreadable";
    case ReaderStatus::kDirectoryLimitExceeded:
      return "directory entry limit exceeded";
  }
  return "unknown";
}

const char* eligibility_cause_text(MatchEligibilityCause cause) {
  switch (cause) {
    case MatchEligibilityCause::kIncompatibleRequirements:
      return "incompatible requirements";
    case MatchEligibilityCause::kMissingInputs:
      return "missing inputs";
    case MatchEligibilityCause::kSimulationUnavailable:
      return "simulation unavailable";
  }
  return "unknown";
}

std::string format_content_inspection_report(const ContentInspectionResult& result) {
  std::ostringstream out;
  out << "MW3 stock reader presence check (unverified)\n";
  if (!result.root_valid) {
    out << "Root: " << reader_status_text(result.root_status) << "\n";
  }
  for (const StockMapInspection& map : result.maps) {
    out << "  " << map.id << ": " << reader_status_text(map.status) << "\n";
  }
  auto write_limits = [&](const auto& limits) {
    const char* separator = "";
    for (int32_t value : limits) {
      out << separator;
      if (value == mech3::kStockUnlimitedLimit) out << "unlimited";
      else out << value;
      separator = ",";
    }
  };
  out << "Constraints: players=" << mech3::kStockMinPlayers << ".." << mech3::kStockMaxPlayers
      << "; kills=";
  write_limits(mech3::kStockKillsLimits);
  out << " (team x2); time_min=";
  write_limits(mech3::kStockTimeLimitsMinutes);
  out << "; weight_tons=" << mech3::kStockWeightMinTons << ".." << mech3::kStockWeightMaxTons
      << " step " << mech3::kStockWeightStepTons
      << "; flags=regen,mobile,stock,ammo,select (all 8 stock maps allow mobile)\n";
  out << "Presence: " << (result.complete ? "complete (unverified)" : "incomplete") << "\n";
  out << "Match start: unavailable (" << eligibility_cause_text(result.decision.cause) << ")\n";
  return out.str();
}

}  // namespace mw3server
