#!/usr/bin/env python3
"""The browser build's sound against the native mixer's (docs/web-trial.md,
Sound).

The native mixer plays a game sound with no device (mw3soundcheck --mix-to,
44.1 kHz stereo float); the browser build plays the same sound through the
same mixer, SDL's stream and Web Audio (?soundcheck=), and the page's tap
keeps what reaches Web Audio. Checked by the samples, never by ear: Chrome
runs headless and muted.

The two are compared after the native one is resampled to the browser's
rate and both are lined up at their first sound:
- the sounding length agrees within 25 ms;
- each channel's level (RMS) within 5%;
- each channel's correlation at least 0.98, and each of Web Audio's
  2048-frame buffers at least 0.99 under the same alignment (a jump between
  buffers fails it),
both filtered below 10 kHz first (the sounds are 22 kHz recordings; above
that are the mixer's stair-step images, which the two resamplers treat
differently).

Then the music: a made-up test tone (one second, 440 Hz left at 0.5, 660 Hz
right at 0.25; never a game track) served as music/track02.wav and played
through the browser's music player (?musiccheck=) at auxSetVolume 0x8000,
paused at 300 ms for 200 ms, turned down to 0x4000 at 800 ms. The music's
own tap must show one second of tone in all with a gap of about 200 ms, each
channel at its frequency, at half its level before the pause and a quarter in
its last 200 ms, and the end must reach the pump as MCI's notify did.

  test_sound_web.py --native <build dir> --web <build-web dir> --game <MW3 folder> --work <scratch dir> [--sounds a,b]

The game files stay on this machine: the test server listens on 127.0.0.1 only.
"""
import argparse
import math
import os
import shutil
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.join(HERE, "..", "..", "tools", "web_trial")
SOUNDS = ["menu_select,MENU", "arrow_rollover,MENU", "com_success,common"]  # a click, one at VOLUME 0.7, a longer comm sound
PORT = 8773
QUIET = 1e-4


def read_float_wav(path):
    with open(path, "rb") as f:
        d = f.read()
    if d[:4] != b"RIFF" or d[8:12] != b"WAVE":
        raise ValueError(f"{path}: not a WAV")
    at, fmt, data = 12, None, None
    while at + 8 <= len(d):
        tag, n = d[at:at + 4], struct.unpack_from("<I", d, at + 4)[0]
        if tag == b"fmt ":
            fmt = struct.unpack_from("<HHIIHH", d, at + 8)
        elif tag == b"data":
            data = d[at + 8:at + 8 + n]
        at += 8 + n + (n & 1)
    if not fmt or fmt[0] != 3 or fmt[1] != 2 or fmt[5] != 32:
        raise ValueError(f"{path}: not stereo float")
    v = struct.unpack(f"<{len(data) // 4}f", data)
    return fmt[2], list(v[0::2]), list(v[1::2])


def sounding(left, right):
    loud = [i for i in range(len(left)) if abs(left[i]) > QUIET or abs(right[i]) > QUIET]
    return (loud[0], loud[-1] + 1) if loud else (0, 0)


def resample(x, src, dst, shift=0.0):
    """x at `src` Hz to `dst` Hz by straight lines, starting `shift` of an output sample late."""
    n = int(len(x) * dst / src)
    out = []
    for i in range(n):
        t = (i + shift) * src / dst
        k = int(t)
        f = t - k
        a = x[k] if k < len(x) else 0.0
        b = x[k + 1] if k + 1 < len(x) else 0.0
        out.append(a + (b - a) * f)
    return out


def lowpass(x, rate, cutoff=10000.0, taps=63):
    """A windowed-sinc low-pass (Hann), the same length out as in."""
    fc, h = cutoff / rate, []
    m = taps // 2
    for i in range(taps):
        k = i - m
        sinc = 2 * fc if k == 0 else math.sin(2 * math.pi * fc * k) / (math.pi * k)
        h.append(sinc * (0.5 - 0.5 * math.cos(2 * math.pi * i / (taps - 1))))
    g = sum(h)
    h = [v / g for v in h]
    n = len(x)
    return [sum(h[j] * x[i + j - m] for j in range(taps) if 0 <= i + j - m < n) for i in range(n)]


def rms(x):
    return math.sqrt(sum(v * v for v in x) / len(x)) if x else 0.0


def corr(a, b):
    n = min(len(a), len(b))
    sab = sum(a[i] * b[i] for i in range(n))
    sa = math.sqrt(sum(a[i] * a[i] for i in range(n)))
    sb = math.sqrt(sum(b[i] * b[i] for i in range(n)))
    return sab / (sa * sb) if sa and sb else 0.0


def compare(native_path, web_path):
    nr, nl, nrr = read_float_wav(native_path)
    wr, wl, wrr = read_float_wav(web_path)
    n0, n1 = sounding(nl, nrr)
    w0, w1 = sounding(wl, wrr)
    if n1 == n0 or w1 == w0:
        return {"ok": False, "why": "silent" + (" (native)" if n1 == n0 else " (web)")}
    # Where the browser's first sound lines up: SDL's resampler delays it a few samples, and where the sound
    # starts against its 44.1-to-48 kHz steps puts it a fraction of a sample off. Whole samples first, then
    # eighths of one round the best.
    # The game's sounds are 22 kHz recordings; the mixer's nearest-frame steps add images above 11 kHz that
    # SDL's resampler and these straight lines treat differently. Both sides are compared below 10 kHz.
    left, right = lowpass(nl[n0:n1], nr), lowpass(nrr[n0:n1], nr)
    pad = 2400  # the browser's side filtered with some lead and tail round its sound
    a0, a1 = max(0, w0 - pad), min(len(wl), w1 + pad)
    wl = [0.0] * a0 + lowpass(wl[a0:a1], wr) + [0.0] * (len(wl) - a1)
    wrr = [0.0] * a0 + lowpass(wrr[a0:a1], wr) + [0.0] * (len(wrr) - a1)
    nl, nrr = resample(left, nr, wr), resample(right, nr, wr)
    best = None
    for lag in range(-24, 25):
        s = w0 + lag
        if s >= 0:
            c = corr(nl, wl[s:s + len(nl)]) + corr(nrr, wrr[s:s + len(nrr)])
            if best is None or c > best[0]:
                best = (c, s, 0.0)
    for s in (best[1] - 1, best[1]):
        for k in range(1, 8):
            fl, fr = resample(left, nr, wr, -k / 8), resample(right, nr, wr, -k / 8)
            if s >= 0:
                c = corr(fl, wl[s:s + len(fl)]) + corr(fr, wrr[s:s + len(fr)])
                if c > best[0]:
                    best = (c, s, -k / 8)
    s = best[1]
    if best[2]:
        nl, nrr = resample(left, nr, wr, best[2]), resample(right, nr, wr, best[2])
    wl, wrr = wl[s:s + len(nl)], wrr[s:s + len(nrr)]
    r = {
        "native_ms": round(1000 * (n1 - n0) / nr, 1),
        "web_ms": round(1000 * (w1 - w0) / wr, 1),
        "rate": wr,
        "offset": round(s - w0 + best[2], 3),
        "level": [round(rms(wl) / rms(nl), 3), round(rms(wrr) / rms(nrr), 3)],
        "corr": [round(corr(nl, wl), 4), round(corr(nrr, wrr), 4)],
    }
    # Each of Web Audio's 2048-frame buffers under the one alignment: a jump between buffers (the sound
    # shifted or cut) shows in a buffer's own correlation even when the whole sound's still looks close.
    blocks = []
    for b in range((s // 2048) * 2048, s + len(nl), 2048):
        lo, hi = max(b, s) - s, min(b + 2048, s + len(nl)) - s
        if hi - lo >= 256 and rms(nl[lo:hi]) > 1e-3:
            blocks.append(corr(nl[lo:hi], wl[lo:hi]))
    r["worst_block"] = round(min(blocks), 4) if blocks else None
    r["ok"] = (abs(r["native_ms"] - r["web_ms"]) <= 25 and all(0.95 <= v <= 1.05 for v in r["level"])
               and all(v >= 0.98 for v in r["corr"]) and (r["worst_block"] or 0) >= 0.99)
    return r


def write_tone(path, rate=44100, secs=1.0):
    n = int(rate * secs)
    frames = bytearray()
    for i in range(n):
        frames += struct.pack("<hh", int(16384 * math.sin(2 * math.pi * 440 * i / rate)),
                              int(8192 * math.sin(2 * math.pi * 660 * i / rate)))
    with open(path, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", 36 + len(frames)) + b"WAVEfmt " +
                struct.pack("<IHHIIHH", 16, 1, 2, rate, rate * 4, 4, 16) + b"data" + struct.pack("<I", len(frames)) + frames)


def check_music(path, result):
    rate, left, right = read_float_wav(path)
    block = rate // 100  # 10 ms
    on = [rms(left[i:i + block]) > 0.02 for i in range(0, len(left) - block, block)]
    first = on.index(True) if True in on else 0
    last = len(on) - 1 - on[::-1].index(True) if True in on else 0
    sounding = sum(on) * 10
    gaps, run = [], 0
    for b in on[first:last + 1]:
        if b:
            if run:
                gaps.append(run * 10)
            run = 0
        else:
            run += 1
    tone_l = [v for k, b in enumerate(on) if b for v in left[k * block:(k + 1) * block]]
    tone_r = [v for k, b in enumerate(on) if b for v in right[k * block:(k + 1) * block]]
    # The longest unbroken run of tone, for the frequency: rising zero crossings from its first to its last.
    best, start = (0, 0), None
    for k, b in enumerate(on + [False]):
        if b and start is None:
            start = k
        elif not b and start is not None:
            best = max(best, (k - start, start))
            start = None
    run_lo, run_hi = (best[1] + 1) * block, (best[1] + best[0] - 1) * block

    def hz(x):
        ups = [i for i in range(run_lo + 1, run_hi) if x[i - 1] < 0 <= x[i]]
        return (len(ups) - 1) * rate / (ups[-1] - ups[0]) if len(ups) > 1 else 0.0
    r = {
        "ended": result.get("ended"), "ended_ms": result.get("ended_ms"), "tone_ms": sounding, "gaps_ms": gaps,
        "hz": [round(hz(left), 1), round(hz(right), 1)],
    }
    # Before the pause at half gain; the last 200 ms of tone at a quarter.
    gap_at = first + on[first:].index(False)
    head = (first + 1) * block, gap_at * block - block
    tail = (last - 19) * block, last * block
    r["level"] = [round(rms(left[head[0]:head[1]]) / (0.25 / math.sqrt(2)), 3),
                  round(rms(right[head[0]:head[1]]) / (0.125 / math.sqrt(2)), 3)]
    r["level_after"] = [round(rms(left[tail[0]:tail[1]]) / (0.125 / math.sqrt(2)), 3),
                        round(rms(right[tail[0]:tail[1]]) / (0.0625 / math.sqrt(2)), 3)]
    r["ok"] = (r["ended"] is True and abs(sounding - 1000) <= 40 and len(gaps) == 1 and 150 <= gaps[0] <= 260
               and abs(r["hz"][0] - 440) <= 2 and abs(r["hz"][1] - 660) <= 2
               and all(0.95 <= v <= 1.05 for v in r["level"] + r["level_after"])
               and 1050 <= (r["ended_ms"] or 0) <= 1500)
    return r


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--native", required=True)
    ap.add_argument("--web", required=True)
    ap.add_argument("--game", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--sounds", default=";".join(SOUNDS))
    ap.add_argument("--chrome")
    a = ap.parse_args()
    work = os.path.abspath(a.work)
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    bad = 0
    sounds = [s for s in a.sounds.split(";") if s]
    for k, spec in enumerate(sounds):
        name, _, sset = spec.partition(",")
        sset = sset or "MENU"
        out = os.path.join(work, str(k))
        os.makedirs(out)
        native = os.path.join(out, "native.wav")
        r = subprocess.run([os.path.join(a.native, "mw3soundcheck"), "--mix-to", native, name, sset, "2"],
                           capture_output=True, text=True, timeout=120, env=dict(os.environ, SDL_AUDIO_DRIVER="dummy"))
        if r.returncode != 0 or not os.path.exists(native):
            print(f"FAIL {spec}: the native mix ({r.stdout.strip()} {r.stderr.strip()})")
            bad += 1
            continue
        server = subprocess.Popen([sys.executable, os.path.join(TOOLS, "serve.py"), "--page", os.path.join(a.web, "web"),
                                   "--game", a.game, "--out", out, "--skip", "video", "--port", str(PORT)],
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            time.sleep(1.0)
            cmd = [sys.executable, os.path.join(TOOLS, "run_chrome.py"),
                   f"http://127.0.0.1:{PORT}/mech3/index.html?soundcheck={name},{sset}", out, "60"]
            if a.chrome:
                cmd += ["--chrome", a.chrome]
            subprocess.run(cmd, capture_output=True, text=True, timeout=120)
        finally:
            server.terminate()
            server.wait(10)
        web = os.path.join(out, "sound.wav")
        if not os.path.exists(web):
            print(f"FAIL {spec}: the browser sent no capture")
            bad += 1
            continue
        c = compare(native, web)
        bad += not c["ok"]
        print(f"{'ok  ' if c['ok'] else 'FAIL'} {spec}: {c}")
    print(f"{len(sounds) - bad} of {len(sounds)} sounds match")

    out = os.path.join(work, "music")
    os.makedirs(out)
    tone = os.path.join(out, "tone.wav")
    write_tone(tone)
    server = subprocess.Popen([sys.executable, os.path.join(TOOLS, "serve.py"), "--page", os.path.join(a.web, "web"),
                               "--game", a.game, "--out", out, "--skip", "video", "--port", str(PORT),
                               "--extra", f"music/track02.wav={tone}"],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        time.sleep(1.0)
        cmd = [sys.executable, os.path.join(TOOLS, "run_chrome.py"),
               f"http://127.0.0.1:{PORT}/mech3/index.html?musiccheck=music/track02.wav", out, "60"]
        if a.chrome:
            cmd += ["--chrome", a.chrome]
        subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    finally:
        server.terminate()
        server.wait(10)
    try:
        import json
        with open(os.path.join(out, "result.json")) as f:
            result = json.load(f)
        m = check_music(os.path.join(out, "music.wav"), result)
    except (OSError, ValueError) as e:
        m = {"ok": False, "why": str(e)}
    bad += not m["ok"]
    print(f"{'ok  ' if m['ok'] else 'FAIL'} music (test tone): {m}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
