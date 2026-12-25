/*
 * test_http_request_headers - a request's headers and body, against what Sony's
 * libhttp.sprx did with the same calls in RPCS3: every return value, every word
 * written to guest memory, and the request a loopback listener received.
 *
 *   cc -std=gnu17 -I include -o test_http_request_headers libs/network/tests/test_http_request_headers.c
 * (Windows: add -lws2_32.) Driven by tools/test_http_request_headers.py.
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

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("[FAIL] line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)
#define RC(want, call) do { const u32 rc_ = (u32)(call); CHECK(rc_ == (u32)(want), "%s: 0x%08X, want 0x%08X", #call, rc_, (u32)(want)); } while (0)
#define G(ea) ((void*)(uintptr_t)(ea))

enum { MEM = 1 << 20, URI = 0x200, CLIENT = 0x300, TRANS = 0x304, RES = 0x310, HDR = 0x330, POOL = 0x1000, STR = 0x8000,
       UNTOUCHED = 0xEEEEEEEE, NONE = 0xFFFFFFFF };
#define UA "PS3Application libhttp/4.9.3-000 (CellOS)"

static u32 s_str = STR, client, t;
static http_socket_t lfd;
static u16 port;

static u32 gstr(const char* s)
{
    if (!s) return 0;
    const u32 ea = s_str;
    strcpy((char*)vm_base + ea, s);
    s_str += (u32)strlen(s) + 1;
    CHECK(s_str < MEM, "test strings");
    return ea;
}
static const void* hdr(const char* n, const char* v) { vm_write32(HDR, gstr(n)); vm_write32(HDR + 4, gstr(v)); return G(HDR); }
static u32 set(const char* n, const char* v) { return (u32)cellHttpRequestSetHeader(t, hdr(n, v)); }
static u32 add(const char* n, const char* v) { return (u32)cellHttpRequestAddHeader(t, hdr(n, v)); }
static u32 del(const char* n) { return (u32)cellHttpRequestDeleteHeader(t, G(gstr(n))); }
static void open_port(const char* method, const char* path, u32 prt)
{
    vm_write32(URI, gstr("http")); vm_write32(URI + 4, gstr("127.0.0.1")); vm_write32(URI + 8, 0); vm_write32(URI + 12, 0);
    vm_write32(URI + 16, gstr(path)); vm_write32(URI + 20, prt); vm_write32(URI + 24, 0);
    RC(0, cellHttpCreateTransaction(G(TRANS), client, G(gstr(method)), G(URI)));
    t = vm_read32(TRANS);
}
static void out_is(int line, u32 a, u32 b, u32 c)
{
    CHECK(vm_read32(RES) == a && vm_read32(RES + 4) == b && vm_read32(RES + 8) == c, "(from line %d) %X %X %X, want %X %X %X",
          line, vm_read32(RES), vm_read32(RES + 4), vm_read32(RES + 8), a, b, c);
}
static void clear(void) { for (int i = 0; i < 3; i++) vm_write32(RES + 4 * i, UNTOUCHED); }
/* GetAllHeaders with a pool of `size`, then without one */
#define ALL(rc, size, a, b, c) do { clear(); RC(rc, cellHttpRequestGetAllHeaders(t, G(RES), G(RES + 4), G(POOL), size, G(RES + 8))); out_is(__LINE__, a, b, c); } while (0)
#define QUERY(n, need) do { clear(); RC(0, cellHttpRequestGetAllHeaders(t, G(RES), G(RES + 4), 0, 0, G(RES + 8))); out_is(__LINE__, 0, n, need); } while (0)
/* The strings of the list just read, joined, and where they start */
static void list_is(int line, u32 n, u32 strings_at, const char* want)
{
    char got[2048] = "";
    CHECK(vm_read32(POOL) == POOL + strings_at, "(from line %d) strings at +0x%X, want +0x%X", line, vm_read32(POOL) - POOL, strings_at);
    for (u32 i = 0; i < n; i++)
        snprintf(got + strlen(got), sizeof got - strlen(got), "%s=%s|", (char*)vm_base + vm_read32(POOL + 8 * i),
                 (char*)vm_base + vm_read32(POOL + 8 * i + 4));
    CHECK(!strcmp(got, want), "(from line %d) list \"%s\", want \"%s\"", line, got, want);
}
#define GET(rc, name, pool, size, a, b, c) do { clear(); RC(rc, cellHttpRequestGetHeader(t, G(RES), G(gstr(name)), G(pool), size, G(RES + 8))); out_is(__LINE__, a, b, c); } while (0)
/* SendRequest: return value and the count written */
#define SEND(rc, body, size, count) do { clear(); RC(rc, cellHttpSendRequest(t, G(gstr(body)), size, G(RES))); \
    CHECK(vm_read32(RES) == (u32)(count), "sent %X, want %X", vm_read32(RES), (u32)(count)); } while (0)
/* What the listener got from the transaction, which this ends. */
static void wire_is(int line, const char* fmt)
{
    static char got[16384], want[16384];
    size_t n = 0;
    snprintf(want, sizeof want, fmt, port);
    const http_socket_t c = accept(lfd, NULL, NULL);
    cellHttpDestroyTransaction(t);
    for (int r; n < sizeof got - 1 && (r = (int)recv(c, got + n, (int)(sizeof got - 1 - n), 0)) > 0;) n += (size_t)r;
    got[n] = 0;
    http_closesocket(c);
    CHECK(!strcmp(got, want), "(from line %d) on the wire:\n%s\nwant:\n%s", line, got, want);
}
#define WIRE(s) wire_is(__LINE__, s)
#define HOST_UA "Host: 127.0.0.1:%u\r\nUser-Agent: " UA "\r\nConnection: Keep-Alive\r\n"

int main(void)
{
    vm_base = calloc(1, MEM);
    ppu_vm_size = MEM;

    RC(0x80710002, cellHttpCreateClient(G(CLIENT)));
    RC(0x80710002, cellHttpRequestSetHeader(0, hdr("X", "1")));
    RC(0x80710002, cellHttpRequestGetAllHeaders(0, G(RES), G(RES + 4), 0, 0, G(RES + 8)));
    /* The cookies' own init, which does not need cellHttpInit. */
    RC(0x80710002, cellHttpEndCookie());
    RC(0x80710004, cellHttpInitCookie(0, 0x800));
    RC(0x80710004, cellHttpInitCookie(G(POOL), 0));
    RC(0, cellHttpInitCookie(G(POOL), 0x1000));
    RC(0x80710004, cellHttpInitCookie(0, 0));
    RC(0x80710001, cellHttpInitCookie(G(POOL), 0x800));

    RC(0, cellHttpInit(G(POOL), 0x7000));
    RC(0, cellHttpEndCookie());
    RC(0x80710002, cellHttpEndCookie());
    RC(0x80710004, cellHttpCreateClient(0));
    RC(0, cellHttpCreateClient(G(CLIENT)));
    RC(0, cellHttpCreateClient(G(CLIENT)));   /* the second: its id is not 0 */
    client = vm_read32(CLIENT);
    RC(0x80710004, cellHttpCreateTransaction(0, client, G(gstr("GET")), G(URI)));
    RC(0x80710009, cellHttpCreateTransaction(G(TRANS), client, 0, G(URI)));
    RC(0x80710007, cellHttpCreateTransaction(G(TRANS), client, G(gstr("GET")), 0));
    RC(0x80710010, cellHttpCreateTransaction(G(TRANS), 77, G(gstr("GET")), G(URI)));

    /* The list, and a pool too small for it */
    open_port("GET", "/list.jsp", 18999);
    QUERY(4, 0xC9);
    ALL(0, 0xC9, POOL, 4, 0xC9);
    list_is(__LINE__, 4, 0x50, "Host=127.0.0.1:18999|User-Agent=" UA "|Connection=Keep-Alive|Accept-Encoding=identity|");
    RC(0x80710016, del("Host"));
    RC(0, set("A", "1"));
    ALL(0, 1000, POOL, 5, 0xD5);
    list_is(__LINE__, 5, 0x58, "Host=127.0.0.1:18999|User-Agent=" UA "|Connection=Keep-Alive|Accept-Encoding=identity|A=1|");
    RC(0, set("B", "2"));
    ALL(0x80711001, 0, UNTOUCHED, 4, UNTOUCHED);
    ALL(0x80710006, 1, UNTOUCHED, 4, UNTOUCHED);
    ALL(0x80710006, 95, UNTOUCHED, 4, UNTOUCHED);
    ALL(0x80711001, 96, UNTOUCHED, 4, UNTOUCHED);
    ALL(0x80711001, 216, UNTOUCHED, 4, UNTOUCHED);
    ALL(0x80711001, 217, POOL, 6, 217);
    ALL(0x80711001, 220, POOL, 6, 217);
    ALL(0x80711001, 224, POOL, 6, 221);
    ALL(0, 225, POOL, 6, 225);
    RC(0, set("Host", "h")); RC(0, set("Connection", "x"));
    ALL(0x80710006, 60, UNTOUCHED, 2, UNTOUCHED);
    ALL(0x80711001, 100, UNTOUCHED, 2, UNTOUCHED);
    RC(0, set("User-Agent", "u")); RC(0, set("Accept-Encoding", "a"));
    ALL(0, 140, POOL, 6, 0x6B);
    list_is(__LINE__, 6, 0x30, "A=1|B=2|Host=h|Connection=x|User-Agent=u|Accept-Encoding=a|");
    ALL(0x80711001, 0, POOL, 6, 0x30);
    ALL(0x80710006, 47, UNTOUCHED, 0, UNTOUCHED);
    ALL(0x80711001, 60, POOL, 6, 0x38);
    /* Which outputs may be left out */
    RC(0, cellHttpRequestGetAllHeaders(t, 0, G(RES + 4), G(POOL), 1000, G(RES + 8)));
    RC(0, cellHttpRequestGetAllHeaders(t, G(RES), 0, G(POOL), 1000, G(RES + 8)));
    RC(0, cellHttpRequestGetAllHeaders(t, G(RES), G(RES + 4), G(POOL), 1000, 0));
    RC(0, cellHttpRequestGetAllHeaders(t, 0, 0, 0, 0, G(RES + 8)));
    RC(0x80710004, cellHttpRequestGetAllHeaders(t, G(RES), G(RES + 4), 0, 0, 0));
    RC(0x80710004, cellHttpRequestGetAllHeaders(t, 0, 0, G(POOL), 1000, 0));
    RC(0x80710004, cellHttpRequestGetAllHeaders(t, 0, 0, 0, 0, 0));
    cellHttpDestroyTransaction(t);

    /* Set takes the first of a name, Add never does, Delete the first */
    open_port("GET", "/", 18999);
    RC(0, set("X-T", "one")); RC(0, add("x-t", "two"));
    GET(0, "x-T", POOL, 300, POOL, POOL + 4, 8);
    CHECK(!memcmp(vm_base + POOL, "X-T\0one", 8), "the header as it was set");
    GET(0x80710016, "nope", POOL, 300, UNTOUCHED, UNTOUCHED, UNTOUCHED);
    GET(0, "X-T", 0, 0, UNTOUCHED, UNTOUCHED, 8);
    GET(0x80711001, "X-T", POOL, 6, 0, 0, UNTOUCHED);
    CHECK(!memcmp(vm_base + POOL, "\0\0\0\0\0\0e", 8), "a short pool is cleared");
    RC(0, cellHttpRequestGetHeader(t, 0, G(gstr("X-T")), G(POOL), 300, G(RES + 8)));
    RC(0x80710005, cellHttpRequestGetHeader(t, G(RES), 0, G(POOL), 300, G(RES + 8)));
    RC(0x80711002, cellHttpRequestGetHeader(t, G(RES), G(gstr("Host")), 0, 0, 0));
    RC(0, cellHttpRequestGetHeader(t, G(RES), G(gstr("Host")), G(POOL), 300, 0));
    GET(0, "Host", POOL, 300, POOL, POOL + 5, 0x15);
    RC(0, set("X-T", "six"));
    ALL(0, 1000, POOL, 6, 0xE9);
    list_is(__LINE__, 6, 0x60, "Host=127.0.0.1:18999|User-Agent=" UA "|Connection=Keep-Alive|Accept-Encoding=identity|X-T=six|x-t=two|");
    RC(0, del("x-T")); QUERY(5, 0xD9); RC(0, del("x-T")); QUERY(4, 0xC9); RC(0x80710016, del("x-T"));
    RC(0x80710005, cellHttpRequestDeleteHeader(t, 0));
    RC(0x80710004, cellHttpRequestSetHeader(t, 0));
    RC(0x80710004, cellHttpRequestAddHeader(t, 0));
    RC(0, set(NULL, "v")); RC(0, set("N", NULL)); RC(0, set("", "v")); RC(0, set("X:Y", "v")); RC(0, set("Cr\r\nN", "v"));
    ALL(0, 1000, POOL, 8, 0xC9 + 4 * 8 + 3 + 3 + 6 + 8);
    static const s32 bad = 77;
    RC(0x80710011, cellHttpRequestSetHeader(bad, 0));
    RC(0x80710011, cellHttpRequestAddHeader(bad, G(HDR)));
    RC(0x80710011, cellHttpRequestDeleteHeader(bad, G(gstr("A"))));
    RC(0x80710011, cellHttpRequestGetHeader(bad, G(RES), G(gstr("A")), 0, 0, G(RES + 8)));
    RC(0x80710011, cellHttpRequestGetAllHeaders(bad, G(RES), G(RES + 4), 0, 0, G(RES + 8)));
    RC(0x80710011, cellHttpRequestGetContentLength(bad, G(RES)));
    RC(0x80710011, cellHttpSendRequest(bad, 0, 0, G(RES)));
    RC(0x80710011, cellHttpRecvResponse(bad, G(POOL), 64, G(RES)));
    RC(0x80710011, cellHttpDestroyTransaction(bad));
    RC(0x80710010, cellHttpDestroyClient(bad));
    RC(0x80710013, cellHttpRecvResponse(t, G(POOL), 64, G(RES)));
    RC(0x80710013, cellHttpResponseGetStatusCode(t, G(RES)));
    cellHttpDestroyTransaction(t);

    /* The content length: a header of the library's, after Connection */
    open_port("GET", "/", 18999);
    clear(); RC(0x80710017, cellHttpRequestGetContentLength(t, G(RES))); out_is(__LINE__, UNTOUCHED, UNTOUCHED, UNTOUCHED);
    RC(0x80710004, cellHttpRequestGetContentLength(t, 0));
    RC(0, cellHttpRequestSetContentLength(t, 5));
    RC(0, cellHttpRequestGetContentLength(t, G(RES))); out_is(__LINE__, 0, 5, UNTOUCHED);
    ALL(0, 1000, POOL, 5, 0xEE);
    list_is(__LINE__, 5, 0x64, "Host=127.0.0.1:18999|User-Agent=" UA "|Connection=Keep-Alive|Content-Length=5|Accept-Encoding=identity|");
    RC(0, set("Content-Length", "7"));
    ALL(0, 1000, POOL, 5, 0xE2);
    RC(0, cellHttpRequestGetContentLength(t, G(RES))); out_is(__LINE__, 0, 5, 0xE2);
    cellHttpDestroyTransaction(t);
    open_port("GET", "/", 80); GET(0, "Host", POOL, 300, POOL, POOL + 5, 0x0F); cellHttpDestroyTransaction(t);

    /* On the wire */
    lfd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t al = sizeof a;
    if (lfd == HTTP_INVALID_SOCKET || bind(lfd, (struct sockaddr*)&a, sizeof a) || getsockname(lfd, (struct sockaddr*)&a, &al)) {
        puts("SKIP: no loopback listener"); return fails != 0;
    }
    port = ntohs(a.sin_port);
    open_port("GET", "/", port);
    SEND(0x8071053D, NULL, 0, 0);             /* bound, not listening: refused */
    RC(0, set("Z", "1"));
    cellHttpDestroyTransaction(t);
    if (listen(lfd, 4)) { puts("FAIL: listen"); return 1; }

    open_port("GET", "/list.jsp", port);
    SEND(0, NULL, 0, 0);
    SEND(0x80710015, NULL, 0, UNTOUCHED);
    RC(0x80710015, set("L", "1")); RC(0x80710015, add("L", "1")); RC(0x80710015, del("Host"));
    RC(0x80710015, cellHttpRequestSetContentLength(t, 6));
    WIRE("GET /list.jsp HTTP/1.1\r\n" HOST_UA "Accept-Encoding: identity\r\n\r\n");

    open_port("GET", "/list.jsp", port);
    set("X-T", "one"); add("x-t", "two"); set("Host", "other.example"); set("Content-Length", "0"); set("X:Y", "v"); set("Empty", "");
    SEND(0, NULL, 0, 0);
    WIRE("GET /list.jsp HTTP/1.1\r\nUser-Agent: " UA "\r\nConnection: Keep-Alive\r\nAccept-Encoding: identity\r\n"
         "X-T: one\r\nx-t: two\r\nHost: other.example\r\nContent-Length: 0\r\nX:Y: v\r\nEmpty: \r\n\r\n");

    open_port("POST", "/a", port);            /* no length set: no body */
    set("Content-Length", "5");
    SEND(0, "hello", 5, 0);
    WIRE("POST /a HTTP/1.1\r\n" HOST_UA "Accept-Encoding: identity\r\nContent-Length: 5\r\n\r\n");

    open_port("POST", "/b", port);            /* in parts */
    cellHttpRequestSetContentLength(t, 5);
    SEND(0, NULL, 0, 0); SEND(0, "hel", 3, 3); SEND(0, NULL, 0, 0); SEND(0, "lo", 2, 2); SEND(0x80710015, "xx", 2, UNTOUCHED);
    WIRE("POST /b HTTP/1.1\r\n" HOST_UA "Content-Length: 5\r\nAccept-Encoding: identity\r\n\r\nhello");

    open_port("GET", "/d", port);             /* more than announced; the method does not matter */
    cellHttpRequestSetContentLength(t, 5);
    SEND(0, "helloXYZ", 8, 5);
    WIRE("GET /d HTTP/1.1\r\n" HOST_UA "Content-Length: 5\r\nAccept-Encoding: identity\r\n\r\nhello");

    cellHttpDestroyClient(client);
    cellHttpEnd();
    http_closesocket(lfd);
    printf("%s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    return fails != 0;
}
