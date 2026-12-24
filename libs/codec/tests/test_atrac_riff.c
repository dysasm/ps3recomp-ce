/* The RIFF header walk of cellAtrac.c on chunk sizes near 4 GB, which a damaged or modified .at3 can hold: refused,
 * and at once. `o += 8 + size` in 32 bits went back onto the same chunk (0xFFFFFFF8) or before it, and the walk never
 * ended. Manufactured headers; the decoder is not used, so it is stubbed. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint8_t* vm_base;
#include "../cellAtrac.c"

void* at3p_open(int ch, int* ba) { (void)ch; (void)ba; return NULL; }
int at3p_decode(void* d, float* l, float* r, int* n, const uint8_t* p, int size)
{ (void)d; (void)l; (void)r; (void)n; (void)p; (void)size; return -1; }
void at3p_flush(void* d) { (void)d; }
void at3p_close(void* d) { (void)d; }

int g_resv_store_active;
uint32_t g_ww_lo, g_ww_hi;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
void spu_coh_notify_write(uint32_t a) { (void)a; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)
static void put32(u8* p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); p[2] = (u8)(v >> 16); p[3] = (u8)(v >> 24); }

/* RIFF/WAVE, a valid ATRAC3plus fmt chunk, then one chunk `name` of `size`; returns the bytes used. */
static u32 header(u8* f, const char* name, u32 size)
{
    memset(f, 0, 128);
    memcpy(f, "RIFF", 4);
    memcpy(f + 8, "WAVE", 4);
    memcpy(f + 12, "fmt ", 4);
    put32(f + 16, 52);
    f[20] = 0xFE; f[21] = 0xFF;          /* WAVE_FORMAT_EXTENSIBLE */
    f[22] = 2;                           /* channels */
    f[32] = 0xE8; f[33] = 0x02;          /* block_align 744 */
    memcpy(f + 20 + 24, k_at3p_guid, 16);
    memcpy(f + 72, name, 4);
    put32(f + 76, size);
    return 128;
}

int main(void)
{
    static const char* const names[] = { "junk", "fact", "smpl" };
    static const u32 sizes[] = { 0xFFFFFFF8u, 0xFFFFFFF0u, 0xFFFFFFB0u, 0xFFFFFFFFu, 0x80000000u };
    u8 f[128];
    AtracTrackInfo t;
    for (int k = 0; k < 3; k++)
        for (int s = 0; s < 5; s++) {
            const u32 n = header(f, names[k], sizes[s]);
            CHECK(atrac_parse_riff(f, n, &t) == (int)CELL_ATRAC_ERROR_ILLEGAL_DATA,
                  "%s of 0x%08X accepted", names[k], sizes[s]);
        }
    /* What parsed before still does: a data chunk, also one that runs past the bytes given (a track read in parts). */
    u32 n = header(f, "data", 744);
    CHECK(atrac_parse_riff(f, n, &t) == 0 && t.data_off == 80 && t.data_bytes == 744 && t.channels == 2 &&
          t.block_align == 744, "data chunk past the bytes given");
    n = header(f, "junk", 8);
    memcpy(f + 88, "data", 4);
    put32(f + 92, 744);
    CHECK(atrac_parse_riff(f, n, &t) == 0 && t.data_off == 96, "chunk before the data");
    if (!fails) puts("ATRAC RIFF header walk: PASS");
    return fails != 0;
}
