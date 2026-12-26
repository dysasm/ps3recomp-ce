# ps3recomp-ce

[![Windows](https://github.com/dysasm/ps3recomp-ce/actions/workflows/windows.yml/badge.svg)](https://github.com/dysasm/ps3recomp-ce/actions/workflows/windows.yml) [![Linux](https://github.com/dysasm/ps3recomp-ce/actions/workflows/linux.yml/badge.svg)](https://github.com/dysasm/ps3recomp-ce/actions/workflows/linux.yml) [![Linux (Vulkan)](https://github.com/dysasm/ps3recomp-ce/actions/workflows/linux-vulkan.yml/badge.svg)](https://github.com/dysasm/ps3recomp-ce/actions/workflows/linux-vulkan.yml) [![macOS](https://github.com/dysasm/ps3recomp-ce/actions/workflows/macos.yml/badge.svg)](https://github.com/dysasm/ps3recomp-ce/actions/workflows/macos.yml) [![Actions lockfile](https://github.com/dysasm/ps3recomp-ce/actions/workflows/actions-lock.yml/badge.svg)](https://github.com/dysasm/ps3recomp-ce/actions/workflows/actions-lock.yml) [![License: MIT](https://img.shields.io/github/license/dysasm/ps3recomp-ce)](LICENSE)

PlayStation 3 static recompilation toolkit (community edition): unifying original RPCS3-verified HLE, runtime, and renderer work with the best reviewed improvements from across the ecosystem into one toolkit. Build from source and point `PS3RECOMP_DIR` at your checkout.

## Comparison

✅ included · ➖ partial or different · ❌ not present (open items: [QUEUE.md](docs/upstream/QUEUE.md))

| Area | `ps3recomp-ce` | `sp00nznet` | `soyjxck` |
|---|---|---|---|
| **RPCS3-verified HLE fixes & audit tooling** (`PS3_CALLTRACE`, `hle_diff.py`, save/audio/SPU fixes) | ✅ | ➖ | ➖ |
| **Reviewed community PRs** (merged individually past upstream releases) | ✅ | ❌ | ❌ |
| **Register-file RSX draw engine** (D3D12, Vulkan &amp; Metal) + FIFO walker packets | ✅ | ❌ | ✅ |
| **Windows Vulkan 1.3 renderer** (`RSX_BACKEND=vulkan`, startup pipeline list, lock-free builds) | ✅ | ❌ | ➖ |
| **D3D12 upscalers & frame generation** (DLSS/DLAA, FSR, per-object motion) | ✅ | ❌ | ✅ |
| **Port hooks & input** (close prompt, dialog listener, audio silence/recovery, movie redirect, DS3 pressure, `cellPad` preview/remap, opt-in SDL3) | ✅ | ❌ | ➖ |
| **Profiling, diagnostics & SIMD** (`PS3RECOMP_TRACE`, offloaded `PS3_FTRACE`, `PS3RECOMP_RSX_FIFO_BUSY`, `PS3RECOMP_HUD`, DRED, SSE/AVX2/NEON SIMD) | ✅ | ➖ | ➖ |
| **Built-in ATRAC3plus decoder** (`PS3RECOMP_ATRAC_LGPL`, toggleable OFF) | ✅ | ✅ | ❌ |
| **SPU whole-function region lifting** (`tools/spu_regions.py`, x86-64 AVX2+FMA &amp; AArch64 NEON) | ✅ | ❌ | ✅ |
| **Console / mobile hosts** (PS4, PS5, Switch, Android) | ❌ | ❌ | ✅ |
| **Prebuilt SDK release zips** | ❌ | ✅ | ❌ |

<details>
<summary><strong>HLE accuracy, bug fixes &amp; verification</strong></summary>

| Feature / Fix | `ps3recomp-ce` | `sp00nznet` | `soyjxck` |
|---|---|---|---|
| Differential call-trace &amp; memory-diff toolkit against RPCS3 (`PS3_CALLTRACE`, `rpcs3_calltrace.py`, `hle_diff.py`) | ✅ | ❌ | ❌ |
| 11-round RPCS3-measured HLE audit (40+ SDK error bases; `cellSync`, `cellSpurs`, `cellSail`, `cellSaveData`, `cellGem`, `cellPad`, `cellKb`, `cellMouse`, `cellVideoOut`, `cellAudioOut`, `cellL10n`, `cellPamf`, `cellJpgDec`, `cellGifDec`, `cellSheap`, `cellUserInfo`, `cellDaisy`) | ✅ | ➖ | ➖ |
| `cellSaveData` RPCS3-verified fixes (`AutoLoad2` missing-slot `CBRESULT`, `StatGet.sizeKB`/`sysSizeKB`, Windows file times, `PS3_SAVEDATA_DUMP`, `cellSaveDataListAutoSave`, `PS3_HDD0_ROOT` &amp; opt-in `PS3_SAVEDATA_BACKUPS` `#633`) | ✅ | ➖ | ❌ |
| `cellAudio` `AddData`/`Add2chData`/`Add6chData`, per-key notify slots (`#869`), `SetPortLevel`/`PORTATTR_INITLEVEL` (`#964`) &amp; WASAPI endpoint-loss recovery | ✅ | ➖ | ➖ |
| `sys_spu_thread_group_join` `EFAULT` + thread reaping (`#871`) &amp; lifted `sys_spu_thread_receive_event` | ✅ | ❌ | ❌ |
| `ppu_lifter` `mfspr 268/269` timebase, PRX stack-arg HLE bridge (`#845`), opt-in lifted `longjmp` (`#735`) &amp; `gen_hle_nids` PPC64 float/double `ctx` wrappers (`#940`) | ✅ | ➖ | ❌ |
| Open-net v0.18.1 `psnr` client, `np_psnr` peer table/relay (`#965`) &amp; `cellHttp` header/room/response fixes | ✅ | ➖ | ❌ |
| 96 community PRs &amp; 90 fork commits/series reviewed &amp; merged (314 items triaged in `triage.jsonl`) | ✅ | ❌ | ❌ |
| Risk-tiered PR review policy &amp; mutation-checked tests (`AGENTS.md`, `.agents/skills/pr-review`) | ✅ | ❌ | ❌ |
| Automated upstream archive &amp; recorded verdict log (`ps3recomp-upstream`, `triage.jsonl`) | ✅ | ❌ | ❌ |

</details>

<details>
<summary><strong>RSX graphics, renderers &amp; upscaling</strong></summary>

| Feature | `ps3recomp-ce` | `sp00nznet` | `soyjxck` |
|---|---|---|---|
| Shared register-file draw engine (`rsx_d3d12_engine.c`, `rsx_vulkan_engine.c`) | ✅ | ❌ | ✅ |
| Windows Vulkan 1.3 renderer (`RSX_BACKEND=vulkan`) with D3D12 fallback | ✅ | ❌ | ✅ |
| Vulkan startup pipeline pre-build list (`rsx_vulkan_pipeline_list.inc`) &amp; lock-free builds | ✅ | ❌ | ➖ |
| Vulkan 1024-entry O(1) framebuffer cache &amp; 1×1 non-dump readback (`#892`, `#893`) | ✅ | ❌ | ❌ |
| FIFO walker whole-packet &amp; 4-word upload-run fast path | ✅ | ❌ | ✅ |
| D3D12 DLSS / DLAA &amp; FSR + frame generation with per-object motion vectors | ✅ | ❌ | ✅ |
| D3D12 guest sampler LOD bounds (`minLod`/`maxLod`, `#878`) | ✅ | ❌ | ✅ |
| Translated fragment-program post-process hook (`rsx_draw_engine_set_fp_postprocess`) | ✅ | ❌ | ❌ |
| Title FPS counting host presents instead of batches (`#900`) | ✅ | ❌ | ❌ |
| D3D12 WARP, GPU-based validation (`RSX_D3D12_WARP`, `D3D12_DBG=2`), DRED breadcrumbs &amp; swapchain recovery | ✅ | ❌ | ✅ |
| D3D12 BC texture heap (`#931`), pipeline cache (`#932`) &amp; fragment HLSL source reuse (`#933`) | ✅ | ➖ | ❌ |
| SSE4.1 &amp; ARM64 NEON vertex compaction, WC stream writes &amp; fast index remap (`#896`) | ✅ | ➖ | ❌ |
| NV40 fragment pack/unpack opcodes (`PK4UB`/`UP4UB`/`PKG`/`UPG`/`PK4B`/`UP4B`/`PK2US`/`UP2US`/`PK2H`/`UP2H`) | ✅ | ❌ | ✅ |
| `vm_watch` unarm-on-free/eviction, adaptive hot-page quarantine &amp; color-snapshot retirement | ✅ | ❌ | ✅ |
| Opt-in FIFO consumer busy accounting (`PS3RECOMP_RSX_FIFO_BUSY=1`, `#745`) &amp; FPS/frametime HUD (`PS3RECOMP_HUD=1`, `#898`) | ✅ | ➖ | ❌ |
| Vulkan &amp; Metal window present guard (`rsx_present_guard.h`, `#807`, `#808`) &amp; Vulkan `SignedZeroInfNanPreserve` | ✅ | ➖ | ➖ |
| Forward-branch-only vertex programs flattened without a state-machine loop | ✅ | ❌ | ✅ |
| Vulkan CPU BC1–BC3 texture decode fallback (`rsx_bc_decode.h`, `RSX_VK_NO_BC=1`) | ✅ | ❌ | ✅ |
| Vertex constant row-run staging (`RSX_VS_CB_TRIM`, Metal &amp; Vulkan), `rsx_warmup.h` shader warm-up progress API (D3D12 &amp; Metal), `RSX_SCALE` down to `0.25`, `RSX_ASYNC_THREADS=1`, and Linux Vulkan `rsx_replay` | ✅ | ❌ | ✅ |
| macOS Metal backend, MetalFX spatial upscaling, encoder state filter, ARC-free bindings, `afterMinimumDuration` pacing, macOS 15+ `MTLMathModeSafe`, &amp; `RSX_PASS_LABELS`/`RSX_PASS_SPLIT` | ✅ | ➖ | ✅ |

</details>

<details>
<summary><strong>SPU, SPURS &amp; runtime performance</strong></summary>

| Feature | `ps3recomp-ce` | `sp00nznet` | `soyjxck` |
|---|---|---|---|
| `spu_shufb` in 9 SSE4.1 ops (`#716`), SSE4.1 SPU quadword bit shifts &amp; opt-in x86-64 `SPU_FLOAT_RZ` (`#632`), opt-in `SPU_X86_INTEGER_LANES` &amp; AVX2 conversion/estimate helpers, `ps3_fma.h` MinGW fallback (`#687`) | ✅ | ➖ | ➖ |
| SSE2 packed VMX saturating add/sub, multiply-accumulate &amp; integer compares (exact sticky `VSCR`) | ✅ | ❌ | ❌ |
| `spu_drain_call` fast return (`#888`), context-stored `g_spu_trampoline_fn` on Windows &amp; macOS &amp; `WAIT_SIGNAL` 2 ms poll (`#894`) | ✅ | ❌ | ➖ |
| Opt-in non-Ver13 SPURS job kernel overlay (`#846`), `--code-end-at-word` (`#859`), `--const-indirect` &amp; `--byte-idioms` | ✅ | ❌ | ❌ |
| SPU register cache (`tools/spu_regcache.py`, `runtime/spu/spu_regcache.c`) | ✅ | ❌ | ❌ |
| Apple silicon divide-free clock &amp; NEON reservation-lost poll (`#877`) | ✅ | ❌ | ❌ |
| Opt-in Chrome trace JSON timeline (`PS3RECOMP_TRACE`, `#650`), offloaded `PS3_FTRACE` writer thread, `SPURS_LANES` (`#901`), Windows x64 `USLEEP_TSC=1` &amp; `PS3RECOMP_X86_LEVEL` | ✅ | ➖ | ➖ |
| PPU reservation publish/fence (`lwarx`/`ldarx`) &amp; stable reusable guest callback contexts | ✅ | ❌ | ✅ |
| Single SPURS task queue (`SPU_TASK_POOL`), O(1) SPU workload fingerprint index &amp; `GETLLAR` wake-on-write (`SPU_GETLLAR_WAKE`) | ✅ | ❌ | ✅ |
| SPU whole-function region lifting (`tools/spu_regions.py`, x86-64 AVX2+FMA &amp; AArch64 NEON) | ✅ | ❌ | ✅ |

</details>

<details>
<summary><strong>Port hooks, media, input &amp; platforms</strong></summary>

| Feature | `ps3recomp-ce` | `sp00nznet` | `soyjxck` |
|---|---|---|---|
| Window close-confirmation hook (`rsx_host_window_on_close`), `cellMsgDialog` host UI listener (`msgdialog_host.h`) &amp; audio silence hook (`cellAudio_host_silence`) | ✅ | ❌ | ➖ |
| Shared `PadHostState`, framework-free GameController map (`#825`), `PAD_NO_HOST=pads` &amp; opt-in `cellPad_preview`/`cellPad_set_remap` hooks | ✅ | ➖ | ➖ |
| Host movie redirect hook (`sail_movie_redirect_hook`), `cellSail_host_playing` &amp; Media Foundation `sail_movie` decoder | ✅ | ❌ | ❌ |
| Lock-free SPSC stereo audio ring (`libs/audio/audio_ring.h`, `#824`) &amp; opt-in native OSK hosts (macOS `#749`, SDL2/Vulkan `#740`, Windows `#750`) | ✅ | ➖ | ❌ |
| DualShock 3 pressure-sensitive buttons | ✅ | ❌ | ❌ |
| SDL3 pad backend | ✅ (opt-in, delay-loaded on Windows; SDL2 kept on Linux/macOS) | ❌ | ✅ (SDL3 required on Linux/macOS/Android) |
| Built-in ATRAC3plus decoder (`PS3RECOMP_ATRAC_LGPL`, toggleable OFF to `at3_stub`) | ✅ | ✅ | ❌ |
| Desktop PC CI green (Windows, Linux, Linux Vulkan, macOS arm64) | ✅ | ✅ | ✅ |
| PlayStation 4/5, Nintendo Switch &amp; Android host ports | ❌ | ❌ | ✅ |
| Prebuilt SDK release zips | ❌ | ✅ | ❌ |

</details>

## Platform support

| | Windows | macOS (arm64) | Linux |
|---|---|---|---|
| Runtime + lifter / C tests in CI | ✅ | ✅ | ✅ |
| Render backend | D3D12; Vulkan (`RSX_BACKEND=vulkan`, with Vulkan SDK) | Metal | Vulkan (opt-in); null (headless, CI) |
| Retail title verified in this tree | **yes** | no | no |

## Quick start

Prerequisites: CMake 3.20+, Ninja, C17/C++20 compiler (`clang-cl` on Windows, GCC/Clang on Linux, Apple Clang on macOS), SDL2 on Linux/macOS, and Python 3.10+ (managed via `mise.toml` on Python 3.15 + `uv`).

```bash
git clone https://github.com/dysasm/ps3recomp-ce.git
cd ps3recomp-ce
mise install                    # optional: installs Python 3.15, uv, ruff, ty, etc.
uv venv && uv pip install -r requirements.txt

# 1. Analyze ELF/PRX imports & functions
python tools/ppu_loader.py /path/to/EBOOT.ELF -o out/

# 2. Lift PPU code to C++ (include --hle-stubs)
python tools/ppu_lifter.py /path/to/EBOOT.ELF --functions out/EBOOT.functions.json --hle-stubs out/EBOOT.imports.json --output templates/project/recompiled/

# 3. Generate NID -> HLE dispatch table and build
python tools/gen_hle_nids.py --all --out templates/project/recompiled/ppu_hle_nids.cpp
cmake -S templates/project -B templates/project/build -G Ninja
cmake --build templates/project/build
```

## Documentation

| Topic | Where to look |
|---|---|
| Getting started & building | [docs/GETTING_STARTED.md](docs/GETTING_STARTED.md), [docs/BUILDING.md](docs/BUILDING.md), [docs/GAME_PORTING_GUIDE.md](docs/GAME_PORTING_GUIDE.md) |
| Architecture, runtime & modules | [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md), [docs/RUNTIME.md](docs/RUNTIME.md), [docs/MODULE_STATUS.md](docs/MODULE_STATUS.md), [docs/MODULES_REFERENCE.md](docs/MODULES_REFERENCE.md) |
| Graphics, SPU & tools | [docs/RSX_GRAPHICS.md](docs/RSX_GRAPHICS.md), [docs/SPU_LIFTER.md](docs/SPU_LIFTER.md), [docs/TOOLS.md](docs/TOOLS.md), [docs/DIAGNOSTICS.md](docs/DIAGNOSTICS.md) |
| RPCS3 differential call-trace audit | [docs/HLE_TRACE_DIFF.md](docs/HLE_TRACE_DIFF.md), [AGENTS.md](AGENTS.md), [.agents/skills/pr-review/SKILL.md](.agents/skills/pr-review/SKILL.md) |
| Upstream queue & verdict log | [docs/upstream/QUEUE.md](docs/upstream/QUEUE.md), [docs/upstream/triage.jsonl](docs/upstream/triage.jsonl), [docs/upstream/log/](docs/upstream/log/), [dysasm/ps3recomp-upstream](https://github.com/dysasm/ps3recomp-upstream) |

<details>
<summary><strong>Tracked upstream forks &amp; sources</strong></summary>

Upstream commits, pull requests, and releases are archived daily by [dysasm/ps3recomp-upstream](https://github.com/dysasm/ps3recomp-upstream) and reviewed individually against this trunk ([docs/upstream/QUEUE.md](docs/upstream/QUEUE.md)):

- [sp00nznet/ps3recomp](https://github.com/sp00nznet/ps3recomp): original upstream project (ports, prebuilt releases, community Discord)
- [soyjxck/ps3recomp](https://github.com/soyjxck/ps3recomp): register-file draw engine, Vulkan/D3D12, SPU/SPURS work
- [JonathanDC64/ps3recomp](https://github.com/JonathanDC64/ps3recomp): D3D12/DLSS/HDR and SPU SIMD work
- [tekulvw/ps3recomp](https://github.com/tekulvw/ps3recomp): HLE, VFS, GCM, and RUDP fixes
- [mario910/ps3recomp](https://github.com/mario910/ps3recomp): SPURS, SPU, and RSX fixes
- [Ariq139/ps3recomp](https://github.com/Ariq139/ps3recomp): SPURS JobQueue and SPU/GCM performance work

</details>

## License

Clean-room implementations only (no proprietary Sony code, firmware, or keys; see [docs/FIRMWARE_LLE.md](docs/FIRMWARE_LLE.md)). RPCS3 is used strictly as a behavioural reference (logs/GDB), never as a code source.

MIT License ([LICENSE](LICENSE)). Community edition maintained by [@dysasm](https://github.com/dysasm), built on ps3recomp by Ned Heller ([@sp00nznet](https://github.com/sp00nznet)) and all contributors in [CONTRIBUTORS.md](CONTRIBUTORS.md).
