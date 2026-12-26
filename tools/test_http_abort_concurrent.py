#!/usr/bin/env python3
"""Cross-thread cellHttp abort, close, and destroy against a blocked send/recv.

Builds and runs libs/network/tests/test_http_abort_concurrent.c against a
stalling loopback server, verifying both prompt wake-up without UAF and the
return codes measured on Sony's libhttp.sprx (firmware 4.93) in RPCS3.

It needs a host C compiler (under CI=1 a missing one fails instead of
skipping).

Usage:
    python3 tools/test_http_abort_concurrent.py
"""

import os
import shutil
import subprocess
import sys
import tempfile

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)
TESTS = os.path.join(ROOT, "libs", "network", "tests")
SOURCES = [os.path.join(TESTS, "test_http_abort_concurrent.c")]


def _cc():
    return (shutil.which(os.environ.get("CC", "cc")) or shutil.which("clang")
            or shutil.which("gcc"))


def main():
    cc = _cc()
    if cc is None:
        if os.environ.get("CI"):
            print("FAIL: no C compiler found")
            return 1
        print("skip test_http_abort_concurrent: no C compiler")
        return 0
    with tempfile.TemporaryDirectory() as td:
        exe = os.path.join(td, "test_http_abort_concurrent")
        cmd = [cc, "-std=gnu17", "-w", "-I" + os.path.join(ROOT, "include"),
               "-o", exe] + SOURCES + (["-lws2_32"] if os.name == "nt" else ["-pthread"])
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            print("FAIL: fixture did not build")
            print((r.stdout + r.stderr)[-4000:])
            return 1
        r = subprocess.run([exe], capture_output=True, text=True, timeout=30)
        sys.stdout.write(r.stdout)
        if r.returncode != 0 and r.stderr:
            sys.stderr.write(r.stderr[-2000:])
        return r.returncode


if __name__ == "__main__":
    sys.exit(main())
