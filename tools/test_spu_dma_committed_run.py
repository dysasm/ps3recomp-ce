#!/usr/bin/env python3
"""The SPU DMA guard's committed-page cache (runtime/spu/spu_dma.h).

Builds the real mfc_ea_range_committed (and mfc_mark_committed_run, when the
header has it), pulled verbatim out of spu_dma.h, over a fake guest address
space: committed runs, a run split by protection, a NOACCESS and a GUARD
region, a committed run whose last 64 KB page is only partly committed, and
reserved memory that commits on demand. VirtualQuery answers as Win32 does:
the page holding the address, and the run of pages from there that share its
state and protection. Checks:
  - every range gets the answer the address space says (accessible: yes;
    NOACCESS, GUARD, size 0, past 4 GB: no; reserved: committed on demand);
  - no page of a NOACCESS or GUARD region is ever marked committed;
  - after one transfer at the start of a committed run, transfers to every
    other whole page of that run ask VirtualQuery nothing more.
"""
import os
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def extract(src, signature):
    m = re.search(re.escape(signature) + r'[^{]*\{', src)
    if not m:
        return None
    i, depth = m.end(), 1
    while depth:
        depth += {'{': 1, '}': -1}.get(src[i], 0)
        i += 1
    return src[m.start():i]


HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { void* BaseAddress; void* AllocationBase; uint32_t AllocationProtect; size_t RegionSize;
                 uint32_t State; uint32_t Protect; uint32_t Type; } MEMORY_BASIC_INFORMATION;
#define MEM_COMMIT    0x1000u
#define MEM_RESERVE   0x2000u
#define PAGE_NOACCESS 0x01u
#define PAGE_READONLY 0x02u
#define PAGE_READWRITE 0x04u
#define PAGE_GUARD    0x100u
#define SPU_THREAD_EA_BASE   0xF0000000u
#define SPU_THREAD_EA_STRIDE 0x00100000u
#define SPU_THREAD_LS_MAX    6u

uint8_t* vm_base;
uint8_t g_vm_page_bitmap[65536 / 8];

/* The fake address space, in guest offsets: regions with a state and a
 * protection; everything else reserved. Sorted, not overlapping. */
typedef struct { uint64_t lo, hi; uint32_t state, prot; } region;
static region s_map[64];
static int s_n;
static unsigned s_queries;
static void add(uint64_t lo, uint64_t hi, uint32_t state, uint32_t prot)
{
    s_map[s_n].lo = lo; s_map[s_n].hi = hi; s_map[s_n].state = state; s_map[s_n].prot = prot; s_n++;
}
static const region* find(uint64_t off)
{
    for (int i = 0; i < s_n; i++) if (off >= s_map[i].lo && off < s_map[i].hi) return &s_map[i];
    return NULL;
}
static size_t VirtualQuery(const void* p, MEMORY_BASIC_INFORMATION* mbi, size_t len)
{
    (void)len;
    s_queries++;
    const uint64_t off = (uint64_t)((const uint8_t*)p - vm_base) & ~0xFFFull;
    memset(mbi, 0, sizeof *mbi);
    const region* r = find(off);
    uint64_t hi;
    if (r) { mbi->State = r->state; mbi->Protect = r->prot; hi = r->hi; }
    else {   /* reserved up to the next region */
        mbi->State = MEM_RESERVE; mbi->Protect = 0; hi = 0x100000000ull;
        for (int i = 0; i < s_n; i++) if (s_map[i].lo > off && s_map[i].lo < hi) hi = s_map[i].lo;
    }
    mbi->BaseAddress = vm_base + off;
    mbi->RegionSize = (size_t)(hi - off);
    return sizeof *mbi;
}
static int vm_commit_reserved(void* p, uint64_t n)
{
    const uint64_t off = (uint64_t)((uint8_t*)p - vm_base);
    add(off, off + n, MEM_COMMIT, PAGE_READWRITE);
    return 1;
}
static inline int vm_guard_range_has(uint32_t first, uint32_t last)
{
    (void)first; (void)last;
    return 0;
}

%s
%s
%s

static int fails;
static void check(int ok, const char* what, uint64_t ea, uint32_t size)
{
    if (!ok && fails++ < 20) printf("FAIL: %%s (ea 0x%%llX size 0x%%X)\n", what, (unsigned long long)ea, size);
}
static int marked(uint32_t page) { return (g_vm_page_bitmap[page >> 3] >> (page & 7)) & 1; }

int main(void)
{
    vm_base = (uint8_t*)(uintptr_t)0x100000000000ull;   /* never dereferenced */
    add(0x00010000ull, 0x00FF8000ull, MEM_COMMIT, PAGE_READWRITE);   /* last page only half committed */
    add(0x10000000ull, 0x10100000ull, MEM_COMMIT, PAGE_READWRITE);   /* split by protection: */
    add(0x10100000ull, 0x10200000ull, MEM_COMMIT, PAGE_READONLY);    /* a watched part */
    add(0x20000000ull, 0x20040000ull, MEM_COMMIT, PAGE_NOACCESS);
    add(0x20100000ull, 0x20110000ull, MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD);
    add(0xC0000000ull, 0xD0000000ull, MEM_COMMIT, PAGE_READWRITE);   /* local memory */
    add(0xD0000000ull, 0xE0000000ull, MEM_COMMIT, PAGE_READWRITE);   /* untouched until the sweep */

    static const struct { uint64_t ea; uint32_t size; int want; } q[] = {
        { 0x00010000, 0x80, 1 }, { 0x00FF7F80, 0x80, 1 },
        { 0x0001FFF0, 0x20, 1 },                       /* across two committed pages */
        { 0x0FFF0000, 0x10, 1 },                       /* reserved: commits on demand */
        { 0x10000000, 0x4000, 1 }, { 0x100FFFF0, 0x20, 1 }, { 0x101F0000, 0x4000, 1 },
        { 0x20000000, 0x10, 0 }, { 0x2003FFF0, 0x10, 0 }, { 0x2001FFF0, 0x20, 0 },
        { 0x20100000, 0x10, 0 }, { 0x2010FFF0, 0x10, 0 },
        { 0x1FFFFFF0, 0x20, 0 },                       /* reserved, then into NOACCESS */
        { 0xC0000000, 0x4000, 1 }, { 0xCFFFFFF0, 0x10, 1 },
        { 0x00010000, 0, 0 },                          /* size 0 */
        { 0xF0007400, 0x10, 0 },                       /* SPU thread LS alias window */
        { 0xFFFFFFF0, 0x20, 0 },                       /* past 4 GB */
        { 0x00020000, 0x80, 1 }, { 0x20000000, 0x10, 0 },   /* asked again */
    };
    for (unsigned i = 0; i < sizeof q / sizeof q[0]; i++)
        check(mfc_ea_range_committed(q[i].ea, q[i].size) == q[i].want, "answer", q[i].ea, q[i].size);
    for (uint32_t p = 0x2000; p < 0x2004; p++) check(!marked(p), "a NOACCESS page is marked committed", (uint64_t)p << 16, 0);
    check(!marked(0x2010), "a GUARD page is marked committed", 0x20100000, 0);
    printf("answers: %%d wrong of %%u\n", fails, (unsigned)(sizeof q / sizeof q[0]));

    /* One transfer at the start of a committed run nothing has touched, then
     * one to every other whole page of it: the first VirtualQuery answers
     * for all of them. */
    const unsigned before = s_queries;
    check(mfc_ea_range_committed(0xD0000000u, 0x80), "the swept run", 0xD0000000u, 0x80);
    const unsigned first = s_queries - before;
    for (uint64_t ea = 0xD0010000u; ea < 0xE0000000u; ea += 0x10000)
        check(mfc_ea_range_committed(ea, 0x80), "the swept run", ea, 0x80);
    const unsigned rest = s_queries - before - first;
    printf("a sweep of 4096 pages of a committed run: %%u VirtualQuery call(s) for the first, %%u for the other 4095\n",
           first, rest);
    check(first == 1 && rest == 0, "later pages of a committed run asked VirtualQuery again", 0xD0010000u, rest);
    printf(fails ? "FAILED: %%d\n" : "ok\n", fails);
    return fails != 0;
}
'''


def main():
    cc = os.environ.get('CC') or shutil.which('clang') or shutil.which('gcc') or shutil.which('cc')
    if not cc:
        print('SKIP: no C compiler')
        return
    src = (ROOT / 'runtime/spu/spu_dma.h').read_text(encoding='utf-8')
    alias = extract(src, 'static inline int mfc_ea_is_thread_ls(') or ''
    run = extract(src, 'static inline void mfc_mark_committed_run(') or ''
    guard = extract(src, 'static inline int mfc_ea_range_committed(')
    assert guard, 'mfc_ea_range_committed not found in spu_dma.h'
    with tempfile.TemporaryDirectory() as tmp:
        c = Path(tmp) / 't.c'
        exe = Path(tmp) / ('t.exe' if os.name == 'nt' else 't')
        c.write_text(HARNESS % (alias, run, guard))
        r = subprocess.run([cc, '-std=gnu11', '-O1', '-w', str(c), '-o', str(exe)], capture_output=True, text=True)
        if r.returncode:
            print(r.stderr[-2000:])
            raise SystemExit('FAIL: harness did not compile')
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        print(r.stdout, end='')
        if r.returncode:
            raise SystemExit('FAIL: SPU DMA committed-page cache')
    print('PASS: SPU DMA guard answers, and one VirtualQuery marks a committed run')


if __name__ == '__main__':
    main()
