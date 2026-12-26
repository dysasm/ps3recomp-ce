#!/usr/bin/env python3
"""MFC DMA range guard against a 4 KiB PROT_NONE/PAGE_NOACCESS page inside a 64 KiB chunk."""
import os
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

with tempfile.TemporaryDirectory(prefix="spu-dma-guard-") as tmp:
    binary = Path(tmp) / ("test_spu_dma_guard.exe" if os.name == "nt" else "test_spu_dma_guard")
    srcs = [
        str(root / "runtime/spu/tests/test_spu_dma_guard.c"),
        str(root / "runtime/spu/spu_vm_pagemap.c"),
    ]
    flags = ["-std=gnu17", "-O1", "-UNDEBUG", "-w",
             "-I" + str(root / "include"), "-I" + str(root / "runtime/spu"),
             "-I" + str(root / "runtime/platform")]
    if os.name != "nt":
        srcs.append(str(root / "runtime/platform/win32_compat.c"))
        extra = ["-lpthread", "-lm"]
    else:
        extra = []
    subprocess.run([cc, *flags, *srcs, *extra, "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("PASS: MFC range guard rejects a DMA crossing a 4 KiB guard page")
