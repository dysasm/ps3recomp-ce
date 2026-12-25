/* sys_memory_allocate with a size that carries the bump pointer past 4 GB: refused as any size with no room is, and
 * the next allocation is the one that would have come without it. The room check added in 32 bits, so 3 GB from
 * 0x40000000 summed to 0, passed, and left the bump pointer at 0 -- the start of the window again, over live
 * allocations. A size neither window holds also gave up the rest of the first window. Manufactured. */
#include "../runtime/syscalls/sys_memory.h"
#include <stdio.h>
#include <string.h>
uint8_t* vm_base;
uint32_t ppu_vm_size;
uint32_t ppu_hle_inject_base = 0x20000000u;
void vm_watch_unarm(uint32_t ea, uint32_t len) { (void)ea; (void)len; }
extern uint32_t g_sys_mem_bump_ptr;
static lv2_syscall_table table;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#define OUT 0x10000u
static uint32_t rd(uint32_t a) { uint8_t* p = vm_base + a; return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static int64_t alloc(uint64_t size)
{
    ppu_context c;
    memset(&c, 0, sizeof c);
    c.gpr[3] = size; c.gpr[4] = 0x400; c.gpr[5] = OUT;
    return sys_memory_allocate(&c);
}
int main(void)
{
    const int64_t nomem = (int64_t)(int32_t)CELL_ENOMEM;
    CHECK(vm_init() == CELL_OK);
    CHECK(vm_commit(OUT, 0x10000u) == CELL_OK);
    sys_memory_init(&table);
    CHECK(alloc(0x100000u) == CELL_OK);
    CHECK(rd(OUT) == 0x40000000u);
    CHECK(alloc(0xBFF00000u) == nomem);          /* 0x40100000 + size = 4 GB exactly */
    CHECK(alloc(0xFFF00000u) == nomem);          /* and past it */
    CHECK(alloc(0x20000000u) == nomem);          /* no wrap, but more than either window */
    CHECK(g_sys_mem_bump_ptr == 0x40100000u);
    CHECK(alloc(0x100000u) == CELL_OK);
    CHECK(rd(OUT) == 0x40100000u);
    puts("sys_memory sizes past 4 GB: PASS");
    return 0;
}
