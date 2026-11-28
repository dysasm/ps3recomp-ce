#!/usr/bin/env python3
"""Build and run cellPad's SDL tests (libs/input/tests) on Windows with clang-cl.

    python tools/test_pad_win.py --sdl 3 --sdl-root <SDL3-devel-VC dir> [--out <dir>]
    python tools/test_pad_win.py --sdl 2 --sdl-root <SDL2-devel-VC dir> [--out <dir>]

--sdl-root is an unpacked SDL<n>-devel-<v>-VC.zip (a port's build fetches one
into build/_deps). Each test is built against it, with its DLL copied beside
the test exe (cellPadInit loads it from there). The SDL tests fake every SDL
call that would reach a controller, so nothing is opened; the one test with no
fakes (sensor mode) runs with PAD_BACKEND=xinput and PAD_NO_HOST=1, so it reads
no pad either. Needs Visual Studio 2022 with its Clang
component; exes go to --out (default: %TEMP%/ps3recomp-pad-tests), never into
the repository.
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
TESTS = ["test_pad_rumble", "test_pad_hotplug", "test_pad_face_button_hint",
         "test_pad_ds3_pressure", "test_pad_sensor_mode", "test_pad_keyboard"]
VS = r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools"


def main():
    # Run without arguments (the CI loop over tools/test_*.py), there is no SDL
    # to build against: skip. A pad test run passes --sdl and --sdl-root.
    if len(sys.argv) == 1:
        print("SKIP: needs --sdl {2,3} --sdl-root <SDL devel folder>")
        return 0
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--sdl", choices=("2", "3"), required=True)
    ap.add_argument("--sdl-root", required=True, help="unpacked SDL<n>-devel-<v>-VC folder")
    ap.add_argument("--out", default=os.path.join(tempfile.gettempdir(), "ps3recomp-pad-tests"))
    ap.add_argument("--vs", default=VS, help="Visual Studio (Build Tools) folder")
    ap.add_argument("tests", nargs="*", default=TESTS)
    a = ap.parse_args()

    name = f"SDL{a.sdl}"
    inc = os.path.join(a.sdl_root, "include")
    lib = os.path.join(a.sdl_root, "lib", "x64")
    if a.sdl == "2" and not os.path.isdir(os.path.join(inc, "SDL2")):
        sys.exit(f"{inc} has no SDL2/ folder (the port's build makes one: it copies the headers there)")
    for f in (os.path.join(lib, f"{name}.lib"), os.path.join(lib, f"{name}.dll")):
        if not os.path.exists(f):
            sys.exit(f"missing {f}")
    out = os.path.join(a.out, name)
    os.makedirs(out, exist_ok=True)
    shutil.copy2(os.path.join(lib, f"{name}.dll"), out)

    vcvars = os.path.join(a.vs, r"VC\Auxiliary\Build\vcvars64.bat")
    clang = os.path.join(a.vs, r"VC\Tools\Llvm\x64\bin\clang-cl.exe")
    defs = ["-DPS3RECOMP_PAD_USE_SDL3"] if a.sdl == "3" else ["-DPS3RECOMP_PAD_USE_SDL2", "-DSDL_MAIN_HANDLED"]
    no_fakes = {"test_pad_sensor_mode"}
    failed = []
    for t in a.tests:
        src = os.path.join(ROOT, "libs", "input", "tests", t + ".c")
        exe = os.path.join(out, t + ".exe")
        cc = (f'@call "{vcvars}" >nul && "{clang}" /nologo /std:c17 /W0 /Od /Zi -D_CRT_SECURE_NO_WARNINGS '
              f'{" ".join(defs)} -I"{os.path.join(ROOT, "include")}" -I"{inc}" "{src}" '
              f'/Fe:"{exe}" /Fo:"{os.path.join(out, t + ".obj")}" /link "{os.path.join(lib, name + ".lib")}" user32.lib')
        bat = os.path.join(out, t + "_build.bat")   # cmd's quoting, not Python's
        with open(bat, "w") as f:
            f.write(cc + "\n")
        r = subprocess.run(["cmd", "/c", bat], capture_output=True, text=True)
        if r.returncode != 0:
            print(f"{t}: BUILD FAILED\n{r.stdout}{r.stderr}")
            failed.append(t)
            continue
        env = dict(os.environ)
        if t in no_fakes:
            env.update(PAD_BACKEND="xinput", PAD_NO_HOST="1")
        r = subprocess.run([exe], capture_output=True, text=True, cwd=out, env=env, timeout=120)
        last = (r.stdout.strip().splitlines() or ["(no output)"])[-1]
        if r.returncode != 0:
            print(f"{t}: FAILED (exit {r.returncode})\n{r.stdout}{r.stderr}")
            failed.append(t)
        else:
            print(f"{name} {last}")
    if failed:
        print(f"{name}: {len(failed)} failed: {', '.join(failed)}")
        return 1
    print(f"{name}: all {len(a.tests)} passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
