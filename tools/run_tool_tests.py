#!/usr/bin/env python3
"""Unified runner, classifier, and timing manifest for tools/test_*.py suites.

Discovers every tools/**/test_*.py script so future moves cannot silently drop
coverage, records per-test duration, compiler/platform metadata, and exit status
to an optional JSON manifest, and classifies scripts into:
  - pure:   proven platform-independent pure-Python tests
  - native: compiler-, binary-, or OS-dependent tests (default for unknown tests)

usage:
  python tools/run_tool_tests.py [--tier all|pure|native] [--jobs N]
                                 [--manifest path.json] [--list] [--fail-fast]
"""
import argparse
import concurrent.futures
import json
import os
import pathlib
import platform
import re
import subprocess
import sys
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent
TOOLS_DIR = ROOT / "tools"

# Conservative heuristic: anything referencing compilers, CMake/CTest, ctypes,
# platform branches, or native driver compilation stays in the native tier.
NATIVE_RE = re.compile(
    r"\b(clang|gcc|g\+\+|msvc_env|cmake|ctest|ctypes|win32|darwin|linux|"
    r"sys\.platform|os\.name|shutil\.which|compile_driver|build_driver)\b"
)


def discover_tests(tools_dir=TOOLS_DIR):
    """Return sorted list of test_*.py paths relative to repo root (POSIX slashes)."""
    found = []
    for p in sorted(pathlib.Path(tools_dir).rglob("test_*.py")):
        if "__pycache__" in p.parts:
            continue
        found.append(p.relative_to(ROOT).as_posix())
    return sorted(found)


def classify_test(rel_path, root=ROOT):
    """Return 'pure' or 'native'. Unknown/unreadable tests default to 'native'."""
    try:
        text = (pathlib.Path(root) / rel_path).read_text(encoding="utf-8", errors="replace")
    except OSError:
        return "native"
    return "native" if NATIVE_RE.search(text) else "pure"


def run_one(rel_path, env):
    t0 = time.monotonic()
    cp = subprocess.run(
        [sys.executable, str(ROOT / rel_path)],
        cwd=str(ROOT),
        env=env,
        capture_output=True,
        text=True,
    )
    dt = round(time.monotonic() - t0, 3)
    combined = (cp.stdout or "") + (cp.stderr or "")
    skipped = bool(re.search(r"\bSKIP(?:PED)?\b", combined)) and cp.returncode == 0
    return {
        "test": rel_path,
        "tier": classify_test(rel_path),
        "returncode": cp.returncode,
        "duration_s": dt,
        "skipped": skipped,
        "stdout": cp.stdout,
        "stderr": cp.stderr,
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--tier", choices=("all", "pure", "native"), default="all")
    ap.add_argument("--jobs", type=int, default=1, help="parallel workers (default 1)")
    ap.add_argument("--manifest", help="write JSON timing and coverage manifest here")
    ap.add_argument("--list", action="store_true", help="list discovered tests and their tiers without running")
    ap.add_argument("--fail-fast", action="store_true", help="stop on first failure (sequential mode)")
    args = ap.parse_args()

    all_tests = discover_tests()
    classified = [(t, classify_test(t)) for t in all_tests]
    selected = [t for t, tier in classified if args.tier == "all" or tier == args.tier]

    if args.list:
        for t, tier in classified:
            if args.tier == "all" or tier == args.tier:
                print(f"{tier:6s}  {t}")
        print(f"\nTotal: {len(selected)} selected of {len(all_tests)} discovered "
              f"(pure={sum(1 for _, tr in classified if tr == 'pure')}, "
              f"native={sum(1 for _, tr in classified if tr == 'native')})")
        return 0

    env = dict(os.environ)
    t_start = time.monotonic()
    results = []
    failed = []

    if args.jobs <= 1:
        for rel in selected:
            print(f"--- {rel}", flush=True)
            res = run_one(rel, env)
            results.append({k: v for k, v in res.items() if k not in ("stdout", "stderr")})
            if res["returncode"] != 0:
                if res["stdout"]:
                    sys.stdout.write(res["stdout"])
                if res["stderr"]:
                    sys.stderr.write(res["stderr"])
                print(f"FAIL ({res['returncode']}, {res['duration_s']}s): {rel}", flush=True)
                failed.append(rel)
                if args.fail_fast:
                    break
    else:
        with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
            futs = {pool.submit(run_one, rel, env): rel for rel in selected}
            for fut in concurrent.futures.as_completed(futs):
                res = fut.result()
                results.append({k: v for k, v in res.items() if k not in ("stdout", "stderr")})
                if res["returncode"] != 0:
                    print(f"FAIL ({res['returncode']}, {res['duration_s']}s): {res['test']}", flush=True)
                    if res["stdout"]:
                        sys.stdout.write(res["stdout"])
                    if res["stderr"]:
                        sys.stderr.write(res["stderr"])
                    failed.append(res["test"])
        results.sort(key=lambda r: r["test"])

    total_s = round(time.monotonic() - t_start, 3)
    manifest = {
        "platform": sys.platform,
        "machine": platform.machine(),
        "python": platform.python_version(),
        "ci": env.get("CI", ""),
        "cc": env.get("CC", ""),
        "cxx": env.get("CXX", ""),
        "tier": args.tier,
        "discovered": len(all_tests),
        "selected": len(selected),
        "executed": len(results),
        "failed": len(failed),
        "duration_s": total_s,
        "tests": results,
    }
    if args.manifest:
        mp = pathlib.Path(args.manifest)
        mp.parent.mkdir(parents=True, exist_ok=True)
        mp.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    print(f"run_tool_tests: {len(results) - len(failed)}/{len(results)} passed "
          f"(discovered={len(all_tests)}, tier={args.tier}, {total_s}s)")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
