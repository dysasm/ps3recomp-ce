/* The D3D12 engine's fence wait (rsx_d3d12_fence_wait.h) against a fake fence.
 *
 * The fake keeps a clock in milliseconds and a schedule of completed values.
 * Like a D3D12 fence, each value registered on the event signals it once,
 * when the completed value reaches it, and the event is auto-reset. A removed
 * device signals the event and reads UINT64_MAX, or keeps its value and
 * reports a removed reason.
 *
 * What the wait must do:
 * - a wake from an earlier registration (a lower value) is not the wanted
 *   value's: the wait goes on until the completed value reaches it;
 * - a live device is waited for past the old 10 s limit, with a "stuck" note
 *   at 2..10 s and then every 30 s;
 * - a removed device (a reason, or a completed value of UINT64_MAX) ends the
 *   wait as removed, once;
 * - a value nothing has queued, with no encoder thread to queue it, gives up
 *   after 10 s; with one, the wait goes on while it is submitted;
 * - a failed event wait polls the fence. */
#include "../rsx_d3d12_fence_wait.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint64_t at_ms, value; } Step;

typedef struct {
    uint64_t now;                 /* ms */
    const Step* steps; int nsteps;/* completed value from at_ms on */
    uint64_t regs[4]; int fired[4]; int nregs;
    int event;
    uint64_t removed_at; long removed_reason; int removed_max; /* removed_at 0: never */
    uint64_t queued, queued_late, queued_late_at;
    int encoder;
    int fail_wait;                /* the event wait fails */
    int stuck_calls, gone_calls, sleeps, last_stuck_secs, last_stuck_queued;
    long iterations;
} Fake;

static int is_removed(const Fake* f) { return f->removed_at && f->now >= f->removed_at; }

static uint64_t f_completed(void* u)
{
    const Fake* f = u;
    if (is_removed(f) && f->removed_max) return UINT64_MAX;
    uint64_t c = 0;
    for (int i = 0; i < f->nsteps; i++)
        if (f->steps[i].at_ms <= f->now) c = f->steps[i].value;
    return c;
}

static void f_fire(Fake* f)
{
    const uint64_t c = f_completed(f);
    for (int i = 0; i < f->nregs; i++)
        if (!f->fired[i] && c >= f->regs[i]) { f->fired[i] = 1; f->event = 1; }
    if (is_removed(f) && f->removed_max) f->event = 1;
}

/* The next time after now when something changes. */
static uint64_t f_next(const Fake* f)
{
    uint64_t n = UINT64_MAX;
    for (int i = 0; i < f->nsteps; i++)
        if (f->steps[i].at_ms > f->now && f->steps[i].at_ms < n) n = f->steps[i].at_ms;
    if (f->removed_at > f->now && f->removed_at < n) n = f->removed_at;
    return n;
}

static int f_wait(void* u, unsigned ms)
{
    Fake* f = u;
    if (++f->iterations > 100000) { printf("FAIL: the wait never ends\n"); exit(1); }
    if (f->fail_wait) return -1;
    const uint64_t end = f->now + ms;
    for (;;) {
        f_fire(f);
        if (f->event) { f->event = 0; return 0; }
        const uint64_t n = f_next(f);
        if (n > end) { f->now = end; return 1; }
        f->now = n;
    }
}

static long f_removed(void* u) { const Fake* f = u; return is_removed(f) ? f->removed_reason : 0; }
static uint64_t f_queued(void* u)
{
    const Fake* f = u;
    return f->queued_late_at && f->now >= f->queued_late_at ? f->queued_late : f->queued;
}
static int f_encoder(void* u) { return ((Fake*)u)->encoder; }
static void f_sleep(void* u) { Fake* f = u; f->sleeps++; f->now += 1; }
static void f_stuck(void* u, uint64_t v, int secs, uint64_t completed, int queued)
{
    Fake* f = u; (void)v; (void)completed;
    f->stuck_calls++; f->last_stuck_secs = secs; f->last_stuck_queued = queued;
}
static void f_gone(void* u, uint64_t v, uint64_t completed, long reason)
{
    Fake* f = u; (void)v; (void)completed; (void)reason;
    f->gone_calls++;
}

static int run(Fake* f, uint64_t v)
{
    f->regs[f->nregs++] = v;                 /* fence_wait_at's SetEventOnCompletion */
    const rsx_fence_wait_ops ops = { f, f_completed, f_wait, f_removed, f_queued, f_encoder,
                                     f_sleep, f_stuck, f_gone };
    return rsx_fence_wait_loop(v, &ops);
}

static int g_fail;
#define CHECK(c, what) do { if (!(c)) { printf("FAIL %s: %s\n", name, what); g_fail = 1; } } while (0)

static void stale_signal(void)
{
    const char* name = "stale signal";
    /* An earlier wait for 5 timed out and left its registration armed; 5
     * completes at 100 ms, the wanted 10 at 3 s. */
    static const Step s[] = { { 0, 4 }, { 100, 5 }, { 3000, 10 } };
    Fake f; memset(&f, 0, sizeof f);
    f.steps = s; f.nsteps = 3; f.queued = 10;
    f.regs[f.nregs++] = 5;
    const int r = run(&f, 10);
    CHECK(r == RSX_FENCE_DONE, "not done");
    CHECK(f_completed(&f) >= 10, "returned before the fence reached the value");
    CHECK(f.now == 3000, "did not return when the value completed");
    CHECK(f.stuck_calls == 1, "one stuck note (2 s)");
}

static void slow_live_gpu(void)
{
    const char* name = "slow live gpu";
    static const Step s[] = { { 0, 9 }, { 65000, 10 } };
    Fake f; memset(&f, 0, sizeof f);
    f.steps = s; f.nsteps = 2; f.queued = 10;
    const int r = run(&f, 10);
    CHECK(r == RSX_FENCE_DONE, "gave up on a live device");
    CHECK(f.now == 65000, "did not return when the value completed");
    CHECK(f.stuck_calls == 7, "stuck notes at 2,4,6,8,10,30,60 s");
    CHECK(f.last_stuck_secs == 60 && f.last_stuck_queued, "last stuck note");
    CHECK(f.gone_calls == 0, "gone on a live device");
}

static void removed_reason(void)
{
    const char* name = "removed reason";
    static const Step s[] = { { 0, 9 } };
    Fake f; memset(&f, 0, sizeof f);
    f.steps = s; f.nsteps = 1; f.queued = 10;
    f.removed_at = 5000; f.removed_reason = (long)0x887A0005;
    const int r = run(&f, 10);
    CHECK(r == RSX_FENCE_REMOVED, "not removed");
    CHECK(f.gone_calls == 1, "gone once");
    CHECK(f.now == 6000, "gave up at the first timeout after the removal");
}

static void removed_max(void)
{
    const char* name = "removed UINT64_MAX";
    /* A removed device signals every event and its fence reads UINT64_MAX. */
    static const Step s[] = { { 0, 9 } };
    Fake f; memset(&f, 0, sizeof f);
    f.steps = s; f.nsteps = 1; f.queued = 10;
    f.removed_at = 500; f.removed_max = 1; f.removed_reason = (long)0x887A0005;
    const int r = run(&f, 10);
    CHECK(r == RSX_FENCE_REMOVED, "UINT64_MAX counted as done");
    CHECK(f.gone_calls == 1, "gone once");
    CHECK(f.now == 500, "not at the removal");
}

static void never_queued(void)
{
    const char* name = "never queued";
    static const Step s[] = { { 0, 5 } };
    Fake f; memset(&f, 0, sizeof f);
    f.steps = s; f.nsteps = 1; f.queued = 5;
    const int r = run(&f, 10);
    CHECK(r == RSX_FENCE_NEVER_QUEUED, "did not give up");
    CHECK(f.now == 10000, "gave up at 10 s");
    CHECK(f.stuck_calls == 5 && !f.last_stuck_queued, "stuck notes say never queued");
}

static void encoder_pending(void)
{
    const char* name = "encoder pending";
    /* The encoder thread compiles for 7 s, then queues 10; it completes at 20 s. */
    static const Step s[] = { { 0, 5 }, { 20000, 10 } };
    Fake f; memset(&f, 0, sizeof f);
    f.steps = s; f.nsteps = 2; f.queued = 5; f.queued_late = 10; f.queued_late_at = 7000;
    f.encoder = 1;
    const int r = run(&f, 10);
    CHECK(r == RSX_FENCE_DONE, "not done");
    CHECK(f.now == 20000, "did not return when the value completed");
}

static void failed_wait(void)
{
    const char* name = "failed wait";
    static const Step s[] = { { 0, 9 }, { 50, 10 } };
    Fake f; memset(&f, 0, sizeof f);
    f.steps = s; f.nsteps = 2; f.queued = 10; f.fail_wait = 1;
    const int r = run(&f, 10);
    CHECK(r == RSX_FENCE_DONE, "not done");
    CHECK(f.now == 50 && f.sleeps == 50, "polled until the value completed");
}

int main(void)
{
    stale_signal();
    slow_live_gpu();
    removed_reason();
    removed_max();
    never_queued();
    encoder_pending();
    failed_wait();
    if (g_fail) return 1;
    printf("PASS d3d12 fence wait: 7 cases\n");
    return 0;
}
