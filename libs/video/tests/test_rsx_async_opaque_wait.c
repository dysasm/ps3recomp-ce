/* Async shader builds (rsx_draw_engine.c): an opaque colour draw waits for its
 * pipeline build instead of being skipped (RSX_ASYNC_OPAQUE_WAIT default on),
 * while a blended draw and a depth-only draw (color_mask == 0) still skip
 * during a slow build. With RSX_ASYNC_OPAQUE_WAIT=0, opaque draws skip too.
 *
 * Synthetic guest programs against a stub backend whose pipeline_create sleeps
 * longer than RSX_ASYNC_WAIT_MS. Runs on Windows and macOS (where async builds
 * are compiled in). */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "rsx_draw_engine.h"
#include "rsx_capture.h"
#include "rsx_primitives.h"
#include "rsx_test_programs.h"
#include "rsx_tiling.c"
#include "ps3emu/env_cache.h"
#include "ps3emu/vm_watch.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
static void nap_ms(unsigned ms) { Sleep(ms); }
#else
#include <unistd.h>
static void nap_ms(unsigned ms) { usleep(ms * 1000u); }
#endif

#define GUEST_BYTES    (2u << 20)
#define GUEST_LOCAL_EA (1u << 20)
u8* vm_base;
u32 ppu_vm_size = GUEST_BYTES;
u32 cellGcmResolveLocated(int local, u32 offset) { return local ? GUEST_LOCAL_EA + offset : offset; }
u32 cellGcmResolveIO(u32 offset) { return offset < GUEST_LOCAL_EA ? offset : 0; }
void cellGcm_set_report_value(u32 index, u32 value) { (void)index; (void)value; }
void (*g_gcm_trace_hook)(u32 type, u32 a, u32 b);
double g_jc_walk_ms;
unsigned g_jc_walks;
ps3_env_slot g_ps3_env_cache[PS3_ENV_CACHE_SLOTS];
const char* ps3_env_fill(const char* name, unsigned first_slot) { (void)first_slot; return (getenv)(name); }
int g_rsx_capture_on;
void rsx_capture_read(u32 l, u32 o, u32 n) { (void)l; (void)o; (void)n; }
void rsx_capture_method(u32 m, u32 a) { (void)m; (void)a; }
void rsx_capture_flip(u32 id) { (void)id; }
void rsx_capture_display_buffer(u32 id, u32 l, u32 o, u32 p, u32 w, u32 h)
{ (void)id; (void)l; (void)o; (void)p; (void)w; (void)h; }
int  rsx_capture_wants_mean(u32 f) { (void)f; return 0; }
void rsx_capture_present(u32 f, double m, const u32* r, u32 nr, const u32* v, u32 nv,
                         const u32* c, u32 nc, const u32* d, u32 nd)
{ (void)f; (void)m; (void)r; (void)nr; (void)v; (void)nv; (void)c; (void)nc; (void)d; (void)nd; }
int      vm_watch_available(void) { return 0; }
uint64_t vm_watch_arm(uint32_t ea, uint32_t len, uint32_t* u) { (void)ea; if (u) *u = len; return 0; }
uint64_t vm_watch_arm_open(uint32_t ea, uint32_t len, uint32_t* u, uint32_t* o, uint32_t c)
{ (void)ea; (void)o; (void)c; if (u) *u = len; return 0; }
uint32_t vm_watch_page_size(void) { return 4096u; }
void     vm_watch_unarm(uint32_t ea, uint32_t len) { (void)ea; (void)len; }
void     vm_watch_stats(uint64_t* f, uint64_t* p) { if (f) *f = 0; if (p) *p = 0; }
#ifdef _WIN32
#include "rsx_dlss.h"
int   rsx_dlss_hooks_on(void) { return 0; }
float rsx_dlss_ratio(void) { return 1.0f; }
float rsx_dlss_mip_bias(void) { return 0.0f; }
int   rsx_dlss_note_draw(const rsx_dlss_draw* d, float* xf, uint32_t* sc) { (void)d; (void)xf; (void)sc; return 0; }
void  rsx_dlss_flip(void) {}
void  rsx_dlss_note_veil(float a) { (void)a; }
#endif

static long s_next_handle = 1;
static long s_draws = 0;
static long s_pipes = 0;

static u32 next_h(void) { return (u32)__atomic_add_fetch(&s_next_handle, 1, __ATOMIC_ACQ_REL); }
static int  st_init(void* u, u32 w, u32 h) { (void)u; (void)w; (void)h; return 0; }
static void st_shutdown(void* u) { (void)u; }
static void st_submit(void* u, u32 r) { (void)u; (void)r; }
static u32  st_tex_create(void* u, rsx_be_format f, u32 w, u32 h, u32 m, u32 fa, u32 rm, u32 rf)
{ (void)u; (void)f; (void)w; (void)h; (void)m; (void)fa; (void)rm; (void)rf; return next_h(); }
static void st_tex_upload(void* u, u32 t, u32 f, u32 m, u32 w, u32 h, const void* s, u32 r, u32 rs)
{ (void)u; (void)t; (void)f; (void)m; (void)w; (void)h; (void)s; (void)r; (void)rs; }
static void st_release(void* u, u32 h) { (void)u; (void)h; }
static u32  st_color_create(void* u, rsx_be_format f, u32 w, u32 h, const void* s, u32 r)
{ (void)u; (void)f; (void)w; (void)h; (void)s; (void)r; return next_h(); }
static u32  st_view(void* u, u32 s, u32 r, u32 f) { (void)u; (void)r; (void)f; return s; }
static u32  st_depth_create(void* u, u32 w, u32 h) { (void)u; (void)w; (void)h; return next_h(); }
static u32  st_depth_snap(void* u, u32 d, u32 w, u32 h) { (void)u; (void)d; (void)w; (void)h; return next_h(); }
static u32  st_pipe_create(void* u, const char* vs, const char* ps, const rsx_be_render_state* rs,
                           const rsx_vertex_layout_plan* l, u32 st, rsx_be_format rt, u32 rc)
{
    (void)u; (void)vs; (void)ps; (void)rs; (void)l; (void)st; (void)rt; (void)rc;
    nap_ms(60);   /* slower than RSX_ASYNC_WAIT_MS=1 */
    __atomic_add_fetch(&s_pipes, 1, __ATOMIC_ACQ_REL);
    return next_h();
}
static void st_bind_targets(void* u, const u32* s, u32 c, u32 d) { (void)u; (void)s; (void)c; (void)d; }
static void st_bind_pipe(void* u, u32 p) { (void)u; (void)p; }
static void st_bind_cb(void* u, const void* d, u32 n) { (void)u; (void)d; (void)n; }
static void st_bind_tex(void* u, const u32* t, const rsx_be_sampler_desc* s, u32 m) { (void)u; (void)t; (void)s; (void)m; }
static void st_vp(void* u, float x, float y, float w, float h) { (void)u; (void)x; (void)y; (void)w; (void)h; }
static void st_sc(void* u, u32 x, u32 y, u32 w, u32 h) { (void)u; (void)x; (void)y; (void)w; (void)h; }
static void st_sref(void* u, u32 r) { (void)u; (void)r; }
static void st_draw(void* u, rsx_topology t, const void* v, u32 c, u32 s, const u32* i, u32 ic)
{ (void)u; (void)t; (void)v; (void)c; (void)s; (void)i; (void)ic; __atomic_add_fetch(&s_draws, 1, __ATOMIC_ACQ_REL); }
static void st_clear_c(void* u, u32 s, const float rgba[4]) { (void)u; (void)s; (void)rgba; }
static void st_clear_ds(void* u, u32 d, u32 f, float z, u8 s) { (void)u; (void)d; (void)f; (void)z; (void)s; }
static void st_present(void* u, u32 s) { (void)u; (void)s; }

static const rsx_draw_backend g_be = {
    .init = st_init, .shutdown = st_shutdown, .submit_and_wait = st_submit,
    .texture_create = st_tex_create, .texture_upload = st_tex_upload, .texture_release = st_release,
    .color_target_create = st_color_create, .color_target_release = st_release,
    .surface_view = st_view,
    .depth_target_create = st_depth_create, .depth_target_release = st_release,
    .depth_snapshot = st_depth_snap,
    .pipeline_create = st_pipe_create, .pipeline_release = st_release,
    .bind_targets = st_bind_targets, .bind_pipeline = st_bind_pipe,
    .bind_vs_constants = st_bind_cb, .bind_ps_constants = st_bind_cb,
    .bind_textures = st_bind_tex, .bind_vertex_textures = st_bind_tex,
    .set_viewport = st_vp, .set_scissor = st_sc, .set_stencil_ref = st_sref,
    .draw = st_draw, .clear_color = st_clear_c, .clear_depth_stencil = st_clear_ds,
    .present = st_present,
};

static void m(u32 a, u32 v) { rsx_draw_engine_method(a, v); }
static void be_float(u8* p, float f) { u32 v; memcpy(&v, &f, 4); p[0] = (u8)(v >> 24); p[1] = (u8)(v >> 16); p[2] = (u8)(v >> 8); p[3] = (u8)v; }

static void emit_draw(int blend, u32 color_mask)
{
    m(0x0310, blend ? 1u : 0u);          /* BLEND_ENABLE */
    m(0x0324, color_mask);               /* COLOR_MASK */
    m(0x1808, RSX_PRIMITIVE_TRIANGLES);
    m(0x1814, (2u << 24) | 0u);          /* 3 vertices */
    m(0x1808, 0u);
}

int main(int argc, char** argv)
{
    const int expect_wait = !(argc > 1 && !strcmp(argv[1], "off"));
    vm_base = (u8*)calloc(1, GUEST_BYTES);
    assert(vm_base != NULL);
    rsx_draw_engine_set_backend(&g_be);
    assert(rsx_draw_engine_init(128, 128) == 0);

    m(0x0194, 0xFEED0000u); m(0x0210, 0x40000u); m(0x020C, 128u * 4u);
    m(0x0200, 128u << 16);  m(0x0204, 128u << 16); m(0x0208, 8u | (1u << 8));
    m(0x1740, 2u | (4u << 4) | (16u << 8)); m(0x1680, 0x80010000u);
    const float verts[12] = { 0, 0, 0.5f, 1,  1, 0, 0.5f, 1,  0, 1, 0.5f, 1 };
    for (u32 i = 0; i < 12; i++) be_float(vm_base + 0x10000 + i * 4, verts[i]);

    u8 vp[32];
    rsx_test_vp_mov_out(vp, 0, RSX_TEST_VP_SWZ_IDENT, 0, 0);
    rsx_test_vp_mov_out(vp + 16, 0, RSX_TEST_VP_SWZ_IDENT, 1, 1);
    m(0x1E9C, 0);
    for (u32 i = 0; i < 8; i++) { u32 w; memcpy(&w, vp + i * 4, 4); m(0x0B80 + i * 4, w); }
    m(0x1EA0, 0);
    rsx_test_fp_mov_r0_col0(vm_base + 0x60000, RSX_TEST_FP_SWZ_IDENT);
    m(0x08E4, 0x60002u);
    m(0x1D60, 64u);

    /* 1. Opaque draw: waits under default, skips under RSX_ASYNC_OPAQUE_WAIT=0. */
    s_draws = 0;
    emit_draw(0, 0x01010101u);
    printf("opaque draws=%ld (expect %d)\n", s_draws, expect_wait ? 1 : 0);
    assert(s_draws == (expect_wait ? 1 : 0));

    /* 2. Blended draw (new pipeline key): skips in both modes. */
    s_draws = 0;
    emit_draw(1, 0x01010101u);
    printf("blended draws=%ld (expect 0)\n", s_draws);
    assert(s_draws == 0);

    /* 3. Depth-only draw (color_mask == 0, new pipeline key): skips in both modes. */
    s_draws = 0;
    emit_draw(0, 0u);
    printf("depth-only draws=%ld (expect 0)\n", s_draws);
    assert(s_draws == 0);

    rsx_draw_engine_shutdown();
    free(vm_base);
    printf("PASS async opaque wait (%s)\n", expect_wait ? "on" : "off");
    return 0;
}
