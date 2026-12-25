/* A taskset's life: creation, shutdown, join and destruction, with real tasks on
 * host threads. The expected values are what Sony's libsre.sprx returned and
 * wrote in RPCS3 for the same calls. */
#include "../libs/spurs/cellSpurs.c"
#include <stdatomic.h>
#include "../runtime/spu/spu_coherency.h"

void spu_spurs_taskset_syscall(spu_context*);
void spu_halt(spu_context*);
uint8_t* vm_base;
uint32_t ppu_vm_size = 0x100000;
int g_resv_store_active;
uint32_t g_ww_lo, g_ww_hi, g_barrier_sync_watch;
uint32_t g_spu_image_src_ea, g_spu_image_ls_start, g_spu_image_span;
unsigned long long ps3_ms_now(void) { LARGE_INTEGER n, f; QueryPerformanceCounter(&n); QueryPerformanceFrequency(&f); return n.QuadPart * 1000 / f.QuadPart; }
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
void sys_event_queue_cancel_by_id(u32 id) { (void)id; }
void sys_event_queue_uncancel_by_id(u32 id) { (void)id; }
void ps3_hle_register_ctx(uint32_t nid, const char* name, void (*fn)(ppu_context*)) {}
int sys_event_queue_push_by_id(uint32_t queue_id, uint64_t source,
                                      uint64_t data1, uint64_t data2, uint64_t data3) { return 0; }
void (*g_rsx_main_release_hook)(uint32_t line);
void ydkj_wake_all_event_flags(void) {}
void spu_thread_publish_ctx(uint32_t tid, void* ctx) { (void)tid; (void)ctx; }
static atomic_int flags_live;
int64_t sys_event_flag_create_host(uint32_t id_out, uint64_t init)
{ static u32 n; (void)init; vm_write32(id_out, ++n); atomic_fetch_add(&flags_live, 1); return 0; }
int64_t sys_event_flag_destroy_host(uint32_t id) { (void)id; atomic_fetch_sub(&flags_live, 1); return 0; }

enum { SP = 0x1000, SP_B = 0x2000, PRI = 0x3000, ARG = 0x3010, ID = 0x3020, INFO = 0x4000, ELF = 0x8000, ELF_SIZE = 0x2000 };
#define T(n) (0x10000u + (u32)(n) * 0x3000u)
#define P(ea) ((void*)(uintptr_t)(ea))
static int fails;
#define IS(want, got) do { const u32 g_ = (u32)(got), w_ = (u32)(want); if (g_ != w_) { \
    printf("[FAIL] line %d: %s is 0x%08X, want 0x%08X\n", __LINE__, #got, g_, w_); fails++; } } while (0)
enum { INVAL = 0x80410902, SRCH = 0x80410905, STAT = 0x8041090F, ALIGNED = 0x80410910, NUL = 0x80410911 };
#define WID(ts) vm_read32((ts) + CSTS_WID)
#define ENABLED(ts) vm_read32((ts) + CSTS_ENABLED)

/* The task: runs until told to stop, sleeps for a signal, or yields for ever. */
enum { RUNS = 1, SLEEPS, YIELDS };
static atomic_int stop, started, resumed, ended;
static void syscall_(spu_context* c, u32 num) { c->gpr[3]._u32[0] = num; spu_spurs_taskset_syscall(c); }
static void task_main(spu_context* c)
{
    const u32 kind = spu_ls_read32(c, STC_TEMP_TASKINFO);   /* its argument */
    atomic_fetch_add(&started, 1);
    if (kind == RUNS) while (!atomic_load(&stop)) Sleep(1);
    if (kind == SLEEPS) { syscall_(c, 2); atomic_fetch_add(&resumed, 1); }
    if (kind == YIELDS) for (;;) { syscall_(c, 1); Sleep(1); }
    atomic_fetch_add(&ended, 1);
    c->status = SPU_STATUS_STOPPED_BY_STOP;
    spu_halt(c);
}
static u32 create(u32 ts) { return (u32)cellSpursCreateTaskset(P(SP), P(ts), 0, P(PRI), 8); }
static u32 task(u32 ts, u32 kind)
{
    vm_write32(ARG, kind); vm_write32(ID, 0xEEEEEEEE);
    const s32 rc = cellSpursCreateTask(P(ts), P(ID), P(ELF), NULL, 0, 0, ARG);
    Sleep(60);
    return rc ? (u32)rc : vm_read32(ID);
}

static atomic_int join_rc;
enum { PENDING = 1 };
static DWORD WINAPI join_thread(LPVOID ts) { atomic_store(&join_rc, cellSpursJoinTaskset(ts)); return 0; }
static DWORD WINAPI destroy_thread(LPVOID ts) { atomic_store(&join_rc, cellSpursDestroyTaskset2(ts)); return 0; }
static HANDLE joiner;
static void on_thread(LPTHREAD_START_ROUTINE f, u32 ts, int look)
{
    atomic_store(&join_rc, PENDING);
    joiner = CreateThread(NULL, 0, f, P(ts), 0, NULL);
    if (look) Sleep(60);   /* long enough to come back, if it does not wait */
}
static u32 joined(void)
{
    if (WaitForSingleObject(joiner, 3000) != WAIT_OBJECT_0) { puts("[FAIL] the join never returned"); fflush(stdout); _Exit(1); }
    CloseHandle(joiner);
    return (u32)atomic_load(&join_rc);
}
#define SHUTDOWN(ts) cellSpursShutdownTaskset(P(ts))
#define JOIN(ts) (on_thread(join_thread, ts, 0), joined())

int main(void)
{
    vm_base = calloc(1, ppu_vm_size);
    memset(vm_base + PRI, 1, 8);
    { uint8_t* e = vm_base + ELF;               /* one segment: 0x1F00 bytes from 0x100 to LS 0x3000 */
      memset(e, 0x5A, ELF_SIZE); memset(e, 0, 0x100); memcpy(e, "\x7F" "ELF\x01\x02", 6);
      e[0x1F] = 0x34; e[0x2B] = 0x20; e[0x2D] = 1; e[0x1A] = 0x30;
      uint8_t* ph = e + 0x34; ph[3] = 1; ph[6] = 1; ph[0xA] = 0x30; ph[0x12] = 0x1F; ph[0x16] = 0x1F;
      spu_workload_register_img(spu_workload_fingerprint(e, ELF_SIZE), task_main, 14, "task"); }
    IS(0, cellSpursInitialize(P(SP), 1, 200, 1000, 0));
    IS(0, cellSpursInitialize(P(SP_B), 1, 200, 1000, 0));

    /* sixteen ids; a joined taskset gives its own back, and a shut down one does not */
    for (u32 i = 0; i < 16; i++) { IS(0, create(T(i))); IS(i, WID(T(i))); }
    IS(0xFFFF0000, vm_read32(SP + 0xB0) & 0xFFFF0000);
    IS(0x80410901, create(T(16)));
    IS(0, SHUTDOWN(T(3))); IS(0x80410901, create(T(16)));
    IS(0, JOIN(T(3))); IS(32, WID(T(3))); IS(0xEFFF0000, vm_read32(SP + 0xB0) & 0xFFFF0000); IS(0, vm_read8(SP + 0x83));
    IS(0, create(T(16))); IS(3, WID(T(16)));
    /* the ids are the instance's own */
    IS(0, cellSpursCreateTaskset(P(SP_B), P(T(3)), 0, P(PRI), 8)); IS(0, WID(T(3)));
    IS(0, SHUTDOWN(T(3))); IS(0, JOIN(T(3)));
    /* as many again as a title that makes one for every level */
    for (u32 i = 0; i < 40; i++) { IS(0, SHUTDOWN(T(16))); IS(0, JOIN(T(16))); IS(0, create(T(16))); IS(3, WID(T(16))); }
    for (u32 i = 0; i < 17; i++) if (i != 3) { IS(0, SHUTDOWN(T(i))); IS(0, JOIN(T(i))); }

    /* a workload and tasksets share the ids */
    IS(0, create(T(0)));
    IS(0, cellSpursAddWorkload(P(SP), P(ID), P(ELF), 0x80, 0, P(PRI), 1, 1)); IS(1, vm_read32(ID));
    IS(0, create(T(1))); IS(2, WID(T(1)));
    IS(0, cellSpursGetWorkloadInfo(SP, 2, INFO)); IS(T(1), vm_read32(INFO + 4)); IS(0x01010101, vm_read32(INFO + 8)); IS(0x00080800, vm_read32(INFO + 0x20));
    IS(0, cellSpursRemoveWorkload(P(SP), 1));
    IS(0, SHUTDOWN(T(1))); IS(0, JOIN(T(1))); IS(0x80410805, cellSpursGetWorkloadInfo(SP, 2, INFO));

    /* join waits for the shutdown, and one thread at a time may */
    on_thread(join_thread, T(0), 1); IS(PENDING, atomic_load(&join_rc)); IS(INVAL, cellSpursJoinTaskset(P(T(0))));
    IS(0, SHUTDOWN(T(0))); IS(0, joined());
    IS(INVAL, SHUTDOWN(T(0))); IS(INVAL, cellSpursJoinTaskset(P(T(0)))); IS(INVAL, cellSpursGetTasksetInfo(T(0), INFO)); IS(INVAL, _cellSpursSendSignal(P(T(0)), 0));
    IS(0, task(T(0), RUNS)); IS(0, started); IS(0x80000000, ENABLED(T(0)));    /* a task in a dead taskset */
    IS(0, create(T(0))); IS(0, SHUTDOWN(T(0))); IS(0, SHUTDOWN(T(0))); IS(0, JOIN(T(0)));

    /* join waits for a task that runs; one made after the shutdown never does */
    IS(0, create(T(0))); IS(0, task(T(0), RUNS)); IS(1, started);
    IS(0, SHUTDOWN(T(0))); IS(3, vm_read8(SP + 0x80)); IS(1, task(T(0), RUNS)); IS(1, started);
    on_thread(join_thread, T(0), 1); IS(PENDING, atomic_load(&join_rc)); IS(0, WID(T(0)));
    atomic_store(&stop, 1); IS(0, joined()); IS(1, started); IS(1, ended); IS(0x40000000, ENABLED(T(0))); IS(32, WID(T(0)));

    /* tasks that have all exited: still the shutdown it waits for */
    IS(0, create(T(0))); IS(0, task(T(0), RUNS)); IS(0, ENABLED(T(0)));
    IS(SRCH, _cellSpursSendSignal(P(T(0)), 0)); IS(0, vm_read32(T(0) + CSTS_SIGNALLED)); IS(INVAL, _cellSpursSendSignal(P(T(0)), 200)); IS(NUL, _cellSpursSendSignal(NULL, 0));
    on_thread(join_thread, T(0), 1); IS(PENDING, atomic_load(&join_rc)); IS(0, SHUTDOWN(T(0))); IS(0, joined());

    /* a sleeping task is no reason to wait, and never wakes */
    IS(0, create(T(0))); IS(0, task(T(0), SLEEPS)); IS(0, _cellSpursSendSignal(P(T(0)), 0)); Sleep(60); IS(1, resumed); IS(0, ENABLED(T(0)));
    IS(0, task(T(0), SLEEPS)); IS(0, SHUTDOWN(T(0))); IS(0, _cellSpursSendSignal(P(T(0)), 0)); Sleep(60); IS(1, resumed); IS(0x80000000, vm_read32(T(0) + CSTS_SIGNALLED));
    IS(0, JOIN(T(0))); IS(0x80000000, ENABLED(T(0))); IS(1, resumed);
    /* nor is it alive in the next taskset there */
    IS(0, create(T(0))); IS(0, task(T(0), SLEEPS)); IS(0, _cellSpursSendSignal(P(T(0)), 0)); Sleep(60); IS(2, resumed);
    IS(0, SHUTDOWN(T(0))); IS(0, JOIN(T(0)));
    /* a task that yields ends there */
    IS(0, create(T(0))); IS(0, task(T(0), YIELDS)); IS(0, SHUTDOWN(T(0))); IS(0, JOIN(T(0))); IS(0x80000000, ENABLED(T(0)));

    /* Taskset2: one that runs and one that sleeps */
    atomic_store(&stop, 0);
    IS(0, cellSpursCreateTaskset2(P(SP), P(T(0)), 0)); IS(2, flags_live); IS(0, task(T(0), RUNS)); IS(1, task(T(0), SLEEPS));
    on_thread(destroy_thread, T(0), 1); IS(PENDING, atomic_load(&join_rc)); IS(0, SHUTDOWN(T(0)));
    atomic_store(&stop, 1); IS(0, joined()); IS(0, flags_live); IS(32, WID(T(0))); IS(0x40000000, ENABLED(T(0)));
    IS(INVAL, cellSpursDestroyTaskset2(P(T(0))));
    IS(0, cellSpursCreateTaskset2(P(SP), P(T(0)), 0)); IS(0, SHUTDOWN(T(0))); IS(0, JOIN(T(0))); IS(0, flags_live);
    IS(0, create(T(1))); IS(STAT, cellSpursDestroyTaskset2(P(T(1)))); IS(0, WID(T(1)));

    /* a task that never stops: Join is bounded, and gives nothing back */
    atomic_store(&stop, 0); s_taskset_join_timeout_ms = 100;
    IS(0, task(T(1), RUNS)); IS(0, SHUTDOWN(T(1))); IS(0x8041090A, JOIN(T(1))); IS(0, WID(T(1)));
    atomic_store(&stop, 1); Sleep(60); IS(0, JOIN(T(1)));

    /* arguments */
    IS(NUL, SHUTDOWN(0)); IS(ALIGNED, SHUTDOWN(T(0) + 0x40)); IS(NUL, cellSpursJoinTaskset(NULL)); IS(ALIGNED, cellSpursJoinTaskset(P(T(0) + 0x40)));
    IS(NUL, cellSpursDestroyTaskset2(NULL)); IS(ALIGNED, cellSpursDestroyTaskset2(P(T(0) + 0x40)));
    memset(vm_base + T(5), 0, 0x1900); IS(0x80410811, SHUTDOWN(T(5))); IS(0x80410811, cellSpursJoinTaskset(P(T(5))));
    vm_base[PRI] = 16; IS(INVAL, create(T(5))); vm_base[PRI] = 1;
    IS(0, cellSpursCreateTaskset(P(SP), P(T(5)), 0, P(PRI), 9)); IS(0, SHUTDOWN(T(5))); IS(0, JOIN(T(5)));
    /* more tasksets than the runtime's tables hold, at new addresses */
    for (u32 i = 0; i < 40; i++) { const u32 t = 0x50000u + i * 0x1900u; IS(0, create(t)); IS(0, task(t, SLEEPS)); IS(0, SHUTDOWN(t)); IS(0, JOIN(t)); }
    /* a finalized instance takes its tasksets with it */
    IS(0, create(T(0))); IS(0, cellSpursFinalize(P(SP))); IS(0, cellSpursInitialize(P(SP), 1, 200, 1000, 0)); IS(0, create(T(1))); IS(0, WID(T(1)));

    printf("%s: a taskset's life (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    fflush(stdout);
    _Exit(fails != 0);
}
