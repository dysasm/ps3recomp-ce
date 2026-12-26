#!/usr/bin/env python3
"""Job chains through the real cellSpurs.c: serial by default, overlapping up to
maxContention under SPURS_JC_PARALLEL=1 with SYNC honoured and SPUs claimed in
chain order from those the chain's priority table allows, completions
announced in chain order, and no lost job guard notify."""
import os
from pathlib import Path
import platform
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
units = [
    "spu_channels", "spu_drain", "spu_lockstep", "spu_coherency", "spu_workload",
    "spurs_policy", "spurs_job", "spu_tsp_weak", "spu_vm_pagemap",
    "spurs_policy_blob_weak", "spu_interp",
]
srcs = [
    str(root / "tests/test_spurs_jobchain_parallel.c"),
    *[str(root / "runtime/spu" / f"{u}.c") for u in units],
    str(root / "runtime/platform/env_cache.c"),
    str(root / "runtime/spu/tests/fork_runtime_standins.c"),
]

with tempfile.TemporaryDirectory(prefix="spurs-jobchain-parallel-") as tmp:
    if os.name == "nt":
        from msvc_env import environ
        env = environ()
        cc = shutil.which("clang-cl", path=env.get("PATH"))
        if not cc:
            print("SKIP: clang-cl not found")
            raise SystemExit(0)
        out = Path(tmp) / "test.exe"
        subprocess.run(
            [
                cc, "/O1", "/Gy", "/Gw", "/UNDEBUG", "/D_CRT_SECURE_NO_WARNINGS",
                f"/I{root / 'include'}", f"/I{root / 'runtime/spu'}", f"/I{root / 'runtime/platform'}",
                *srcs, f"/Fe:{out}",
                "/link", "/OPT:REF", "kernel32.lib",
            ],
            check=True,
            env=env,
        )
    else:
        env = dict(os.environ)
        out = Path(tmp) / "test"
        subprocess.run(
            [
                os.environ.get("CC", "cc"), "-std=gnu17", "-D_GNU_SOURCE", "-O1", "-UNDEBUG",
                "-ffunction-sections", "-fdata-sections",
                "-Wl,-dead_strip" if platform.system() == "Darwin" else "-Wl,--gc-sections",
                "-I" + str(root / "include"),
                "-I" + str(root / "runtime/spu"),
                "-I" + str(root / "runtime/platform"),
                *srcs,
                str(root / "runtime/platform/win32_compat.c"),
                "-pthread", "-lm", "-o", str(out),
            ],
            check=True,
            env=env,
        )
    run_env = dict(env)
    run_env.pop("SPURS_JC_PARALLEL", None)
    subprocess.run([str(out), "serial"], check=True, timeout=60, env=run_env)
    run_env["SPURS_JC_PARALLEL"] = "1"
    subprocess.run([str(out), "parallel"], check=True, timeout=60, env=run_env)
