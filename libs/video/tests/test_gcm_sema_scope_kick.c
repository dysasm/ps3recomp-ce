/* The NV406E acquire switches beside GCM_SEMA_ACQUIRE on the real FIFO walker
 * (docs/GCM_SEMAPHORE_ACQUIRE.md):
 *
 *   scope  GCM_SEMA_ACQUIRE_LABELS holds the walker only on the listed labels;
 *          an acquire on any other label passes at once.
 *   kick   GCM_SEMA_KICK: an SPU transfer that writes the wanted value to the
 *          held label wakes the walker (once); one elsewhere, or of another
 *          value, does not; the idle wait is short while held; the walker
 *          kicks itself when the write lands as it arms.
 *   off    GCM_SEMA_KICK unset: nothing is armed and transfers kick nothing.
 *   stats  GCM_SEMA_STATS counts every acquire once, by how it ended, per
 *          label (the driver reads the [SEMA stats] line).
 *
 * The switches are read once a process, so each case is its own run.
 * Synthetic command words and a controlled clock; no GPU or guest content.
 * python3 tools/test_gcm_sema_scope_kick.py */
#ifdef NDEBUG
#undef NDEBUG
#endif
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include "../platform/win32_compat.h"
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static unsigned long long test_now_ms = 1000;
#ifdef _WIN32
static ULONGLONG test_get_tick_count64(void) { return (ULONGLONG)test_now_ms; }
#else
static int test_clock_gettime(clockid_t clock, struct timespec* ts)
{
    if (clock != CLOCK_MONOTONIC) return clock_gettime(clock, ts);
    ts->tv_sec = (time_t)(test_now_ms / 1000);
    ts->tv_nsec = (long)(test_now_ms % 1000) * 1000000L;
    return 0;
}
#endif
static BOOL test_qpf(LARGE_INTEGER* f) { f->QuadPart = 1000000; return TRUE; }
static BOOL test_qpc(LARGE_INTEGER* n) { n->QuadPart = (LONGLONG)(test_now_ms * 1000ull); return TRUE; }
#ifdef _WIN32
#define GetTickCount64()          test_get_tick_count64()
#else
#define clock_gettime             test_clock_gettime
#endif
#define QueryPerformanceFrequency test_qpf
#define QueryPerformanceCounter   test_qpc
#include "../cellGcmSys.c"
#ifdef _WIN32
#undef GetTickCount64
#else
#undef clock_gettime
#endif
#undef QueryPerformanceFrequency
#undef QueryPerformanceCounter
void ps3_clock_frame_mark(void) {}
#include "gcm_fork_standins.h"
#include "../rsx_tiling.c"

int spu_taskset_round_busy(uint32_t* ts, uint32_t* tid) { (void)ts; (void)tid; return 0; }
uint8_t* vm_base;
uint32_t ppu_vm_size;
int g_resv_store_active;
uint32_t g_ww_lo, g_ww_hi;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
void spu_coh_notify_write(uint32_t a) { (void)a; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
ps3_guest_caller_fn g_ps3_guest_caller;
PPU_THREAD_LOCAL ppu_context* g_active_ctx;
u32 g_rsx_last_reference;
void (*g_spu_put_hook)(uint32_t ea, uint32_t size);
void ppu_dump_bctrl_ring(uint32_t n, const char* why) { (void)n; (void)why; }
void ppu_dump_guest_stack(ppu_context* c, const char* why) { (void)c; (void)why; }
void rsx_state_init(rsx_state* state) { (void)state; }
int  rsx_process_vp_run(rsx_state* state, u32 method, const u8* src, u32 count)
{ (void)state; (void)method; (void)src; (void)count; return 0; }
rsx_backend* rsx_get_backend(void) { return NULL; }
int  rsx_process_method(rsx_state* state, u32 method, u32 data) { (void)state; (void)method; (void)data; return 0; }
int  rsx_draw_engine_enabled(void) { return 0; }
void rsx_draw_engine_method(u32 method, u32 arg) { (void)method; (void)arg; }
void rsx_draw_engine_note_flip(u32 buffer_id) { (void)buffer_id; }
void rsx_draw_engine_guest_read(u32 l, u32 o, u32 p, u32 w, u32 h) { (void)l; (void)o; (void)p; (void)w; (void)h; }
void rsx_draw_engine_guest_wrote(u32 l, u32 o, u32 p, u32 w, u32 h) { (void)l; (void)o; (void)p; (void)w; (void)h; }
int  rsx_live_draw_enabled(void) { return 0; }
void rsx_live_draw_method(u32 method, u32 arg) { (void)method; (void)arg; }
int  rsx_live_draw_blit(u32 a, u32 b, u32 c, u32 d, u32 e, u32 f, u32 w, u32 h)
{ (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)w; (void)h; return 0; }
void rsx_live_draw_note_resolve(u32 a, u32 b, u32 c, u32 d) { (void)a; (void)b; (void)c; (void)d; }
int  rsx_live_draw_resolve_blit(u32 a, u32 b, u32 c, u32 d, u32 e, u32 f, u32 g, u32 h,
                                u32 i, u32 j, u32 k, u32 l)
{ (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h; (void)i; (void)j; (void)k; (void)l; return 0; }
void rsx_raise_user_cmd(uint32_t arg) { (void)arg; }
uint64_t ps3_system_time_us(void) { return test_now_ms * 1000ull; }
void rsx_draw_engine_set_display_buffer(u32 id, u32 loc, u32 off, u32 pitch, u32 w, u32 h)
{ (void)id; (void)loc; (void)off; (void)pitch; (void)w; (void)h; }
ps3_env_slot g_ps3_env_cache[PS3_ENV_CACHE_SLOTS];
const char* ps3_env_fill(const char* name, unsigned first_slot) { (void)first_slot; return (getenv)(name); }

static void raw32(u32 ea, u32 v) { vm_write32(ea, v); }
static u32 label_ea(u32 off) { return GCM_LABEL_GUEST_BASE + (off & 0xFFFFu); }
static void put_words(u32 io, const u32* w, u32 n)
{
    for (u32 i = 0; i < n; i++) {
        const u32 ea = gcm_io2ea(io + i * 4u);
        assert(ea != 0);
        raw32(ea, w[i]);
    }
}
static void reset(void)
{
    s_fifo_getoff = 0;
    s_sema_offset = 0;
    s_sema_wait.active = 0;
    s_sema_blocked_pass = 0;
    raw32(GCM_CONTROL_GUEST_ADDR, 0);
    raw32(GCM_CONTROL_GUEST_ADDR + 4, 0);
}
static void advance(u32 put)
{
    raw32(GCM_CONTROL_GUEST_ADDR, put);
    cellGcm_rsx_process_fifo();
}
static void expect_get(u32 get, const char* what)
{
    if (s_fifo_getoff != get)
        fprintf(stderr, "FAIL %s: GET=0x%X, expected 0x%X\n", what, s_fifo_getoff, get);
    assert(s_fifo_getoff == get);
}
/* One acquire of `value` on label `off` at IO 0, with the label at `now`. */
static void start_acquire(u32 off, u32 value, u32 now)
{
    reset();
    cellGcm_syscall_set_fifo(0, 0);
    const u32 words[] = { 0x40064u, off, 0x40068u, value };
    put_words(0, words, 4);
    raw32(label_ea(off), now);
    advance(16);
}
/* Real elapsed time of one idle wait, in ms. */
static double timed_wait(unsigned ms)
{
    struct timespec a, b;
    timespec_get(&a, TIME_UTC);
    cellGcm_fifo_kick_wait(ms);
    timespec_get(&b, TIME_UTC);
    return (double)(b.tv_sec - a.tv_sec) * 1e3 + (double)(b.tv_nsec - a.tv_nsec) / 1e6;
}

static void case_scope(void)
{
    /* A label outside the list: passes at once, label untouched. */
    start_acquire(0x940, 5, 0);
    expect_get(16, "scope: an unlisted label passes at once");
    /* Listed labels hold until the value lands. */
    start_acquire(0x930, 5, 0);
    expect_get(8, "scope: a listed label holds");
    test_now_ms += 10; advance(16); expect_get(8, "scope: still held before the write");
    raw32(label_ea(0x930), 5);
    advance(16); expect_get(16, "scope: the write releases it");
    start_acquire(0x9A0, 7, 0);
    expect_get(8, "scope: the second listed label holds");
    raw32(label_ea(0x9A0), 7);
    advance(16); expect_get(16, "scope: and is released");
    /* The bound still applies to a listed label. */
    start_acquire(0x930, 9, 0);
    expect_get(8, "scope: held again");
    test_now_ms += 150; advance(16); expect_get(16, "scope: the bound passes a held label");
    puts("PASS scope: unlisted labels pass, listed labels hold until written or bounded");
}

static void case_kick(void)
{
    /* Ensure the kick event exists so gcm_walker_wake signals it. */
    assert(cellGcm_fifo_kick_event() != NULL);
    const unsigned long long k0 = atomic_load(&s_sema_kicks);
    start_acquire(0x930, 5, 0);
    expect_get(8, "kick: held");
    assert(s_sema_kick == 1);
    assert(atomic_load(&s_sema_kick_ea) == label_ea(0x930));
    /* While held the idle wait is short even with no kick. */
    cellGcm_fifo_kick_wait(0);
    const double short_ms = timed_wait(400);
    printf("  held idle wait: %.1f ms of a 400 ms timeout\n", short_ms);
    assert(short_ms < 200.0);
    /* A transfer next to the label, ending right before it, or starting
     * right after it, takes nothing. */
    gcm_note_spu_put(label_ea(0x940), 16);
    gcm_note_spu_put(label_ea(0x930) - 16, 16);
    gcm_note_spu_put(label_ea(0x930) + 4, 12);
    assert(atomic_load(&s_sema_kicks) == k0 && atomic_load(&s_sema_kick_ea) == label_ea(0x930));
    /* A write of another value to the label leaves it armed. */
    raw32(label_ea(0x930), 4);
    gcm_note_spu_put(label_ea(0x930), 4);
    assert(atomic_load(&s_sema_kicks) == k0 && atomic_load(&s_sema_kick_ea) == label_ea(0x930));
    /* The wanted value, in a larger transfer that covers the label: one kick,
     * and the walker's event is set, so its next wait returns at once. */
    raw32(label_ea(0x930), 5);
    gcm_note_spu_put(label_ea(0x930) - 8, 32);
    assert(atomic_load(&s_sema_kicks) == k0 + 1 && atomic_load(&s_sema_kick_ea) == 0u);
    gcm_note_spu_put(label_ea(0x930), 4);
    assert(atomic_load(&s_sema_kicks) == k0 + 1);
    const double kicked_ms = timed_wait(2000);
    printf("  kicked idle wait: %.1f ms of a 2000 ms timeout\n", kicked_ms);
    assert(kicked_ms < 1000.0);
    advance(16); expect_get(16, "kick: the woken pass consumes the acquire");
    assert(atomic_load(&s_sema_kick_ea) == 0u);
    /* Not held: the idle wait keeps its full timeout. */
    cellGcm_fifo_kick_wait(0);
    const double idle_ms = timed_wait(40);
    printf("  unheld idle wait: %.1f ms of a 40 ms timeout\n", idle_ms);
    assert(idle_ms >= 25.0);
    /* The write lands between the walker's read and its arming: it kicks itself. */
    const unsigned long long s0 = atomic_load(&s_sema_self_kicks);
    start_acquire(0x930, 6, 0);
    expect_get(8, "kick: held for 6");
    raw32(label_ea(0x930), 6);
    gcm_sema_kick_arm(label_ea(0x930), 6);
    assert(atomic_load(&s_sema_self_kicks) == s0 + 1 && atomic_load(&s_sema_kick_ea) == 0u);
    advance(16); expect_get(16, "kick: consumed after the self-kick");
    /* Each pass re-arms what it stops on and nothing else. */
    start_acquire(0x930, 7, 0);
    assert(atomic_load(&s_sema_kick_ea) == label_ea(0x930));
    advance(16); expect_get(8, "kick: still held");
    assert(atomic_load(&s_sema_kick_ea) == label_ea(0x930));
    raw32(label_ea(0x930), 7);
    advance(16); expect_get(16, "kick: consumed without a kick");
    assert(atomic_load(&s_sema_kick_ea) == 0u);
    printf("PASS kick: only the wanted value on the held label kicks, once; short wait while held "
           "(kicks=%llu self=%llu)\n", atomic_load(&s_sema_kicks), atomic_load(&s_sema_self_kicks));
}

static void case_off(void)
{
    start_acquire(0x930, 5, 0);
    expect_get(8, "off: held");
    assert(s_sema_kick == 0 && atomic_load(&s_sema_kick_ea) == 0u);
    raw32(label_ea(0x930), 5);
    gcm_note_spu_put(label_ea(0x930), 4);
    assert(atomic_load(&s_sema_kicks) == 0 && atomic_load(&s_sema_self_kicks) == 0);
    advance(16); expect_get(16, "off: consumed on the next pass");
    puts("PASS off: GCM_SEMA_KICK unset arms nothing and kicks nothing");
}

static void case_kick_without_acquire(void)
{
    start_acquire(0x930, 5, 0);
    expect_get(16, "kick without acquire: passes at once");
    assert(s_sema_kick == 0 && atomic_load(&s_sema_kick_ea) == 0u);
    puts("PASS kick without GCM_SEMA_ACQUIRE: inert");
}

static void case_stats(void)
{
    /* 0x930 is listed: one hold satisfied after 3 ms, one timed out, then one
     * that matches at once. 0x940 is not listed: unscoped. */
    start_acquire(0x930, 5, 0);
    expect_get(8, "stats: held");
    test_now_ms += 3; advance(16); expect_get(8, "stats: still held");
    raw32(label_ea(0x930), 5); advance(16); expect_get(16, "stats: satisfied");
    start_acquire(0x930, 6, 0);
    test_now_ms += 150; advance(16); expect_get(16, "stats: timed out");
    start_acquire(0x940, 5, 0);
    expect_get(16, "stats: unscoped");
    test_now_ms += 6000;
    start_acquire(0x930, 7, 7);
    expect_get(16, "stats: at once, which prints the line");
    puts("PASS stats: printed");
}

int main(int argc, char** argv)
{
#ifdef _WIN32
    vm_base = (uint8_t*)VirtualAlloc(NULL, 0x100000000ULL, MEM_RESERVE, PAGE_NOACCESS);
    assert(vm_base != NULL);
    /* Commit only the pages used: IO backing (0x100000..0x300000), control, and labels. */
    assert(VirtualAlloc(vm_base + 0x100000u, 0x200000u, MEM_COMMIT, PAGE_READWRITE) != NULL);
    assert(VirtualAlloc(vm_base + (GCM_CONTROL_GUEST_ADDR & ~0xFFFu), 0x10000u, MEM_COMMIT, PAGE_READWRITE) != NULL);
    assert(VirtualAlloc(vm_base + (GCM_LABEL_GUEST_BASE & ~0xFFFu), 0x10000u, MEM_COMMIT, PAGE_READWRITE) != NULL);
#else
    vm_base = (uint8_t*)mmap(NULL, 0x100000000ULL, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(vm_base != MAP_FAILED);
#endif
    ppu_vm_size = 0x4000000u;
    memset(s_ea_address_table, 0xFF, sizeof(s_ea_address_table));
    s_ea_address_table[0] = 1;
    s_ea_address_table[1] = 2;
    s_gcm_syscall_mode = 1;
    s_config.localAddress = 0;
    const char* mode = argc > 1 ? argv[1] : "";
    if (!strcmp(mode, "scope")) case_scope();
    else if (!strcmp(mode, "kick")) case_kick();
    else if (!strcmp(mode, "off")) case_off();
    else if (!strcmp(mode, "kick-without-acquire")) case_kick_without_acquire();
    else if (!strcmp(mode, "stats")) case_stats();
    else { fprintf(stderr, "usage: %s scope|kick|off|kick-without-acquire|stats\n", argv[0]); return 2; }
#ifdef _WIN32
    VirtualFree(vm_base, 0, MEM_RELEASE);
#else
    munmap(vm_base, 0x100000000ULL);
#endif
    return 0;
}
