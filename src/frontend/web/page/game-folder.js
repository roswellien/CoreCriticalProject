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
  // What to say of a folder that holds no game and no disc the page can install from (discIn's word): the patch
  // alone, a .7z or .rar, a .bin without its .cue, else what to pick (docs/web-trial.md, Disc images).
  const kWant = "your installed MechWarrior 3 folder (the one with Mech3.exe), or the folder with your disc image " +
                "(.cue and .bin, or .iso, loose or in a .zip)";
  function notGame(d, label) {
    if (d && d.patchOnly)
      return `${label} has the official 1.2 patch, but not the disc. Put the patch in one folder with your disc ` +
             `image (or the disc's files) and pick that folder, or pick ${kWant}.`;
    if (d && d.packed)
      return `${label} holds a disc image packed as .7z or .rar, which the page can't read. Unpack it first, then ` +
             `pick the folder it unpacks to, or pick ${kWant}.`;
    if (d && d.nocue) return `${label} has a disc image's .bin without its .cue. Keep the .cue beside it, or pick ${kWant}.`;
    return `${label} has no MechWarrior 3 in it. Pick ${kWant}.`;
  }
  // The disc in what was picked (paths under the picked folder, a ZIP's entries as <zip>#/<entry>): a cue sheet,
  // else an image, else the disc's own folder (its DATA1.HDR; of two, the bigger cabinet's), the shallowest
  // first; {source} the path install_from_disc takes, under /src. The official 1.2 patch, when given: a folder
  // with a DATA1.HDR beside a small cabinet (the patch's is 5 MB, the disc's 200), {patch}; alone (no image and
  // no VIDEO folder beside it, which the disc has), {patchOnly}.
  const kBigCab = 50 << 20;
  function discIn(names, sizeOf = () => 0) {
    const depth = (n) => n.split("/").length;
    const order = (a, b) => depth(a) - depth(b) || (a < b ? -1 : 1);
    const pick = (re) => names.filter((n) => re.test(n)).sort(order)[0];
    const dirOf = (n) => (n.includes("/") ? n.slice(0, n.lastIndexOf("/")) : "");
    const cabOf = (hdr) => {
      const cab = names.find((n) => dirOf(n) === dirOf(hdr) && /(^|\/)data1\.cab$/i.test(n));
      return cab ? sizeOf(cab) : 0;
    };
    const hdrs = names.filter((n) => /(^|\/)data1\.hdr$/i.test(n)).sort(order);
    const small = hdrs.filter((h) => cabOf(h) > 0 && cabOf(h) < kBigCab).sort((a, b) => cabOf(a) - cabOf(b));
    const withPatch = (d, patchHdr) => (patchHdr !== undefined ? Object.assign(d, { patch: dirOf(patchHdr) }) : d);
    const image = pick(/\.cue$/i) || pick(/\.(iso|img)$/i);
    if (image) return withPatch({ source: image }, small[0]);
    if (hdrs.length === 1) {  // the disc, unless a small cabinet without the disc's VIDEO folder: the patch alone
      const at = dirOf(hdrs[0]) ? dirOf(hdrs[0]) + "/" : "";
      const movies = names.some((n) => n.toLowerCase().startsWith(at.toLowerCase() + "video/"));
      return small.length && !movies ? { patchOnly: true } : { source: dirOf(hdrs[0]) };
    }
    if (hdrs.length > 1) {
      const disc = [...hdrs].sort((a, b) => cabOf(b) - cabOf(a) || order(a, b))[0];
      return withPatch({ source: dirOf(disc) }, small.find((h) => dirOf(h) !== dirOf(disc)));
    }
    if (pick(/\.(7z|rar)$/i)) return { packed: true };
    if (pick(/\.bin$/i)) return { nocue: true };
    return null;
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
  function handleSource(files, route, name, mount = "/mw3/") {
    const open = new Map();
    const file = async (rel, fresh) => {
      if (fresh || !open.has(rel)) open.set(rel, await files.get(rel).getFile());
      return open.get(rel);
    };
    return {
      route, name, mount,
      async manifest() {
        const list = [];
        for (const [rel, h] of files)
          list.push([rel, open.has(rel) ? open.get(rel).size : h.size !== undefined ? h.size : (await file(rel)).size]);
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
    route: "server", name: "the test server", mount: "/mw3/",
    async manifest() { return served || (served = await (await fetch("game-manifest.json")).json()); },
    async readRange(rel, offset, length) {
      const r = await fetch("game/" + rel.split("/").map(encodeURIComponent).join("/"),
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
  // The finished copy, or null; `fromDisc`: only one the page installed from the disc.
  async function copyComplete(fromDisc) {
    const d = await copyDir(false);
    if (!d) return null;
    try {
      const mark = await (await d.getFileHandle(kDone)).getFile();
      if (fromDisc && JSON.parse(await mark.text()).from !== "disc") return null;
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
  // FileSystemFileHandle exists only in a secure context: elsewhere the page says so and never copies (mw3-page.js).
  const useWorker = params.get("opfswrite") === "worker" ||
                    (typeof FileSystemFileHandle !== "undefined" && !("createWritable" in FileSystemFileHandle.prototype));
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
  const writeInto = (root, rel, blob) => writeAt(root, [kCopyDir, ...rel.split("/")], blob);
  async function writeAt(root, parts, blob) {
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
      rel, size, blob: async () => (await fetch("game/" + rel.split("/").map(encodeURIComponent).join("/"))).blob(),
    }));
  }

  // The start panel: what to do, and the buttons for it.
  function panel(text, buttons) {
    $("folder").hidden = false;
    if (typeof page !== "undefined") page.status("Waiting for your game files");  // not "Loading" (mw3-page.js)
    $("folder-say").textContent = text;
    for (const id of ["folder-pick", "folder-continue", "folder-copy", "folder-install"]) $(id).hidden = !buttons.includes(id);
  }
  const progressLine = (done, total) => {
    $("folder-progress").textContent = `Copying: ${(done / 1048576).toFixed(0)} of ${(total / 1048576).toFixed(0)} MB`;
  };

  const route = params.get("route") || (window.showDirectoryPicker ? "inplace" : "copy");
  async function startCopy(dir) {
    try { localStorage.setItem(kLastUse, String(Date.now())); } catch (e) { /* blocked */ }
    $("folder").hidden = true;
    return handleSource(await walk(dir, new Set()), "copy", "the copy in this browser");
  }

  // ZIPs (docs/web-trial.md, Disc images): a ZIP's entries listed from its central directory and mounted as
  // <zip>#/<entry> beside it. A stored entry is a slice of the ZIP; a deflated one is inflated on its first read by
  // the browser's DecompressionStream into a staging file in the site's storage, its CRC-32 and size checked, so
  // only what the install reads is unpacked. Nothing is fetched.
  const kZipStage = "mw3-zip-stage";
  let zipN = 0, zipError = "";  // the first ZIP entry found damaged, for the install's words
  const u16 = (b, o) => b[o] | (b[o + 1] << 8);
  const u32 = (b, o) => (b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24)) >>> 0;
  const u64 = (b, o) => u32(b, o) + u32(b, o + 4) * 4294967296;
  const bytesOf = async (blob, from, to) => new Uint8Array(await blob.slice(from, to).arrayBuffer());
  async function zipList(zip) {
    const tailAt = Math.max(0, zip.size - 65557), tail = await bytesOf(zip, tailAt, zip.size);
    let e = -1;
    for (let i = tail.length - 22; i >= 0; i--) if (u32(tail, i) === 0x06054b50) { e = i; break; }
    if (e < 0) return null;
    let count = u16(tail, e + 10), cdSize = u32(tail, e + 12), cdAt = u32(tail, e + 16);
    if (cdAt === 0xffffffff || count === 0xffff) {  // ZIP64: its own end record, through the locator before
      const loc = e - 20;
      if (loc < 0 || u32(tail, loc) !== 0x07064b50) return null;
      const z = await bytesOf(zip, u64(tail, loc + 8), u64(tail, loc + 8) + 56);
      if (u32(z, 0) !== 0x06064b50) return null;
      count = u64(z, 32), cdSize = u64(z, 40), cdAt = u64(z, 48);
    }
    const cd = await bytesOf(zip, cdAt, cdAt + cdSize), out = [];
    const utf8 = new TextDecoder("utf-8"), latin = new TextDecoder("windows-1252");
    for (let o = 0, k = 0; k < count && o + 46 <= cd.length; k++) {
      if (u32(cd, o) !== 0x02014b50) return null;
      const flags = u16(cd, o + 8), n = u16(cd, o + 28), x = u16(cd, o + 30), c = u16(cd, o + 32);
      const ent = { method: u16(cd, o + 10), crc: u32(cd, o + 16), csize: u32(cd, o + 20), usize: u32(cd, o + 24),
                    at: u32(cd, o + 42), name: ((flags & 0x800) ? utf8 : latin).decode(cd.subarray(o + 46, o + 46 + n)) };
      for (let p = o + 46 + n; p + 4 <= o + 46 + n + x;) {  // ZIP64 sizes and offset, where the fields are full
        const id = u16(cd, p), len = u16(cd, p + 2);
        if (id === 1) {
          let q = p + 4;
          if (ent.usize === 0xffffffff) ent.usize = u64(cd, q), q += 8;
          if (ent.csize === 0xffffffff) ent.csize = u64(cd, q), q += 8;
          if (ent.at === 0xffffffff) ent.at = u64(cd, q);
        }
        p += 4 + len;
      }
      out.push(ent);
      o += 46 + n + x + c;
    }
    return out;
  }
  const kCrc = (() => {
    const t = new Uint32Array(256);
    for (let i = 0; i < 256; i++) { let c = i; for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1; t[i] = c >>> 0; }
    return t;
  })();
  function crcOn(c, b) {
    for (let i = 0; i < b.length; i++) c = kCrc[(c ^ b[i]) & 255] ^ (c >>> 8);
    return c;
  }
  function zipMember(zip, ent) {
    let staged = null;
    const start = async () => {
      const h = await bytesOf(zip, ent.at, ent.at + 30);
      if (u32(h, 0) !== 0x04034b50) throw new Error(`${ent.name}: the ZIP is damaged`);
      return ent.at + 30 + u16(h, 26) + u16(h, 28);
    };
    return {
      size: ent.usize,
      async getFile() {
        if (ent.method === 0) { const s0 = await start(); return zip.slice(s0, s0 + ent.usize); }
        if (ent.method !== 8) throw new Error(`${ent.name}: packed in a way the page can't read (ZIP method ${ent.method})`);
        if (!staged) staged = inflate(zip, await start(), ent).catch((e) => { staged = null; throw e; });
        return staged;
      },
    };
  }
  async function inflate(zip, from, ent) {
    const name = "z" + (++zipN);
    const dir = await (await opfs()).getDirectoryHandle(kZipStage, { create: true });
    const h = await dir.getFileHandle(name, { create: true });
    let crc = ~0, n = 0, shown = 0;
    const label = ent.name.split("/").pop();
    const meter = new TransformStream({
      transform(chunk, ctl) {
        crc = crcOn(crc, chunk);
        n += chunk.length;
        if (n - shown > (8 << 20) || n === ent.usize) {
          shown = n;
          $("folder-progress").textContent = `Unpacking ${label}: ${(n / 1048576).toFixed(0)} of ${(ent.usize / 1048576).toFixed(0)} MB`;
        }
        ctl.enqueue(chunk);
      },
    });
    const body = zip.slice(from, from + ent.csize).stream().pipeThrough(new DecompressionStream("deflate-raw")).pipeThrough(meter);
    try {
      if (!useWorker) await body.pipeTo(await h.createWritable());
      else await workerWrite([kZipStage, name], await new Response(body).blob());
    } catch (e) {  // the deflated data itself broken (or the browser short of space: said as the error)
      if (e && e.name === "QuotaExceededError") throw e;
      zipError = zipError || label;
      throw new Error(`${ent.name} is damaged in the ZIP (${e.message || e})`);
    }
    if (n !== ent.usize || ((~crc) >>> 0) !== ent.crc) {
      say(`trial: ${ent.name}: ${n} bytes, CRC ${((~crc) >>> 0).toString(16)} against ${ent.crc.toString(16)}`);
      zipError = zipError || ent.name.split("/").pop();
      throw new Error(`${ent.name} is damaged in the ZIP (its check does not match)`);
    }
    return h.getFile();
  }
  // What was picked, each ZIP's entries added beside it (rel -> {getFile, size?}); a ZIP that can't be read, left.
  async function withZips(files) {
    const out = new Map(files);
    for (const [rel, h] of files) {
      if (!/\.zip$/i.test(rel)) continue;
      try {
        const zip = await h.getFile();
        const list = await zipList(zip);
        for (const ent of list || []) if (!ent.name.endsWith("/")) out.set(`${rel}#/${ent.name}`, zipMember(zip, ent));
      } catch (e) {
        say(`trial: ${rel}: not read as a ZIP (${e.message || e})`);
      }
    }
    return out;
  }
  async function dropZipStage() {
    try { await (await opfs()).removeEntry(kZipStage, { recursive: true }); } catch (e) { /* none */ }
  }

  // The install from the disc (docs/web-trial.md, Disc images): offered when what was picked is the disc. The
  // picked files are mounted at /src; web_install.cpp runs the native install_from_disc into /install; each file
  // it closes there goes into the site's storage as it is written (a staging folder), its memory let go and its
  // reads served from there; the finished install becomes the game's copy, the mark last, and the page starts over.
  const kStage = "mw3-install-stage";
  const staged = { n: 0, chain: Promise.resolve(), error: null, watching: false };
  const kPatchDir = "#patch";
  function offerInstall(files, d, resolve, again) {
    panel("That looks like the MechWarrior 3 disc" + (d.patch !== undefined ? ", with the official 1.2 patch" : "") +
          ". The page can install the game from it into this browser's private storage (about 400 MB, without the " +
          "movies" + (d.patch !== undefined ? "; the patch put in" : "") + "). Nothing is sent anywhere.",
          ["folder-install", again]);
    $("folder-install").onclick = () => {
      const under = (rel) => "/src" + (rel ? "/" + rel : "");
      // The patch's own files (its folder holds no others) mounted apart at /src/#patch, so the patch importer,
      // which reads every cabinet and ZIP under the folder it is given, sees the patch and nothing of the disc.
      const all = new Map(files);
      if (d.patch !== undefined) {
        const at = d.patch ? d.patch + "/" : "";
        for (const [rel, h] of files) {
          const name = rel.slice(at.length);
          if (rel.startsWith(at) && name && !name.includes("/")) all.set(kPatchDir + "/" + name, h);
        }
      }
      Module.mw3Install = { source: under(d.source), patch: d.patch !== undefined ? under(kPatchDir) : "" };
      installing = true;
      panel("Installing from the disc", []);
      resolve(handleSource(all, "disc", "the disc", "/src/"));
    };
  }
  const underInstall = (p) => typeof p === "string" && /^\/install/.test(p);
  function watchInstall(FS) {
    if (staged.watching) return;
    staged.watching = true;
    const close = FS.close;
    FS.close = function (stream) {
      const node = stream.node, path = stream.path, wrote = (stream.flags & 3) !== 0;
      const r = close.apply(this, arguments);
      if (wrote && node && FS.isFile(node.mode) && underInstall(path)) stage(node, path);
      return r;
    };
    const open = FS.open;
    FS.open = function () {
      const s = open.apply(this, arguments);
      if (s && s.node && s.node.mw3Back && (s.flags & 3) !== 0) s.node.mw3Back = null;  // written again: its own now
      return s;
    };
  }
  // A file just written under /install: its bytes into a Blob (a copy), queued for the staging folder; the movies
  // not kept at all.
  function stage(node, path) {
    const size = node.usedBytes || 0;
    const movie = /\/video\//i.test(path);
    const back = { size, movie, blob: movie ? null : new Blob([node.contents ? node.contents.subarray(0, size) : []]),
                   file: null, id: ++staged.n };
    node.contents = null;
    node.usedBytes = 0;
    sized(node, size);  // mw3-page.js: its size still told
    node.mw3Back = back;
    if (movie) return;
    staged.chain = staged.chain.then(async () => {
      await writeAt(await opfs(), [kStage, "b" + back.id], back.blob);
      back.file = "b" + back.id;
      back.blob = null;
    }).catch((e) => { staged.error = staged.error || e; });
  }
  function backedNode(path) {
    try {
      const n = Module.FS.lookupPath(path).node;
      return n && n.mw3Back && !n.mw3Back.movie ? n : null;
    } catch (e) {
      return null;
    }
  }
  async function readBacked(path, offset, length) {
    const b = backedNode(path).mw3Back;
    const blob = b.blob;
    const from = blob || await (await (await (await opfs()).getDirectoryHandle(kStage)).getFileHandle(b.file)).getFile();
    return new Uint8Array(await from.slice(offset, offset + length).arrayBuffer());
  }
  // The install done: the tree under /install made the game's copy, the mark last; the staging folder dropped.
  async function finishInstall(ok, json) {
    const report = JSON.parse(json);
    await staged.chain;
    if (ok && staged.error) ok = false, report.summary = "The install could not be kept: " + staged.error;
    const root = await opfs();
    let files = 0, bytes = 0;
    if (!ok && zipError)
      report.summary = `${zipError} is damaged inside its ZIP (its check does not match), so nothing was installed. ` +
                       "Try another copy of the ZIP, or unpack it and pick what it holds.";
    if (ok) {
      try {
        await dropCopy();
        const stageDir = await root.getDirectoryHandle(kStage, { create: true });
        const FS = Module.FS;
        const each = async (dir, rel) => {
          for (const name of FS.readdir(dir)) {
            if (name === "." || name === "..") continue;
            const p = dir + "/" + name, r = rel ? rel + "/" + name : name;
            const node = FS.lookupPath(p).node;
            if (FS.isDir(node.mode)) {
              if (!(rel === "" && name.toLowerCase() === "video")) await each(p, r);
              continue;
            }
            const b = node.mw3Back;
            if (b && b.movie) continue;
            if (b) {
              const h = await stageDir.getFileHandle(b.file);
              const parts = [kCopyDir, ...r.split("/")];
              let d = root;
              for (const part of parts.slice(0, -1)) d = await d.getDirectoryHandle(part, { create: true });
              if (typeof h.move === "function" && !useWorker) await h.move(d, parts[parts.length - 1]);
              else await writeAt(root, parts, await h.getFile());
              bytes += b.size;
            } else {
              const data = node.contents ? node.contents.subarray(0, node.usedBytes) : new Uint8Array(0);
              await writeInto(root, r, new Blob([data]));
              bytes += data.length;
            }
            files++;
          }
        };
        await each("/install", "");
        await writeInto(root, kDone, new Blob([JSON.stringify({ files, bytes, made: Date.now(), from: "disc" })]));
        try { localStorage.setItem(kLastUse, String(Date.now())); } catch (e) { /* blocked */ }
      } catch (e) {
        ok = false;
        report.summary = "The install could not be kept (" + (e.message || e) + "); nothing was. The browser may be short of space.";
        await dropCopy();
      }
    }
    try { await root.removeEntry(kStage, { recursive: true }); } catch (e) { /* none */ }
    await dropZipStage();
    report.ok = ok;
    report.copy = { files, bytes };
    Module.mw3Report && Module.mw3Report(JSON.stringify({ install: report }));
    if (ok) {
      panel(`Installed from the disc: ${files} files` +
            (report.warnings && report.warnings.length ? ` (${report.warnings.length} notes in the log)` : "") +
            ". Starting the game.", []);
      setTimeout(() => location.reload(), 1500);
    } else {
      say("trial: the install: " + report.summary + "\n" + (report.detail || ""));  // the log, for the console
      panel(report.summary, [route === "inplace" ? "folder-pick" : "folder-copy"]);
      $(route === "inplace" ? "folder-pick" : "folder-copy").onclick = () => location.reload();
    }
    return ok;
  }
  function installProgress(stageName, fraction, message) {
    $("folder").hidden = false;
    $("folder-progress").textContent = `${stageName}: ${Math.round(fraction * 100)}%` + (message ? ` (${message})` : "");
  }
  let note = "";

  // The source, once known: begun as the page opens (begin, from mw3-page.js), before the game's own script has
  // loaded, so the box is up at once; the game's preRun waits on it (choose). The test server's listing is asked for
  // only where the test server runs (this machine); a published page never fetches it.
  let started = null, installing = false;
  const local = /^(127\.0\.0\.1|localhost|\[::1\])$/.test(location.hostname);
  function begin() {
    if (!started) started = pick();
    return started;
  }
  async function choose() {
    const s = await begin();
    if (installing) watchInstall(Module.FS);  // the install's files kept as written (the game's FS now exists)
    return s;
  }
  async function pick() {
    if (local && params.get("source") !== "folder") {
      try {
        const r = await fetch("game-manifest.json");
        if (r.ok) {
          served = await r.json();
          return serverSource;
        }
      } catch (e) { /* no test server: the player's folder */ }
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
    // What an install cut short (the page closed meanwhile) left staged, dropped: it is begun again from the disc.
    try { await (await opfs()).removeEntry(kStage, { recursive: true }); } catch (e) { /* none */ }
    await dropZipStage();
    return route === "inplace" ? chooseInPlace() : chooseCopy();
  }

  async function chooseInPlace() {
    const installed = await copyComplete(true);  // a disc installed here before: no folder to read in place
    if (installed) return startCopy(installed);
    const known = await remembered().catch(() => null);
    return new Promise((ok) => {
      const use = async (handle) => {
        const g = await gameIn(handle, new Set());
        if (!g) {
          const all = await withZips(await walk(handle, new Set()));
          const names = [...all.keys()];
          const sizes = new Map();
          for (const [rel, h] of all) sizes.set(rel, h.size !== undefined ? h.size : /data1\.cab$/i.test(rel) ? (await h.getFile()).size : 0);
          const d = discIn(names, (n) => sizes.get(n) || 0);
          if (d && d.source !== undefined) offerInstall(all, d, ok, "folder-pick");
          else panel(notGame(d, `"${handle.name || "That folder"}"`), ["folder-pick"]);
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
    const start = startCopy;
    const have = await copyComplete();
    if (have) return start(have);
    return new Promise((ok) => {
      const copy = async (entries, names, picked) => {
        if (!entries) {
          const d = discIn(names || [], (n) => (picked && picked.get(n) ? picked.get(n).size || 0 : 0));
          if (d && d.source !== undefined && picked) offerInstall(picked, d, ok, "folder-copy");
          else panel(notGame(d, "That folder"), ["folder-copy"]);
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
      api.pickedFiles = async (files) => {
        if (!files.length) return;
        // Paths under the picked folder (its own name taken off), as the disc's install reads them.
        const under = (f) => f.webkitRelativePath.split("/").slice(1).join("/");
        const picked = await withZips(new Map(files.map((f) => [under(f), { size: f.size, getFile: async () => f }])));
        copy(entriesFromFiles(files), [...picked.keys()], picked);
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
        b.textContent = "Click again: remove (saves stay)";
        b.classList.add("armed");
        setTimeout(() => { if (Date.now() - armed >= 5000) b.textContent = label, b.classList.remove("armed"); }, 5100);
        return;
      }
      b.disabled = true;
      await removeGameFiles();
      b.textContent = "Game files removed";
      setTimeout(() => location.reload(), 500);
    };
  }
  addEventListener("DOMContentLoaded", wireRemove);

  const api = { begin, choose, removeGameFiles, route, copyComplete, pickedFiles: null,
                backedSize: (path) => { const n = backedNode(path); return n ? n.mw3Back.size : -1; },
                readBacked, finishInstall, installProgress, discIn };
  return api;
})();
