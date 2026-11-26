/*
 * ps3recomp - unit tests for post-boot HLE audit fixes (2026-11-25)
 *
 * Covers the divergences uncovered by the deep RPCS3 GDB call trace
 * (rpcs3_gdb12_deep.jsonl):
 *   1. cellAudioOutGetState / cellAudioOutConfigure 20-byte CellAudioOutState
 *      layout (reserved[6], downMixer @+0x08, soundMode @+0x0C, layout @+0x10).
 *   2. CELL_PAD_ERROR_NO_DEVICE == 0x80121107u and disconnected-port return
 *      from cellPadGetData / cellPadSetActDirect.
 *   3. cellSailMemAllocatorInitialize 3rd arg (pArg @+8), 1-based non-NULL
 *      descriptor handles, cellSailPlayerAddDescriptor returning descriptor
 *      count >= 1, and cellSailDescriptorGetUri guest pointer handling.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ps3emu/ps3types.h"
#include "ps3emu/error_codes.h"
#include "ppu/ppu_memory.h"
#include "cellAvconfExt.h"
#include "cellPad.h"
#include "cellKb.h"
#include "cellMouse.h"
#include "cellVideoOut.h"
#include "cellSync.h"
#include "cellSync2.h"
#include "cellDaisy.h"
#include "cellSpursJq.h"
#include "cellL10n.h"
#include "cellRtc.h"
#include "cellUserInfo.h"
#include "cellMusicExport.h"
#include "cellPhotoExport.h"
#include "cellPhotoImport.h"
#include "cellSheap.h"
#include "cellVideoExport.h"
#include "cellPamf.h"
#include "cellSail.h"
#include "spu/spu_workload.h"
#include "spu/spu_interp.h"

/* Minimal guest memory arena and runtime stubs for standalone compilation. */
static uint8_t s_guest_mem[0x10000];
uint8_t* vm_base = s_guest_mem;
uint32_t g_ww_lo = 0, g_ww_hi = 0;
int g_resv_store_active = 0;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
void ps3_hle_register_ctx(uint32_t nid, const char* name, void (*fn)(void*)) { (void)nid; (void)name; (void)fn; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
int  spu_coh_is_reserved(uint32_t ea) { (void)ea; return 0; }
void spu_coh_notify_write(uint32_t ea) { (void)ea; }
unsigned cellGcm_flip_request_count(void) { return 0; }
void (*g_ps3_guest_caller)(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) = NULL;
static const char* s_mock_host_path = NULL;   /* host file every guest path maps to, NULL: none */
int cellfs_translate_path(const char* ps3_path, char* out, size_t cap) {
    (void)ps3_path;
    if (!s_mock_host_path) return -1;
    snprintf(out, cap, "%s", s_mock_host_path);
    return 0;
}
uint64_t ps3_ms_now(void) { return 0; }
static int s_mock_movie_open = 0;
static int s_mock_w = 1280, s_mock_h = 720;
static unsigned s_mock_fps_num = 30000, s_mock_fps_den = 1001;
static long long s_mock_dur_us = 5205200;
void* sail_movie_open(const char* path) { (void)path; return s_mock_movie_open ? (void*)0x1234 : NULL; }
void sail_movie_close(void* m) { (void)m; }
int sail_movie_width(const void* m) { return m ? s_mock_w : 0; }
int sail_movie_height(const void* m) { return m ? s_mock_h : 0; }
void sail_movie_fps(const void* m, unsigned* num, unsigned* den) {
    if (num) *num = m ? s_mock_fps_num : 0;
    if (den) *den = m ? s_mock_fps_den : 0;
}
long long sail_movie_duration_us(const void* m) { return m ? s_mock_dur_us : 0; }
int sail_movie_video_at(void* m, long long t_us, const unsigned char** nv12) { (void)m; (void)t_us; (void)nv12; return -1; }
const float* sail_movie_audio(const void* m, unsigned* frames) { (void)m; if (frames) *frames = 0; return NULL; }
static u32 s_sysutil_cb_opd = 0;
static u64 s_sysutil_cb_args[8];
s32 cellSysutilQueueGuestCallbackArgs(u32 opd, const u64 args[8]) {
    s_sysutil_cb_opd = opd;
    if (args) memcpy(s_sysutil_cb_args, args, sizeof(s_sysutil_cb_args));
    return 0;
}
uint32_t spu_interp_run_until(spu_context* ctx, uint32_t start_lsa, uint32_t stop_lsa) {
    (void)ctx; (void)start_lsa; (void)stop_lsa; return 0;
}
int spu_run_spurs_job(spu_lifted_entry_fn entry, int image_id, uint32_t job_ea, uint32_t job_desc_size) {
    (void)entry; (void)image_id; (void)job_ea; (void)job_desc_size; return 0;
}
int spu_workload_dispatch_job(const uint8_t* image, uint32_t image_size, uint32_t job_ea, uint32_t job_desc_size) {
    (void)image; (void)image_size; (void)job_ea; (void)job_desc_size; return 0;
}

static int fails = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); fails++; } \
} while (0)

static void test_audio_out_state(void)
{
    memset(s_guest_mem, 0xAA, 0x200);
    const u32 cfg_ea   = 0x100;
    const u32 state_ea = 0x140;

    /* Configure 2ch LPCM with downMixer = TYPE_A (1). */
    memset(s_guest_mem + cfg_ea, 0, sizeof(CellAudioOutConfiguration));
    vm_write8(cfg_ea + 0, CELL_AUDIO_OUT_CHNUM_2);
    vm_write8(cfg_ea + 1, CELL_AUDIO_OUT_CODING_TYPE_LPCM);
    vm_write32(cfg_ea + 12, CELL_AUDIO_OUT_DOWNMIXER_TYPE_A);
    CHECK(cellAudioOutConfigure(CELL_AUDIO_OUT_PRIMARY, (void*)(uintptr_t)cfg_ea, NULL, 0) == 0,
          "cellAudioOutConfigure returns 0");

    /* GetConfiguration reflects configured channel/encoder/downMixer. */
    const u32 cfg2_ea = 0x120;
    memset(s_guest_mem + cfg2_ea, 0x55, sizeof(CellAudioOutConfiguration));
    CHECK(cellAudioOutGetConfiguration(CELL_AUDIO_OUT_PRIMARY,
          (CellAudioOutConfiguration*)(uintptr_t)cfg2_ea, NULL, 0) == CELL_OK,
          "cellAudioOutGetConfiguration returns CELL_OK");
    CHECK(vm_read8(cfg2_ea + 0) == CELL_AUDIO_OUT_CHNUM_2, "GetConfiguration channel == 2");
    CHECK(vm_read8(cfg2_ea + 1) == CELL_AUDIO_OUT_CODING_TYPE_LPCM, "GetConfiguration encoder == LPCM");
    CHECK(vm_read32(cfg2_ea + 12) == CELL_AUDIO_OUT_DOWNMIXER_TYPE_A, "GetConfiguration downMixer == TYPE_A");

    /* GetState writes the exact 20-byte big-endian CellAudioOutState. */
    memset(s_guest_mem + state_ea, 0xEE, 32);
    CHECK(cellAudioOutGetState(CELL_AUDIO_OUT_PRIMARY, 0, (void*)(uintptr_t)state_ea) == CELL_OK,
          "cellAudioOutGetState returns CELL_OK");
    CHECK(vm_read8(state_ea + 0) == 0, "state == ENABLED (0)");
    CHECK(vm_read8(state_ea + 1) == CELL_AUDIO_OUT_CODING_TYPE_LPCM, "encoder == LPCM");
    for (u32 i = 2; i < 8; i++)
        CHECK(vm_read8(state_ea + i) == 0, "reserved[6] zeroed");
    CHECK(vm_read32(state_ea + 8) == CELL_AUDIO_OUT_DOWNMIXER_TYPE_A, "downMixer @+0x08 == TYPE_A");
    CHECK(vm_read8(state_ea + 12) == CELL_AUDIO_OUT_CODING_TYPE_LPCM, "soundMode.type @+0x0C == LPCM");
    CHECK(vm_read8(state_ea + 13) == CELL_AUDIO_OUT_CHNUM_2, "soundMode.channel @+0x0D == 2");
    CHECK(vm_read8(state_ea + 14) == CELL_AUDIO_OUT_FS_48KHZ, "soundMode.fs @+0x0E == 48kHz");
    CHECK(vm_read8(state_ea + 15) == 0, "soundMode.reserved @+0x0F == 0");
    CHECK(vm_read32(state_ea + 16) == CELL_AUDIO_OUT_SPEAKER_LAYOUT_2CH, "soundMode.layout @+0x10 == 2CH");
}

static void test_pad_no_device(void)
{
    CHECK((u32)CELL_PAD_ERROR_NO_DEVICE == 0x80121107u, "CELL_PAD_ERROR_NO_DEVICE == 0x80121107");
    CHECK(cellPadInit(7) == CELL_OK, "cellPadInit(7) succeeds");

    const u32 data_ea = 0x200;
    const u32 act_ea  = 0x300;
    memset(s_guest_mem + data_ea, 0xCC, 16);
    memset(s_guest_mem + act_ea, 0, 16);

    /* Port 5 is beyond PAD_MAX_HOST_PORTS (disconnected): must return 0x80121107
     * and leave data buffer untouched. */
    s32 r1 = cellPadGetData(5, (CellPadData*)(uintptr_t)data_ea);
    CHECK((u32)r1 == 0x80121107u, "cellPadGetData(disconnected) == CELL_PAD_ERROR_NO_DEVICE");
    CHECK(vm_read8(data_ea) == 0xCC, "cellPadGetData(disconnected) leaves buffer untouched");

    s32 r2 = cellPadSetActDirect(5, (CellPadActParam*)(uintptr_t)act_ea);
    CHECK((u32)r2 == 0x80121107u, "cellPadSetActDirect(disconnected) == CELL_PAD_ERROR_NO_DEVICE");

    cellPadEnd();
}

static void test_sail_fixes(void)
{
    /* 1. cellSailMemAllocatorInitialize writes pAlloc, pFree, and pArg (12 bytes). */
    const u32 funcs_ea = 0x400;
    const u32 alloc_ea = 0x420;
    vm_write32(funcs_ea + 0, 0x00708710u);
    vm_write32(funcs_ea + 4, 0x00708718u);
    memset(s_guest_mem + alloc_ea, 0xDD, 16);
    CHECK(cellSailMemAllocatorInitialize((CellSailMemAllocator*)(uintptr_t)alloc_ea,
                                         (CellSailMemAllocatorFuncs*)(uintptr_t)funcs_ea,
                                         (void*)(uintptr_t)0x32BAF2A0u) == CELL_OK,
          "cellSailMemAllocatorInitialize returns CELL_OK");
    CHECK(vm_read32(alloc_ea + 0) == 0x00708710u, "allocator.pAlloc @+0");
    CHECK(vm_read32(alloc_ea + 4) == 0x00708718u, "allocator.pFree @+4");
    CHECK(vm_read32(alloc_ea + 8) == 0x32BAF2A0u, "allocator.pArg @+8");

    /* 2. CreateDescriptor returns 1-based non-NULL handle; AddDescriptor returns count. */
    const u32 uri_ea   = 0x500;
    const u32 desc1_ea = 0x540;
    const u32 desc2_ea = 0x544;
    const u32 out_uri  = 0x580;
    strcpy((char*)(s_guest_mem + uri_ea), "/dev_bdvd/PS3_GAME/USRDIR/Video/logo.AVI");

    CHECK(cellSailPlayerCreateDescriptor(0x1000, 2, NULL, (char*)(uintptr_t)uri_ea,
                                         (CellSailDescriptorHandle*)(uintptr_t)desc1_ea) == CELL_OK,
          "CreateDescriptor #1 succeeds");
    u32 d1 = vm_read32(desc1_ea);
    CHECK(d1 != 0, "first descriptor handle is non-zero (non-NULL)");

    s32 cnt1 = cellSailPlayerAddDescriptor(0x1000, d1);
    CHECK(cnt1 == 1, "AddDescriptor #1 returns count 1");

    CHECK(cellSailPlayerCreateDescriptor(0x1000, 2, NULL, (char*)(uintptr_t)uri_ea,
                                         (CellSailDescriptorHandle*)(uintptr_t)desc2_ea) == CELL_OK,
          "CreateDescriptor #2 succeeds");
    u32 d2 = vm_read32(desc2_ea);
    CHECK(d2 != 0 && d2 != d1, "second descriptor handle distinct and non-zero");

    s32 cnt2 = cellSailPlayerAddDescriptor(0x1000, d2);
    CHECK(cnt2 == 2, "AddDescriptor #2 returns count 2");

    /* 3. DescriptorGetUri writes safely into guest memory without crashing. */
    memset(s_guest_mem + out_uri, 0xFF, 64);
    CHECK(cellSailDescriptorGetUri(d1, (char*)(uintptr_t)out_uri, 64) == CELL_OK,
          "DescriptorGetUri succeeds");
    CHECK(strcmp((char*)(s_guest_mem + out_uri), "/dev_bdvd/PS3_GAME/USRDIR/Video/logo.AVI") == 0,
          "DescriptorGetUri copies URI to guest memory");

    CHECK(cellSailPlayerDestroyDescriptor(0x1000, d1) == CELL_OK, "DestroyDescriptor #1");
    CHECK(cellSailPlayerDestroyDescriptor(0x1000, d2) == CELL_OK, "DestroyDescriptor #2");
}

static uint32_t s_cb_last_call_minor = 0;
static uint64_t s_cb_last_user_param = 0;
static int      s_cb_completed_count = 0;

static void mock_guest_caller(uint32_t opd, uint64_t a0, uint64_t a1, uint64_t a2,
                              uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    (void)a0; (void)a2; (void)a4; (void)a5; (void)a6; (void)a7;
    if (opd == 0x00708720u) {
        uint32_t major = (uint32_t)(a1 >> 32);
        uint32_t minor = (uint32_t)(a1 & 0xFFFFFFFFu);
        if (major == 2u) { /* SAIL_EV_CALL_COMPLETED */
            s_cb_completed_count++;
            s_cb_last_call_minor = minor;
            s_cb_last_user_param = a3;
        }
    } else if (opd == 0x00708730u) {
        /* GraphicsAdapter pAlloc(arg, size, num, ppFrame) -> hand out 3 buffers */
        uint32_t pp = (uint32_t)a3;
        vm_write32(pp + 0, 0x4000u);
        vm_write32(pp + 4, 0x5000u);
        vm_write32(pp + 8, 0x6000u);
    }
}

static void test_sail_playback_audit(void)
{
    const u32 player_ea = 0x1000;
    const u32 gfx_ea    = 0x1400;
    const u32 funcs_ea  = 0x1600;
    const u32 pref_ea   = 0x1640;
    const u32 fmt_ea    = 0x1680;
    const u32 sfmt_ea   = 0x16C0;
    const u32 avi_ea    = 0x1700;
    const u32 uri_ea    = 0x1780;
    const u32 desc_ea   = 0x17C0;
    const u32 time_ea   = 0x1800;
    const u64 future_ea = 0x00001500ULL;

    g_ps3_guest_caller = mock_guest_caller;
    s_cb_completed_count = 0;
    s_mock_movie_open = 1;

    /* 1. PtsToTimePosition rejects CELL_SAIL_INVALID_PTS with 0x80610702 without writing *pTime. */
    vm_write64(time_ea, 0xCAFEBABE12345678ULL);
    CHECK((u32)cellSailGraphicsAdapterPtsToTimePosition(gfx_ea, CELL_SAIL_INVALID_PTS, time_ea) == 0x80610702u,
          "Gfx PtsToTimePosition(INVALID_PTS) returns 0x80610702");
    CHECK(vm_read64(time_ea) == 0xCAFEBABE12345678ULL,
          "Gfx PtsToTimePosition(INVALID_PTS) leaves *pTime untouched");
    CHECK((u32)cellSailSoundAdapterPtsToTimePosition(gfx_ea, CELL_SAIL_INVALID_PTS, time_ea) == 0x80610702u,
          "Snd PtsToTimePosition(INVALID_PTS) returns 0x80610702");
    CHECK(cellSailSoundAdapterPtsToTimePosition(gfx_ea, 480ULL, time_ea) == CELL_OK,
          "Snd PtsToTimePosition(480) returns CELL_OK");
    CHECK(vm_read64(time_ea) == 0x14D5ULL,
          "Snd PtsToTimePosition(480 ticks @ 90kHz) == 5333 us (0x14D5)");

    /* 2. SoundAdapterGetFormat exact 24-byte layout matching RPCS3 GDB trace. */
    memset(s_guest_mem + sfmt_ea, 0xAA, 24);
    CHECK(cellSailSoundAdapterGetFormat(0x1300, sfmt_ea) == CELL_OK, "SoundAdapterGetFormat succeeds");
    CHECK(vm_read8(sfmt_ea + 0) == 1, "SoundFormat.coding == 1 (float LPCM)");
    CHECK(vm_read8(sfmt_ea + 1) == 2, "SoundFormat.chNum == 2");
    CHECK(vm_read16(sfmt_ea + 2) == 256, "SoundFormat.sampleNum == 256");
    CHECK(vm_read32(sfmt_ea + 4) == 48000, "SoundFormat.fs == 48000");
    CHECK(vm_read32(sfmt_ea + 8) == CELL_SAIL_AUDIO_CHLAYOUT_2CH, "SoundFormat.chLayout == 2");
    CHECK(vm_read32(sfmt_ea + 12) == 0, "SoundFormat.sampleLayout/reserved0 == 0");
    CHECK(vm_read64(sfmt_ea + 16) == 0, "SoundFormat.reserved1 == 0");

    /* 3. Player lifecycle forwards userParam (CellSailFuture*) on Boot, OpenStream, Start, Stop. */
    CHECK(cellSailPlayerInitialize2(player_ea, 0, 0x00708720u, 0x42AD6DD0u, 0, 0) == CELL_OK,
          "PlayerInitialize2 succeeds");
    memset(s_guest_mem + funcs_ea, 0, 20);
    vm_write32(funcs_ea + 12, 0x00708730u); /* pAlloc */
    CHECK(cellSailGraphicsAdapterInitialize(gfx_ea, funcs_ea, 0x42AD6DD0u) == CELL_OK,
          "GraphicsAdapterInitialize succeeds");
    memset(s_guest_mem + pref_ea, 0, 16);
    vm_write8(pref_ea + 0, 1);    /* RGBA */
    vm_write32(pref_ea + 12, 255);
    CHECK(cellSailGraphicsAdapterSetPreferredFormat(gfx_ea, pref_ea) == CELL_OK,
          "GraphicsAdapterSetPreferredFormat succeeds");

    CHECK(cellSailPlayerBoot(player_ea, future_ea) == CELL_OK, "PlayerBoot succeeds");
    CHECK(s_cb_last_call_minor == 1 && s_cb_last_user_param == future_ea,
          "PlayerBoot forwards userParam to CALL_COMPLETED");

    strcpy((char*)(s_guest_mem + uri_ea), "x-cell-fs:///dev_bdvd/PS3_GAME/USRDIR/Video/logo.AVI");
    CHECK(cellSailPlayerCreateDescriptor(player_ea, 2, NULL, (char*)(uintptr_t)uri_ea,
                                         (CellSailDescriptorHandle*)(uintptr_t)desc_ea) == CELL_OK,
          "CreateDescriptor succeeds");
    u32 d = vm_read32(desc_ea);
    CHECK(cellSailPlayerAddDescriptor(player_ea, d) == 1, "AddDescriptor returns 1");

    CHECK(cellSailPlayerOpenStream(player_ea, future_ea) == CELL_OK, "PlayerOpenStream succeeds");
    CHECK(s_cb_last_call_minor == 2 && s_cb_last_user_param == future_ea,
          "PlayerOpenStream forwards userParam to CALL_COMPLETED");

    /* 4. GraphicsAdapterGetFormat & AviMovieGetMovieInfo match RPCS3 (30000/1001 -> frameRate=3, colorMatrix=0xFF). */
    memset(s_guest_mem + fmt_ea, 0x55, 32);
    CHECK(cellSailGraphicsAdapterGetFormat(gfx_ea, fmt_ea) == CELL_OK, "GraphicsAdapterGetFormat succeeds");
    CHECK(vm_read8(fmt_ea + 0) == 1, "VideoFormat.coding == 1 (RGBA)");
    CHECK(vm_read8(fmt_ea + 1) == 0, "VideoFormat.scan == 0");
    CHECK(vm_read8(fmt_ea + 2) == 8, "VideoFormat.bitsPerColor == 8");
    CHECK(vm_read8(fmt_ea + 3) == CELL_SAIL_VIDEO_FRAME_RATE_30000_1001, "VideoFormat.frameRate == 3 (29.97fps)");
    CHECK(vm_read16(fmt_ea + 4) == 1280, "VideoFormat.width == 1280");
    CHECK(vm_read16(fmt_ea + 6) == 720, "VideoFormat.height == 720");
    CHECK(vm_read32(fmt_ea + 8) == 5120, "VideoFormat.pitch == 5120");
    CHECK(vm_read32(fmt_ea + 12) == 255, "VideoFormat.alpha == 255");
    CHECK(vm_read8(fmt_ea + 16) == 0xFFu, "VideoFormat.colorMatrix == 0xFF (-1)");
    CHECK(vm_read8(fmt_ea + 17) == 1, "VideoFormat.colorRange == 1");

    memset(s_guest_mem + avi_ea, 0, 0x28);
    CHECK(cellSailAviMovieGetMovieInfo(0x1700, avi_ea) == CELL_OK, "AviMovieGetMovieInfo succeeds");
    CHECK(vm_read32(avi_ea + 0x14) == 1280, "AviMovieInfo.width == 1280");
    CHECK(vm_read32(avi_ea + 0x18) == 720, "AviMovieInfo.height == 720");
    CHECK(vm_read32(avi_ea + 0x1C) == 1001, "AviMovieInfo.scale == 1001");
    CHECK(vm_read32(avi_ea + 0x20) == 30000, "AviMovieInfo.rate == 30000");
    CHECK(vm_read32(avi_ea + 0x24) == 156, "AviMovieInfo.length == 156 frames");

    /* 4b. With the AVI header readable, the info is the header's words as fw 4.93 libsail writes them
     * (probe: every avih/strh field held a distinct value): +0x00 maxBytesPerSec, +0x04 flags,
     * +0x08 untouched, +0x0C streams, +0x10 suggestedBufferSize, +0x14/+0x18 avih width/height,
     * +0x1C/+0x20/+0x24 the video strh scale/rate/length (not avih.dwTotalFrames). */
    {
        static const char* tmp = "test_hle_deep_audit_sail.avi";
        unsigned char avi[12 + 12 + 64 + 12 + 64 + 12 + 64 + 12];
        unsigned char* q = avi;
        #define PUT4(s4) (memcpy(q, s4, 4), q += 4)
        #define PUTLE(v) (q[0] = (u8)(v), q[1] = (u8)((v) >> 8), q[2] = (u8)((v) >> 16), q[3] = (u8)((u32)(v) >> 24), q += 4)
        PUT4("RIFF"); PUTLE(sizeof(avi) - 8); PUT4("AVI ");
        PUT4("LIST"); PUTLE(4 + 64 + 12 + 64 + 12 + 64); PUT4("hdrl");
        PUT4("avih"); PUTLE(56);
        {   static const u32 h[14] = { 0x8257, 0x11111, 0x222, 0x10, 0x9B, 3, 2, 0x33333, 0x501, 0x2D1,
                                       0x44444, 0x55555, 0x66666, 0x77777 };
            for (int i = 0; i < 14; i++) PUTLE(h[i]); }
        /* an audio stream first: its strh must not be taken for the video one */
        PUT4("LIST"); PUTLE(4 + 64); PUT4("strl");
        PUT4("strh"); PUTLE(56); PUT4("auds"); PUTLE(0); PUTLE(0); PUTLE(0); PUTLE(0);
        PUTLE(1); PUTLE(48000); PUTLE(0); PUTLE(9999); for (int i = 0; i < 5; i++) PUTLE(0);
        PUT4("LIST"); PUTLE(4 + 64); PUT4("strl");
        PUT4("strh"); PUTLE(56); PUT4("vids"); PUT4("divx"); PUTLE(0); PUTLE(0); PUTLE(0);
        PUTLE(1001); PUTLE(30000); PUTLE(0); PUTLE(156); for (int i = 0; i < 3; i++) PUTLE(0);
        PUTLE(0); PUTLE((u32)720 << 16 | 1280);   /* rcFrame: left/top, right/bottom (ignored) */
        PUT4("LIST"); PUTLE(4); PUT4("movi");
        #undef PUT4
        #undef PUTLE
        CHECK((size_t)(q - avi) == sizeof(avi), "synthetic AVI built to size");
        FILE* f = fopen(tmp, "wb");
        CHECK(f != NULL, "synthetic AVI written");
        if (f) { fwrite(avi, 1, sizeof(avi), f); fclose(f); }
        s_mock_host_path = tmp;
        CHECK(cellSailPlayerOpenStream(player_ea, future_ea) == CELL_OK, "PlayerOpenStream (AVI header) succeeds");
        memset(s_guest_mem + avi_ea, 0xAA, 0x30);
        CHECK(cellSailAviMovieGetMovieInfo(0x1700, avi_ea) == CELL_OK, "AviMovieGetMovieInfo (AVI header) succeeds");
        CHECK(vm_read32(avi_ea + 0x00) == 0x11111, "AviMovieInfo +0x00 == avih.dwMaxBytesPerSec");
        CHECK(vm_read32(avi_ea + 0x04) == 0x10, "AviMovieInfo +0x04 == avih.dwFlags");
        CHECK(vm_read32(avi_ea + 0x08) == 0xAAAAAAAAu, "AviMovieInfo +0x08 left untouched");
        CHECK(vm_read32(avi_ea + 0x0C) == 2, "AviMovieInfo +0x0C == avih.dwStreams");
        CHECK(vm_read32(avi_ea + 0x10) == 0x33333, "AviMovieInfo +0x10 == avih.dwSuggestedBufferSize");
        CHECK(vm_read32(avi_ea + 0x14) == 0x501, "AviMovieInfo +0x14 == avih.dwWidth");
        CHECK(vm_read32(avi_ea + 0x18) == 0x2D1, "AviMovieInfo +0x18 == avih.dwHeight");
        CHECK(vm_read32(avi_ea + 0x1C) == 1001, "AviMovieInfo +0x1C == video strh.dwScale");
        CHECK(vm_read32(avi_ea + 0x20) == 30000, "AviMovieInfo +0x20 == video strh.dwRate");
        CHECK(vm_read32(avi_ea + 0x24) == 156, "AviMovieInfo +0x24 == video strh.dwLength");
        CHECK(vm_read32(avi_ea + 0x28) == 0xAAAAAAAAu, "AviMovieInfo writes nothing past +0x27");
        u32 w[10];
        CHECK(sail_avi_parse(avi, 11, w) == 0, "sail_avi_parse rejects a short buffer");
        CHECK(sail_avi_parse((const unsigned char*)"RIFF\0\0\0\0WAVEfmt ", 16, w) == 0,
              "sail_avi_parse rejects a non-AVI RIFF");
        CHECK(sail_avi_parse(avi, 12 + 12 + 40, w) == 0, "sail_avi_parse needs the avih fields it reads");
        CHECK(sail_avi_parse(avi, 12 + 12 + 64, w) == 1 && w[5] == 0x501 && w[7] == 0 && w[9] == 0,
              "sail_avi_parse without a video strh: avih words, zero scale/rate/length");
        remove(tmp);
        s_mock_host_path = NULL;
    }

    CHECK(cellSailPlayerStart(player_ea, NULL, future_ea) == CELL_OK, "PlayerStart succeeds");
    CHECK(s_cb_last_call_minor == 10 && s_cb_last_user_param == future_ea,
          "PlayerStart forwards userParam to CALL_COMPLETED");

    CHECK(cellSailPlayerStop(player_ea, future_ea) == CELL_OK, "PlayerStop succeeds");
    CHECK(s_cb_last_call_minor == 11 && s_cb_last_user_param == future_ea,
          "PlayerStop forwards userParam to CALL_COMPLETED");
    CHECK(s_cb_completed_count == 5, "all 5 async player calls (OpenStream twice) fired CALL_COMPLETED");

    /* Clean up */
    cellSailPlayerDestroyDescriptor(player_ea, d);
    cellSailPlayerDestroy(player_ea);
    s_mock_movie_open = 0;
    g_ps3_guest_caller = NULL;
}

static void test_kb_mouse_audit(void)
{
    /* 1. cellKb: real PS3 base 0x80121000, NO_DEVICE == 0x80121007, buffer untouched. */
    CHECK((u32)CELL_KB_ERROR_NO_DEVICE == 0x80121007u, "CELL_KB_ERROR_NO_DEVICE == 0x80121007");
    CHECK(cellKbInit(7) == CELL_OK, "cellKbInit(7) succeeds");
    const u32 kb_ea = 0x2000;
    memset(s_guest_mem + kb_ea, 0xA5, 32);
    s32 krc = cellKbRead(1, (CellKbData*)(uintptr_t)kb_ea);
    CHECK((u32)krc == 0x80121007u, "cellKbRead(disconnected) == 0x80121007");
    CHECK(vm_read32(kb_ea) == 0xA5A5A5A5u && vm_read32(kb_ea + 8) == 0xA5A5A5A5u,
          "cellKbRead(disconnected) leaves guest buffer untouched");
    CHECK(cellKbEnd() == CELL_OK, "cellKbEnd succeeds");

    /* 2. cellMouse: MAX_MICE == 127, NO_DEVICE == 0x80121207, 6-byte CellMouseData layout. */
    CHECK((u32)CELL_MOUSE_ERROR_NO_DEVICE == 0x80121207u, "CELL_MOUSE_ERROR_NO_DEVICE == 0x80121207");
    CHECK(CELL_MOUSE_MAX_MICE == 127, "CELL_MOUSE_MAX_MICE == 127");
    CHECK(cellMouseInit(7) == CELL_OK, "cellMouseInit(7) succeeds");

    const u32 ms_ea = 0x2100;
    memset(s_guest_mem + ms_ea, 0x5A, 16);
    s32 mrc = cellMouseGetData(0, (CellMouseData*)(uintptr_t)ms_ea);
    CHECK((u32)mrc == 0x80121207u, "cellMouseGetData(disconnected) == 0x80121207");
    CHECK(vm_read32(ms_ea) == 0x5A5A5A5Au && vm_read32(ms_ea + 4) == 0x5A5A5A5Au,
          "cellMouseGetData(disconnected) leaves guest buffer untouched");

    /* Connected mouse: writes exact 6 bytes (+0..+5), leaving +6..+7 (0x52, 0x24) untouched. */
    cellMouse_moveEvent(0, 10, -5);
    cellMouse_buttonEvent(0, CELL_MOUSE_BUTTON_1, 1);
    cellMouse_wheelEvent(0, 2);
    vm_write8(ms_ea + 6, 0x52);
    vm_write8(ms_ea + 7, 0x24);
    CHECK(cellMouseGetData(0, (CellMouseData*)(uintptr_t)ms_ea) == CELL_OK,
          "cellMouseGetData(connected) returns CELL_OK");
    CHECK(vm_read8(ms_ea + 0) == 1, "CellMouseData.update == 1");
    CHECK(vm_read8(ms_ea + 1) == CELL_MOUSE_BUTTON_1, "CellMouseData.buttons == BUTTON_1");
    CHECK((s8)vm_read8(ms_ea + 2) == 10, "CellMouseData.x_axis == 10");
    CHECK((s8)vm_read8(ms_ea + 3) == -5, "CellMouseData.y_axis == -5");
    CHECK((s8)vm_read8(ms_ea + 4) == 2, "CellMouseData.wheel == 2");
    CHECK(vm_read8(ms_ea + 5) == 0, "CellMouseData.tilt == 0");
    CHECK(vm_read8(ms_ea + 6) == 0x52 && vm_read8(ms_ea + 7) == 0x24,
          "cellMouseGetData does NOT overwrite bytes +6..+7 past sizeof(CellMouseData)==6");

    /* Disconnected GetDataList leaves guest buffer untouched. */
    const u32 list_ea = 0x2140;
    vm_write32(list_ea, 0xDEADBEEFu);
    CHECK((u32)cellMouseGetDataList(1, (CellMouseDataList*)(uintptr_t)list_ea) == 0x80121207u,
          "cellMouseGetDataList(disconnected) == 0x80121207");
    CHECK(vm_read32(list_ea) == 0xDEADBEEFu,
          "cellMouseGetDataList(disconnected) leaves guest buffer untouched");

    /* Connected GetDataList packs entries at stride 6. */
    memset(s_guest_mem + list_ea, 0xEE, 64);
    cellMouse_moveEvent(0, 3, 4);
    CHECK(cellMouseGetDataList(0, (CellMouseDataList*)(uintptr_t)list_ea) == CELL_OK,
          "cellMouseGetDataList(connected) returns CELL_OK");
    CHECK(vm_read32(list_ea) == 1, "CellMouseDataList.list_num == 1");
    CHECK((s8)vm_read8(list_ea + 4 + 2) == 3 && (s8)vm_read8(list_ea + 4 + 3) == 4,
          "CellMouseDataList.list[0] written at +4");
    CHECK(vm_read8(list_ea + 4 + 6) == 0xEE,
          "CellMouseDataList stride 6 leaves byte +10 untouched");
    CHECK(cellMouseEnd() == CELL_OK, "cellMouseEnd succeeds");
}

static void test_video_out_audit(void)
{
    CHECK((u32)CELL_VIDEO_OUT_ERROR_NOT_IMPLEMENTED == 0x8002B220u,
          "CELL_VIDEO_OUT_ERROR_NOT_IMPLEMENTED == 0x8002B220");
    CHECK((u32)CELL_VIDEO_OUT_ERROR_ILLEGAL_PARAMETER == 0x8002B222u,
          "CELL_VIDEO_OUT_ERROR_ILLEGAL_PARAMETER == 0x8002B222");
    CHECK((u32)cellVideoOutGetState(CELL_VIDEO_OUT_PRIMARY, 0, NULL) == 0x8002B222u,
          "cellVideoOutGetState(NULL) == 0x8002B222");

    const u32 st_ea = 0x2200;
    CHECK(cellVideoOutGetState(CELL_VIDEO_OUT_PRIMARY, 0, (CellVideoOutState*)(uintptr_t)st_ea) == CELL_OK,
          "cellVideoOutGetState(PRIMARY) succeeds");
    CHECK(vm_read8(st_ea + 0) == 0, "PRIMARY state == ENABLED (0)");
    CHECK(cellVideoOutGetState(CELL_VIDEO_OUT_SECONDARY, 0, (CellVideoOutState*)(uintptr_t)st_ea) == CELL_OK,
          "cellVideoOutGetState(SECONDARY) succeeds");
    CHECK(vm_read8(st_ea + 0) == 1, "SECONDARY state == DISABLED (1)");
}

static void test_sync_lfqueue_audit(void)
{
    const u32 q_ea    = 0x2300;
    const u32 buf_ea  = 0x2400;
    const u32 in_ea   = 0x2500;
    const u32 out_ea  = 0x2540;
    const u32 dir_ea  = 0x2580;
    const u32 dep_ea  = 0x2584;
    const u32 sz_ea   = 0x2588;

    CHECK(cellSyncLFQueueInitialize((CellSyncLFQueue*)(uintptr_t)q_ea,
                                    (void*)(uintptr_t)buf_ea,
                                    16, 4, CELL_SYNC_LFQUEUE_DIR_POP, NULL) == CELL_OK,
          "cellSyncLFQueueInitialize succeeds");

    vm_write32(in_ea, 0x11223344u);
    CHECK(cellSyncLFQueuePush((CellSyncLFQueue*)(uintptr_t)q_ea, (const void*)(uintptr_t)in_ea) == CELL_OK,
          "cellSyncLFQueuePush succeeds");

    /* GetDirection, Depth, and Size must write BIG-ENDIAN guest u32s. */
    CHECK(cellSyncLFQueueGetDirection((const CellSyncLFQueue*)(uintptr_t)q_ea, (u32*)(uintptr_t)dir_ea) == CELL_OK,
          "cellSyncLFQueueGetDirection succeeds");
    CHECK(cellSyncLFQueueDepth((const CellSyncLFQueue*)(uintptr_t)q_ea, (u32*)(uintptr_t)dep_ea) == CELL_OK,
          "cellSyncLFQueueDepth succeeds");
    CHECK(cellSyncLFQueueSize((CellSyncLFQueue*)(uintptr_t)q_ea, (u32*)(uintptr_t)sz_ea) == CELL_OK,
          "cellSyncLFQueueSize succeeds");
    CHECK(vm_read32(dir_ea) == CELL_SYNC_LFQUEUE_DIR_POP, "LFQueueGetDirection writes BE u32");
    CHECK(vm_read32(dep_ea) == 4u, "LFQueueDepth writes BE u32");
    CHECK(vm_read32(sz_ea) == 1u, "LFQueueSize writes BE u32");

    CHECK(cellSyncLFQueuePop((CellSyncLFQueue*)(uintptr_t)q_ea, (void*)(uintptr_t)out_ea) == CELL_OK,
          "cellSyncLFQueuePop succeeds");
    CHECK(vm_read32(out_ea) == 0x11223344u, "LFQueuePop returns pushed payload");

    /* Guest-visible header matches Sony fw 4.93 libsync.sprx: BE size @+0x10,
     * depth @+0x14, u64 buffer EA @+0x18 (never a host pointer), dir @+0x24. */
    CHECK(sizeof(CellSyncLFQueue) == 128, "sizeof(CellSyncLFQueue) == 128");
    CHECK(vm_read32(q_ea + 0x10) == 16u, "LFQueue size is BE u32 @+0x10");
    CHECK(vm_read32(q_ea + 0x14) == 4u, "LFQueue depth is BE u32 @+0x14");
    CHECK(vm_read64(q_ea + 0x18) == (u64)buf_ea, "LFQueue buffer is BE u64 guest EA @+0x18");
    CHECK(vm_read32(q_ea + 0x24) == CELL_SYNC_LFQUEUE_DIR_POP, "LFQueue direction is BE u32 @+0x24");
    CHECK(vm_read32(q_ea + 0x00) == 0 && vm_read32(q_ea + 0x0C) == 0, "LFQueue +0x00..+0x0F zero after init");

    /* Sony: an unaligned queue -> CELL_SYNC_ERROR_ALIGN (0x80410110), NULL -> 0x80410111. */
    CHECK(cellSyncLFQueueInitialize((CellSyncLFQueue*)(uintptr_t)(q_ea + 4), (void*)(uintptr_t)buf_ea,
                                    16, 4, CELL_SYNC_LFQUEUE_DIR_POP, NULL) == (s32)0x80410110,
          "LFQueueInitialize(unaligned) -> CELL_SYNC_ERROR_ALIGN");
    CHECK(cellSyncLFQueueInitialize(NULL, (void*)(uintptr_t)buf_ea, 16, 4, 0, NULL) == (s32)0x80410111,
          "LFQueueInitialize(NULL) -> CELL_SYNC_ERROR_NULL_POINTER");
}

/* Round 9: the rest of the CellSyncLFQueue line and its argument checks,
 * as measured on firmware 4.93 libsync (libsre.sprx) with 0xAA/zero lines. */
static void test_sync_lfqueue_r9(void)
{
    const u32 buf_ea = 0xC000;   /* 16-aligned, 256 bytes */
    const u32 sig_ea = 0xC100;
    const u32 out_ea = 0xC180;
    const u32 q0 = 0xC200, q2 = 0xC280, q3 = 0xC300, qd = 0xC380, qm = 0xC400, qe = 0xC480;
#define LFQ(ea) ((CellSyncLFQueue*)(uintptr_t)(ea))
#define LFQBUF(ea) ((void*)(uintptr_t)(ea))

    /* Initialize leaves the data buffer alone. */
    memset(s_guest_mem + buf_ea, 0xAA, 256);
    CHECK(cellSyncLFQueueInitialize(LFQ(q0), LFQBUF(buf_ea), 16, 8, 0, NULL) == CELL_OK,
          "LFQ r9: dir 0 init");
    CHECK(s_guest_mem[buf_ea] == 0xAA && s_guest_mem[buf_ea + 127] == 0xAA,
          "LFQ r9: Initialize does not clear the data buffer");
    CHECK(vm_read32(q0 + 0x20) == 0xFFFFFFFFu && vm_read32(q0 + 0x28) == 0 &&
          vm_read32(q0 + 0x2C) == 2u && vm_read64(q0 + 0x18) == (u64)buf_ea,
          "LFQ r9: dir 0 line +0x20=FFFFFFFF +0x28=0 +0x2C=2, buffer EA as given");

    CHECK(cellSyncLFQueueInitialize(LFQ(q2), LFQBUF(buf_ea), 16, 8, 2, LFQBUF(sig_ea)) == CELL_OK,
          "LFQ r9: dir 2 init with eaSignal");
    CHECK(vm_read64(q2 + 0x70) == (u64)sig_ea && vm_read32(q2 + 0x24) == 2u &&
          vm_read32(q2 + 0x30) == 0 && vm_read32(q2 + 0x50) == 0,
          "LFQ r9: dir 2 eaSignal BE u64 @+0x70, +0x30/+0x50 zero");

    CHECK(cellSyncLFQueueInitialize(LFQ(q3), LFQBUF(buf_ea), 16, 8, 3, NULL) == CELL_OK,
          "LFQ r9: dir 3 init");
    CHECK(vm_read64(q3 + 0x18) == ((u64)buf_ea | 1u) && vm_read32(q3 + 0x20) == 0xFFFF0000u &&
          vm_read32(q3 + 0x28) == 0xFFFFFFFFu && vm_read32(q3 + 0x2C) == 2u &&
          vm_read32(q3 + 0x30) == 0xFFFF0000u && vm_read32(q3 + 0x50) == 0xFFFF0000u,
          "LFQ r9: dir 3 line (buffer|1, +0x20=FFFF0000, +0x28=FFFFFFFF, +0x30/+0x50=FFFF0000)");
    CHECK(cellSyncLFQueueInitialize(LFQ(q3), LFQBUF(buf_ea), 16, 8, 3, NULL) == (s32)CELL_SYNC_ERROR_INVAL,
          "LFQ r9: dir 3 re-init with the same args -> INVAL");
    vm_write32(out_ea, 0x5A5A5A5Au);
    CHECK(cellSyncLFQueuePush(LFQ(q3), LFQBUF(out_ea)) == CELL_OK &&
          vm_read32(buf_ea) == 0x5A5A5A5Au, "LFQ r9: dir 3 push lands at the buffer, bit 0 masked");

    /* Re-init of an initialised line: same args OK, any change INVAL. */
    CHECK(cellSyncLFQueueInitialize(LFQ(q0), LFQBUF(buf_ea), 16, 8, 0, NULL) == CELL_OK,
          "LFQ r9: re-init with the same args -> OK");
    CHECK(cellSyncLFQueueInitialize(LFQ(q0), LFQBUF(buf_ea), 16, 4, 0, NULL) == (s32)CELL_SYNC_ERROR_INVAL &&
          cellSyncLFQueueInitialize(LFQ(q0), LFQBUF(buf_ea), 16, 8, 1, NULL) == (s32)CELL_SYNC_ERROR_INVAL &&
          cellSyncLFQueueInitialize(LFQ(q0), LFQBUF(buf_ea + 16), 16, 8, 0, NULL) == (s32)CELL_SYNC_ERROR_INVAL &&
          cellSyncLFQueueInitialize(LFQ(q0), LFQBUF(buf_ea), 32, 8, 0, NULL) == (s32)CELL_SYNC_ERROR_INVAL &&
          cellSyncLFQueueInitialize(LFQ(q0), LFQBUF(buf_ea), 16, 8, 0, LFQBUF(sig_ea)) == (s32)CELL_SYNC_ERROR_INVAL,
          "LFQ r9: re-init with a different depth/dir/buffer/size/eaSignal -> INVAL");

    /* A non-zero line without the +0x2C marker -> STAT and untouched; a line
     * with only the marker compares (and differs) -> INVAL. */
    memset(s_guest_mem + qd, 0, 128);
    vm_write32(qd + 0x40, 1);
    CHECK(cellSyncLFQueueInitialize(LFQ(qd), LFQBUF(buf_ea), 16, 8, 1, NULL) == (s32)CELL_SYNC_ERROR_STAT &&
          vm_read32(qd + 0x10) == 0, "LFQ r9: dirty line -> STAT, header untouched");
    memset(s_guest_mem + qm, 0, 128);
    vm_write32(qm + 0x2C, 2);
    CHECK(cellSyncLFQueueInitialize(LFQ(qm), LFQBUF(buf_ea), 16, 8, 1, NULL) == (s32)CELL_SYNC_ERROR_INVAL,
          "LFQ r9: line with only +0x2C=2 -> INVAL");

    /* Argument checks. */
    memset(s_guest_mem + qe, 0, 128);
    CHECK(cellSyncLFQueueInitialize(LFQ(qe), NULL, 16, 8, 1, NULL) == (s32)CELL_SYNC_ERROR_NULL_POINTER,
          "LFQ r9: NULL buffer -> NULL_POINTER");
    CHECK(cellSyncLFQueueInitialize(LFQ(qe), LFQBUF(buf_ea + 4), 16, 8, 1, NULL) == (s32)CELL_SYNC_ERROR_ALIGN,
          "LFQ r9: buffer+4 -> ALIGN");
    CHECK(cellSyncLFQueueInitialize(LFQ(qe), LFQBUF(buf_ea), 17, 8, 1, NULL) == (s32)CELL_SYNC_ERROR_INVAL &&
          cellSyncLFQueueInitialize(LFQ(qe), LFQBUF(buf_ea), 4, 8, 1, NULL) == (s32)CELL_SYNC_ERROR_INVAL &&
          cellSyncLFQueueInitialize(LFQ(qe), LFQBUF(buf_ea), 0x4010, 1, 1, NULL) == (s32)CELL_SYNC_ERROR_INVAL &&
          cellSyncLFQueueInitialize(LFQ(qe), LFQBUF(buf_ea), 16, 0, 1, NULL) == (s32)CELL_SYNC_ERROR_INVAL &&
          cellSyncLFQueueInitialize(LFQ(qe), LFQBUF(buf_ea), 0, 0x8000, 1, NULL) == (s32)CELL_SYNC_ERROR_INVAL &&
          cellSyncLFQueueInitialize(LFQ(qe), LFQBUF(buf_ea), 16, 8, 4, NULL) == (s32)CELL_SYNC_ERROR_INVAL,
          "LFQ r9: size 17/4/0x4010, depth 0/0x8000, dir 4 -> INVAL");
    CHECK(vm_read32(qe + 0x2C) == 0, "LFQ r9: rejected args leave the line zero");
    CHECK(cellSyncLFQueueInitialize(LFQ(qe), LFQBUF(buf_ea), 0, 0x7FFF, 1, NULL) == CELL_OK,
          "LFQ r9: size 0, depth 0x7FFF accepted");

    /* Getters: entry size; NULL -> NULL_POINTER; queue+4 -> ALIGN. */
    CHECK(cellSyncLFQueueGetEntrySize(LFQ(q2), (u32*)(uintptr_t)out_ea) == CELL_OK &&
          vm_read32(out_ea) == 16u, "LFQ r9: GetEntrySize writes BE 16");
    CHECK(cellSyncLFQueueGetEntrySize(NULL, (u32*)(uintptr_t)out_ea) == (s32)CELL_SYNC_ERROR_NULL_POINTER &&
          cellSyncLFQueueGetEntrySize(LFQ(q2), NULL) == (s32)CELL_SYNC_ERROR_NULL_POINTER &&
          cellSyncLFQueueGetEntrySize(LFQ(q2 + 4), (u32*)(uintptr_t)out_ea) == (s32)CELL_SYNC_ERROR_ALIGN,
          "LFQ r9: GetEntrySize NULL/unaligned");
    CHECK(cellSyncLFQueueGetDirection(LFQ(q2 + 4), (u32*)(uintptr_t)out_ea) == (s32)CELL_SYNC_ERROR_ALIGN &&
          cellSyncLFQueueDepth(LFQ(q2 + 4), (u32*)(uintptr_t)out_ea) == (s32)CELL_SYNC_ERROR_ALIGN &&
          cellSyncLFQueueSize(LFQ(q2 + 4), (u32*)(uintptr_t)out_ea) == (s32)CELL_SYNC_ERROR_ALIGN &&
          cellSyncLFQueueClear(LFQ(q2 + 4)) == (s32)CELL_SYNC_ERROR_ALIGN,
          "LFQ r9: GetDirection/Depth/Size/Clear on queue+4 -> ALIGN");
    CHECK(cellSyncLFQueueGetDirection(LFQ(q2), NULL) == (s32)CELL_SYNC_ERROR_NULL_POINTER &&
          cellSyncLFQueueDepth(LFQ(q2), NULL) == (s32)CELL_SYNC_ERROR_NULL_POINTER &&
          cellSyncLFQueueSize(LFQ(q2), NULL) == (s32)CELL_SYNC_ERROR_NULL_POINTER &&
          cellSyncLFQueueClear(NULL) == (s32)CELL_SYNC_ERROR_NULL_POINTER,
          "LFQ r9: getters/Clear NULL -> NULL_POINTER");
#undef LFQ
#undef LFQBUF
}

/* Round 9: CellSpursJobQueueAttribute as firmware 4.93 libspurs_jq.sprx
 * writes it (0xAA-filled buffer; the game's RPCS3 trace writes the same
 * 16 bytes at +0x04). */
static void test_spurs_jq_attr_r9(void)
{
    const u32 a = 0xC600;
#define JQA ((CellSpursJobQueueAttribute*)(uintptr_t)a)
    memset(s_guest_mem + a, 0xAA, 0x40);
    CHECK(cellSpursJobQueueAttributeInitialize(JQA) == CELL_OK, "JQ attr r9: Initialize");
    CHECK(vm_read32(a + 0x00) == 0xAAAAAAAAu && vm_read32(a + 0x04) == 4u &&
          vm_read32(a + 0x08) == 0x100u && vm_read32(a + 0x0C) == 0 &&
          vm_read32(a + 0x10) == 0xFFu && vm_read32(a + 0x14) == 0xAAAAAAAAu,
          "JQ attr r9: +0x00 untouched, maxGrab 4, maxSizeJobDescriptor 0x100, flags 0, maxNumJobsOnASpu 0xFF");
    CHECK(cellSpursJobQueueAttributeInitialize((CellSpursJobQueueAttribute*)(uintptr_t)(a + 0x24)) == CELL_OK,
          "JQ attr r9: Initialize does not check alignment");

    CHECK(cellSpursJobQueueAttributeSetMaxGrab(JQA, 16) == CELL_OK && vm_read32(a + 4) == 16u,
          "JQ attr r9: SetMaxGrab(16)");
    CHECK(cellSpursJobQueueAttributeSetMaxGrab(JQA, 0) == (s32)CELL_SPURS_JQ_ERROR_INVAL &&
          cellSpursJobQueueAttributeSetMaxGrab(JQA, 17) == (s32)CELL_SPURS_JQ_ERROR_INVAL &&
          vm_read32(a + 4) == 16u, "JQ attr r9: SetMaxGrab 0/17 -> INVAL, unchanged");

    CHECK(cellSpursJobQueueAttributeSetSubmitWithEntryLock(JQA, 2) == CELL_OK &&
          cellSpursJobQueueAttributeSetDoBusyWaiting(JQA, 1) == CELL_OK &&
          cellSpursJobQueueAttributeSetIsHaltOnError(JQA, 0x1FF) == CELL_OK &&
          cellSpursJobQueueAttributeSetIsJobTypeMemoryCheck(JQA, 3) == CELL_OK &&
          vm_read32(a + 0x0C) == 0x0201FF03u,
          "JQ attr r9: flag setters store the low byte at +0x0C..+0x0F");

    CHECK(cellSpursJobQueueAttributeSetMaxSizeJobDescriptor(JQA, 0x380) == CELL_OK && vm_read32(a + 8) == 0x380u,
          "JQ attr r9: SetMaxSizeJobDescriptor(0x380)");
    CHECK(cellSpursJobQueueAttributeSetMaxSizeJobDescriptor(JQA, 0xC0) == (s32)CELL_SPURS_JQ_ERROR_INVAL &&
          cellSpursJobQueueAttributeSetMaxSizeJobDescriptor(JQA, 0x140) == (s32)CELL_SPURS_JQ_ERROR_INVAL &&
          cellSpursJobQueueAttributeSetMaxSizeJobDescriptor(JQA, 0x400) == (s32)CELL_SPURS_JQ_ERROR_INVAL &&
          vm_read32(a + 8) == 0x380u, "JQ attr r9: SetMaxSizeJobDescriptor 0xC0/0x140/0x400 -> INVAL");

    CHECK(cellSpursJobQueueAttributeSetGrabParameters(JQA, 2, 7) == CELL_OK &&
          vm_read32(a + 0x10) == 2u && vm_read32(a + 0x04) == 7u,
          "JQ attr r9: SetGrabParameters(maxNumJobsOnASpu=2, maxGrab=7)");
    CHECK(cellSpursJobQueueAttributeSetGrabParameters(JQA, 0, 1) == CELL_OK && vm_read32(a + 0x10) == 0,
          "JQ attr r9: SetGrabParameters accepts maxNumJobsOnASpu 0");
    CHECK(cellSpursJobQueueAttributeSetGrabParameters(JQA, 0x100, 1) == (s32)CELL_SPURS_JQ_ERROR_INVAL &&
          cellSpursJobQueueAttributeSetGrabParameters(JQA, 1, 0) == (s32)CELL_SPURS_JQ_ERROR_INVAL &&
          cellSpursJobQueueAttributeSetGrabParameters(JQA, 1, 17) == (s32)CELL_SPURS_JQ_ERROR_INVAL &&
          vm_read32(a + 0x10) == 0 && vm_read32(a + 0x04) == 1u,
          "JQ attr r9: SetGrabParameters 0x100/maxGrab 0/17 -> INVAL, unchanged");

    CHECK(cellSpursJobQueueAttributeSetDoBusyWaiting(NULL, 1) == (s32)CELL_SPURS_JQ_ERROR_NULL_POINTER &&
          cellSpursJobQueueAttributeSetMaxSizeJobDescriptor(NULL, 0x100) == (s32)CELL_SPURS_JQ_ERROR_NULL_POINTER &&
          cellSpursJobQueueAttributeSetGrabParameters(NULL, 1, 1) == (s32)CELL_SPURS_JQ_ERROR_NULL_POINTER,
          "JQ attr r9: setters NULL -> 0x80410A11");
#undef JQA
}

static void test_sync_barrier_rwm_audit(void)
{
    /* 1. CellSyncBarrier: exact 4-byte BE state machine {u16 value, u16 count}
     *    matching Sony libsre.sprx (verified live in RPCS3). */
    const u32 bar_ea = 0x2900;
    CHECK(sizeof(CellSyncBarrier) == 4, "sizeof(CellSyncBarrier) == 4");
    memset(s_guest_mem + bar_ea, 0xAA, 16);

    CHECK(cellSyncBarrierInitialize(NULL, 3) == (s32)CELL_SYNC_ERROR_NULL_POINTER,
          "BarrierInitialize(NULL) -> NULL_POINTER");
    CHECK(cellSyncBarrierInitialize((CellSyncBarrier*)(uintptr_t)(bar_ea + 2), 3) == (s32)CELL_SYNC_ERROR_ALIGN,
          "BarrierInitialize(unaligned) -> ALIGN");
    CHECK(cellSyncBarrierInitialize((CellSyncBarrier*)(uintptr_t)bar_ea, 0) == (s32)CELL_SYNC_ERROR_INVAL,
          "BarrierInitialize(count=0) -> INVAL");

    CHECK(cellSyncBarrierInitialize((CellSyncBarrier*)(uintptr_t)bar_ea, 3) == CELL_OK,
          "BarrierInitialize(3) succeeds");
    CHECK(vm_read32(bar_ea) == 0x00000003u, "Barrier init writes BE 0x00000003");
    CHECK(vm_read32(bar_ea + 4) == 0xAAAAAAAAu && vm_read32(bar_ea + 8) == 0xAAAAAAAAu,
          "BarrierInitialize does not overflow past 4 bytes");

    CHECK(cellSyncBarrierNotify((CellSyncBarrier*)(uintptr_t)bar_ea) == CELL_OK, "BarrierNotify #1");
    CHECK(vm_read32(bar_ea) == 0x00010003u, "Barrier after 1st notify == BE 0x00010003");
    CHECK(cellSyncBarrierTryWait((CellSyncBarrier*)(uintptr_t)bar_ea) == (s32)CELL_SYNC_ERROR_BUSY,
          "BarrierTryWait before count reached -> BUSY");

    CHECK(cellSyncBarrierNotify((CellSyncBarrier*)(uintptr_t)bar_ea) == CELL_OK, "BarrierNotify #2");
    CHECK(cellSyncBarrierNotify((CellSyncBarrier*)(uintptr_t)bar_ea) == CELL_OK, "BarrierNotify #3");
    CHECK(vm_read32(bar_ea) == 0x80030003u, "Barrier after 3rd notify enters drain phase 0x80030003");
    CHECK(cellSyncBarrierTryNotify((CellSyncBarrier*)(uintptr_t)bar_ea) == (s32)CELL_SYNC_ERROR_BUSY,
          "BarrierTryNotify during drain phase -> BUSY");

    CHECK(cellSyncBarrierTryWait((CellSyncBarrier*)(uintptr_t)bar_ea) == CELL_OK, "BarrierTryWait #1");
    CHECK(vm_read32(bar_ea) == 0x80020003u, "Barrier after 1st wait == BE 0x80020003");
    CHECK(cellSyncBarrierTryWait((CellSyncBarrier*)(uintptr_t)bar_ea) == CELL_OK, "BarrierTryWait #2");
    CHECK(cellSyncBarrierTryWait((CellSyncBarrier*)(uintptr_t)bar_ea) == CELL_OK, "BarrierTryWait #3");
    CHECK(vm_read32(bar_ea) == 0x00000003u, "Barrier resets to 0x00000003 after final waiter");

    /* 2. CellSyncRwm: exact 16-byte BE layout {u16 rdr, u16 wrt, u32 size, u64 ea_buf} */
    const u32 rwm_ea = 0x2A00; /* 16-byte aligned */
    const u32 buf_ea = 0x2B00; /* 128-byte aligned */
    const u32 src_ea = 0x2C00;
    const u32 dst_ea = 0x2D00;
    CHECK(sizeof(CellSyncRwm) == 16, "sizeof(CellSyncRwm) == 16");
    memset(s_guest_mem + rwm_ea, 0xAA, 32);

    CHECK(cellSyncRwmInitialize((CellSyncRwm*)(uintptr_t)rwm_ea, (void*)(uintptr_t)buf_ea, 16)
          == (s32)CELL_SYNC_ERROR_INVAL, "RwmInitialize(size=16) rejects non-128 multiple");
    CHECK(cellSyncRwmInitialize((CellSyncRwm*)(uintptr_t)rwm_ea, (void*)(uintptr_t)buf_ea, 128) == CELL_OK,
          "RwmInitialize(size=128) succeeds");
    CHECK(vm_read32(rwm_ea + 0) == 0u, "Rwm ctrl == 0");
    CHECK(vm_read32(rwm_ea + 4) == 128u, "Rwm size == BE 128");
    CHECK(vm_read64(rwm_ea + 8) == (u64)buf_ea, "Rwm buffer EA stored as BE u64 guest EA (no host pointer)");
    CHECK(vm_read32(rwm_ea + 16) == 0xAAAAAAAAu, "RwmInitialize does not overflow past 16 bytes");

    memset(s_guest_mem + src_ea, 0x5A, 128);
    memset(s_guest_mem + dst_ea, 0x00, 128);
    CHECK(cellSyncRwmTryWrite((CellSyncRwm*)(uintptr_t)rwm_ea, (const void*)(uintptr_t)src_ea) == CELL_OK,
          "RwmTryWrite succeeds");
    CHECK(cellSyncRwmTryRead((CellSyncRwm*)(uintptr_t)rwm_ea, (void*)(uintptr_t)dst_ea) == CELL_OK,
          "RwmTryRead succeeds");
    CHECK(s_guest_mem[dst_ea] == 0x5A && s_guest_mem[dst_ea + 127] == 0x5A,
          "Rwm TryWrite -> TryRead roundtrips 128 bytes");
}

static void test_device_info_layouts_audit(void)
{
    /* 1. CellVideoOutDeviceInfo (288 bytes = 0x120, colorInfo @+0x0C, availableModes @+0x20) */
    const u32 vinfo_ea = 0x3000;
    CHECK(sizeof(CellVideoOutDeviceInfo) == 0x120, "sizeof(CellVideoOutDeviceInfo) == 0x120");
    memset(s_guest_mem + vinfo_ea, 0xAA, 0x130);
    CHECK(cellVideoOutGetDeviceInfo(CELL_VIDEO_OUT_PRIMARY, 0,
                                    (CellVideoOutDeviceInfo*)(uintptr_t)vinfo_ea) == CELL_OK,
          "cellVideoOutGetDeviceInfo(PRIMARY) succeeds");
    CHECK(vm_read8(vinfo_ea + 0x00) == 1, "VideoOutDeviceInfo.portType == HDMI (1)");
    CHECK(vm_read16(vinfo_ea + 0x02) == 100, "VideoOutDeviceInfo.latency == BE 100");
    CHECK(vm_read8(vinfo_ea + 0x04) == 4, "VideoOutDeviceInfo.availableModeCount == 4");
    CHECK(vm_read8(vinfo_ea + 0x05) == 1, "VideoOutDeviceInfo.state == AVAILABLE (1)");
    CHECK(vm_read32(vinfo_ea + 0x1C) == 100, "VideoOutDeviceInfo.colorInfo.gamma == BE 100 @+0x1C");
    CHECK(vm_read8(vinfo_ea + 0x20) == CELL_VIDEO_OUT_RESOLUTION_480,
          "VideoOutDeviceInfo.availableModes[0] starts at +0x20");
    CHECK(vm_read16(vinfo_ea + 0x26) == 0x0005u,
          "VideoOutDeviceInfo.availableModes[0].refreshRates == BE 0x0005");

    /* 2. CellAudioOutDeviceInfo (136 bytes = 0x88, latency @+0x06, 8-byte modes @+0x08) */
    const u32 ainfo_ea = 0x3200;
    CHECK(sizeof(CellAudioOutSoundMode) == 8, "sizeof(CellAudioOutSoundMode) == 8");
    CHECK(sizeof(CellAudioOutDeviceInfo) == 0x88, "sizeof(CellAudioOutDeviceInfo) == 0x88");
    memset(s_guest_mem + ainfo_ea, 0xAA, 0x90);
    CHECK(cellAudioOutGetDeviceInfo(CELL_AUDIO_OUT_PRIMARY, 0,
                                    (CellAudioOutDeviceInfo*)(uintptr_t)ainfo_ea) == CELL_OK,
          "cellAudioOutGetDeviceInfo(PRIMARY) succeeds");
    CHECK(vm_read8(ainfo_ea + 0x01) == 3, "AudioOutDeviceInfo.availableModeCount == 3");
    CHECK(vm_read8(ainfo_ea + 0x02) == 1, "AudioOutDeviceInfo.state == AVAILABLE (1)");
    CHECK(vm_read16(ainfo_ea + 0x06) == 13, "AudioOutDeviceInfo.latency == BE 13 @+0x06");
    CHECK(vm_read8(ainfo_ea + 0x08) == CELL_AUDIO_OUT_CODING_TYPE_LPCM &&
          vm_read8(ainfo_ea + 0x09) == CELL_AUDIO_OUT_CHNUM_2 &&
          vm_read32(ainfo_ea + 0x0C) == CELL_AUDIO_OUT_SPEAKER_LAYOUT_2CH,
          "AudioOutDeviceInfo.availableModes[0] @+0x08 with BE layout @+0x0C");
    CHECK(vm_read8(ainfo_ea + 0x11) == CELL_AUDIO_OUT_CHNUM_6 &&
          vm_read32(ainfo_ea + 0x14) == CELL_AUDIO_OUT_SPEAKER_LAYOUT_6CH_LREClr,
          "AudioOutDeviceInfo.availableModes[1] @+0x10 with BE 6ch layout @+0x14");
    CHECK(vm_read8(ainfo_ea + 0x19) == CELL_AUDIO_OUT_CHNUM_8 &&
          vm_read32(ainfo_ea + 0x1C) == CELL_AUDIO_OUT_SPEAKER_LAYOUT_8CH_LREClrxy,
          "AudioOutDeviceInfo.availableModes[2] @+0x18 with BE 8ch layout @+0x1C");
}

static void test_pamf_audit(void)
{
    /* 1. Uninitialized reader must not NULL-dereference pamfAddr. */
    const u32 uninit_r = 0x2600;
    const u32 ts_ea    = 0x2640;
    const u32 nep_ea   = 0x2648;
    const u32 ep_ea    = 0x2650;
    CHECK((u32)cellPamfReaderGetPresentationStartTime((CellPamfReader*)(uintptr_t)uninit_r,
                                                      (u64*)(uintptr_t)ts_ea) == CELL_PAMF_ERROR_INVALID_ARG,
          "Pamf GetPresentationStartTime(uninit) returns INVALID_ARG");
    CHECK((u32)cellPamfReaderGetPresentationEndTime((CellPamfReader*)(uintptr_t)uninit_r,
                                                    (u64*)(uintptr_t)ts_ea) == CELL_PAMF_ERROR_INVALID_ARG,
          "Pamf GetPresentationEndTime(uninit) returns INVALID_ARG");
    CHECK(cellPamfReaderGetMuxRateBound((CellPamfReader*)(uintptr_t)uninit_r) == 0,
          "Pamf GetMuxRateBound(uninit) returns 0");
    CHECK((u32)cellPamfReaderGetNumberOfEp((CellPamfReader*)(uintptr_t)uninit_r,
                                           (s32*)(uintptr_t)nep_ea) == CELL_PAMF_ERROR_INVALID_ARG,
          "Pamf GetNumberOfEp(uninit) returns INVALID_ARG");
    CHECK((u32)cellPamfReaderGetEp((CellPamfReader*)(uintptr_t)uninit_r, 0,
                                   (CellPamfEp*)(uintptr_t)ep_ea) == CELL_PAMF_ERROR_INVALID_ARG,
          "Pamf GetEp(uninit) returns INVALID_ARG");

    /* 2. cellPamfStreamTypeToEsFilterId translates guest EA safely. */
    const u32 flt_ea = 0x2660;
    vm_write32(flt_ea, 0);
    CHECK(cellPamfStreamTypeToEsFilterId(CELL_PAMF_STREAM_TYPE_AVC, 2, (void*)(uintptr_t)flt_ea) == CELL_OK,
          "cellPamfStreamTypeToEsFilterId succeeds with guest EA");
    CHECK(vm_read8(flt_ea + 0) == CELL_PAMF_STREAM_TYPE_AVC && vm_read8(flt_ea + 1) == 2,
          "cellPamfStreamTypeToEsFilterId writes guest memory");

    /* 3. cellPamfReaderGetStreamInfo writes big-endian u16/u32 fields. */
    const u32 pamf_ea = 0x2700;
    const u32 r_ea    = 0x2800;
    const u32 info_ea = 0x2840;
    memset(s_guest_mem + pamf_ea, 0, 0x80);
    vm_write32(pamf_ea + 0x00, CELL_PAMF_MAGIC);
    vm_write32(pamf_ea + 0x04, CELL_PAMF_VERSION);
    vm_write32(pamf_ea + 0x08, 0x80);
    vm_write32(pamf_ea + 0x0C, 0x1000);
    vm_write32(pamf_ea + 0x10, 0x30); /* streamTableOffset */
    vm_write16(pamf_ea + 0x14, 1);    /* numStreams = 1 */
    /* Stream 0: rawType=1 (AVC), 1280x720 */
    vm_write8 (pamf_ea + 0x30 + 0, 1);    /* AVC */
    vm_write8 (pamf_ea + 0x30 + 2, 100);  /* High profile */
    vm_write8 (pamf_ea + 0x30 + 3, 41);   /* level 4.1 */
    vm_write16(pamf_ea + 0x30 + 6, 1);    /* sarWidth */
    vm_write16(pamf_ea + 0x30 + 8, 1);    /* sarHeight */
    vm_write16(pamf_ea + 0x30 + 14, 1280);
    vm_write16(pamf_ea + 0x30 + 16, 720);
    CHECK(cellPamfReaderInitialize((CellPamfReader*)(uintptr_t)r_ea,
                                   (void*)(uintptr_t)pamf_ea, 0x80, 0) == CELL_OK,
          "cellPamfReaderInitialize succeeds");
    CHECK(cellPamfReaderGetStreamInfo((CellPamfReader*)(uintptr_t)r_ea,
                                      (void*)(uintptr_t)info_ea, sizeof(CellPamfAvcInfo)) == CELL_OK,
          "cellPamfReaderGetStreamInfo(AVC) succeeds");
    CHECK(vm_read16(info_ea + 2) == 1280 && vm_read16(info_ea + 4) == 720,
          "CellPamfAvcInfo horizontalSize/verticalSize written big-endian");
}

static void test_sync2_daisy_userinfo_audit(void)
{
    /* 1. cellSync2: error base 0x80410C00, guest EAs, BE attributes, zero host pointers in guest mem. */
    const u32 mattr_ea = 0x3400;
    const u32 mtx_ea   = 0x3480;
    const u32 cattr_ea = 0x3500;
    const u32 cnd_ea   = 0x3580;
    const u32 sattr_ea = 0x3600;
    const u32 sem_ea   = 0x3680;
    const u32 sval_ea  = 0x3984;
    const u32 qattr_ea = 0x3700;
    const u32 q_ea     = 0x3780;
    const u32 qbuf_ea  = 0x3880;
    const u32 qin_ea   = 0x3900;
    const u32 qout_ea  = 0x3940;
    const u32 qsz_ea   = 0x3980;

    CHECK(sizeof(CellSync2MutexAttribute) == 128 &&
          sizeof(CellSync2CondAttribute) == 128 &&
          sizeof(CellSync2SemaphoreAttribute) == 128 &&
          sizeof(CellSync2QueueAttribute) == 128,
          "all 4 CellSync2*Attribute structs are 128 bytes");

    CHECK((u32)cellSync2MutexAttributeInitialize(NULL) == 0x80410C11u,
          "cellSync2MutexAttributeInitialize(NULL) == 0x80410C11");
    CHECK(cellSync2MutexAttributeInitialize((CellSync2MutexAttribute*)(uintptr_t)mattr_ea) == CELL_OK,
          "cellSync2MutexAttributeInitialize succeeds");
    CHECK(vm_read16(mattr_ea + 4) == 0x010Fu && vm_read16(mattr_ea + 6) == 15,
          "CellSync2MutexAttribute writes BE threadTypes=0x010F and maxWaiters=15");
    CHECK(cellSync2MutexInit((CellSync2Mutex*)(uintptr_t)mtx_ea,
                             (const CellSync2MutexAttribute*)(uintptr_t)mattr_ea) == CELL_OK,
          "cellSync2MutexInit succeeds");
    CHECK(cellSync2MutexTryLock((CellSync2Mutex*)(uintptr_t)mtx_ea) == CELL_OK,
          "cellSync2MutexTryLock succeeds");
    CHECK(cellSync2MutexUnlock((CellSync2Mutex*)(uintptr_t)mtx_ea) == CELL_OK,
          "cellSync2MutexUnlock succeeds");

    CHECK(cellSync2CondAttributeInitialize((CellSync2CondAttribute*)(uintptr_t)cattr_ea) == CELL_OK,
          "cellSync2CondAttributeInitialize succeeds");
    CHECK(vm_read16(cattr_ea + 4) == 15, "CellSync2CondAttribute writes BE maxWaiters=15");
    CHECK(cellSync2CondInit((CellSync2Cond*)(uintptr_t)cnd_ea,
                            (CellSync2Mutex*)(uintptr_t)mtx_ea,
                            (const CellSync2CondAttribute*)(uintptr_t)cattr_ea) == CELL_OK,
          "cellSync2CondInit succeeds");
    CHECK(cellSync2CondSignal((CellSync2Cond*)(uintptr_t)cnd_ea) == CELL_OK,
          "cellSync2CondSignal succeeds");

    CHECK(cellSync2SemaphoreAttributeInitialize((CellSync2SemaphoreAttribute*)(uintptr_t)sattr_ea) == CELL_OK,
          "cellSync2SemaphoreAttributeInitialize succeeds");
    CHECK(vm_read16(sattr_ea + 6) == 1, "CellSync2SemaphoreAttribute writes BE maxWaiters=1");
    CHECK(cellSync2SemaphoreInit((CellSync2Semaphore*)(uintptr_t)sem_ea, 2,
                                 (const CellSync2SemaphoreAttribute*)(uintptr_t)sattr_ea) == CELL_OK,
          "cellSync2SemaphoreInit(2) succeeds");
    CHECK(cellSync2SemaphoreTryAcquire((CellSync2Semaphore*)(uintptr_t)sem_ea, 1) == CELL_OK,
          "cellSync2SemaphoreTryAcquire(1) succeeds");
    CHECK(cellSync2SemaphoreGetValue((const CellSync2Semaphore*)(uintptr_t)sem_ea,
                                     (s32*)(uintptr_t)sval_ea) == CELL_OK,
          "cellSync2SemaphoreGetValue succeeds");
    CHECK((s32)vm_read32(sval_ea) == 1, "cellSync2SemaphoreGetValue writes BE 1");
    CHECK(cellSync2SemaphoreRelease((CellSync2Semaphore*)(uintptr_t)sem_ea, 1) == CELL_OK,
          "cellSync2SemaphoreRelease(1) succeeds");

    CHECK(cellSync2QueueAttributeInitialize((CellSync2QueueAttribute*)(uintptr_t)qattr_ea) == CELL_OK,
          "cellSync2QueueAttributeInitialize succeeds");
    CHECK(vm_read32(qattr_ea + 8) == 16 && vm_read32(qattr_ea + 12) == 1024,
          "CellSync2QueueAttribute writes BE elementSize=16, depth=1024");
    vm_write32(qattr_ea + 12, 4); /* depth = 4 */
    CHECK(cellSync2QueueInit((CellSync2Queue*)(uintptr_t)q_ea, (void*)(uintptr_t)qbuf_ea,
                             16, 4, (const CellSync2QueueAttribute*)(uintptr_t)qattr_ea) == CELL_OK,
          "cellSync2QueueInit succeeds");
    vm_write32(qin_ea, 0xCAFEBABEu);
    CHECK(cellSync2QueueTryPush((CellSync2Queue*)(uintptr_t)q_ea, (const void*)(uintptr_t)qin_ea) == CELL_OK,
          "cellSync2QueueTryPush succeeds");
    CHECK(cellSync2QueueSize((const CellSync2Queue*)(uintptr_t)q_ea, (u32*)(uintptr_t)qsz_ea) == CELL_OK,
          "cellSync2QueueSize succeeds");
    CHECK(vm_read32(qsz_ea) == 1, "cellSync2QueueSize writes BE 1");
    CHECK(cellSync2QueueTryPop((CellSync2Queue*)(uintptr_t)q_ea, (void*)(uintptr_t)qout_ea) == CELL_OK,
          "cellSync2QueueTryPop succeeds");
    CHECK(vm_read32(qout_ea) == 0xCAFEBABEu, "cellSync2QueueTryPop roundtrips payload");

    /* 2. cellDaisy: no double-GUEST_PTR crash, BE slot handles across slots 0 & 1. */
    const u32 dattr_ea = 0x3A00;
    const u32 p0_ea    = 0x3A40;
    const u32 p1_ea    = 0x3A44;
    const u32 din_ea   = 0x3A60;
    const u32 dout_ea  = 0x3A80;
    const u32 dcnt_ea  = 0x3AA0;
    const u32 dfree_ea = 0x3AA4;
    CHECK(cellDaisyPipeAttributeInitialize((CellDaisyPipeAttribute*)(uintptr_t)dattr_ea,
                                           CELL_DAISY_DIRECTION_PPU_TO_SPU, 16, 4) == CELL_OK,
          "cellDaisyPipeAttributeInitialize succeeds");
    CHECK(vm_read32(dattr_ea + 0) == CELL_DAISY_DIRECTION_PPU_TO_SPU &&
          vm_read32(dattr_ea + 4) == 16 && vm_read32(dattr_ea + 8) == 4,
          "CellDaisyPipeAttribute writes BE direction, entrySize=16, depth=4");
    CHECK(cellDaisyCreatePipe(NULL, (CellDaisyPipe*)(uintptr_t)p0_ea,
                              (const CellDaisyPipeAttribute*)(uintptr_t)dattr_ea, NULL, 0) == CELL_OK,
          "cellDaisyCreatePipe slot 0 succeeds");
    CHECK(cellDaisyCreatePipe(NULL, (CellDaisyPipe*)(uintptr_t)p1_ea,
                              (const CellDaisyPipeAttribute*)(uintptr_t)dattr_ea, NULL, 0) == CELL_OK,
          "cellDaisyCreatePipe slot 1 succeeds");
    CHECK(vm_read32(p1_ea) == 1u, "cellDaisyCreatePipe writes BE slot 1");
    vm_write32(din_ea, 0xDEADC0DEu);
    CHECK(cellDaisyPipePush((CellDaisyPipe*)(uintptr_t)p1_ea, (const void*)(uintptr_t)din_ea) == CELL_OK,
          "cellDaisyPipePush on slot 1 succeeds");
    CHECK(cellDaisyPipeGetCount((CellDaisyPipe*)(uintptr_t)p1_ea, (u32*)(uintptr_t)dcnt_ea) == CELL_OK &&
          vm_read32(dcnt_ea) == 1u, "cellDaisyPipeGetCount writes BE 1");
    CHECK(cellDaisyPipeGetFreeCount((CellDaisyPipe*)(uintptr_t)p1_ea, (u32*)(uintptr_t)dfree_ea) == CELL_OK &&
          vm_read32(dfree_ea) == 3u, "cellDaisyPipeGetFreeCount writes BE 3");
    CHECK(cellDaisyPipePop((CellDaisyPipe*)(uintptr_t)p1_ea, (void*)(uintptr_t)dout_ea) == CELL_OK &&
          vm_read32(dout_ea) == 0xDEADC0DEu, "cellDaisyPipePop roundtrips payload");
    CHECK(cellDaisyDestroyPipe((CellDaisyPipe*)(uintptr_t)p0_ea) == CELL_OK, "DestroyPipe slot 0");
    CHECK(cellDaisyDestroyPipe((CellDaisyPipe*)(uintptr_t)p1_ea) == CELL_OK, "DestroyPipe slot 1");

    /* 3. cellUserInfo: SelectUser_ListSet queues guest OPD via sysutil instead of calling host ptr. */
    s_sysutil_cb_opd = 0;
    memset(s_sysutil_cb_args, 0, sizeof(s_sysutil_cb_args));
    CHECK(cellUserInfoSelectUser_ListSet(0, NULL,
                                         (CellUserInfoFinishCallback)(uintptr_t)0x00709990u,
                                         (void*)(uintptr_t)0x12345678u) == CELL_OK,
          "cellUserInfoSelectUser_ListSet succeeds without crashing host");
    CHECK(s_sysutil_cb_opd == 0x00709990u &&
          s_sysutil_cb_args[0] == 0 &&
          s_sysutil_cb_args[1] == CELL_USERINFO_DEFAULT_USER_ID &&
          s_sysutil_cb_args[2] == 0x12345678u,
          "cellUserInfoSelectUser_ListSet queued guest OPD + args via sysutil");
}

static void test_l10n_spursjq_audit(void)
{
    /* 1. cellL10n: UTF-8/16/32/UCS-2 string & single-char converters against BE guest memory. */
    const u32 src_ea   = 0x3C00;
    const u32 slen_ea  = 0x3C40;
    const u32 dst_ea   = 0x3C80;
    const u32 dlen_ea  = 0x3CC0;
    const u32 tmp_ea   = 0x3D00;
    const u32 tlen_ea  = 0x3D40;

    /* "A\xE3\x81\x82" = 'A' (U+0041) + hiragana A (U+3042) */
    s_guest_mem[src_ea + 0] = 'A';
    s_guest_mem[src_ea + 1] = 0xE3;
    s_guest_mem[src_ea + 2] = 0x81;
    s_guest_mem[src_ea + 3] = 0x82;

    /* dst == NULL size query */
    vm_write32(slen_ea, 4);
    vm_write32(dlen_ea, 0);
    CHECK(UTF8stoUTF16s((const u8*)(uintptr_t)src_ea, (u32*)(uintptr_t)slen_ea,
                        NULL, (u32*)(uintptr_t)dlen_ea) == CELL_L10N_CONVERSION_OK,
          "UTF8stoUTF16s size query (dst==NULL) returns ConversionOK (0)");
    CHECK(vm_read32(slen_ea) == 4 && vm_read32(dlen_ea) == 2,
          "UTF8stoUTF16s size query writes BE src_len=4, dst_len=2");

    /* Full UTF-8 -> UTF-16BE conversion (no extra NUL past converted units) */
    memset(s_guest_mem + dst_ea, 0xAA, 16);
    vm_write32(slen_ea, 4);
    vm_write32(dlen_ea, 8);
    CHECK(UTF8stoUTF16s((const u8*)(uintptr_t)src_ea, (u32*)(uintptr_t)slen_ea,
                        (u16*)(uintptr_t)dst_ea, (u32*)(uintptr_t)dlen_ea) == CELL_L10N_CONVERSION_OK,
          "UTF8stoUTF16s convert returns ConversionOK");
    CHECK(vm_read16(dst_ea + 0) == 0x0041u && vm_read16(dst_ea + 2) == 0x3042u,
          "UTF8stoUTF16s writes BE 0041 3042");
    CHECK(vm_read16(dst_ea + 4) == 0xAAAAu, "UTF8stoUTF16s leaves bytes past converted units untouched");

    /* Buffer too small -> DSTExhausted == 2 */
    vm_write32(slen_ea, 4);
    vm_write32(dlen_ea, 1);
    CHECK(UTF8stoUTF16s((const u8*)(uintptr_t)src_ea, (u32*)(uintptr_t)slen_ea,
                        (u16*)(uintptr_t)dst_ea, (u32*)(uintptr_t)dlen_ea) == CELL_L10N_DST_EXHAUSTED,
          "UTF8stoUTF16s short dst returns DSTExhausted (2)");

    /* UTF-8 -> UTF-32BE -> UTF-8 roundtrip */
    vm_write32(slen_ea, 4);
    vm_write32(dlen_ea, 8);
    CHECK(UTF8stoUTF32s((const u8*)(uintptr_t)src_ea, (u32*)(uintptr_t)slen_ea,
                        (u32*)(uintptr_t)dst_ea, (u32*)(uintptr_t)dlen_ea) == CELL_L10N_CONVERSION_OK,
          "UTF8stoUTF32s succeeds");
    CHECK(vm_read32(dst_ea + 0) == 0x00000041u && vm_read32(dst_ea + 4) == 0x00003042u,
          "UTF8stoUTF32s writes BE 00000041 00003042");
    vm_write32(dlen_ea, 2);
    vm_write32(tlen_ea, 16);
    CHECK(UTF32stoUTF8s((const u32*)(uintptr_t)dst_ea, (u32*)(uintptr_t)dlen_ea,
                        (u8*)(uintptr_t)tmp_ea, (u32*)(uintptr_t)tlen_ea) == CELL_L10N_CONVERSION_OK,
          "UTF32stoUTF8s succeeds");
    CHECK(vm_read32(tlen_ea) == 4 && memcmp(s_guest_mem + tmp_ea, s_guest_mem + src_ea, 4) == 0,
          "UTF32stoUTF8s roundtrips exact UTF-8 bytes");

    /* Single-character converters (live RPCS3 libl10n.sprx ABI) */
    CHECK(UTF8toUTF16((const u8*)(uintptr_t)(src_ea + 1),
                      (u16*)(uintptr_t)dst_ea, (u32*)(uintptr_t)dlen_ea) == 3,
          "UTF8toUTF16(U+3042) returns 3 UTF-8 bytes consumed");
    CHECK(vm_read16(dst_ea) == 0x3042u && vm_read32(dlen_ea) == 1u,
          "UTF8toUTF16 writes BE 0x3042 and BE len=1");
    CHECK(UTF16toUTF8((const u16*)(uintptr_t)dst_ea,
                      (u8*)(uintptr_t)tmp_ea, (u32*)(uintptr_t)tlen_ea) == 1,
          "UTF16toUTF8(U+3042) returns 1 UTF-16 unit consumed");
    CHECK(vm_read32(tlen_ea) == 3u &&
          s_guest_mem[tmp_ea] == 0xE3 && s_guest_mem[tmp_ea + 1] == 0x81 && s_guest_mem[tmp_ea + 2] == 0x82,
          "UTF16toUTF8 writes E3 81 82 and BE len=3");
    CHECK(UTF8toUCS2((const u8*)(uintptr_t)(src_ea + 1), (u16*)(uintptr_t)dst_ea) == 3 &&
          vm_read16(dst_ea) == 0x3042u, "UTF8toUCS2 returns 3 and writes BE 0x3042");
    memset(s_guest_mem + tmp_ea, 0, 8);
    CHECK(UCS2toUTF8(0x3042u, (u8*)(uintptr_t)tmp_ea) == 3 &&
          s_guest_mem[tmp_ea] == 0xE3 && s_guest_mem[tmp_ea + 1] == 0x81 && s_guest_mem[tmp_ea + 2] == 0x82,
          "UCS2toUTF8(0x3042) returns 3 and writes E3 81 82");
    CHECK(UTF8Len((const u8*)(uintptr_t)(src_ea + 1)) == 3, "UTF8Len(guest EA) == 3");
    CHECK(UTF16Len((const u16*)(uintptr_t)dst_ea) == 1, "UTF16Len(guest EA) == 1");

    /* 2. cellSpursJq: real error codes 0x80410Axx, BE attr & slot handles across slots 0 & 1. */
    const u32 jqattr_ea = 0x3E00;
    const u32 jq0_ea    = 0x3E40;
    const u32 jq1_ea    = 0x3E80;
    const u32 port1_ea  = 0x3F00; /* 128-byte aligned */
    const u32 jid_ea    = 0x3F80;
    const u32 jcnt_ea   = 0x3F84;

    CHECK((u32)cellSpursJobQueueAttributeInitialize(NULL) == 0x80410A11u,
          "cellSpursJobQueueAttributeInitialize(NULL) == 0x80410A11");
    CHECK(cellSpursJobQueueAttributeInitialize((CellSpursJobQueueAttribute*)(uintptr_t)jqattr_ea) == CELL_OK,
          "cellSpursJobQueueAttributeInitialize succeeds");
    CHECK(vm_read32(jqattr_ea + 4) == 4 && vm_read32(jqattr_ea + 0x10) == 0xFF,
          "CellSpursJobQueueAttribute writes BE maxGrab=4 @+4, maxNumJobsOnASpu=0xFF @+0x10");
    CHECK((u32)cellSpursJobQueueAttributeSetMaxGrab((CellSpursJobQueueAttribute*)(uintptr_t)jqattr_ea, 0) == 0x80410A02u,
          "cellSpursJobQueueAttributeSetMaxGrab(0) == 0x80410A02");
    CHECK(cellSpursJobQueueAttributeSetMaxGrab((CellSpursJobQueueAttribute*)(uintptr_t)jqattr_ea, 4) == CELL_OK &&
          vm_read32(jqattr_ea + 4) == 4, "SetMaxGrab(4) writes BE 4");
    CHECK((u32)cellSpursJobQueuePort2Create(NULL, NULL) == 0x80410A11u,
          "cellSpursJobQueuePort2Create(NULL,NULL) == 0x80410A11");

    CHECK(cellSpursCreateJobQueue(NULL, (CellSpursJobQueue*)(uintptr_t)jq0_ea,
                                  (const CellSpursJobQueueAttribute*)(uintptr_t)jqattr_ea, NULL, 0) == CELL_OK,
          "CreateJobQueue slot 0 succeeds");
    CHECK(cellSpursCreateJobQueue(NULL, (CellSpursJobQueue*)(uintptr_t)jq1_ea,
                                  (const CellSpursJobQueueAttribute*)(uintptr_t)jqattr_ea, NULL, 0) == CELL_OK,
          "CreateJobQueue slot 1 succeeds");
    CHECK(vm_read32(jq1_ea) == 1u, "CreateJobQueue stores BE slot 1 (consistent with _cellSpursCreateJobQueue)");
    CHECK(cellSpursJobQueuePort2Create((CellSpursJobQueuePort*)(uintptr_t)port1_ea,
                                       (CellSpursJobQueue*)(uintptr_t)jq1_ea) == CELL_OK &&
          vm_read32(port1_ea) == 1u, "Port2Create copies BE slot 1");
    CHECK(cellSpursJobQueuePort2PushSync((CellSpursJobQueuePort*)(uintptr_t)port1_ea,
                                         NULL, 0, 0, (CellSpursJobId*)(uintptr_t)jid_ea) == CELL_OK,
          "Port2PushSync on slot 1 succeeds");
    u32 jid = vm_read32(jid_ea);
    CHECK(jid == 1u, "Port2PushSync writes BE jobId == 1");
    CHECK(cellSpursJobQueueWait((CellSpursJobQueue*)(uintptr_t)jq1_ea, jid) == CELL_OK,
          "JobQueueWait on slot 1 succeeds");
    CHECK(cellSpursJobQueueGetCount((CellSpursJobQueue*)(uintptr_t)jq1_ea, (u32*)(uintptr_t)jcnt_ea) == CELL_OK &&
          vm_read32(jcnt_ea) == 0u, "JobQueueGetCount writes BE 0");
    CHECK(cellSpursDestroyJobQueue((CellSpursJobQueue*)(uintptr_t)jq0_ea) == CELL_OK, "DestroyJobQueue slot 0");
    CHECK(cellSpursDestroyJobQueue((CellSpursJobQueue*)(uintptr_t)jq1_ea) == CELL_OK, "DestroyJobQueue slot 1");
}

static void test_rtc_and_export_callbacks_audit(void)
{
    /* 1. cellRtc: real error base 0x80010602 + TickAddYears/Months without local-stack entry calls */
    CHECK((u32)cellRtcGetTick(NULL, NULL) == 0x80010602u,
          "cellRtcGetTick(NULL, NULL) == CELL_RTC_ERROR_INVALID_POINTER (0x80010602)");
    CHECK((u32)cellRtcTickAddYears(NULL, NULL, 1) == 0x80010602u,
          "cellRtcTickAddYears(NULL, NULL, 1) == 0x80010602");

    const u32 dt_ea   = 0x4100;
    const u32 t0_ea   = 0x4120;
    const u32 t1_ea   = 0x4128;
    const u32 dt2_ea  = 0x4140;
    /* 2024-02-29 12:00:00.000000 UTC -> +1 year clamps to 2025-02-28 */
    vm_write16(dt_ea + 0, 2024);
    vm_write16(dt_ea + 2, 2);
    vm_write16(dt_ea + 4, 29);
    vm_write16(dt_ea + 6, 12);
    vm_write16(dt_ea + 8, 0);
    vm_write16(dt_ea + 10, 0);
    vm_write32(dt_ea + 12, 0);
    CHECK(cellRtcGetTick((const CellRtcDateTime*)(uintptr_t)dt_ea,
                         (CellRtcTick*)(uintptr_t)t0_ea) == CELL_OK,
          "cellRtcGetTick(2024-02-29) succeeds");
    CHECK(cellRtcTickAddYears((CellRtcTick*)(uintptr_t)t1_ea,
                              (const CellRtcTick*)(uintptr_t)t0_ea, 1) == CELL_OK,
          "cellRtcTickAddYears(+1) succeeds");
    CHECK(cellRtcSetTick((CellRtcDateTime*)(uintptr_t)dt2_ea,
                         (const CellRtcTick*)(uintptr_t)t1_ea) == CELL_OK,
          "cellRtcSetTick succeeds");
    CHECK(vm_read16(dt2_ea + 0) == 2025 && vm_read16(dt2_ea + 2) == 2 && vm_read16(dt2_ea + 4) == 28,
          "cellRtcTickAddYears clamps 2024-02-29 + 1y -> 2025-02-28");

    CHECK(cellRtcTickAddMonths((CellRtcTick*)(uintptr_t)t1_ea,
                               (const CellRtcTick*)(uintptr_t)t0_ea, 2) == CELL_OK,
          "cellRtcTickAddMonths(+2) succeeds");
    CHECK(cellRtcSetTick((CellRtcDateTime*)(uintptr_t)dt2_ea,
                         (const CellRtcTick*)(uintptr_t)t1_ea) == CELL_OK,
          "cellRtcSetTick after AddMonths succeeds");
    CHECK(vm_read16(dt2_ea + 0) == 2024 && vm_read16(dt2_ea + 2) == 4 && vm_read16(dt2_ea + 4) == 29,
          "cellRtcTickAddMonths 2024-02-29 + 2m -> 2024-04-29");

    /* 2. Export/Import utilities queue guest OPD callbacks instead of calling host ptrs */
    CHECK(cellMusicExportInit() == CELL_OK, "cellMusicExportInit");
    s_sysutil_cb_opd = 0;
    CHECK(cellMusicExportStart(NULL, (CellMusicExportCallback)(uintptr_t)0x0070A100u,
                               (void*)(uintptr_t)0x1111u) == (s32)CELL_MUSIC_EXPORT_ERROR_NOT_SUPPORTED,
          "cellMusicExportStart returns NOT_SUPPORTED without host crash");
    CHECK(s_sysutil_cb_opd == 0x0070A100u && s_sysutil_cb_args[1] == 0x1111u,
          "cellMusicExportStart queued guest OPD callback");
    CHECK(cellMusicExportEnd() == CELL_OK, "cellMusicExportEnd");

    CHECK(cellPhotoExportInit() == CELL_OK, "cellPhotoExportInit");
    s_sysutil_cb_opd = 0;
    CHECK(cellPhotoExportStart(NULL, (CellPhotoExportCallback)(uintptr_t)0x0070A200u,
                               (void*)(uintptr_t)0x2222u) == (s32)CELL_PHOTO_EXPORT_ERROR_NOT_SUPPORTED,
          "cellPhotoExportStart returns NOT_SUPPORTED without host crash");
    CHECK(s_sysutil_cb_opd == 0x0070A200u && s_sysutil_cb_args[1] == 0x2222u,
          "cellPhotoExportStart queued guest OPD callback");
    CHECK(cellPhotoExportEnd() == CELL_OK, "cellPhotoExportEnd");

    CHECK(cellPhotoImportInit() == CELL_OK, "cellPhotoImportInit");
    s_sysutil_cb_opd = 0;
    CHECK(cellPhotoImportStart((CellPhotoImportCallback)(uintptr_t)0x0070A300u,
                               (void*)(uintptr_t)0x3333u) == (s32)CELL_PHOTO_IMPORT_ERROR_NOT_SUPPORTED,
          "cellPhotoImportStart returns NOT_SUPPORTED without host crash");
    CHECK(s_sysutil_cb_opd == 0x0070A300u && s_sysutil_cb_args[2] == 0x3333u,
          "cellPhotoImportStart queued guest OPD callback");
    CHECK(cellPhotoImportEnd() == CELL_OK, "cellPhotoImportEnd");

    CHECK(cellVideoExportInit() == CELL_OK, "cellVideoExportInit");
    s_sysutil_cb_opd = 0;
    CHECK(cellVideoExportStart(NULL, (CellVideoExportCallback)(uintptr_t)0x0070A400u,
                               (void*)(uintptr_t)0x4444u) == (s32)CELL_VIDEO_EXPORT_ERROR_NOT_SUPPORTED,
          "cellVideoExportStart returns NOT_SUPPORTED without host crash");
    CHECK(s_sysutil_cb_opd == 0x0070A400u && s_sysutil_cb_args[1] == 0x4444u,
          "cellVideoExportStart queued guest OPD callback");
    CHECK(cellVideoExportEnd() == CELL_OK, "cellVideoExportEnd");

    /* 3. cellSheap: verified error base 0x80410300 & 32-bit guest EA return (no host ptr leak) */
    const u32 sattr_ea = 0x5200;
    const u32 shdl_ea  = 0x5240;
    const u32 sheap_ea = 0x5400;
    CHECK((u32)cellSheapInitialize(NULL, (CellSheapHandle*)(uintptr_t)shdl_ea) == 0x80410302u,
          "cellSheapInitialize(NULL) returns CELL_SHEAP_ERROR_INVAL (0x80410302)");
    vm_write32(sattr_ea + 0, sheap_ea);
    vm_write32(sattr_ea + 4, 0x400u);
    vm_write32(sattr_ea + 8, 3u); /* non-power-of-two alignment */
    CHECK((u32)cellSheapInitialize((const CellSheapAttr*)(uintptr_t)sattr_ea,
                                   (CellSheapHandle*)(uintptr_t)shdl_ea) == 0x80410310u,
          "cellSheapInitialize(bad align) returns CELL_SHEAP_ERROR_ALIGN (0x80410310)");
    vm_write32(sattr_ea + 8, 16u);
    CHECK(cellSheapInitialize((const CellSheapAttr*)(uintptr_t)sattr_ea,
                              (CellSheapHandle*)(uintptr_t)shdl_ea) == CELL_OK,
          "cellSheapInitialize succeeds");
    u32 shdl = vm_read32(shdl_ea);
    void* blk = cellSheapAllocate(shdl, 64u);
    u64 blk_val = (u64)(uintptr_t)blk;
    CHECK(blk_val == (u64)sheap_ea,
          "cellSheapAllocate returns 32-bit guest EA (not 64-bit host pointer)");
    CHECK(cellSheapFree(shdl, blk) == CELL_OK, "cellSheapFree accepts guest EA");
    CHECK(cellSheapFinalize(shdl) == CELL_OK, "cellSheapFinalize succeeds");
}

int main(void)
{
    test_audio_out_state();
    test_pad_no_device();
    test_sail_fixes();
    test_sail_playback_audit();
    test_kb_mouse_audit();
    test_video_out_audit();
    test_sync_lfqueue_audit();
    test_sync_lfqueue_r9();
    test_spurs_jq_attr_r9();
    test_sync_barrier_rwm_audit();
    test_device_info_layouts_audit();
    test_pamf_audit();
    test_sync2_daisy_userinfo_audit();
    test_l10n_spursjq_audit();
    test_rtc_and_export_callbacks_audit();
    if (fails) {
        fprintf(stderr, "FAILED: %d check(s)\n", fails);
        return 1;
    }
    puts("PASS: all post-boot HLE audit checks (audioOut, pad, kb, mouse, videoOut, sync, sync2, daisy, spursJq, l10n, userInfo, rtc, exportCbs, pamf, sail)");
    return 0;
}
