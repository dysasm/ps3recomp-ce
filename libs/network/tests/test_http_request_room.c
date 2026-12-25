/*
 * test_http_request_room - request headers of any size reach the server whole.
 *
 * Twelve headers of about 500 bytes and one of 6,000, which Sony's library
 * sends whole too. A loopback listener reads the request: it must start with
 * the request line, hold every header line and end with the blank line.
 *
 *   cc -std=gnu17 -I include -o test_http_request_room libs/network/tests/test_http_request_room.c
 * (Windows: add -lws2_32.) Driven by tools/test_http_request_room.py.
 */
#include "../cellHttp.h"
#include "../cellHttp.c"
#ifndef _WIN32
#include <arpa/inet.h>
#endif

uint8_t* vm_base;
uint32_t ppu_vm_size;
int g_resv_store_active;
int g_spu_coh_armed;
uint32_t g_ww_lo, g_ww_hi;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
void spu_coh_notify_write(uint32_t a) { (void)a; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}

static int fails = 0;
#define CHECK(c, ...) do { const int ok_ = !!(c); printf(ok_ ? "[PASS] " : "[FAIL] "); printf(__VA_ARGS__); \
                           printf("\n"); fails += !ok_; } while (0)

enum { MEM = 1 << 20, URI = 0x200, CLIENT = 0x300, TRANS = 0x304, SENT = 0x308, HDR = 0x320, STR = 0x8000, BIG = 0x10000 };

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    vm_base = calloc(1, MEM);
    ppu_vm_size = MEM;
    strcpy((char*)vm_base + 0x100, "http");
    strcpy((char*)vm_base + 0x110, "127.0.0.1");
    strcpy((char*)vm_base + 0x140, "/list");
    strcpy((char*)vm_base + 0x180, "GET");
    if (cellHttpInit(NULL, 0) != CELL_OK ||
        cellHttpCreateClient((CellHttpClientId*)(uintptr_t)CLIENT) != CELL_OK) { puts("FAIL: init"); return 1; }

    http_socket_t lfd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t al = sizeof a;
    if (lfd == HTTP_INVALID_SOCKET || bind(lfd, (struct sockaddr*)&a, sizeof a) != 0 || listen(lfd, 4) != 0 ||
        getsockname(lfd, (struct sockaddr*)&a, &al) != 0) { puts("SKIP: no loopback listener"); return 0; }

    vm_write32(URI + 0, 0x100); vm_write32(URI + 4, 0x110); vm_write32(URI + 8, 0);
    vm_write32(URI + 12, 0);    vm_write32(URI + 16, 0x140); vm_write32(URI + 20, ntohs(a.sin_port));
    vm_write32(URI + 24, 0);
    const CellHttpClientId client = *(CellHttpClientId*)(vm_base + CLIENT);   /* written host-endian */
    if (cellHttpCreateTransaction((CellHttpTransId*)(uintptr_t)TRANS, client, (const char*)(uintptr_t)0x180,
                                  (const CellHttpUri*)(uintptr_t)URI) != CELL_OK) { puts("FAIL: transaction"); return 1; }
    const CellHttpTransId t = vm_read32(TRANS);

    int added = 0;
    for (int i = 0; i < 12; i++) {
        char* nm = (char*)vm_base + STR + i * 0x400;
        char* vl = nm + 0x40;
        snprintf(nm, 0x40, "X-Pad-%02d", i);
        memset(vl, 'v', 500); vl[500] = 0;
        vm_write32(HDR, STR + i * 0x400);
        vm_write32(HDR + 4, STR + i * 0x400 + 0x40);
        added += cellHttpRequestAddHeader(t, (const void*)(uintptr_t)HDR) == CELL_OK;
    }
    memset(vm_base + BIG + 2, 'L', 6000);
    memcpy(vm_base + BIG, "L", 2);
    vm_write32(HDR, BIG); vm_write32(HDR + 4, BIG + 2);
    CHECK(cellHttpRequestSetHeader(t, (const void*)(uintptr_t)HDR) == CELL_OK, "a header of 6000 bytes");
    CHECK(added == 12, "%d headers added", added);
    CHECK(cellHttpSendRequest(t, NULL, 0, (u32*)(uintptr_t)SENT) == CELL_OK, "request sent");

    static char req[16384];
    size_t n = 0;
    const http_socket_t cfd = accept(lfd, NULL, NULL);
    cellHttpDestroyTransaction(t);   /* closes the sending side: the read below ends */
    while (n < sizeof req - 1) {
        const int r = (int)recv(cfd, req + n, (int)(sizeof req - 1 - n), 0);
        if (r <= 0) break;
        n += (size_t)r;
    }
    http_closesocket(cfd);
    http_closesocket(lfd);

    int whole = 0, torn = 0;
    for (const char* p = strstr(req, "X-Pad-"); p; p = strstr(p + 1, "X-Pad-")) {
        const char* e = strstr(p, "\r\n");
        if (e && e - p == 8 + 2 + 500) whole++; else torn++;
    }
    CHECK(strncmp(req, "GET /list HTTP/1.1\r\n", 20) == 0, "request line intact");
    CHECK(whole == 12 && torn == 0, "%d whole header lines, %d torn", whole, torn);
    const char* l = strstr(req, "\r\nL: ");
    CHECK(l && strspn(l + 5, "L") == 6000 && l[6005] == '\r', "the 6000-byte header is whole");
    CHECK(n >= 4 && memcmp(req + n - 4, "\r\n\r\n", 4) == 0, "request ends with the blank line");

    cellHttpDestroyClient(client);
    cellHttpEnd();
    printf("%s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    return fails ? 1 : 0;
}
