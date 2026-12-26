/*
 * ps3_ftrace -- a timeline of who waits for whom, frame by frame.
 *
 * PS3_FTRACE=<start s>:<seconds>:<path> records timestamped spans from the PPU
 * syscall dispatcher, the SPU channel waits, the RSX FIFO walker and the Metal
 * backend for <seconds> starting <start s> after the first hook ran (~boot),
 * then writes them to <path> as text for tools/ftrace_report.py:
 *   # ps3_ftrace start_us=<n> end_us=<n> spans=<n> dropped=<n>
 *   T <tid> <name>                         PPU thread names
 *   <kind> <who> <a hex> <b hex> <t0 us> <t1 us>
 *
 * A sampling profile says where CPU time goes; it cannot say why a frame takes
 * 130 ms when no thread is busy for 130 ms. That is a latency chain -- the PPU
 * waiting on SPU tasks waiting on the RSX waiting on the GPU -- and only a
 * timeline shows it.
 *
 * Header-only on purpose: the hooked files are also compiled on their own by
 * self-contained tests, and a new link dependency would break each of them.
 * The state is one weak/selectany object the linker folds into a single copy;
 * the functions are static inline. Off (the default), every hook is a load
 * and a predictable branch. Knobs: PS3_FTRACE_MIN_US (shortest span kept,
 * default 20), PS3_FTRACE_MERGE_US (usleep polls of one thread at one call
 * site closer than this become one span, default 300), PS3_FTRACE_CAP (spans
 * kept, default 4M = 128 MB, allocated only when recording).
 */
#ifndef PS3EMU_PS3_FTRACE_H
#define PS3EMU_PS3_FTRACE_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#  include <windows.h>
#else
#  include <time.h>
#  include <pthread.h>
#  include <sched.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum ps3_ft_kind {
    PS3_FT_SYSCALL     = 1,  /* who = PPU tid, a = syscall number, b = guest lr        */
    PS3_FT_USLEEP      = 2,  /* who = PPU tid, a = usleep calls merged, b = guest lr   */
    PS3_FT_SPU_WAIT    = 3,  /* who = SPU id,  a = channel,      b = LS pc             */
    PS3_FT_SPU_BUSY    = 4,  /* who = SPU id,  a = lifted image, b = SPURS wid (LS 0x1DC) */
    PS3_FT_SEMA        = 5,  /* RSX blocked on ACQUIRE: a = label offset, b = value    */
    PS3_FT_SEMA_GAVEUP = 6,  /* same, ended by a bounded acquire giving up            */
    PS3_FT_DRAIN       = 7,  /* one RSX FIFO drain pass, a = 1 if it ended on an ACQUIRE */
    PS3_FT_FLIP_FIFO   = 8,  /* instant: the RSX reached a flip, a = buffer            */
    PS3_FT_FLIP_REQ    = 9,  /* instant: the guest asked for a flip, a = buffer        */
    PS3_FT_PRESENT     = 10, /* the host presented a guest frame                       */
    PS3_FT_GPU_ENCODE  = 11, /* Metal: CPU encode of the recorded draws, a = 1 present / 0 flush, b = records */
    PS3_FT_GPU_WAIT    = 12, /* Metal: CPU waits for the GPU, a = 1 present / 0 flush / 2 in-flight bound, b = flush reason */
    PS3_FT_READBACK    = 13, /* Metal: render target read back to the CPU, a = w, b = h */
    PS3_FT_GPU_EXEC    = 14, /* Metal: a command buffer's own GPU time, ending when the CPU saw it
                              * complete; who = render passes, a = depth resolves | colour copies << 16,
                              * b = 1 present / 0 flush */
    PS3_FT_HLE         = 15, /* who = PPU tid, a = NID, b = guest lr: an HLE import call */
    /* A SPURS task's life, for the chain PPU -> task -> task -> PPU. These and
     * the next two are kept whatever their length: they are the links. */
    PS3_FT_TASK_PICKUP = 16, /* CreateTask's hand-over until a host thread has it; who = host
                              * thread's number, a = image, b = taskset's low 16 bits << 16 | task */
    PS3_FT_TASK_LOAD   = 17, /* local store, program and task context made ready; same fields */
    PS3_FT_TASK_TURN   = 18, /* waited its turn (start order, maxContention); same fields */
    PS3_FT_TASK_RUN    = 19, /* the task's code; same fields */
    PS3_FT_TASK_AFTER  = 20, /* after the run until the host thread is idle again; same fields */
    PS3_FT_TASK_WAIT   = 21, /* WAIT_SIGNAL; who = host thread, a = taskset, b = task */
    PS3_FT_SPU_COMMIT  = 22, /* instant: a PUTLLC/PUTLLUC committed; who = its context's address >> 8,
                              * a = line, b = image */
};

/* selectany (a COMDAT "any": one definition kept, every object sees the same
 * variable) under MSVC and MinGW. MinGW's weak definition is a PE weak external
 * whose default is a per-object `.weak.<name>.<object>` symbol; linking C++
 * objects that reach it through the .refptr indirection ended with the symbol
 * undefined. */
#if defined(_MSC_VER) || defined(__MINGW32__)
#  define PS3_FT_SHARED __declspec(selectany)
#else
#  define PS3_FT_SHARED __attribute__((weak))
#endif

typedef struct { uint64_t t0, t1; uint32_t a, b, who, kind; } ps3_ft_rec;

enum { PS3_FT_TIDS = 256 };

typedef struct {
    int on;              /* 0 unknown, 1 initialising, 2 recording, 3 off/done */
    int active, started, joined;
#ifdef _WIN32
    HANDLE writer, wake;
#else
    pthread_t writer;
    pthread_mutex_t lock;
    pthread_cond_t wake;
    int requested;
#endif
    uint32_t n, cap, dropped;
    uint64_t base, start, end, min, merge;
    ps3_ft_rec* buf;
    char path[1024];
    struct { uint64_t t0, t1; uint32_t lr, n; } us[PS3_FT_TIDS];   /* usleep run being merged */
    char names[PS3_FT_TIDS][28];
} ps3_ft_state;

PS3_FT_SHARED ps3_ft_state g_ps3_ft = { 0 };

static inline uint64_t ps3_ft_now(void)
{
#ifdef _WIN32
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f);
    return (uint64_t)((double)c.QuadPart * 1e9 / (double)f.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

static inline void ps3_ft_write(void)
{
    ps3_ft_state* s = &g_ps3_ft;
    /* A hook can have reserved a span without filling it yet. Only the
     * writer (or the exit fallback) waits for outstanding producers. */
    while (__atomic_load_n(&s->active, __ATOMIC_SEQ_CST)) {
#ifdef _WIN32
        Sleep(0);
#else
        sched_yield();
#endif
    }
    /* Close the open usleep runs; their threads may still be in them. */
    for (uint32_t t = 0; t < PS3_FT_TIDS; t++) {
        if (!s->us[t].n) continue;
        const uint32_t i = __atomic_fetch_add(&s->n, 1, __ATOMIC_RELAXED);
        if (i >= s->cap) break;
        ps3_ft_rec r = { s->us[t].t0, s->us[t].t1, s->us[t].n, s->us[t].lr, t, PS3_FT_USLEEP };
        s->buf[i] = r;
    }
    uint32_t n = __atomic_load_n(&s->n, __ATOMIC_ACQUIRE);
    if (n > s->cap) n = s->cap;
    FILE* f = fopen(s->path, "w");
    if (!f) { fprintf(stderr, "[ftrace] cannot write %s\n", s->path); return; }
    fprintf(f, "# ps3_ftrace start_us=%.3f end_us=%.3f spans=%u dropped=%u\n",
            (double)(s->start - s->base) / 1e3, (double)(s->end - s->base) / 1e3, n, s->dropped);
    for (uint32_t t = 0; t < PS3_FT_TIDS; t++)
        if (s->names[t][0]) fprintf(f, "T %u %s\n", t, s->names[t]);
    for (uint32_t i = 0; i < n; i++) {
        const ps3_ft_rec* r = &s->buf[i];
        fprintf(f, "%u %u %x %x %.3f %.3f\n", r->kind, r->who, r->a, r->b,
                (double)(r->t0 - s->base) / 1e3, (double)(r->t1 - s->base) / 1e3);
    }
    fclose(f);
    fprintf(stderr, "[ftrace] wrote %u spans (%u dropped) to %s\n", n, s->dropped, s->path);
}

#ifdef _WIN32
static inline DWORD WINAPI ps3_ft_writer(LPVOID arg)
#else
static inline void* ps3_ft_writer(void* arg)
#endif
{
    ps3_ft_state* s = (ps3_ft_state*)arg;
#ifdef _WIN32
    WaitForSingleObject(s->wake, INFINITE);
#else
    pthread_mutex_lock(&s->lock);
    while (!s->requested) pthread_cond_wait(&s->wake, &s->lock);
    pthread_mutex_unlock(&s->lock);
#endif
    ps3_ft_write();
    return 0;
}

static inline int ps3_ft_start_writer(ps3_ft_state* s)
{
#ifdef _WIN32
    s->wake = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!s->wake) return 0;
    s->writer = CreateThread(NULL, 0, ps3_ft_writer, s, 0, NULL);
    if (s->writer) return 1;
    CloseHandle(s->wake);
#else
    if (pthread_mutex_init(&s->lock, NULL)) return 0;
    if (!pthread_cond_init(&s->wake, NULL)) {
        if (!pthread_create(&s->writer, NULL, ps3_ft_writer, s)) return 1;
        pthread_cond_destroy(&s->wake);
    }
    pthread_mutex_destroy(&s->lock);
#endif
    return 0;
}

static inline void ps3_ft_stop(ps3_ft_state* s)
{
    /* Exit may race the first hook just after it registers atexit,
     * while on is still 1. Wake the already started writer in that case. */
    if (__atomic_exchange_n(&s->on, 3, __ATOMIC_SEQ_CST) == 3 || !s->started) return;
#ifdef _WIN32
    SetEvent(s->wake);
#else
    pthread_mutex_lock(&s->lock);
    s->requested = 1;
    pthread_cond_signal(&s->wake);
    pthread_mutex_unlock(&s->lock);
#endif
}

/* Synchronous flush only for process teardown (including _exit benchmarks).
 * Hooks call stop, never dump. The writer owns the file even at early exit. */
static inline void ps3_ft_dump(void)
{
    ps3_ft_state* s = &g_ps3_ft;
    if (!s->buf || __atomic_exchange_n(&s->joined, 1, __ATOMIC_ACQ_REL)) return;
    ps3_ft_stop(s);
    if (!s->started) { ps3_ft_write(); return; }
#ifdef _WIN32
    WaitForSingleObject(s->writer, INFINITE);
    CloseHandle(s->writer);
    CloseHandle(s->wake);
#else
    pthread_join(s->writer, NULL);
    pthread_cond_destroy(&s->wake);
    pthread_mutex_destroy(&s->lock);
#endif
}

/* Pair the admission recheck with stop and the writer's drain. In the
 * sequentially consistent order a late entrant sees closed, or the writer
 * sees its increment and waits until the slot has been published. */
static inline int ps3_ft_enter(ps3_ft_state* s)
{
    __atomic_add_fetch(&s->active, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&s->on, __ATOMIC_SEQ_CST) == 2) return 1;
    __atomic_sub_fetch(&s->active, 1, __ATOMIC_SEQ_CST);
    return 0;
}

static inline void ps3_ft_leave(ps3_ft_state* s)
{
    __atomic_sub_fetch(&s->active, 1, __ATOMIC_SEQ_CST);
}

/* First hook: read PS3_FTRACE once. Hooks see "off" while another thread is
 * still setting up, which only loses spans before the window anyway. */
static inline int ps3_ft_init(void)
{
    ps3_ft_state* s = &g_ps3_ft;
    int expect = 0;
    if (!__atomic_compare_exchange_n(&s->on, &expect, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return expect == 2;
    int on = 3;
    const char* e = getenv("PS3_FTRACE");
    double start = 0, secs = 0;
    int used = 0;
    if (e && *e) {
        if (sscanf(e, "%lf:%lf:%n", &start, &secs, &used) < 2 || !used || secs <= 0) {
            fprintf(stderr, "[ftrace] PS3_FTRACE=<start s>:<seconds>:<path>, got '%s'\n", e);
        } else {
            snprintf(s->path, sizeof s->path, "%s", e + used);
            const char* m = getenv("PS3_FTRACE_MIN_US");
            s->min = (m ? strtoull(m, 0, 10) : 20ull) * 1000ull;
            const char* g = getenv("PS3_FTRACE_MERGE_US");
            s->merge = (g ? strtoull(g, 0, 10) : 300ull) * 1000ull;
            const char* c = getenv("PS3_FTRACE_CAP");
            s->cap = c ? (uint32_t)strtoul(c, 0, 10) : 4u << 20;
            s->buf = (ps3_ft_rec*)calloc(s->cap, sizeof(ps3_ft_rec));
            if (!s->buf) {
                fprintf(stderr, "[ftrace] no memory for %u spans\n", s->cap);
            } else {
                s->base = ps3_ft_now();
                s->start = s->base + (uint64_t)(start * 1e9);
                s->end = s->start + (uint64_t)(secs * 1e9);
                s->started = ps3_ft_start_writer(s);
                if (!s->started)
                    fprintf(stderr, "[ftrace] cannot start writer, will write at exit\n");
                atexit(ps3_ft_dump);
                fprintf(stderr, "[ftrace] recording %.1f s from t=%.1f s into %s\n", secs, start, s->path);
                on = 2;
            }
        }
    }
    expect = 1;
    return __atomic_compare_exchange_n(&s->on, &expect, on, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED)
           && on == 2;
}

/* The hook guard: one load when off. */
static inline int ps3_ft_on(void)
{
    const int on = __atomic_load_n(&g_ps3_ft.on, __ATOMIC_ACQUIRE);
    if (__builtin_expect(on == 2, 0)) return 1;
    if (__builtin_expect(on != 0, 1)) return 0;
    return ps3_ft_init();
}
#define PS3_FT_ON() ps3_ft_on()

static inline uint64_t ps3_ft_min_ns(void) { return g_ps3_ft.min; }

static inline void ps3_ft_span(int kind, uint32_t who, uint32_t a, uint32_t b,
                               uint64_t t0, uint64_t t1)
{
    ps3_ft_state* s = &g_ps3_ft;
    if (__atomic_load_n(&s->on, __ATOMIC_ACQUIRE) != 2) return;
    if (t1 < s->start) return;
    if (t0 > s->end) { ps3_ft_stop(s); return; }
    if (!ps3_ft_enter(s)) return;
    const uint32_t i = __atomic_fetch_add(&s->n, 1, __ATOMIC_RELAXED);
    if (i >= s->cap) {
        __atomic_fetch_add(&s->dropped, 1, __ATOMIC_RELAXED);
    } else {
        ps3_ft_rec r = { t0, t1, a, b, who, (uint32_t)kind };
        s->buf[i] = r;
    }
    ps3_ft_leave(s);
    if (t1 > s->end) ps3_ft_stop(s);
}

/* sys_timer_usleep polls come tens of thousands a second; consecutive sleeps of
 * one thread from one call site within PS3_FTRACE_MERGE_US become one span.
 * Only the sleeping thread touches its slot. */
static inline void ps3_ft_usleep(uint32_t tid, uint32_t lr, uint64_t t0, uint64_t t1)
{
    ps3_ft_state* s = &g_ps3_ft;
    if (tid >= PS3_FT_TIDS || __atomic_load_n(&s->on, __ATOMIC_ACQUIRE) != 2) return;
    if (t0 > s->end) { ps3_ft_stop(s); return; }
    if (!ps3_ft_enter(s)) return;
    if (s->us[tid].n && s->us[tid].lr == lr && t0 - s->us[tid].t1 <= s->merge) {
        s->us[tid].t1 = t1; s->us[tid].n++;
        ps3_ft_leave(s);
        if (t1 > s->end) ps3_ft_stop(s);
        return;
    }
    if (s->us[tid].n)
        ps3_ft_span(PS3_FT_USLEEP, tid, s->us[tid].n, s->us[tid].lr, s->us[tid].t0, s->us[tid].t1);
    s->us[tid].t0 = t0; s->us[tid].t1 = t1; s->us[tid].lr = lr; s->us[tid].n = 1;
    ps3_ft_leave(s);
    if (t1 > s->end) ps3_ft_stop(s);
}

/* A PPU thread's name, for the report's labels. */
static inline void ps3_ft_name(uint32_t tid, const char* name)
{
    if (tid >= PS3_FT_TIDS || !name || !PS3_FT_ON() || !ps3_ft_enter(&g_ps3_ft)) return;
    snprintf(g_ps3_ft.names[tid], sizeof g_ps3_ft.names[tid], "%s", name);
    ps3_ft_leave(&g_ps3_ft);
}

#ifdef __cplusplus
}
#endif

#endif
