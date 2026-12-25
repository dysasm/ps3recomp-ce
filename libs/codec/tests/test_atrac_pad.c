/* Verify cellAtracDecode pads the trailing frame with 32 zero bytes so the
 * ATRAC3plus bit reader (AV_INPUT_BUFFER_PADDING_SIZE = 32) never reads past
 * the end of the guest track buffer into an adjacent unmapped/guard page. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

static uint8_t* g_mem;
uint8_t* vm_base;

/* Stub decoder that reads AV_INPUT_BUFFER_PADDING_SIZE (32) bytes past the
 * frame, matching third_party/at3_standalone/get_bits.h. */
static int g_dummy_dec = 1;
static int g_frames_decoded = 0;
static int g_last_frame_checked = 0;
void* at3p_open(int ch, int* block_align) { (void)ch; (void)block_align; return &g_dummy_dec; }
void  at3p_close(void* ctx) { (void)ctx; }
void  at3p_flush(void* ctx) { (void)ctx; }
int   at3p_decode(void* ctx, float* out_l, float* out_r, int* out_samples,
                  const uint8_t* pkt, int pkt_size)
{
    (void)ctx;
    assert(pkt_size == 384);
    /* Verify frame payload byte and 32-byte read-ahead padding. */
    assert(pkt[0] == (uint8_t)(0xA0 + g_frames_decoded));
    assert(pkt[pkt_size - 1] == 0x5A);
    uint8_t acc = 0;
    for (int i = 0; i < 32; i++) acc |= pkt[pkt_size + i];
    if (g_frames_decoded == 1) {
        /* Last frame must be zero-padded (and must not fault on the guard page). */
        assert(acc == 0);
        g_last_frame_checked = 1;
    }
    memset(out_l, 0, 2048 * sizeof(float));
    memset(out_r, 0, 2048 * sizeof(float));
    *out_samples = 2048;
    g_frames_decoded++;
    return 0;
}

/* Guest-memory hooks; inert here. */
int g_resv_store_active;
uint32_t g_ww_lo, g_ww_hi;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
void spu_coh_notify_write(uint32_t a) { (void)a; }

#include "../cellAtrac.c"

static void put_le16(u8* p, u16 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void put_le32(u8* p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

int main(void)
{
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const size_t pg = si.dwPageSize;
    g_mem = (uint8_t*)VirtualAlloc(NULL, pg * 8, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    assert(g_mem != NULL);
    DWORD oldp;
    assert(VirtualProtect(g_mem + pg * 7, pg, PAGE_NOACCESS, &oldp));
#else
    const size_t pg = (size_t)sysconf(_SC_PAGESIZE);
    g_mem = (uint8_t*)mmap(NULL, pg * 8, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(g_mem != MAP_FAILED);
    assert(mprotect(g_mem + pg * 7, pg, PROT_NONE) == 0);
#endif
    vm_base = g_mem;

    /* Minimal RIFF WAVE ATRAC3plus with 2 frames of 384 bytes = 768 bytes of
     * data, placed so its very last byte sits immediately before the guard page. */
    const u32 hdr_bytes = 12 + 48 + 8; /* RIFF(12) + fmt(8+40) + data hdr(8) = 68 */
    const u32 data_bytes = 2 * 384;
    const u32 total = hdr_bytes + data_bytes;
    const u32 file_ea = (u32)(pg * 7 - total);
    u8* f = g_mem + file_ea;
    memcpy(f + 0, "RIFF", 4); put_le32(f + 4, total - 8); memcpy(f + 8, "WAVE", 4);
    memcpy(f + 12, "fmt ", 4); put_le32(f + 16, 40);
    put_le16(f + 20, 0xFFFE); /* WAVE_FORMAT_EXTENSIBLE */
    put_le16(f + 22, 2);      /* channels */
    put_le16(f + 32, 384);    /* block_align */
    memcpy(f + 44, k_at3p_guid, 16);
    memcpy(f + 60, "data", 4); put_le32(f + 64, data_bytes);
    memset(f + 68, 0x5A, data_bytes);
    f[68] = 0xA0;
    f[68 + 384] = 0xA1;

    const u32 h = 0x100, work = 0x200, args = 0x300, out = (u32)pg;
    assert(cellAtracSetDataAndGetMemSize(h, file_ea, total, total, args) == CELL_OK);
    assert(cellAtracCreateDecoder(h, work, 0, 0) == CELL_OK);
    /* Decode through both frames; the second frame ends at the guard page. */
    for (int step = 0; step < 3; step++) {
        s32 rc = cellAtracDecode(h, out, args, args + 4, args + 8);
        if (rc == (s32)CELL_ATRAC_ERROR_ALLDATA_WAS_DECODED) break;
        assert(rc == CELL_OK);
    }
    assert(g_frames_decoded == 2);
    assert(g_last_frame_checked == 1);
    assert(cellAtracDeleteDecoder(h) == CELL_OK);

#ifdef _WIN32
    VirtualFree(g_mem, 0, MEM_RELEASE);
#else
    munmap(g_mem, pg * 8);
#endif
    printf("test_atrac_pad: PASS\n");
    return 0;
}
