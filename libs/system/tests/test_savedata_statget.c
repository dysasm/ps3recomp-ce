/* CellSaveDataStatGet for an existing save: sizeKB, sysSizeKB and each file's
 * times, as measured in RPCS3 (see cellSaveData.c, savedata_execute):
 *   sysSizeKB = 35, sizeKB = sum of every data file rounded up to whole KB on
 *   its own + sysSizeKB, and every file's st_mtime is its host modification time.
 * They were 0 (and the file times 0 on Windows) since the module was written. */
#include "../cellSaveData.c"
#include <assert.h>
uint8_t* vm_base;
uint32_t ppu_vm_size;
int g_resv_store_active;
/* the fork's runtime: no page is watched, all memory committed */
void vm_watch_touch(uint32_t ea, uint32_t len) { (void)ea; (void)len; }
int vm_commit_reserved(void* p, uint64_t n) { (void)p; (void)n; return 1; }
uint32_t g_ww_lo, g_ww_hi;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
void spu_coh_notify_write(uint32_t a) { (void)a; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
void ps3_hle_register_ctx(uint32_t nid, const char* name, void (*fn)(ppu_context*))
{ (void)nid; (void)name; (void)fn; }
ps3_guest_caller_fn g_ps3_guest_caller;

static int saving, step;
static uint8_t seen_get[1704];
static uint8_t seen_files[8 * 56];
static uint32_t seen_files_n;
static const char payload[] = "statget test payload";

static void callback(u32 opd, u64 cb, u64 get, u64 set,
                     u64 a, u64 b, u64 c, u64 d, u64 e)
{
    (void)a; (void)b; (void)c; (void)d; (void)e;
    if (opd == 0x800) {
        if (saving) {
            strcpy((char*)vm_base + get + 64, "StatGet test");
            vm_write32(set, (u32)get + 64);
            return;                                   /* OK_NEXT: write the file */
        }
        memcpy(seen_get, vm_base + get, sizeof seen_get);
        seen_files_n = vm_read32(get + 1632);
        if (seen_files_n > 8) seen_files_n = 8;
        memcpy(seen_files, vm_base + vm_read32(get + 1636), seen_files_n * 56);
        vm_write32(cb, CELL_SAVEDATA_CBRESULT_OK_LAST);
    } else {
        if (step++) { vm_write32(cb, CELL_SAVEDATA_CBRESULT_OK_LAST); return; }
        vm_write32(set, 1);                                    /* WRITE */
        vm_write32(set + 8, CELL_SAVEDATA_FILETYPE_NORMALFILE);
        vm_write32(set + 28, 0x300);                           /* fileName */
        vm_write32(set + 36, sizeof(payload));
        vm_write32(set + 40, sizeof(payload));
        vm_write32(set + 44, 0x400);                           /* fileBuf */
    }
}

static uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static int64_t be64(const uint8_t* p) { return (int64_t)((uint64_t)be32(p) << 32 | be32(p + 4)); }

static void put_file(const char* dir, const char* name, size_t size)
{
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE* f = fopen(path, "wb");
    assert(f);
    for (size_t i = 0; i < size; i++) fputc((int)(i & 0xFF), f);
    fclose(f);
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    assert(strlen(argv[1]) < sizeof(s_save_root)); strcpy(s_save_root, argv[1]);
    vm_base = calloc(1, 0x200000); assert(vm_base);
    assert(cellSaveData_set_scratch_region(0x100000, 0x20000) == CELL_OK);
    vm_write32(0x204, 8);                                      /* setBuf.fileListMax */
    strcpy((char*)vm_base + 0x300, "DATA.BIN");
    memcpy(vm_base + 0x400, payload, sizeof(payload));
    g_ps3_guest_caller = callback;

    /* A save the firmware writes (PARAM.SFO + DATA.BIN, 21 bytes -> 1 KB). */
    saving = 1; step = 0;
    assert(cellSaveDataAutoSave2(0, "STATGET", 0, (void*)0x200,
                                 (void*)0x800, (void*)0x900, 0, (void*)7) == CELL_OK);
    /* Two more data files: exactly 2 KB, and one byte past 3 KB (-> 4 KB). */
    char dir[1100];
    snprintf(dir, sizeof dir, "%s/STATGET", s_save_root);
    put_file(dir, "TWO.BIN", 2048);
    put_file(dir, "FOUR.BIN", 3073);

    saving = 0; memset(seen_get, 0, sizeof seen_get);
    assert(cellSaveDataAutoLoad2(0, "STATGET", 0, (void*)0x200,
                                 (void*)0x800, (void*)0x900, 0, (void*)7) == CELL_OK);
    printf("sizeKB %u sysSizeKB %u fileNum %u\n", be32(seen_get + 1620), be32(seen_get + 1624), be32(seen_get + 1628));
    assert(be32(seen_get + 4) == 0);                           /* isNewData */
    assert(be32(seen_get + 1628) == 3 && seen_files_n == 3);   /* fileNum, fileListNum */
    assert(be32(seen_get + 1624) == 35);                       /* sysSizeKB */
    assert(be32(seen_get + 1620) == 1 + 2 + 4 + 35);           /* sizeKB */

    /* Every listed file carries its host modification time. */
    for (uint32_t i = 0; i < seen_files_n; i++) {
        const uint8_t* fs = seen_files + i * 56;
        char path[1200];
        snprintf(path, sizeof path, "%s/%s", dir, (const char*)fs + 40);
        /* cellSaveData.c undefines the st_*time macros (CellSaveDataFileStat
         * has fields of those names), so read the platform's own fields, as
         * the module does. */
        HOST_STAT_T st;
        assert(HOST_STAT(path, &st) == 0);
#ifdef _WIN32
        const long long host_mtime = (long long)st.st_mtime;
#elif defined(__APPLE__)
        const long long host_mtime = (long long)st.st_mtimespec.tv_sec;
#else
        const long long host_mtime = (long long)st.st_mtim.tv_sec;
#endif
        printf("%s size %lld mtime %lld (host %lld)\n", (const char*)fs + 40,
               (long long)be64(fs + 8), (long long)be64(fs + 24), host_mtime);
        assert(be64(fs + 8) == (int64_t)st.st_size);
        assert(be64(fs + 24) == host_mtime && be64(fs + 24) > 0);
        assert(be64(fs + 16) > 0 && be64(fs + 32) > 0);        /* atime, ctime set */
    }

    /* fileListMax 0: nothing listed, still counted and sized. */
    vm_write32(0x204, 0);
    assert(cellSaveDataAutoLoad2(0, "STATGET", 0, (void*)0x200,
                                 (void*)0x800, (void*)0x900, 0, (void*)7) == CELL_OK);
    assert(be32(seen_get + 1628) == 3 && be32(seen_get + 1632) == 0);
    assert(be32(seen_get + 1620) == 1 + 2 + 4 + 35);

    free(vm_base);
    puts("PASS StatGet sizeKB/sysSizeKB and file times for an existing save");
    return 0;
}
