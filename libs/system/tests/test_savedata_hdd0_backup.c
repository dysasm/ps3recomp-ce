/* cellSaveData: PS3_HDD0_ROOT fallback and opt-in PS3_SAVEDATA_BACKUPS pruning. */
#ifdef _WIN32
#  ifndef _CRT_SECURE_NO_WARNINGS
#    define _CRT_SECURE_NO_WARNINGS
#  endif
#endif

#include "../cellSaveData.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
int vm_commit_reserved(void* p, uint64_t n) { (void)p; (void)n; return 0; }
void vm_watch_touch(uint32_t ea, uint32_t len) { (void)ea; (void)len; }
void ps3_hle_register_ctx(uint32_t nid, const char* name, void (*fn)(ppu_context*)) { (void)nid; (void)name; (void)fn; }
ps3_guest_caller_fn g_ps3_guest_caller;

static int g_fails;
#define CHECK(cond, ...) do { \
    if (!(cond)) { fprintf(stderr, "FAIL line %d: ", __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); g_fails++; } \
} while (0)

static void set_env_var(const char* name, const char* val)
{
#ifdef _WIN32
    _putenv_s(name, val ? val : "");
#else
    if (val) setenv(name, val, 1);
    else unsetenv(name);
#endif
}

static void put_file(const char* path, const char* text)
{
    FILE* f = fopen(path, "wb");
    CHECK(f != NULL, "fopen write %s", path);
    if (!f) return;
    fputs(text, f);
    fclose(f);
}

static void expect_file(const char* path, const char* text)
{
    char buf[64] = {0};
    FILE* f = fopen(path, "rb");
    CHECK(f != NULL, "fopen read %s", path);
    if (!f) return;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    CHECK(n == strlen(text) && memcmp(buf, text, n) == 0,
          "file %s got '%.*s' want '%s'", path, (int)n, buf, text);
}

static void rm_tree(const char* path)
{
#ifdef _WIN32
    char search[1200];
    snprintf(search, sizeof search, "%s\\*", path);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(search, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            char child[1200];
            snprintf(child, sizeof child, "%s\\%s", path, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) rm_tree(child);
            else DeleteFileA(child);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(path);
#else
    DIR* d = opendir(path);
    if (d) {
        struct dirent* de;
        while ((de = readdir(d)) != NULL) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            char child[1200];
            snprintf(child, sizeof child, "%s/%s", path, de->d_name);
            HOST_STAT_T st;
            if (HOST_STAT(child, &st) == 0 && S_ISDIR(st.st_mode)) rm_tree(child);
            else remove(child);
        }
        closedir(d);
    }
    rmdir(path);
#endif
}

int main(void)
{
    char root[512];
#ifdef _WIN32
    char tmp[MAX_PATH];
    DWORD n = GetTempPathA((DWORD)sizeof tmp, tmp);
    CHECK(n > 0 && n < sizeof tmp, "GetTempPathA");
    snprintf(root, sizeof root, "%sps3recomp-hdd0-backup-%lu", tmp, (unsigned long)GetCurrentProcessId());
    for (char* p = root; *p; p++) if (*p == '\\') *p = '/';
    ensure_dirs(root);
#else
    snprintf(root, sizeof root, "/tmp/ps3recomp-hdd0-backup-XXXXXX");
    CHECK(mkdtemp(root) != NULL, "mkdtemp");
#endif

    set_env_var("PS3_SAVEDATA_ROOT", NULL);
    set_env_var("PS3_GAMEDATA_ROOT", NULL);
    set_env_var("PS3_HDD0_ROOT", root);
    set_env_var("PS3_SAVEDATA_BACKUPS", "2");

    /* 1. PS3_HDD0_ROOT alone moves the save root to home/00000001/savedata. */
    char save[1024], want[1024];
    build_save_path(save, sizeof save, "TEST00000");
    snprintf(want, sizeof want, "%s/home/00000001/savedata/TEST00000", root);
#ifdef _WIN32
    for (char* p = want; *p; p++) if (*p == '/') *p = '\\';
#endif
    CHECK(strcmp(save, want) == 0, "save path '%s' != '%s'", save, want);

    /* 2. Three saves over one directory keep the two newest backups, including PARAM.SFO. */
    ensure_dirs(save);
    char file[1100];
    snprintf(file, sizeof file, "%s/PARAM.SFO", save);
    put_file(file, "sfo");
    snprintf(file, sizeof file, "%s/DATA00.BIN", save);

    const char* const before[3] = { "first", "second", "third" };
    for (int i = 0; i < 3; i++) {
        put_file(file, before[i]);
        save_backup(save, "TEST00000");
    }

    char broot[1100];
    snprintf(broot, sizeof broot, "%s/home/00000001/savedata_backup/TEST00000", root);
    char names[8][64];
    const int have = list_subdirs(broot, names, 8);
    CHECK(have == 2, "backup count %d != 2", have);
    if (have == 2) {
        snprintf(file, sizeof file, "%s/%s/DATA00.BIN", broot, names[0]);
        expect_file(file, "second");
        snprintf(file, sizeof file, "%s/%s/DATA00.BIN", broot, names[1]);
        expect_file(file, "third");
        snprintf(file, sizeof file, "%s/%s/PARAM.SFO", broot, names[1]);
        expect_file(file, "sfo");
    }

    rm_tree(root);
    if (g_fails) return 1;
    puts("PASS test_savedata_hdd0_backup");
    return 0;
}
