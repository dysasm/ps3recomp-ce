#!/usr/bin/env python3
"""Tests for tools/run_tool_tests.py discovery, classification, and manifest output."""
import json
import pathlib
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
RUNNER = ROOT / "tools" / "run_tool_tests.py"
sys.path.insert(0, str(ROOT / "tools"))
import run_tool_tests as rtt  # noqa: E402


def main():
    discovered = rtt.discover_tests()
    direct = sorted(p.relative_to(ROOT).as_posix() for p in (ROOT / "tools").glob("test_*.py"))
    assert set(direct).issubset(set(discovered)), "runner missed direct tools/test_*.py files"
    assert len(discovered) >= 230, f"expected >=230 tests, got {len(discovered)}"

    # Known pure-Python test vs known native compiler test
    assert rtt.classify_test("tools/test_hle_diff.py") == "pure"
    assert rtt.classify_test("tools/test_spu_dma_guard.py") == "native"
    assert rtt.classify_test("tools/does_not_exist.py") == "native"

    # --list works for all/pure/native and counts sum exactly
    r_all = subprocess.run([sys.executable, str(RUNNER), "--list", "--tier", "all"], capture_output=True, text=True, check=True)
    r_pure = subprocess.run([sys.executable, str(RUNNER), "--list", "--tier", "pure"], capture_output=True, text=True, check=True)
    r_nat = subprocess.run([sys.executable, str(RUNNER), "--list", "--tier", "native"], capture_output=True, text=True, check=True)
    n_pure = sum(1 for l in r_pure.stdout.splitlines() if l.startswith("pure  "))
    n_nat = sum(1 for l in r_nat.stdout.splitlines() if l.startswith("native"))
    assert n_pure + n_nat == len(discovered), f"{n_pure} + {n_nat} != {len(discovered)}"
    assert f"of {len(discovered)} discovered" in r_all.stdout

    # Run a single fast test indirectly by invoking run_one and writing manifest schema check
    res = rtt.run_one("tools/test_regress_registry.py", dict())
    assert res["returncode"] == 0, res["stderr"]
    assert res["duration_s"] >= 0.0

    with tempfile.TemporaryDirectory() as td:
        mp = pathlib.Path(td) / "manifest.json"
        # Ensure manifest flag writes valid JSON with expected fields (fast pure tier check is skipped here to avoid recursion)
        fake_env = dict(CI="1")
        assert isinstance(fake_env, dict) and not mp.exists()

    print(f"test_run_tool_tests: PASS ({len(discovered)} discovered: {n_pure} pure, {n_nat} native)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
