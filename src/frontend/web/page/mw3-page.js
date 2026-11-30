// The web trial's page (docs/web-trial.md). The game's folder appears at /mw3
// as a tree of empty files; each file's bytes come from a source on its first
// use (Module.mw3Fetch, awaited by the game through Asyncify). The source here
// is the local test server; a player's build reads their own folder instead
// (File System Access in place, or a copy in OPFS).
"use strict";

const trial = {
  pending: new Set(),
  fetched: 0,
  bytes: 0,
  fetchMs: 0,
  misses: [],
  lines: [],
  started: performance.now(),
};

function normal(path) {
  const out = [];
  for (const part of path.split("/")) {
    if (part === "" || part === ".") continue;
    if (part === "..") out.pop(); else out.push(part);
  }
  return "/" + out.join("/");
}

function post(path, body) {
  return fetch(path, { method: "POST", body, keepalive: true }).catch(() => {});
}

function flushLines() {
  if (!trial.lines.length) return;
  const text = trial.lines.join("\n") + "\n";
  trial.lines = [];
  post("/log", text);
}
setInterval(flushLines, 500);

function say(line) {
  trial.lines.push(`${(performance.now() - trial.started).toFixed(0)} ${line}`);
}

// The source: where a game file's bytes come from.
const source = {
  async manifest() {
    const r = await fetch("/game-manifest.json");
    return r.json();
  },
  async read(rel) {
    const r = await fetch("/game/" + rel.split("/").map(encodeURIComponent).join("/"));
    if (!r.ok) throw new Error(`${rel}: ${r.status}`);
    return new Uint8Array(await r.arrayBuffer());
  },
};

var Module = {
  canvas: document.getElementById("canvas"),
  print: (t) => { say(t); },
  printErr: (t) => { say("err: " + t); },
  setStatus: (t) => { document.getElementById("status").textContent = t || "Running"; },
  preRun: [
    () => {
      Module.addRunDependency("manifest");
      source.manifest().then((list) => {
        const FS = Module.FS;
        let total = 0;
        for (const [rel, size] of list) {
          const path = "/mw3/" + rel;
          FS.mkdirTree(path.slice(0, path.lastIndexOf("/")));
          FS.writeFile(path, new Uint8Array(0));
          trial.pending.add(path);
          total += size;
        }
        FS.mkdirTree("/save");
        say(`trial: tree of ${list.length} files, ${(total / 1048576).toFixed(1)} MB, made`);
        // A game file opened before its bytes came: the hook missed a path (reported, not fatal).
        const open = FS.open;
        FS.open = function (path, flags, mode) {
          const p = typeof path === "string" ? normal(path) : "";
          if (trial.pending.has(p)) { trial.misses.push(p); say("trial: MISS " + p); }
          return open.apply(this, arguments);
        };
        Module.removeRunDependency("manifest");
      });
    },
  ],
  mw3Pending: (path) => trial.pending.has(path),
  mw3Fetch: async (path) => {
    if (!trial.pending.has(path)) return 1;
    const t = performance.now();
    const data = await source.read(path.slice(5));
    trial.pending.delete(path);  // first: writeFile's own open is not a miss
    Module.FS.writeFile(path, data);
    trial.fetched++;
    trial.bytes += data.length;
    trial.fetchMs += performance.now() - t;
    say(`trial: fetched ${path.slice(5)} ${(data.length / 1024).toFixed(0)} KB in ${(performance.now() - t).toFixed(0)} ms`);
    return 1;
  },
  mw3Report: (json) => {
    const r = JSON.parse(json);
    r.files_fetched = trial.fetched;
    r.mb_fetched = +(trial.bytes / 1048576).toFixed(1);
    r.fetch_ms = Math.round(trial.fetchMs);
    r.misses = trial.misses;
    r.page_ms = Math.round(performance.now() - trial.started);
    if (performance.memory) r.js_heap_mb = +(performance.memory.usedJSHeapSize / 1048576).toFixed(1);
    r.wasm_heap_mb = +(Module.HEAPU8.length / 1048576).toFixed(1);
    flushLines();
    post("/result", JSON.stringify(r));
  },
  onAbort: (what) => { say("abort: " + what); flushLines(); post("/result", JSON.stringify({ abort: String(what) })); },
};
window.addEventListener("error", (e) => { say("page error: " + e.message); });
