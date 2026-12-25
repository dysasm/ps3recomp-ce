/* Verify vm_watch_unarm (runtime/platform/vm_watch.c) restores write access,
 * clears watch/quarantine state and bumps page generation counters so freed
 * memory blocks do not stay armed forever. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "ps3emu/vm_watch.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

int main(void)
{
    const size_t total = 256u * 1024u;
#ifdef _WIN32
    uint8_t* mem = (uint8_t*)VirtualAlloc(NULL, total, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    assert(mem != NULL);
#else
    uint8_t* mem = (uint8_t*)mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(mem != MAP_FAILED);
#endif
    memset(mem, 0x11, total);

    vm_watch_init(mem, total);
    assert(vm_watch_available());
    const uint32_t ps = vm_watch_page_size();
    assert(ps >= 4096u);

    const uint32_t ea = ps * 2u;
    const uint32_t len = ps * 3u;
    uint32_t unwatched = 99;
    const uint64_t stamp0 = vm_watch_arm(ea, len, &unwatched);
    assert(unwatched == 0);

    /* Unarming restores write access, clears protection and bumps the stamp. */
    vm_watch_unarm(ea, len);

    /* Writing directly to the unarmed pages must succeed without faulting. */
    mem[ea] = 0x42;
    mem[ea + ps] = 0x43;
    mem[ea + ps * 2u] = 0x44;
    assert(mem[ea] == 0x42 && mem[ea + ps] == 0x43 && mem[ea + ps * 2u] == 0x44);

    /* Re-arming must succeed immediately (quarantine cleared) and yield a newer stamp. */
    unwatched = 99;
    const uint64_t stamp1 = vm_watch_arm(ea, len, &unwatched);
    assert(unwatched == 0);
    assert(stamp1 != stamp0);

    /* Clean up protection before freeing. */
    vm_watch_unarm(ea, len);
#ifdef _WIN32
    VirtualFree(mem, 0, MEM_RELEASE);
#else
    munmap(mem, total);
#endif
    printf("test_vm_watch_unarm: PASS\n");
    return 0;
}
