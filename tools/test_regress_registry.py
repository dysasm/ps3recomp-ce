#!/usr/bin/env python3
"""Tests for tools/regress.py local registry overrides and required-port gating."""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REGRESS = os.path.join(ROOT, "tools", "regress.py")


def run_regress(args, env_extra=None):
    env = dict(os.environ)
    if env_extra:
        env.update(env_extra)
    return subprocess.run(
        [sys.executable, REGRESS, *args],
        cwd=ROOT,
        env=env,
        capture_output=True,
        text=True,
    )


def main():
    with tempfile.TemporaryDirectory() as td:
        reg = os.path.join(td, "custom.toml")
        with open(reg, "w", encoding="utf-8") as f:
            f.write(
                '[toolkit]\n'
                '[[port]]\n'
                'name = "opt_missing"\n'
                'dir = "does-not-exist-opt"\n'
                'cmd = ["dummy"]\n'
                '[[port]]\n'
                'name = "req_missing"\n'
                'dir = "does-not-exist-req"\n'
                'cmd = ["dummy"]\n'
                'required = true\n'
            )

        # 1. --registry lists both with optional/required labels
        r = run_regress(["--registry", reg, "list"])
        assert r.returncode == 0, r.stderr
        assert "opt_missing" in r.stdout and "optional" in r.stdout, r.stdout
        assert "req_missing" in r.stdout and "required" in r.stdout, r.stdout

        # 2. Env override PS3RECOMP_REGRESS_REGISTRY works identically
        r = run_regress(["list"], env_extra={"PS3RECOMP_REGRESS_REGISTRY": reg})
        assert r.returncode == 0 and "req_missing" in r.stdout, r.stdout + r.stderr

        # 3. Missing optional port skips cleanly (exit 0) under --shots (no golden needed)
        r = run_regress(["--registry", reg, "check", "opt_missing", "--no-build", "--shots"])
        assert r.returncode == 0, f"expected 0, got {r.returncode}: {r.stdout} {r.stderr}"
        assert "SKIPPED" in r.stdout and "optional" in r.stdout, r.stdout

        # 4. Missing optional port with --require-all fails (exit 2)
        r = run_regress(["--registry", reg, "check", "opt_missing", "--no-build", "--shots", "--require-all"])
        assert r.returncode == 2, f"expected 2, got {r.returncode}: {r.stdout} {r.stderr}"
        assert "MISSING REQUIRED" in r.stdout, r.stdout

        # 5. Missing required=true port fails (exit 2) even without --require-all
        r = run_regress(["--registry", reg, "check", "req_missing", "--no-build", "--shots"])
        assert r.returncode == 2, f"expected 2, got {r.returncode}: {r.stdout} {r.stderr}"
        assert "MISSING REQUIRED" in r.stdout, r.stdout

    print("test_regress_registry: PASS (5/5 checks)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
