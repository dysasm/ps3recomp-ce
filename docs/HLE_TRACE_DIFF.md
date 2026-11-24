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

Apply the title's own settings from RPCS3's compatibility wiki to the
reference config: a setting that fixes a rendering or timing problem there
also keeps the reference's game state right (for example `Write Color
Buffers`, for titles that read a render target with the CPU: without it
RPCS3's own state differs from a PS3's from the first such read on).

RPCS3's GDB stub as it behaves (v0.0.43, checked on a real run; the rig is
built around each point):

| Behaviour | What the rig does |
|---|---|
| no `target.xml`; `g` is GDB's powerpc-64 block: r0-r31, f0-f31, pc, msr 64-bit, cr 32-bit, lr, ctr 64-bit, xer, fpscr 32-bit (1112 hex digits; msr/xer/fpscr sent as `x`) | `rsp.py` falls back to that layout |
| `vCont;c`/`vCont;s` only, no plain `c`; a stop reply is a bare `S05`; `qC` names the stopped thread (it answers only after a stop) | `qC` after every stop |
| the emulator pauses at boot until a client continues | breakpoints are set before the first `vCont;c` |
| a thread resumed on its breakpoint executes the breakpoint again | the stopped thread is single-stepped off it first |
| a step over a blocking `sc` (an event wait whose sender is idle) does not end, and the stub then reads nothing but `^C` | a step not reported within 2 s is interrupted; the thread keeps its step flag and stops right after the syscall returns, on the return breakpoint already there |
| every thread that hits a breakpoint is debug-paused, but only one is reported, and `vCont;c` releases only the `Hc` thread: two threads hitting breakpoints together leave the second paused forever | after `--quiet` seconds (default 3) without a stop the rig interrupts, lists all threads (`qfThreadInfo`/`qsThreadInfo`), records and releases each one parked on a breakpoint (a thread blocked inside a traced `sc` also shows the `sc` as pc and is left alone) |

The `sc` sites carry their syscall number statically (`li r11,N` before the
`sc`), so `--filter` drops `sc:N` sites before they cost a stop; a site whose
number is not found statically stays traced. Thread names come from the trace
itself: the thread present at connect is `main_thread`, each successful
`sys_ppu_thread_create` names the new id from its name argument (`--log`
still merges names from `RPCS3.log`).

```
python tools/rpcs3_probe/rpcs3_log2calltrace.py RPCS3.log --imports EBOOT.imports.json \
       --elf EBOOT.elf -o rpcs3_log.jsonl --arity-out arity.json
python tools/rpcs3_probe/rpcs3_calltrace.py --rpcs3 rpcs3.exe --title <EBOOT.BIN> \
       --imports EBOOT.imports.json --elf EBOOT.elf --arity arity.json \
       --out rpcs3_gdb.jsonl --seconds 1800 --log <rpcs3>/log/RPCS3.log \
       "--filter=-cellGcmAddressToOffset,-sc:141"
```

Pass `--filter` with `=` (a value starting with `-` is otherwise read as an
option). The last packets each way are written to `<out>.rsp.txt` at exit.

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
5. Paired calls compare: `ret` (low 32 bits, plus a mismatch of the upper
   32 bits: a 64-bit value on one side only is typically a host pointer
   handed to the guest), `args` (first `argc`), `mem` (same offset written
   with different data), `mem1` (written on one side only, a softer signal
   because of the window definition above).
6. Tolerated differences: values that look like handles, ids or addresses are
   mapped on first use (a bijection: `3` here may be `0x85000100` there, as
   long as it stays so); CELL error codes (`0x80XXyyyy`, XX != 0) and values
   below 0x10000 on both sides must match exactly, and so must the return of
   a function named for a quantity (`...Size`, `...Count`, `...Num...`,
   `...Version`); time, input, lwmutex and lwcond calls are volatile
   (aligned, results not compared; `--volatile` adds patterns,
   `--no-default-volatile` removes them).

Output: per thread pair the first divergence with the calls before it, then
functions ranked by divergence (calls on each side, paired, ret/mem/args
mismatches, one-sided calls, examples), then the functions called on one side
only. `--json` writes all of it.

## Using it on a title

Capture both sides with the same filter and the same window, boot to the same
point, then diff with `--imports`. Read the first divergence of the main
thread first: later divergences are usually its consequences.

## Results: A PhyreEngine title (2026-11-24)

The first use of the whole pipeline on a title. Port trace: 60 s boot to the
title screen, unfiltered (511,000 records). Reference traces: RPCS3
v0.0.43-20645, firmware 4.93, same update, DLC and game data install; the
GDB capture (Interpreter, filter
`-cellSpursJobQueuePort2*,-_cellSpursJobQueuePort2*,-cellGcmAddressToOffset,-sc:141,-cellGcmGetFlipStatus,-cellSpursReadyCountStore,-cellSpursWakeUp,-cellGcmGetControlRegister,-cellPad*,-cellKb*,-cellMouse*,-cellAudioGetPortConfig`)
and a 75 s `RPCS3.log` at Trace level (LLVM) converted with the log method.

**What the reference is.** With RPCS3's default library settings this title
loads `libgcm_sys.sprx`, `libsre.sprx` (SPURS) and `libfs.sprx` from the
installed firmware (`sys_prx: Loaded module` in its log), so for GCM, SPURS
and file-system calls the reference is Sony's own library code run by
RPCS3, not an emulator reimplementation. Other modules (cellSysutil,
cellSysmodule, ...) are RPCS3's HLE.

**What the GDB capture reached.** 1,799 records in 1,500 s (about 1.2 calls
per second under the Interpreter with a pause per call): the main thread's
boot through GCM and SPURS init, the CRI file system threads, sysmodule and
game-data checks, and the render loop presenting its first (black) frames
(`cellGcmSetPrepareFlip` 233 times). Not the logos or the title screen. The
diff pairs 10 threads by name and aligns the main thread over 1,072 calls.

**Completeness of the GDB capture.** 21 of 1,799 records (1.2%) lost their
return (marked `open` but followed by later calls on the same thread), and
some calls are missing outright: in the main thread's game-data and
sysmodule sequence the log trace shows RPCS3 making calls the GDB trace does
not have (`cellSysmoduleLoadModule(0x1E)` at 0x3D8FC, `0x9` at 0x41D48,
`sceNpTrophyInit`, a second `cellGameContentPermit`). The losses cluster
around thread creation and around the 189 steps the rig had to interrupt.
Root cause not yet found (see the open items below). Read a GDB "only on one
side" or an id-mapping conflict as a lead to confirm in the log trace, not
as a finding.

### Divergences, ranked and classified

Not fixed here: this is the list for an HLE audit. "Real" = the port's HLE
differs from the reference in a way the title can see; "benign" = a real
difference the title has no reason to depend on; "noise" = an artefact of a
capture method or of the diff.

| # | Function(s) | Port | RPCS3 | Class | Notes |
|---|---|---|---|---|---|
| 1 | `cellGcmGetReportDataAddressLocation(0, 1)` | `0x7FF696A14B00` | `0x32500000` | **real, high** | a host pointer returned to the guest (`return &s_report_data[index]` in `libs/video/cellGcmSys.c`); the guest keeps the low 32 bits. Found by the upper-32-bit return check |
| 2 | `cellGcmGetDefaultCommandWordSize`, `cellGcmGetDefaultSegmentWordSize` | `0x400`, `0x100` (hard-coded) | `0x3C000`, `0x2000` | **real, high** | the firmware's command word size is the `cmdSize` given to `_cellGcmInitBody` (0xF0000 bytes = 0x3C000 words here). PhyreEngine sizes its command buffer segments with them: worth checking against the port's ring-wrap stalls (`GCM_RECYCLE_PARK_RETURN`) |
| 3 | GCM interrupt handlers (the title's VBlank/flip handler, which calls `cellGcmSetFlipImmediate`) | run on whatever game thread is inside an HLE call: main, PhyreEngineBulletThread, Render, CRI FS File Access 1, CRI Server Manager, GDataInstChk | run on `_gcm_intr_thread`, which libgcm_sys creates during GCM init | **real, medium-high** | a handler running inside another thread's HLE call can re-enter locks that thread holds and runs at its priority |
| 4 | `cellGcmSetPrepareFlip` | returns the buffer id (0,1,0,1...) | returns the flip-queue slot, cycling 0..7 | **real, medium** | 170 of 230 paired returns differ. Deliberate in the toolkit (its comment cites a UE3 title that passes the value to `cellGcmSetFlipImmediate`); check against the SDK's definition before changing |
| 5 | `cellMsgDialogProgressBarInc` (log method) | `0` | `0x8002B302` DIALOG_NOT_OPENED | real, low | the dialog was opened with type `0x81` (no progress bar); the title ignores the result. RPCS3 ran `--no-gui`, so its exact code may itself be a reference artefact; a dialog without a progress bar should not report success |
| 6 | `cellFsFstat` | writes mode `0x81B6`, size, block size; times left as they were | also writes atime/mtime/ctime | benign | nothing in the boot reads the times |
| 7 | user memory addresses (`sys_memory_allocate`, and through it `_cellSpursQueueInitialize`, `cellSpursCreateTasksetWithAttribute`, mutex addresses) | `0x4xxxxxxx` | `0x3xxxxxxx` | benign (layout) | GCM labels likewise (`0x2000xxxx` vs `0x4030xxxx`). Matters only to a title that tests address ranges |
| 8 | `_cellGcmInitBody` | context at the port's own address; IO buffer untouched | context in RPCS3's area; initial commands written at ioAddress+0x40 (`feed0000 feed0000 00040060...`) | benign (likely) | the port's RSX does not need guest-side init commands |
| 9 | SPURS opaque structures (`_cellSpursAttributeInitialize`, `cellSpursAddWorkload`, `cellSpursCreateTasksetWithAttribute`) | bytes differ | | benign for the port (its SPURS HLE is self-consistent) | would matter only if title PPU or SPU code read those fields |
| 10 | `cellPadGetData`/`cellPadSetActDirect` port index (log method) | 0 | 1 | setup | RPCS3's pads were Null |
| 11 | thread/mutex/cond ids written through out-pointers (`sys_ppu_thread_create`, `sys_mutex_create`, `sys_cond_create`) | `02` at +7 | `01000001` at +4 | noise (diff) | written runs are byte-granular, so an id that differs in some bytes is not compared as a word with the id map |
| 12 | `cellSysmoduleLoadModule` sequence | 0x1E and 0x9 loaded | (GDB) not loaded | noise (GDB loss) | the log trace has RPCS3 loading both. The log's extra `0x14`/`0x16` at the same call sites are RPCS3 logging its own dependency loads, so the earlier "RPCS3 loads 0x14 twice" lead was noise too |
| 13 | `sys_mutex_lock`/`sys_cond_signal` id conflicts (`r3 0x4 vs 0x8500B500`), `sys_cond_wait r3 0` on CRI threads | | | noise (GDB loss) | follow from lost records: a missed create or a thread found blocked inside a syscall whose entry was missed |
| 14 | "Called on one side only" (cellFs*, cellAudio*, cellSail*, ...) | | | noise (span) | the GDB capture covers only the start of the port's 60 s, and the per-frame calls are filtered |

### Open items for the tool

- **GDB record loss** (1.2% of returns, some calls). Suspects: steps the rig
  interrupts leave the thread with RPCS3's step flag set; a stop reply taken
  as the end of a step while it came from another thread. Next: read how
  RPCS3's PPU breakpoint and `dbg_step` handling interact (as reference),
  or check `qC` after every step.
- **Byte-granular written runs** (#11): widen each run to 4-byte words on
  both sides (port `ppu_calltrace.h` and `calltrace.written_runs`), so ids
  and addresses inside written structures map like returns do.
- **Ranking**: the score weights by call count, so one-call real bugs (#1,
  #2) rank below frequent benign ones. Rank by first occurrence or by kind.
- **An address-region map** for layout differences (#7): `0x4xxxxxxx` here =
  `0x3xxxxxxx` there.
- **Speed**: about 1.2 calls per second traced. For later boot stages, start
  the GDB capture from a savestate, or use the log method and confirm with a
  short GDB capture.

## Status (2026-11-24)

All four pieces run end to end on a PhyreEngine title: port trace,
RPCS3 log converter, RPCS3 GDB capture (first real run fixed the register
layout, step over a blocking `sc`, threads left debug-paused, socket
deadlines, `sc` filtering, thread naming) and the diff (now flags host
pointers and compares quantity returns exactly). The log method sees no
written memory and no successful HLE returns, and misses functions RPCS3
runs as LLE (liblv2, libfs, spurs job queue) or does not log. Tests:
`python tools/test_hle_diff.py` (14).
