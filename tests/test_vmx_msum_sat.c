/* Independent wide-integer oracle for SSE2 VMX saturating multiply-accumulate,
 * saturating add/sub, and packed integer compares (including the PMADDWD
 * exceptional pair, unaligned output, and all operand aliasing forms). */
#include "../runtime/ppu/ppu_vmx.h"
#include <assert.h>
#include <stdio.h>

typedef void (*MsumOp)(void*, const void*, const void*, const void*, uint32_t*);
typedef void (*SatOp)(void*, const void*, const void*, uint32_t*);
typedef uint32_t (*CmpOp)(void*, const void*, const void*);

static uint32_t seed = 0xa2f84b39u;
static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }

static uint32_t read_be(const uint8_t* p, unsigned n)
{
    uint32_t x = 0;
    while (n--) x = (x << 8) | *p++;
    return x;
}

static void write_be(uint8_t* p, unsigned n, uint32_t x)
{
    while (n) { p[--n] = (uint8_t)x; x >>= 8; }
}

static int64_t signed_bits(uint32_t x, unsigned bits)
{
    uint64_t sign = 1ull << (bits - 1);
    return (x & sign) ? (int64_t)x - (int64_t)(sign * 2) : (int64_t)x;
}

static int64_t floor_shift15(int64_t x)
{
    return x >= 0 ? x / 32768 : -((-x + 32767) / 32768);
}

static void oracle_msum(unsigned op, uint8_t* out, const uint8_t* a, const uint8_t* b,
                        const uint8_t* c, uint32_t* vscr)
{
    const unsigned n = op < 2 ? 2 : 4;
    const int64_t low = op < 2 ? -32768 : op == 2 ? 0 : INT32_MIN;
    const int64_t high = op < 2 ? 32767 : op == 2 ? UINT32_MAX : INT32_MAX;
    for (unsigned i = 0; i < 16; i += n) {
        int64_t x;
        if (op < 2) {
            x = floor_shift15(signed_bits(read_be(a + i, 2), 16) * signed_bits(read_be(b + i, 2), 16) +
                              (op ? 0x4000 : 0));
            x += signed_bits(read_be(c + i, 2), 16);
        } else if (op == 2) {
            x = read_be(c + i, 4);
            for (unsigned j = 0; j < 4; j += 2)
                x += (int64_t)read_be(a + i + j, 2) * read_be(b + i + j, 2);
        } else {
            x = signed_bits(read_be(c + i, 4), 32);
            for (unsigned j = 0; j < 4; j += 2)
                x += signed_bits(read_be(a + i + j, 2), 16) * signed_bits(read_be(b + i + j, 2), 16);
        }
        if (x < low) { x = low; *vscr |= VMX_SAT; }
        if (x > high) { x = high; *vscr |= VMX_SAT; }
        write_be(out + i, n, (uint32_t)x);
    }
}

static void oracle_sat(unsigned op, uint8_t* out, const uint8_t* a, const uint8_t* b, uint32_t* vscr)
{
    const unsigned is_sub = op >= 4;
    const unsigned kind = op & 3u;
    const unsigned n = (kind & 1u) ? 2 : 1;
    const int is_signed = kind >= 2;
    const int64_t low = is_signed ? (n == 1 ? -128 : -32768) : 0;
    const int64_t high = is_signed ? (n == 1 ? 127 : 32767) : (n == 1 ? 255 : 65535);
    for (unsigned i = 0; i < 16; i += n) {
        int64_t x = is_signed ? signed_bits(read_be(a + i, n), n * 8) : (int64_t)read_be(a + i, n);
        int64_t y = is_signed ? signed_bits(read_be(b + i, n), n * 8) : (int64_t)read_be(b + i, n);
        int64_t r = is_sub ? (x - y) : (x + y);
        if (r < low) { r = low; *vscr |= VMX_SAT; }
        if (r > high) { r = high; *vscr |= VMX_SAT; }
        write_be(out + i, n, (uint32_t)r);
    }
}

static uint32_t oracle_cmp(unsigned op, uint8_t* out, const uint8_t* a, const uint8_t* b)
{
    const unsigned widths[3] = { 1, 2, 4 };
    const unsigned n = widths[op % 3u];
    const unsigned kind = op / 3u; /* 0 = eq, 1 = gtu, 2 = gts */
    int all = 1, none = 1;
    for (unsigned i = 0; i < 16; i += n) {
        int t;
        if (kind == 0) {
            t = read_be(a + i, n) == read_be(b + i, n);
        } else if (kind == 1) {
            t = read_be(a + i, n) > read_be(b + i, n);
        } else {
            t = signed_bits(read_be(a + i, n), n * 8) > signed_bits(read_be(b + i, n), n * 8);
        }
        all &= t;
        none &= !t;
        write_be(out + i, n, t ? 0xFFFFFFFFu : 0u);
    }
    return (uint32_t)((all << 3) | (none << 1));
}

int main(void)
{
    MsumOp msums[] = { vmx_vmhaddshs, vmx_vmhraddshs, vmx_vmsumuhs, vmx_vmsumshs };
    SatOp sats[] = {
        vmx_vaddubs, vmx_vadduhs, vmx_vaddsbs, vmx_vaddshs,
        vmx_vsububs, vmx_vsubuhs, vmx_vsubsbs, vmx_vsubshs
    };
    CmpOp cmps[] = {
        vmx_vcmpequb, vmx_vcmpequh, vmx_vcmpequw,
        vmx_vcmpgtub, vmx_vcmpgtuh, vmx_vcmpgtuw,
        vmx_vcmpgtsb, vmx_vcmpgtsh, vmx_vcmpgtsw
    };

    for (unsigned k = 0; k < 50000; k++) {
        uint8_t a[16], b[16], c[16], want[16], got[17], alias[16];
        for (unsigned i = 0; i < 16; i++) {
            a[i] = (uint8_t)rnd();
            b[i] = (uint8_t)rnd();
            c[i] = (uint8_t)rnd();
        }
        if (k < 4) {
            for (unsigned i = 0; i < 16; i++) a[i] = b[i] = (i & 1) ? 0 : 128;
            memset(c, k == 0 ? 0 : k == 1 ? 255 : k == 2 ? 127 : 128, 16);
        } else if (k == 4) {
            memset(a, 255, 16); memset(b, 255, 16); memset(c, 255, 16);
        } else if (k == 5) {
            memcpy(b, a, 16); /* all-equal compares */
        }

        const uint32_t initial = (k & 1) ? (VMX_SAT | 0x10000u) : 0x10000u;

        for (unsigned op = 0; op < 4; op++) {
            uint32_t expected = initial, actual = initial;
            oracle_msum(op, want, a, b, c, &expected);
            msums[op](got + 1, a, b, c, &actual);
            assert(actual == expected && !memcmp(got + 1, want, 16));
            memcpy(alias, a, 16); actual = initial; msums[op](alias, alias, b, c, &actual);
            assert(actual == expected && !memcmp(alias, want, 16));
            memcpy(alias, b, 16); actual = initial; msums[op](alias, a, alias, c, &actual);
            assert(actual == expected && !memcmp(alias, want, 16));
            memcpy(alias, c, 16); actual = initial; msums[op](alias, a, b, alias, &actual);
            assert(actual == expected && !memcmp(alias, want, 16));
        }

        for (unsigned op = 0; op < 8; op++) {
            uint32_t expected = initial, actual = initial;
            oracle_sat(op, want, a, b, &expected);
            sats[op](got + 1, a, b, &actual);
            assert(actual == expected && !memcmp(got + 1, want, 16));
        }

        for (unsigned op = 0; op < 9; op++) {
            const uint32_t cr_want = oracle_cmp(op, want, a, b);
            const uint32_t cr_got = cmps[op](got + 1, a, b);
            assert(cr_got == cr_want && !memcmp(got + 1, want, 16));
        }
    }
    puts("VMX SSE2 saturating arithmetic, multiply-accumulate and integer compares passed");
    return 0;
}
