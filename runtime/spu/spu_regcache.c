/*
 * Run-time side of register-cached lifted SPU code (spu_lifter.py --regcache,
 * tools/spu_regcache.py). Such an image has, per function, the plain lift
 * (NAME_ref), the register-cached one (NAME_rc) and an entry NAME that tail-calls
 * NAME_rc while g_spu_rc_mode is 0 and calls spu_rc_enter otherwise:
 *
 *   g_spu_rc_mode 0  register-cached code (default)
 *                 1  the plain lift (for an in-run A/B of the two)
 *                 2  differential check: each entry from outside the image whose
 *                    whole chain is free of channel ops, stops and indirect
 *                    branches ("safe", decided by the lifter) runs the cached
 *                    code, then -- from a snapshot of the registers, local store
 *                    and context fields it touches -- the plain lift, and compares
 *                    all 128 registers, the 256 KB local store, pc, host depth,
 *                    image id, status and the pending transfer. The plain lift's
 *                    state is kept. "[spu-rc] check" every 5 s, the first 16
 *                    differences in detail. Slow (two 256 KB copies and a compare
 *                    per entry): for check runs only.
 *
 * SPU_RC_MODE=<n> sets the mode at start; a title may also write g_spu_rc_mode.
 * Built by the title with the lifted sources (clang), like spu_dispatch_mt.c.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "spu_context.h"

volatile int g_spu_rc_mode = 0;

#define RC_TLS SPU_THREAD_LOCAL

static RC_TLS uint8_t* t_snap;      /* LS before the run */
static RC_TLS uint8_t* t_after;     /* LS after the cached run */
static RC_TLS int t_inside;

static volatile long s_cmp, s_diff, s_partial, s_unsafe, s_skipped;
static volatile long long s_last_report_ms;

#ifdef _WIN32
#include <windows.h>
static long long rc_now_ms(void) { return (long long)GetTickCount64(); }
#define RC_INC(p) InterlockedIncrement(p)
#else
#include <time.h>
static long long rc_now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000LL + t.tv_nsec / 1000000; }
#define RC_INC(p) __sync_add_and_fetch(p, 1)
#endif

__attribute__((constructor)) static void spu_rc_init(void)
{
    const char* e = getenv("SPU_RC_MODE");
    if (e && *e) g_spu_rc_mode = atoi(e);
}

static void rc_report(void)
{
    long long now = rc_now_ms();
    if (now - s_last_report_ms < 5000) return;
    s_last_report_ms = now;
    fprintf(stderr, "[spu-rc] check: %ld entries compared, %ld differ, %ld left through the drain "
            "(compared up to there), %ld unsafe entries run cached, %ld skipped (raw LS)\n",
            s_cmp, s_diff, s_partial, s_unsafe, s_skipped);
}

typedef struct {
    uint32_t pc, status, stop_code, drain_ret_pc;
    int image_id, host_depth;
    void (*tramp)(spu_context*);
} rc_scalars;

static void rc_save(const spu_context* ctx, rc_scalars* s)
{
    s->pc = ctx->pc; s->status = ctx->status; s->stop_code = ctx->stop_code;
    s->drain_ret_pc = ctx->drain_ret_pc; s->image_id = ctx->image_id;
    s->host_depth = (int)ctx->host_depth; s->tramp = g_spu_trampoline_fn;
}

static void rc_load(spu_context* ctx, const rc_scalars* s)
{
    ctx->pc = s->pc; ctx->status = s->status; ctx->stop_code = s->stop_code;
    ctx->drain_ret_pc = s->drain_ret_pc; ctx->image_id = s->image_id;
    ctx->host_depth = s->host_depth; g_spu_trampoline_fn = s->tramp;
}

void spu_rc_enter(spu_context* ctx, void (*rc)(spu_context*), void (*ref)(spu_context*), int safe)
{
    const int mode = g_spu_rc_mode;
    if (mode == 1) { ref(ctx); return; }
    if (mode != 2 || t_inside) { rc(ctx); return; }
    if (!safe) { RC_INC(&s_unsafe); rc(ctx); rc_report(); return; }
    if (ctx->ls != ctx->ls_store) { RC_INC(&s_skipped); rc(ctx); return; }
    if (!t_snap) {
        t_snap = (uint8_t*)malloc(SPU_LS_SIZE);
        t_after = (uint8_t*)malloc(SPU_LS_SIZE);
        if (!t_snap || !t_after) { rc(ctx); return; }
    }
    static RC_TLS u128 g0[128], g1[128];
    rc_scalars s0, s1, s2;
    const uint32_t entry_pc = ctx->pc;
    memcpy(g0, ctx->gpr, sizeof g0);
    memcpy(t_snap, ctx->ls, SPU_LS_SIZE);
    rc_save(ctx, &s0);

    t_inside = 1; rc(ctx); t_inside = 0;
    memcpy(g1, ctx->gpr, sizeof g1);
    memcpy(t_after, ctx->ls, SPU_LS_SIZE);
    rc_save(ctx, &s1);

    memcpy(ctx->gpr, g0, sizeof g0);
    memcpy(ctx->ls, t_snap, SPU_LS_SIZE);
    rc_load(ctx, &s0);
    t_inside = 1; ref(ctx); t_inside = 0;
    rc_save(ctx, &s2);

    RC_INC(&s_cmp);
    int partial = 0, bad = 0;
    char why[160] = "";
    /* The pending transfer: none, the indirect resolver, or a function of the
     * image -- the cached and the plain chain name different functions there,
     * so only the pc is compared and the plain chain continues. */
    if (s1.tramp != s2.tramp) {
        if (s1.tramp && s2.tramp && s1.tramp != spu_indirect_branch && s2.tramp != spu_indirect_branch) partial = 1;
        else { bad = 1; snprintf(why, sizeof why, "pending transfer %p vs %p", (void*)s1.tramp, (void*)s2.tramp); }
    } else if (s1.tramp && s1.tramp != spu_indirect_branch) partial = 1;
    if (!bad && (s1.pc != s2.pc || s1.status != s2.status || s1.stop_code != s2.stop_code ||
                 s1.image_id != s2.image_id || s1.host_depth != s2.host_depth || s1.drain_ret_pc != s2.drain_ret_pc)) {
        bad = 1;
        snprintf(why, sizeof why, "pc %05X/%05X status %X/%X depth %d/%d img %d/%d",
                 s1.pc, s2.pc, s1.status, s2.status, s1.host_depth, s2.host_depth, s1.image_id, s2.image_id);
    }
    if (!bad && memcmp(g1, ctx->gpr, sizeof g1)) {
        for (int r = 0; r < 128; r++)
            if (memcmp(&g1[r], &ctx->gpr[r], 16)) {
                snprintf(why, sizeof why, "r%d %08X%08X%08X%08X / %08X%08X%08X%08X", r,
                         g1[r]._u32[0], g1[r]._u32[1], g1[r]._u32[2], g1[r]._u32[3],
                         ctx->gpr[r]._u32[0], ctx->gpr[r]._u32[1], ctx->gpr[r]._u32[2], ctx->gpr[r]._u32[3]);
                break;
            }
        bad = 1;
    }
    if (!bad && memcmp(t_after, ctx->ls, SPU_LS_SIZE)) {
        uint32_t o = 0;
        while (o < SPU_LS_SIZE && t_after[o] == ctx->ls[o]) o++;
        snprintf(why, sizeof why, "LS 0x%05X %02X / %02X", o, t_after[o], ctx->ls[o]);
        bad = 1;
    }
    if (partial) RC_INC(&s_partial);
    if (bad) {
        long n = RC_INC(&s_diff);
        if (n <= 16)
            fprintf(stderr, "[spu-rc] DIFFER (entry pc %05X, image %d): %s\n", entry_pc & SPU_LS_MASK, s0.image_id, why);
    }
    (void)s1;
    rc_report();
}
