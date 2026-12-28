---
name: pr-review
description: Review and merge a contributor's pull request into ps3recomp-ce without merging blind - classify it by what it touches, then run the checks its risk tier requires (tests, mutation check, RPCS3 call-trace or struct comparison, in-game A/B) before it lands.
---

# Reviewing a pull request

Use this for every pull request or upstream commit from the sources listed in `dysasm/ps3recomp-upstream`'s `config.json` before merging into this trunk (`origin/main`). Read `AGENTS.md` first. One pull request or commit series at a time.

## 1. Read and place it

- Resolve the contributor's repository URL and branch from `ps3recomp-upstream`'s `config.json` rather than assuming a remote name or `master`.
- Fetch the exact PR head or commit into a review ref (`git fetch <repo-url> pull/N/head:refs/upstream-pr/<owner>-N`), verify its SHA matches the `INBOX.md` / `data/` record, and inspect the whole diff against the actual CE base (`git diff origin/main...refs/upstream-pr/<owner>-N`). The trunk differs a lot from upstream (SPURS, the draw engine, presenters, lwcond, the fragment decompiler were rewritten): a clean merge does not mean the change still fits.
- Check its line in `docs/upstream/triage.jsonl` (`grep '#N"' docs/upstream/triage.jsonl`) for an earlier verdict or "trial" note: a trial note says how a first merge went, not whether the change is right. Items not triaged yet come from the daily inbox of `dysasm/ps3recomp-upstream`.
- Write down what the change claims about the console (a return value, an error code, a struct layout, a timing) and what evidence the PR gives for it. "It fixed game X" is not evidence about the firmware.
- Classify it with the table below. A pull request that touches several areas takes the highest tier.

## 2. Risk tiers

| Tier | What it touches | Required before merging |
|---|---|---|
| 0: inert | docs, CI, `tools/` that no build or port runs, tests only, code behind an opt-in switch that is off by default (check the default) | build; the touched tests; the default really is off |
| 1: other platforms or paths | macOS/Metal, Linux/Vulkan, the legacy D3D12 backend (`PS3RECOMP_RSX_ENGINE=vtable`), lifter changes (reach a port only on a re-lift) | build on every platform (CI); unit tests; tool tests; for lifter changes, the conformance tests (`tools/test_ppu_*`) |
| 2: runtime a title runs, nothing it reads back | performance paths with an equivalence claim (e.g. a faster return path "giving exactly the same result"), logging, host-side bookkeeping | tier 1, plus: prove the equivalence (read every path, or a test that runs old and new on the same inputs); a port run before/after with `PS3_CALLTRACE` and `hle_diff.py` showing no new divergence |
| 3: values a title reads | HLE return values and error codes, out-parameters, structs in guest memory (save data, file system, pad, sysutil, NP, trophies, GCM reports), callback arguments | tier 2, plus: **measure the behaviour in RPCS3** for the exact case the PR changes and compare field by field (section 3); mutation-check the PR's test; fix the test when RPCS3 disagrees with it |
| 4: SPU/SPURS/threads/timing | SPURS scheduling, job chains, tasksets, SPU runtime, lv2 sync primitives, sleeps and polling | tier 2, plus: an A/B of frame rate and frame times on a busy scene, and a play session through the paths it touches (boot, menus, a busy fight, saving); look for hangs, freezes and stutter |

When in doubt, use the higher tier.

## 3. Measuring in RPCS3

- **Call level** (return values, memory written behind pointer arguments): `tools/rpcs3_probe/rpcs3_calltrace.py` with a `--filter` on the functions the PR touches; it needs RPCS3's PPU decoder set to Interpreter and its GDB server on (back up `config.yml` and restore it after). The port side is `PS3_CALLTRACE` + `PS3_CALLTRACE_FILTER`; diff with `tools/hle_diff.py --addr-map 0x40000000=0x30000000`. Use `--max-hex` large enough on the RPCS3 side for long strings and buffers.
- **Callback level** (structs the firmware hands a title's own callback, e.g. `CellSaveDataStatGet`, `CellSaveDataFileGet`): the call trace does not see them. Dump them on both sides at the callback's entry (what the firmware filled) and return (what the title answered): `PS3_SAVEDATA_DUMP=<file>` in the port; on RPCS3, breakpoints at the callback's code address (its OPD's first word in the ELF) reading the full structs. Start both sides from byte-identical inputs (same save files, same disc data).
- **The case that matters**: measure the exact situation the PR changes (a missing save, a full HDD, an empty list, a cancelled dialog), not only the common path. Make that situation on a copy of the reference's data and restore the original afterwards (check by hash).
- **Speed**: under the Interpreter with many breakpoints a title runs at 2-3 fps. Filter to the few functions you need (`--max-per-site` for hot ones), or make a savestate at normal speed (LLVM) and start the traced run from it. Never run RPCS3 and the port at the same time.
- **Probe ELFs** when a title does not reach the case: a small PPU ELF that calls the function with chosen inputs, run headless in RPCS3 (see `docs/HLE_TRACE_DIFF.md`).
- **Two data points for a formula**: one measurement fits many formulas. Change one input (a file size, a count) and measure again before writing the rule into code (the save `sizeKB` rule needed a second save to tell per-file rounding from total rounding).

## 4. Merge and record

- `git merge --no-ff refs/upstream-pr/<owner>-N -m "Merge <owner>/ps3recomp#N from <author>: <title>"` preserves authorship and merge history. Resolve conflicts against `origin/main`, not upstream's branch. Never routinely rebase published CE history.
- If the measurement disagrees with the PR, merge it and fix it in a separate commit right after, or reject it; say which RPCS3 measurement the fix is based on, and name the commit a bug came from (`git blame`) when it predates the PR.
- Run: unit tests (`ctest`), every `tools/test_*.py`, the PR's own tests, and the mutation check of any new test (build it against `git show HEAD~:<file>` copies; it must fail there).
- Grep the diff and commit messages for title names, title IDs, port switches and personal paths before any push.
- Update the item's line in `docs/upstream/triage.jsonl` (verdict `merged` with the trunk commit, `rejected` or `covered`, the head it was judged at, a one-line reason that names the evidence, e.g. "measured in RPCS3: ...") and run `python tools/upstream_queue.py` so `QUEUE.md` and `log/` follow.
- For tier 3-4, a port is rebuilt against the new trunk and played through the touched paths before the port's submodule pointer moves.

## Known pitfalls

- A PR's test encodes its author's belief; it can be the bug (`#881` expected the wrong error code).
- "Merges cleanly" is about text, not behaviour: re-read the surrounding trunk code.
- RPCS3 on Windows can fail to move a save directory when a save is rewritten (`Failed to move directory ... errno=87`) and stop the title; the save it was replacing stays intact, and a `.working_<dir>` folder is left behind. That is RPCS3, not the title.
- RPCS3 writes its own keys into `PARAM.SFO` and reports its virtual HDD free size; those are not console behaviour.
- A port's own patches (fast boot clocks, menu changes) can change what a title writes; turn them off when comparing save contents with RPCS3.
