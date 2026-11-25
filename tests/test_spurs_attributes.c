/*
 * ps3recomp - standalone regression tests for big-endian cellSpurs attributes.
 *
 * Verifies exact guest big-endian offsets measured live against Sony libsre.sprx
 * on stock RPCS3 v0.0.43-20645 (firmware 4.93):
 *   - CellSpursAttribute (512 B)
 *   - CellSpursTasksetAttribute (512 B) + SetTasksetSize validation precedence
 *   - CellSpursTaskAttribute (256 B) + inline lsPattern/argument copy
 *   - CellSpursWorkloadAttribute (512 B)
 */
#include "libs/spurs/cellSpurs.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint8_t* vm_base;
uint32_t ppu_vm_size;
int g_resv_store_active;
int g_spu_coh_armed;
uint32_t g_ww_lo, g_ww_hi;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
int spu_coh_is_reserved(uint32_t ea) { (void)ea; return 0; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
void spu_coh_notify_write(uint32_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t ea, uint64_t value, int width) { (void)ea; (void)value; (void)width; }
void spu_taskset_set_serial(uint32_t ea, int on) { (void)ea; (void)on; }
void spu_taskset_set_contention(uint32_t ea, int n) { (void)ea; (void)n; }

#if defined(_MSC_VER)
__declspec(align(128)) static uint8_t s_mem[0x10000];
#else
static _Alignas(128) uint8_t s_mem[0x10000];
#endif

static int s_fails;
#define CHECK(cond, msg) do { \
    if (!(cond)) { fprintf(stderr, "FAIL: %s\n", (msg)); s_fails++; } \
} while (0)
#define PTR(type, ea) ((type*)(uintptr_t)(ea))

int main(void)
{
    vm_base = s_mem;
    ppu_vm_size = sizeof(s_mem);
    s_inst[0].ea = 0x1000;

    /* 1. CellSpursAttribute (512 B) */
    const u32 attr_ea = 0x2000;
    const u32 pref_ea = 0x2400;
    memset(s_mem + attr_ea, 0xAA, 512);
    strcpy((char*)(s_mem + pref_ea), "TESTPREF");
    CHECK(_cellSpursAttributeInitialize(PTR(CellSpursAttribute, attr_ea),
                                        2, 0x00440001u, 4, 250, 1000, 1) == CELL_OK,
          "_cellSpursAttributeInitialize returns CELL_OK");
    CHECK(vm_read32(attr_ea + 0x00) == 2u,          "SpursAttr.revision @+0x00");
    CHECK(vm_read32(attr_ea + 0x04) == 0x00440001u, "SpursAttr.sdkVersion @+0x04");
    CHECK(vm_read32(attr_ea + 0x08) == 4u,          "SpursAttr.nSpus @+0x08");
    CHECK(vm_read32(attr_ea + 0x0C) == 250u,        "SpursAttr.spuPriority @+0x0C");
    CHECK(vm_read32(attr_ea + 0x10) == 1000u,       "SpursAttr.ppuPriority @+0x10");
    CHECK(vm_read8(attr_ea + 0x14)  == 1u,          "SpursAttr.exitIfNoWork @+0x14");
    CHECK(cellSpursAttributeSetNamePrefix(PTR(CellSpursAttribute, attr_ea),
                                          PTR(const char, pref_ea), 8) == CELL_OK,
          "cellSpursAttributeSetNamePrefix returns CELL_OK");
    CHECK(memcmp(s_mem + attr_ea + 0x15, "TESTPREF", 8) == 0, "SpursAttr.prefix @+0x15");
    CHECK(vm_read32(attr_ea + 0x24) == 8u,          "SpursAttr.prefixSize @+0x24");
    CHECK(cellSpursAttributeEnableSpuPrintfIfAvailable(PTR(CellSpursAttribute, attr_ea)) == CELL_OK,
          "cellSpursAttributeEnableSpuPrintfIfAvailable returns CELL_OK");
    CHECK(vm_read32(attr_ea + 0x28) == 0x10000000u, "SpursAttr.flags @+0x28");

    /* 2. CellSpursTasksetAttribute (512 B) + CreateTasksetWithAttribute */
    const u32 tsattr_ea = 0x2600;
    const u32 prio_ea   = 0x2A00;
    const u32 name_ea   = 0x2A20;
    const u32 ts_ea     = 0x4000;
    const uint8_t prios[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    memcpy(s_mem + prio_ea, prios, 8);
    strcpy((char*)(s_mem + name_ea), "TASKSET1");
    memset(s_mem + tsattr_ea, 0xAA, 512);
    CHECK(_cellSpursTasksetAttributeInitialize(PTR(CellSpursTasksetAttribute, tsattr_ea),
                                               1, 0x00440001u, 0x1122334455667788ULL,
                                               prio_ea, 4) == CELL_OK,
          "_cellSpursTasksetAttributeInitialize returns CELL_OK");
    CHECK(vm_read32(tsattr_ea + 0x00) == 1u,                    "TsAttr.revision @+0x00");
    CHECK(vm_read32(tsattr_ea + 0x04) == 0x00440001u,           "TsAttr.sdkVersion @+0x04");
    CHECK(vm_read64(tsattr_ea + 0x08) == 0x1122334455667788ULL, "TsAttr.args @+0x08");
    CHECK(memcmp(s_mem + tsattr_ea + 0x10, prios, 8) == 0,      "TsAttr.priority @+0x10");
    CHECK(vm_read32(tsattr_ea + 0x18) == 4u,                    "TsAttr.maxContention @+0x18");
    CHECK(vm_read32(tsattr_ea + 0x20) == 0x1900u,               "TsAttr.tasksetSize default @+0x20");
    CHECK(cellSpursTasksetAttributeSetName(PTR(CellSpursTasksetAttribute, tsattr_ea),
                                           PTR(const char, name_ea)) == CELL_OK,
          "cellSpursTasksetAttributeSetName returns CELL_OK");
    CHECK(vm_read32(tsattr_ea + 0x1C) == name_ea,               "TsAttr.name @+0x1C");
    CHECK(cellSpursTasksetAttributeSetTasksetSize(PTR(CellSpursTasksetAttribute, tsattr_ea),
                                                  0x2900u) == CELL_OK,
          "cellSpursTasksetAttributeSetTasksetSize(0x2900) returns CELL_OK");
    CHECK(vm_read32(tsattr_ea + 0x20) == 0x2900u,               "TsAttr.tasksetSize updated @+0x20");
    CHECK(cellSpursCreateTasksetWithAttribute(PTR(CellSpurs, 0x1000),
                                              PTR(CellSpursTaskset, ts_ea),
                                              PTR(CellSpursTasksetAttribute, tsattr_ea)) == CELL_OK,
          "cellSpursCreateTasksetWithAttribute succeeds");
    CHECK(vm_read32(ts_ea + CSTS_SIZE_FIELD) == 0x2900u,        "Taskset header carries BE 0x2900 size");
    /* Precedence checks matching test_spurs_taskset_size.py */
    CHECK((u32)cellSpursTasksetAttributeSetTasksetSize(NULL, 0) == 0x80410911u, "null precedence");
    CHECK((u32)cellSpursTasksetAttributeSetTasksetSize(PTR(CellSpursTasksetAttribute, 0x2601), 0) == 0x80410910u,
          "alignment precedence");
    CHECK((u32)cellSpursTasksetAttributeSetTasksetSize(PTR(CellSpursTasksetAttribute, tsattr_ea), 0x2000) == 0x80410902u,
          "invalid size rejected");
    CHECK((u32)cellSpursCreateTasksetWithAttribute(PTR(CellSpurs, 0x1000), PTR(CellSpursTaskset, ts_ea),
                                                   PTR(CellSpursTasksetAttribute, 0xFFF8)) == 0x8041090Du,
          "partial attribute backing rejected");

    /* 3. CellSpursTaskAttribute (256 B) */
    const u32 tattr_ea = 0x2B00;
    const u32 targ_ea  = 0x2C20;
    vm_write32(targ_ea + 0,  0xCAFE0001u);
    vm_write32(targ_ea + 4,  0xCAFE0002u);
    vm_write32(targ_ea + 8,  0xCAFE0003u);
    vm_write32(targ_ea + 12, 0xCAFE0004u);
    memset(s_mem + tattr_ea, 0xAA, 256);
    CHECK(_cellSpursTaskAttributeInitialize(PTR(CellSpursTaskAttribute, tattr_ea),
                                            1, 0x00440001u, 0x0001A280ULL, 0,
                                            targ_ea, NULL, NULL) == CELL_OK,
          "_cellSpursTaskAttributeInitialize (R8-form) returns CELL_OK");
    CHECK(vm_read32(tattr_ea + 0x00) == 1u,          "TaskAttr.revision @+0x00");
    CHECK(vm_read32(tattr_ea + 0x04) == 0x00440001u, "TaskAttr.sdkVersion @+0x04");
    CHECK(vm_read64(tattr_ea + 0x08) == 0x0001A280u, "TaskAttr.eaElf @+0x08");
    CHECK(vm_read32(tattr_ea + 0x30) == 0xCAFE0001u, "TaskAttr.argument[0] @+0x30");
    CHECK(vm_read32(tattr_ea + 0x3C) == 0xCAFE0004u, "TaskAttr.argument[3] @+0x3C");
    CHECK(cellSpursTaskAttributeInitialize(PTR(CellSpursTaskAttribute, tattr_ea)) == CELL_OK,
          "cellSpursTaskAttributeInitialize returns CELL_OK");
    CHECK(vm_read32(tattr_ea + 0x00) == 1u && vm_read32(tattr_ea + 0x30) == 0u,
          "cellSpursTaskAttributeInitialize resets struct in BE");

    /* 4. CellSpursWorkloadAttribute (512 B) */
    const u32 wkattr_ea = 0x2D00;
    memset(s_mem + wkattr_ea, 0xAA, 512);
    CHECK(cellSpursWorkloadAttributeInitialize(PTR(CellSpursWorkloadAttribute, wkattr_ea),
                                               1, 0x00440001u, PTR(const void, 0x0001AD00u),
                                               0x1000u, 0xAABBCCDDEEFF0011ULL,
                                               PTR(const u8, prio_ea), 2, 4) == CELL_OK,
          "cellSpursWorkloadAttributeInitialize returns CELL_OK");
    CHECK(vm_read32(wkattr_ea + 0x00) == 1u,                    "WkAttr.revision @+0x00");
    CHECK(vm_read32(wkattr_ea + 0x04) == 0x00440001u,           "WkAttr.sdkVersion @+0x04");
    CHECK(vm_read32(wkattr_ea + 0x08) == 0x0001AD00u,           "WkAttr.pm @+0x08");
    CHECK(vm_read32(wkattr_ea + 0x0C) == 0x1000u,               "WkAttr.size @+0x0C");
    CHECK(vm_read64(wkattr_ea + 0x10) == 0xAABBCCDDEEFF0011ULL, "WkAttr.data @+0x10");
    CHECK(memcmp(s_mem + wkattr_ea + 0x18, prios, 8) == 0,      "WkAttr.priority @+0x18");
    CHECK(vm_read32(wkattr_ea + 0x20) == 2u,                    "WkAttr.minContention @+0x20");
    CHECK(vm_read32(wkattr_ea + 0x24) == 4u,                    "WkAttr.maxContention @+0x24");

    if (s_fails) {
        fprintf(stderr, "FAILED: %d check(s)\n", s_fails);
        return 1;
    }
    puts("PASS: all big-endian cellSpurs attribute layouts and validations match Sony libsre.sprx");
    return 0;
}
