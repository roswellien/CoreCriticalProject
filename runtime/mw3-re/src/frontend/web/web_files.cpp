// Ours: the player's game files read in pieces as the game asks
// (docs/web-trial.md, The file layer). FIX (A): the browser holds no file
// open the way Windows did, and holding each file whole cost 192 MB for
// c1m1. Every fopen of a game file under /mw3 (the game's own, libc++'s
// streams and SDL's, which all come through fopen) is linked to
// __wrap_fopen (-Wl,--wrap=fopen); it returns a stream whose reads come from
// a small block cache, each miss read from the player's file by the page
// and awaited through Asyncify, as the whole-file fetch was.
#include "frontend/web/web_files.h"

#include <emscripten.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <list>
#include <string>
#include <unordered_map>
#include <vector>

extern "C" FILE* __real_fopen(const char* path, const char* mode);

namespace {

// The page's: a game file's size (-1 when it is not one), and a range of it read into wasm memory.
EM_JS(double, web_game_size, (const char* path), { return Module.mw3Size(UTF8ToString(path)); });
EM_ASYNC_JS(int, web_read_range, (const char* path, double offset, int length, void* dest), {
  return await Module.mw3ReadRange(UTF8ToString(path), offset, length, dest);
});

constexpr int64_t kBlock = 64 * 1024;          // the cache's unit, and the least a miss reads
constexpr int64_t kDirect = 256 * 1024;        // a read this long goes straight to the caller's buffer
constexpr int64_t kSpan = 1024 * 1024;         // the most one miss reads ahead
constexpr size_t kBudget = 32u * 1024 * 1024;  // the cache's bytes

webfe::FileStats g_stats;

struct Key {
  int file;
  int64_t block;
  bool operator==(const Key& o) const { return file == o.file && block == o.block; }
};
struct KeyHash {
  size_t operator()(const Key& k) const { return std::hash<int64_t>()(k.block * 4099 + k.file); }
};

// The cache: blocks by (file, block), least recently used first out.
struct Cache {
  std::list<Key> order;
  struct Entry {
    std::vector<uint8_t> bytes;
    std::list<Key>::iterator at;
  };
  std::unordered_map<Key, Entry, KeyHash> blocks;
  size_t bytes = 0;

  const std::vector<uint8_t>* find(const Key& k) {
    auto it = blocks.find(k);
    if (it == blocks.end()) return nullptr;
    order.splice(order.end(), order, it->second.at);
    return &it->second.bytes;
  }
  void put(const Key& k, const uint8_t* p, size_t n) {
    if (blocks.count(k)) return;
    while (bytes + n > kBudget && !order.empty()) {
      auto old = blocks.find(order.front());
      bytes -= old->second.bytes.size();
      blocks.erase(old);
      order.pop_front();
    }
    order.push_back(k);
    blocks.emplace(k, Entry{std::vector<uint8_t>(p, p + n), std::prev(order.end())});
    bytes += n;
  }
};
Cache g_cache;

std::unordered_map<std::string, int> g_ids;  // a game file's number in the cache's keys

struct Ranged {
  std::string path;
  int id;
  int64_t size, pos = 0;
};

bool read_span(const Ranged& f, int64_t offset, int64_t length, uint8_t* dest) {
  const int got = web_read_range(f.path.c_str(), static_cast<double>(offset), static_cast<int>(length), dest);
  ++g_stats.range_reads;
  g_stats.bytes_read += static_cast<uint64_t>(std::max(got, 0));
  return got == length;
}

// Blocks [first, last] into the cache: the missing ones read as runs, a run at most kSpan.
bool fill(const Ranged& f, int64_t first, int64_t last) {
  std::vector<uint8_t> buf;
  for (int64_t b = first; b <= last;) {
    if (g_cache.find({f.id, b})) {
      ++b;
      continue;
    }
    int64_t e = b;
    while (e + 1 <= last && (e + 1 - b + 1) * kBlock <= kSpan && !g_cache.find({f.id, e + 1})) ++e;
    const int64_t from = b * kBlock, to = std::min(f.size, (e + 1) * kBlock);
    buf.resize(static_cast<size_t>(to - from));
    if (!read_span(f, from, to - from, buf.data())) return false;
    for (int64_t k = b; k <= e; ++k) {
      const int64_t s = (k - b) * kBlock;
      g_cache.put({f.id, k}, buf.data() + s, static_cast<size_t>(std::min(kBlock, (to - from) - s)));
    }
    b = e + 1;
  }
  return true;
}

ssize_t ranged_read(void* c, char* out, size_t n) {
  Ranged& f = *static_cast<Ranged*>(c);
  if (f.pos >= f.size || n == 0) return 0;
  const int64_t want = std::min<int64_t>(static_cast<int64_t>(n), f.size - f.pos);
  if (want >= kDirect) {  // a whole image, a sound: read once, not kept
    if (!read_span(f, f.pos, want, reinterpret_cast<uint8_t*>(out))) return -1;
    f.pos += want;
    return want;
  }
  const int64_t first = f.pos / kBlock, last = (f.pos + want - 1) / kBlock;
  if (!fill(f, first, last)) return -1;
  int64_t done = 0;
  while (done < want) {
    const int64_t at = f.pos + done, block = at / kBlock, in = at - block * kBlock;
    const std::vector<uint8_t>* b = g_cache.find({f.id, block});
    if (!b) {  // let go while copying (a read longer than the budget): read it again
      if (!fill(f, block, block)) return -1;
      continue;
    }
    const int64_t take = std::min<int64_t>(want - done, static_cast<int64_t>(b->size()) - in);
    if (take <= 0) break;
    std::memcpy(out + done, b->data() + in, static_cast<size_t>(take));
    done += take;
  }
  ++g_stats.reads;
  f.pos += done;
  return done;
}

int ranged_seek(void* c, off_t* offset, int whence) {
  Ranged& f = *static_cast<Ranged*>(c);
  const int64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? f.pos : f.size;
  const int64_t to = base + *offset;
  if (to < 0) return -1;
  f.pos = to;
  *offset = to;
  return 0;
}

int ranged_close(void* c) {
  delete static_cast<Ranged*>(c);
  return 0;
}

}  // namespace

namespace webfe {

const FileStats& file_stats() {
  g_stats.cached_bytes = g_cache.bytes;
  return g_stats;
}

}  // namespace webfe

// A game file opened for reading becomes a ranged stream; anything else (the saves, a write) is fopen's own.
extern "C" FILE* __wrap_fopen(const char* path, const char* mode) {
  if (path && mode && std::strchr(mode, 'r') && !std::strchr(mode, '+')) {
    std::error_code ec;
    std::filesystem::path p(path);
    if (p.is_relative()) p = std::filesystem::current_path(ec) / p;
    const std::string n = p.lexically_normal().string();
    // The game's files; a picked disc (/src) and the install's own files, kept by the page as it goes (/install,
    // its staging beside it: docs/web-trial.md, Disc images).
    if (n.rfind("/mw3/", 0) == 0 || n.rfind("/src/", 0) == 0 || n.rfind("/install", 0) == 0) {
      const double size = web_game_size(n.c_str());
      if (size >= 0) {
        auto [it, added] = g_ids.emplace(n, static_cast<int>(g_ids.size()));
        if (added) ++g_stats.files;
        cookie_io_functions_t io = {ranged_read, nullptr, ranged_seek, ranged_close};
        auto* f = new Ranged{n, it->second, static_cast<int64_t>(size)};
        if (FILE* s = fopencookie(f, mode, io)) return s;
        delete f;
        return nullptr;
      }
    }
  }
  return __real_fopen(path, mode);
}
