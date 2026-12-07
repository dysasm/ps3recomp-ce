#!/usr/bin/env python3
"""The guest-address hash tables of the PPU runtime.

Builds the real guest function table (registry_set / ppu_lookup, from
runtime/ppu/ppu_loader.cpp) and the real lwmutex slot table (lwm_find /
lwm_slot, from runtime/ppu/ppu_sysprx.cpp), pulled verbatim out of the sources
with their hash helpers and sizes, into a host program. The table arrays count
how many slots each lookup reads. Checks, for addresses a table-size apart,
runs of consecutive aligned addresses and random aligned ones:
  - every address registered is found again, with what it was given, and an
    address never registered is not;
  - each lwmutex address keeps one slot, its own;
  - no lookup walks a long probe chain (aligned addresses that share their
    low bits must not pile up in one slot's chain).
"""
import os
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def extract(src, signature, required=True):
    m = re.search(re.escape(signature) + r'[^{;]*\{', src)
    if not m:
        assert not required, signature + ' not found'
        return ''
    i, depth = m.end(), 1
    while depth:
        depth += {'{': 1, '}': -1}.get(src[i], 0)
        i += 1
    return src[m.start():i]


def defines(src, names):
    out = []
    for n in names:
        m = re.search(r'^#define %s\b.*$' % n, src, re.M)
        if m:
            out.append(m.group(0))
    return '\n'.join(out)


HARNESS = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <vector>
struct ppu_context;
typedef void (*ppu_fn)(ppu_context*);
static unsigned long long s_reads;
template <typename T, size_t N> struct Counted {
    T v[N];
    T& operator[](size_t i) { s_reads++; return v[i]; }
};

/* ---- ppu_loader.cpp */
%s
static Counted<uint32_t, PPU_HASH_SIZE> g_addr;
static ppu_fn g_fn[PPU_HASH_SIZE];
static uint32_t g_fn_count = 0;
%s
%s
%s

/* ---- ppu_sysprx.cpp */
#define _InterlockedExchange(p, v) __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)
#define YieldProcessor() ((void)0)
%s
%s
struct LwmSlot { volatile long addr; volatile long state; };
static Counted<LwmSlot, LWM_HASH> g_lwm;
static volatile long g_lwm_tab_lock = 0;
%s
%s

static int fails;
static void check(bool ok, const char* what, uint32_t a)
{
    if (!ok && fails++ < 20) printf("FAIL: %%s (0x%%08X)\n", what, a);
}
static uint32_t s_rng = 2463534242u;
static uint32_t rnd() { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5; return s_rng; }

static void add_unique(std::vector<uint32_t>& v, std::set<uint32_t>& seen, uint32_t a)
{
    if (a && seen.insert(a).second) v.push_back(a);
}

int main()
{
    /* The function table: a table-size apart, consecutive instructions, random. */
    std::vector<uint32_t> fa; std::set<uint32_t> fseen;
    for (uint32_t k = 0; k < 4096; k++) add_unique(fa, fseen, 0x00010000u + k * (uint32_t)PPU_HASH_SIZE);
    for (uint32_t k = 0; k < 50000; k++) add_unique(fa, fseen, 0x00100000u + k * 4u);
    for (uint32_t k = 0; k < 20000; k++) add_unique(fa, fseen, (rnd() & 0x3FFFFFFCu) | 0x10000u);
    for (size_t i = 0; i < fa.size(); i++) check(registry_set(fa[i], (ppu_fn)(uintptr_t)(i + 1)) == 1, "registered", fa[i]);
    unsigned long long worst = 0, total = 0;
    for (size_t i = 0; i < fa.size(); i++) {
        s_reads = 0;
        check(ppu_lookup(fa[i]) == (ppu_fn)(uintptr_t)(i + 1), "a registered function is found", fa[i]);
        total += s_reads; if (s_reads > worst) worst = s_reads;
    }
    for (int k = 0; k < 2000; k++) {
        const uint32_t a = (rnd() & 0x3FFFFFFCu) | 0x40000000u;   /* nothing above 1 GB was registered */
        check(ppu_lookup(a) == nullptr, "an address never registered is not found", a);
    }
    printf("function table: %%zu addresses, longest lookup %%llu slots, mean %%.2f\n",
           fa.size(), worst, (double)total / (double)fa.size());
    check(worst <= 100, "a function lookup walked a long probe chain", (uint32_t)worst);

    /* The lwmutex table: 64 KB apart, consecutive 32-byte structs, random 8-aligned. */
    std::vector<uint32_t> la; std::set<uint32_t> lseen;
    for (uint32_t k = 1; k <= 2048; k++) add_unique(la, lseen, k * 0x10000u + 0x40u);
    for (uint32_t k = 0; k < 4000; k++) add_unique(la, lseen, 0x00800000u + k * 32u);
    for (uint32_t k = 0; k < 4000; k++) add_unique(la, lseen, (rnd() & 0xFFFFFFF8u) | 8u);
    std::vector<LwmSlot*> slot(la.size());
    std::set<LwmSlot*> distinct;
    worst = total = 0;
    for (size_t i = 0; i < la.size(); i++) {
        slot[i] = lwm_slot(la[i]);
        check(slot[i] != nullptr, "an lwmutex gets a slot", la[i]);
        distinct.insert(slot[i]);
    }
    check(distinct.size() == la.size(), "each lwmutex has a slot of its own", (uint32_t)distinct.size());
    for (size_t i = 0; i < la.size(); i++) {
        s_reads = 0;
        check(lwm_slot(la[i]) == slot[i], "an lwmutex keeps its slot", la[i]);
        total += s_reads; if (s_reads > worst) worst = s_reads;
        check(lwm_find(la[i]) == slot[i], "lwm_find finds it", la[i]);
    }
    check(lwm_find(0x00000124u) == nullptr, "an lwmutex never seen is not found", 0x124u);
    printf("lwmutex table: %%zu addresses, longest lookup %%llu slots, mean %%.2f\n",
           la.size(), worst, (double)total / (double)la.size());
    check(worst <= 100, "an lwmutex lookup walked a long probe chain", (uint32_t)worst);
    printf(fails ? "FAILED: %%d\n" : "ok\n", fails);
    return fails != 0;
}
'''


def main():
    cxx = os.environ.get('CXX') or shutil.which('clang++') or shutil.which('g++') or shutil.which('c++')
    if not cxx:
        print('SKIP: no C++ compiler')
        return
    ld = (ROOT / 'runtime/ppu/ppu_loader.cpp').read_text(encoding='utf-8')
    sp = (ROOT / 'runtime/ppu/ppu_sysprx.cpp').read_text(encoding='utf-8')
    code = HARNESS % (
        defines(ld, ['PPU_HASH_BITS', 'PPU_HASH_SIZE', 'PPU_HASH_MASK']),
        extract(ld, 'static inline uint32_t ppu_hash_home(', required=False),
        extract(ld, 'static int registry_set(uint32_t a, ppu_fn fn)'),
        extract(ld, 'static ppu_fn ppu_lookup(uint32_t a)'),
        defines(sp, ['LWM_HASH_BITS', 'LWM_HASH']),
        extract(sp, 'static inline uint32_t lwm_hash_home(', required=False),
        extract(sp, 'static struct LwmSlot* lwm_find(uint32_t addr)'),
        extract(sp, 'static struct LwmSlot* lwm_slot(uint32_t addr)'),
    )
    with tempfile.TemporaryDirectory() as tmp:
        c = Path(tmp) / 't.cpp'
        exe = Path(tmp) / ('t.exe' if os.name == 'nt' else 't')
        c.write_text(code)
        r = subprocess.run([cxx, '-std=c++17', '-O2', '-w', str(c), '-o', str(exe)], capture_output=True, text=True)
        if r.returncode:
            print(r.stderr[-3000:])
            raise SystemExit('FAIL: harness did not compile')
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300)
        print(r.stdout, end='')
        if r.returncode:
            raise SystemExit('FAIL: guest-address hash tables')
    print('PASS: every address found, one slot each, short probe chains')


if __name__ == '__main__':
    main()
