// Ours: the browser build's saves (docs/web-trial.md, Saves). The write folder
// /save is kept in the browser's storage by the page (IndexedDB, saved after
// every write: mw3-page.js, saves); here the page's export and import buttons
// reach upgrades/saves/save_archive.h. FIX (A): a page's files are lost when it
// closes unless the page keeps them.
#include <emscripten.h>

#include <cstdio>
#include <string>
#include <vector>

#include "upgrades/saves/save_archive.h"

namespace {
std::vector<uint8_t> g_export;
std::string g_said;

std::string quoted(const std::string& s) {
  std::string o = "\"";
  for (const char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    if (static_cast<unsigned char>(c) >= 0x20) o += c;
  }
  return o + "\"";
}
}  // namespace

// The saves as a ZIP: its size (then web_export_data), or -1 (web_saves_said: why).
extern "C" EMSCRIPTEN_KEEPALIVE int web_export_saves() {
  const upgrades::SaveExport x = upgrades::export_saves("/save");
  g_export = x.zip;
  g_said = x.ok ? std::to_string(x.files) + " files" : x.error;
  return x.ok ? static_cast<int>(g_export.size()) : -1;
}
extern "C" EMSCRIPTEN_KEEPALIVE const uint8_t* web_export_data() { return g_export.data(); }

// The ZIP the page wrote at /tmp/saves-import.zip put into the saves; the result as JSON.
extern "C" EMSCRIPTEN_KEEPALIVE const char* web_import_saves() {
  const upgrades::SaveImport i = upgrades::import_saves("/tmp/saves-import.zip", "/save");
  std::printf("mw3: saves import: %s\n", i.ok ? (std::to_string(i.files) + " files").c_str() : i.error.c_str());
  g_said = "{\"ok\":" + std::string(i.ok ? "true" : "false") + ",\"files\":" + std::to_string(i.files) +
           ",\"replaced\":" + std::to_string(i.replaced) + ",\"backup\":" + quoted(i.backup) +
           ",\"error\":" + quoted(i.error) + "}";
  return g_said.c_str();
}

extern "C" EMSCRIPTEN_KEEPALIVE const char* web_saves_said() { return g_said.c_str(); }
