"""Checks a deps prefix (build_deps.sh's) before a release build uses it, so a reused one fails at once rather than
an hour in:

- nothing in it is read-only for its owner: the package scripts copy its files (the licenses among them) into the
  app with their modes, and a read-only folder in an app stops the smoke's clean-up and an in-game update's removal
  of the old copy (a shared prefix locked read-only stopped the Mac build of 1.9.0);
- every pkg-config file names the prefix it is in: a prefix moved after it was built still names the old folder,
  and CMake then refuses the imported targets ("includes non-existent path"). prefix= is the folder itself, and
  every other absolute path a .pc variable gives lies inside it.

    python3 -I tools/package/check_deps.py PREFIX [PREFIX...]   (exit 1 and every problem on stderr when one fails)
"""
import os
import re
import stat
import sys
from pathlib import Path

VAR = re.compile(r"^\s*([A-Za-z_][A-Za-z0-9_.]*)\s*=\s*(.*?)\s*$")
REF = re.compile(r"\$\{([A-Za-z_][A-Za-z0-9_.]*)\}")
SHOWN = 10  # read-only paths listed before the count


def read_only(prefix):
    """Everything under `prefix` (itself included) its owner can't write; links are not followed or counted."""
    found = []
    for top, dirs, files in os.walk(prefix):
        for p in [top] + [os.path.join(top, n) for n in dirs + files]:
            st = os.lstat(p)
            if not stat.S_ISLNK(st.st_mode) and not st.st_mode & stat.S_IWUSR:
                found.append(p)
    return sorted(set(found))


def inside(path, root):
    return path == root or path.startswith(root.rstrip(os.sep) + os.sep)


def pc_problems(prefix):
    """Each .pc variable that names a folder other than `prefix` (prefix=) or one outside it (any other)."""
    root = os.path.realpath(prefix)
    problems = []
    for pc in sorted(Path(prefix).rglob("*.pc")):
        if pc.is_symlink() or not pc.is_file():
            continue
        values = {"pcfiledir": str(pc.parent)}
        for line in pc.read_text(encoding="utf-8", errors="replace").splitlines():
            m = VAR.match(line)
            if not m or line.lstrip().startswith("#"):
                continue
            name, raw = m.group(1), m.group(2)
            value = values[name] = REF.sub(lambda r: values.get(r.group(1), r.group(0)), raw)
            # prefix= as it resolves (${pcfiledir}/../.. included); others only where written out, as ${prefix}/lib
            # follows prefix= and is said there
            if name == "prefix":
                if not value.startswith("/") or "${" in value:
                    continue
            elif not raw.startswith("/"):
                continue
            real = os.path.realpath(value)
            where = os.path.relpath(pc, prefix)
            if name == "prefix" and real != root:
                problems.append(f"{where}: prefix={value} is not this folder (moved after it was built?)")
            elif name != "prefix" and not inside(real, root):
                problems.append(f"{where}: {name}={value} is outside this folder")
    return problems


def check(prefix):
    """Every problem with `prefix`, as lines; none when it is fit for a release build."""
    if not os.path.isdir(prefix):
        return [f"{prefix}: no such folder"]
    lines = []
    ro = read_only(prefix)
    if ro:
        lines.append(f"{prefix}: {len(ro)} read-only for its owner (fix: chmod -R u+w on it), e.g.")
        lines += ["  " + os.path.relpath(p, prefix) for p in ro[:SHOWN]]
    pc = pc_problems(prefix)
    if pc:
        lines.append(f"{prefix}: pkg-config files naming another folder (fix: rebuild it in place, or point their "
                     "prefix/libdir/includedir lines at this folder)")
        lines += ["  " + p for p in pc]
    return lines


def main(argv):
    if not argv:
        print(__doc__.strip().splitlines()[-1].strip(), file=sys.stderr)
        return 2
    bad = False
    for prefix in argv:
        lines = check(prefix)
        if lines:
            bad = True
            print("\n".join(lines), file=sys.stderr)
        else:
            print(f"{prefix}: writable, pkg-config files name it")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
