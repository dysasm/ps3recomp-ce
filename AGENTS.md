# AGENTS.md

Rules for AI agents (and people) working in this trunk. Read this before changing code, and load `.agents/skills/pr-review/SKILL.md` before merging anyone's pull request.

## What this repository is

`ps3recomp-ce` is a title-agnostic PS3 static-recompilation toolkit: the PPU/SPU lifters (`tools/`), the runtime (`runtime/`) and the HLE firmware libraries (`libs/`). It is `sp00nznet/ps3recomp` with soyjxck's fork merged on top and my own runtime work after it. Titles are ported in their own repositories against it.

## The one rule that matters most

A change is right when it matches what the console does, not when it looks right, builds, passes its own test or lets a game run. Code can be wrong in ways no one sees while playing: a struct field the title reads but only uses on some path, an error code it branches on once, a size it shows in a menu. Every claim about firmware behaviour needs evidence from a reference: a measurement in RPCS3 (behaviour, logs and GDB only; never its source), a probe ELF run in RPCS3, or a documented console measurement.

Examples from this trunk:

- `sp00nznet/ps3recomp#881` came with a test, and the test checked the wrong value: it expected `CELL_SAVEDATA_ERROR_NODATA` from `cellSaveDataAutoLoad2` on a missing save, and RPCS3 measured on a first boot gives `CELL_SAVEDATA_ERROR_CBRESULT` (`0x8002B401`). A PR's test shows the code does what its author believed, nothing more.
- `CellSaveDataStatGet.sizeKB`/`sysSizeKB` were hardcoded 0, and the Windows file list had no file times, from the module's first version (`338803cf`) until a struct-by-struct comparison against RPCS3 found them. A title loaded and saved fine all along.

## Before blaming or merging anything

1. **Find where a bug came from** (`git blame`, `git log -L`) before saying which change introduced it, and name the origin commit in the fix's message.
2. **Classify the change by what it touches** (the risk tiers in `.agents/skills/pr-review/SKILL.md`) and do the checks its tier requires. Never merge runtime or HLE changes on reading alone.
3. **Mutation-check every new or changed test**: build it against the old sources and confirm it fails there. A test that passes on both says nothing.
4. **Measure, don't copy**: compare behaviour with RPCS3 (call traces, GDB struct dumps, RPCS3.log). Never copy RPCS3 source into this repository; never use leaked SDK or engine source.
5. **RPCS3 is a reference, not ground truth**, for things it does not emulate: it writes its own keys into `PARAM.SFO` (`RPCS3_BLIST`, `*<file>`), a placeholder `PARAMS`, its own HDD free size. Do not copy those.

## Tools for comparing with RPCS3

- Firmware call trace, both sides: `PS3_CALLTRACE=<file>` (+ `PS3_CALLTRACE_FILTER`) in a port, `tools/rpcs3_probe/rpcs3_calltrace.py` against RPCS3's GDB stub, `tools/hle_diff.py` to diff (`--addr-map 0x40000000=0x30000000`, `--baseline`, `--coverage`). See `docs/HLE_TRACE_DIFF.md`. It compares each call's return value and the memory written behind its pointer arguments.
- What the call trace does not see: structs the firmware passes into a title's own callbacks (save data, dialogs, sysutil callbacks), and SPU/SPURS internals. For callbacks, dump the structs on both sides at the callback's entry and return (`PS3_SAVEDATA_DUMP=<file>` in `cellSaveData.c` is the template; on RPCS3, breakpoints on the callback's code address, resolved from its OPD in the ELF).
- Cross-port regressions: `tools/regress.py` (`docs/REGRESSION_GATE.md`).

## Working rules

- Public repository: no title names, title IDs, port-specific switch names or personal paths in code, comments, docs or commit messages; write "a PhyreEngine title" or describe the behaviour.
- Commits are authored, committed and SSH-signed as `Dysasm <164845020+dysasm@users.noreply.github.com>`. Use Conventional Commits (`type(scope): summary`, e.g. `fix(video): ...`, `feat(spu): ...`, `docs(upstream): ...`, `test(ci): ...`) for all non-merge commits, and wrap identifiers (files, functions, flags, env vars, error codes, structs, commit hashes) in backticks in commit subjects and PR titles so GitHub renders them as inline code; merges of others' pull requests keep their commits under `Merge sp00nznet/ps3recomp#N from <author>: <title>`.
- Record every upstream verdict (pull request, commit series, release) as one line in `docs/upstream/triage.jsonl` and regenerate `docs/upstream/QUEUE.md` with `python tools/upstream_queue.py` (format and rules: `docs/upstream/README.md`). Read `QUEUE.md` for open work; search `triage.jsonl` by id, do not read it whole.
- Run the unit tests (`PS3RECOMP_BUILD_TESTS=ON`, `ctest`) and every `tools/test_*.py` before a push; CI runs Linux, Linux Vulkan, macOS and Windows.
- Ask before pushing to `main`.
- Markdown: one line per paragraph, no hard wraps; files, functions and switches in backticks.
