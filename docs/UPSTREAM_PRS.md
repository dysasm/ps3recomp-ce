# Upstream pull requests

This trunk is `sp00nznet/ps3recomp` with soyjxck's fork merged on top and my own runtime work after it. I review the pull requests that were open on `sp00nznet/ps3recomp` on 2026-12-04 one at a time: I read the whole diff, build and test the tree with it (unit tests, the `tools/test_*.py` suites, CI on all platforms), and check anything that changes code a title runs in a game before merging it. A merged pull request keeps its author's commits, in a merge commit named `Merge sp00nznet/ps3recomp#N`.

My own open pull requests there (#855-#869) are already in this trunk, as the commits they were cut from.

The notes marked "trial" come from a first, all-at-once integration that I withdrew so each pull request could be reviewed on its own; they say how the merge went, not whether the change is right.

## Merged

| PR | Author | Title | Why |
|---|---|---|---|
| [#772](https://github.com/sp00nznet/ps3recomp/pull/772) | DriifterSelf | `rsx_d3d12`: expand cubemap detection and FP decompilation to all 16 units | `dr_cube_mask`, the cube retargeting and the capture manifest cover all 16 units, and the trunk's `rsx_fp_decompile_ex` gets the cube mask |
| [#779](https://github.com/sp00nznet/ps3recomp/pull/779) | DriifterSelf | spu: add opt-in `PS3RECOMP_SPU_JOB_KERNEL_OVERLAY` for non-Ver13 SPURS jobs | opt-in; without the switch the job set-up is unchanged, and `0x210` is only cleared for Ver13 |
| [#781](https://github.com/sp00nznet/ps3recomp/pull/781) | DriifterSelf | tools/spu: add opt-in `--code-end-at-word` fallback for trailing data in SPU ELFs | opt-in; without the flag the pipeline runs the same single lift as before |
| [#833](https://github.com/sp00nznet/ps3recomp/pull/833) | MatRanc | `cellSpurs`: avoid clearing running early in `ShutdownJobChain` | Join waits for the job in flight; ported onto the trunk's walkers, with the same check in `jc_execute_async` (`SPURS_JC_PAR`) |
| [#841](https://github.com/sp00nznet/ps3recomp/pull/841) | MaChInEgUn3 | spu: `SPU_LS_PROBES=0` compiles the LS diagnostics gate out of lifted code | compile-time option, default unchanged |
| [#842](https://github.com/sp00nznet/ps3recomp/pull/842) | MaChInEgUn3 | `PS3_SAMPLE`: keep thread handles between rounds; `PS3_SAMPLE_RANKS`; say when `SAMP_MAXT` is hit | Windows sampler keeps its thread handles and refreshes the list every 2 s |
| [#845](https://github.com/sp00nznet/ps3recomp/pull/845) | MatRanc | `ppu_hle`: a PRX export sees its stack arguments past the eighth (#664) | copies 0x100 bytes of the caller's parameter save area (`r1 + 0x30`) into the isolated PRX re-entry frame |
| [#846](https://github.com/sp00nznet/ps3recomp/pull/846) | MatRanc | `spurs_policy`: `wklCurrentAddr` is the policy module's EA (#664) | writes the guest EA of a guest-memory policy module to `wklCurrentAddr`, keeping `0xA00` for built-in host modules |
| [#850](https://github.com/sp00nznet/ps3recomp/pull/850) | n0madic | `rsx_present_thread.h`: define `rsx_present_thread_now` on Windows too | fixes Windows Vulkan builds that call `rsx_present_thread_now`, with a standalone monotonicity test |
| [#852](https://github.com/sp00nznet/ps3recomp/pull/852) | Simon3Sarkis | `ppu_lifter`: `fres` and `frsqrte` return the console's table estimates (#823) | tables measured on a console, with a bit-exact test (`ppu_fp_estimates`) |
| [#854](https://github.com/sp00nznet/ps3recomp/pull/854) | erikomis | `ppu_lifter`: `mfspr` 268/269 read the time base | fixes `mfspr` TBL/TBU reads returning stale GPR values instead of `ppu_timebase_now()` |
| [#859](https://github.com/sp00nznet/ps3recomp/pull/859) | erikomis | spu: serve `sys_spu_thread_receive_event` for lifted threads; `group_terminate` stops them | `bind_queue`/`unbind_queue` and the stop 0x110 service; `group_terminate` stops lifted threads so `group_destroy` succeeds |
| [#871](https://github.com/sp00nznet/ps3recomp/pull/871) | petralithic | lv2: SPU group join answers `EFAULT` for NULL outputs and reaps finished host threads | matches lv2 (libsre's SPURS handler thread asserts `EFAULT`) and stops leaking host threads |
| [#873](https://github.com/sp00nznet/ps3recomp/pull/873) | petralithic | `cellSaveData`: implement `cellSaveDataListAutoSave` | the save direction of `ListAutoLoad` (NID `0x4DD03A4E`), which had no entry, so a title waiting on its callbacks waited forever; a PhyreEngine title imports it |
| [#874](https://github.com/sp00nznet/ps3recomp/pull/874) | petralithic | tools: the SPU image tools start under `python -I` | inserts the tools directory on `sys.path` before importing `spu_elf` under isolated mode |
| [#877](https://github.com/sp00nznet/ps3recomp/pull/877) | petralithic | Apple silicon: a clock read without a hardware divide, and a NEON reservation-lost poll | `t * 125 / 3` is the old split division exactly; Apple-only |
| [#878](https://github.com/sp00nznet/ps3recomp/pull/878) | xuxinsss | D3D12: honor guest sampler LOD bounds | decodes `TEXTURE_CONTROL0` min/max LOD as the Metal backend and the draw engine already do |
| [#880](https://github.com/sp00nznet/ps3recomp/pull/880) | xuxinsss | Template: honor the Vulkan option on Windows | guards the D3D12 template declarations behind `!defined(PS3RECOMP_RSX_VULKAN)` |
| [#881](https://github.com/sp00nznet/ps3recomp/pull/881) | xuxinsss | `cellSaveData`: preserve missing AutoLoad2 errors and retain legacy AutoLoad compatibility | `AutoLoad2` on a missing slot is an error again (`PS3_SAVEDATA_AUTOLOAD_NODATA_OK=1` keeps the old `CELL_OK`); after the merge it returns `CELL_SAVEDATA_ERROR_CBRESULT`, not the PR's `ERROR_NODATA`: measured in RPCS3 on a first boot with no save (`0x8002B401`), and a PhyreEngine title then offers to create its save in both |
| [#882](https://github.com/sp00nznet/ps3recomp/pull/882) | xuxinsss | tests: publish PM hop completion before waking the next worker | fixes a counter race in `bench_spurs_pm_hop.c` and prints full diagnostics on failure |
| [#888](https://github.com/sp00nznet/ps3recomp/pull/888) | MatRanc | spu: fast return in `spu_drain_call` when pc matches `return_pc` | same result as the loop's first pass, without its set-up |
| [#892](https://github.com/sp00nznet/ps3recomp/pull/892) | MatRanc | video/vulkan: expand framebuffer cache to 1024 with O(1) hash lookup | fewer cache overflows that flush and rebuild every framebuffer mid-frame |
| [#893](https://github.com/sp00nznet/ps3recomp/pull/893) | MatRanc | video/vulkan: copy only 1x1 center pixel on non-dump readback presents | the window blit does not use the read-back; dump frames still copy the whole image |
| [#894](https://github.com/sp00nznet/ps3recomp/pull/894) | MatRanc | `spu_workload`: re-check `WAIT_SIGNAL` every 2 ms instead of every 1 s | the signalled bit stays set until it is read, so polling more often only shortens a missed wake; `PS3RECOMP_SPU_SIGNAL_POLL_MS=1000` restores 1 s |
| [#900](https://github.com/sp00nznet/ps3recomp/pull/900) | robbe1912 | fix(rsx): count presents in title FPS | D3D12 and Windows null-backend titles count presents, not renderer batches |

## Rejected

| PR | Author | Title | Why |
|---|---|---|---|
| [#766](https://github.com/sp00nznet/ps3recomp/pull/766) | DriifterSelf | `cellSpurs`: implement `_cellSpursLFQueuePushBody` and register NID (closes #686) | guesses the queue protocol: it treats `+0x20..+0x23` as a waiter list, which the trunk traced as a 16-byte group the SPU consumer owns and shifts (`_cellSpursLFQueueInitialize`); no test |
| [#769](https://github.com/sp00nznet/ps3recomp/pull/769) | DriifterSelf | cellL10n: implement cellL10nConvertStr wrapper and fallback UTF-8 conversion | the trunk's `l10n_convert_str` already converts on big-endian guest memory; revised 2026-12-01 to take guest EAs, but still passes `vm_base + ea` as host-endian pointers to `UTF32toUTF8`/`UCS2toUTF8` |
| [#889](https://github.com/sp00nznet/ps3recomp/pull/889) | MatRanc | spu: defer `clock_gettime` in `spu_lockline_lock` past brief spins | saves at most a few vDSO clock reads per contended lock, against 112 pause spins it adds before the 20 us bound starts; no measurement |

## Already covered here

| PR | Author | Title | Why |
|---|---|---|---|
| [#582](https://github.com/sp00nznet/ps3recomp/pull/582) | rigaz29 | spu_context: the local-store diagnostics behind one gate | the trunk has the SPU LS diagnostics gate (#841 and soyjxck's fork) |
| [#748](https://github.com/sp00nznet/ps3recomp/pull/748) | tekulvw | feat(video): opt-in D3D12 backend for the register-file draw engine | soyjxck's fork has the D3D12 draw-engine backend (`rsx_d3d12_engine.c`) |
| [#815](https://github.com/sp00nznet/ps3recomp/pull/815) | djrobson5 | rsx engine: keep 2D-engine methods out of the 3D register bank | the trunk's draw engine already strips the subchannel the same way |
| [#844](https://github.com/sp00nznet/ps3recomp/pull/844) | MatRanc | ppu_lifter: PPU float results that match the console (#823) | #852 brings the console's fres/frsqrte tables; the trunk has its own NaN handling |
| [#853](https://github.com/sp00nznet/ps3recomp/pull/853) | nynjardin | cellFs: a read or write buffer in the null page answers CELL_EFAULT | the trunk already answers `CELL_EFAULT` for a null-page buffer (`fs_bad_read_buf`) |
| [#872](https://github.com/sp00nznet/ps3recomp/pull/872) | petralithic | lv2 sync: look up the per-call diagnostic switches once | per-call switches already go through the trunk's environment cache (`env_cache.h`) |

## To evaluate

| PR | Author | Title | Notes |
|---|---|---|---|
| [#555](https://github.com/sp00nznet/ps3recomp/pull/555) | rigaz29 | rsx_d3d12: keep compiled guest shaders on disk | trial: conflict resolved: next to the trunk's env-switch cache |
| [#584](https://github.com/sp00nznet/ps3recomp/pull/584) | rigaz29 | rsx_d3d12: build guest shaders and pipelines on worker threads | needs a port: D3D12 legacy backend worker threads; 7 hunks |
| [#630](https://github.com/sp00nznet/ps3recomp/pull/630) | rigaz29 | SPURS: a worker picks its next workload itself; profiling for policy modules | needs a port: SPURS scheduling series (rigaz29); 15 hunks |
| [#631](https://github.com/sp00nznet/ps3recomp/pull/631) | rigaz29 | SPU: position-independent code pieces, job-module lifting, functions by reachability | needs a port: SPU lifting series (rigaz29); 21 hunks |
| [#632](https://github.com/sp00nznet/ps3recomp/pull/632) | rigaz29 | SPU: round-toward-zero single precision on x86, SSE4.1 quadword bit shifts, a parked poller, a PUT's head last | needs a port: SPU float/x86 series (rigaz29); 7 hunks |
| [#633](https://github.com/sp00nznet/ps3recomp/pull/633) | rigaz29 | Saves under PS3_HDD0_ROOT and their backups, the wall clock on Windows, usleep on a high-resolution timer, lwmutex words in place | needs a port: saves under `PS3_HDD0_ROOT`, Windows clock; 5 hunks incl. CI |
| [#650](https://github.com/sp00nznet/ps3recomp/pull/650) | MatRanc | trace: PS3RECOMP_TRACE, a per-thread frame timeline in Chrome trace JSON | needs a port: trace timeline; 5 hunks in SPURS/SPU |
| [#687](https://github.com/sp00nznet/ps3recomp/pull/687) | undecuple | ppu/spu: correctly rounded fused multiply-add on MinGW (ps3_fma.h) | trial: conflict resolved: the trunk's NaN-priority `fmadd`, now through `ps3_fma` |
| [#706](https://github.com/sp00nznet/ps3recomp/pull/706) | MatRanc | sysprx: real sys_lwcond and sys_lwmutex_destroy behind PS3_LWCOND_REAL=1 | needs a port: the trunk rebuilt lwcond wake-ups (generation counter, WaitOnAddress); the opt-in real lwcond needs folding into that |
| [#712](https://github.com/sp00nznet/ps3recomp/pull/712) | pedrowallybandeira | cellSpurs: run a job chain's jobs in parallel up to maxContention (opt-in, SPURS_JC_PARALLEL=1) | needs a port: parallel job chains (opt-in); 7 hunks |
| [#716](https://github.com/sp00nznet/ps3recomp/pull/716) | MaChInEgUn3 | spu_helpers: shufb in 9 vector operations, no byte swaps | trial: conflict resolved: the PR's shufb replaces the trunk's 10-op version |
| [#718](https://github.com/sp00nznet/ps3recomp/pull/718) | n0madic | rsx draw engine: a converted-vertex cache; a repeated draw is not fetched, converted and staged again | needs a port: draw-engine converted-vertex cache; 16 hunks |
| [#734](https://github.com/sp00nznet/ps3recomp/pull/734) | tekulvw | fix(fs): keep plain opens of SDATA raw; cache decrypted NPD files outside the source tree | trial: conflict resolved: test stubs next to the trunk's; `test_ppu_fs_sdata_open` failed after the trial merge |
| [#735](https://github.com/sp00nznet/ps3recomp/pull/735) | tekulvw | feat(ppu_lifter): opt-in nonlocal control flow for lifted guest longjmp | needs a port: lifted longjmp (opt-in); 8 hunks |
| [#740](https://github.com/sp00nznet/ps3recomp/pull/740) | tekulvw | feat(osk): opt-in SDL2 OSK dialog on the Vulkan game window | needs a port: SDL2 OSK for the Linux Vulkan window; the Vulkan presenter was reworked |
| [#745](https://github.com/sp00nznet/ps3recomp/pull/745) | tekulvw | feat(video): opt-in FIFO consumer busy accounting | needs a port: FIFO busy accounting; 12 hunks |
| [#749](https://github.com/sp00nznet/ps3recomp/pull/749) | tekulvw | feat(osk): opt-in macOS AppKit host for the native OSK | trial: conflict resolved: Cmd-Q stays with the menu bar's Quit; Command-key events still reach NSApp |
| [#750](https://github.com/sp00nznet/ps3recomp/pull/750) | tekulvw | feat(osk): opt-in Windows host for the native OSK | needs a port: Windows OSK pumps through the legacy D3D12 backend; the draw engine has its own message pump |
| [#751](https://github.com/sp00nznet/ps3recomp/pull/751) | tekulvw | docs: track every opt-in flag and check the list against the sources | trial: merged cleanly; its checker (`tools/test_opt_in_flags.py`) fails on this tree: it wants every environment switch documented, and the trunk has many more than upstream |
| [#757](https://github.com/sp00nznet/ps3recomp/pull/757) | n0madic | rsx_vp_decompiler: read the transform branch bits at run time, one program for every value | needs a port: run-time VP branch bits; 6 hunks |
| [#773](https://github.com/sp00nznet/ps3recomp/pull/773) | DriifterSelf | rsx_d3d12: avoid overriding non-zero display-sized guest textures in SCREEN_AS_TEX | merges cleanly; needs a game check: it changes when a display-sized texture is replaced by the rendered frame, by sampling guest memory for non-zero bytes |
| [#786](https://github.com/sp00nznet/ps3recomp/pull/786) | xuxinsss | spurs: implement Task2 creation, join, and taskset teardown | updated 2026-11-29: expanded to 21 files; needs a port (conflicts in `cellSpurs.c` and `spu_workload.c`; stack order `#848 -> #786 -> #883 -> #884`) |
| [#807](https://github.com/sp00nznet/ps3recomp/pull/807) | tekulvw | fix(vulkan): bound the swapchain acquire so a window nobody sees can't pace the title | needs a port: Vulkan present guard; the Vulkan presenter was reworked (present thread, frame-rate stats) |
| [#808](https://github.com/sp00nznet/ps3recomp/pull/808) | tekulvw | fix(metal): never let a window nobody can see pace the presenter | needs a port: Metal present guard; same as #807 for Metal |
| [#809](https://github.com/sp00nznet/ps3recomp/pull/809) | tekulvw | fix(spurs): make JoinTaskset wait for the taskset's tasks to exit | merges cleanly; needs a game check: the trunk's `cellSpursShutdownTaskset` does not stop tasks, so a taskset with a task parked for good makes Join wait 10 s and answer BUSY where it answered OK at once |
| [#812](https://github.com/sp00nznet/ps3recomp/pull/812) | djrobson5 | cellVdec: write an RGB picture only after the FIFO walker has caught up | trial: conflict resolved: after the trunk's ring-recycle wake |
| [#824](https://github.com/sp00nznet/ps3recomp/pull/824) | mmkzer0 | audio: a lock-free SPSC frame ring for pull-model host backends | trial: merged cleanly |
| [#825](https://github.com/sp00nznet/ps3recomp/pull/825) | mmkzer0 | cellPad: share PadHostState, add a framework-free GameController mapping | trial: conflict resolved: the trunk's poll interval kept |
| [#848](https://github.com/sp00nznet/ps3recomp/pull/848) | pclapida | spurs: pass a task's taskset and id to its dispatch, not through globals | needs a port: draft |
| [#870](https://github.com/sp00nznet/ps3recomp/pull/870) | pclapida | cellGcm: let a title keep the walker on a park that an SPU job will fill | needs a port: draft |
| [#879](https://github.com/sp00nznet/ps3recomp/pull/879) | xuxinsss | D3D12: decode complete fragment programs beyond 4 KiB | trial: conflict resolved: the trunk's cube-map aware `rsx_fp_decompile_ex` gets the full size; its test (`test_d3d12_long_fp`) needs `RSX_FP_HLSL_BUFFER_SIZE` in a header and `rsx_fp_texture_units`, which this tree's fragment decompiler does not have |
| [#883](https://github.com/sp00nznet/ps3recomp/pull/883) | xuxinsss | SPURS: route user events by their captured instance owner | needs a port: SPURS event routing; 15 conflict hunks in `cellSpurs.c`, `spu_workload.c` and `spurs_job.c` |
| [#884](https://github.com/sp00nznet/ps3recomp/pull/884) | xuxinsss | SPURS: keep event bindings tied to the attached queue incarnation | needs a port: stacked on #883 |
| [#885](https://github.com/sp00nznet/ps3recomp/pull/885) | xuxinsss | Vulkan: honor guest point size and selected sprite coordinates | needs a port: Vulkan point sprites; the SPIR-V path was reworked |
| [#886](https://github.com/sp00nznet/ps3recomp/pull/886) | xuxinsss | D3D12: expand non-indexed guest points with selected sprite coordinates | trial: cherry-picked, without the shared test-fixture commits (#882 is merged); its test (`test_d3d12_point_upload`) needs the same draw-engine stand-ins as `test_d3d12_drop_stats` |
| [#887](https://github.com/sp00nznet/ps3recomp/pull/887) | xuxinsss | D3D12: refresh sampled current-depth snapshots before drawing | needs a port: needs `rsx_fp_texture_units` from upstream's fragment decompiler, which the trunk's rewritten decompiler does not have |
| [#890](https://github.com/sp00nznet/ps3recomp/pull/890) | MatRanc | video/vulkan: direct UBO copy for VS/PS constants (skip s_e2.ucpu staging) | draft; merges cleanly |
| [#891](https://github.com/sp00nznet/ps3recomp/pull/891) | MatRanc | spu: O(1) per-image flat dispatch table for spu_lifted_lookup | draft; merges cleanly |
| [#895](https://github.com/sp00nznet/ps3recomp/pull/895) | MatRanc | video/metal: persistent MTLBinaryArchive pipeline cache and PS3RECOMP_METAL_VSYNC toggle | conflicts in `rsx_metal_backend.m`; likely already covered (trunk has `PS3RECOMP_METAL_ARCHIVE` and `RSX_VSYNC`) |
| [#896](https://github.com/sp00nznet/ps3recomp/pull/896) | MatRanc | video/vertex: SSE4.1 & ARM64 NEON vertex compaction, WC stream writes, and fast index remap | needs a port: conflicts in `rsx_vertex_compact.c` and `rsx_vertex_compact.h` |
| [#898](https://github.com/sp00nznet/ps3recomp/pull/898) | MatRanc | video/hud: opt-in zero-dependency FPS & frametime HUD overlay (PS3RECOMP_HUD=1) | needs a port: conflicts in `rsx_metal_backend.m` |
| [#899](https://github.com/sp00nznet/ps3recomp/pull/899) | DriifterSelf | spurs: throttle _cellSpursSendSignal and 4096-command idle chain logs | conflicts in `cellSpurs.c` (trunk already rate-limits `_cellSpursSendSignal`; the 4096-command log is still unthrottled) |
| [#901](https://github.com/sp00nznet/ps3recomp/pull/901) | robbe1912 | perf(spurs): add an optional lane count | needs a port: conflicts in `cellSpurs.c` and `tools/test_spurs_api_limits.py` |
