#!/usr/bin/env python3
"""Opaque draws wait for their async pipeline build (RSX_ASYNC_OPAQUE_WAIT
default on) while blended and depth-only draws still skip; RSX_ASYNC_OPAQUE_WAIT=0
restores skipping all draws."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

if sys.platform.startswith("linux"):
    print("SKIP: async pipeline builds are compiled in on Windows and macOS only")
    raise SystemExit(0)

ROOT = Path(__file__).resolve().parents[1]
SRCS = [
    "libs/video/tests/test_rsx_async_opaque_wait.c",
    "libs/video/rsx_draw_engine.c",
    "libs/video/rsx_dispatch.c",
    "libs/video/rsx_vertex_compact.c",
    "libs/video/rsx_texture_layout.c",
    "libs/video/rsx_vp_decompiler.c",
    "libs/video/rsx_fp_decompiler.c",
]

with tempfile.TemporaryDirectory(prefix="rsx-async-opaque-wait-") as tmp:
    if os.name == "nt":
        from msvc_env import environ
        base_env = environ()
        cc = shutil.which("clang-cl", path=base_env.get("PATH"))
        if not cc:
            print("SKIP: clang-cl not found")
            raise SystemExit(0)
        out = Path(tmp) / "test.exe"
        subprocess.run(
            [
                cc, "/O1", "/UNDEBUG", "/D_CRT_SECURE_NO_WARNINGS",
                f"/I{ROOT / 'include'}", f"/I{ROOT / 'libs/video'}",
                *[str(ROOT / s) for s in SRCS],
                f"/Fe:{out}", "/link", "kernel32.lib",
            ],
            check=True,
            env=base_env,
            timeout=180,
        )
    else:
        base_env = dict(os.environ)
        out = Path(tmp) / "test"
        subprocess.run(
            [
                os.environ.get("CC", "cc"), "-std=gnu17", "-O1", "-UNDEBUG",
                "-I", str(ROOT / "include"), "-I", str(ROOT / "libs/video"),
                *[str(ROOT / s) for s in SRCS],
                "-pthread", "-lm", "-o", str(out),
            ],
            check=True,
            env=base_env,
            timeout=180,
        )
    run_env = {k: v for k, v in base_env.items() if not k.startswith("RSX_")}
    run_env["RSX_ASYNC_SHADERS"] = "1"
    run_env["RSX_ASYNC_WAIT_MS"] = "1"
    subprocess.run([str(out), "on"], env=run_env, check=True, timeout=30)
    run_env["RSX_ASYNC_OPAQUE_WAIT"] = "0"
    subprocess.run([str(out), "off"], env=run_env, check=True, timeout=30)
