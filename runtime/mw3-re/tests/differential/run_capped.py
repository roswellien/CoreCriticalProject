#!/usr/bin/env python3
"""Run a test with a memory cap and a wall-clock limit.

    python3 tests/differential/run_capped.py [--mem-gb 4] [--secs 1800] [--log FILE] -- cmd args...

macOS does not enforce `ulimit -v`, so this polls the child's resident size
(ps) twice a second and kills its process group past either limit. With
--log, the size is written every 10 s, to see where a run grows. Exit code:
the child's (128 + N when signal N killed it), or 124 on timeout, 125 over
the memory cap. Ctrl+C, SIGTERM or SIGHUP to the wrapper kill the child's
group too, and anything the child leaves in its group is killed at the end.
A killed child is waited for WAIT_SECS: macOS can leave a crashed process stuck
exiting, where no signal ends it. The wrapper then says so, with its pid, and
exits with the same code (124, 125 or 130).
"""
import os
import signal
import subprocess
import sys
import time


WAIT_SECS = 10.0


def rss_kb(pid):
    out = subprocess.run(['ps', '-o', 'rss=', '-g', str(os.getpgid(pid))], capture_output=True, text=True).stdout
    return sum(int(x) for x in out.split() if x.isdigit())


def exiting(pid):
    """macOS: the process is on its way out already (ps state E)"""
    return 'E' in subprocess.run(['ps', '-o', 'stat=', '-p', str(pid)], capture_output=True, text=True).stdout


def end(child):
    """Kills the child and its group; False when it is still there after WAIT_SECS"""
    crashed = child.poll() is None and exiting(child.pid)
    try:
        os.killpg(child.pid, signal.SIGKILL)
    except (ProcessLookupError, PermissionError):
        pass
    try:
        child.wait(timeout=WAIT_SECS)
        return True
    except subprocess.TimeoutExpired:
        print(f'run_capped: pid {child.pid} is stuck exiting, needs a reboot'
              + (' (it was exiting before it was killed: the test crashed or ended by itself)' if crashed else ''),
              file=sys.stderr, flush=True)
        return False


def stop(signum, frame):
    raise KeyboardInterrupt


def main():
    argv = sys.argv[1:]
    mem_gb, secs, log = 4.0, 1800.0, None
    while argv and argv[0] != '--':
        flag, val = argv[0], argv[1]
        argv = argv[2:]
        if flag == '--mem-gb':
            mem_gb = float(val)
        elif flag == '--secs':
            secs = float(val)
        elif flag == '--log':
            log = open(val, 'a')
    cmd = argv[1:]
    for sig in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(sig, stop)
    child = subprocess.Popen(cmd, start_new_session=True)
    started = time.time()
    try:
        code, t0, peak = watch(child, mem_gb, secs, log)
    except KeyboardInterrupt:
        code, t0, peak = 130, started, 0
        print('run_capped: interrupted, killing the test', file=sys.stderr, flush=True)
    finally:
        end(child)
    if code < 0:
        code = 128 - code
    print(f'run_capped: exit {code}, {time.time() - t0:.0f} s, peak {peak / 1048576:.2f} GB', file=sys.stderr)
    return code


def watch(child, mem_gb, secs, log):
    t0 = last_log = time.time()
    peak = 0
    code = None
    while code is None:
        time.sleep(0.5)
        code = child.poll()
        if code is not None:
            break
        try:
            kb = rss_kb(child.pid)
        except (ProcessLookupError, OSError):
            continue
        peak = max(peak, kb)
        now = time.time()
        if log and now - last_log >= 10:
            print(f'{now - t0:7.0f}s rss {kb / 1048576:.2f} GB', file=log, flush=True)
            last_log = now
        why = 125 if kb > mem_gb * 1048576 else 124 if now - t0 > secs else None
        if why:
            print(f'run_capped: killed ({"memory" if why == 125 else "time"}: {kb / 1048576:.2f} GB, '
                  f'{now - t0:.0f} s)', file=sys.stderr, flush=True)
            code = why  # main kills it
    return code, t0, peak


if __name__ == '__main__':
    sys.exit(main())
