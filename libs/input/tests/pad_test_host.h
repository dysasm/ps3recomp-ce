/* What the cellPad tests share, included after "../cellPad.c".
 *
 * The host: the tests were written against POSIX (mmap for guest memory,
 * usleep, setenv). On Windows the same three come from Win32, so the SDL tests
 * run there too, against SDL2.dll or SDL3.dll (copy it beside the test exe:
 * cellPadInit loads it from there, as the port does).
 *
 * The fake SDL: each test defines the SDL calls cellPad's backend makes, and
 * those take precedence over the library's. cellPad.c writes the backend in
 * SDL 2's names and, built with PS3RECOMP_PAD_USE_SDL3, maps them onto SDL 3's
 * (SDL_ENABLE_OLD_NAMES), so a fake written as SDL_GameControllerRumble
 * defines SDL_RumbleGamepad there. What does not map is a return type that
 * changed: those are spelled PADT_* below, and the calls SDL 3 has no old name
 * for (its device list, its thread start, its event switches) are faked under
 * #if PAD_SDL3 in the tests that need them.
 */
#ifndef PAD_TEST_HOST_H
#define PAD_TEST_HOST_H

#ifdef _WIN32
  #include <stdlib.h>
  #define PROT_READ   1
  #define PROT_WRITE  2
  #define MAP_PRIVATE 2
  #define MAP_ANON    0x20
  #define MAP_FAILED  ((void*)-1)
  static void* mmap(void* addr, size_t len, int prot, int flags, int fd, long off)
  {
      (void)addr; (void)prot; (void)flags; (void)fd; (void)off;
      void* p = VirtualAlloc(NULL, len, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
      return p ? p : MAP_FAILED;
  }
  /* cellPad's clock there is GetTickCount64, which moves in steps of 10-16
   * ms: a test that sleeps one poll interval (a few ms) to get the next sweep
   * also waits out a step, or the poll sees no time pass. */
  static int usleep(unsigned us) { Sleep((us + 999) / 1000 + 16); return 0; }
  static int setenv(const char* name, const char* value, int overwrite)
  {
      if (!overwrite && getenv(name)) return 0;
      return _putenv_s(name, value);
  }
#else
  #include <unistd.h>
  #include <sys/mman.h>
#endif

#if PAD_SDL3
  #define PADT_RUMBLE_RET   bool     /* SDL_RumbleGamepad */
  #define PADT_RUMBLE_OK    true
  #define PADT_BUTTON_RET   bool     /* SDL_GetGamepadButton */
  #define PADT_INIT_RET     bool     /* SDL_InitSubSystem: true on success */
  #define PADT_INIT_OK      true
  #define PADT_KEYSTATE     bool     /* SDL_GetKeyboardState's array */
  #define PADT_NUM_SCANCODES SDL_SCANCODE_COUNT
#else
  #define PADT_RUMBLE_RET   int
  #define PADT_RUMBLE_OK    0
  #define PADT_BUTTON_RET   Uint8
  #define PADT_INIT_RET     int      /* 0 on success */
  #define PADT_INIT_OK      0
  #define PADT_KEYSTATE     Uint8
  #define PADT_NUM_SCANCODES SDL_NUM_SCANCODES
#endif

/* Windows builds both backends and picks SDL at cellPadInit, when the DLL
 * loads; a test that drives the SDL backend without cellPadInit says so. */
#if PAD_BACKEND_SDL2 && PAD_BACKEND_XINPUT
  #define PADT_USE_SDL() (s_pad_use_sdl = 1)
#else
  #define PADT_USE_SDL() ((void)0)
#endif

/* No pad thread: cellPadInit starts SDL itself and each guest poll sweeps
 * (the backend's own fallback), so every step happens in order. */
#if PAD_SDL3
  SDL_Thread* SDL_CreateThreadRuntime(SDL_ThreadFunction fn, const char* name, void* data,
                                      SDL_FunctionPointer begin, SDL_FunctionPointer end)
  { (void)fn; (void)name; (void)data; (void)begin; (void)end; return NULL; }
  void SDL_SetJoystickEventsEnabled(bool on) { (void)on; }
  void SDL_SetGamepadEventsEnabled(bool on) { (void)on; }
#elif defined(SDL_PASSED_BEGINTHREAD_ENDTHREAD)   /* SDL 2 on Windows: a macro over a 5-argument call */
  SDL_Thread* (SDL_CreateThread)(SDL_ThreadFunction fn, const char* name, void* data,
                                 pfnSDL_CurrentBeginThread begin, pfnSDL_CurrentEndThread end)
  { (void)fn; (void)name; (void)data; (void)begin; (void)end; return NULL; }
  int SDL_JoystickEventState(int state) { return state; }
  int SDL_GameControllerEventState(int state) { return state; }
#else
  SDL_Thread* SDL_CreateThread(SDL_ThreadFunction fn, const char* name, void* data)
  { (void)fn; (void)name; (void)data; return NULL; }
  int SDL_JoystickEventState(int state) { return state; }
  int SDL_GameControllerEventState(int state) { return state; }
#endif

#ifdef __APPLE__
/* cellPad.c's weak references to rsx_metal_backend.m: ld64 rejects an
 * undefined weak symbol without dynamic_lookup, so standalone pad fixtures
 * define them (no Metal window here). */
int rsx_metal_backend_key_down(unsigned keycode) { (void)keycode; return 0; }
int rsx_metal_backend_window_focused(void) { return 0; }
#endif

#endif
