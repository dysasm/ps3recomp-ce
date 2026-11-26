/* cellGem with no Move attached, against firmware 4.93 libgem.sprx (clean-room probe ELFs on stock RPCS3, LLE libgem
 * on a real SPURS instance). cellGemGetState answers CELL_GEM_NOT_CONNECTED (1), a tracking status the title keeps,
 * not an error code; a title that gets anything else for a missing controller treats it as one that needs
 * calibrating. The other calls: see cellGem.c.
 *
 * clang -std=gnu17 -I include libs/hardware/tests/test_gem_state.c
 * -Wl,-dead_strip -o /tmp/test_gem_state && /tmp/test_gem_state */
#include "../cellGem.c"
#include <assert.h>
#include <stdlib.h>
uint8_t* vm_base;
uint32_t ppu_vm_size;
int g_resv_store_active;
uint32_t g_ww_lo, g_ww_hi;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
void spu_coh_notify_write(uint32_t a) { (void)a; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}

#define EQ(expr, want) assert((u32)(expr) == (u32)(want))
#define GP(T, ea) ((T*)(uintptr_t)(ea))

static void set_attr(u32 ea, u32 version, u32 max_connect, u32 memory, u32 spurs)
{
    vm_write32(ea + 0, version);
    vm_write32(ea + 4, max_connect);
    vm_write32(ea + 8, memory);
    vm_write32(ea + 12, spurs);
}

int main(void)
{
    vm_base = calloc(1, 0x10000);
    assert(vm_base);
    const u32 attr = 0x100, state = 0x200, hue = 0x300, flags = 0x310, req = 0x320, res = 0x340, info = 0x400;
    const CellGemAttribute* pattr = GP(const CellGemAttribute, attr);
    CellGemState* pstate = GP(CellGemState, state);

    /* Before init: NOT_INITIALIZED everywhere (cellGemGetMemorySize needs no init). */
    EQ(cellGemGetState(0, 0, 0, pstate), CELL_GEM_ERROR_NOT_INITIALIZED);
    EQ(cellGemGetInertialState(0, 0, 0, GP(void, 0x500)), CELL_GEM_ERROR_NOT_INITIALIZED);
    EQ(cellGemEnd(), CELL_GEM_ERROR_NOT_INITIALIZED);
    EQ(cellGemGetTrackerHue(0, GP(u32, hue)), CELL_GEM_ERROR_NOT_INITIALIZED);
    EQ(cellGemClearStatusFlags(0, 1), CELL_GEM_ERROR_NOT_INITIALIZED);
    EQ(cellGemInvalidateCalibration(0), CELL_GEM_ERROR_NOT_INITIALIZED);
    EQ(cellGemIsTrackableHue(0), CELL_GEM_ERROR_NOT_INITIALIZED);
    EQ(cellGemCalibrate(0), CELL_GEM_ERROR_NOT_INITIALIZED);
    EQ(cellGemGetMemorySize(0), CELL_GEM_ERROR_INVALID_PARAMETER);
    EQ(cellGemGetMemorySize(1), 0x120000);
    EQ(cellGemGetMemorySize(3), 0x140000);
    EQ(cellGemGetMemorySize(4), 0x140000);
    EQ(cellGemGetMemorySize(5), CELL_GEM_ERROR_INVALID_PARAMETER);

    /* cellGemInit: maxConnect 1..4 and a SPURS instance; NULL memory and version 0 are accepted. */
    set_attr(attr, 2, 0, 0x10000000, 0x1000); EQ(cellGemInit(pattr), CELL_GEM_ERROR_INVALID_PARAMETER);
    set_attr(attr, 2, 5, 0x10000000, 0x1000); EQ(cellGemInit(pattr), CELL_GEM_ERROR_INVALID_PARAMETER);
    set_attr(attr, 2, 1, 0x10000000, 0);      EQ(cellGemInit(pattr), CELL_GEM_ERROR_INVALID_PARAMETER);
    EQ(cellGemEnd(), CELL_GEM_ERROR_NOT_INITIALIZED);
    set_attr(attr, 2, 1, 0, 0x1000);          EQ(cellGemInit(pattr), CELL_OK);
    EQ(cellGemEnd(), CELL_OK);
    set_attr(attr, 0, 1, 0x10000000, 0x1000); EQ(cellGemInit(pattr), CELL_OK);
    EQ(cellGemEnd(), CELL_OK);

    set_attr(attr, 2, 2, 0x10000000, 0x1000);
    EQ(cellGemInit(pattr), CELL_OK);
    EQ(cellGemInit(pattr), CELL_GEM_ERROR_ALREADY_INITIALIZED);

    memset(vm_base + info, 0xAA, 0x40);
    EQ(cellGemGetInfo(GP(CellGemInfo, info)), CELL_OK);
    EQ(vm_read32(info + 0), 2);                       /* maxConnect */
    for (u32 o = 4; o < 0x28; o += 4) EQ(vm_read32(info + o), 0);   /* nowConnect, status[], port[] */

    /* GetState: a status, not an error; the buffer is left alone; gemNum >= maxConnect is INVALID_PARAMETER. */
    memset(vm_base + state, 0xAA, sizeof(CellGemState));
    s32 r = cellGemGetState(0, 0, 0, pstate);
    assert(r == CELL_GEM_NOT_CONNECTED && r > 0);
    EQ(cellGemGetState(1, 2, 0, pstate), CELL_GEM_NOT_CONNECTED);
    EQ(vm_read32(state), 0xAAAAAAAAu);
    EQ(cellGemGetState(2, 0, 0, pstate), CELL_GEM_ERROR_INVALID_PARAMETER);
    EQ(cellGemGetState(0, 0, 0, NULL), CELL_GEM_ERROR_INVALID_PARAMETER);

    /* GetTrackerHue: *hue = 0 and NOT_A_HUE (0x8012180B); out of range: nothing written. */
    vm_write32(hue, 0xAAAAAAAAu);
    EQ(cellGemGetTrackerHue(0, GP(u32, hue)), 0x8012180Bu);
    EQ(vm_read32(hue), 0);
    vm_write32(hue, 0xAAAAAAAAu);
    EQ(cellGemGetTrackerHue(2, GP(u32, hue)), CELL_GEM_ERROR_INVALID_PARAMETER);
    EQ(vm_read32(hue), 0xAAAAAAAAu);
    EQ(cellGemGetTrackerHue(0, NULL), CELL_GEM_ERROR_INVALID_PARAMETER);
    EQ(cellGemGetHue(1, GP(u32, hue)), 0x8012180Bu);

    /* IsTrackableHue: 1 for 0..359, INVALID_PARAMETER for 360. */
    EQ(cellGemIsTrackableHue(0), 1);
    EQ(cellGemIsTrackableHue(359), 1);
    EQ(cellGemIsTrackableHue(360), CELL_GEM_ERROR_INVALID_PARAMETER);

    /* TrackHues: DONT_TRACK for each connected slot whatever was asked; NULL req invalid, NULL res fine. */
    for (int i = 0; i < 4; i++) { vm_write32(req + 4 * i, 0x04000000u); vm_write32(res + 4 * i, 0xAAAAAAAAu); }
    EQ(cellGemTrackHues(GP(const u32, req), GP(u32, res)), CELL_OK);
    EQ(vm_read32(res + 0), 0x02000000u);
    EQ(vm_read32(res + 4), 0x02000000u);
    EQ(vm_read32(res + 8), 0xAAAAAAAAu);              /* only maxConnect (2) entries */
    EQ(cellGemTrackHues(NULL, GP(u32, res)), CELL_GEM_ERROR_INVALID_PARAMETER);
    EQ(cellGemTrackHues(GP(const u32, req), NULL), CELL_OK);

    /* Calibrate: OK, then CELL_EBUSY until InvalidateCalibration / Reset / End; not cleared by an update. */
    EQ(cellGemCalibrate(0), CELL_OK);
    EQ(cellGemCalibrate(1), CELL_OK);
    EQ(cellGemCalibrate(0), CELL_EBUSY);
    EQ(cellGemCalibrate(2), CELL_GEM_ERROR_INVALID_PARAMETER);
    EQ(cellGemInvalidateCalibration(0), CELL_OK);
    EQ(cellGemCalibrate(0), CELL_OK);
    EQ(cellGemReset(1), CELL_OK);
    EQ(cellGemCalibrate(1), CELL_OK);
    EQ(cellGemClearStatusFlags(0, ~0ull), CELL_OK);
    EQ(cellGemCalibrate(0), CELL_EBUSY);
    EQ(cellGemReset(2), CELL_GEM_ERROR_INVALID_PARAMETER);
    EQ(cellGemInvalidateCalibration(2), CELL_GEM_ERROR_INVALID_PARAMETER);
    EQ(cellGemClearStatusFlags(2, 1), CELL_GEM_ERROR_INVALID_PARAMETER);

    vm_write64(flags, 0xAAAAAAAAAAAAAAAAull);
    EQ(cellGemGetStatusFlags(0, GP(u64, flags)), CELL_OK);
    assert(vm_read64(flags) == 0);
    EQ(cellGemGetStatusFlags(2, GP(u64, flags)), CELL_GEM_ERROR_INVALID_PARAMETER);
    EQ(cellGemGetStatusFlags(0, NULL), CELL_GEM_ERROR_INVALID_PARAMETER);

    EQ(cellGemEnableMagnetometer(0, 1), CELL_GEM_NOT_CONNECTED);
    EQ(cellGemEnableMagnetometer(0, 0), CELL_GEM_NOT_CONNECTED);
    EQ(cellGemEnableMagnetometer(2, 1), CELL_GEM_ERROR_INVALID_PARAMETER);
    EQ(cellGemEnableCameraPitchAngleCorrection(1), CELL_OK);

    /* Update order: finish without start, a misaligned frame still opens the update, NULL frame = NO_VIDEO. */
    EQ(cellGemUpdateFinish(), 0x80121807u);
    EQ(cellGemUpdateStart(GP(const void, 0x1B3E0), 0), 0x80121805u);
    EQ(cellGemUpdateStart(GP(const void, 0x1B3E0), 0), 0x80121806u);
    EQ(cellGemUpdateFinish(), CELL_GEM_NO_VIDEO);
    EQ(cellGemUpdateFinish(), 0x80121807u);
    EQ(cellGemUpdateStart(NULL, 0), CELL_GEM_NO_VIDEO);
    EQ(cellGemUpdateFinish(), CELL_GEM_NO_VIDEO);
    EQ(cellGemCalibrate(0), CELL_EBUSY);              /* the update did not end the calibration */

    /* The 128-byte bound: +0x01..+0x40 past a boundary are misaligned, +0x80 and +0x100 are not. A misaligned
     * frame leaves the status of the last NULL or aligned frame for the finish. */
    EQ(cellGemUpdateStart(GP(const void, 0x2040), 0), 0x80121805u);
    EQ(cellGemUpdateFinish(), CELL_GEM_NO_VIDEO);     /* the NULL frame's */
    EQ(cellGemUpdateStart(GP(const void, 0x2080), 0), CELL_OK);
    EQ(cellGemUpdateFinish(), CELL_OK);
    EQ(cellGemUpdateStart(GP(const void, 0x2001), 0), 0x80121805u);
    EQ(cellGemUpdateFinish(), CELL_OK);               /* the aligned frame's */
    EQ(cellGemUpdateStart(GP(const void, 0x2010), 0), 0x80121805u);
    EQ(cellGemUpdateFinish(), CELL_OK);
    EQ(cellGemUpdateStart(GP(const void, 0x2100), 0x1000), CELL_OK);
    EQ(cellGemUpdateFinish(), CELL_OK);

    /* cellGemGetInertialState: 7 (TIME_OUT_OF_RANGE) for any flag and timestamp, buffer untouched. */
    memset(vm_base + 0x500, 0xAA, 128);
    for (u32 f = 0; f <= 4; f++)
        EQ(cellGemGetInertialState(0, f, 0, GP(void, 0x500)), CELL_GEM_TIME_OUT_OF_RANGE);
    EQ(cellGemGetInertialState(1, 0, 1, GP(void, 0x500)), CELL_GEM_TIME_OUT_OF_RANGE);
    EQ(cellGemGetInertialState(0, 0, 0x7FFFFFFF, GP(void, 0x500)), CELL_GEM_TIME_OUT_OF_RANGE);
    for (int i = 0; i < 128; i++) assert(vm_base[0x500 + i] == 0xAA);
    EQ(cellGemGetInertialState(2, 0, 0, GP(void, 0x500)), CELL_GEM_ERROR_INVALID_PARAMETER);
    EQ(cellGemGetInertialState(0, 0, 0, NULL), CELL_GEM_ERROR_INVALID_PARAMETER);

    EQ(cellGemEnd(), CELL_OK);
    EQ(cellGemGetState(0, 0, 0, pstate), CELL_GEM_ERROR_NOT_INITIALIZED);
    EQ(cellGemGetInertialState(0, 0, 0, GP(void, 0x500)), CELL_GEM_ERROR_NOT_INITIALIZED);
    EQ(cellGemEnd(), CELL_GEM_ERROR_NOT_INITIALIZED);
    EQ(cellGemInit(pattr), CELL_OK);
    EQ(cellGemCalibrate(0), CELL_OK);                 /* End/Init cleared it */
    /* ...but not the update status: a misaligned frame still finishes with the last aligned frame's 0. */
    EQ(cellGemUpdateStart(GP(const void, 0x2040), 0), 0x80121805u);
    EQ(cellGemUpdateFinish(), CELL_OK);
    EQ(cellGemEnd(), CELL_OK);
    free(vm_base);
    puts("cellGem matches fw 4.93 libgem with no Move attached");
    return 0;
}
