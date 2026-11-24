# Differential firmware call trace (port vs RPCS3)

A recompiled title calls the same firmware imports, in the same order, as the
same title running on a PS3 or in RPCS3, until a firmware call returns
something different. This tooling records every firmware call on both sides
in one format and diffs them, so a firmware difference is found by diff
instead of by hand-tracing Cell/HLE calls.

RPCS3 is used as a **reference only**: its behaviour, its logs and its GDB
stub are read; none of its code is in this toolkit.

| Piece | What it does |
|---|---|
| `runtime/ppu/ppu_calltrace.h` + `ppu_hle.cpp` | `PS3_CALLTRACE=<file>`: the port writes one JSON line per HLE import (`ps3_hle_call`) and lv2 syscall (`lv2_syscall`) |
| `tools/rpcs3_probe/rpcs3_calltrace.py` | the same records from RPCS3, over its GDB stub (breakpoints on the title's import stubs and `sc` sites) |
| `tools/rpcs3_probe/rpcs3_log2calltrace.py` | a cheaper, partial reference trace from `RPCS3.log` at Trace level |
| `tools/hle_diff.py` | aligns two traces per thread and reports the first divergence and a per-function summary |
| `tools/calltrace.py` | the shared format: loader, NID computation, written-memory runs |
| `tools/test_hle_diff.py` | tests on synthetic traces and log lines |

## The trace format (`ps3-calltrace/1`)

One JSON object per line:

```
{"type":"header","schema":"ps3-calltrace/1","side":"ps3recomp"|"rpcs3","win":256,...}
{"type":"thread","tid":3,"name":"PhyreEngineRenderThread"}
{"type":"call","tid":3,"seq":118,"depth":0,"kind":"hle","nid":"0x21AC3697","name":"cellGcmAddressToOffset",
 "lr":"0x0025D4F8","args":["0x30100000","0xD0FFFE80",...8],"ret":"0x0",
 "wr":[[1,0,4,"00100000"]],"t_us":81234,"frame":3,"impl":"hle"}
```

| Field | Meaning |
|---|---|
| `tid` | the side's own thread id (port: slot index, RPCS3: `0x01000000+n`); paired across sides by thread name and creation order |
| `seq` | per-thread call index, taken at entry (a nested call, made from a guest callback inside an HLE call, has a higher seq and `depth+1`) |
| `kind`, `nid` / `sc`, `name` | the function: NID of the import, or syscall number |
| `lr` | the guest return address: identifies the call site in the title |
| `args` | r3..r10 at entry (all eight; the diff compares only the first `argc` when the arity is known) |
| `argc` | the function's argument count, when the capture knows it (from RPCS3's log line) |
| `ret` | r3 on return; `null` when the method cannot see it |
| `wr` | guest memory the call wrote: for each argument that points into guest memory, the bytes that changed in a window of `win` bytes behind it, as `[arg, offset, length, data]`; data is hex up to 32 bytes, `#<fnv1a64>` beyond; runs closer than 8 bytes are merged. `null` when the method cannot see memory |
| `t_us`, `frame` | port: microseconds since start, frames presented; diagnostic only, never compared |
| `impl` | port: `hle` (our handler), `prx` (a loaded firmware PRX, lifted), `unresolved` |

Both sides compute `wr` the same way (snapshot before, compare after), so the
records compare directly. Limits of that definition: a byte the call writes
with the value it already had is not seen as written; a buffer larger than the
window is only seen in its first `win` bytes; another thread writing into the
window during a blocking call shows up as the call's write.

## Port side

```
set PS3_CALLTRACE=C:\runs\port.jsonl          :: on; the file is truncated at start
set PS3_CALLTRACE_FILTER=cellGcm*,sc,-sc:141  :: optional: names/prefixes, NIDs, sc, sc:N; '-' excludes
set PS3_CALLTRACE_WIN=256                     :: optional: memory window per pointer argument (0 = none)
set PS3_CALLTRACE_MAX=200000                  :: optional: stop after n records
```

Off, it costs one load and a not-taken branch per call (the scope object in
`ps3_hle_call` and `lv2_syscall`). On, a PhyreEngine title wrote 511,000
records (147 MB) in a 60 s boot to the title screen, presenting 1,008 frames
in that time (boot included); its speed with tracing on was not measured
against a run without it. The file is flushed every 250 ms, so a run can be ended by
killing the process; the last line may be torn and the loader skips it.
Nothing in it is game-specific.

## RPCS3 side

Two methods; use the log for a quick look and the GDB stub when the diff
needs return values and memory.

| | GDB stub (`rpcs3_calltrace.py`) | Log (`rpcs3_log2calltrace.py`) |
|---|---|---|
| RPCS3 speed | Interpreter (breakpoints need it), plus a pause per call | full speed (LLVM) |
| HLE calls covered | every import stub hit (filterable) | only functions that log an entry line at an enabled level |
| syscalls covered | `sc` sites in the title's ELF | every syscall (`PPU: Syscall '...' finished` at Trace) |
| arguments | r3..r10 | as RPCS3 formats them; arity exact |
| return value | always | syscalls always; HLE only on failure (first 3 of each message per thread) |
| written memory | yes, same definition as the port | no |
| thread names | merged from the run's `RPCS3.log` (`--log`) | yes |
| caller (`lr`) | yes | yes (`[HLE:..., LR:...]` in the line prefix) |
| calls made by LLE firmware | not seen (breakpoints are on the title's stubs) | dropped by caller address unless `--keep-prx` |

Setup used here (portable RPCS3, `config/config.yml`): firmware installed with
`rpcs3.exe --headless --installfw PS3UPDAT.PUP`; the title's update linked into
`dev_hdd0/game/<TITLE_ID>`; pads `Null`, background input off; `Log:` entries
at `Trace` for `PPU` and the title's modules and lv2 channels; for the GDB
method also `Core: PPU Decoder: Interpreter` (RPCS3 refuses breakpoints under
LLVM; `Miscellaneous: GDB Server` defaults to `127.0.0.1:2345`).

RPCS3's GDB stub, read from its source: it answers `vCont;c`/`vCont;s` but not
plain `c`; a stop reply is a bare `S05`, so the stopped thread comes from `qC`;
a thread resumed on its breakpoint executes the breakpoint again, so the rig
single-steps off it before continuing.

```
python tools/rpcs3_probe/rpcs3_log2calltrace.py RPCS3.log --imports EBOOT.imports.json \
       --elf EBOOT.elf -o rpcs3_log.jsonl --arity-out arity.json
python tools/rpcs3_probe/rpcs3_calltrace.py --rpcs3 rpcs3.exe --title <EBOOT.BIN> \
       --imports EBOOT.imports.json --elf EBOOT.elf --arity arity.json \
       --out rpcs3_gdb.jsonl --seconds 1800 --log RPCS3.log
```

## The diff

```
python tools/hle_diff.py port.jsonl rpcs3.jsonl --imports EBOOT.imports.json [--json result.json]
```

1. Threads are paired by name (`main` = `main_thread`), the k-th thread of a
   name with the k-th; `--pair A=B` forces a pair.
2. Calls whose function the other side never calls at all are listed apart
   ("Called on one side only") and kept out of the alignment.
3. Repeated identical calls (same function, same result, nothing written) are
   collapsed, so a poll that spins 3 times on one side and 40 on the other
   aligns.
4. Each thread pair is aligned greedily by function, resyncing within
   `--window` calls (preferring a resync the next call confirms); skipped
   calls are "only" on one side.
5. Paired calls compare: `ret` (low 32 bits), `args` (first `argc`), `mem`
   (same offset written with different data), `mem1` (written on one side
   only, a softer signal because of the window definition above).
6. Tolerated differences: values that look like handles, ids or addresses are
   mapped on first use (a bijection: `3` here may be `0x85000100` there, as
   long as it stays so); CELL error codes (`0x80XXyyyy`, XX != 0) and values
   below 0x10000 on both sides must match exactly; time, input, lwmutex and
   lwcond calls are volatile (aligned, results not compared; `--volatile`
   adds patterns, `--no-default-volatile` removes them).

Output: per thread pair the first divergence with the calls before it, then
functions ranked by divergence (calls on each side, paired, ret/mem/args
mismatches, one-sided calls, examples), then the functions called on one side
only. `--json` writes all of it.

## Using it on a title

Capture both sides with the same filter and the same window, boot to the same
point, then diff with `--imports`. Read the first divergence of the main
thread first: later divergences are usually its consequences.

## Status (2026-11-24)

Port side, diff and RPCS3 log converter run end to end on a PhyreEngine title (boot to title screen). The GDB-stub capture is written but not
yet run on a title. The log method sees no written memory and no successful
HLE returns, and it misses functions RPCS3 runs as LLE (liblv2, libfs, spurs
job queue) or does not log.
