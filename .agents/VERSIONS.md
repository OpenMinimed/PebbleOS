# Branches, tags and build history

How to name a build, how to resolve an old build hash, and a timeline of the fork. The per-build
entries of the early fork (v1 to v68, 2026-07 to 2026-10, about 1000 lines) are no longer kept here.
Read them with `git log -p -- .agents/VERSIONS.md`. They hold hardware checklists and the evidence
behind the facts in `PROGRESS.md`, `CONNECTIVITY.md` and `TESTING.md`.

## Naming a build

- `minimed-build.sh` writes `build/minimed-<board>-<describe>[-<desc>][_slotN].pbz`. `<board>` is
  `asterix`, `pt2` (obelix) or `getafix`. `<describe>` is `git describe --dirty --always`, for
  example `v4.48.3-136-g1e4b7d4ab`. The script refuses a dirty tree, because the commit is the
  identity of the build.
- The firmware logs the bare short commit hash at every boot (`Commit: <hash>`) and shows it at the top
  of the MiniMed app. That hash is baked in at configure time. Trust it over a file name when asking
  what a watch runs. `git describe` can collapse to a bare tag if HEAD sits exactly on one.
- Obelix and getafix builds carry the fork's own release tag `v4.48.9`, which the script moves to
  HEAD on every build (`TESTING.md`). It is not an upstream tag. Upstream's newest 4.48 tag is
  `v4.48.3`, which is also the base of `dev/v4.48.3`. In the 4.47 line the same pair was upstream
  `v4.47.3` and the fork's `v4.47.9`. A local `v4.48.9` therefore points at whichever commit was
  built last. Do not push it.
- Keep the `.loghash.json` dictionary and the `.elf` of every build you flash. Flash logs and
  coredumps from it cannot be decoded without them. The script archives both (`../AGENTS.md`).
- The old `vNN` bundle names (`sake-spike-vN-<desc>.pbz`) stopped at the 2026-10 rebuild. New builds
  are named by `describe` or by commit hash.

## Resolving an old hash

A hash in an old note resolves against the branch of its time:

| Build from | Resolves against |
|---|---|
| before 2026-10-13 (`vNN`, `sake-spike-*`, `v4.36.2-*`, `v4.24.0-*`) | tag `archive/pre-rebuild-v4.41.0`, branches `archive-v4.36.2` and `archive-v4.24.0` |
| the 4.41.1 line | `archive-v4.41.1` (the old `dev/v4.41.1`) |
| the 4.47 line, until 2026-12-14 | `archive-v4.47.3` (the old `dev/v4.47.3`; that name now exists only as a local branch) |
| the 4.48 port, until 2026-12-15 (for example `914ce75`, `5c6854e`) | `archive-v4.48-wip` (the old `dev/v4.48-wip`) |
| from 2026-12-15 | `dev/v4.48.3` |

`dev/v4.48.3` is a cleaned rewrite of the port: the same tree as `archive-v4.48-wip` at `914ce75`,
but 134 commits with new hashes, every commit building for obelix and asterix. `archive-rebase-4.47-wip`
is the unfinished first try of the 4.47 rebase (125 commits found nowhere else).

Tooling then and now: `./waf build` and `./waf test` became `pbl build` and `pbl test`;
`CONFIG_MINIMED_SAKE_SPIKE` became `CONFIG_MINIMED_SAKE`; `minimed_sake_read.c` became
`minimed_session.c`, with the pure parts in `pebble/services/minimed/core/`; and `MODE: SPIKE`
became `MODE: DUAL` (before v59 the pump mode really had the phone disconnected).

## Timeline

| Date | Milestone |
|---|---|
| 2026-07-12 | Feasibility research, first spike (advertise as a pump peripheral) |
| 2026-07-21 | Handshake proven on hardware (v10), first live BG (v12) |
| 2026-07-22 | Reconnect (v16), persisted paired flag, watchface sender, first-pair address fix (v20) |
| 2026-07-24 | IOB read (v30) |
| 2026-07-26 | Phone and pump bond coexistence (v36): a flash costs no pairing |
| 2026-07-27 | Event-driven push on IDD Status Changed `0x101` (v40), pump status (v41) |
| 2026-08-16 | Sensor markers (v45), sensor change captured (v46) |
| 2026-08-19 | Pump alerts as notifications (v48) |
| 2026-08-24 | Rebased onto upstream 4.36.0 (v54), analytics heartbeat assert fixed (v55) |
| 2026-09-03 | Dual link, phone and pump at once, on asterix (v62) |
| 2026-09-06 | Pump re-arms after a Bluetooth restart (v64) |
| 2026-09-26 | One push per read op, graph backfill from the pump's event log |
| 2026-10-10 | LTO for asterix, set and sensor reminders |
| 2026-10-13 | Rebuilt on upstream 4.41.1 (`dev/v4.41.1`) |
| 2026-10 to 11 | Forecast, hypo model and total IOB on the 4.41 line; obelix and getafix builds |
| 2026-11-29 | Rebuilt onto upstream 4.47.3 (`dev/v4.47.3`), after upstream moved `fw/` to `pebble/` |
| 2026-12-03 | History export merged |
| 2026-12-11 | Meal detector and inventory merged |
| 2026-12-13 | Inventory pickers, meal gate extended to 4 hours, export stall at 30 minutes |
| 2026-12-14 | Tank estimate in hour windows |
| 2026-12-15 | 4.48 port on the watch. SAKE subscription filter fix (the pump's handshake did not start after a reconnect). History cleaned into `dev/v4.48.3`, made the default branch. Meal floor at 7.0 mmol/L. |

Work after the rebuild was merged feature by feature with `git merge --no-ff`, so `git log --merges`
lists the features. For anything that has no row here, `git log v4.48.3..HEAD` is the index.
