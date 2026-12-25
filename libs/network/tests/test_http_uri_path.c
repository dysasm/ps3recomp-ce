/*
 * test_http_uri_path - cellHttpCreateTransaction takes the request path from
 * CellHttpUri's path field.
 *
 * The guest CellHttpUri is { scheme, hostname, username, password, path,
 * port, reserved } with 4-byte EAs: the path is at +16, the username at +8.
 * A loopback listener receives the request cellHttpSendRequest writes and
 * the test checks its request line carries the path the title asked for.
 *
 *   cc -std=gnu17 -I include -o test_http_uri_path libs/network/tests/test_http_uri_path.c
 * (Windows: add -lws2_32; elsewhere -pthread.)
 * Driven by tools/test_http_uri_path.py.
 */
#include "../cellHttp.c"
#include "http_listener.h"

uint8_t* vm_base;
uint32_t ppu_vm_size;
int g_resv_store_active;
/* the fork's runtime: no SPU has reserved a line */
int g_spu_coh_armed;
uint32_t g_ww_lo, g_ww_hi;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
void spu_coh_notify_write(uint32_t a) { (void)a; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}

static int fails = 0;
#define CHECK(c, ...) do { printf((c) ? "[PASS] " : "[FAIL] "); printf(__VA_ARGS__); printf("\n"); \
                           if (!(c)) fails++; } while (0)

static void put_str(u32 ea, const char* s) { strcpy((char*)vm_base + ea, s); }

/* Send one request for a URI whose username field is `user_ea` and return
 * the request line the listener saw (empty on failure). */
static void request_line(int n, u16 port, u32 user_ea, char* line, size_t cap)
{
    line[0] = 0;
    const u32 URI = 0x200, CLIENT = 0x300, TRANS = 0x304, SENT = 0x308;
    vm_write32(URI + 0,  0x100);       /* scheme   */
    vm_write32(URI + 4,  0x110);       /* hostname */
    vm_write32(URI + 8,  user_ea);     /* username */
    vm_write32(URI + 12, 0);           /* password */
    vm_write32(URI + 16, 0x140);       /* path     */
    vm_write32(URI + 20, port);        /* port     */
    vm_write32(URI + 24, 0);           /* reserved */

    if (cellHttpCreateClient((CellHttpClientId*)(uintptr_t)CLIENT) != CELL_OK) return;
    CellHttpClientId client = vm_read32(CLIENT);
    if (cellHttpCreateTransaction((CellHttpTransId*)(uintptr_t)TRANS, client,
                                  (const char*)(uintptr_t)0x180, (const CellHttpUri*)(uintptr_t)URI) != CELL_OK)
        return;
    CellHttpTransId trans = vm_read32(TRANS);
    if (cellHttpSendRequest(trans, NULL, 0, (u32*)(uintptr_t)SENT) != CELL_OK) return;

    cellHttpDestroyTransaction(trans);
    cellHttpDestroyClient(client);
    const char* got = listener_request(n);
    snprintf(line, cap, "%.*s", (int)strcspn(got, "\r"), got);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    vm_base = calloc(1, 65536);
    ppu_vm_size = 65536;
    put_str(0x100, "http");
    put_str(0x110, "127.0.0.1");
    put_str(0x120, "player");
    put_str(0x140, "/stats/region_list.jsp");
    put_str(0x180, "GET");

    if (cellHttpInit(NULL, 0) != CELL_OK) { puts("FAIL: cellHttpInit"); return 1; }
    static const Page pages[] = {{"/stats/region_list.jsp", "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"}, {0}};
    if (!listener_bind() || !listener_start(pages)) { puts("SKIP: no loopback listener"); return 0; }
    const u16 port = listener_port;
    char line[512];
    request_line(0, port, 0, line, sizeof line);
    CHECK(strcmp(line, "GET /stats/region_list.jsp HTTP/1.1") == 0,
          "no username: request line \"%s\"", line);
    request_line(1, port, 0x120, line, sizeof line);
    CHECK(strcmp(line, "GET /stats/region_list.jsp HTTP/1.1") == 0,
          "username set: request line \"%s\"", line);
    cellHttpEnd();
    free(vm_base);
    printf("%s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    return fails ? 1 : 0;
}
