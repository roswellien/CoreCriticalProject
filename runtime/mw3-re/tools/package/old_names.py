"""Byte copies of a release's files under the old names released copies still ask for (tools/package/old_names.txt;
docs/release.md, Old names). Run on a release folder before tools/package/sums.py, so SHA256SUMS lists both names.
A Mac disk image is the exception (2026-11-28): the new one holds the game's folder, which released kits' updates can't
take, so its old name is its own flat image of the same signed app (tools/macos/make_app.sh), never copied here; the
check asks only that it is there and listed.

Each file takes the line with the longest new prefix it starts with (and the suffix it ends with, when the line has one),
so "Mech3- MW3-alone-" never copies a "Mech3-PM-" file. A line with a suffix is for that kind of file. The check asks
for every line of each platform the folder holds a file of (each platform's folder holds its own; a Windows folder with
a zip and no Setup is caught), and skips, saying so, the lines of a platform or a program with no file there (a run
without the Remake). Tests: tools/package/test_old_names.py.

    python3 -I tools/package/old_names.py <folder>          make the copies
    python3 -I tools/package/old_names.py --check <folder>  after sums.py: every new name has its old-name copy, the
                                                            same bytes, both listed in SHA256SUMS (exit 1 otherwise)
"""
import hashlib
import pathlib
import shutil
import sys


def digest(p):
    h = hashlib.sha256()
    with p.open('rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def pairs(list_file):
    """(new prefix, old prefix, suffix or '') per line."""
    out = []
    for line in list_file.read_text(encoding='utf-8').splitlines():
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        parts = line.split()
        if len(parts) not in (2, 3):
            sys.exit(f'old_names.txt: "{line}" is not <new prefix> <old prefix> [suffix]')
        out.append((parts[0], parts[1], parts[2] if len(parts) == 3 else ''))
    return out


def line_of(name, lines):
    """The line a file name takes: the longest new prefix it starts with, its suffix too; None for no line."""
    fits = [ln for ln in lines if name.startswith(ln[0]) and name.endswith(ln[2])]
    return max(fits, key=lambda ln: (len(ln[0]), len(ln[2])), default=None)


def files_of(folder, ln, lines):
    """The folder's files that take this line."""
    return sorted(p for p in folder.iterdir() if p.is_file() and line_of(p.name, lines) == ln)


# The platform a suffix is for; a line with no suffix is every platform's.
PLATFORMS = (('-win64.zip', 'windows'), ('.exe', 'windows'), ('-mac.dmg', 'mac'), ('.AppImage', 'linux'))


def platform_of(name):
    return next((p for end, p in PLATFORMS if name.endswith(end)), '')


def program_of(prefix):
    """The program a line's new prefix is for: "Mech3-PM-Setup-v" and "Mech3-PM-v" are both "Mech3-PM"."""
    return prefix.replace('Setup-', '').rstrip('v').rstrip('-')


def own_image(name):
    """An old name built as its own image, not a byte copy (the Mac's)."""
    return name.endswith('-mac.dmg')


def check(folder):
    sums = {}
    listed = folder / 'SHA256SUMS'
    if listed.is_file():
        for line in listed.read_text(encoding='utf-8').splitlines():
            if '  ' in line:
                h, n = line.split('  ', 1)
                sums[n] = h
    bad = []
    # No launcher here (2026-11-29): only the hub's release carries launchers; launchers in MW3 1.8.x look for updates
    # on this repo too, so one in its release could be taken for theirs.
    for p in sorted(folder.iterdir()):
        if p.name.startswith(('BattleTech-Launcher-', 'MW3-Rebuild-')):
            bad.append(f'{p.name} is a launcher: launchers belong to the hub\'s release only')
    lines = pairs(pathlib.Path(__file__).with_name('old_names.txt'))
    # A line is checked for every platform the folder holds a file of, so a missing kind (a Windows folder's Setup.exe
    # gone, its zip there) is caught, not passed over; a program with no file here at all is skipped, and said.
    files = [p for p in folder.iterdir() if p.is_file()]
    platforms = {platform_of(p.name) for p in files} - {''}
    programs = {program_of(ln[0]) for p in files for ln in [line_of(p.name, lines)] if ln}
    for ln in lines:
        new, old, suffix = ln
        found = files_of(folder, ln, lines)
        if not found:
            if program_of(new) not in programs:
                print(f'skipped {new} {old} {suffix}'.rstrip() + f': no {program_of(new)} file here')
            elif suffix and platform_of(suffix) not in platforms:
                print(f'skipped {new} {old} {suffix}: no {platform_of(suffix)} file here')
            else:
                bad.append(f'no file named {new}*{suffix}')
        for f in found:
            copy = folder / (old + f.name[len(new):])
            h = digest(f)
            if not copy.is_file():
                bad.append(f'{copy.name} is missing (the old name of {f.name}' +
                           (', its own flat image: tools/macos/make_app.sh)' if own_image(f.name) else ')'))
                continue
            if not own_image(f.name) and digest(copy) != h:
                bad.append(f'{copy.name} differs from {f.name}')
            for n in (f.name, copy.name):
                if sums.get(n) != digest(folder / n):
                    bad.append(f'SHA256SUMS does not list {n} with its sum')
    for b in bad:
        print(b)
    print(f'{folder}: old names ' + ('ok' if not bad else f'{len(bad)} problems'))
    return not bad


def main():
    if len(sys.argv) == 3 and sys.argv[1] == '--check':
        sys.exit(0 if check(pathlib.Path(sys.argv[2])) else 1)
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    folder = pathlib.Path(sys.argv[1])
    made = 0
    lines = pairs(pathlib.Path(__file__).with_name('old_names.txt'))
    for ln in lines:
        new, old, _ = ln
        for f in files_of(folder, ln, lines):
            copy = folder / (old + f.name[len(new):])
            if own_image(f.name):  # built by make_app.sh as its own flat image; never replaced by the new one's bytes
                if not copy.is_file():
                    sys.exit(f'{copy.name} is missing: the old-name Mac image is its own flat build (tools/macos/make_app.sh)')
                print(f'{copy.name}: its own image, kept')
                continue
            shutil.copyfile(f, copy)
            if digest(copy) != digest(f):
                sys.exit(f'{copy}: the copy does not match {f.name}')
            print(f'{copy.name}: a copy of {f.name}')
            made += 1
    print(f'{folder}: {made} old-name copies')


if __name__ == '__main__':
    main()
