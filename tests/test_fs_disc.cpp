/* /dev_bdvd is read-only in all three file layers: the PPU cellFs handlers, the
 * cellFs library and the lv2 syscalls. Every answer in the tables is the one
 * RPCS3 gave a probe program that made the same calls on a disc with a file, a
 * directory and nothing else (include/ps3emu/fs_disc.h). After each call the
 * host's files must be what they were. The hard disk stays writable. */
#include "../runtime/ppu/ppu_fs.cpp"
#include "../runtime/syscalls/sys_fs.h"
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace fs = std::filesystem;

extern "C" {
uint8_t* vm_base;
uint32_t ppu_vm_size;
const char* edat_resolve(const char* p, char*, size_t) { return p; }
const char* edat_resolve_open(const char* p, char*, size_t) { return p; }
void vm_write32(uint64_t a, uint32_t v)
{ for (int i = 0; i < 4; i++) vm_base[a + i] = (uint8_t)(v >> (24 - 8 * i)); }
void vm_write64(uint64_t a, uint64_t v) { vm_write32(a, (uint32_t)(v >> 32)); vm_write32(a + 4, (uint32_t)v); }
void ppu_guest_caller(char* out, size_t n) { if (n) *out = 0; }
unsigned int ppu_prof_resolve_host(void*) { return 0; }
void ydkj_host_bt(const char*) {}
ps3_guest_caller_fn g_ps3_guest_caller;
void ps3_hle_register_ctx(uint32_t, const char*, void (*)(ppu_context*)) {}
void vm_watch_touch(uint32_t, uint32_t) {}
int vm_commit_reserved(void*, uint64_t) { return 1; }
void ppu_dump_guest_stack(ppu_context*, const char*) {}
void (*g_ps3_fs_host_path)(char*, size_t, const char*);
const char* cellGame_get_hdd_title_id(void) { return nullptr; }
/* what ppu_memory.h's inline stores reach for */
int g_resv_store_active;
void ppu_resv_break_store(uint64_t) {}
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
void spu_coh_notify_write(uint32_t) {}
uint32_t g_ww_lo, g_ww_hi;
void ps3_ww_report_inline(uint32_t, uint64_t, int) {}

int32_t lib_open(uint32_t path, int32_t flags, uint32_t fd);
int32_t lib_close(int32_t fd);
int32_t lib_truncate(uint32_t path);
int32_t lib_chmod(uint32_t path);
int32_t lib_mkdir(uint32_t path);
int32_t lib_unlink(uint32_t path);
int32_t lib_rename(uint32_t from, uint32_t to);
}

static int failures;
static fs::path s_disc, s_hdd;
enum { A = 0x1000, B = 0x1800, FD = 0x2000 };

static uint32_t rd32(uint32_t a)
{ return (uint32_t)vm_base[a] << 24 | vm_base[a + 1] << 16 | vm_base[a + 2] << 8 | vm_base[a + 3]; }
static std::string bytes(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

/* The files as they should be; puts them back after a call that changed them,
 * so that one failure is one failure. */
static void restore()
{
    fs::remove_all(s_disc); fs::remove_all(s_hdd);
    fs::create_directories(s_disc / "PS3_GAME/USRDIR/dir"); fs::create_directories(s_hdd / "game");
    std::ofstream(s_disc / "PS3_GAME/USRDIR/file.bin", std::ios::binary) << "disc file";
    std::ofstream(s_hdd / "game/hdd.bin", std::ios::binary) << "hdd file";
}
static bool untouched()
{
    int n = 0;
    for (auto& e : fs::recursive_directory_iterator(s_disc)) { (void)e; n++; }
    return n == 4 && fs::is_directory(s_disc / "PS3_GAME/USRDIR/dir") &&
           bytes(s_disc / "PS3_GAME/USRDIR/file.bin") == "disc file" && bytes(s_hdd / "game/hdd.bin") == "hdd file";
}
/* Any error. The host path a layer makes of "//", ".." or (lv2) a bare device
 * name is its own business and may be one that is not there; what matters is
 * that such a spelling is not a way around the disc being read-only. */
enum : uint32_t { REFUSED = 1 };
static void check(const char* layer, const char* call, const char* path, int flags, int32_t got, uint32_t want)
{
    const bool same = untouched();
    if ((want == REFUSED ? got >= 0 : (uint32_t)got != want) || !same) {
        fprintf(stderr, "FAIL %s %s('%s', 0%o): 0x%08X, want 0x%08X%s\n", layer, call, path, (unsigned)flags,
                (unsigned)got, (unsigned)want, same ? "" : "; the files changed");
        failures++;
    }
    if (!same) restore();
}

static int32_t ppu(void (*f)(ppu_context*), uint64_t a, uint64_t b, uint64_t c)
{
    ppu_context ctx{};
    ctx.gpr[3] = a; ctx.gpr[4] = b; ctx.gpr[5] = c;
    f(&ctx);
    return (int32_t)ctx.gpr[3];
}
static int32_t sc(int64_t (*f)(ppu_context*), uint64_t a, uint64_t b, uint64_t c)
{
    ppu_context ctx{};
    ctx.gpr[3] = a; ctx.gpr[4] = b; ctx.gpr[5] = c;
    return (int32_t)f(&ctx);
}
static void put(uint32_t at, const char* s) { strcpy((char*)vm_base + at, s); }

#define U "/dev_bdvd/PS3_GAME/USRDIR/"
static const struct { const char* path; int flags; uint32_t want; } k_opens[] = {
    {U "file.bin", 0, CELL_OK},        {U "file.bin", 1, CELL_EPERM},      {U "file.bin", 2, CELL_EPERM},
    {U "file.bin", 3, CELL_EPERM},     {U "file.bin", 0100, CELL_OK},      {U "file.bin", 0300, CELL_OK},
    {U "file.bin", 02000, CELL_OK},    {U "file.bin", 01000, CELL_EPERM},  {U "file.bin", 02001, CELL_EPERM},
    {U "file.bin", 0101, CELL_EPERM},  {U "file.bin", 0301, CELL_EPERM},   {U "file.bin", 01101, CELL_EPERM},
    {U "file.bin", 03100, CELL_EPERM},
    {U "missing.bin", 0, CELL_ENOENT}, {U "missing.bin", 1, CELL_ENOENT},  {U "missing.bin", 01000, CELL_ENOENT},
    {U "missing.bin", 02000, CELL_ENOENT}, {U "missing.bin", 0100, CELL_EPERM}, {U "missing.bin", 0101, CELL_EPERM},
    {U "missing.bin", 0301, CELL_EPERM}, {U "nodir/x.bin", 0101, CELL_EPERM}, {U "file.bin/x", 0101, CELL_EPERM},
    {U "dir", 1, CELL_EISDIR},         {U "dir", 2, CELL_EISDIR},          {U "dir", 0100, CELL_EISDIR},
    {U "dir", 0101, CELL_EISDIR},      {U "dir", 01000, CELL_EISDIR},
    {"/dev_bdvd", 0101, CELL_EISDIR},  {"/dev_bdvd/", 0101, CELL_EISDIR},
    {"//dev_bdvd//PS3_GAME/USRDIR/file.bin", 1, REFUSED}, {"/dev_bdvd/./PS3_GAME/USRDIR/file.bin", 1, CELL_EPERM},
    {"/dev_hdd0/../dev_bdvd/PS3_GAME/USRDIR/file.bin", 1, REFUSED},
};
static const struct { const char* from; const char* to; uint32_t want; } k_renames[] = {
    {U "file.bin", U "file2.bin", CELL_EROFS},     {U "missing.bin", U "m2.bin", CELL_EROFS},
    {U "dir", U "dir2", CELL_EROFS},               {U "file.bin", U "file.bin", CELL_EROFS},
    {U "file.bin", "/dev_hdd0/game/new.bin", CELL_EXDEV}, {"/dev_hdd0/game/hdd.bin", U "new.bin", CELL_EXDEV},
    {"/dev_hdd0/game/missing.bin", U "m2.bin", CELL_EXDEV},
};

int main()
{
    static uint8_t memory[0x4000];
    vm_base = memory; ppu_vm_size = sizeof memory;
    const fs::path root = fs::temp_directory_path() / ("ps3recomp_fs_disc_" + std::to_string(
#ifdef _WIN32
        (unsigned)GetCurrentProcessId()));
#else
        (unsigned)getpid()));
#endif
    s_disc = root / "disc"; s_hdd = root / "hdd";
    static std::string disc = s_disc.generic_string(), hdd = s_hdd.generic_string();
#ifdef _WIN32
    _putenv_s("PS3_VFS_ROOT", disc.c_str()); _putenv_s("PS3_HDD0_ROOT", hdd.c_str());
#else
    setenv("PS3_VFS_ROOT", disc.c_str(), 1); setenv("PS3_HDD0_ROOT", hdd.c_str(), 1);
#endif
    ppu_vfs_root = disc.c_str();
    restore();

    for (auto& o : k_opens) {
        put(A, o.path);
        vm_write32(FD, 0x12345678);
        int32_t rc = ppu(cellFsOpen, A, (uint32_t)o.flags, FD);
        if (rc == CELL_OK) ppu(cellFsClose, rd32(FD), 0, 0);
        check("ppu", "open", o.path, o.flags, rc, o.want);
        rc = lib_open(A, o.flags, FD);
        if (rc == CELL_OK) lib_close((int32_t)rd32(FD));
        check("lib", "open", o.path, o.flags, rc, o.want);
        rc = sc(sys_fs_open, A, (uint32_t)o.flags, FD);
        if (rc == CELL_OK) sc(sys_fs_close, rd32(FD), 0, 0);
        check("lv2", "open", o.path, o.flags, rc, strcmp(o.path, "/dev_bdvd") ? o.want : (uint32_t)REFUSED);
    }
    for (const char* p : {U "file.bin", U "missing.bin", U "dir", U "nodir/new", "/dev_bdvd", "/dev_bdvd/",
                          "//dev_bdvd//PS3_GAME/USRDIR/file.bin"}) {
        const std::string s = p;
        const bool dir = s == U "dir" || s == "/dev_bdvd" || s == "/dev_bdvd/";
        const uint32_t unlinked = dir ? CELL_EISDIR : CELL_EROFS;
        put(A, p);
        check("ppu", "unlink", p, 0, ppu(cellFsUnlink, A, 0, 0), unlinked);
        check("lib", "unlink", p, 0, lib_unlink(A), unlinked);
        check("lv2", "unlink", p, 0, sc(sys_fs_unlink, A, 0, 0), s == "/dev_bdvd" ? (uint32_t)REFUSED : unlinked);
        check("ppu", "mkdir", p, 0, ppu(cellFsMkdir, A, 0777, 0), CELL_EROFS);
        check("lib", "mkdir", p, 0, lib_mkdir(A), CELL_EROFS);
        check("lv2", "mkdir", p, 0, sc(sys_fs_mkdir, A, 0777, 0), CELL_EROFS);
        check("ppu", "rmdir", p, 0, ppu(cellFsRmdir, A, 0, 0), CELL_EROFS);
        check("lv2", "rmdir", p, 0, sc(sys_fs_rmdir, A, 0, 0), CELL_EROFS);
        check("ppu", "chmod", p, 0, ppu(cellFsChmod, A, 0666, 0), CELL_EROFS);
        check("lib", "chmod", p, 0, lib_chmod(A), CELL_EROFS);
        check("ppu", "utime", p, 0, ppu(cellFsUtime, A, B, 0), CELL_EROFS);
        check("lib", "truncate", p, 0, lib_truncate(A), CELL_EROFS);
    }
    for (auto& r : k_renames) {
        put(A, r.from); put(B, r.to);
        check("lib", "rename", r.from, 0, lib_rename(A, B), r.want);
        check("lv2", "rename", r.from, 0, sc(sys_fs_rename, A, B, 0), r.want);
    }

    /* Not the disc: a name that only begins like it, a path that leaves it. */
    for (const char* p : {"/dev_bdvd2/x", "/dev_bdvd_typo", "/dev_bdvd/../dev_hdd0/x", "/dev_hdd0/dev_bdvd/x",
                          "dev_bdvd/x", "/", ""})
        if (ps3_fs_on_disc(p)) { fprintf(stderr, "FAIL '%s' taken for the disc\n", p); failures++; }

    /* The hard disk is still written through each layer. */
    int32_t rc[3];
    put(A, "/dev_hdd0/game/w0.bin"); rc[0] = ppu(cellFsOpen, A, 01101, FD); ppu(cellFsClose, rd32(FD), 0, 0);
    put(A, "/dev_hdd0/game/w2.bin"); rc[1] = sc(sys_fs_open, A, 01101, FD); sc(sys_fs_close, rd32(FD), 0, 0);
    put(B, "/dev_hdd0/game/w3.bin"); rc[2] = sc(sys_fs_rename, A, B, 0);
    if (rc[0] || rc[1] || rc[2] || !fs::exists(s_hdd / "game/w0.bin") || !fs::exists(s_hdd / "game/w3.bin")) {
        fprintf(stderr, "FAIL hard disk writes: 0x%08X 0x%08X 0x%08X\n", (unsigned)rc[0], (unsigned)rc[1], (unsigned)rc[2]);
        failures++;
    }

    fs::remove_all(root);
    printf("read-only disc: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
