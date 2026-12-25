/* A cellAudio port's level, against what RPCS3 did with the same calls: the
 * return values of cellAudioSetPortLevel, and how loud its output was for a
 * port full of one sample. The real port code and mixer, without a device.
 * Windows; test_audio_ring.c has the same checks for a POSIX host. */
#include "../cellAudio.c"

uint8_t* vm_base;
uint32_t ppu_vm_size;
int g_resv_store_active;
uint32_t g_ww_lo, g_ww_hi;
uint32_t g_rsx_engine_frame;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
void spu_coh_notify_write(uint32_t a) { (void)a; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
uint64_t ps3_system_time_us(void) { return 0; }
uint32_t sys_event_find_queue_by_key(uint64_t k) { (void)k; return 0; }
uint32_t sys_event_queue_create_direct(uint64_t key, int32_t size) { (void)key; (void)size; return 0; }
int sys_event_queue_push_by_id(uint32_t q, uint64_t s, uint64_t a, uint64_t b, uint64_t c)
{ (void)q; (void)s; (void)a; (void)b; (void)c; return 0; }
int vm_commit_reserved(void* p, uint64_t n) { return VirtualAlloc(p, (SIZE_T)n, MEM_COMMIT, PAGE_READWRITE) != NULL; }
static void (*s_set_level)(ppu_context*);
void ps3_hle_register_ctx(uint32_t nid, const char* name, void (*fn)(ppu_context*))
{ (void)name; if (nid == 0x56DFE179u) s_set_level = fn; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)
#define SAMPLE 0.125f

static u32 set_level(u32 port, double level)
{
    ppu_context ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.gpr[3] = port;
    ctx.fpr[1] = level;                  /* r4 holds nothing: the level is in f1 */
    s_set_level(&ctx);
    return (u32)ctx.gpr[3];
}
/* The mix of a block of SAMPLE, in units of SAMPLE. */
static float loudness(u32 port)
{
    AudioPortSlot* p = &s_ports[port];
    const u32 ea = (u32)p->port_addr;
    for (u32 i = 0; i < p->buf_size; i += 4) vm_write32(ea + i, 0x3E000000u);
    audio_mix_one_block();
    return s_mix_buffer[0] / SAMPLE;
}
static u32 open_port(u64 attr, u32 level_bits)
{
    vm_write64(0x10000, 2); vm_write64(0x10008, 8); vm_write64(0x10010, attr); vm_write32(0x10018, level_bits);
    CHECK(cellAudioPortOpen((void*)(uintptr_t)0x10000, (void*)(uintptr_t)0x10100) == CELL_OK, "PortOpen");
    const u32 port = vm_read32(0x10100);
    CHECK(cellAudioPortStart(port) == CELL_OK, "PortStart");
    return port;
}

int main(void)
{
    _putenv_s("AUDIO_LIMITER", "0");     /* its look-ahead shifts the samples by 1 ms */
    vm_base = VirtualAlloc(NULL, 0x100000000ull, MEM_RESERVE, PAGE_NOACCESS);
    if (!vm_base || !vm_commit_reserved(vm_base + 0x10000, 0x10000)) return 2;
    mutex_init(&s_audio_mutex);
    audio_register_ctx();
    if (!s_set_level) { puts("FAIL: cellAudioSetPortLevel is not registered"); return 1; }

    CHECK(set_level(0, 1.0) == 0x80310703u, "before init");
    s_audio_initialized = 1;
    CHECK(set_level(0, 1.0) == 0x80310707u, "port not open");
    CHECK(set_level(0, -1.0) == 0x80310707u, "port not open, negative level");
    CHECK(set_level(0, NAN) == 0x80310707u, "port not open, NaN");
    CHECK(set_level(8, 1.0) == 0x80310704u, "port 8");

    /* Without INITLEVEL the level in the parameters is not read. */
    const u32 port = open_port(0, 0x3F000000u);
    CHECK(loudness(port) == 1.0f, "no INITLEVEL: %g", loudness(port));
    static const struct { double set; float heard; } steps[] = {
        {0.5, 0.5f}, {0, 0}, {1, 1}, {2, 2}, {3, 3}, {0.75, 0.75f}, {-0.5, 0.75f}, {-1, 0.75f}, {0.5, 0.5f},
    };
    for (unsigned i = 0; i < sizeof steps / sizeof steps[0]; i++) {
        const u32 rc = set_level(port, steps[i].set);
        const float heard = loudness(port);
        CHECK(rc == 0 && heard == steps[i].heard, "level %g: 0x%08X, %g heard, want %g", steps[i].set, rc, heard,
              steps[i].heard);
    }
    CHECK(set_level(port, NAN) == 0 && set_level(port, INFINITY) == 0, "NaN and infinity are CELL_OK");
    CHECK(isfinite(loudness(port)), "NaN or infinity in the mix");
    CHECK(cellAudioPortStop(port) == CELL_OK && set_level(port, 1.0) == 0, "stopped port");
    CHECK(cellAudioPortClose(port) == CELL_OK && set_level(port, 1.0) == 0x80310707u, "closed port");

    static const struct { u32 bits; float heard; } inits[] = {
        {0x3F000000u, 0.5f}, {0, 0}, {0x40000000u, 2.0f}, {0xBF800000u, -1.0f},
    };
    for (unsigned i = 0; i < sizeof inits / sizeof inits[0]; i++) {
        const u32 p = open_port(0x1000, inits[i].bits);
        const float heard = loudness(p);
        CHECK(heard == inits[i].heard, "INITLEVEL 0x%08X: %g heard, want %g", inits[i].bits, heard, inits[i].heard);
        cellAudioPortStop(p); cellAudioPortClose(p);
    }
    printf("cellAudio port level: %s\n", fails ? "FAIL" : "PASS");
    return fails != 0;
}
