/* cellGame's free space is measured on the volume the content goes to, also when the free space is the first thing
 * asked: before the content root was resolved the query fell back to the relative default, so to the volume of the
 * process's working directory. The host's free-space call is replaced; each path it is asked for is recorded. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
static char first[1024];
static int queries;
static void note(const char* path)
{
    if (!queries++) snprintf(first, sizeof first, "%s", path);
}
#ifdef _WIN32
#include <windows.h>
#undef GetDiskFreeSpaceExA
static BOOL test_free(const char* path, ULARGE_INTEGER* avail)
{
    note(path);
    avail->QuadPart = 1024 * 1024;
    return TRUE;
}
#define GetDiskFreeSpaceExA(path, avail, total, all) test_free(path, avail)
#else
#include <sys/statvfs.h>
static int test_free(const char* path, struct statvfs* out)
{
    note(path);
    memset(out, 0, sizeof *out);
    out->f_frsize = out->f_bsize = 4096;
    out->f_bavail = 256;
    return 0;
}
#define statvfs(path, out) test_free(path, out)
#endif
#include "../cellGame.c"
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
ps3_guest_caller_fn g_ps3_guest_caller;
const char* ppu_vfs_root = "/test-volume/title";

int main(void)
{
#ifdef _WIN32
    _putenv("PS3_HDD0_ROOT=");
#else
    unsetenv("PS3_HDD0_ROOT");
#endif
    const s32 kb = content_free_kb();
    if (kb != 1024 || strcmp(first, "/test-volume/title/game") != 0) {
        printf("FAIL: %d KB, measured at '%s'\n", (int)kb, first);
        return 1;
    }
    puts("Game free space is measured on the content root: PASS");
    return 0;
}
