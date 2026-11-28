/* cellPad's SDL backend asks SDL for face buttons by position, and does it
 * before the game-controller subsystem starts.
 *
 * SDL 2 maps a Nintendo controller by its printed labels unless
 * SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS is "0", which swaps Cross and
 * Circle (and Square and Triangle) against a PlayStation pad. The test records
 * every SDL_SetHint and SDL_InitSubSystem the backend makes, in order.
 *
 * The backend starts SDL on its pad thread (pad_sdl_start). Here
 * SDL_CreateThread fails, so cellPadInit starts it itself (the backend's own
 * fallback) and everything has happened when it returns.
 *
 *   clang -std=gnu17 -I include $(sdl2-config --cflags) -I "$(sdl2-config --prefix)/include" \
 *         libs/input/tests/test_pad_face_button_hint.c $(sdl2-config --libs) -o /tmp/test_pad_face_button_hint && /tmp/test_pad_face_button_hint
 *
 * SDL 3 (-DPS3RECOMP_PAD_USE_SDL3) names its buttons by position for every
 * pad and has no such hint: there the test checks that none is set, and that
 * the hints SDL 3 does need are set before the subsystem starts -- enhanced
 * reports (Bluetooth rumble) and, on Windows, the DualShock 3 sixaxis path.
 *
 * No controller is opened: the test defines the SDL calls the backend makes
 * (they take precedence over libSDL2's) over a system with no controllers.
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

/* ---- a fake SDL that keeps the order things were done in ------------------- */
static int s_inited;                       /* the controller subsystem is up */
static int s_init_calls;
static int s_labels_hint_seen;             /* a USE_BUTTON_LABELS hint was set ... */
static int s_labels_hint_before_init;      /* ... before the subsystem started */
static char s_labels_hint[16];
/* Every other hint: its last value and whether that came before the start. */
static struct { char name[64], value[16]; int before_init; } s_hints[32];
static int s_nhints;
static const char* hint_value(const char* name, int* before_init)
{
    for (int i = 0; i < s_nhints; i++)
        if (strcmp(s_hints[i].name, name) == 0) { *before_init = s_hints[i].before_init; return s_hints[i].value; }
    return NULL;
}

SDL_bool SDL_SetHint(const char* name, const char* value)
{
#ifdef SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS
    if (strcmp(name, SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS) == 0) {
        s_labels_hint_seen++;
        s_labels_hint_before_init = !s_inited;
        snprintf(s_labels_hint, sizeof s_labels_hint, "%s", value);
    }
#else
    if (strstr(name, "BUTTON_LABELS")) s_labels_hint_seen++;
#endif
    int i = 0;
    while (i < s_nhints && strcmp(s_hints[i].name, name) != 0) i++;
    if (i == s_nhints && s_nhints < 32) s_nhints++;
    if (i < 32) {
        snprintf(s_hints[i].name, sizeof s_hints[i].name, "%s", name);
        snprintf(s_hints[i].value, sizeof s_hints[i].value, "%s", value);
        s_hints[i].before_init = !s_inited;
    }
    return SDL_TRUE;
}
Uint32 SDL_WasInit(Uint32 flags) { return s_inited ? flags : 0; }
PADT_INIT_RET SDL_InitSubSystem(Uint32 flags)
{
    assert(flags == SDL_INIT_GAMECONTROLLER);
    s_init_calls++;
    s_inited = 1;
    return PADT_INIT_OK;
}
#if PAD_SDL3
SDL_JoystickID* SDL_GetJoysticks(int* count) { if (count) *count = 0; return NULL; }
#else
int SDL_NumJoysticks(void) { return 0; }
SDL_bool SDL_IsGameController(int idx) { (void)idx; return SDL_FALSE; }
#endif
void SDL_GameControllerUpdate(void) {}
const char* SDL_GetError(void) { return "fake"; }

/* The hints SDL 3 needs, set before its subsystem starts. */
static void check_sdl3_hints(void)
{
#if PAD_SDL3
    int before = 0;
    const char* v = hint_value(SDL_HINT_JOYSTICK_ENHANCED_REPORTS, &before);
    assert(v && strcmp(v, "1") == 0 && before);
#ifdef _WIN32
    v = hint_value(SDL_HINT_JOYSTICK_HIDAPI_PS3_SIXAXIS_DRIVER, &before);
    assert(v && strcmp(v, "1") == 0 && before);
#endif
#endif
}

int main(void)
{
    vm_base = mmap(NULL, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(vm_base != MAP_FAILED);

    /* Something else already started the controller subsystem: the hint is
     * still set, and the backend does not start it again. */
    s_inited = 1;
    assert(cellPadInit(4) == CELL_OK);
    assert(!s_sdl_thread);
    assert(s_init_calls == 0);
#if PAD_SDL3
    assert(s_labels_hint_seen == 0);   /* SDL 3: by position already */
#else
    assert(s_labels_hint_seen == 1);
    assert(strcmp(s_labels_hint, "0") == 0);
#endif
    assert(cellPadEnd() == CELL_OK);

    /* Nobody did: the hint is "0" and was set before the subsystem started. */
    s_inited = 0;
    s_labels_hint_seen = 0;
    s_nhints = 0;
    assert(cellPadInit(4) == CELL_OK);
    assert(s_init_calls == 1);
#if PAD_SDL3
    assert(s_labels_hint_seen == 0);
    check_sdl3_hints();
#else
    assert(s_labels_hint_seen == 1);
    assert(strcmp(s_labels_hint, "0") == 0);
    assert(s_labels_hint_before_init);
#endif
    assert(cellPadEnd() == CELL_OK);

    printf("test_pad_face_button_hint: ok\n");
    return 0;
}
