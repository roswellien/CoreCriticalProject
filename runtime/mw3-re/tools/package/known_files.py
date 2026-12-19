"""The files our Setups installed before they wrote rebuild-files.sha256 (2026-11-29; re-setup-kit docs/plan-old-installs.md,
the record-less path): every name and SHA-256 any such release's win64 zip held, so an earlier Setup's folder that no
uninstaller points to is cleared of exactly what we shipped there, file by sum. Each Setup installed its zip's folder
as it was (installer.iss's one Source: "{#Dist}\\*", made from the folder the zip was, nothing written between), plus
Inno's unins000.*.

    python3 -I tools/package/known_files.py fetch <cache> --repo R... --stem S... --before vX.Y.Z
        every release of each repo with a tag before vX.Y.Z (its own prefix kept: pm-v, mw1-v), each <stem>-*win64.zip
        downloaded (into a temporary folder, removed after each) and hashed: "<zip>\\t<sha256>\\t<name>" lines
    python3 -I tools/package/known_files.py build <cache> <table>
        the table the game reads: "<sha256>  <name>" lines (sha256sum's format), one per name and sum, sorted

The cache and the table are kept beside this script; tools/package/test_known_files.py checks that build makes the
table from the cache.
"""
import hashlib
import json
import re
import sys
import tempfile
import urllib.request
import zipfile
from pathlib import Path

API = 'https://api.github.com/repos/{owner}/{repo}/releases?per_page=100&page={page}'
OWNER = 'telltaleatheist'
HEADER = '# known_files.py fetch'


def version(tag):
    """(1, 8, 1) for v1.8.1, pm-v1.8.1 or mw1-v1.8.1; None for a tag that is not a version."""
    m = re.fullmatch(r'(?:[a-z0-9]+-)?v(\d+)(?:\.(\d+))?(?:\.(\d+))?', tag)
    return tuple(int(x or 0) for x in m.groups()) if m else None


def asset_version(name, stems):
    """The version a release zip's name carries after its stem: (1, 1, 0) for mw3pm-pm-v1.1.0-win64.zip."""
    for s in sorted(stems, key=len, reverse=True):
        if name.startswith(s + '-'):
            return version(name[len(s) + 1:-len('-win64.zip')])
    return None


def get(url):
    request = urllib.request.Request(url, headers={'User-Agent': 'known-files-script', 'Accept': 'application/vnd.github+json'})
    with urllib.request.urlopen(request, timeout=120) as r:
        return r.read()


def zip_entries(path):
    """(name inside the package's folder, sha256) per file; the zip's one top folder taken off."""
    out = []
    with zipfile.ZipFile(path) as z:
        names = [i.filename for i in z.infolist() if not i.is_dir()]
        tops = {n.split('/', 1)[0] for n in names}
        if len(tops) != 1 or any('/' not in n for n in names):
            raise RuntimeError(f'{path.name}: not one folder at the top ({sorted(tops)[:3]})')
        for n in names:
            out.append((n.split('/', 1)[1], hashlib.sha256(z.read(n)).hexdigest()))
    return out


def fetch(cache, repos, stems, before):
    cut = version(before)
    seen, lines = {}, []
    for repo in repos:
        page = 1
        while True:
            releases = json.loads(get(API.format(owner=OWNER, repo=repo, page=page)))
            if not releases:
                break
            for rel in releases:
                for a in rel['assets']:
                    n = a['name']
                    if not n.endswith('win64.zip') or not any(n.startswith(s + '-') for s in stems):
                        continue
                    # By the zip's own version, not its release's tag: the hub's v1.1.0 release carries pm-v1.1.0's.
                    v = asset_version(n, stems)
                    if v is None or v >= cut:
                        continue
                    if (n, a['size']) in seen:
                        continue  # the same zip in another repo's release
                    seen[(n, a['size'])] = True
                    with tempfile.TemporaryDirectory() as d:
                        p = Path(d) / n
                        p.write_bytes(get(a['browser_download_url']))
                        if p.stat().st_size != a['size']:
                            raise RuntimeError(f'{n}: {p.stat().st_size} bytes, the release says {a["size"]}')
                        entries = zip_entries(p)
                    lines += [f'{n}\t{h}\t{name}' for name, h in entries]
                    print(f'{repo} {rel["tag_name"]} {n}: {len(entries)} files')
            page += 1
    head = f'{HEADER} --repo {" ".join(repos)} --stem {" ".join(stems)} --before {before}'
    Path(cache).write_text(head + '\n' + '\n'.join(sorted(lines)) + '\n', encoding='utf-8')
    print(f'{cache}: {len(seen)} zips, {len(lines)} files')


def build(cache_text):
    pairs = set()
    for line in cache_text.splitlines():
        if not line or line.startswith('#'):
            continue
        _, h, name = line.split('\t')
        pairs.add((name, h))
    out = ['# The files our Setups installed before rebuild-files.sha256, by name and SHA-256 (tools/package/known_files.py',
           '# build; re-setup-kit docs/plan-old-installs.md). Generated: do not edit.']
    out += [f'{h}  {name}' for name, h in sorted(pairs)]
    return '\n'.join(out) + '\n'


def main():
    a = sys.argv[1:]
    if len(a) == 3 and a[0] == 'build':
        Path(a[2]).write_text(build(Path(a[1]).read_text(encoding='utf-8')), encoding='utf-8')
        return
    if len(a) >= 2 and a[0] == 'fetch':
        opts, key = {'--repo': [], '--stem': [], '--before': []}, None
        for w in a[2:]:
            if w in opts:
                key = w
            elif key:
                opts[key].append(w)
            else:
                sys.exit(__doc__)
        if not opts['--repo'] or not opts['--stem'] or len(opts['--before']) != 1:
            sys.exit(__doc__)
        fetch(a[1], opts['--repo'], opts['--stem'], opts['--before'][0])
        return
    sys.exit(__doc__)


if __name__ == '__main__':
    main()
