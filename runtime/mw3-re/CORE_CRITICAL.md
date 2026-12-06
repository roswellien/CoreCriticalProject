# runtime/mw3-re in Core Critical

This folder is Core Critical's MW3 runtime: a git subtree of
[telltaleatheist/mech3-re](https://github.com/telltaleatheist/mech3-re) (the open-source MW3 rebuild), plus Core
Critical's own changes (the Vulkan renderer, the fixed 1/30 s step, the launcher hooks and the rest, each marked "ours"
or "Core Critical" in the code). Upstream's work comes in whole, about once a week.

## The weekly pull

1. Fetch and branch from the latest `develop`: `carson-nr/feature/766-mech3-re-sync-<YYYY-MM-DD>` (any contributor's
   own prefix works the same way).
2. Once per clone, add the remote: `git remote add mech3-re https://github.com/telltaleatheist/mech3-re.git`.
3. Pull everything new, no picking and no `--squash`:
   `git subtree pull --prefix=runtime/mw3-re mech3-re main`
4. Settle conflicts by the rules below, then build, run CTest and the style checks.
5. Open the PR into `develop`. Its description is the weekly report: what upstream fixed, in plain words, and anything
   adjusted to fit Core Critical.

**The PR must land with a merge commit**, never squash or rebase. Otherwise git loses track of what was already
pulled, and the next pull conflicts on everything again.

## Conflict rules

- Take upstream's fixes. Where one clashes with something Core Critical does on purpose, keep Core Critical's
  behavior, switch the fix off or adjust it, and say so in the merge commit and the PR.
- Keep both sides wherever they can live together (options, sources, tests).
- Docs: take upstream's text, then re-add Core Critical's own sections.

## Setup

- Upstream's setup kit is a submodule at `extern/re-setup-kit`. Run `git submodule update --init` once per clone;
  each pull may move it.
- The runtime's CMake needs FreeType 2.14.3 found when configuring (upstream's launcher uses it).
  `tools/windows/build_deps_ttf.cmd` builds it into `deps\ttf`; pass that folder as `Freetype_ROOT`.
  The game itself (`mw3.exe`) doesn't link it.
- `MW3_CORE_CRITICAL_NO_UPSTREAM_UPDATES` (ON by default) leaves out upstream's in-game update check, update
  offer and install counts; Core Critical's launcher handles updates (`src/frontend/sdl/core_critical_updates.h`).

## Undoing a pull

Revert the PR's merge commit in a normal PR (`git revert -m 1 <merge>`). Git still counts upstream's commits as taken,
so before the next pull, revert that revert first (`git revert <revert commit>`); otherwise the pull won't bring the
work back. The revert PR says so.
