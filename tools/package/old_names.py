"""Byte copies of a release's files under the old names released copies still ask for (tools/package/old_names.txt;
docs/release.md, Old names). Run on a release folder before tools/package/sums.py, so SHA256SUMS lists both names.
A Mac disk image is the exception (2026-11-28): the new one holds the game's folder, which released kits' updates can't
take, so its old name is its own flat image of the same signed app (tools/macos/make_app.sh), never copied here; the
check asks only that it is there and listed.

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
    out = []
    for line in list_file.read_text(encoding='utf-8').splitlines():
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        new, old = line.split()
        out.append((new, old))
    return out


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
    for new, old in pairs(pathlib.Path(__file__).with_name('old_names.txt')):
        found = sorted(p for p in folder.iterdir() if p.is_file() and p.name.startswith(new))
        if not found:
            bad.append(f'no file named {new}*')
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
    for new, old in pairs(pathlib.Path(__file__).with_name('old_names.txt')):
        for f in sorted(p for p in folder.iterdir() if p.is_file() and p.name.startswith(new)):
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
