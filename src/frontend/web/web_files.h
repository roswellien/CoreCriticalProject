#pragma once
// Ours: the browser build's game files, read in pieces (web_files.cpp,
// docs/web-trial.md, The file layer).
#include <cstddef>
#include <cstdint>

namespace webfe {

struct FileStats {
  int files = 0;                // game files opened
  uint64_t reads = 0;           // reads served from the cache
  uint64_t range_reads = 0;     // reads from the player's files
  uint64_t bytes_read = 0;      // bytes those brought in
  size_t cached_bytes = 0;      // the cache now
};

const FileStats& file_stats();

}  // namespace webfe
