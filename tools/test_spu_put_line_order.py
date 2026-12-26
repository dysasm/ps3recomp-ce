#!/usr/bin/env python3
"""SPU writes store each 128-byte line's first word last (runtime/spu/spu_line_store.h)."""
import os
import shlex
import shutil
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or shutil.which("cc")
if not cc:
    if os.environ.get("CI"):
        raise SystemExit("FAIL: no C compiler found")
    print("SKIP: no C compiler")
    raise SystemExit(0)

env = {k: v for k, v in os.environ.items() if not k.startswith(("SPU_", "SPURS_", "PS3RECOMP_"))}
with tempfile.TemporaryDirectory(prefix="spu-put-line-order-") as tmp:
    binary = Path(tmp) / ("fixture.exe" if os.name == "nt" else "fixture")
    cmd = [cc, "-std=gnu17", "-O1", "-UNDEBUG", "-w",
           *shlex.split(os.environ.get("CFLAGS", "")),
           "-I" + str(root / "include"), "-I" + str(root / "runtime/spu"),
           "-I" + str(root / "runtime/platform"),
           str(root / "runtime/spu/tests/test_spu_put_line_order.c")]
    if os.name != "nt":
        cmd += [str(root / "runtime/platform/win32_compat.c"), "-pthread"]
    cmd += ["-o", str(binary)]
    subprocess.run(cmd, check=True, timeout=300)
    result = subprocess.run([str(binary)], env=env, cwd=tmp, capture_output=True, text=True, timeout=60)
    print(result.stdout, end="")
    print(result.stderr, end="")
    raise SystemExit(result.returncode)
