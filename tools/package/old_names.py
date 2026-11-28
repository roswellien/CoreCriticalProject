"""Byte copies of a release's files under the old names released copies still ask for (tools/package/old_names.txt;
docs/release.md, Old names). Run on a release folder before tools/package/sums.py, so SHA256SUMS lists both names.

    python3 -I tools/package/old_names.py <folder>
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


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    folder = pathlib.Path(sys.argv[1])
    made = 0
    for new, old in pairs(pathlib.Path(__file__).with_name('old_names.txt')):
        for f in sorted(p for p in folder.iterdir() if p.is_file() and p.name.startswith(new)):
            copy = folder / (old + f.name[len(new):])
            shutil.copyfile(f, copy)
            if digest(copy) != digest(f):
                sys.exit(f'{copy}: the copy does not match {f.name}')
            print(f'{copy.name}: a copy of {f.name}')
            made += 1
    print(f'{folder}: {made} old-name copies')


if __name__ == '__main__':
    main()
