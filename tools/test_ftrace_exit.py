#!/usr/bin/env python3
"""Verify ps3_ftrace.h offloaded writer thread and thread-creation fallback."""
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
src = root / "tests" / "test_ftrace_exit.cpp"

if os.name == "nt":
    from msvc_env import environ
    env = environ()
    cxx = shutil.which("clang++", path=env.get("PATH"))
    if not cxx:
        print("SKIP: clang++ not found")
        raise SystemExit(0)
    base_cmd = [cxx, "-std=c++17", "-O2", "-UNDEBUG", "-D_CRT_SECURE_NO_WARNINGS", f"-I{root / 'include'}"]
    tail_cmd = []
    suffix = ".exe"
else:
    env = dict(os.environ)
    cxx = os.environ.get("CXX") or shutil.which("c++") or shutil.which("clang++") or shutil.which("g++")
    if not cxx:
        print("SKIP: no C++ compiler")
        raise SystemExit(0)
    base_cmd = [cxx, "-std=c++17", "-O2", "-UNDEBUG", f"-I{root / 'include'}"]
    tail_cmd = ["-pthread"]
    suffix = ""

with tempfile.TemporaryDirectory(prefix="ftrace-exit-") as tmp:
    tmp_p = Path(tmp)
    for tag, extra in (("writer", []), ("no-writer", ["-DTEST_NO_WRITER"])):
        exe = tmp_p / f"test_{tag}{suffix}"
        out = tmp_p / f"{tag}.txt"
        subprocess.run([*base_cmd, *extra, str(src), *tail_cmd, "-o", str(exe)], check=True, env=env)
        run_env = dict(env)
        run_env["PS3_FTRACE"] = f"0:0.05:{out}"
        subprocess.run([str(exe)], check=True, timeout=30, env=run_env)
        assert out.exists() and out.stat().st_size > 0, f"{tag}: trace file not written"
        text = out.read_text(encoding="utf-8")
        assert "T 1 worker" in text, f"{tag}: missing thread name"
        assert "# ps3_ftrace " in text, f"{tag}: missing header"
        print(f"PASS {tag} ({len(text.splitlines())} lines)")
