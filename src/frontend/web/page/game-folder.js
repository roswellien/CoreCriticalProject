// The player's MechWarrior 3 folder in the browser (docs/web-trial.md, The
// game folder). The game asks one source for a listing ([relative path, size])
// and byte ranges; the source is one of:
// - in place (Chrome, Edge: the File System Access API): the folder the player
//   picks is read where it is, nothing copied; the browser remembers it, and
//   the next visit asks the player once to allow it again;
// - a copy (Firefox, Safari: no folder access): the folder's files, less the
//   movies, copied into the site's private storage (OPFS) once; the copy is
//   dropped on the first visit after a month unused;
// - the local test server (tools/web_trial/serve.py), when the page is served
//   with its game listing.
// "Remove game files" drops the copy and forgets the folder; the saves (their
// own storage, mw3-page.js) stay.
"use strict";

const gameFolder = (() => {
  const params = new URLSearchParams(location.search);
  const kCopyDir = "mw3-game";
  const kDone = "copy-complete.json";       // written last: a copy without it is unfinished
  const kLastUse = "mw3.gameCopy.lastUse";  // localStorage: the copy's last start, ms
  const kMonth = 30 * 24 * 3600 * 1000;
  const kSkip = new Set(["video"]);         // the movies: the copy leaves them out
  const $ = (id) => document.getElementById(id);

  // The remembered folder (in place): a directory handle kept in IndexedDB.
  const db = () => new Promise((ok, no) => {
    const r = indexedDB.open("mw3-trial", 1);
    r.onupgradeneeded = () => r.result.createObjectStore("handles");
    r.onsuccess = () => ok(r.result);
    r.onerror = () => no(r.error);
  });
  async function remembered(set) {
    const d = await db();
    return new Promise((ok, no) => {
      const t = d.transaction("handles", set === undefined ? "readonly" : "readwrite").objectStore("handles");
      const r = set === undefined ? t.get("game") : set === null ? t.delete("game") : t.put(set, "game");
      r.onsuccess = () => ok(r.result);
      r.onerror = () => no(r.error);
    });
  }

  // A folder handle walked: every file with its size, by its path inside.
  async function walk(dir, skip, prefix = "", out = new Map()) {
    for await (const [name, h] of dir.entries()) {
      const rel = prefix + name;
      if (h.kind === "directory") {
        if (!prefix && skip.has(name.toLowerCase())) continue;
        await walk(h, skip, rel + "/", out);
      } else if (rel !== kDone) {
        out.set(rel, h);
      }
    }
    return out;
  }
  // zbd/reader.zbd and Mech3Msg.dll at the top, in any case: what the native start check needs (game_setup.h,
  // start_check, run again by web_main on what is found here).
  const isGame = (files) => {
    const low = new Set([...files.keys()].map((k) => k.toLowerCase()));
    return low.has("mech3msg.dll") && low.has("zbd/reader.zbd");
  };
  // What to say of a folder that holds no game: a disc, its image or a zip of either said as such (the disc
  // is not installed here yet: docs/web-trial.md, The game folder in the page), else what to pick.
  const kWant = "your installed MechWarrior 3 folder (the one with Mech3.exe), not the disc";
  function notGame(names, label) {
    const disc = names.some((n) => /(^|\/)data1\.(cab|hdr)$|\.(cue|bin|iso|img|zip|7z|rar)$/i.test(n));
    return disc
      ? `${label} looks like the MechWarrior 3 disc, or an image of it. The page can't install from the disc yet: ` +
        `it needs ${kWant}.`
      : `${label} has no MechWarrior 3 in it. Pick ${kWant}.`;
  }

  // The picked folder, or the one inside it that is the game (the player picked its parent).
  async function gameIn(dir, skip) {
    const files = await walk(dir, skip);
    if (isGame(files)) return { dir, files };
    for await (const [, h] of dir.entries()) {
      if (h.kind !== "directory") continue;
      const inner = await walk(h, skip);
      if (isGame(inner)) return { dir: h, files: inner };
    }
    return null;
  }

  // Reads from file handles (in place, or the copy in OPFS): each file's File kept, read again if it changed.
  function handleSource(files, route, name) {
    const open = new Map();
    const file = async (rel, fresh) => {
      if (fresh || !open.has(rel)) open.set(rel, await files.get(rel).getFile());
      return open.get(rel);
    };
    return {
      route, name,
      async manifest() {
        const list = [];
        for (const [rel, h] of files) list.push([rel, open.has(rel) ? open.get(rel).size : (await file(rel)).size]);
        return list;
      },
      async readRange(rel, offset, length) {
        try {
          return new Uint8Array(await (await file(rel)).slice(offset, offset + length).arrayBuffer());
        } catch (e) {  // the file changed since it was opened (NotReadableError): once more, afresh
          return new Uint8Array(await (await file(rel, true)).slice(offset, offset + length).arrayBuffer());
        }
      },
    };
  }

  let served = null;  // the test server's listing, when there is one
  const serverSource = {
    route: "server", name: "the test server",
    async manifest() { return served || (served = await (await fetch("/game-manifest.json")).json()); },
    async readRange(rel, offset, length) {
      const r = await fetch("/game/" + rel.split("/").map(encodeURIComponent).join("/"),
                            { headers: { Range: `bytes=${offset}-${offset + length - 1}` } });
      if (r.status !== 206 && r.status !== 200) throw new Error(`${rel}: ${r.status}`);
      const data = new Uint8Array(await r.arrayBuffer());
      return r.status === 206 ? data : data.subarray(offset, offset + length);
    },
  };

  // The copy in OPFS.
  const opfs = () => navigator.storage.getDirectory();
  async function copyDir(make) {
    try {
      return await (await opfs()).getDirectoryHandle(kCopyDir, { create: !!make });
    } catch (e) {
      return null;
    }
  }
  async function copyComplete() {
    const d = await copyDir(false);
    if (!d) return null;
    try {
      await d.getFileHandle(kDone);
      return d;
    } catch (e) {
      return null;
    }
  }
  async function dropCopy() {
    try {
      await (await opfs()).removeEntry(kCopyDir, { recursive: true });
    } catch (e) { /* none */ }
    try { localStorage.removeItem(kLastUse); } catch (e) { /* storage blocked */ }
  }
  // One file into the copy: by createWritable, or (a browser without it: older Safari) a worker's sync handle.
  const useWorker = params.get("opfswrite") === "worker" || !("createWritable" in FileSystemFileHandle.prototype);
  let writer = null;
  function workerWrite(parts, blob) {
    if (!writer) {
      const code = `onmessage = async (e) => {
        const { id, parts, blob } = e.data;
        try {
          let d = await navigator.storage.getDirectory();
          for (const p of parts.slice(0, -1)) d = await d.getDirectoryHandle(p, { create: true });
          const h = await (await d.getFileHandle(parts[parts.length - 1], { create: true })).createSyncAccessHandle();
          h.truncate(0);
          let at = 0;
          for (let o = 0; o < blob.size; o += 8 << 20) {
            const b = new Uint8Array(await blob.slice(o, o + (8 << 20)).arrayBuffer());
            at += h.write(b, { at });
          }
          h.flush(); h.close();
          postMessage({ id });
        } catch (err) { postMessage({ id, error: String(err) }); }
      };`;
      writer = { w: new Worker(URL.createObjectURL(new Blob([code]))), n: 0, wait: new Map() };
      writer.w.onmessage = (e) => {
        const p = writer.wait.get(e.data.id);
        writer.wait.delete(e.data.id);
        e.data.error ? p.no(new Error(e.data.error)) : p.ok();
      };
    }
    const id = ++writer.n;
    return new Promise((ok, no) => {
      writer.wait.set(id, { ok, no });
      writer.w.postMessage({ id, parts, blob });
    });
  }
  async function writeInto(root, rel, blob) {
    const parts = [kCopyDir, ...rel.split("/")];
    if (useWorker) return workerWrite(parts, blob);
    let d = root;
    for (const p of parts.slice(0, -1)) d = await d.getDirectoryHandle(p, { create: true });
    const w = await (await d.getFileHandle(parts[parts.length - 1], { create: true })).createWritable();
    await blob.stream().pipeTo(w);  // closes it
  }
  // The copy made from entries [{rel, size, blob()}]: everything but the movies, the mark last.
  async function makeCopy(entries, progress) {
    await dropCopy();
    const root = await opfs();
    const want = entries.filter((e) => !kSkip.has(e.rel.split("/")[0].toLowerCase()));
    const total = want.reduce((a, e) => a + e.size, 0);
    let done = 0;
    for (const e of want) {
      await writeInto(root, e.rel, await e.blob());
      done += e.size;
      progress(done, total);
    }
    await writeInto(root, kDone, new Blob([JSON.stringify({ files: want.length, bytes: total, made: Date.now() })]));
    return want.length;
  }
  // The entries of a folder the player gave (input webkitdirectory: each File's path starts with the folder's name).
  function entriesFromFiles(fileList) {
    const all = [...fileList].map((f) => ({ rel: f.webkitRelativePath.split("/").slice(1).join("/"), size: f.size, blob: async () => f }));
    const low = new Set(all.map((e) => e.rel.toLowerCase()));
    if (low.has("mech3msg.dll") && low.has("zbd/reader.zbd")) return all;
    // A parent picked: the game one level down.
    for (const e of all) {
      const m = e.rel.match(/^([^/]+)\/mech3msg\.dll$/i);
      if (m && low.has(`${m[1]}/zbd/reader.zbd`.toLowerCase())) {
        const cut = m[1].length + 1;
        return all.filter((x) => x.rel.startsWith(m[1] + "/")).map((x) => ({ ...x, rel: x.rel.slice(cut) }));
      }
    }
    return null;
  }
  // ?copyfrom=server (tests): the copy made from the test server's files, in place of the player's picked folder.
  async function entriesFromServer() {
    const list = await serverSource.manifest();
    return list.map(([rel, size]) => ({
      rel, size, blob: async () => (await fetch("/game/" + rel.split("/").map(encodeURIComponent).join("/"))).blob(),
    }));
  }

  // The start panel: what to do, and the buttons for it.
  function panel(text, buttons) {
    $("folder").hidden = false;
    $("folder-say").textContent = text;
    for (const id of ["folder-pick", "folder-continue", "folder-copy"]) $(id).hidden = !buttons.includes(id);
  }
  const progressLine = (done, total) => {
    $("folder-progress").textContent = `Copying: ${(done / 1048576).toFixed(0)} of ${(total / 1048576).toFixed(0)} MB`;
  };

  const route = params.get("route") || (window.showDirectoryPicker ? "inplace" : "copy");
  let note = "";

  // Resolves with the source once the player has given the folder (or at once, when it is known).
  async function choose() {
    if (params.get("source") !== "folder") {
      try {
        const r = await fetch("/game-manifest.json");
        if (r.ok) {
          served = await r.json();
          return serverSource;
        }
      } catch (e) { /* a static host: the player's folder */ }
    }
    // A copy not started for a month is dropped first, whichever route this browser takes now.
    try {
      const last = Number(localStorage.getItem(kLastUse) || 0);
      if (await copyDir(false)) {
        if (!last) localStorage.setItem(kLastUse, String(Date.now()));
        else if (Date.now() - last > kMonth) {
          await dropCopy();
          note = "The copy of your game files was removed after a month unused; your saves are kept. ";
        }
      }
    } catch (e) { /* storage blocked */ }
    return route === "inplace" ? chooseInPlace() : chooseCopy();
  }

  async function chooseInPlace() {
    const known = await remembered().catch(() => null);
    return new Promise((ok) => {
      const use = async (handle) => {
        const g = await gameIn(handle, new Set());
        if (!g) {
          const names = [...(await walk(handle, new Set(["video"]))).keys()];
          panel(notGame(names, `"${handle.name || "That folder"}"`), ["folder-pick"]);
          return;
        }
        await remembered(handle).catch(() => {});
        $("folder").hidden = true;
        ok(handleSource(g.files, "inplace", handle.name));
      };
      $("folder-pick").onclick = async () => {
        let h;
        try {
          if (params.get("pickfrom") === "opfs") {  // tests: a folder in OPFS handed over as if picked ("." its top)
            const top = await opfs(), dir = params.get("pickdir") || ".";
            h = dir === "." ? top : await top.getDirectoryHandle(dir);
          } else {
            h = await window.showDirectoryPicker({ id: "mw3", mode: "read" });
          }
        } catch (e) {
          return;  // the player closed the picker
        }
        use(h);
      };
      $("folder-continue").onclick = async () => {
        if ((await known.requestPermission({ mode: "read" })) === "granted") use(known);
        else panel(note + "The browser did not allow the folder. Pick it again:", ["folder-pick"]);
      };
      if (known) {
        $("folder-continue").textContent = `Continue with "${known.name}"`;
        panel(note + "Your MechWarrior 3 folder is remembered. The browser asks once a visit before the game reads it.",
              ["folder-continue", "folder-pick"]);
      } else {
        panel(note + `Pick ${kWant}. It is read where it is; nothing is ` +
              "copied or sent anywhere.", ["folder-pick"]);
      }
    });
  }

  async function chooseCopy() {
    const start = async (dir) => {
      try { localStorage.setItem(kLastUse, String(Date.now())); } catch (e) { /* blocked */ }
      $("folder").hidden = true;
      return handleSource(await walk(dir, new Set()), "copy", "the copy in this browser");
    };
    const have = await copyComplete();
    if (have) return start(have);
    return new Promise((ok) => {
      const copy = async (entries, names) => {
        if (!entries) {
          panel(notGame(names || [], "That folder"), ["folder-copy"]);
          return;
        }
        panel("", []);
        try {
          await makeCopy(entries, progressLine);
          ok(await start(await copyComplete()));
        } catch (e) {
          await dropCopy();
          panel(`The copy failed (${e.message || e}); nothing was kept. The browser may be short of space.`, ["folder-copy"]);
        }
      };
      // The picker's files (each with its path under the picked folder); the test hands its own the same way.
      api.pickedFiles = (files) => {
        if (files.length) copy(entriesFromFiles(files), files.map((f) => f.webkitRelativePath));
      };
      $("folder-input").onchange = () => {
        const files = [...$("folder-input").files];
        $("folder-input").value = "";
        api.pickedFiles(files);
      };
      $("folder-copy").onclick = async () => {
        if (params.get("copyfrom") === "server") copy(await entriesFromServer());
        else $("folder-input").click();
      };
      panel(note + "This browser can't read a folder in place, so the game's files (about 400 MB, without the " +
            "movies) are copied into its private storage once. Nothing is sent anywhere. Pick " + kWant + ":",
            ["folder-copy"]);
    });
  }

  // "Remove game files (keep my saves)": the copy dropped and the folder forgotten; the saves stay.
  async function removeGameFiles() {
    await dropCopy();
    await remembered(null).catch(() => {});
  }

  // The button: a second click within five seconds removes; the page then starts over.
  function wireRemove() {
    const b = $("remove-game");
    if (!b) return;
    const label = b.textContent;
    let armed = 0;
    b.onclick = async () => {
      if (Date.now() - armed > 5000) {
        armed = Date.now();
        b.textContent = "Click again to remove the game files (your saves stay)";
        setTimeout(() => { if (Date.now() - armed >= 5000) b.textContent = label; }, 5100);
        return;
      }
      b.disabled = true;
      await removeGameFiles();
      b.textContent = "Game files removed";
      setTimeout(() => location.reload(), 500);
    };
  }
  addEventListener("DOMContentLoaded", wireRemove);

  const api = { choose, removeGameFiles, route, copyComplete, pickedFiles: null };
  return api;
})();
