#!/usr/bin/env python3
"""sys_lwmutex and sys_lwcond, as Sony's liblv2 has them.

Builds the real handlers (the whole section of runtime/ppu/ppu_sysprx.cpp) into
a small host program with guest threads on host threads, and makes the calls a
probe program made with Sony's liblv2.sprx in RPCS3: every return value, the
words of both structures, which thread a signal wakes and in what order.

It needs a host C++ compiler (under CI=1 a missing one fails instead of
skipping).

Usage:
    python3 tools/test_lwsync.py
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FIRST = " * Lightweight mutex (sys_lwmutex)"
AFTER = "/* sys_ppu_thread_get_id("

HARNESS = r'''
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>
#include "platform/win32_compat.h"
#include "ps3emu/ps3_trace.h"
static uint8_t mem[0x10000];
static void vm_write32(uint32_t a, uint32_t v) { __atomic_store_n((uint32_t*)(mem + a), __builtin_bswap32(v), __ATOMIC_SEQ_CST); }
static uint32_t vm_read32(uint32_t a) { return __builtin_bswap32(__atomic_load_n((uint32_t*)(mem + a), __ATOMIC_SEQ_CST)); }
static void vm_fast_write32(uint32_t a, uint32_t v) { vm_write32(a, v); }
static uint32_t vm_fast_read32(uint32_t a) { return vm_read32(a); }
struct ppu_context { uint64_t gpr[32]; uint64_t thread_id, lr; };
static int32_t prio[64];
static std::atomic<int> alive[64];
extern "C" { volatile long long g_gcm_ref_pub_count; unsigned long long ppu_thread_cpu_us(unsigned) { return 0; }
unsigned ppu_thread_prof_pc(unsigned) { return 0; } void ppu_thread_note_block(uint64_t) {}
int ppu_thread_exists(uint64_t t) { return t < 64 && alive[t]; } int32_t ppu_thread_priority(uint64_t t) { return prio[t]; } }
@SECTION@
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("[FAIL] line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)
enum { M = 0x1000, M2 = 0x1040, C = 0x1080, C2 = 0x10A0, ATTR = 0x1100, EE = 0xEEEEEEEE,
       INVAL = 0x80010002, SRCH = 0x80010005, DEADLK = 0x80010008, PERM = 0x80010009, BUSY = 0x8001000A, TIMEDOUT = 0x8001000B };
typedef void (*Fn)(ppu_context*);
static uint32_t call(int tid, Fn f, uint32_t a, uint64_t b = 0)
{
    ppu_context c = {};
    c.gpr[3] = a; c.gpr[4] = b; c.thread_id = tid;
    /* as ps3_hle_call: the fast form first */
    if (f == sys_lwmutex_lock ? !sys_lwmutex_lock_fast(&c) : f == sys_lwmutex_unlock ? !sys_lwmutex_unlock_fast(&c) : 1) f(&c);
    CHECK(c.gpr[3] == (uint64_t)(int64_t)(int32_t)c.gpr[3], "r3 is not sign-extended");
    return (uint32_t)c.gpr[3];
}
#define RC(want, tid, f, ...) do { const uint32_t r_ = call(tid, sys_##f, __VA_ARGS__); \
    CHECK(r_ == (uint32_t)(want), "%s(%s) by %d: 0x%08X, want 0x%08X", #f, #__VA_ARGS__, (int)(tid), r_, (uint32_t)(want)); } while (0)
/* owner, attribute, count: 0x04 is 0, 0x10 an id, 0x14 left alone */
#define WORDS(at, own, attr, n) CHECK(vm_read32(at) == (uint32_t)(own) && vm_read32(at + 8) == (attr) && vm_read32(at + 12) == (n) && \
    vm_read32(at + 20) == EE, "lwmutex is %X %X %X %X", vm_read32(at), vm_read32(at + 8), vm_read32(at + 12), vm_read32(at + 20))
static uint32_t create(int at, uint32_t protocol, uint32_t recursive)
{
    vm_write32(ATTR, protocol); vm_write32(ATTR + 4, recursive);
    return call(1, sys_lwmutex_create, at, ATTR);
}
static void nap(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
static std::atomic<int> woke, seq[64];
static std::atomic<uint32_t> rcs[64];
static std::vector<std::thread> threads;
template <class F> static void start(int tid, int priority, F f)
{
    prio[tid] = priority; alive[tid] = 1; seq[tid] = 0; rcs[tid] = EE;
    threads.emplace_back([=] { f(); alive[tid] = 0; });
    nap(40);
}
static void waiter(int tid, int priority, uint64_t timeout = 0, uint32_t c = C)
{
    start(tid, priority, [=] {
        RC(0, tid, lwmutex_lock, vm_read32(c));
        rcs[tid] = call(tid, sys_lwcond_wait, c, timeout);
        CHECK(vm_read32(vm_read32(c)) == (uint32_t)tid, "tid %d came back without the lwmutex", tid);
        seq[tid] = ++woke;
        RC(0, tid, lwmutex_unlock, vm_read32(c));
    });
}
static void join() { for (auto& t : threads) t.join(); threads.clear(); woke = 0; }
static void order(int line, int a, int b, int c, int d)
{
    nap(60);
    CHECK(seq[2] == a && seq[3] == b && seq[4] == c && seq[5] == d, "(from line %d) woken %d %d %d %d, want %d %d %d %d", line,
          (int)seq[2], (int)seq[3], (int)seq[4], (int)seq[5], a, b, c, d);
}
#define ORDER(a, b, c, d) order(__LINE__, a, b, c, d)

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    memset(mem, 0xEE, sizeof mem);
    alive[1] = 1; prio[1] = 1001;
    /* create and destroy */
    static const uint32_t good[][2] = {{2, 0x20}, {2, 0x10}, {1, 0x20}, {4, 0x20}}, bad[][2] = {{3, 0x20}, {8, 0x20}, {0, 0x20}, {5, 0x20}, {2, 0}, {2, 0x30}};
    for (auto& a : bad) { CHECK(create(M2, a[0], a[1]) == INVAL, "attribute %X %X", a[0], a[1]); CHECK(vm_read32(M2) == EE, "written"); }
    for (auto& a : good) {
        CHECK(create(M2, a[0], a[1]) == 0, "attribute %X %X", a[0], a[1]); WORDS(M2, 0xFFFFFFFF, a[0] | a[1], 0);
        CHECK(vm_read32(M2 + 4) == 0 && vm_read32(M2 + 16) - 1 < EE - 1, "the queue id");
        RC(0, 1, lwmutex_destroy, M2); WORDS(M2, 0xFFFFFFFE, a[0] | a[1], 0);
    }
    for (auto& a : bad) CHECK(create(M2, a[0], a[1]) == INVAL, "attribute %X %X", a[0], a[1]);
    RC(INVAL, 1, lwmutex_destroy, M2);

    create(M, 2, 0x20);
    RC(PERM, 1, lwmutex_unlock, M); RC(0, 1, lwmutex_lock, M); WORDS(M, 1, 0x22, 0);
    RC(DEADLK, 1, lwmutex_lock, M); RC(DEADLK, 1, lwmutex_trylock, M); WORDS(M, 1, 0x22, 0);
    RC(BUSY, 1, lwmutex_destroy, M); RC(0, 1, lwmutex_unlock, M); WORDS(M, 0xFFFFFFFF, 0x22, 0);
    RC(0, 1, lwmutex_trylock, M); RC(0, 1, lwmutex_unlock, M); RC(0, 1, lwmutex_destroy, M);
    RC(INVAL, 1, lwmutex_lock, M); RC(INVAL, 1, lwmutex_trylock, M); RC(PERM, 1, lwmutex_unlock, M); WORDS(M, 0xFFFFFFFE, 0x22, 0);

    create(M, 2, 0x10);
    for (uint32_t i = 0; i < 3; i++) { RC(0, 1, lwmutex_lock, M); WORDS(M, 1, 0x12, i); }
    RC(0, 1, lwmutex_trylock, M); WORDS(M, 1, 0x12, 3);
    for (uint32_t i = 3; i-- > 0;) { RC(0, 1, lwmutex_unlock, M); WORDS(M, 1, 0x12, i); }
    RC(0, 1, lwmutex_unlock, M); WORDS(M, 0xFFFFFFFF, 0x12, 0); RC(PERM, 1, lwmutex_unlock, M);

    /* held by another thread */
    create(M, 2, 0x20); RC(0, 2, lwmutex_lock, M);
    RC(BUSY, 1, lwmutex_trylock, M); RC(TIMEDOUT, 1, lwmutex_lock, M, 20000); RC(BUSY, 1, lwmutex_destroy, M); WORDS(M, 2, 0x22, 0);
    start(3, 1000, [] { RC(0, 3, lwmutex_lock, M); RC(0, 3, lwmutex_unlock, M); });
    RC(0, 2, lwmutex_unlock, M); join(); WORDS(M, 0xFFFFFFFF, 0x22, 0);

    /* an lwcond nobody waits on */
    RC(0, 1, lwcond_create, C, M);
    CHECK(vm_read32(C) == M && vm_read32(C + 4) - 1 < EE - 1 && vm_read32(C + 8) == EE, "the lwcond");
    RC(0, 1, lwcond_signal, C); RC(0, 1, lwcond_signal_all, C); RC(PERM, 1, lwcond_wait, C, 1000);
    RC(0, 1, lwmutex_lock, M); RC(0, 1, lwcond_signal, C); RC(0, 1, lwcond_signal_all, C);
    {
        const auto t0 = std::chrono::steady_clock::now();
        RC(TIMEDOUT, 1, lwcond_wait, C, 50000);   /* the signals before it are lost */
        CHECK(std::chrono::steady_clock::now() - t0 >= std::chrono::milliseconds(49), "too early");
    }
    WORDS(M, 1, 0x22, 0); RC(0, 1, lwmutex_unlock, M);
    alive[9] = 1; RC(PERM, 1, lwcond_signal_to, C, 9); alive[9] = 0; RC(SRCH, 1, lwcond_signal_to, C, 9);
    RC(SRCH, 1, lwcond_signal_to, C, 0); RC(SRCH, 1, lwcond_signal_to, C, 0xFFFFFFFF);

    /* one signal, one thread */
    RC(0, 1, lwcond_create, C2, M);
    for (int i = 2; i < 6; i++) waiter(i, 1000);
    RC(BUSY, 1, lwcond_destroy, C); CHECK(vm_read32(C + 4) != 0xFFFFFFFE, "destroyed"); RC(BUSY, 1, lwmutex_destroy, M);
    RC(PERM, 1, lwcond_signal_to, C2, 4); RC(0, 1, lwcond_signal, C2); RC(0, 1, lwcond_signal_all, C2); ORDER(0, 0, 0, 0);
    RC(0, 1, lwcond_signal_to, C, 4); ORDER(0, 0, 1, 0); RC(SRCH, 1, lwcond_signal_to, C, 4);
    RC(0, 1, lwcond_signal, C); ORDER(2, 0, 1, 0);
    RC(0, 1, lwmutex_lock, M); RC(0, 1, lwcond_signal, C); RC(0, 1, lwcond_signal, C); ORDER(2, 0, 1, 0);
    RC(0, 1, lwmutex_unlock, M); nap(60); CHECK(seq[3] && seq[5], "both signals count"); join();
    for (int i = 2; i < 6; i++) CHECK(rcs[i] == 0, "wait of %d: %X", i, (uint32_t)rcs[i]);

    /* one times out, the rest wake together */
    for (int i = 2; i < 6; i++) waiter(i, 1000, i == 5 ? 60000 : 0);
    nap(80); ORDER(0, 0, 0, 1); CHECK(rcs[5] == TIMEDOUT, "timed wait: %X", (uint32_t)rcs[5]);
    RC(0, 1, lwcond_signal_all, C); nap(60); CHECK(woke == 4, "%d woke", (int)woke); join();

    /* by priority, or first come first served */
    static const int p[] = {1200, 1100, 1300, 1100};
    for (int i = 2; i < 6; i++) waiter(i, p[i - 2]);
    RC(0, 1, lwcond_signal, C); ORDER(0, 1, 0, 0); RC(0, 1, lwcond_signal, C); ORDER(0, 1, 0, 2);
    RC(0, 1, lwcond_signal, C); ORDER(3, 1, 0, 2); RC(0, 1, lwcond_signal, C); ORDER(3, 1, 4, 2); join();
    create(M2, 1, 0x20); RC(0, 1, lwcond_create, C2, M2);
    for (int i = 2; i < 6; i++) waiter(i, p[i - 2], 0, C2);
    for (int i = 1; i <= 4; i++) { RC(0, 1, lwcond_signal, C2); ORDER(1, i > 1 ? 2 : 0, i > 2 ? 3 : 0, i > 3 ? 4 : 0); } join();
    RC(0, 1, lwcond_destroy, C2); RC(0, 1, lwmutex_destroy, M2);

    /* a recursive lwmutex goes and comes back whole */
    create(M2, 2, 0x10); RC(0, 1, lwcond_create, C2, M2);
    for (int i = 0; i < 3; i++) RC(0, 1, lwmutex_lock, M2);
    start(6, 1000, [] { RC(0, 6, lwmutex_lock, M2); seq[6] = 1; RC(0, 6, lwmutex_unlock, M2); });
    CHECK(seq[6] == 0, "held"); RC(TIMEDOUT, 1, lwcond_wait, C2, 60000); CHECK(seq[6] == 1, "not let go"); WORDS(M2, 1, 0x12, 2); join();
    for (int i = 0; i < 3; i++) RC(0, 1, lwmutex_unlock, M2);
    RC(PERM, 1, lwmutex_unlock, M2);
    RC(0, 1, lwmutex_destroy, M2);   /* the lwcond is still there */
    RC(PERM, 1, lwcond_wait, C2, 1000); RC(SRCH, 1, lwcond_signal, C2); RC(SRCH, 1, lwcond_signal_all, C2); RC(0, 1, lwcond_destroy, C2);
    RC(SRCH, 1, lwcond_create, C2, M2);

    /* destroyed */
    RC(0, 1, lwmutex_lock, M); RC(0, 1, lwcond_destroy, C); CHECK(vm_read32(C) == M && vm_read32(C + 4) == 0xFFFFFFFE, "the lwcond");
    RC(SRCH, 1, lwcond_wait, C, 1000); WORDS(M, 1, 0x22, 0); RC(0, 1, lwmutex_unlock, M);
    RC(PERM, 1, lwcond_wait, C, 1000); RC(SRCH, 1, lwcond_signal, C); RC(SRCH, 1, lwcond_signal_all, C); RC(SRCH, 1, lwcond_signal_to, C, 1); RC(SRCH, 1, lwcond_destroy, C);

    /* no signal is lost: two threads take 20,000 turns */
    create(M, 2, 0x20); RC(0, 1, lwcond_create, C, M);
    static int turn;
    for (int k = 0; k < 2; k++) start(2 + k, 1000, [k] {
        for (int i = 0; i < 10000; i++) {
            call(2 + k, sys_lwmutex_lock, M);
            while (turn != k) call(2 + k, sys_lwcond_wait, C);
            turn = !k; call(2 + k, sys_lwcond_signal, C); call(2 + k, sys_lwmutex_unlock, M);
        }
    });
    join();
    printf("%s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    return fails != 0;
}
'''


def main():
    cxx = shutil.which(os.environ.get("CXX", "c++")) or shutil.which("clang++") or shutil.which("g++")
    if not cxx:
        print("FAIL: no C++ compiler" if os.environ.get("CI") else "SKIP: no C++ compiler")
        return 1 if os.environ.get("CI") else 0
    src = (ROOT / "runtime/ppu/ppu_sysprx.cpp").read_text(encoding="utf-8")
    start = src.rindex("/*", 0, src.index(FIRST))
    code = HARNESS.replace("@SECTION@", src[start:src.index(AFTER, start)])
    with tempfile.TemporaryDirectory() as td:
        cpp, exe = Path(td) / "t.cpp", Path(td) / "t.exe"
        cpp.write_text(code, encoding="utf-8")
        cmd = [cxx, "-std=c++17", "-O1", "-w", "-I", str(ROOT / "include"), "-I", str(ROOT / "runtime"), "-o", str(exe), str(cpp)]
        if os.name == "nt":
            cmd += ["-lsynchronization"]
        else:   # the Win32 calls there, built as C
            shim = Path(td) / "shim.o"
            cc = shutil.which(os.environ.get("CC", "cc")) or shutil.which("clang") or shutil.which("gcc")
            subprocess.run([cc, "-std=gnu17", "-w", "-c", "-o", str(shim), str(ROOT / "runtime/platform/win32_compat.c")], check=True)
            cmd += [str(shim), "-pthread"]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            print("FAIL: the harness did not build\n" + r.stderr[-4000:])
            return 1
        try:
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=100)
        except subprocess.TimeoutExpired as e:
            print((e.stdout or b"").decode(errors="replace") + "FAIL: a thread never came back")
            return 1
        print(r.stdout, end="")
        return r.returncode


if __name__ == "__main__":
    sys.exit(main())
