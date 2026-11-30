// The web trial's page (docs/web-trial.md). The game's folder appears at /mw3
// as a tree of empty files that report their real sizes; the game reads them
// in pieces (web_files.cpp: Module.mw3ReadRange, awaited through Asyncify).
// The source here is the local test server; a player's build reads their own
// folder instead (File System Access in place, or a copy in OPFS).
"use strict";

const trial = {
  sizes: new Map(),  // a game file's path under /mw3 to its size
  ranges: 0,
  bytes: 0,
  readMs: 0,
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

// A placeholder that reports the game file's size (fstat, std::filesystem) while holding no bytes.
function sized(node, size) {
  const ops = node.node_ops;
  node.node_ops = Object.assign({}, ops, {
    getattr(n) {
      const a = ops.getattr(n);
      a.size = size;
      return a;
    },
  });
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
  // Bytes [offset, offset + length) of a game file (an HTTP range from the test server).
  async readRange(rel, offset, length) {
    const r = await fetch("/game/" + rel.split("/").map(encodeURIComponent).join("/"),
                          { headers: { Range: `bytes=${offset}-${offset + length - 1}` } });
    if (r.status !== 206 && r.status !== 200) throw new Error(`${rel}: ${r.status}`);
    const data = new Uint8Array(await r.arrayBuffer());
    return r.status === 206 ? data : data.subarray(offset, offset + length);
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
          sized(FS.lookupPath(path).node, size);
          trial.sizes.set(path, size);
          total += size;
        }
        FS.mkdirTree("/save");
        say(`trial: tree of ${list.length} files, ${(total / 1048576).toFixed(1)} MB, made`);
        // A game file opened past fopen (its bytes never come): reported, not fatal.
        const open = FS.open;
        FS.open = function (path, flags, mode) {
          const p = typeof path === "string" ? normal(path) : "";
          if (trial.sizes.has(p)) { trial.misses.push(p); say("trial: MISS " + p); }
          return open.apply(this, arguments);
        };
        Module.removeRunDependency("manifest");
      });
    },
  ],
  mw3Size: (path) => (trial.sizes.has(path) ? trial.sizes.get(path) : -1),
  mw3ReadRange: async (path, offset, length, dest) => {
    const t = performance.now();
    try {
      const data = await source.readRange(path.slice(5), offset, length);
      Module.HEAPU8.set(data, dest);  // after the await: memory may have grown meanwhile
      trial.ranges++;
      trial.bytes += data.length;
      trial.readMs += performance.now() - t;
      return data.length;
    } catch (e) {
      say(`trial: read ${path} ${offset}+${length}: ${e.message}`);
      return -1;
    }
  },
  mw3Report: (json) => {
    const r = JSON.parse(json);
    r.range_reads = trial.ranges;
    r.mb_read = +(trial.bytes / 1048576).toFixed(1);
    r.read_ms = Math.round(trial.readMs);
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
