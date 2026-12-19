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
  // What counts, under the button; what was looked for, in every "not found" (docs/web-trial.md, The game folder).
  const kLooked = "an installed MechWarrior 3 (a folder with Mech3Msg.dll and its zbd folder) or the disc (an .iso, a " +
                  ".cue with its .bin files, or the disc's own files), loose or in a .zip";

  // Every copy of the game in what was given (paths under it, a ZIP's entries as <zip>#/<entry>; docs/web-trial.md,
  // Disc images): an installed game (Mech3Msg.dll beside zbd/reader.zbd, in any case: what the native start check
  // needs, game_setup.h), a cue sheet, an image (.iso, .img), the disc's own folder (its DATA1.HDR beside the disc's
  // 200 MB cabinet, or beside its movies). The official 1.2 patch (a DATA1.HDR beside its 5 MB cabinet, no movies)
  // is no copy: it goes with each disc, the smallest such cabinet's when there are two. With none, {why}: the patch
  // alone, a .7z or .rar, a Nero image (.nrg: the installer reads none), a .bin without its .cue.
  const kBigCab = 50 << 20;
  const dirOf = (n) => (n.includes("/") ? n.slice(0, n.lastIndexOf("/")) : "");
  const under = (d) => (d ? d + "/" : "");
  function copiesIn(names, sizeOf = () => 0) {
    const low = new Set(names.map((n) => n.toLowerCase()));
    const depth = (n) => n.split("/").length;
    const order = (a, b) => depth(a) - depth(b) || (a < b ? -1 : 1);
    const cabOf = (hdr) => {
      const cab = names.find((n) => dirOf(n) === dirOf(hdr) && /(^|\/)data1\.cab$/i.test(n));
      return cab ? sizeOf(cab) : 0;
    };
    const movies = (d) => names.some((n) => n.toLowerCase().startsWith(under(d).toLowerCase() + "video/"));
    const copies = [], patches = [];
    for (const n of names.filter((x) => /(^|\/)mech3msg\.dll$/i.test(x)).sort(order))
      if (low.has((under(dirOf(n)) + "zbd/reader.zbd").toLowerCase())) copies.push({ kind: "game", root: dirOf(n) });
    for (const hdr of names.filter((n) => /(^|\/)data1\.hdr$/i.test(n)).sort(order)) {
      const cab = cabOf(hdr);
      if (cab > 0 && cab < kBigCab && !movies(dirOf(hdr))) patches.push(hdr);
      else copies.push({ kind: "disc", form: "folder", source: dirOf(hdr) });
    }
    for (const n of names.filter((x) => /\.cue$/i.test(x)).sort(order)) copies.push({ kind: "disc", form: "cue", source: n });
    for (const n of names.filter((x) => /\.(iso|img)$/i.test(x)).sort(order)) copies.push({ kind: "disc", form: "image", source: n });
    const patch = patches.sort((a, b) => cabOf(a) - cabOf(b) || order(a, b))[0];
    if (patch !== undefined) for (const c of copies) if (c.kind === "disc") c.patch = dirOf(patch);
    let why = null;
    if (!copies.length) {
      const has = (re) => names.some((n) => re.test(n));
      why = patches.length ? "patch" : has(/\.(7z|rar)$/i) ? "packed" : has(/\.nrg$/i) ? "nrg" : has(/\.bin$/i) ? "nocue" : null;
    }
    return { copies, why };
  }
  // Each cue sheet's tracks (its FILE lines) beside it, else {missing}; an image a cue names is that cue's own, no
  // copy apart.
  async function checkCues(found, all) {
    const low = new Map([...all.keys()].map((k) => [k.toLowerCase(), k]));
    const named = new Set();
    for (const c of found.copies) {
      if (c.form !== "cue") continue;
      let text = "";
      try {
        text = await (await all.get(c.source).getFile()).text();
      } catch (e) {
        c.missing = ["(the .cue could not be read)"];
        continue;
      }
      const missing = [];
      for (const m of text.matchAll(/^\s*FILE\s+(?:"([^"]+)"|(\S+))/gim)) {
        const f = (m[1] || m[2]).replace(/\\/g, "/").split("/").pop();
        const rel = low.get((under(dirOf(c.source)) + f).toLowerCase());
        if (rel) named.add(rel); else missing.push(f);
      }
      if (missing.length) c.missing = missing;
    }
    found.copies = found.copies.filter((c) => !(c.form === "image" && named.has(c.source)));
  }
  // A copy in words, for the choice and the log.
  const shown = (p) => p.split("#/").join(" › ");
  function copyName(c, label) {
    const at = c.kind === "game" ? c.root : c.source;
    const where = at ? `"${shown(at)}"` : label;
    return c.kind === "game" ? `${where}: MechWarrior 3, installed`
      : c.form === "cue" ? `${where}: the disc image (.cue and .bin)`
      : c.form === "image" ? `${where}: the disc image`
      : `${where}: the disc's files`;
  }
  function nothingSaid(why, label, n) {
    const said = {
      patch: `${label} has the official 1.2 patch, but not the game or the disc. Give the patch together with your disc image.`,
      packed: `${label} holds a disc image packed as .7z or .rar, which the page can't unpack. Unpack it first, then ` +
              "give what it unpacks to.",
      nrg: `${label} holds a Nero image (.nrg), which the page can't read. Convert it to an .iso first (most disc ` +
           "tools can), or give your installed game.",
      nocue: `${label} has a disc image's .bin without its .cue. Give the .cue and its .bin files together.`,
    }[why];
    return said || `No MechWarrior 3 in ${label}` + (n ? ` (${n.toLocaleString("en-US")} files looked through)` : "") +
                   `. The page looks for ${kLooked}.`;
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
  // The finished copy, or null; `ownOnly`: only one the in-place route made (installed from the disc, or copied from
  // a ZIP or loose files), marked with where it came from.
  async function copyComplete(ownOnly) {
    const d = await copyDir(false);
    if (!d) return null;
    try {
      const mark = await (await d.getFileHandle(kDone)).getFile();
      if (ownOnly && !JSON.parse(await mark.text()).from) return null;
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
  async function makeCopy(entries, progress, from) {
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
    const mark = { files: want.length, bytes: total, made: Date.now() };
    if (from) mark.from = from;
    await writeInto(root, kDone, new Blob([JSON.stringify(mark)]));
    return want.length;
  }
  // ?copyfrom=server (tests): the copy made from the test server's files, in place of the player's picked folder.
  async function entriesFromServer() {
    const list = await serverSource.manifest();
    return list.map(([rel, size]) => ({
      rel, size, blob: async () => (await fetch("game/" + rel.split("/").map(encodeURIComponent).join("/"))).blob(),
    }));
  }

  // The start box (docs/web-trial.md, The game folder): the big button for files, a plainer one for a folder, the
  // box a drop zone (the whole page takes a drop); what the page is doing while it looks, copies or installs; a
  // choice only when there is one.
  let mode = "";      // what the box shows: start, said (words, the buttons again), choose, busy; "" hidden
  let spent = false;  // an install ran and failed: picking again starts the page over
  let known = null;   // the remembered folder (in place)
  const kInstallNote = "Installs about 400 MB into this browser's private storage; nothing is sent anywhere.";
  const kCopyNote = "Copies about 400 MB (without the movies) into this browser's private storage once; nothing is " +
                    "sent anywhere.";
  function box(m, text, choices) {
    mode = m;
    $("folder").hidden = false;
    $("folder").dataset.mode = m;
    $("folder-say").textContent = text || "";
    const idle = m !== "busy";
    $("folder-start").hidden = !idle;
    $("folder-what").hidden = !idle;
    $("folder-busy").hidden = idle;
    $("folder-continue").hidden = !(idle && known);
    const list = $("folder-choices");
    list.replaceChildren(...(choices || []).map(([label, act]) => {
      const b = document.createElement("button");
      b.textContent = label;
      b.onclick = act;
      return b;
    }));
    list.hidden = !(choices && choices.length);
    if (idle && typeof page !== "undefined") page.status("Waiting for your game files");  // mw3-page.js
  }
  function busy(step, line, note) {
    if (mode !== "busy") box("busy", "");
    $("folder-step").textContent = step;
    $("folder-progress").textContent = line || "";
    $("folder-note").textContent = note || "";
    meter(null);
    if (typeof page !== "undefined") page.status(step.replace(/ \(.*/, ""));
  }
  function meter(f) {
    const m = $("folder-meter");
    if (f === null) m.removeAttribute("value");
    else m.value = Math.max(0, Math.min(1, f));
  }
  const mb = (n) => (n / 1048576).toFixed(0);
  const progressLine = (done, total) => {
    meter(total ? done / total : 0);
    $("folder-progress").textContent = `${Math.round(total ? (100 * done) / total : 0)}% · ${mb(done)} of ${mb(total)} MB`;
  };
  const hide = () => { mode = ""; $("folder").hidden = true; };

  const route = params.get("route") || (window.showDirectoryPicker ? "inplace" : "copy");
  // The source settled once: the box hidden unless the install keeps it.
  let settle = null, settledYet = false;
  const settled = new Promise((ok) => { settle = ok; });
  function use(source, keepBox) {
    if (settledYet) return;
    settledYet = true;
    if (!keepBox) hide();
    settle(source);
  }
  async function copySource(dir) {
    try { localStorage.setItem(kLastUse, String(Date.now())); } catch (e) { /* blocked */ }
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
  const staged = { n: 0, bytes: 0, chain: Promise.resolve(), error: null, watching: false };
  const kPatchDir = "#patch";
  // The disc found: what install_from_disc reads mounted at /src (a cue sheet's folder, an image alone, the disc's
  // folder; the patch's own files apart at /src/#patch, so the patch importer, which reads every cabinet and ZIP
  // under the folder it is given, sees the patch and nothing of the disc), and the game started on it.
  function install(c, all) {
    const keep = c.form === "folder" ? (rel) => !c.source || rel.startsWith(c.source + "/")
               : c.form === "cue" ? (rel) => dirOf(rel) === dirOf(c.source) : (rel) => rel === c.source;
    const files = new Map([...all].filter(([rel]) => keep(rel)));
    if (c.patch !== undefined) {
      const at = under(c.patch);
      for (const [rel, h] of all) {
        const name = rel.slice(at.length);
        if (rel.startsWith(at) && name && !name.includes("/")) files.set(kPatchDir + "/" + name, h);
      }
    }
    const src = (rel) => "/src" + (rel ? "/" + rel : "");
    Module.mw3Install = { source: src(c.source), patch: c.patch !== undefined ? src(kPatchDir) : "" };
    installing = true;
    busy("Installing from the disc", "Starting the installer…",
         kInstallNote + (c.patch !== undefined ? " The official 1.2 patch goes in too." : ""));
    use(handleSource(files, "disc", "the disc", "/src/"), true);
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
    staged.bytes += size;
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
      busy("Installed", `${files} files, ${mb(bytes)} MB` +
           (report.warnings && report.warnings.length ? ` (${report.warnings.length} notes in the log)` : "") +
           ". Starting the game.");
      meter(1);
      setTimeout(() => location.reload(), 1500);
    } else {
      say("trial: the install: " + report.summary + "\n" + (report.detail || ""));  // the log, for the console
      spent = true;  // the game has run its install: a new pick starts the page over
      box("said", report.summary);
    }
    return ok;
  }
  function installProgress(stageName, fraction, message) {
    if (mode !== "busy") box("busy", "");
    $("folder-step").textContent = "Installing: " + stageName;
    meter(fraction);
    $("folder-progress").textContent = `${Math.round(fraction * 100)}% · ${mb(staged.bytes)} MB written` +
                                       (message ? ` · ${message}` : "");
  }
  let note = "";

  // The source, once known: begun as the page opens (begin, from mw3-page.js), before the game's own script has
  // loaded, so the box is up at once; the game's preRun waits on it (choose). The test server's listing is asked for
  // only where the test server runs (this machine); a published page never fetches it.
  let started = false, installing = false;
  const local = /^(127\.0\.0\.1|localhost|\[::1\])$/.test(location.hostname);
  function begin() {
    if (!started) started = true, start();
    return settled;
  }
  async function choose() {
    const s = await begin();
    if (installing) watchInstall(Module.FS);  // the install's files kept as written (the game's FS now exists)
    return s;
  }
  async function start() {
    if (local && params.get("source") !== "folder") {
      try {
        const r = await fetch("game-manifest.json");
        if (r.ok) {
          served = await r.json();
          return use(serverSource);
        }
      } catch (e) { /* no test server: the player's files */ }
    }
    wire();
    // What is known without the player (the site's storage, the remembered folder) is looked at first, briefly:
    // the box waits for it at most 300 ms, so it neither flashes up for a player whose copy is there nor waits on
    // a slow storage.
    const checks = (async () => {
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
      const have = await copyComplete(route === "inplace");
      if (have) return use(await copySource(have)), true;
      if (route === "inplace") {
        known = await remembered().catch(() => null);
        if (known) {
          $("folder-continue").textContent = `Continue with "${known.name}"`;
          let allowed = "";
          try { allowed = await known.queryPermission({ mode: "read" }); } catch (e) { /* asked below */ }
          if (allowed === "granted") return take({ dir: known, top: known }), true;
        }
      }
      return false;
    })();
    const quick = await Promise.race([checks, new Promise((ok) => setTimeout(() => ok("slow"), 300))]);
    if (quick !== true && !settledYet && !mode) box("start", note);
    if (quick === "slow" && (await checks) === false && mode === "start") box("start", note);  // its Continue now
  }

  function wire() {
    $("folder-files").onclick = pickFiles;
    $("folder-pick").onclick = pickFolder;
    $("folder-continue").onclick = async () => {
      if (spent) return location.reload();
      let allowed = "";
      try { allowed = await known.requestPermission({ mode: "read" }); } catch (e) { /* not allowed */ }
      if (allowed === "granted") take({ dir: known, top: known });
      else box("said", note + "The browser did not allow the folder. Pick it again, or pick the files themselves.");
    };
    $("files-input").onchange = () => {
      const files = [...$("files-input").files];
      $("files-input").value = "";
      if (files.length) take({ files });
    };
    $("folder-input").onchange = () => {
      const files = [...$("folder-input").files];
      $("folder-input").value = "";
      if (files.length) take({ files });
      else box("said", note + "That folder looked empty to the browser. Pick the files themselves with the big button.");
    };
    wireDrop();
  }
  // The big button: several files at once (a .zip, an .iso, a .cue with its .bin files), read where they are.
  async function pickFiles() {
    if (spent) return location.reload();
    if (route === "inplace" && typeof window.showOpenFilePicker === "function") {
      let handles;
      try {
        handles = await window.showOpenFilePicker({ multiple: true, id: "mw3files" });
      } catch (e) {
        if (e && e.name !== "AbortError") box("said", note + `The browser would not open its file picker (${e.message || e}).`);
        return;  // closed
      }
      return take({ handles });
    }
    $("files-input").click();
  }
  // "Or pick a folder": the installed game, or a folder holding any of the above.
  async function pickFolder() {
    if (spent) return location.reload();
    if (route !== "inplace") {
      if (params.get("copyfrom") === "server") return copyFromServer();
      return $("folder-input").click();
    }
    let h;
    try {
      if (params.get("pickfrom") === "opfs") {  // tests: a folder in OPFS handed over as if picked ("." its top)
        const top = await opfs(), dir = params.get("pickdir") || ".";
        h = dir === "." ? top : await top.getDirectoryHandle(dir);
      } else {
        h = await window.showDirectoryPicker({ id: "mw3", mode: "read" });
      }
    } catch (e) {
      // Closed, or a folder the browser keeps from pages (Chrome: the home folder, Desktop, Downloads and the like
      // say "can't open this folder", and the picker ends as if closed).
      box("said", note + (e && e.name === "AbortError"
        ? "No folder was picked. If the browser said it can't open that folder: browsers keep some folders (your home " +
          "folder, Desktop, Downloads) from pages. Pick the files themselves with the big button instead, or a folder inside."
        : `The browser would not let the page read that folder (${e.message || e}). Pick the files themselves with the ` +
          "big button instead, or a folder inside it."));
      return;
    }
    take({ dir: h, top: h });
  }
  // ?copyfrom=server (tests): the copy made from the test server's files, as from a picked folder.
  async function copyFromServer() {
    busy("Copying the game into this browser", "", kCopyNote);
    try {
      await makeCopy(await entriesFromServer(), progressLine);
      use(await copySource(await copyComplete()));
    } catch (e) {
      await dropCopy();
      box("said", `The copy failed (${e.message || e}); nothing was kept. The browser may be short of space.`);
    }
  }

  // A drop anywhere on the page, while the box asks: Chrome's handles (read in place), else the entries of what was
  // dropped (Firefox, Safari: a folder walked), else its files. The items are read in the drop event itself (the
  // browser empties them after); a drop is never let through to open the file in place of the page.
  const accepting = () => mode === "start" || mode === "said" || mode === "choose";
  function wireDrop() {
    const over = (e) => {
      e.preventDefault();
      e.dataTransfer.dropEffect = accepting() ? "copy" : "none";
      if (accepting()) $("folder").classList.add("dragging");
    };
    addEventListener("dragenter", over);
    addEventListener("dragover", over);
    addEventListener("dragleave", (e) => { if (!e.relatedTarget) $("folder").classList.remove("dragging"); });
    addEventListener("drop", (e) => {
      e.preventDefault();
      $("folder").classList.remove("dragging");
      if (!accepting()) return;
      const items = [...(e.dataTransfer.items || [])].filter((i) => i.kind === "file");
      const handles = route === "inplace" && items.length && typeof items[0].getAsFileSystemHandle === "function"
        ? items.map((i) => i.getAsFileSystemHandle().catch(() => null)) : null;
      const entries = items.map((i) => (typeof i.webkitGetAsEntry === "function" ? i.webkitGetAsEntry() : null));
      takeDrop(handles, entries, [...(e.dataTransfer.files || [])]);
    });
  }
  async function takeDrop(handles, entries, files) {
    const hs = handles ? (await Promise.all(handles)).filter(Boolean) : [];
    if (hs.length && hs.length === (handles || []).length) {
      return take(hs.length === 1 && hs[0].kind === "directory" ? { dir: hs[0], top: hs[0] } : { handles: hs });
    }
    const es = entries.filter(Boolean);
    if (es.length && es.length === entries.length) {
      return take(es.length === 1 && es[0].isDirectory ? { entryDir: es[0] } : { entries: es });
    }
    if (files.length) return take({ files });
  }

  // What was given, looked through: a folder (a handle, or a dropped folder's entries), several files or folders,
  // or the picker's Files (their paths under a picked folder, or each alone). Each file a handle or {size, getFile}.
  const kDeep = 6;  // folders deeper than this are not looked in
  const kOurs = new Set(["mw3-install-stage", "mw3-zip-stage"]);  // the site's staging (tests pick its top)
  const fileItem = (f) => ({ size: f.size, getFile: async () => f });
  const isHandle = (h) => typeof FileSystemFileHandle !== "undefined" && h instanceof FileSystemFileHandle;
  async function walkInto(out, dir, prefix, count, depth = 0) {
    for await (const [name, h] of dir.entries()) {
      if (h.kind === "directory") {
        if (depth < kDeep && !name.startsWith(".") && !kOurs.has(name)) await walkInto(out, h, prefix + name + "/", count, depth + 1);
      } else {
        out.set(prefix + name, h);
        count();
      }
    }
  }
  const fileOf = (e) => new Promise((ok, no) => e.file(ok, no));
  const readAll = (dir) => new Promise((ok, no) => {
    const r = dir.createReader(), got = [];
    const more = () => r.readEntries((b) => (b.length ? (got.push(...b), more()) : ok(got)), no);
    more();
  });
  async function entriesInto(out, dir, prefix, count, depth = 0) {
    for (const e of await readAll(dir)) {
      if (e.isDirectory) {
        if (depth < kDeep && !e.name.startsWith(".")) await entriesInto(out, e, prefix + e.name + "/", count, depth + 1);
      } else {
        out.set(prefix + e.name, fileItem(await fileOf(e)));
        count();
      }
    }
  }
  async function take(g) {
    if (spent) return location.reload();
    if (mode === "busy") return;
    const named = (x) => `"${x}"`;
    const list = g.handles || g.entries;
    const folder = g.files && g.files.some((f) => f.webkitRelativePath);
    const label = g.dir ? named(g.dir.name || "the folder") : g.entryDir ? named(g.entryDir.name)
      : list ? (list.length === 1 ? named(list[0].name) : `the ${list.length} things given`)
      : folder ? named(g.files[0].webkitRelativePath.split("/")[0])
      : g.files.length === 1 ? named(g.files[0].name) : `the ${g.files.length} files picked`;
    let all = new Map(), n = 0, t = 0;
    const tell = () => { $("folder-step").textContent = `Looking through ${label}… (${n.toLocaleString("en-US")} ${n === 1 ? "file" : "files"})`; };
    const count = () => {
      n++;
      if (performance.now() - t > 100) t = performance.now(), tell();
    };
    try {
      busy("", "", "");
      tell();
      if (g.dir) await walkInto(all, g.dir, "", count);
      else if (g.entryDir) await entriesInto(all, g.entryDir, "", count);
      else if (g.handles) {
        for (const h of g.handles) {
          if (h.kind === "directory") await walkInto(all, h, h.name + "/", count);
          else all.set(h.name, h), count();
        }
      } else if (g.entries) {
        for (const e of g.entries) {
          if (e.isDirectory) await entriesInto(all, e, e.name + "/", count);
          else all.set(e.name, fileItem(await fileOf(e))), count();
        }
      } else {
        for (const f of g.files) all.set(folder ? f.webkitRelativePath.split("/").slice(1).join("/") : f.name, fileItem(f)), count();
      }
      tell();
      const zips = [...all.keys()].filter((k) => /\.zip$/i.test(k)).length;
      if (zips) {
        $("folder-step").textContent = `Looking inside ${zips === 1 ? "the .zip" : zips + " .zip files"}…`;
        all = await withZips(all);
      }
      const sizes = new Map();
      for (const [rel, h] of all) if (/(^|\/)data1\.cab$/i.test(rel)) sizes.set(rel, h.size !== undefined ? h.size : (await h.getFile()).size);
      const found = copiesIn([...all.keys()], (x) => sizes.get(x) || 0);
      await checkCues(found, all);
      const usable = found.copies.filter((c) => !c.missing);
      say(`trial: ${label}: ${n} files; ${usable.length ? usable.map((c) => copyName(c, label)).join("; ") : "no copy"}`);
      if (usable.length === 1) return go(usable[0], all, g.top || null, label);
      if (usable.length > 1) {
        return box("choose", `${label} holds ${usable.length} copies of MechWarrior 3. Which one?`,
                   usable.map((c) => [copyName(c, label), () => mode === "choose" && go(c, all, g.top || null, label)]));
      }
      const alone = found.copies.find((c) => c.missing);
      if (alone) {
        return box("said", `${named(shown(alone.source))} needs its .bin ${alone.missing.length > 1 ? "files" : "file"} ` +
                           `(${alone.missing.join(", ")}). Pick the .cue and its .bin files together (select all of ` +
                           "them), or the folder that holds them.");
      }
      box("said", nothingSaid(found.why, label, n));
    } catch (e) {
      say(`trial: ${label}: ${e.message || e}`);
      box("said", `The browser would not let the page read ${label} (${e.message || e}). Pick the files themselves ` +
                  "with the big button instead, or a folder inside it.");
    }
  }
  // The one copy (or the one chosen), straight on: an installed game read in place where it can be (a folder the
  // in-place route was given), else copied into the site's storage; a disc installed.
  async function go(c, all, top, label) {
    const found = `Found ${copyName(c, label)}.`;
    if (c.kind === "disc") {
      install(c, all);
      $("folder-say").textContent = found;
      return;
    }
    const at = under(c.root), sub = new Map();
    for (const [rel, h] of all) {
      if (!rel.startsWith(at) || (rel.includes("#/") && !at.includes("#/"))) continue;  // another ZIP's entries
      sub.set(rel.slice(at.length), h);
    }
    if (route === "inplace" && top && [...sub.values()].every(isHandle)) {
      await remembered(top).catch(() => {});
      return use(handleSource(sub, "inplace", top.name));
    }
    busy("Copying the game into this browser", "", kCopyNote);
    $("folder-say").textContent = found;
    try {
      const entries = [];
      for (const [rel, h] of sub) {
        if (kSkip.has(rel.split("/")[0].toLowerCase())) continue;
        entries.push({ rel, size: h.size !== undefined ? h.size : (await h.getFile()).size, blob: () => h.getFile() });
      }
      await makeCopy(entries, progressLine, route === "inplace" ? "copy" : "");
      await dropZipStage();
      use(await copySource(await copyComplete()));
    } catch (e) {
      await dropCopy();
      box("said", `The copy failed (${e.message || e}); nothing was kept. The browser may be short of space.`);
    }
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

  const api = { begin, choose, removeGameFiles, route, copyComplete, pickedFiles: (files) => take({ files }), copiesIn,
                backedSize: (path) => { const n = backedNode(path); return n ? n.mw3Back.size : -1; },
                readBacked, finishInstall, installProgress };
  return api;
})();
