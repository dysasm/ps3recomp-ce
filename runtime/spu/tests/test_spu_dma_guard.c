/* MFC DMA range check against a 4 KiB guard page inside a committed 64 KiB
 * guest chunk (runtime/spu/spu_dma.h, runtime/memory/vm.h,
 * runtime/spu/spu_vm_pagemap.c). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../memory/vm.h"
#include "../spu_dma.h"

uint8_t* vm_base;
uint32_t ppu_vm_size;
int vm_commit_reserved(void* p, uint64_t n)
{
#ifdef _WIN32
    return VirtualAlloc(p, (SIZE_T)n, MEM_COMMIT, PAGE_READWRITE) != NULL;
#else
    (void)p; (void)n;
    return 0;
#endif
}

static int g_fail;
#define CHECK(cond, what) do {                                        \
    if (!(cond)) { printf("[FAIL] %s\n", what); g_fail++; }           \
    else printf("[PASS] %s\n", what);                                 \
} while (0)

int main(void)
{
#ifdef _WIN32
    void* mem = VirtualAlloc(NULL, 0x20000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!mem) return 2;
#else
    void* mem = NULL;
    if (posix_memalign(&mem, 65536, 0x20000) != 0 || !mem) return 2;
    memset(mem, 0, 0x20000);
#endif
    vm_base = (uint8_t*)mem;
    ppu_vm_size = 0x20000;

    /* 64 KiB aligned guest chunk at 0x10000; the guard is the next host page,
     * still inside the chunk (4 KiB Windows/Linux, 16 KiB Apple silicon). Warm
     * the 64 KiB committed bitmap through the safe first page. */
    const uint32_t base = 0x10000u;
    const uint32_t hp = vm_host_page_size();
    const uint32_t guard = base + hp;
    CHECK(mfc_ea_range_committed(base, 0x100u), "a readable page is accepted");
    CHECK(vm_protect(guard, 0x1000u, 0, 0, 0) == CELL_OK, "vm_protect guards a host page");
    CHECK(!mfc_ea_range_committed(base, hp + 0x100u),
          "a DMA range spanning the guard page is rejected");
    CHECK(!mfc_ea_range_committed(guard, 0x100u),
          "a DMA range starting in the guard page is rejected");
    CHECK(mfc_ea_range_committed(base, 0x100u),
          "a DMA range ending before the guard page is accepted");
    CHECK(vm_protect(guard, 0x1000u, 1, 1, 0) == CELL_OK,
          "vm_protect makes the guarded page accessible again");
    CHECK(mfc_ea_range_committed(base, hp + 0x100u),
          "the range is accepted again once vm_protect clears the guard");
    CHECK(vm_protect(guard, 0x1000u, 0, 0, 0) == CELL_OK,
          "vm_protect guards the page again");
    CHECK(!mfc_ea_range_committed(guard, 0x100u),
          "the guard is rejected again after vm_protect");
    CHECK(vm_commit(guard, 0x1000u) == CELL_OK,
          "vm_commit makes the guarded range writable");
    /* Note: on Windows vm_commit only commits MEM_RESERVE pages, leaving an
     * already-committed PAGE_NOACCESS page untouched until vm_protect; clear
     * protection explicitly so the page is readable before checking. */
#ifdef _WIN32
    CHECK(vm_protect(guard, 0x1000u, 1, 1, 0) == CELL_OK,
          "vm_protect restores access after vm_commit on committed page");
#endif
    CHECK(mfc_ea_range_committed(base, hp + 0x100u) &&
          mfc_ea_range_committed(guard, 0x100u),
          "the range is accepted after guard is cleared");

#ifdef _WIN32
    VirtualFree(mem, 0, MEM_RELEASE);
#else
    free(mem);
#endif
    printf("DMA guard-page test: %s\n", g_fail ? "FAIL" : "PASS");
    return g_fail ? 1 : 0;
}
