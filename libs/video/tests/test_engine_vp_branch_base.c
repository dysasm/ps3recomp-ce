/* Synthetic draw-engine test: a branching transform program loaded off slot 0.
 *
 * Branch targets in a transform program are absolute slots of the program
 * memory. The engine hands the decompiler the program's bytes from its start
 * slot (TRANSFORM_PROGRAM_START), so the decompiler has to be told that slot
 * to turn each target into an instruction of this program. The same program
 * loaded at slot 0 and at slot 5 (its target moved with it, as a loader
 * relocates it) is one program: both must decompile to the same text, which
 * branches to its own third instruction. The two are separate pipelines (the
 * key names the start slot when it is not 0), and the slot-0 one keeps its
 * key. No title data.
 *
 * Build like test_rsx_draw_engine.c, substituting this file and adding
 * -I libs/video/tests. */
#define main old_engine_tests_main
#include "test_rsx_draw_engine.c"
#undef main
#include "rsx_test_programs.h"
#include "rsx_vp_decompiler.h"

static char g_vs[256 * 1024];
static int g_creates;

static u32 capture_pipeline_create(void* u, const char* vs, const char* ps,
                                   const rsx_be_render_state* rs, const rsx_vertex_layout_plan* layout,
                                   u32 stride, rsx_be_format rt, u32 rt_count)
{
    g_creates++;
    snprintf(g_vs, sizeof g_vs, "%s", vs ? vs : "");
    return stub_pipeline_create(u, vs, ps, rs, layout, stride, rt, rt_count);
}

/* Three instructions for a program at `slot`: an unconditional BRA over the
 * second to the third (absolute slot `slot + 2`), which ends the program. */
static void branching_vp(u8* vp, u32 slot)
{
    rsx_test_vp_branch(vp, 0x08u, slot + 2u, 0, 0);
    rsx_test_vp_mov_out(vp + 16, 0, RSX_TEST_VP_SWZ(1, 0, 2, 3), 0, 0);
    rsx_test_vp_mov_out(vp + 32, 0, RSX_TEST_VP_SWZ_IDENT, 0, 1);
}

static void upload_branching_vp(u32 slot)
{
    u8 vp[16 * 3];
    branching_vp(vp, slot);
    m(0x1E9C, slot);                                  /* TRANSFORM_PROGRAM_LOAD */
    for (u32 i = 0; i < 12; i++) { u32 w; memcpy(&w, vp + i * 4, 4); m(0xB80 + i * 4, w); }
    m(0x1EA0, slot);                                  /* TRANSFORM_PROGRAM_START */
}

int main(void)
{
    setenv("RSX_ASYNC_SHADERS", "0", 1);
    vm_base = calloc(1, GUEST_BYTES);
    if (!vm_base) return 2;
    ppu_vm_size = GUEST_BYTES;
    static rsx_draw_backend be;
    be = g_stub_backend;
    be.pipeline_create = capture_pipeline_create;
    engine_up_with(&be);
    rsx_test_fp_instr(vm_base + TEX_OFFSET,
        RSX_TEST_FP_OPC(0x01) | RSX_TEST_FP_MASK_XYZW | RSX_TEST_FP_INSRC_COL0 | RSX_TEST_FP_END,
        RSX_TEST_FP_SRC_INPUT | RSX_TEST_FP_SWZ_IDENT);
    m(0x8E4, TEX_OFFSET | 2);
    m(0x1D60, 64);

    upload_branching_vp(0);
    draw_triangle();
    static char at0[sizeof g_vs];
    snprintf(at0, sizeof at0, "%s", g_vs);
    CHECK(g_creates == 1 && strstr(at0, "if (_pc == 2)") && strstr(at0, "-> 2 "),
          "at slot 0 the program branches to its third instruction (%d pipelines)", g_creates);

    upload_branching_vp(5);
    draw_triangle();
    CHECK(g_creates == 2, "the program at slot 5 is a pipeline of its own (%d)", g_creates);
    CHECK(strstr(g_vs, "if (_pc == 2)") && strstr(g_vs, "-> 2 ") && !strstr(g_vs, "-> 7 "),
          "at slot 5 its target (slot 7) is still its third instruction");
    CHECK(strcmp(g_vs, at0) == 0, "and the two decompile to the same text");

    /* Back to slot 0: the first pipeline again, not the slot-5 one. */
    upload_branching_vp(0);
    draw_triangle();
    CHECK(g_creates == 2, "returning to slot 0 reuses its pipeline (%d)", g_creates);
    /* And slot 5 again: its own pipeline, found again. */
    upload_branching_vp(5);
    draw_triangle();
    CHECK(g_creates == 2, "returning to slot 5 reuses its pipeline (%d)", g_creates);

    /* The decompiler on its own: the base names the slot `ucode` starts at. */
    {
        u8 vp[16 * 3];
        static char a[256 * 1024], b[256 * 1024];
        branching_vp(vp, 40u);
        const int na = rsx_vp_decompile_compact_base_ex(vp, sizeof vp, 0, 0xFFFFu, 40u, a, sizeof a);
        branching_vp(vp, 0u);
        const int nb = rsx_vp_decompile_compact_base_ex(vp, sizeof vp, 0, 0xFFFFu, 0u, b, sizeof b);
        CHECK(na == 3 && nb == 3 && strcmp(a, b) == 0,
              "slot 42 from a program at 40 is slot 2 from one at 0 (%d, %d)", na, nb);
        rsx_vp_set_branch_base(40u);
        const int nc = rsx_vp_decompile_compact_base_ex(vp, sizeof vp, 0, 0xFFFFu, 0u, a, sizeof a);
        rsx_vp_set_branch_base(0u);
        CHECK(nc == 3 && strcmp(a, b) == 0, "and the explicit base ignores rsx_vp_set_branch_base");
    }

    engine_down();
    free(vm_base);
    if (g_failures) { printf("%d FAILED\n", g_failures); return 1; }
    printf("all passed\n");
    return 0;
}
