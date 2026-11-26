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
| `tools/rpcs3_probe/check_capture.py` | completeness of a GDB capture, checked against the `RPCS3.log` of the same run |
| `tools/hle_diff.py` | aligns two traces per thread and reports the first divergence and a per-function summary |
| `tools/calltrace.py` | the shared format: loader, NID computation, written-memory runs |
| `tools/test_hle_diff.py` | tests on synthetic traces and log lines, and the GDB capture loop against a simulated stub |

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

RPCS3's GDB stub as it behaves (v0.0.43; checked on the running stub, and
read in RPCS3's `Emu/GDB.cpp`, `CPUThread.cpp` and `PPUThread.cpp` as a
reference; the rig is built around each point):

| Behaviour | What the rig does |
|---|---|
| no `target.xml`; `g` is GDB's powerpc-64 block: r0-r31, f0-f31, pc, msr 64-bit, cr 32-bit, lr, ctr 64-bit, xer, fpscr 32-bit (1112 hex digits; msr/xer/fpscr sent as `x`) | `rsp.py` falls back to that layout |
| `vCont;c`/`vCont;s` only, no plain `c`; a stop reply is a bare `S05` with no thread id | `qC` after every stop |
| the emulator pauses at boot until a client continues | breakpoints are set before the first `vCont;c` |
| a breakpoint debug-pauses the thread that executes it; the first one since the last `vCont` becomes the stub's `pausedBy` and ends the wait; any other stays paused, unreported ("parked") | after `--quiet` seconds (default 3) without a stop, and every `--sweep-every` seconds (default 10) while stops keep coming, the rig interrupts and lists all threads (`qfThreadInfo`/`qsThreadInfo`); each thread on a breakpoint it has not recorded there is recorded and queued for release |
| at every stop the stub pauses the whole emulator, selects `pausedBy` (what `qC` returns) and removes that thread's debug pause; after a `^C`, `pausedBy` is the thread of the previous stop | the `qC` thread is recorded before anything runs again, after a `^C` too (it may have parked on a breakpoint since its own stop, and the stub has just released it) |
| `vCont;c` removes the debug pause of the `Hc` thread only, then resumes everything | before each `vCont;c` the rig sets `Hc` to one queued parked thread, else to the thread just handled (already free): no unrecorded thread is ever released |
| a thread released on its breakpoint executes the original instruction; the breakpoint does not fire again (checked: a breakpoint at the next instruction is the next stop) | no single-stepping. Up to the first captures the rig stepped each thread off its breakpoint: a step resumes every thread, so another thread's breakpoint stop was taken for the step's end after the stub had released that thread, which then ran on unrecorded (the 1.2% lost returns and the missing calls); and a step over a blocking `sc` had to be interrupted, leaving a step flag behind |
| an emulator pause can catch a thread at a breakpoint address before it executed the breakpoint; it then stops there when it runs | a thread is recorded once per arrival at a breakpoint: recorded at `(pc, r1)`, it is not recorded again there until it has been seen elsewhere (it cannot come back without stopping at another breakpoint, its call's return or the next stub) |
| a `^C` that races a stop is answered outside `vCont` with an empty packet | after an interrupt the `qC` reply skips an empty packet |
| a thread blocked in a syscall shows the `sc` as its pc | not recorded again (it is at the position it was recorded at); released again only every 30 s, in case it is in fact parked on the `sc` breakpoint |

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

**Checking a capture.** Run RPCS3 with the log channels at Trace (the
`Log:` section of `config.trace.yml`, the PPU decoder left at Interpreter)
while the GDB capture runs, convert that log, and compare:

```
python tools/rpcs3_probe/rpcs3_log2calltrace.py RPCS3.log --imports EBOOT.imports.json --elf EBOOT.elf -o log.jsonl
python tools/rpcs3_probe/check_capture.py rpcs3_gdb.jsonl log.jsonl --imports EBOOT.imports.json
```

It is one run seen twice with the same thread ids: every call in the log
that the capture's filter (kept in its header) traces must be in the
capture, per thread and in order, from the same call site and, for a
syscall, with the same r3. It prints matched, lost, extra and still-open
calls per thread and exits non-zero on a lost call or a differing return.
Log calls after a thread's last matched call count as "after the capture".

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
7. Layout differences: `--addr-map PORT_BASE=REF_BASE[:SIZE]` (hex, SIZE
   default `0x10000000`, repeatable) says the first side's region at
   PORT_BASE is the second side's at REF_BASE, e.g. `0x40000000=0x30000000`
   for user memory. A value in the region is translated before it is
   compared (returns, arguments, written words) and does not use up an id
   mapping. A written run is byte-granular, so an address stored in memory
   often shows as part of a word (`40` against `30` when only its top byte
   changed): each word a run touches is compared with the bytes outside the
   run taken as zero on both sides.

Output: per thread pair the first divergence with the calls before it, then
the functions with a divergence, then the functions called on one side only.
`--json` writes all of it.

Functions are ranked (`--rank first`, the default) by the worst kind of
divergence they show, then by where in the first side's trace that kind
first happens (column "first at": thread and call number):

| kind | meaning |
|---|---|
| `host` | a return with upper 32 bits on one side only: a host pointer handed to the guest, always a bug |
| `value` | a return, argument or written bytes that differ |
| `only` | calls made on one side only (a function the other side never calls, or calls the alignment skipped) |
| `mem1` | bytes written on one side only (soft, see the window definition) |

So one wrong return early in the boot ranks above a soft difference repeated
a thousand times. `--rank count` restores the older order, a score weighted
by how many calls diverge.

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

**Completeness of the GDB capture.** The first capture (`rpcs3_gdb9`) lost
21 of 1,799 returns (1.2%, marked `open` but followed by later calls on the
same thread) and some calls outright (`cellSysmoduleLoadModule(0x1E)` at
0x3D8FC, `0x9` at 0x41D48, `sceNpTrophyInit`, a second
`cellGameContentPermit`), clustered around thread creation and the 189
steps the rig had to interrupt. Cause: single-stepping (see the stub table).
Without it, a 1,200 s capture (`rpcs3_gdb10`) wrote 5,907 records (4.9
calls per second; the main thread's boot, the CRI threads, game-data checks
in `GDataInstChk`, the render loop) and `check_capture.py` against the same
run's log found 5,368 of 5,377 logged calls, in order, at the same call
sites, with no syscall result differing; 6 more were `cellSysmoduleLoadModule`
dependency loads RPCS3 logs under its caller's LR. The remaining 3 lost
calls (0.06%, each a `sys_cond_wait` or `sys_mutex_lock` right after a long
blocking wait on that thread) came from a queued re-release of a thread
that had meanwhile run on to a new breakpoint; releases now look at the
thread first. With that fix a second 1,200 s capture (`rpcs3_gdb11`, 3,497
records, the main thread a little further than before) has every one of
the 2,923 calls in its log that it should trace: 2,917 matched in order,
at the same sites, with the same syscall results, and 6 dependency loads
logged inside `cellSysmoduleLoadModule`. Nothing lost, no return
differing. Its "extra" calls (in the capture, not in the log) are functions
RPCS3 runs without a log line, e.g. `cellFs*` served by the firmware's
`libfs`. Speed varies with what the title does: 2.9 and 4.9 calls per
second in the two runs, against 1.2 with stepping.

### Divergences, ranked and classified

"Real" = the port's HLE differs from the reference in a way the title can see;
"benign" = a real difference the title has no reason to depend on; "noise" = an
artefact of a capture method or of the diff. Items #1-#6 below were fixed and
re-verified against the loss-free `rpcs3_gdb11` capture (`port3_allfixes.jsonl`,
`PORT_LANGUAGE=ja`, fresh scratch save, `--addr-map 0x40000000=0x30000000`).

| # | Function(s) | Port (before) | RPCS3 | Class | Status / Notes |
|---|---|---|---|---|---|
| 1 | `cellGcmGetReportDataAddressLocation(0, 1)` | `0x7FF696A14B00` | `0x32500000` | **real, high** | **Fixed** (`libs/video/cellGcmSys.c`, `tests/gcm_reports`): returns guest address in the IO `0x0E000000` main report area (or local window after labels); `0xBAD68000` walker reports write there; `GetReportDataLocation`/`GetTimeStampLocation` read it back. Gone from diff (`0x42500000` == `0x32500000` under `--addr-map`). |
| 2 | `cellGcmGetDefaultCommandWordSize`, `cellGcmGetDefaultSegmentWordSize` | `0x400`, `0x100` (hard-coded) | `0x3C000`, `0x2000` | **real, high** | **Fixed** (`libs/video/cellGcmSys.c`): returns `cmdSize / 4` from init (`0x3C000`) and `0x2000`. Gone from diff. PhyreEngine still wraps its ring and uses `GCM_RECYCLE_PARK_RETURN`. |
| 3 | GCM interrupt handlers (the title's VBlank/flip/user handler calling `cellGcmSetFlipImmediate`) | run on whichever game thread is in an HLE call (6 threads seen) | run on `_gcm_intr_thread`, created during GCM init | **real, medium-high** | **Fixed** (`GCM_INTR_THREAD=1` in `cellGcmSys.c` + `runtime/ppu/ppu_sysprx.cpp`; title default on port): handlers run on dedicated guest thread `_gcm_intr_thread`. Pairs 1:1 with RPCS3 (520 vs 136 calls, 0 divergences); `CRI Server Manager` now has 0 divergences. |
| 4 | `cellGcmSetPrepareFlip` | returns buffer id (0,1,0,1...) | returns flip-queue slot cycling 1..7, 0..7 | **real, medium** | **Fixed** (`libs/video/cellGcmSys.c`, `tests/gcm_reports`): allocates and returns flip-queue slot `(next + 1) & 7`, encodes `(slot << 4) | bufferId` in `GCM_PREPARE_MARKER` / pos-flip, tracks prepared slots via atomic bitmask `s_prepared_mask`, and maps `slot` in `cellGcmSetFlipImmediate` and `cellGcmGetDisplayBufferByFlipIndex`. 0 of 136 paired return divergences (was 136/136). |
| 5 | `cellMsgDialogProgressBarInc` (log method) | `0` | `0x8002B302` DIALOG_NOT_OPENED | real, low | **Fixed** (`libs/system/cellMsgDialog.h/.c`): fixed SDK error constants (`0x8002B301` PARAM, `0x8002B302` DIALOG_NOT_OPENED; were `0x8002B001`/`0x8002B010`) and validated `s_type` progress-bar count. Returns `0x8002B302` on type-`0x81` dialogs, matching RPCS3. |
| 6 | `cellFsStat`, `cellFsFstat` | mode/size/blksize written; times left 0 | also writes atime/mtime/ctime | benign | **Fixed** (`runtime/ppu/ppu_fs.cpp`): populates `st_atime`, `st_mtime`, `st_ctime` from `_stat64`/`_fstat64` (`stat`/`fstat` on POSIX). |
| 7 | user memory addresses (`sys_memory_allocate`, and through it `_cellSpursQueueInitialize`, `cellSpursCreateTasksetWithAttribute`, mutex addresses) | `0x4xxxxxxx` | `0x3xxxxxxx` | benign (layout) | GCM labels likewise (`0x2000xxxx` vs `0x4030xxxx`). Removed by `--addr-map 0x40000000=0x30000000`. |
| 8 | `_cellGcmInitBody` | context at the port's own address; IO buffer untouched | context in RPCS3's area; initial commands written at ioAddress+0x40 (`feed0000 feed0000 00040060...`) | benign (likely) | the port's RSX does not need guest-side init commands |
| 9 | SPURS opaque structures (`_cellSpursAttributeInitialize`, `cellSpursAddWorkload`, `cellSpursCreateTasksetWithAttribute`) | bytes differ | | benign for the port (its SPURS HLE is self-consistent) | would matter only if title PPU or SPU code read those fields |
| 10 | `cellPadGetData`/`cellPadSetActDirect` port index (log method) | 0 | 1 | setup | RPCS3's pads were Null |
| 11 | thread/mutex/cond ids written through out-pointers (`sys_ppu_thread_create`, `sys_mutex_create`, `sys_cond_create`) | `02` at +7 | `01000001` at +4 | noise (diff) | written runs are byte-granular, so an id that differs in some bytes is not compared as a word with the id map |
| 12 | `cellSysmoduleLoadModule` sequence | 0x1E and 0x9 loaded | (GDB) not loaded | noise (GDB loss) | gone with the loss-free capture, which has RPCS3 loading both. The log's extra `0x14`/`0x16` at the same call sites are RPCS3 logging its own dependency loads, so the earlier "RPCS3 loads 0x14 twice" lead was noise too |
| 13 | `sys_mutex_lock`/`sys_cond_signal`/`sys_mutex_unlock` id conflicts (`r3 0x4 vs 0x8500B500`, 11-42 calls each) | | | open (diff) | not GDB loss: they stay with the loss-free capture (the `sys_cond_wait r3 0` rows on CRI threads did go). Likely the byte-granular id runs (#11) binding the id map wrongly at create time; to confirm once runs are word-aligned |
| 14 | "Called on one side only" (cellFs*, cellAudio*, cellSail*, ...) | | | noise (span) | the GDB capture covers only the start of the port's boot, and the per-frame calls are filtered |

Classified items from the loss-free capture (`rpcs3_gdb11.jsonl`, `--addr-map 0x40000000=0x30000000`):
- `cellGameBootCheck` / `cellGameDataCheck` (`0x10E0A658` vs `0x027FFF00`): benign (host SSD free space ~270 GB vs RPCS3's 40 GB virtual HDD; RPCS3 also sets `sysSizeKB=4`).
- `SJISstoUTF8s`: setup (English overlay vs Japanese in RPCS3; completely gone when both run in Japanese).
- `cellGameContentPermit` / `cellFsReaddir`: benign (exact same paths and directory entries; RPCS3 zero-pads unused buffer tail bytes, and host directory order differs).
- `_sys_process_at_Exitspawn`, `cellGcmSetFlipMode`, `cellGcmGetConfiguration`: benign (void functions whose callers ignore `r3`).
- `sceNpTrophyGetGameInfo`: setup (existing save with unlocked trophies + EN overlay vs fresh JP save; 0 divergences when both use fresh JP saves).

### Open items for the tool

Closed (2026-11-24):

- **GDB record loss**: fixed, see "Completeness of the GDB capture" above
  and the stub table (no single-stepping; the `qC` thread recorded at every
  stop, after a `^C` too; `Hc` set before every `vCont;c`). Covered by a test
  that runs the capture loop against a simulated stub with RPCS3's
  semantics: the old loop loses 2-5 returns and 3-11 calls of 48 per seed,
  the new one none.
- **Ranking**: `--rank first` (default), by kind (`host`, `value`, `only`,
  `mem1`) then first occurrence. On the first title the host pointer (#1)
  is now first and the word sizes (#2) are in the top ten, where the old
  score put them below the frequent benign rows.
- **Address-region map**: `--addr-map 0x40000000=0x30000000` (#7). On the
  first title it removes `sys_memory_allocate`,
  `cellSpursCreateTasksetWithAttribute` and `_cellSpursQueueInitialize`
  from the list.

Still open:

- **In-game / late-stage captures**: boot-to-title-screen GDB capture is now
  solved via `--max-per-site N` (see Round 2 below: 6.5 min to the title
  screen, retiring 40 hot stubs after 12 hits each). Mid-stage / combat /
  save-load / trophy-unlock captures can use a savestate start
  (`--title <file>.SAVESTAT`, saved via RPCS3 GUI Emulation > Save State)
  with `--max-per-site 12`.

Closed (2026-11-25, Round 2 — deep post-boot audit & 3-repo pipeline):

- **Word-aligned written runs & monotonic port thread IDs**: both sides
  (`runtime/ppu/ppu_hle.cpp` and `tools/calltrace.py`) now step written runs
  in 4-byte words (closing #11/#13), and the port tracer assigns a unique
  monotonic calltrace `tid` per OS thread instead of recycling `ctx->thread_id`
  slots (fixing misattributed late threads such as `audio-dispatch` and
  `FixedAutoLoad`).
- **`--max-per-site N` breakpoint retirement**: `rpcs3_calltrace.py` retires
  hot entry breakpoints after `N` hits (never retiring `sys_ppu_thread_create`,
  and sweeping threads on retiring breakpoints before removal so nothing stalls
  or loses returns). `hle_diff.py` trims excess calls to retired functions
  before alignment so `--window` never overflows.
- **Baseline triage & library coverage**: `hle_diff.py` adds `--baseline`,
  `--coverage` (per-library import coverage matrix), and `--fail-on-new`.
- **Round 2 deep post-boot HLE audit** (`rpcs3_gdb12_deep.jsonl`, 759 calls in
  6.5 min through DLC, SaveData, Audio, SAIL movie, SpursJq, Sync, and title
  screen; 24 paired threads, 130+ paired imports across 16 libraries) uncovered
  and verified 5 more real HLE bugs (`tests/test_hle_deep_audit.c`,
  `tests/test_error_bases.c`, re-diffed with `port5_deepfixes.jsonl`, 0
  unresolved imports and 0 unclassified host/value divergences):
  1. `cellAudioOutGetState` / `cellAudioOutConfigure` (`libs/misc/cellAvconfExt.c/.h`):
     `CellAudioOutState` had `reserved[2]` instead of `reserved[6]`, shifting
     `downMixer` (+0x08), `soundMode` (+0x0C), and omitting `soundMode.layout`
     (+0x10). Now persists configured channel/encoder/downMixer and matches
     RPCS3's 20-byte output byte-for-byte.
  2. `CELL_PAD_ERROR_NO_DEVICE` & disconnected pad ports (`include/ps3emu/error_codes.h`,
     `libs/input/cellPad.c`): constant was `0x80121105` instead of `0x80121107`,
     and `cellPadGetData`/`cellPadSetActDirect` returned `0` on disconnected
     ports 1..6 instead of `0x80121107` without touching the output buffer.
  3. `cellSaveDataEnableOverlay` (`0xE7FA820B`, `libs/system/cellSaveData.c/.h`,
     `tools/nid_database.py`): was the last unresolved HLE import across the
     entire boot-to-title-screen trace; now implemented and registered.
  4. `cellSail` descriptor & allocator ABI (`libs/codec/cellSail.c/.h`):
     `cellSailPlayerCreateDescriptor` wrote `0` (NULL) for the first descriptor
     (now 1-based `1..16`); `cellSailPlayerAddDescriptor` returned `0` instead
     of the queued descriptor count (`>= 1`); `cellSailMemAllocatorInitialize`
     omitted its 3rd argument `pArg` at `+8`; fixed raw guest pointer write in
     `cellSailDescriptorGetUri`.
  5. `cellGameBootCheck` (`libs/system/cellGame.c`): `sysSizeKB` set to `4`
     matching RPCS3.
- **Round 2b real `cellSail` / `cellAudio` / `cellGcm` movie playback audit**
  (`port7_sail_fixed.jsonl` with `SAIL_MOVIES=1 PORT_LOGOS=1` vs
  `rpcs3_gdb12_deep.jsonl`, hitting all 33/33 `cellSail` and 13/13 `cellAudio`
  imported functions on both sides) uncovered and verified 6 more real PS3 ABI
  bugs (`tests/test_hle_deep_audit.c`, `tests/test_gcm_io_alloc.c`, 0 unresolved
  imports, 0 unclassified host/value divergences):
  1. `cellGcmGetLastFlipTime` (`libs/video/cellGcmSys.c`) & shared `system_time_t`
     clock (`runtime/syscalls/sys_timer.h/.c`, `runtime/ppu/ppu_sysprx.cpp`,
     `libs/audio/cellAudio.c`): `cellGcmGetLastFlipTime()` returned raw QPC
     nanoseconds (1000x too large) and `cellAudioGetPortTimestamp()` anchored to
     raw Windows QPC uptime (~3.36 days), whereas PS3 hardware & RPCS3 return
     boot-relative microseconds (`system_time_t`) across all three APIs
     (`sys_time_get_system_time`, `cellGcmGetLastFlipTime`,
     `cellAudioGetPortTimestamp`), which titles feed directly into
     `cellSail*AdapterUpdateAvSync`. All three now share `ps3_system_time_us()`.
  2. `cellSailPlayerOpenStream` / `CloseStream` / `Start` / `Stop`
     (`libs/codec/cellSail.h/.c`): wrong signatures dropped `userParam`
     (`CellSailFuture*` in `r4` for Open/Close/Stop and `r5` for Start), so
     `PLAYER_CALL_COMPLETED` received `userParam = 0`, skipping `cellSailFutureSet`
     and causing two 100 ms `cellSailFutureGet` timeout stalls per movie (which
     also skipped the first ~172 ms of `logo.AVI`). Now forwarded cleanly;
     video starts at `pts = 0`.
  3. `cellSailGraphicsAdapterPtsToTimePosition` &
     `cellSailSoundAdapterPtsToTimePosition` (`libs/codec/cellSail.c`): now
     reject `CELL_SAIL_INVALID_PTS` (`0xFFFFFFFFFFFFFFFF`) with `0x80610702`
     without modifying `*pTime` (matching RPCS3 LLE `libsail`) and use
     overflow-safe 90 kHz → µs math.
  4. `cellSailSoundAdapterGetFormat` (`libs/codec/cellSail.c`): `chLayout` @+8
     fixed to `2` (`CELL_SAIL_AUDIO_CHLAYOUT_2CH`, was `0`) and `+0x0C`/`+0x10`
     zeroed (were `0xFFFFFFFF`/`~0ULL`); exact byte-for-byte match with RPCS3
     (`01 02 01 00 00 00 bb 80 00 00 00 02 00 00 00 00`).
  5. `cellSailGraphicsAdapterGetFormat` & `cellSailAviMovieGetMovieInfo`
     (`libs/codec/cellSail.c`, `libs/codec/sail_movie.h`,
     `libs/codec/sail_movie_mf.cpp`): queried `MF_MT_FRAME_RATE` via
     `sail_movie_fps()`, mapping `30000/1001` → `frameRate = 3` @+3 and
     `colorMatrix = 0xFF` @+0x10 (exact 32-byte match with RPCS3), and reporting
     exact `scale`/`rate`/`length` (`1001`/`30000`/`156` → `5205 ms = 0x1455`,
     matching RPCS3 exactly).
  6. `cellSailSoundAdapterGetFrame` & `cellSail*AdapterUpdateAvSync`
     (`libs/codec/cellSail.c`): sound adapter now emits 1-based monotonic frame
     tags (`1, 2, 3...`, matching RPCS3 & graphics adapter), and `UpdateAvSync`
     uses the 3-argument `(pSelf, tag, timeStamp)` ABI.

**Round 3 (input, video-out, sync, and codec ABI audit, 2026-11-25).**
Capturing in-menu (`port8_ingame.jsonl`, 794k calls) and Story Ch. 1
(`port9_stage1.jsonl`, 368k calls) traces, running `hle_diff.py
--no-default-volatile` against `rpcs3_gdb12_deep.jsonl`, and running a targeted
local RPCS3 GDB capture with `Mouse: "Null"` and `Keyboard: "Null"`
(`rpcs3_null_mouse_io.jsonl`, 52 calls) exposed a class of bugs previously
masked by `DEFAULT_VOLATILE` plus static ABI bugs in `cellVideoOut`, `cellSync`,
and `cellPamf`:

- **Toolkit upgrade (`tools/hle_diff.py`):** Even for `DEFAULT_VOLATILE`
  functions (input polls, timestamps), if both traces return CELL error codes
  (`is_error(ra) and is_error(rb)`) that disagree (`ra != rb`), `hle_diff.py`
  now reports the return-code divergence (tested in `test_hle_diff.py`
  `test_volatile_error_mismatch`). On the pre-fix `port7_sail_fixed.jsonl`
  trace this automatically catches `cellKbRead` (`0x80121205 vs 0x80121007`).
- **Fixes verified (`port_audit_20261125_043352.jsonl` vs `rpcs3_gdb12_deep.jsonl`
  and `rpcs3_null_mouse_io.jsonl`, 0 unresolved imports, 0 unclassified
  host/value divergences):**
  1. `CELL_ERROR_BASE_KB` / `CELL_KB_ERROR_*` (`include/ps3emu/error_codes.h`,
     `libs/input/cellKb.h/.c`): fixed base `0x80121200` → `0x80121000` and
     `CELL_KB_ERROR_NO_DEVICE` `| 0x05` (`0x80121205`) → `| 0x07` (`0x80121007`,
     verified directly in RPCS3 GDB), and stopped zeroing guest `CellKbData` on
     `NO_DEVICE` (RPCS3 `wr: []`).
  2. `CELL_ERROR_BASE_MOUSE` / `CELL_MOUSE_ERROR_*` / 6-byte `CellMouseData`
     (`include/ps3emu/error_codes.h`, `libs/input/cellMouse.h/.c`): fixed base
     `0x80121300` → `0x80121200` and `CELL_MOUSE_ERROR_NO_DEVICE` `0x80121305` →
     `0x80121207` (verified directly in RPCS3 Null-mouse GDB capture); stopped
     zeroing guest buffers on `NO_DEVICE`; fixed `mouse_write_data()` writing 8
     bytes instead of 6 (`sizeof(CellMouseData) == 6`; RPCS3 GDB proved bytes
     `+6..+7` remain untouched); fixed `cellMouseGetDataList()` stride `8` → `6`;
     and raised `CELL_MOUSE_MAX_MICE` `2` → `127` (PS3 `CELL_MAX_MICE`).
  3. `CELL_ERROR_BASE_VIDEO` / `CELL_VIDEO_OUT_ERROR_*` & `cellVideoOutGetState`
     (`include/ps3emu/error_codes.h`, `libs/video/cellVideoOut.h/.c`): fixed
     base `0x8002B100` (`| 0x01..0x08`) → `0x8002B220` (`| 0x00..0x08`,
     matching PS3 `sysutil_video.h`), and fixed secondary output state `0`
     (`ENABLED`) → `1` (`DISABLED`).
  4. `cellSyncLFQueue*` (`libs/sync/cellSync.c`): replaced recursive calls in
     `cellSyncLFQueuePush`/`Pop` (which re-applied `GUEST_PTR` to already
     host-translated pointers on contention) with retry loops, and fixed
     `cellSyncLFQueueGetDirection`/`Depth`/`Size` to write big-endian guest
     `u32` values (`ps3_bswap32`).
  5. `cellPamf` (`libs/codec/cellPamf.c`): fixed missing `GUEST_PTR` in
     `cellPamfStreamTypeToEsFilterId`, added `!reader->pamfAddr` NULL guards in
     `GetPresentationStartTime`/`EndTime`/`GetMuxRateBound`/`get_stream_desc_raw`
     /`GetNumberOfEp`/`GetEp`, and fixed big-endian guest writes in
     `cellPamfReaderGetStreamInfo`.

### Round 4 — Error-Base Sweep & Static Endian / Struct-Layout Audit (2026-11-25)

Running `tools/audit_guest_ptrs.py` and `tools/endian_audit.py` across all 196
files under `libs/`, paired with a clean-room PPU probe ELF executed on stock
local RPCS3 v0.0.43-20645 (firmware 4.93, including Sony LLE `libsre.sprx`,
`libjpgdec.sprx`, `libpngdec.sprx`, `libgifdec.sprx`, and `libspurs_jq.sprx`),
uncovered 13 module error-base/code bugs and 5 high-impact guest-memory struct
layout / host-pointer bugs:

- **Error bases & module error codes verified live against stock RPCS3**
  (`include/ps3emu/error_codes.h` + module headers, locked down in
  `tests/test_error_bases.c`):
  - `CELL_ERROR_BASE_SYSUTIL`: `0x8002B000` → `0x8002B100` (`VALUE = 0x8002B102`).
  - `CELL_ERROR_BASE_ADEC`: `0x80610200` → `0x80610000` (`ARG = 0x80610003`);
    added `CELL_ERROR_BASE_DMUX` (`0x80610200`, `ARG = 0x80610201`).
  - `CELL_PAMF_ERROR_*` (`libs/codec/cellPamf.h`): fixed `0x806103xx` collision
    with `cellAtrac` → `0x806105xx` (`INVALID_PAMF = 0x80610502`,
    `INVALID_ARG = 0x80610503`, `UNKNOWN_TYPE = 0x80610504`).
  - `CELL_VPOST_ERROR_*` (`libs/codec/cellVpost.h`): fixed `0x806100xx`
    collision with `cellAdec` → `0x806104xx` (`C_ARG_HDL_INVALID = 0x80610471`).
  - `CELL_ERROR_BASE_JPG` / `CELL_GIFDEC_ERROR_BASE`: fixed `JPG` `0x80611300` →
    `0x80611100` (`0x80611103`) and `GIF` `0x80611400` → `0x80611300`
    (`0x80611303`), keeping `PNG = 0x80611200` (`0x80611203`).
  - `CELL_ERROR_BASE_FIBER`: `0x80410800` → `0x80760000` (`NULL_POINTER = 0x80760011`).
  - `CELL_ERROR_BASE_USBD`: `0x80110100` → `0x80110000` (`NOT_INIT = 0x80110001`).
  - `CELL_ERROR_BASE_HTTP` / `cellHttp.h`: `0x80710100` → `0x80710000`
    (`NOT_INITIALIZED = 0x80710002`, `NO_CONTENT_LENGTH = 0x80710017`).
  - `CELL_ERROR_BASE_SSL` / `cellSsl.h`: `0x80720100` → `0x80740000`
    (`NOT_INITIALIZED = 0x80740001`, `INVALID_ARG = 0x80740004`).
  - `CELL_USERINFO_ERROR_BASE` (`libs/system/cellUserInfo.h`): `0x8002B200` →
    `0x8002C300` (`NOUSER = 0x8002C304`).
  - `CELL_OSK_ERROR_*` (`libs/misc/cellOskDialog.h`): fixed `0x8002B3xx`
    collision with `cellMsgDialog` → `0x8002B5xx` (`INVALID_PARAMETER = 0x8002B504`).
  - `CELL_MIC_ERROR_*` (`libs/audio/cellMic.h`): fixed swapped
    `ALREADY_INITIALIZED = 0x80140101`, `NOT_INITIALIZED = 0x80140103`, and
    `DEVICE_NOT_FOUND = 0x8014010E`.
  - `CELL_VOICE_ERROR_*` (`libs/audio/cellVoice.h`): unified
    `INVALID_ARGUMENT` with `ARGUMENT_INVALID = 0x80310805` and moved
    `OUT_OF_MEMORY` off the `0x80310805` collision (`0x80310806`).
  - `CELL_RESC_ERROR_*` (`libs/video/cellResc.h`): fixed `BAD_ARGUMENT`
    `0x80210303` → `0x80210304` and `BAD_ALIGNMENT` → `0x80210303`.
  - `SCE_NP_BASIC_ERROR_*` (`libs/network/sceNpBasic.h`): fixed `0x8002AAxx`
    collision with `sceNp` → `0x8002A66x` (`NOT_INITIALIZED = 0x8002A662`).
- **Guest-memory struct layout & host-pointer fixes** (verified byte-for-byte
  against stock RPCS3 and tested in `tests/test_hle_deep_audit.c`):
  1. `CellSyncBarrier` (`libs/sync/cellSync.{h,c}`): shrunk from 12 bytes to
     Sony `libsre.sprx`'s exact 4-byte BE state machine (`{u16 value, u16 count}`
     with bit-15 drain phase `0x8000`), fixing an 8-byte guest memory overwrite.
  2. `CellSyncRwm` (`libs/sync/cellSync.{h,c}`): fixed to exact 16-byte BE layout
     (`{u16 readers, u16 writers, u32 size, u64 ea_buffer}`), eliminating both
     an 8-byte overwrite and a 64-bit host pointer stored in guest RAM, and
     enforcing the 128-byte size multiple (`CELL_SYNC_ERROR_INVAL`).
  3. `CellSyncLFQueue` (`libs/sync/cellSync.{h,c}`): replaced host `u8* buffer`
     field with 32-bit guest `buffer_ea`, eliminating host-pointer storage in
     guest memory.
  4. `CellVideoOutDeviceInfo` (`libs/video/cellVideoOut.{h,c}`): added missing
     20-byte `CellVideoOutColorInfo` at `+0x0C..+0x1F` so `availableModes[32]`
     sits at PS3 offset `+0x20` (`sizeof == 0x120`), fixed `HDMI = 1`,
     `state = 1`, BE `latency`, BE `gamma`, and BE `refreshRates = 0x0005`.
  5. `CellAudioOutDeviceInfo` / `CellAudioOutSoundMode`
     (`libs/misc/cellAvconfExt.{h,c}`): added missing BE `u16 latency` at `+0x06`
     and BE `u32 layout` inside each 8-byte mode entry (`availableModes` at
     `+0x08`, `sizeof == 0x88`), and fixed `state = 1`.
- **Verification:** `test_error_bases.c`, `test_hle_deep_audit.c`,
  `libs/audio/tests/test_voice_port_control.c`, `libs/codec/tests/test_adec_abi.c`,
  `libs/network/tests/test_np_basic_after_np_init.c`, `test_hle_diff.py` (22/22),
  `endian_audit.py` (62 → 58 suspects), and `port_audit_20261125_051644.jsonl`
  (490,266 calls, 0 unresolved imports, 0 unclassified `host`/`value` divergences).

**Round 5 (`cellL10n`, `cellSpursJq`, `cellSync2`, `cellDaisy`, and `cellUserInfo` ABI & endianness audit, 2026-11-25).**
A follow-up clean-room PPU probe ELF executed on stock local RPCS3 (firmware 4.93,
including Sony LLE `libl10n.sprx`, `libspurs_jq.sprx`, and `libsync2.sprx`)
verified exact error bases, struct layouts, return-code enums, and guest-memory
ABIs across five remaining high-suspect modules:

- **`cellL10n` (`libs/font/cellL10n.{h,c}`):**
  - Consolidated all UTF-8/16/32/UCS-2 string converters (`UTF8stoUTF16s`,
    `UTF16stoUTF8s`, `UTF8stoUTF32s`, `UTF32stoUTF8s`, `UTF16stoUTF32s`,
    `UTF32stoUTF16s`, `UTF8stoUCS2s`, `UCS2stoUTF8s`) onto guest EAs with
    big-endian lengths and code units (`vm_read16/32`, `vm_write16/32`),
    supporting `dst == NULL` size-query mode, exact unit conversion without
    overwriting past output, and real `L10nResult` return codes
    (`0 = ConversionOK`, `1 = SRCIllegal`, `2 = DSTExhausted`,
    `3 = ConverterUnknown`).
  - Aligned single-character converters (`UTF8toUTF16`, `UTF16toUTF8`,
    `UTF8toUTF32`, `UTF32toUTF8`, `UTF16toUTF32`, `UTF32toUTF16`, `UTF8toUCS2`,
    `UCS2toUTF8`), `UTF8Len`/`UTF16Len`, `UTF8toUTF16Size`/`UTF16toUTF8Size`,
    and `l10n_convert*` to the live-verified `libl10n.sprx` guest ABI, while
    preserving the existing Shift-JIS guest converters (`SJISstoUTF8s` etc.).
- **`cellSpursJq` (`include/ps3emu/error_codes.h`, `libs/spurs/cellSpursJq.{h,c}`):**
  - Added `CELL_ERROR_BASE_SPURS_JQ` (`0x80410A00`) and replaced sequential
    `0x80410A01..0A` codes with the real SPURS errno-offset encoding
    (`INVAL = 0x80410A02`, `NULL_POINTER = 0x80410A11`, etc., verified on LLE
    `libspurs_jq.sprx`).
  - Converted top-half queue/port/attribute functions to big-endian
    (`ps3_bswap32`, `vm_read32`/`vm_write32`), resolving the host-LE vs guest-BE
    slot mismatch against the SPU-executing `_cellSpursCreateJobQueue*` bottom
    half for `slot >= 1`.
- **`cellSync2` (`include/ps3emu/error_codes.h`, `libs/sync/cellSync2.{h,c}`):**
  - Fixed `CELL_SYNC2_ERROR_*` base from `0x8041014x` to `CELL_ERROR_BASE_SYNC2`
    (`0x80410C00`, verified `0x80410C11` on LLE `libsync2.sprx`).
  - Expanded `CellSync2MutexAttribute`, `CellSync2CondAttribute`, and
    `CellSync2SemaphoreAttribute` from bogus 4–8 byte structs to the live-verified
    128-byte `libsync2.sprx` layouts (`sdkVersion` @+0, BE `threadTypes`/`maxWaiters`,
    `name[32]`, `reserved[...]`), matching `CellSync2QueueAttribute`.
  - Fixed all missing `GUEST_PTR` translations, replaced 64-bit host pointers in
    guest memory (`Sync2CondInternal.mutex` → `u32 mutex_ea`,
    `Sync2QueueInternal.buffer` → `u32 buffer_ea`), and added atomic value
    tracking for Windows `Sync2SemInternal.value`.
- **`cellDaisy` (`libs/spurs/cellDaisy.c`):**
  - Fixed a double-`GUEST_PTR` crash in `cellDaisyCreatePipe` and converted all
    pipe handle & `CellDaisyPipeAttribute` accesses to big-endian (`vm_read32`/
    `vm_write32`, `ps3_bswap32`).
- **`cellUserInfo` (`libs/system/cellUserInfo.c`):**
  - Replaced direct host invocation of guest OPD `callback(CELL_OK, ...)` in
    `cellUserInfoSelectUser_ListSet` with `cellSysutilQueueGuestCallbackArgs`,
    and switched local `BE32`/`GUEST_PTR` macros to `ps3emu/endian.h` +
    `ppu_memory.h`.
- **Verification:** `endian_audit.py` suspects dropped 59 → 36 (**23 cleared**,
  0 remaining in all 5 target modules); all 5 standalone C test suites pass
  (`test_error_bases.c`, extended `test_hle_deep_audit.c`,
  `test_voice_port_control.c`, `test_adec_abi.c`, `test_np_basic_after_np_init.c`);
  `audit_hle.py --rebuild --capture-port --test --diff --sync-patch --check-kb --fail-on-new`
  exited `0` (`test_hle_diff.py` 22/22, `port_audit_20261125_055039.jsonl`:
  430,181 calls, 0 unresolved imports, 0 unclassified `host`/`value` divergences).

**Round 6 (static guest-pointer/entry-call/OPD-callback sweep + second error-base probe, 2026-11-25).**
Running `audit_guest_ptrs.py`, `audit_entry_calls.py`, a full `libs/` guest-OPD
callback scan, and a 24-module clean-room PPU probe ELF against stock local RPCS3
(firmware 4.93) closed every remaining static guest-pointer / entry-call / direct
callback defect across `ps3recomp/libs/` and fixed 9 more PS3 SDK error bases:

- **Direct guest OPD callback fixes (4 host segfault fixes):**
  - `libs/misc/cellMusicExport.c`, `libs/misc/cellPhotoExport.c`,
    `libs/misc/cellPhotoImport.c`, and `libs/misc/cellVideoExport.c`: replaced
    direct host C function-pointer invocations of guest OPD `callback(...)` with
    `cellSysutilQueueGuestCallbackArgs((u32)(uintptr_t)callback, ev)`.
- **Static guest-pointer & entry-point call cleanups (`0` suspects / `0` worth-a-look):**
  - `libs/system/cellRtc.c`: extracted static host helpers `rtc_tick_to_dt_host`
    and `rtc_dt_to_tick_host` so `cellRtcTickAddYears` and `cellRtcTickAddMonths`
    no longer call HLE entry points `cellRtcSetTick`/`cellRtcGetTick` with local
    host stack addresses (`audit_entry_calls.py` 4 warnings → 0).
  - `libs/system/cellSaveData.c`: `cellSaveDataAutoSave2` now translates a local
    `dirName_h` for logging and forwards the raw guest `dirName` EA to
    `cellSaveDataAutoSave` (`audit_entry_calls.py` 5 → 0 total).
  - `libs/spurs/cellSpurs.c`: replaced `sizeof(*attr)` with
    `sizeof(CellSpursTasksetAttribute)` in `cellSpursCreateTasksetWithAttribute`
    (`audit_guest_ptrs.py` 1 → 0 total).
- **Live RPCS3-verified PS3 error bases & codes (9 modules):**
  - `CELL_RTC_ERROR_*` (`include/ps3emu/error_codes.h`, `libs/system/cellRtc.{h,c}`):
    base `0x80010600` (`INVALID_POINTER = 0x80010602`, `INVALID_YEAR = 0x80010621`,
    replacing `CELL_EINVAL = 0x80010002` across `cellRtc.c`).
  - `CELL_K2C_ERROR_*` (`libs/misc/cellKey2char.h`): base `0x80121600` → `0x80121300`
    (`INVALID_HANDLE = 0x80121302`).
  - `CELL_CAMERA_ERROR_*` (`libs/hardware/cellCamera.h`): fixed swapped offsets
    (`ALREADY_INITIALIZED = 0x80140801`, `NOT_INITIALIZED = 0x80140803`,
    `INVALID_ARGUMENT = 0x80140804`).
  - `CELL_JPGENC_ERROR_*` / `CELL_PNGENC_ERROR_*` (`libs/codec/cellJpgEnc.h`,
    `cellPngEnc.h`): moved off `cellJpgDec`/`cellPngDec` collisions (`0x8061110x`/
    `0x8061120x`) to live-verified `0x8061119x` / `0x8061129x` sub-ranges
    (`INVALID_ARGUMENT = 0x80611191` / `0x80611291`).
  - `CELL_PHOTO_IMPORT_ERROR_*` (`libs/misc/cellPhotoImport.h`): base `0x80610900`
    → `0x8002C700` (`INVALID_ARGUMENT = 0x8002C703`).
  - `SCE_NP_COMMERCE2_ERROR_*` (`libs/network/sceNpCommerce.h`,
    `sceNpCommerce2.h`): unified conflicting `0x800243xx`/`0x800244xx` headers
    onto real base `0x80023000` (`NOT_INITIALIZED = 0x80023001`).
  - `SCE_NP_CLANS_ERROR_*` (`libs/network/sceNpClans.h`): base `0x80022300` →
    `0x80022700` (`NOT_INITIALIZED = 0x80022702`).
  - `SCE_NP_TUS_ERROR_*` (`libs/network/sceNpTus.h`): base `0x80022E00` →
    `0x8002A100` (`NOT_INITIALIZED = 0x8002A102`, sharing NP Community base).
  - Also dumped `CellSpursAttribute` from live `_cellSpursAttributeInitialize`
    (BE `revision @+0`, `sdkVersion @+4`, `nSpus @+8`, `spuPriority @+0x0C`,
    `ppuPriority @+0x10`, `exitIfNoWork @+0x14`) for Round 7 `cellSpurs` work.
- **Verification:** `audit_guest_ptrs.py` = 0 suspects, `audit_entry_calls.py` = 0
  worth-a-look; `test_error_bases.c`, `test_hle_deep_audit.c`, and
  `test_np_commerce2.c` all pass; `audit_hle.py --rebuild --capture-port --test
  --diff --sync-patch --check-kb --fail-on-new` exited `0` (`test_hle_diff.py`
  22/22, `port_audit_20261125_060501.jsonl`: 434,266 calls, 0 unresolved imports,
  0 unclassified `host`/`value` divergences).

### Round 7: `cellSpurs` big-endian attributes, `cellSaveData` list marshalling, `cellSheap` EA fix & third error-base sweep (2026-11-25)

Probed all four `cellSpurs` attribute structs (`CellSpursAttribute`,
`CellSpursTasksetAttribute`, `CellSpursTaskAttribute`, `CellSpursWorkloadAttribute`)
and the remaining unprobed `libs/misc/*.h` and `libs/network/*.h` modules live
against stock local RPCS3 v0.0.43-20645 (firmware 4.93, Sony LLE `libsre.sprx`
and `libhttp.sprx`) using clean-room PPU probe ELFs with `0xAA`-sentinel dumps:

- **All 8 `cellSpurs` `endian_audit.py` suspects eliminated (`libs/spurs/cellSpurs.{h,c}`):**
  - `CellSpursAttribute` (512 B): big-endian `revision @+0x00`, `sdkVersion @+0x04`,
    `nSpus @+0x08`, `spuPriority @+0x0C`, `ppuPriority @+0x10`, `exitIfNoWork @+0x14`,
    `prefix[15] @+0x15`, `prefixSize @+0x24`, `flags @+0x28` (`0x10000000` for SPU printf).
  - `CellSpursTasksetAttribute` (512 B): big-endian `revision @+0x00`, `sdkVersion @+0x04`,
    `args @+0x08`, `priority[8] @+0x10`, `maxContention @+0x18`, `name @+0x1C`,
    `tasksetSize @+0x20` (default `0x1900`), `enableClearLs @+0x24`. Resolved
    `_cellSpursTasksetAttributeInitialize` out of the live port vs RPCS3 divergence
    table completely (0 divergences, dropped from `hle_baseline.json`).
  - `CellSpursTaskAttribute` (256 B): big-endian `revision @+0x00`, `sdkVersion @+0x04`,
    `eaElf @+0x08`, `eaContext @+0x10`, `sizeContext @+0x18`, inline 16-byte
    `lsPattern @+0x20`, inline 16-byte `argument @+0x30` (preserving R8/DESC/LEGACY
    env compatibility in `_cellSpursTaskAttributeInitialize`).
  - `CellSpursWorkloadAttribute` (512 B): unified `cellSpursWorkloadAttributeInitialize`
    onto the live-verified `WKATTR_*` BE layout (`pm @+0x08`, `size @+0x0C`,
    `data @+0x10`, `priority @+0x18`, `minContention @+0x20`, `maxContention @+0x24`).
- **`cellSaveData` list callback marshalling (`libs/system/cellSaveData.c`):**
  - Confirmed `savedata_execute()` already dispatches `funcStat`/`funcFile` via
    `g_ps3_guest_caller` (cleaned up stale comments).
  - Fixed `dispatch_func_select()` 8-byte scratch overflow (`SAVEDATA_LISTSET_SIZE = 24u`
    instead of `SAVEDATA_STATSET_SIZE = 16u`), committed `setBuf->buf` before writing
    `dirList`, propagated callback-mutated `userdata` from `funcList` to `funcStat`,
    returned `CELL_OK` on `OK_LAST`/`OK_LAST_NOCONFIRM` in `ListSave2`/`ListLoad2`,
    and rejected `dirListMax > CELL_SAVEDATA_DIRLIST_MAX` with `CELL_SAVEDATA_ERROR_PARAM`.
- **`cellSheap` host-pointer leak fix (`libs/misc/cellSheap.c`):**
  - `cellSheapAllocate()` now returns a 32-bit guest EA (`base_ea + aligned_offset`)
    instead of leaking a 64-bit host `vm_base + ...` pointer into `r3`, and
    `cellSheapFree()` matches guest EAs.
- **9 live RPCS3-verified PS3 error bases/codes (`include/ps3emu/error_codes.h` + headers):**
  - `CELL_REC_ERROR_*` / `CELL_GAME_REC_ERROR_*` (`cellGameRecording.h`): `0x80610700` → `0x8002C500` (`INVALID_VALUE = 0x8002C503`, `INVALID_STATE = 0x8002C506`).
  - `CELL_MUSIC_EXPORT_ERROR_*` (`cellMusicExport.h`): `0x80610600` → `0x8002C600` (`INVALID_ARGUMENT = 0x8002C603`).
  - `CELL_VIDEO_EXPORT_ERROR_*` (`cellVideoExport.h`): `0x80610500` → `0x8002CA00` (`INVALID_ARGUMENT = 0x8002CA03`).
  - `CELL_SUBDISPLAY_ERROR_*` (`cellSubdisplay.h`): `0x80029500` → `0x80029800` (`NOT_INITIALIZED = 0x80029855`).
  - `CELL_SHEAP_ERROR_*` (`cellSheap.h`): `0x80410400` → `0x80410300` (`INVAL = 0x80410302`, `ALIGN = 0x80410310`).
  - `SCE_NP_MATCHING2_ERROR_*` (`sceNpMatching2.h`): `0x80022C00` → `0x80022300` (`NOT_INITIALIZED = 0x80022303`).
  - `SCE_NP_SIGNALING_ERROR_*` (`sceNpSignaling.h`): `0x80022A00` → `0x8002A800` (`NOT_INITIALIZED = 0x8002A801`).
  - `SCE_NP_SNS_FB_ERROR_NOT_INITIALIZED` (`sceNpSns.h`): `0x80024501` → `0x80024512` (`INVALID_ARGUMENT = 0x80024503` confirmed).
  - `SCE_NP_UTIL_ERROR_*` (`sceNpUtil.h`): `0x80022500` → `0x8002AA00` (`NOT_INITIALIZED = 0x8002AA01`, shared NP base).
- **Verification:** `endian_audit.py --module cellSpurs` = **0 suspects** (8 → 0;
  overall 36 → 28), `audit_guest_ptrs.py` = 0, `audit_entry_calls.py` = 0; all 6
  standalone C suites pass (`test_error_bases.c`, `test_hle_deep_audit.c`, new
  `tests/test_spurs_attributes.c`, extended `test_savedata_user_autosave.c`,
  `test_np_matching2.c`, `test_np_commerce2.c`); full `audit_hle.py --rebuild
  --capture-port --test --diff --sync-patch --check-kb --fail-on-new` exited `0`
  (`test_hle_diff.py` 22/22, `port_audit_20261125_063316.jsonl`: 460,123 calls,
  0 unresolved imports, 0 unclassified `host`/`value` divergences, and
  `_cellSpursTasksetAttributeInitialize` resolved out of the diff).

### Round 8: `cellSyncLFQueue` line layout, `cellGifDec`/`cellJpgDec` structs, GCM display-info EA & fourth error-base sweep (2026-11-25)

Clean-room PPU probe ELFs against stock local RPCS3 v0.0.43-20645 with firmware
4.93 LLE `libsync`, `libgifdec`, `libjpgdec`, `libsysutil_*`, `libgem`,
`libhttp`, `libfontFT` (`0xAA` sentinel dumps, `r3` via `sys_tty_write`):

- **`CellSyncLFQueue` (`libs/sync/cellSync.{h,c}`):** Sony's init on a zeroed
  128-byte line writes BE `size @+0x10`, `depth @+0x14`, `u64 buffer @+0x18`,
  `direction @+0x24` (plus unmodelled `+0x20 = 0xFFFFFFFF`, `+0x2C = 2` for
  dir 2). The HLE struct was a host-native 32-byte layout; it is now the 128-byte
  line with that header and private ring state at `+0x40..+0x4F`. NULL →
  `0x80410111`, queue `+4` → `0x80410110` (`ALIGN`, now enforced), `0xAA`-filled
  line → `0x8041010F` (`STAT`, not modelled).
- **`cellGifDec`/`cellJpgDec`:** `CellXxxDecSrc` holds 32-bit `fileName` and
  `streamPtr` EAs (the HLE read an inline `char[]` and a `u64`, shifting every
  later field). `CellGifDecInfo` = 8 BE words with `SSizeOfGlobalColorTable =
  (packed & 7) + 1`; `CellGifDecOutParam` = 32 bytes including `outputBitDepth
  @+0x14`; `CellJpgDecOutParam` uses `+0x00..+0x23`; `CellJpgDecInParam` is
  `commandPtr, downScale, method, outputMode, outputColorSpace, u8
  outputColorAlpha`.
- **Host-pointer scan:** `cellGcmGetDisplayBufferByFlipIndex` (NID `0x371674CF`,
  registered) and `cellGcmGetDisplayInfo` returned `&s_display_buffers[]`. They
  now publish a BE `CellGcmDisplayInfo` mirror at `VM_HLE_INJECT_BASE + 0x7000`
  and return its EA. `cellGcmGetTileInfo`/`GetZcullInfo` still return host
  pointers but are not NID-registered.
- **Error bases:** `CELL_BGDL 0x8002B000`, `CELL_IMEJP 0x8002BF00`,
  `CELL_MUSIC_DECODE(2) 0x8002C100`, `CELL_PHOTO_EXPORT 0x8002C200`,
  `CELL_PRINT 0x8002C400`, `CELL_VIDEO_UPLOAD 0x8002D000`, `CELL_GEM 0x80121800`,
  `CELL_HTTPS` on the shared `0x80710000`, `CELL_FONTFT 0x80540000`.
- **Remaining `endian_audit.py` HLE suspects are false positives:** `cellPamf`
  keeps reader state in a host shadow table keyed by the guest EA, and
  `sceNpGetOnlineId` writes only `char` arrays.
- **Verification:** `test_error_bases.c`, `test_hle_deep_audit.c`, new
  `test_imgdec_layouts.c` (expects the Sony-measured words) and
  `test_gcm_io_alloc.c` pass; the full `audit_hle.py` cycle is recorded in the
  the port's Round 8 handover.

### Round 9: `CellSpursJobQueueAttribute` layout, the rest of the `CellSyncLFQueue` line, `cellGemEnd` (2026-11-26)

The boot trace had no new `host`/`value` divergences. Its first real `mem1`
divergence in a title-used function was `cellSpursJobQueueAttributeInitialize`:
RPCS3 (LLE `libspurs_jq`) wrote 16 bytes at `arg0+0x04`, the port 32 bytes at
`arg0+0x00` in a different layout. Clean-room probe ELFs (same rig as Round 8;
`0xAA`/zero buffers, `r3` and buffer words via `sys_tty_write`) on firmware
4.93 `libspurs_jq.sprx`, `libsre.sprx` and `libgem.sprx` measured:

- **`CellSpursJobQueueAttribute` (`libs/spurs/cellSpursJq.{h,c}`):**
  `Initialize` writes `+0x04..+0x13` only (`+0x00` is left as is, no alignment
  check): BE `maxGrab = 4 @+0x04`, `maxSizeJobDescriptor = 0x100 @+0x08`, four
  flag bytes `@+0x0C..+0x0F` (`submitWithEntryLock`, `doBusyWaiting`,
  `isHaltOnError`, `isJobTypeMemoryCheck`, default 0, stored as the low byte of
  the argument), `maxNumJobsOnASpu = 0xFF @+0x10`. `SetMaxGrab` accepts 1..16,
  `SetMaxSizeJobDescriptor` 0x100..0x380 in steps of 0x80,
  `SetGrabParameters(attr, maxNumJobsOnASpu, maxGrab)` 0..0xFF and 1..16; a
  rejected value returns `0x80410A02` and changes nothing, NULL returns
  `0x80410A11`. The HLE wrote a made-up `{maxJobs, maxGrab, priorities[8],
  flags}` layout and had only two of the eight entry points.
- **`CellSyncLFQueue` (`libs/sync/cellSync.{h,c}`):** per direction, `+0x20` is
  `0xFFFFFFFF` (dir 0..2) or `0xFFFF0000` (dir 3), `+0x28` is 0 or `0xFFFFFFFF`
  (dir 3), `+0x2C = 2` always, dir 3 also sets `+0x30`/`+0x50 = 0xFFFF0000` and
  bit 0 of the buffer EA, and `eaSignal` is a BE `u64 @+0x70` for every
  direction. A line holding `+0x2C = 2` is treated as initialised: the same
  arguments return `CELL_OK`, any change `INVAL` (so dir 3 never re-inits); any
  other non-zero line returns `STAT` untouched. `size` may be 0 but must be a
  multiple of 16 up to 0x4000; `depth` is 1..0x7FFF; `direction` 0..3; the
  buffer must be 16-aligned (`ALIGN`). Initialize never touches the buffer (the
  HLE zeroed `size * depth` bytes of it). `GetEntrySize` was missing;
  `GetDirection`/`Depth`/`Size`/`Clear` now return `ALIGN` for an unaligned queue.
- **`cellGem`:** `cellGemEnd` before `cellGemInit` returns `0x80121803`
  (`NOT_INITIALIZED`); the HLE returned `CELL_OK`. `cellGemGetMemorySize`
  (1..4 → `0x120000`/`0x120000`/`0x140000`/`0x140000`, 0/5/-1 → `0x80121804`) and
  the pre-init `GetState`/`GetInfo`/`GetStatusFlags` returns already matched.
- **Verification:** `test_hle_deep_audit.c` (`test_sync_lfqueue_r9`,
  `test_spurs_jq_attr_r9`; the LFQueue checks fail against the Round 8 code) and
  `libs/hardware/tests/test_gem_state.c` pass; full `audit_hle.py` cycle in the
  KB page `2026-11-26-spursjq-attr-lfqueue-gem-round9-audit.md`.

### Round 10: `CellSailAviMovieInfo` from the AVI header, `cellGem` after init, the baseline fully classified (2026-11-26)

The boot trace again had no new `host`/`value` divergences; the 79 open items
were all `only`/`mem1`.

- **Capture tool:** `rpcs3_calltrace.py --max-hex N` stores write runs up to N
  bytes as hex (default 32, as before; longer runs stay an FNV-1a hash). The
  deep reference trace only had a hash for the 40 bytes RPCS3 wrote at
  `cellSailAviMovieGetMovieInfo`'s `pInfo`; a `--filter=cellSail --max-hex 256`
  capture reaches the logo movie in about 25 s.
- **`CellSailAviMovieInfo` (`libs/codec/cellSail.{h,c}`):** fw 4.93 LLE libsail
  fills it from the file's headers. Measured with a scratch copy of the disc
  whose AVI had a distinct value in every `avih` field, and with the pre-call
  bytes dumped: `+0x00 avih.dwMaxBytesPerSec`, `+0x04 dwFlags`, `+0x0C
  dwStreams`, `+0x10 dwSuggestedBufferSize`, `+0x14/+0x18 avih
  dwWidth/dwHeight`, `+0x1C/+0x20/+0x24` the first video `strh`'s
  `dwScale/dwRate/dwLength`; `+0x08` keeps its pre-call contents, nothing past
  `+0x27` is written, and `avih.dwTotalFrames`, `dwPaddingGranularity`,
  `dwInitialFrames`, `dwReserved[]` and the `strf`/`rcFrame` sizes are not used.
  The HLE wrote only `+0x14..+0x27`, from the host decoder (Media Foundation's
  10000000/333667 instead of the header's 30000/1001). `sail_avi_parse` now
  reads the header at OpenStream (also with `SAIL_MOVIES=0`); the decoder values
  stay as the fallback for a file that is not AVI.
- **`cellGem` after `cellGemInit` (`libs/hardware/cellGem.{h,c}`):** probe ELFs
  with a real SPURS instance and `sys_memory_allocate`'d work memory, LLE
  `libgem.sprx`, no camera, no Move. Positive statuses: `GetState` and
  `EnableMagnetometer` return `1` (`CELL_GEM_NOT_CONNECTED`),
  `UpdateStart(NULL)` and the following `UpdateFinish` return `6`
  (`CELL_GEM_NO_VIDEO`), `GetInertialState` `7`. Errors: per-controller calls
  with `gemNum >= maxConnect` return `INVALID_PARAMETER`; `Init` needs
  `maxConnect` 1..4 and a SPURS pointer (NULL memory and version 0 pass);
  `UpdateStart` with a misaligned frame returns `0x80121805` but opens the
  update, a second start `0x80121806`, `UpdateFinish` with none open
  `0x80121807`; `GetTrackerHue` writes 0 and returns `0x8012180B`;
  `Calibrate` returns OK, then `CELL_EBUSY` until `InvalidateCalibration`,
  `Reset` or `End`; `IsTrackableHue(360)` is `INVALID_PARAMETER`;
  `TrackHues` writes `0x02000000` (don't track) to `resHues[0..maxConnect-1]`
  and rejects only a NULL request. The libgem export table has no
  `cellGemGetHue`: the HLE's function of that name could never be imported, the
  firmware one is `cellGemGetTrackerHue` (the old name stays as a wrapper).
  `cellGemClearStatusFlags` and `cellGemInvalidateCalibration` are added. The
  three HLE-local error placeholders are gone: `0x8012180B` is real
  (`NOT_A_HUE`), `0x8012180C`/`0x8012180D` were never observed.
- **Baseline:** all 79 items are classified in `hle_baseline.json` with a new
  `uncaptured` class for calls the reference capture never traces
  (`DEFAULT_EXCLUDE` hot `sysPrxForUser` stubs, `sysPrxForUser` outside the
  filter, lv2 syscalls with 0 `sc` sites, filter-excluded hot GCM/SPURS stubs).
  The rest are `setup` (Null pads/keyboard/mouse, fresh scratch save), `timing`
  (retired hot stubs, decode speed) or `benign` (opaque libsail/libsre structs,
  writes through stale non-argument registers, callbacks on RPCS3's
  `_libsail-control` thread).
- **Verification:** `test_hle_deep_audit.c` (AVI header layout; 7 checks fail
  against the Round 9 `cellSail.c`) and `libs/hardware/tests/test_gem_state.c`
  (34 checks fail against the Round 9 `cellGem.c`) pass. In the new port trace
  `cellSailAviMovieGetMovieInfo`'s 40-byte `pInfo` write has RPCS3's FNV-1a hash
  byte for byte, and `--fail-on-new` reports 0 unclassified items (119
  classified); full `audit_hle.py` cycle in the KB page
  `2026-11-26-sail-avi-gem-status-round10-audit.md`.

### Round 11: in-game reference captures from savestates, `cellGemUpdateStart` alignment and status, `cellGemGetInertialState` (2026-11-26)

The boot trace had nothing left to find, so this round captured from RPCS3
savestates (the main menu and an idle stage), made under the LLVM PPU decoder
and replayed under the Interpreter for the GDB stub.

- **Idle stage:** with no input the stage is idle; every hot stub retired
  within about 2 minutes, which left 252 calls over 21 functions. Three are new
  against the boot trace: `cellSpursCreateTask`, `cellSpursQueuePushBody` and
  `cellSpursQueuePopBody` (a per-frame task, push and pop on the main thread).
  Against a port trace cut at the stage start, 0 new items.
- **Menu route** (options with a save, the DLC store, four other menu screens,
  then a stage, played by hand on both sides): 314 calls over 36 functions before
  the GDB stub lost its packet framing during the stage load (`GDB: Wrong
  acknowledge character received`; the tracer stops and RPCS3 then hangs).
  Nine functions are new: `sceNpCommerce2Init/Term`,
  `sceNpManagerGetStatus/RegisterCallback/UnregisterCallback`,
  `cellNetCtlNetStartDialogLoadAsync/UnloadAsync`, `cellSaveDataAutoSave2` and
  `cellSaveDataEnableOverlay`. All of them match per call (return value and
  writes; the arguments differ only in stack addresses and in registers past
  the function's arity). The remaining rows are route effects, not bugs:
  screens opened twice in the port and once in RPCS3 (`only`), and positional
  pairing of hot calls taken at different moments (`cellFsOpen` fd 7 vs 6,
  `cellFsRead` of different files, `cellGcmGetLabelAddress` label `0x40`
  bound to label `0x6F`). Recorded here, not in `hle_baseline.json`: an entry
  for `cellFsOpen`/`cellFsRead` `value` would hide real boot-trace bugs.
- **Diffing a savestate capture:** the RPCS3 side has no boot, so cut the port
  trace to the same moment (`t_us`) first. Filter it by NID, not by name: RPCS3
  records `SJISstoUTF8s` (`0x33435818`) with an empty name.
- **`cellGemUpdateStart` (`libs/hardware/cellGem.c`):** probe ELFs with a
  `sys_memory_allocate`'d camera frame. The bound is 128 bytes: frames at
  `+0x01`..`+0x40` past a 128-byte boundary return `0x80121805`, `+0x80` and
  `+0x100` are accepted. An accepted frame finishes with 0, not
  `CELL_GEM_NO_VIDEO`. A misaligned frame leaves the status of the last NULL
  or aligned frame for `UpdateFinish`. That status starts as `NO_VIDEO` when
  the module loads and survives `cellGemEnd`/`cellGemInit`: an aligned frame,
  End, Init, then a misaligned frame finishes with 0. The HLE set `NO_VIDEO`
  for every misaligned frame and reset the status at Init.
- **`cellGemGetInertialState`:** added. `NOT_INITIALIZED` before init and after
  end, `INVALID_PARAMETER` past `maxConnect` or for a NULL state, otherwise
  `7` (`CELL_GEM_TIME_OUT_OF_RANGE`) for flags 0..4 and timestamps 0, 1,
  `0x7FFFFFFF` and the current time, also after an accepted frame; the buffer
  is left untouched.
- **Verification:** `test_gem_state.c` passes; 14 of its checks fail against
  the Round 10 `cellGem.c`. `audit_hle.py --rebuild --capture-port --test --diff
  --sync-patch --check-kb --fail-on-new` exits 0 (port trace 459,704 calls,
  0 unresolved imports; 0 unclassified, 119 classified). KB page
  `2026-11-26-gem-savestate-captures-round11-audit.md`.

## Status (2026-11-25)

All pieces run end to end on a PhyreEngine title through the title screen
and into Story Ch. 1: port trace (monotonic tids, 4-byte word-aligned written
runs), RPCS3 GDB captures (`--max-per-site 12` boot-to-title-screen + targeted
Null-mouse IO capture + clean-room ABI probe ELFs), `check_capture.py`,
`hle_diff.py` (`--rank first`, `--addr-map`, `--baseline`, `--coverage`,
`--fail-on-new`, volatile error-code mismatch checks), and C/Python regression
tests (`test_hle_diff.py` 22/22, `test_error_bases.c`, `test_hle_deep_audit.c`,
`test_spurs_attributes.c`, `test_savedata_user_autosave.c`, `test_gcm_io_alloc.c`,
`test_np_matching2.c`, `test_np_commerce2.c`).
