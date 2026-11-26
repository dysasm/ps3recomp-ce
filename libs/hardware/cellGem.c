/*
 * ps3recomp - cellGem HLE implementation
 *
 * No PlayStation Move is ever attached. The return values follow firmware 4.93
 * libgem.sprx as measured with clean-room probe ELFs on stock RPCS3 (LLE libgem
 * on a real SPURS instance, no camera, no Move):
 *  - every call before cellGemInit -> NOT_INITIALIZED;
 *  - a per-controller call with gemNum >= the maxConnect given to cellGemInit
 *    -> INVALID_PARAMETER;
 *  - "not connected" and "no video" come back as positive status values
 *    (CELL_GEM_NOT_CONNECTED, CELL_GEM_NO_VIDEO), not as errors.
 */

#include "cellGem.h"
#include <stdio.h>
#include <string.h>
#include "../../runtime/ppu/ppu_memory.h"   /* GUEST_PTR, vm_read/vm_write: guest EA -> host */

/* Internal state */

static int s_initialized = 0;
static u32 s_max_connect = 0;
static int s_calibrating[CELL_GEM_MAX_NUM];
static int s_update_open = 0;        /* between cellGemUpdateStart and cellGemUpdateFinish */
/* What cellGemUpdateFinish answers: the video status of the last update that
 * set one. fw 4.93 starts with NO_VIDEO when the module loads and keeps the
 * value across cellGemEnd/cellGemInit (an aligned frame, End, Init, then a
 * misaligned frame: the finish answers 0). */
static s32 s_update_status = CELL_GEM_NO_VIDEO;

static void gem_reset_state(void)
{
    memset(s_calibrating, 0, sizeof(s_calibrating));
    s_update_open = 0;
}

/* NOT_INITIALIZED before init, INVALID_PARAMETER past maxConnect, else 0. */
static s32 gem_check(u32 gemNum)
{
    if (!s_initialized) return (s32)CELL_GEM_ERROR_NOT_INITIALIZED;
    if (gemNum >= s_max_connect) return (s32)CELL_GEM_ERROR_INVALID_PARAMETER;
    return 0;
}

/* API */

/* fw 4.93: maxConnect must be 1..4 and spurs non-NULL (INVALID_PARAMETER);
 * a NULL memoryPtr is accepted (the library allocates) and version is not
 * checked. A second init -> ALREADY_INITIALIZED. */
s32 cellGemInit(const CellGemAttribute* attr)
{
    printf("[cellGem] Init()\n");
    if (s_initialized)
        return (s32)CELL_GEM_ERROR_ALREADY_INITIALIZED;
    if (!attr) return (s32)CELL_GEM_ERROR_INVALID_PARAMETER;
    const u32 attr_ea = (u32)(uintptr_t)attr;
    const u32 max_connect = vm_read32(attr_ea + 4);   /* maxConnect */
    const u32 spurs = vm_read32(attr_ea + 12);        /* spurs */
    if (max_connect == 0 || max_connect > CELL_GEM_MAX_NUM || !spurs)
        return (s32)CELL_GEM_ERROR_INVALID_PARAMETER;
    s_max_connect = max_connect;
    gem_reset_state();
    s_initialized = 1;
    return CELL_OK;
}

s32 cellGemEnd(void)
{
    /* fw 4.93 libgem: cellGemEnd before cellGemInit -> NOT_INITIALIZED. */
    if (!s_initialized) return (s32)CELL_GEM_ERROR_NOT_INITIALIZED;
    printf("[cellGem] End()\n");
    s_initialized = 0;
    gem_reset_state();
    return CELL_OK;
}

/* fw 4.93: maxConnect as given to init, nowConnect 0, status[] and port[] 0. */
s32 cellGemGetInfo(CellGemInfo* info)
{
    if (!s_initialized) return (s32)CELL_GEM_ERROR_NOT_INITIALIZED;
    if (!info) return (s32)CELL_GEM_ERROR_INVALID_PARAMETER;

    u32 info_ea = (u32)(uintptr_t)info;
    for (u32 o = 0; o < sizeof(CellGemInfo); o += 4)
        vm_write32(info_ea + o, 0);
    vm_write32(info_ea + 0, s_max_connect);   /* maxConnect */
    vm_write32(info_ea + 4, 0);               /* nowConnect: none      */
    for (u32 i = 0; i < CELL_GEM_MAX_NUM; i++)
        vm_write32(info_ea + 8 + i * 4, CELL_GEM_STATUS_DISCONNECTED);
    return CELL_OK;
}

s32 cellGemGetState(u32 gemNum, u32 flag, u64 timestamp, CellGemState* state)
{
    (void)flag; (void)timestamp;
    const s32 rc = gem_check(gemNum);
    if (rc) return rc;
    if (!state) return (s32)CELL_GEM_ERROR_INVALID_PARAMETER;
    /* Not an error code: a title keeps the result as the controller's status,
     * and one that gets anything but CELL_GEM_NOT_CONNECTED for a missing
     * controller treats it as one that needs calibrating. fw 4.93 leaves the
     * state buffer untouched. */
    return CELL_GEM_NOT_CONNECTED;
}

/* fw 4.93 with no Move: CELL_GEM_TIME_OUT_OF_RANGE (7) for every flag (0..4
 * measured, none rejected) and every timestamp (0, 1, 0x7FFFFFFF, now), also
 * after an accepted camera frame; the state buffer is left untouched.
 * NOT_INITIALIZED before init and after end, INVALID_PARAMETER past maxConnect
 * or for a NULL state. */
s32 cellGemGetInertialState(u32 gemNum, u32 flag, u64 timestamp, void* inertialState)
{
    (void)flag; (void)timestamp;
    const s32 rc = gem_check(gemNum);
    if (rc) return rc;
    if (!inertialState) return (s32)CELL_GEM_ERROR_INVALID_PARAMETER;
    return CELL_GEM_TIME_OUT_OF_RANGE;
}

/* fw 4.93: 1 for hues 0..359, INVALID_PARAMETER above. */
s32 cellGemIsTrackableHue(u32 hue)
{
    if (!s_initialized) return (s32)CELL_GEM_ERROR_NOT_INITIALIZED;
    if (hue > CELL_GEM_MAX_HUE) return (s32)CELL_GEM_ERROR_INVALID_PARAMETER;
    return 1;
}

/* fw 4.93: *hue = 0 and NOT_A_HUE for a controller with no tracked hue. */
s32 cellGemGetTrackerHue(u32 gemNum, u32* hue)
{
    const s32 rc = gem_check(gemNum);
    if (rc) return rc;
    if (!hue) return (s32)CELL_GEM_ERROR_INVALID_PARAMETER;
    vm_write32((u32)(uintptr_t)hue, 0);
    return (s32)CELL_GEM_ERROR_NOT_A_HUE;
}

s32 cellGemGetHue(u32 gemNum, u32* hue)
{
    return cellGemGetTrackerHue(gemNum, hue);
}

/* fw 4.93: NULL reqHues -> INVALID_PARAMETER; NULL resHues -> OK; otherwise
 * resHues[0..maxConnect-1] = CELL_GEM_DONT_TRACK_HUE whatever was asked. */
s32 cellGemTrackHues(const u32* reqHues, u32* resHues)
{
    if (!s_initialized) return (s32)CELL_GEM_ERROR_NOT_INITIALIZED;
    if (!reqHues) return (s32)CELL_GEM_ERROR_INVALID_PARAMETER;
    if (resHues) {
        const u32 res_ea = (u32)(uintptr_t)resHues;
        for (u32 i = 0; i < s_max_connect; i++)
            vm_write32(res_ea + 4 * i, CELL_GEM_DONT_TRACK_HUE);
    }
    return CELL_OK;
}

/* fw 4.93: OK, then CELL_EBUSY until cellGemInvalidateCalibration,
 * cellGemReset or cellGemEnd (an update or ClearStatusFlags does not end it). */
s32 cellGemCalibrate(u32 gemNum)
{
    const s32 rc = gem_check(gemNum);
    if (rc) return rc;
    if (s_calibrating[gemNum]) return (s32)CELL_EBUSY;
    s_calibrating[gemNum] = 1;
    return CELL_OK;
}

s32 cellGemInvalidateCalibration(u32 gemNum)
{
    const s32 rc = gem_check(gemNum);
    if (rc) return rc;
    s_calibrating[gemNum] = 0;
    return CELL_OK;
}

s32 cellGemGetStatusFlags(u32 gemNum, u64* flags)
{
    const s32 rc = gem_check(gemNum);
    if (rc) return rc;
    if (!flags) return (s32)CELL_GEM_ERROR_INVALID_PARAMETER;
    vm_write64((u32)(uintptr_t)flags, 0);
    return CELL_OK;
}

s32 cellGemClearStatusFlags(u32 gemNum, u64 mask)
{
    (void)mask;
    const s32 rc = gem_check(gemNum);
    if (rc) return rc;
    return CELL_OK;
}

/* fw 4.93: a NULL camera frame -> CELL_GEM_NO_VIDEO, and the finish answers
 * NO_VIDEO; a 128-byte aligned frame is accepted (no Move to track in it) and
 * the finish answers 0. A frame that is not 128-byte aligned -> INVALID_ALIGNMENT
 * (measured at +0x01..+0x40 past a 128-byte boundary; +0x80 and +0x100 are
 * accepted); the update is still open, and its finish answers whatever the
 * last NULL or aligned frame left (NO_VIDEO before any). A second start
 * before the finish -> UPDATE_NOT_FINISHED. */
s32 cellGemUpdateStart(const void* cameraFrame, u64 timestamp)
{
    (void)timestamp;
    if (!s_initialized) return (s32)CELL_GEM_ERROR_NOT_INITIALIZED;
    if (s_update_open) return (s32)CELL_GEM_ERROR_UPDATE_NOT_FINISHED;
    s_update_open = 1;
    const u32 frame = (u32)(uintptr_t)cameraFrame;
    if (!frame) {
        s_update_status = CELL_GEM_NO_VIDEO;
        return CELL_GEM_NO_VIDEO;
    }
    if (frame & 127u)
        return (s32)CELL_GEM_ERROR_INVALID_ALIGNMENT;
    s_update_status = CELL_OK;
    return CELL_OK;
}

s32 cellGemUpdateFinish(void)
{
    if (!s_initialized) return (s32)CELL_GEM_ERROR_NOT_INITIALIZED;
    if (!s_update_open) return (s32)CELL_GEM_ERROR_UPDATE_NOT_STARTED;
    s_update_open = 0;
    return s_update_status;
}

s32 cellGemReset(u32 gemNum)
{
    const s32 rc = gem_check(gemNum);
    if (rc) return rc;
    s_calibrating[gemNum] = 0;
    return CELL_OK;
}

/* fw 4.93: CELL_GEM_NOT_CONNECTED for any enable value. */
s32 cellGemEnableMagnetometer(u32 gemNum, s32 enable)
{
    (void)enable;
    const s32 rc = gem_check(gemNum);
    if (rc) return rc;
    return CELL_GEM_NOT_CONNECTED;
}

s32 cellGemEnableCameraPitchAngleCorrection(s32 enable)
{
    (void)enable;
    if (!s_initialized) return (s32)CELL_GEM_ERROR_NOT_INITIALIZED;
    return CELL_OK;
}

/* cellGemGetMemorySize(s32 max_connect): the memory cellGemInit wants for that
 * many controllers. fw 4.93: 0x120000 for 1 and 2, 0x140000 for 3 and 4,
 * INVALID_PARAMETER for 0, 5 and -1. It needs no cellGemInit, and a title may
 * ask before init. */
s32 cellGemGetMemorySize(s32 max_connect)
{
    if (max_connect <= 0 || max_connect > CELL_GEM_MAX_NUM)
        return (s32)CELL_GEM_ERROR_INVALID_PARAMETER;
    return max_connect <= 2 ? 0x120000 : 0x140000;
}
