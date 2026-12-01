// The web trial's page (docs/web-trial.md). The game's folder appears at /mw3
// as a tree of empty files that report their real sizes; the game reads them
// in pieces (web_files.cpp: Module.mw3ReadRange, awaited through Asyncify).
// The source here is the local test server; a player's build reads their own
// folder instead (File System Access in place, or a copy in OPFS).
"use strict";

const params = new URLSearchParams(location.search);

// The build stamp (docs/web-trial.md, Publishing): the publishing step writes the commit into index.html's ?v= on
// every script and font, and into this file; the game's script and wasm are asked for with it too. A host caches
// each file apart (GitHub Pages: ten minutes), so a page from before a publish could meet a script from after it:
// that shows as this file's stamp differing from the one it was asked for with, and the page reloads once.
const kBuildSelf = "__BUILD__";
const kBuild = (() => {
  try { return new URL(document.currentScript.src).searchParams.get("v") || ""; } catch (e) { return ""; }
})();
const kStamp = kBuild ? "?v=" + encodeURIComponent(kBuild) : "";
const stale = (() => {
  if (!kBuild || kBuild === kBuildSelf) return false;
  try {
    if (sessionStorage.getItem("mw3.reloadedFor") === kBuildSelf) return false;  // once only
    sessionStorage.setItem("mw3.reloadedFor", kBuildSelf);
  } catch (e) { return false; }
  return true;
})();

// What the page needs from the browser (docs/web-trial.md, The page), checked before the game is loaded: anything
// missing is said in plain words, never a page left at "Loading". JSPI is not among them (without it the Asyncify
// build loads).
function missingFeature() {
  if (!window.isSecureContext) {
    const url = "https://" + location.host + location.pathname + location.search + location.hash;
    return { title: "This page needs a secure connection",
             say: "The browser lets a page read your game folder and keep your saves only over a secure connection. Open ",
             link: url, after: " instead." };
  }
  const current = " Use a current Chrome, Edge, Firefox or Safari.";
  if (typeof WebAssembly !== "object" || typeof WebAssembly.instantiate !== "function") {
    return { title: "This browser can't run the game", say: "It has no WebAssembly, which the game is built as." + current };
  }
  let gl = null;
  try { gl = document.createElement("canvas").getContext("webgl2"); } catch (e) { gl = null; }
  if (!gl) {
    return { title: "This browser can't draw the game",
             say: "WebGL 2 is off or missing. Turn on hardware acceleration in the browser's settings, or use a current " +
                  "Chrome, Edge, Firefox or Safari." };
  }
  const lose = gl.getExtension("WEBGL_lose_context");
  if (lose) lose.loseContext();
  const inPlace = typeof window.showDirectoryPicker === "function";
  const copy = !!(navigator.storage && typeof navigator.storage.getDirectory === "function") &&
               "webkitdirectory" in HTMLInputElement.prototype;
  if (!inPlace && !copy) {
    return { title: "This browser can't reach your game files", say: "It can't read a folder from your computer." + current };
  }
  return null;
}

// The page's own parts: the bar (what it is doing, its buttons), the box for a problem, full screen.
const page = {
  running: false, near: false, timer: 0,
  $: (id) => document.getElementById(id),
  status(text, bad) {
    const s = this.$("status");
    s.textContent = text;
    s.classList.toggle("bad", !!bad);
  },
  // A problem that stops the game, in the box over the page; the bar's buttons stay for the saves.
  problem(title, say, link, after) {
    const box = this.$("problem"), words = this.$("problem-say");
    this.$("problem-title").textContent = title;
    words.textContent = say || "";
    if (link) {
      const a = document.createElement("a");
      a.href = a.textContent = link;
      words.append(a, after || "");
    }
    box.hidden = false;
    this.status(title, true);
    this.running = false;
    this.bar();
  },
  // A note that does not stop the game (a mission that will not load), under the bar's status.
  note(text) {
    const n = this.$("saves-note");
    n.textContent = (n.dataset.notes = (n.dataset.notes ? n.dataset.notes + " " : "") + "Note: " + text) +
                    (n.dataset.saves ? " " + n.dataset.saves : "");
  },
  // The bar shows while there is no game yet and while the pointer is near the top; never under the pointer lock.
  bar() {
    const show = !document.pointerLockElement && (!this.running || this.near);
    this.$("bar").classList.toggle("away", !show);
  },
  full() {
    const d = document.documentElement;
    if (document.fullscreenElement || document.webkitFullscreenElement) {
      (document.exitFullscreen || document.webkitExitFullscreen).call(document);
    } else {
      const go = d.requestFullscreen || d.webkitRequestFullscreen;
      if (go) Promise.resolve(go.call(d, { navigationUI: "hide" })).catch(() => {});
    }
  },
};
if (params.get("replay")) document.body.classList.add("replay");
addEventListener("pointermove", (e) => {
  const near = e.clientY < 72 || page.$("bar").contains(e.target);
  if (near) {
    clearTimeout(page.timer);
    if (!page.near) { page.near = true; page.bar(); }
  } else if (page.near && !page.timer) {
    page.timer = setTimeout(() => { page.timer = 0; page.near = false; page.bar(); }, 1500);
  }
});
document.addEventListener("pointerlockchange", () => page.bar());
// Alt+Enter, as natively (sdl_platform.cpp): full screen and back. The game's pump drops the key as natively.
addEventListener("keydown", (e) => {
  if (e.altKey && e.key === "Enter" && !e.repeat) page.full();
}, true);
for (const ev of ["fullscreenchange", "webkitfullscreenchange"]) {
  document.addEventListener(ev, () => {
    page.$("full-screen").textContent = document.fullscreenElement || document.webkitFullscreenElement ? "Leave full screen" : "Full screen";
  });
}
addEventListener("DOMContentLoaded", () => {
  page.$("full-screen").onclick = () => page.full();
  // A bar button clicked gives the keys back to the game (a focused button would take Enter and Space).
  page.$("bar").addEventListener("click", (e) => {
    if (e.target.closest("button")) setTimeout(() => { e.target.closest("button").blur(); page.$("canvas").focus(); }, 0);
  });
});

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

// The sound check's tap (docs/web-trial.md, Sound): SDL plays through a ScriptProcessor; each buffer it
// fills is kept as it goes to Web Audio, while the tap is on. Checked by its samples, never by ear.
const tap = { on: false, rate: 0, left: [], right: [], buffers: 0, calls: 0, callsBefore: -1, state: "" };
(() => {
  const AC = window.AudioContext || window.webkitAudioContext;
  if (!AC || typeof ScriptProcessorNode === "undefined") return;
  const handler = Object.getOwnPropertyDescriptor(ScriptProcessorNode.prototype, "onaudioprocess");
  const make = AC.prototype.createScriptProcessor;
  AC.prototype.createScriptProcessor = function (...args) {
    const node = make.apply(this, args);
    const ctx = this;
    Object.defineProperty(node, "onaudioprocess", {
      get() { return handler.get.call(node); },
      set(fn) {
        handler.set.call(node, fn && ((e) => {
          fn(e);
          tap.calls++;
          if (!tap.on) return;
          const b = e.outputBuffer;
          tap.rate = ctx.sampleRate;
          tap.left.push(new Float32Array(b.getChannelData(0)));
          tap.right.push(new Float32Array(b.getChannelData(b.numberOfChannels > 1 ? 1 : 0)));
          tap.buffers++;
        }));
      },
    });
    return node;
  };
})();

// The music player (web_music.cpp): a track file read whole, decoded by the browser, played through Web
// Audio on SDL's context. Pause keeps the place; a stopped or replaced track does not report an end.
const music = {
  ctx: null, gainNode: null, node: null, buffer: null, gen: 0, at: 0, startedAt: 0, paused: false, level: 1,
  tapNode: null, left: [], right: [],
  context() {
    if (!this.ctx) {
      this.ctx = (Module.SDL3 && Module.SDL3.audioContext) || new (window.AudioContext || window.webkitAudioContext)();
      if (this.ctx.state === "suspended") {  // a context of its own (SDL's not made yet): it starts on the first click
        const go = () => { this.ctx.resume(); };
        for (const ev of ["pointerdown", "keydown", "touchend"]) document.addEventListener(ev, go, { once: true, capture: true });
      }
      this.gainNode = this.ctx.createGain();
      this.gainNode.gain.value = this.level;
      this.gainNode.connect(this.ctx.destination);
    }
    return this.ctx;
  },
  async bytes(path) {
    if (trial.sizes.has(path)) return source.readRange(path.slice(5), 0, trial.sizes.get(path));
    return Module.FS.readFile(path);  // one in the write folder
  },
  play(path) {
    if (!trial.sizes.has(path) && !Module.FS.analyzePath(path).exists) return false;
    this.stop();
    const gen = ++this.gen;
    const ctx = this.context();
    this.bytes(path)
      .then((b) => ctx.decodeAudioData(b.slice().buffer))
      .then((buf) => {
        if (gen !== this.gen) return;
        this.buffer = buf;
        this.at = 0;
        if (!this.paused) this.start();
      })
      .catch((e) => { say(`trial: music ${path}: ${e.message || e}`); });
    return true;
  },
  start() {
    const ctx = this.ctx, gen = this.gen;
    this.node = ctx.createBufferSource();
    this.node.buffer = this.buffer;
    this.node.connect(this.gainNode);
    this.node.onended = () => {
      if (gen !== this.gen || this.paused || !this.node) return;
      this.node = null;
      this.buffer = null;
      Module._web_music_ended();
    };
    this.startedAt = ctx.currentTime - this.at;
    this.node.start(0, this.at);
  },
  halt() {
    if (!this.node) return;
    this.node.onended = null;
    this.node.stop();
    this.node.disconnect();
    this.node = null;
  },
  stop() {
    this.gen++;
    this.halt();
    this.buffer = null;
    this.paused = false;
  },
  pause(on) {
    if (on && !this.paused) {
      if (this.node) this.at = this.ctx.currentTime - this.startedAt;
      this.halt();
      this.paused = true;
    } else if (!on && this.paused) {
      this.paused = false;
      if (this.buffer) this.start();
    }
  },
  gain(g) {
    this.level = g;
    if (this.gainNode) this.gainNode.gain.value = g;
  },
  // The test's tap: the music's output after its gain, kept while the tap is on.
  tapOn() {
    const ctx = this.context();
    if (this.tapNode) return;
    this.tapNode = ctx.createScriptProcessor(2048, 2, 2);
    this.tapNode.onaudioprocess = (e) => {
      const b = e.inputBuffer;
      this.left.push(new Float32Array(b.getChannelData(0)));
      this.right.push(new Float32Array(b.getChannelData(b.numberOfChannels > 1 ? 1 : 0)));
    };
    const mute = ctx.createGain();
    mute.gain.value = 0;  // it runs only when connected on; nothing more reaches the output
    this.gainNode.connect(this.tapNode);
    this.tapNode.connect(mute);
    mute.connect(ctx.destination);
  },
};

// Samples as a stereo float WAV.
function floatWav(left, right, rate) {
  const n = left.reduce((a, c) => a + c.length, 0);
  const out = new DataView(new ArrayBuffer(44 + n * 8));
  const text = (at, s) => { for (let i = 0; i < s.length; i++) out.setUint8(at + i, s.charCodeAt(i)); };
  text(0, "RIFF"); out.setUint32(4, 36 + n * 8, true); text(8, "WAVEfmt "); out.setUint32(16, 16, true);
  out.setUint16(20, 3, true); out.setUint16(22, 2, true); out.setUint32(24, rate, true);
  out.setUint32(28, rate * 8, true); out.setUint16(32, 8, true); out.setUint16(34, 32, true);
  text(36, "data"); out.setUint32(40, n * 8, true);
  let at = 44;
  left.forEach((l, k) => {
    const r = right[k];
    for (let i = 0; i < l.length; i++, at += 8) { out.setFloat32(at, l[i], true); out.setFloat32(at + 4, r[i], true); }
  });
  return out.buffer;
}

function post(path, body) {
  return fetch(path, { method: "POST", body, keepalive: true }).catch(() => {});
}

function flushLines() {
  if (!trial.lines.length) return;
  const text = trial.lines.join("\n") + "\n";
  trial.lines = [];
  post("log", text);
}
setInterval(flushLines, 500);

function say(line) {
  trial.lines.push(`${(performance.now() - trial.started).toFixed(0)} ${line}`);
}

// The source: where a game file's bytes come from (game-folder.js: the player's folder, its copy, or the
// test server), set once the player has given it.
let source = null;

// ?pads=xbox,ds4 (the input test only): made-up gamepads as Chrome describes real ones, in place of the
// browser's, for web_main's ?padcheck=. Module.mw3PadPress(i) moves pad i as the native gamepad test does.
const fakePads = (() => {
  const want = new URLSearchParams(location.search).get("pads");
  if (!want) return null;
  const kinds = {
    xbox: { id: "Xbox 360 Controller (XInput STANDARD GAMEPAD)", mapping: "standard", axes: 4, buttons: 17 },
    ds4: { id: "DUALSHOCK 4 Wireless Controller (STANDARD GAMEPAD Vendor: 054c Product: 09cc)", mapping: "standard", axes: 4, buttons: 18 },
  };
  const pads = want.split(",").map((k, index) => {
    const d = kinds[k];
    return {
      id: d.id, index, connected: true, mapping: d.mapping, timestamp: 1,
      axes: new Array(d.axes).fill(0),
      buttons: Array.from({ length: d.buttons }, () => ({ pressed: false, touched: false, value: 0 })),
    };
  });
  Object.defineProperty(navigator, "getGamepads", { configurable: true, value: () => pads });
  return pads;
})();
// FIX (A): Chrome calls an Xbox pad "... (XInput STANDARD GAMEPAD)". SDL then takes it for a native XInput pad
// and starts its axes 2 and 5 at a released trigger's value; in the browser's standard layout axis 2 is the right
// stick across, so it read full left until moved. SDL is shown the id without the word; its browser default
// mapping reads the standard layout either way.
if (navigator.getGamepads) {
  const realPads = navigator.getGamepads.bind(navigator);
  const shown = new WeakMap();
  const show = (p) => {
    if (!p || !/xinput/i.test(p.id)) return p;
    if (!shown.has(p)) {
      const id = p.id.replace(/xinput\s*/i, "");
      shown.set(p, new Proxy(p, { get: (t, k) => (k === "id" ? id : typeof t[k] === "function" ? t[k].bind(t) : t[k]) }));
    }
    return shown.get(p);
  };
  Object.defineProperty(navigator, "getGamepads", { configurable: true, value: () => Array.from(realPads(), show) });
}

function padPress(i) {
  const p = fakePads[i];
  const press = (b, v = 1) => { p.buttons[b] = { pressed: v > 0.5, touched: v > 0, value: v }; };
  press(7);             // the right trigger, full
  p.axes[0] = 1;        // the left stick right
  p.axes[3] = -1;       // the right stick up
  press(0);             // A
  press(9);             // Start
  press(13); press(14); // the d-pad down and left
  p.timestamp++;
}

// The saves (docs/web-trial.md, Saves): /save kept in the browser's storage (IndexedDB through Emscripten's
// IDBFS), read back before the game starts and saved shortly after every change to it, whatever made the change
// (the game's fopen, C++ streams, std::filesystem), and when the page is hidden or closed.
const saves = {
  kept: false, syncs: 0, pending: false, busy: false, error: "", persisted: null,
  load(done) {
    const FS = Module.FS;
    FS.mkdirTree("/save");
    try {
      FS.mount(Module.IDBFS || IDBFS, {}, "/save");
    } catch (e) {
      this.error = "no browser storage: " + e;
      savesNote();
      done();
      return;
    }
    FS.syncfs(true, (err) => {
      if (err) this.error = "the saves could not be read: " + err;
      else this.kept = true;
      this.watch();
      savesNote();
      done();
    });
    if (navigator.storage && navigator.storage.persist) {
      // The browser's answer may come after the saves are read: said again then.
      navigator.storage.persist().then((p) => { this.persisted = p; if (this.kept) savesNote(); }, () => {});
    }
  },
  // Every change under /save marks the saves to be stored.
  watch() {
    const FS = Module.FS;
    const under = (p) => typeof p === "string" && (normal(p) === "/save" || normal(p).startsWith("/save/"));
    const wrap = (name, test) => {
      const f = FS[name];
      FS[name] = function () {
        const r = f.apply(this, arguments);
        if (test.apply(null, arguments)) saves.changed();
        return r;
      };
    };
    wrap("close", (s) => s && s.path && under(s.path) && (s.flags & 3) !== 0);  // opened to write
    for (const n of ["rename", "unlink", "rmdir", "mkdir", "truncate", "symlink"]) wrap(n, (a, b) => under(a) || under(b));
  },
  changed() {
    this.pending = true;
    clearTimeout(this.timer);
    this.timer = setTimeout(() => this.store(), 250);
  },
  store() {
    if (!this.kept || !this.pending) return;
    if (this.busy) { this.again = true; return; }
    this.busy = true;
    this.pending = false;
    Module.FS.syncfs(false, (err) => {
      this.busy = false;
      if (err) { this.error = "the saves could not be stored: " + err; this.pending = true; }
      else this.syncs++;
      if (this.again) { this.again = false; this.pending = true; this.store(); }
    });
  },
  // The page's buttons: a ZIP of the saves to keep, and one put back (the game restarts to read it).
  exportZip() {
    const n = Module._web_export_saves();
    const said = Module.UTF8ToString(Module._web_saves_said());
    if (n < 0) throw new Error(said);
    const at = Module._web_export_data();
    return Module.HEAPU8.slice(at, at + n);
  },
  importZip(bytes) {
    const path = "/tmp/saves-import.zip";
    Module.FS.mkdirTree("/tmp");
    Module.FS.writeFile(path, bytes);
    const r = JSON.parse(Module.UTF8ToString(Module._web_import_saves()));  // web_saves.cpp reads this path
    Module.FS.unlink(path);
    return r;
  },
  // Resolved once what is there now is stored.
  flushed() {
    return new Promise((ok) => {
      const check = () => (this.pending || this.busy ? setTimeout(check, 50) : ok());
      this.store();
      check();
    });
  },
};
for (const ev of ["pagehide", "visibilitychange"]) {
  addEventListener(ev, () => { if (ev === "pagehide" || document.visibilityState === "hidden") saves.store(); });
}

function wireSaveButtons() {
  const out = document.getElementById("export-saves"), into = document.getElementById("import-saves");
  const pick = document.getElementById("import-file"), note = document.getElementById("saves-note");
  if (!out || !into || !pick || lacking) return;
  out.onclick = () => {
    try {
      const zip = saves.exportZip();
      const a = document.createElement("a");
      a.href = URL.createObjectURL(new Blob([zip], { type: "application/zip" }));
      a.download = `mw3-saves-${new Date().toISOString().slice(0, 10)}.zip`;
      a.click();
      setTimeout(() => URL.revokeObjectURL(a.href), 10000);
    } catch (e) {
      note.textContent = "Export failed: " + e.message;
    }
  };
  into.onclick = () => pick.click();
  pick.onchange = async () => {
    const f = pick.files[0];
    pick.value = "";
    if (!f) return;
    const r = saves.importZip(new Uint8Array(await f.arrayBuffer()));
    if (!r.ok) { note.textContent = "Import refused: " + r.error + ". Nothing was changed."; return; }
    note.textContent = `Imported ${r.files} files` + (r.replaced ? `; the ${r.replaced} replaced were backed up first` : "") +
      ". The game restarts to read them.";
    await saves.flushed();
    setTimeout(() => location.reload(), 1500);
  };
}
// Said once the saves have been read (saves.load), never before: until then nothing is known of them.
function savesNote() {
  const note = document.getElementById("saves-note");
  note.dataset.saves = saves.kept
    ? "Saves are kept in this browser." + (saves.persisted === false ? " The browser may clear them when short of space: export a copy." : "")
    : "Saves will not last: " + (saves.error || "this browser does not keep them") + ". Export a copy before you leave.";
  note.textContent = (note.dataset.notes ? note.dataset.notes + " " : "") + note.dataset.saves;
}
addEventListener("DOMContentLoaded", wireSaveButtons);

var Module = {
  canvas: document.getElementById("canvas"),
  locateFile: (path, prefix) => prefix + path + kStamp,  // the wasm with this build's stamp
  print: (t) => { say(t); },
  printErr: (t) => { say("err: " + t); },
  setStatus: (t) => {
    if (!page.$("problem").hidden) return;  // the problem's words stay
    page.status(t || "Running");
    page.running = !t;
    page.bar();
  },
  mw3Problem: (text, fatal) => {
    if (fatal) page.problem("The game can't start", text);
    else page.note(text);
  },
  preRun: [
    () => {
      Module.addRunDependency("saves");
      saves.load(() => Module.removeRunDependency("saves"));
    },
    () => {
      Module.addRunDependency("manifest");
      gameFolder.choose().then((s) => {
        source = s;
        say(`trial: game files from ${s.route} (${s.name})`);
        return s.manifest();
      }).then((list) => {
        const FS = Module.FS;
        let total = 0;
        for (const [rel, size] of list) {
          const path = source.mount + rel;
          FS.mkdirTree(path.slice(0, path.lastIndexOf("/")));
          FS.writeFile(path, new Uint8Array(0));
          sized(FS.lookupPath(path).node, size);
          trial.sizes.set(path, size);
          total += size;
        }
        say(`trial: tree of ${list.length} files, ${(total / 1048576).toFixed(1)} MB, made`);
        // A game file opened past fopen (its bytes never come): reported, not fatal.
        const open = FS.open;
        FS.open = function (path, flags, mode) {
          const p = typeof path === "string" ? normal(path) : "";
          if (trial.sizes.has(p)) { trial.misses.push(p); say("trial: MISS " + p); }
          return open.apply(this, arguments);
        };
        Module.removeRunDependency("manifest");
      }).catch((e) => {
        say("trial: the game files could not be read: " + (e.message || e));
        page.problem("The game files could not be read", String(e.message || e));
        flushLines();
        post("result", JSON.stringify({ abort: "game files: " + (e.message || e) }));
      });
    },
  ],
  mw3Size: (path) => (trial.sizes.has(path) ? trial.sizes.get(path) : gameFolder.backedSize(path)),
  mw3ReadRange: async (path, offset, length, dest) => {
    const t = performance.now();
    try {
      const data = trial.sizes.has(path) ? await source.readRange(path.slice(source.mount.length), offset, length)
                                         : await gameFolder.readBacked(path, offset, length);  // an install's own file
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
  mw3Music: music,
  mw3Saves: saves,
  mw3InstallProgress: (stage, fraction, message) => gameFolder.installProgress(stage, fraction, message),
  mw3InstallFinish: (ok, json) => gameFolder.finishInstall(ok, json),
  mw3PadPress: padPress,
  mw3InputStatus: () => JSON.parse(Module.UTF8ToString(Module._web_input_status())),
  mw3AudioCalls: () => tap.calls,
  mw3Tap: (on) => {
    if (on && tap.callsBefore < 0) {
      tap.callsBefore = tap.calls;
      tap.state = Module.SDL3 && Module.SDL3.audioContext ? Module.SDL3.audioContext.state : "none";
    }
    tap.on = on;
  },
  mw3TapSave: async (name) => {
    await fetch("file/" + name, { method: "POST", body: floatWav(tap.left, tap.right, tap.rate) });
    return tap.buffers;
  },
  mw3MusicTapSave: async (name) => {
    await fetch("file/" + name, { method: "POST", body: floatWav(music.left, music.right, music.ctx.sampleRate) });
    return music.left.length;
  },
  mw3Report: (json) => {
    const r = JSON.parse(json);
    r.range_reads = trial.ranges;
    r.mb_read = +(trial.bytes / 1048576).toFixed(1);
    r.read_ms = Math.round(trial.readMs);
    r.misses = trial.misses;
    r.source = source ? source.route : null;
    r.async = Module.mw3Async;
    r.page_ms = Math.round(performance.now() - trial.started);
    if (performance.memory) r.js_heap_mb = +(performance.memory.usedJSHeapSize / 1048576).toFixed(1);
    r.wasm_heap_mb = +(Module.HEAPU8.length / 1048576).toFixed(1);
    if (tap.buffers) {
      r.tap_buffers = tap.buffers;
      r.tap_rate = tap.rate;
      r.tap_calls_before = tap.callsBefore;  // Web Audio's calls before the sound: 0, the device starting with it
      r.tap_context = tap.state;
    }
    flushLines();
    post("result", JSON.stringify(r));
  },
  onAbort: (what) => {
    say("abort: " + what);
    flushLines();
    post("result", JSON.stringify({ abort: String(what) }));
    page.problem("The game stopped", "Reload the page to start it again. Your saves are kept. (" + String(what) + ")");
  },
};
window.addEventListener("error", (e) => { say("page error: " + e.message); });

// The build: JSPI where the browser has it (smaller, faster), else Asyncify (docs/web-trial.md, How the loop
// runs). ?async=jspi|asyncify, or the test server's choice (window.mw3Async), picks one.
const lacking = missingFeature();
if (stale) {
  say(`trial: this script is build ${kBuildSelf}, the page asked for ${kBuild}: reloading once`);
  location.reload();
} else if (lacking) {
  say("trial: not started: " + lacking.title);
  page.problem(lacking.title, lacking.say, lacking.link, lacking.after);
  for (const id of ["export-saves", "import-saves", "remove-game"]) page.$(id).disabled = true;  // no game, no saves here
  flushLines();
  post("result", JSON.stringify({ missing: lacking.title }));
} else {
  const build = (() => {
    const want = window.mw3Async || params.get("async");
    if (want === "jspi" || want === "asyncify") return want;
    return typeof WebAssembly.Suspending === "function" ? "jspi" : "asyncify";
  })();
  Module.mw3Async = build;
  say("trial: the " + build + " build");
  gameFolder.begin();  // the start box at once, while the game loads behind it
  const s = document.createElement("script");
  s.src = (build === "jspi" ? "mw3-jspi.js" : "mw3.js") + kStamp;
  s.onerror = () => page.problem("The game could not be loaded", "Its files did not arrive. Check the connection and reload the page.");
  document.body.appendChild(s);
}
