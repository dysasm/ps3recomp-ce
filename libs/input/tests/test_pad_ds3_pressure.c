/* A DualShock 3 that SDL reads with its own PS3 driver -- macOS, or Windows
 * under SDL 3 through Sony's sixaxis.sys or DsHidMini's SXS mode -- hands its
 * pressure-sensitive buttons over as joystick axes 6-15. cellPad puts them in
 * the PRESS words of cellPadGetData with press mode on, keeps a partial press
 * partial (the digital bit is set at a light touch, as on the console), and
 * leaves every other pad at 0/255: a PS3-type pad with only the six axes of a
 * plain gamepad (a DS3 in an XInput or DirectInput mode), and a pad of
 * another family whatever axes it has.
 *
 *   clang -std=gnu17 -I include $(sdl2-config --cflags) -I "$(sdl2-config --prefix)/include" \
 *         libs/input/tests/test_pad_ds3_pressure.c $(sdl2-config --libs) -o /tmp/test_pad_ds3_pressure \
 *     && /tmp/test_pad_ds3_pressure
 *
 * SDL 3: add -DPS3RECOMP_PAD_USE_SDL3 and build against SDL3. Windows: see
 * pad_test_host.h. No controller is opened: the test defines the SDL calls the
 * backend makes over one fake pad.
 */
#include "../cellPad.c"
#include <assert.h>
#include "pad_test_host.h"
uint8_t* vm_base;
uint32_t ppu_vm_size;
int g_resv_store_active;
uint32_t g_ww_lo, g_ww_hi;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
u32 cellGcm_flip_request_count(void) { return 0; }
void spu_coh_notify_write(uint32_t a) { (void)a; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}

/* ---- the fake SDL: one pad -------------------------------------------------- */
static int      s_pad;          /* its handle is this address */
static int      s_type;         /* SDL_CONTROLLER_TYPE_* */
static int      s_naxes;
static Sint16   s_axis[16];
static uint32_t s_buttons;      /* SDL_GameControllerButton bits */
#define PAD_ID 5

#if PAD_SDL3
SDL_JoystickID* SDL_GetJoysticks(int* count)
{
    SDL_JoystickID* ids = (SDL_JoystickID*)SDL_malloc(sizeof(SDL_JoystickID) * 2);
    ids[0] = PAD_ID; ids[1] = 0;
    if (count) *count = 1;
    return ids;
}
bool SDL_IsGamepad(SDL_JoystickID id) { return id == PAD_ID; }
SDL_GUID SDL_GetJoystickGUIDForID(SDL_JoystickID id) { SDL_GUID g; memset(&g, 0, sizeof g); g.data[0] = (Uint8)id; return g; }
SDL_Gamepad* SDL_OpenGamepad(SDL_JoystickID id) { return id == PAD_ID ? (SDL_Gamepad*)&s_pad : NULL; }
#else
int SDL_NumJoysticks(void) { return 1; }
SDL_bool SDL_IsGameController(int idx) { return idx == 0 ? SDL_TRUE : SDL_FALSE; }
SDL_JoystickID SDL_JoystickGetDeviceInstanceID(int idx) { return idx == 0 ? PAD_ID : -1; }
SDL_JoystickGUID SDL_JoystickGetDeviceGUID(int idx) { SDL_JoystickGUID g; memset(&g, 0, sizeof g); g.data[0] = (Uint8)idx; return g; }
SDL_GameController* SDL_GameControllerOpen(int idx) { return idx == 0 ? (SDL_GameController*)&s_pad : NULL; }
#endif
void SDL_GameControllerClose(SDL_GameController* gc) { (void)gc; }
SDL_bool SDL_GameControllerGetAttached(SDL_GameController* gc) { return gc == (SDL_GameController*)&s_pad ? SDL_TRUE : SDL_FALSE; }
SDL_Joystick* SDL_GameControllerGetJoystick(SDL_GameController* gc) { return (SDL_Joystick*)gc; }
SDL_JoystickID SDL_JoystickInstanceID(SDL_Joystick* js) { return js ? (SDL_JoystickID)PAD_ID : (SDL_JoystickID)-1; }
SDL_GameControllerType SDL_GameControllerGetType(SDL_GameController* gc) { (void)gc; return (SDL_GameControllerType)s_type; }
const char* SDL_GameControllerName(SDL_GameController* gc) { (void)gc; return "Fake pad"; }
Uint16 SDL_GameControllerGetVendor(SDL_GameController* gc) { (void)gc; return 0x054c; }
Uint16 SDL_GameControllerGetProduct(SDL_GameController* gc) { (void)gc; return 0x0268; }
PADT_RUMBLE_RET SDL_GameControllerRumble(SDL_GameController* gc, Uint16 lo, Uint16 hi, Uint32 ms)
{ (void)gc; (void)lo; (void)hi; (void)ms; return PADT_RUMBLE_OK; }
PADT_BUTTON_RET SDL_GameControllerGetButton(SDL_GameController* gc, SDL_GameControllerButton b)
{ (void)gc; return (PADT_BUTTON_RET)((s_buttons >> b) & 1u); }
Sint16 SDL_GameControllerGetAxis(SDL_GameController* gc, SDL_GameControllerAxis a) { (void)gc; (void)a; return 0; }
int SDL_JoystickNumAxes(SDL_Joystick* js) { (void)js; return s_naxes; }
Sint16 SDL_JoystickGetAxis(SDL_Joystick* js, int axis)
{
    (void)js;
    assert(axis >= 0 && axis < s_naxes);
    return s_axis[axis];
}
void SDL_GameControllerUpdate(void) {}
Uint32 SDL_WasInit(Uint32 flags) { (void)flags; return flags; }
PADT_INIT_RET SDL_InitSubSystem(Uint32 flags) { (void)flags; return PADT_INIT_OK; }
const char* SDL_GetError(void) { return "fake"; }

/* ---- helpers ---------------------------------------------------------------- */
/* Pressure as SDL's PS3 driver reports it: 0..255 -> -32768..32767. */
static Sint16 pressure_axis(int v) { return (Sint16)(v * 257 - 32768); }
/* button[k] of a fresh cellPadGetData(0), host order. */
static unsigned word_k(int k)
{
    const uint32_t ea = 0x2000;
    usleep((PAD_POLL_INTERVAL_MS + 2) * 1000);
    assert(cellPadGetData(0, (CellPadData*)(uintptr_t)ea) == CELL_OK);
    const uint8_t* b = vm_base + ea + 4 + k * 2;
    return (unsigned)b[0] << 8 | b[1];
}
/* Axis 6+k is, in order: Cross Circle Square Triangle L1 R1 Up Down Left Right. */
static const int k_press_word[10] = {
    CELL_PAD_BTN_OFFSET_PRESS_CROSS, CELL_PAD_BTN_OFFSET_PRESS_CIRCLE,
    CELL_PAD_BTN_OFFSET_PRESS_SQUARE, CELL_PAD_BTN_OFFSET_PRESS_TRIANGLE,
    CELL_PAD_BTN_OFFSET_PRESS_L1, CELL_PAD_BTN_OFFSET_PRESS_R1,
    CELL_PAD_BTN_OFFSET_PRESS_UP, CELL_PAD_BTN_OFFSET_PRESS_DOWN,
    CELL_PAD_BTN_OFFSET_PRESS_LEFT, CELL_PAD_BTN_OFFSET_PRESS_RIGHT,
};

static void set_pad(int type, int naxes)
{
    s_type = type;
    s_naxes = naxes;
    for (int i = 0; i < 16; i++) s_axis[i] = i < 6 ? 0 : pressure_axis(0);
    s_buttons = 0;
}

static void run(int type, int naxes, int expect_pressure)
{
    set_pad(type, naxes);
    usleep((PAD_POLL_INTERVAL_MS + 2) * 1000);   /* cellPadInit's own sweep is not throttled away */
    assert(cellPadInit(1) == CELL_OK);
    assert(!s_sdl_thread);
    assert(s_sdl_controllers[0] == (SDL_GameController*)&s_pad);
    assert(cellPadSetPressMode(0, 1) == CELL_OK);

    /* At rest: no pressure anywhere. */
    for (int k = 0; k < 10; k++) assert(word_k(k_press_word[k]) == 0);

    /* Each button pressed part of the way, its digital bit set as a DS3 sets
     * it at a light touch: a different level on every axis. */
    s_buttons = 1u << SDL_CONTROLLER_BUTTON_A | 1u << SDL_CONTROLLER_BUTTON_B | 1u << SDL_CONTROLLER_BUTTON_X |
                1u << SDL_CONTROLLER_BUTTON_Y | 1u << SDL_CONTROLLER_BUTTON_LEFTSHOULDER |
                1u << SDL_CONTROLLER_BUTTON_RIGHTSHOULDER | 1u << SDL_CONTROLLER_BUTTON_DPAD_UP |
                1u << SDL_CONTROLLER_BUTTON_DPAD_DOWN | 1u << SDL_CONTROLLER_BUTTON_DPAD_LEFT |
                1u << SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
    for (int k = 0; k < 10 && naxes >= 16; k++) s_axis[6 + k] = pressure_axis(20 + 20 * k);
    for (int k = 0; k < 10; k++) {
        const unsigned got = word_k(k_press_word[k]);
        if (expect_pressure) assert(got == (unsigned)(20 + 20 * k));
        else                 assert(got == 255);   /* digital only: full */
    }

    /* All the way down reads 255; let go reads 0. */
    for (int k = 0; k < 10 && naxes >= 16; k++) s_axis[6 + k] = pressure_axis(255);
    for (int k = 0; k < 10; k++) assert(word_k(k_press_word[k]) == 255);
    set_pad(type, naxes);
    for (int k = 0; k < 10; k++) assert(word_k(k_press_word[k]) == 0);

    assert(cellPadEnd() == CELL_OK);
}

int main(void)
{
    setenv("PAD_NO_KEYBOARD", "1", 1);
    vm_base = mmap(NULL, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(vm_base != MAP_FAILED);

    run(SDL_CONTROLLER_TYPE_PS3, 16, 1);   /* SDL's PS3 driver: the pressure axes */
    run(SDL_CONTROLLER_TYPE_PS3, 6, 0);    /* a DS3 read as a plain gamepad */
    run(SDL_CONTROLLER_TYPE_PS4, 16, 0);   /* another family: its extra axes are not pressure */

    printf("test_pad_ds3_pressure: ok\n");
    return 0;
}
