/*
 * test_http_response_getters - a response's status, headers and body, against
 * what Sony's libhttp.sprx did with the same calls and the same server in
 * RPCS3: every return value, every word written to guest memory, and the
 * requests that a redirect leads to.
 *
 *   cc -std=gnu17 -I include -o test_http_response_getters libs/network/tests/test_http_response_getters.c
 * (Windows: add -lws2_32; elsewhere -pthread.) Driven by tools/test_http_response_getters.py.
 */
#include "../cellHttp.h"
#include "../cellHttp.c"
#include "http_listener.h"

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

enum { MEM = 1 << 20, URI = 0x200, CLIENT = 0x300, TRANS = 0x304, RES = 0x310, POOL = 0x1000, STR = 0x20000, EE = 0xEEEEEEEE };

static u32 s_str = STR, client, t;
static int requests;

static u32 gstr(const char* s)
{
    if (!s) return 0;
    const u32 ea = s_str;
    strcpy((char*)vm_base + ea, s);
    s_str += (u32)strlen(s) + 1;
    return ea;
}
static void create(const char* method, const char* path)
{
    vm_write32(URI, gstr("http")); vm_write32(URI + 4, gstr("127.0.0.1")); vm_write32(URI + 8, 0); vm_write32(URI + 12, 0);
    vm_write32(URI + 16, gstr(path)); vm_write32(URI + 20, listener_port); vm_write32(URI + 24, 0);
    RC(0, cellHttpCreateTransaction(G(TRANS), client, G(gstr(method)), G(URI)));
    t = vm_read32(TRANS);
}
static void clear(void) { for (int i = 0; i < 8; i++) vm_write32(RES + 4 * i, EE); }
/* A call that writes to RES, and the first words there afterwards */
#define OUT(rc, call, ...) do { static const u32 w_[] = {__VA_ARGS__}; clear(); RC(rc, call); \
    for (int i_ = 0; i_ < (int)(sizeof w_ / 4); i_++) \
        CHECK(vm_read32(RES + 4 * i_) == w_[i_], "%s: word %d is 0x%X, want 0x%X", #call, i_, vm_read32(RES + 4 * i_), w_[i_]); } while (0)
#define SEND(rc)        RC(rc, cellHttpSendRequest(t, 0, 0, 0))
#define CODE(rc, code)  OUT(rc, cellHttpResponseGetStatusCode(t, G(RES)), code, EE)
#define LENGTH(rc, a, b) OUT(rc, cellHttpResponseGetContentLength(t, G(RES)), a, b, EE)
#define ALL(rc, size, a, b, c) OUT(rc, cellHttpResponseGetAllHeaders(t, G(RES), G(RES + 4), G(POOL), size, G(RES + 8)), a, b, c, EE)
#define GET(rc, name, size, a, b, c) OUT(rc, cellHttpResponseGetHeader(t, G(RES), G(gstr(name)), G(POOL), size, G(RES + 8)), a, b, c, EE)
#define LINE(rc, size, a, b, c, d, e, f, g) OUT(rc, cellHttpResponseGetStatusLine(t, G(RES), G(POOL), size, G(RES + 24)), a, b, c, d, e, f, g, EE)
#define POOL_IS(s)      CHECK(!memcmp(vm_base + POOL, s, sizeof s), "the pool is not \"%s\"...", s)
/* RecvResponse: what it returns, how much, and which bytes */
static void recv_is(int line, u32 rc, u32 size, const char* want)
{
    memset(vm_base + POOL, 0, 256);
    vm_write32(RES, EE);
    const u32 got = (u32)cellHttpRecvResponse(t, G(POOL), size, G(RES));
    CHECK(got == rc && vm_read32(RES) == strlen(want) && !strcmp((char*)vm_base + POOL, want),
          "(from line %d) recv: 0x%08X, %u bytes \"%.64s\", want 0x%08X \"%s\"", line, got, vm_read32(RES), (char*)vm_base + POOL, rc, want);
}
#define RECV(rc, size, want) recv_is(__LINE__, rc, size, want)
static void end(void) { RC(0, cellHttpDestroyTransaction(t)); }
/* One GET, its status and its first bytes */
#define PAGE(path) do { create("GET", path); SEND(0); } while (0)
/* The request lines the listener has got since the last time, joined; `with` is one more thing to look for in each. */
static void went(int line, int n, const char* want)
{
    char got[2048] = "";
    for (int i = 0; i < n; i++) {
        const char* r = listener_request(requests + i);
        const char* body = strstr(r, "\r\n\r\n");
        snprintf(got + strlen(got), sizeof got - strlen(got), "%.*s%s%s|", (int)(strcspn(r, "\r") > 9 ? strcspn(r, "\r") - 9 : 0), r,
                 body && body[4] ? " +" : "", body ? body + 4 : "");
    }
    requests += n;
    if (requests) listener_request(requests - 1);
    nap(20);
    CHECK(listener_done == requests, "(from line %d) %d connections, want %d", line, listener_done, requests);
    requests = listener_done;
    CHECK(!strcmp(got, want), "(from line %d) requests \"%s\", want \"%s\"", line, got, want);
}
#define WENT(n, want) do { end(); went(__LINE__, n, want); } while (0)

#define R200 "HTTP/1.1 200 OK\r\n"
#define NUL0 "Content-Length: 0\r\n\r\n"
#define TO(code, where) "HTTP/1.1 " code " Moved\r\nLocation: " where "\r\nContent-Length: 2\r\n\r\nno"
#define CHUNKED R200 "Transfer-Encoding: chunked\r\n\r\n"
static char fits[6000], too_long[6000], many[20000], large[3200];
static Page pages[] = {
    {"/three", R200 "Content-Type: text/xml\r\nX-Region: us\r\nContent-Length: 10\r\n\r\n0123456789"},
    {"/dup", R200 "X-D: 1\r\nx-d: 2\r\nX-Sp:   pad  \r\nX-E:\r\nX-C: a:b\r\n" NUL0},
    {"/fold", R200 "X-F: a\r\n b\r\nNocolon\r\n" NUL0},
    {"/nolen", R200 "Connection: close\r\n\r\nshort", NULL, 1},
    {"/chunk", CHUNKED "5\r\nhello\r\n", "6;x=y\r\n world\r\n0\r\nTr: 1\r\n\r\n"},
    {"/cbad", CHUNKED "zz\r\nhello\r\n0\r\n\r\n"},
    {"/ctrunc", CHUNKED "a\r\nhello", NULL, 1},
    {"/cnoend", CHUNKED "5\r\nhello\r\n", NULL, 1},
    {"/cboth", R200 "Content-Length: 3\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n\r\n"},
    {"/lf", "HTTP/1.1 200 OK\nX-L: 1\nContent-Length: 2\n\nok"},
    {"/204", "HTTP/1.1 204 No Content\r\n\r\n"},
    {"/304", "HTTP/1.1 304 Not Modified\r\nContent-Length: 5\r\n\r\n"},
    {"/404", "HTTP/1.0 404 Not  Found here\r\nContent-Length: 3\r\n\r\nabc"},
    {"/noreason", "HTTP/1.1 200\r\n" NUL0},
    {"/head", R200 "Content-Length: 5\r\n\r\n"},
    {"/100", "HTTP/1.1 100 Continue\r\n\r\n" R200 "Content-Length: 2\r\n\r\nok"},
    {"/xlen", R200 "X-Content-Length: 9\r\nContent-Length: 2\r\n\r\nok"},
    {"/slow", R200 "Content-Length: 8\r\n\r\nabcd", "efgh"},
    {"/trunc", R200 "Content-Length: 10\r\n\r\nabc", NULL, 1},
    {"/cut", R200 "X: 1\r\nX-Half: ab", NULL, 1},
    {"/none", NULL, NULL, 1}, {"/junk", "garbage\r\n\r\n", NULL, 1},
    {"/fits", fits}, {"/long", too_long}, {"/many", many}, {"/large", large, large + 200},
    {"/r300", TO("300", "/three")}, {"/r301", TO("301", "/three")}, {"/r302", TO("302", "http://127.0.0.1:%u/three")},
    {"/r303", TO("303", "/three")}, {"/r305", TO("305", "/three")}, {"/r307", TO("307", "/three")}, {"/r308", TO("308", "/three")},
    {"/p301", TO("301", "/three"), NULL, 0, 2}, {"/p307", TO("307", "/three2"), NULL, 0, 2}, {"/p308", TO("308", "/three"), NULL, 0, 2},
    {"/p5", TO("307", "/three"), NULL, 0, 5}, {"/three2", R200 "Content-Length: 1\r\n\r\n2", NULL, 0, 2},
    {"/d/rel", TO("302", "x/y?q=1")}, {"/d/x/y?q=1", R200 NUL0}, {"/d/up", TO("302", "../three")},
    {"/q?a=1", TO("302", "?b=2")}, {"/?b=2", R200 NUL0}, {"/frag", TO("302", "/three#f")}, {"/three#f", R200 NUL0},
    {"/host", TO("302", "HTTP://LOCALHOST:%u/three")}, {"/noloc", "HTTP/1.1 302 Found\r\nContent-Length: 2\r\n\r\nno"},
    {"/https", TO("302", "https://127.0.0.1/three")}, {"/loop", TO("302", "/loop")},
    {"/n0", TO("302", "/three")}, {"/n1", TO("302", "/n0")}, {"/n2", TO("302", "/n1")}, {"/n3", TO("302", "/n2")},
    {"/n4", TO("302", "/n3")}, {"/n5", TO("302", "/n4")}, {0},
};

static void post(const char* path, const char* body)
{
    create("POST", path);
    RC(0, cellHttpRequestSetContentLength(t, strlen(body)));
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    vm_base = calloc(1, MEM);
    ppu_vm_size = MEM;
    RC(0, cellHttpInit(G(POOL), 0x7000));
    RC(0, cellHttpCreateClient(G(CLIENT)));
    client = vm_read32(CLIENT);
    /* A header line of 4998 bytes is taken, one of 5010 is not; many short ones are. */
    sprintf(fits, R200 "X: %0*d\r\n" NUL0, 4998 - 3, 0);
    sprintf(too_long, R200 "X: %0*d\r\n" NUL0, 5010 - 3, 0);
    strcpy(many, R200);
    for (int i = 0; i < 200; i++) sprintf(many + strlen(many), "X-%03d: vvvvvvvvvvvvvvvvvvvvvvvvvvvvvvv\r\n", i);
    strcat(many, "Content-Length: 2\r\n\r\nok");
    /* 3000 bytes of body, most of them after the headers were read */
    sprintf(large, R200 "Content-Length: 3000\r\nX-Pad: %0*d\r\n\r\n", 100, 0);
    { const size_t h = strlen(large); memmove(large + 200, large + h, 1); for (size_t i = h; i < 199; i++) large[i] = 'a';
      large[199] = 0; for (size_t i = 200; i < 200 + 3000 - (199 - h); i++) large[i] = (char)('a' + i % 26); }
    if (!listener_bind() || !listener_start(pages)) { puts("SKIP: no loopback listener"); return fails != 0; }

    /* Before the request is out. A wrong argument comes first, but for the status line. */
    create("GET", "/three");
    CODE(0x80710013, EE); LENGTH(0x80710013, EE, EE); ALL(0x80710013, 0, EE, EE, EE); GET(0x80710013, "A", 0, EE, EE, EE);
    LINE(0x80710013, 0, EE, EE, EE, EE, EE, EE, EE);
    RC(0x80710004, cellHttpResponseGetStatusCode(t, 0));
    RC(0x80710004, cellHttpResponseGetContentLength(t, 0));
    RC(0x80710004, cellHttpResponseGetAllHeaders(t, 0, 0, 0, 0, 0));
    RC(0x80710005, cellHttpResponseGetHeader(t, G(RES), 0, 0, 0, 0));
    RC(0x80710013, cellHttpResponseGetStatusLine(t, 0, 0, 0, 0));
    OUT(0x80710013, cellHttpRecvResponse(t, 0, 0, G(RES)), EE);
    end();
    RC(0x80710011, cellHttpResponseGetStatusLine(77, G(RES), 0, 0, G(RES + 24)));
    RC(0x80710011, cellHttpResponseGetHeader(77, G(RES), G(gstr("A")), 0, 0, G(RES + 8)));
    RC(0x80710011, cellHttpResponseGetAllHeaders(77, G(RES), G(RES + 4), 0, 0, G(RES + 8)));
    RC(0x80710011, cellHttpRecvResponse(77, 0, 0, G(RES)));
    /* Half of the body: no response yet */
    post("/p301", "hi"); RC(0, cellHttpSendRequest(t, G(gstr("h")), 1, 0)); CODE(0x80710013, EE);
    WENT(1, "POST /p301 +h|");

    PAGE("/three");
    CODE(0, 200); LENGTH(0, 0, 10);
    OUT(0, cellHttpResponseGetAllHeaders(t, G(RES), G(RES + 4), 0, 0, G(RES + 8)), 0, 3, 0x4C, EE);
    ALL(0, 1000, POOL, 3, 0x4C);
    CHECK(!memcmp(vm_base + POOL + 24, "Content-Type\0text/xml\0X-Region\0us\0Content-Length\00010", 52), "the strings");
    CHECK(vm_read32(POOL) == POOL + 24 && vm_read32(POOL + 4) == POOL + 37 && vm_read32(POOL + 20) == POOL + 73, "the array");
    ALL(0x80711001, 0, POOL, 3, 0x18);
    ALL(0x80710006, 1, EE, EE, EE); ALL(0x80710006, 23, EE, EE, EE);
    ALL(0x80711001, 24, POOL, 3, 0x18); ALL(0x80711001, 42, POOL, 3, 0x18); ALL(0x80711001, 60, POOL, 3, 0x3A); ALL(0x80711001, 73, POOL, 3, 0x3A);
    ALL(0, 82, POOL, 3, 0x4C);
    OUT(0, cellHttpResponseGetAllHeaders(t, 0, 0, 0, 0, G(RES + 8)), EE, EE, 0x4C);
    OUT(0x80710004, cellHttpResponseGetAllHeaders(t, G(RES), G(RES + 4), 0, 0, 0), EE, EE, EE);
    OUT(0x80710004, cellHttpResponseGetAllHeaders(t, 0, 0, G(POOL), 1000, 0), EE, EE, EE);
    OUT(0, cellHttpResponseGetAllHeaders(t, 0, G(RES + 4), G(POOL), 1000, G(RES + 8)), EE, 3, 0x4C);
    OUT(0, cellHttpResponseGetAllHeaders(t, G(RES), 0, G(POOL), 1000, 0), POOL, EE, EE);
    GET(0, "x-REGION", 300, POOL, POOL + 9, 0xC); POOL_IS("X-Region\0us");
    GET(0x80710016, "nope", 300, EE, EE, EE);
    OUT(0, cellHttpResponseGetHeader(t, G(RES), G(gstr("X-Region")), 0, 0, G(RES + 8)), EE, EE, 0xC);
    GET(0x80711001, "X-Region", 6, 0, 0, EE); POOL_IS("\0\0\0\0\0\0on\0us");
    GET(0x80711001, "X-Region", 0, 0, 0, EE);
    OUT(0, cellHttpResponseGetHeader(t, 0, G(gstr("X-Region")), G(POOL), 300, G(RES + 8)), EE, EE, 0xC);
    OUT(0x80710005, cellHttpResponseGetHeader(t, G(RES), 0, G(POOL), 300, G(RES + 8)), EE, EE, EE);
    OUT(0x80711002, cellHttpResponseGetHeader(t, G(RES), G(gstr("X-Region")), 0, 0, 0), EE, EE, EE);
    OUT(0, cellHttpResponseGetHeader(t, G(RES), G(gstr("X-Region")), G(POOL), 300, 0), POOL, POOL + 9, EE);
    LINE(0, 300, POOL, 1, 1, POOL + 5, 200, 0, 8); POOL_IS("HTTP\0OK");
    LINE(0, 8, POOL, 1, 1, POOL + 5, 200, 0, 8);
    LINE(0x80711001, 7, 0, 0, 0, 0, 0, 0, EE); POOL_IS("\0\0\0\0\0\0");
    LINE(0x80711001, 0, 0, 0, 0, 0, 0, 0, EE);
    OUT(0, cellHttpResponseGetStatusLine(t, G(RES), 0, 0, G(RES + 24)), EE, EE, EE, EE, EE, EE, 8);
    OUT(0, cellHttpResponseGetStatusLine(t, 0, G(POOL), 300, G(RES + 24)), EE, EE, EE, EE, EE, EE, 8);
    OUT(0, cellHttpResponseGetStatusLine(t, G(RES), G(POOL), 300, 0), POOL, 1, 1, POOL + 5, 200, 0, EE);
    OUT(0x80711002, cellHttpResponseGetStatusLine(t, G(RES), 0, 0, 0), EE, EE, EE, EE, EE, EE, EE);
    RC(0x80710004, cellHttpResponseGetStatusCode(t, 0));
    RC(0x80710004, cellHttpResponseGetContentLength(t, 0));
    RECV(0, 4, "0123");
    OUT(0x80710004, cellHttpRecvResponse(t, G(POOL), 0, G(RES)), 0);
    OUT(0x80710004, cellHttpRecvResponse(t, 0, 4, G(RES)), 0);
    RC(0, cellHttpRecvResponse(t, G(POOL), 2, 0));
    RECV(0, 64, "6789"); RECV(0, 64, ""); CODE(0, 200); LENGTH(0, 0, 10);
    WENT(1, "GET /three|");

    /* Odd headers and status lines */
    PAGE("/dup"); ALL(0, 1000, POOL, 6, 0x63);
    CHECK(!memcmp(vm_base + POOL + 48, "X-D\0001\0x-d\0002\0X-Sp\0pad\0X-E\0\0X-C\0a:b\0Content-Length\0000", 51), "the strings");
    GET(0, "X-D", 300, POOL, POOL + 4, 6); GET(0, "X-E", 300, POOL, POOL + 4, 5); RECV(0, 64, ""); end();
    PAGE("/fold"); ALL(0, 1000, POOL, 2, 0x29); GET(0, "X-F", 300, POOL, POOL + 4, 8); POOL_IS("X-F\0a b"); end();
    PAGE("/xlen"); LENGTH(0, 0, 2); RECV(0, 64, "ok"); end();
    PAGE("/lf"); CODE(0, 200); LENGTH(0, 0, 2); ALL(0, 1000, POOL, 2, 0x27); RECV(0, 20, "ok"); end();
    PAGE("/cut"); CODE(0, 200); ALL(0, 1000, POOL, 2, 0x1E); RECV(0, 8, ""); end();
    PAGE("/204"); CODE(0, 204); LENGTH(0x80710017, EE, EE); LINE(0, 300, POOL, 1, 1, POOL + 5, 204, 0, 0x10); ALL(0, 1000, POOL, 0, 0); RECV(0, 64, ""); end();
    PAGE("/304"); CODE(0, 304); LENGTH(0, 0, 5); RECV(0, 64, ""); end();
    PAGE("/404"); CODE(0, 404); LINE(0, 300, POOL, 1, 0, POOL + 5, 404, 0, 0x15); POOL_IS("HTTP\0Not  Found here"); RECV(0, 64, "abc"); end();
    PAGE("/noreason"); LINE(0, 300, POOL, 1, 1, POOL + 5, 200, 0, 6); end();
    PAGE("/100"); CODE(0, 200); RECV(0, 64, "ok"); end();
    create("HEAD", "/head"); SEND(0); CODE(0, 200); LENGTH(0, 0, 5); RECV(0, 64, ""); end();
    PAGE("/many"); OUT(0, cellHttpResponseGetAllHeaders(t, G(RES), G(RES + 4), 0, 0, G(RES + 8)), 0, 0xC9, 0x2409); RECV(0, 64, "ok"); end();
    PAGE("/fits"); CODE(0, 200); end();
    requests = 15; went(__LINE__, 0, "");

    /* Bodies: a plain one as it arrives, a chunked one to the brim */
    PAGE("/slow"); RECV(0, 64, "abcd"); RECV(0, 64, "efgh"); RECV(0, 64, ""); end();
    PAGE("/trunc"); RECV(0, 64, "abc"); RECV(0, 64, ""); RECV(0, 64, ""); end();
    PAGE("/nolen"); LENGTH(0x80710017, EE, EE); RECV(0, 3, "sho"); RECV(0, 64, "rt"); RECV(0, 64, ""); end();
    PAGE("/chunk"); LENGTH(0x80710017, EE, EE); ALL(0, 1000, POOL, 1, 0x22);
    RECV(0, 8, "hello wo"); RECV(0, 8, "rld"); RECV(0, 8, ""); ALL(0, 1000, POOL, 2, 0x2F); end();   /* and the trailer */
    PAGE("/cbad"); RECV(0, 20, ""); RECV(0, 20, ""); ALL(0, 1000, POOL, 1, 0x22); end();
    PAGE("/ctrunc"); RECV(0x8071005A, 20, "hello"); RECV(0x8071005A, 20, ""); CODE(0, 200); end();
    PAGE("/cnoend"); RECV(0x8071005A, 20, "hello"); RECV(0x8071005A, 20, ""); end();
    PAGE("/cboth"); LENGTH(0, 0, 3); RECV(0, 20, "hello"); RECV(0, 20, ""); end();
    PAGE("/large");
    {
        char want[3001] = "";
        u32 n = 0;
        strcat(strcpy(want, strstr(large, "\r\n\r\n") + 4), large + 200);
        for (int i = 0; i < 100 && n < 3000; i++) { RC(0, cellHttpRecvResponse(t, G(POOL + n), 3000 - n, G(RES))); n += vm_read32(RES); }
        CHECK(n == 3000 && !memcmp(vm_base + POOL, want, 3000), "%u bytes of the large body", n);
    }
    end();
    requests += 9; went(__LINE__, 0, "");

    /* No usable response: SendRequest says so, and so does every call after it */
    static const struct { const char* path; u32 rc; } bad[] = {{"/none", 0x80711008}, {"/junk", 0x80711008}, {"/long", 0x80710045}};
    for (int i = 0; i < 3; i++) {
        create("GET", bad[i].path);
        clear(); RC(bad[i].rc, cellHttpSendRequest(t, 0, 0, G(RES))); CHECK(vm_read32(RES) == 0, "sent");
        clear(); RC(bad[i].rc, cellHttpResponseGetStatusCode(t, G(RES))); RC(bad[i].rc, cellHttpRecvResponse(t, G(POOL), 64, G(RES)));
        RC(bad[i].rc, cellHttpResponseGetAllHeaders(t, G(RES), G(RES + 4), 0, 0, G(RES + 8)));
        CHECK(vm_read32(RES) == EE, "an output was written");
        SEND(bad[i].rc);
        vm_write32(RES, gstr("A")); vm_write32(RES + 4, gstr("1")); RC(0x80710015, cellHttpRequestSetHeader(t, G(RES)));
        end();
    }
    went(__LINE__, 3, "GET /none|GET /junk|GET /long|");

    /* Redirects */
#define FOLLOW(method, path, code, n, want) do { create(method, path); SEND(0); CODE(0, code); WENT(n, want); } while (0)
    FOLLOW("GET", "/r300", 200, 2, "GET /r300|GET /three|"); FOLLOW("GET", "/r301", 200, 2, "GET /r301|GET /three|");
    FOLLOW("GET", "/r303", 200, 2, "GET /r303|GET /three|"); FOLLOW("GET", "/r307", 200, 2, "GET /r307|GET /three|");
    FOLLOW("GET", "/r308", 200, 2, "GET /r308|GET /three|");
    PAGE("/r302"); RECV(0, 8, "01234567"); WENT(2, "GET /r302|GET /three|");
    FOLLOW("HEAD", "/r302", 200, 2, "HEAD /r302|HEAD /three|"); FOLLOW("HEAD", "/r308", 200, 2, "HEAD /r308|HEAD /three|");
    FOLLOW("PUT", "/r302", 200, 2, "PUT /r302|GET /three|"); FOLLOW("DELETE", "/r307", 200, 2, "DELETE /r307|DELETE /three|");
    FOLLOW("PUT", "/r308", 308, 1, "PUT /r308|"); FOLLOW("PUT", "/r300", 300, 1, "PUT /r300|");
    FOLLOW("GET", "/d/rel", 200, 2, "GET /d/rel|GET /d/x/y?q=1|"); FOLLOW("GET", "/d/up", 200, 2, "GET /d/up|GET /three|");
    FOLLOW("GET", "/q?a=1", 200, 2, "GET /q?a=1|GET /?b=2|"); FOLLOW("GET", "/frag", 200, 2, "GET /frag|GET /three#f|");
    FOLLOW("GET", "/n5", 200, 7, "GET /n5|GET /n4|GET /n3|GET /n2|GET /n1|GET /n0|GET /three|");
    create("GET", "/loop"); SEND(0x80710018); CODE(0, 302); RECV(0, 8, "no");
    WENT(7, "GET /loop|GET /loop|GET /loop|GET /loop|GET /loop|GET /loop|GET /loop|");
    static const struct { const char* path; u32 rc; } lost[] = {{"/noloc", 0x80710016}, {"/r305", 0x80710054}, {"/https", 0x80710026}};
    for (int i = 0; i < 3; i++) { create("GET", lost[i].path); SEND(lost[i].rc); CODE(0x80710013, EE); OUT(0x80710013, cellHttpRecvResponse(t, G(POOL), 8, G(RES)), EE); end(); }
    went(__LINE__, 3, "GET /noloc|GET /r305|GET /https|");
    PAGE("/host");   /* the next host's name goes into the request, the title's headers stay */
    RC(0, cellHttpRequestGetHeader(t, G(RES), G(gstr("Host")), G(POOL), 300, 0));
    CHECK(!strncmp((char*)vm_base + POOL + 5, "LOCALHOST:", 10), "Host is %s", (char*)vm_base + POOL + 5);
    WENT(2, "GET /host|GET /three|");
    /* With a body */
    post("/p301", "hi"); OUT(0, cellHttpSendRequest(t, G(gstr("hi")), 2, G(RES)), 2); CODE(0, 200);
    CHECK(!strstr(listener_request(requests), "\r\nContent-Length: 0"), "length");
    end(); CHECK(!strstr(listener_request(requests + 1), "Content-Length"), "a GET without a length"); went(__LINE__, 2, "POST /p301 +hi|GET /three|");
    post("/p307", "hi"); OUT(0, cellHttpSendRequest(t, G(gstr("hi")), 2, G(RES)), 2); CODE(0, 200); WENT(2, "POST /p307 +hi|POST /three2 +hi|");
    post("/p308", "hi"); OUT(0, cellHttpSendRequest(t, G(gstr("hi")), 2, G(RES)), 2); CODE(0, 308); RECV(0, 8, "no"); WENT(1, "POST /p308 +hi|");
    post("/p5", "hello");   /* in parts it cannot be repeated */
    OUT(0, cellHttpSendRequest(t, G(gstr("hel")), 3, G(RES)), 3); OUT(0x80710015, cellHttpSendRequest(t, G(gstr("lo")), 2, G(RES)), EE); CODE(0, 307);
    WENT(1, "POST /p5 +hello|");

    cellHttpDestroyClient(client);
    cellHttpEnd();
    printf("%s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    return fails != 0;
}
