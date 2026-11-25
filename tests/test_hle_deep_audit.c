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
#include "cellSail.h"

/* Minimal guest memory arena and runtime stubs for standalone compilation. */
static uint8_t s_guest_mem[0x10000];
uint8_t* vm_base = s_guest_mem;
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
void spu_coh_notify_write(uint32_t ea) { (void)ea; }
unsigned cellGcm_flip_request_count(void) { return 0; }
void (*g_ps3_guest_caller)(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t) = NULL;
int cellfs_translate_path(const char* ps3_path, char* out, size_t cap) { (void)ps3_path; (void)out; (void)cap; return -1; }
uint64_t ps3_ms_now(void) { return 0; }
int ps3_hle_register_ctx(uint32_t nid, const char* name, void (*fn)(void*)) { (void)nid; (void)name; (void)fn; return 0; }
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
uint32_t g_ww_lo = 0, g_ww_hi = 0;
void ps3_ww_report_inline(uint32_t addr, uint64_t val, int width) { (void)addr; (void)val; (void)width; }
int g_resv_store_active = 0;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
int sail_movie_video_at(void* m, long long t_us, const unsigned char** nv12) { (void)m; (void)t_us; (void)nv12; return -1; }
const float* sail_movie_audio(const void* m, unsigned* frames) { (void)m; if (frames) *frames = 0; return NULL; }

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

    CHECK(cellSailPlayerStart(player_ea, NULL, future_ea) == CELL_OK, "PlayerStart succeeds");
    CHECK(s_cb_last_call_minor == 10 && s_cb_last_user_param == future_ea,
          "PlayerStart forwards userParam to CALL_COMPLETED");

    CHECK(cellSailPlayerStop(player_ea, future_ea) == CELL_OK, "PlayerStop succeeds");
    CHECK(s_cb_last_call_minor == 11 && s_cb_last_user_param == future_ea,
          "PlayerStop forwards userParam to CALL_COMPLETED");
    CHECK(s_cb_completed_count == 4, "all 4 async player calls fired CALL_COMPLETED");

    /* Clean up */
    cellSailPlayerDestroyDescriptor(player_ea, d);
    cellSailPlayerDestroy(player_ea);
    s_mock_movie_open = 0;
    g_ps3_guest_caller = NULL;
}

int main(void)
{
    test_audio_out_state();
    test_pad_no_device();
    test_sail_fixes();
    test_sail_playback_audit();
    if (fails) {
        fprintf(stderr, "FAILED: %d check(s)\n", fails);
        return 1;
    }
    puts("PASS: all post-boot HLE audit checks (audioOut, pad, sail, sail-playback)");
    return 0;
}
