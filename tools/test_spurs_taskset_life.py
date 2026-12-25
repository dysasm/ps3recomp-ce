#!/usr/bin/env python3
"""cellSpurs tasksets: creation, shutdown, join and destruction as Sony's library has them (tests/test_spurs_taskset_life.c)."""
import os
import platform
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
cc = os.environ.get("CC") or shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
if not cc:
    print("FAIL: no C compiler" if os.environ.get("CI") else "SKIP: no C compiler")
    raise SystemExit(1 if os.environ.get("CI") else 0)
units = [root / "runtime/spu" / f"{u}.c" for u in (
    "spu_channels", "spu_drain", "spu_lockstep", "spu_coherency", "spu_workload", "spurs_policy", "spurs_job",
    "spu_tsp_weak", "spu_vm_pagemap", "spurs_policy_blob_weak", "spu_interp", "tests/fork_runtime_standins")]
units += [root / "libs/spurs/spurs_taskset.c", root / "libs/spurs/spurs_pm.c", root / "runtime/platform/env_cache.c"]
if os.name == "nt":
    link = ["-lsynchronization", "-lwinmm"]
else:
    units.append(root / "runtime/platform/win32_compat.c")
    link = ["-Wl,-dead_strip" if platform.system() == "Darwin" else "-Wl,--gc-sections", "-pthread", "-lm"]
env = {k: v for k, v in os.environ.items() if not k.startswith(("SPU_", "SPURS_", "YDKJ_", "LBP_", "GH3_", "PS3"))}
with tempfile.TemporaryDirectory(prefix="spurs-taskset-life-") as tmp:
    exe = Path(tmp) / "test.exe"
    r = subprocess.run([cc, "-std=gnu17", "-O1", "-w", "-UNDEBUG", "-D_GNU_SOURCE", "-ffunction-sections", "-fdata-sections",
                        "-I" + str(root / "include"), "-I" + str(root / "runtime/spu"), "-I" + str(root / "runtime/platform"),
                        str(root / "tests/test_spurs_taskset_life.c"), *map(str, units), *link, "-o", str(exe)],
                       capture_output=True, text=True)
    if r.returncode:
        print("FAIL: the fixture did not build\n" + (r.stdout + r.stderr)[-5000:])
        raise SystemExit(1)
    r = subprocess.run([str(exe)], cwd=tmp, env=env, capture_output=True, text=True, timeout=100)
    print("\n".join(x for x in r.stdout.splitlines() if x.startswith(("[FAIL]", "FAIL", "PASS"))))
    if r.returncode:
        print(r.stderr[-1500:])
    sys.exit(r.returncode)
