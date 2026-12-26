/*
 * Cross-thread abort, close, and destroy against a blocked cellHttpSendRequest
 * or cellHttpRecvResponse, plus post-abort return codes measured against Sony's
 * libhttp.sprx (firmware 4.93) in RPCS3.
 *
 * Built and run by tools/test_http_abort_concurrent.py on Windows, Linux, and
 * macOS. Every stalled server connection holds open for 2.5 s so a failed wake
 * is caught immediately by the elapsed-time check.
 */
#include "../cellHttp.c"
#include <time.h>

#ifdef _WIN32
static void nap_ms(int ms) { Sleep((DWORD)ms); }
static unsigned long long now_ms(void) { return (unsigned long long)GetTickCount64(); }
#else
#include <arpa/inet.h>
static void nap_ms(int ms) { usleep((useconds_t)ms * 1000); }
static unsigned long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000ull + (unsigned long long)(ts.tv_nsec / 1000000l);
}
#endif

uint8_t* vm_base;
uint32_t ppu_vm_size = 0x10000;
int g_resv_store_active;
int g_spu_coh_armed;
uint32_t g_ww_lo, g_ww_hi;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
void spu_coh_notify_write(uint32_t a) { (void)a; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}

static int s_failed;
static void check(int ok, const char* what)
{
    printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) s_failed++;
}

/* ---------------------------------------------------------------------------
 * Minimal concurrent loopback server:
 *   /ok         -> 200 OK with body "OK"
 *   /stall-body -> 200 OK + Content-Length: 100, then stalls 2.5 s before closing
 *   /stall-head -> accepts request, stalls 2.5 s before sending anything
 * -----------------------------------------------------------------------*/
static http_socket_t s_srv_fd = HTTP_INVALID_SOCKET;
static u16 s_srv_port;
static volatile int s_srv_stop;

typedef struct { http_socket_t c; } ConnArg;

#ifdef _WIN32
static DWORD WINAPI serve_conn(LPVOID p)
#else
static void* serve_conn(void* p)
#endif
{
    http_socket_t c = ((ConnArg*)p)->c;
    free(p);
    char req[4096];
    size_t n = 0;
    while (n + 1 < sizeof req) {
        int r = (int)recv(c, req + n, (int)(sizeof req - 1 - n), 0);
        if (r <= 0) { http_closesocket(c); return 0; }
        n += (size_t)r;
        req[n] = '\0';
        if (strstr(req, "\r\n\r\n")) break;
    }
    if (strstr(req, " /ok ")) {
        const char* resp = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nOK";
        http_send_all(c, resp, (u32)strlen(resp));
    } else if (strstr(req, " /stall-body ")) {
        const char* hdr = "HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n";
        http_send_all(c, hdr, (u32)strlen(hdr));
        for (int i = 0; i < 250 && !s_srv_stop; i++) nap_ms(10);
    } else if (strstr(req, " /stall-head ")) {
        for (int i = 0; i < 250 && !s_srv_stop; i++) nap_ms(10);
    }
    http_closesocket(c);
    return 0;
}

#ifdef _WIN32
static DWORD WINAPI accept_loop(LPVOID unused)
#else
static void* accept_loop(void* unused)
#endif
{
    (void)unused;
    while (!s_srv_stop) {
        http_socket_t c = accept(s_srv_fd, NULL, NULL);
        if (c == HTTP_INVALID_SOCKET) break;
        ConnArg* a = (ConnArg*)malloc(sizeof *a);
        if (!a) { http_closesocket(c); continue; }
        a->c = c;
#ifdef _WIN32
        HANDLE th = CreateThread(NULL, 0, serve_conn, a, 0, NULL);
        if (th) CloseHandle(th); else { free(a); http_closesocket(c); }
#else
        pthread_t th;
        if (pthread_create(&th, NULL, serve_conn, a) == 0) pthread_detach(th);
        else { free(a); http_closesocket(c); }
#endif
    }
    return 0;
}

static int start_server(void)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t al = sizeof a;
    s_srv_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (s_srv_fd == HTTP_INVALID_SOCKET || bind(s_srv_fd, (struct sockaddr*)&a, sizeof a) ||
        getsockname(s_srv_fd, (struct sockaddr*)&a, &al) || listen(s_srv_fd, 16))
        return 0;
    s_srv_port = ntohs(a.sin_port);
#ifdef _WIN32
    HANDLE th = CreateThread(NULL, 0, accept_loop, NULL, 0, NULL);
    if (!th) return 0;
    CloseHandle(th);
#else
    pthread_t th;
    if (pthread_create(&th, NULL, accept_loop, NULL) != 0) return 0;
    pthread_detach(th);
#endif
    return 1;
}

/* Guest-memory helpers */
static u32 put_str(u32 ea, const char* s)
{
    size_t n = strlen(s) + 1;
    memcpy(vm_base + ea, s, n);
    return ea;
}

static CellHttpTransId make_trans(CellHttpClientId cid, const char* path)
{
    u32 uri_ea = 0x2000, scheme_ea = 0x2100, host_ea = 0x2120, path_ea = 0x2160;
    u32 method_ea = 0x2200, tid_ea = 0x2240;
    put_str(scheme_ea, "http");
    put_str(host_ea, "127.0.0.1");
    put_str(path_ea, path);
    put_str(method_ea, "GET");
    vm_write32(uri_ea + 0, scheme_ea);
    vm_write32(uri_ea + 4, host_ea);
    vm_write32(uri_ea + 8, 0);
    vm_write32(uri_ea + 12, 0);
    vm_write32(uri_ea + 16, path_ea);
    vm_write32(uri_ea + 20, s_srv_port);
    vm_write32(uri_ea + 24, 0);
    s32 r = cellHttpCreateTransaction((CellHttpTransId*)(uintptr_t)tid_ea, cid,
                                      (const char*)(uintptr_t)method_ea,
                                      (const CellHttpUri*)(uintptr_t)uri_ea);
    check(r == CELL_OK, "CreateTransaction");
    return vm_read32(tid_ea);
}

typedef struct {
    CellHttpTransId tid;
    int             is_send;
    volatile int    started;
    volatile s32    ret;
    u32             out_count;
    unsigned long long elapsed_ms;
} WorkerState;

#ifdef _WIN32
static DWORD WINAPI worker_fn(LPVOID p)
#else
static void* worker_fn(void* p)
#endif
{
    WorkerState* w = (WorkerState*)p;
    u32 buf_ea = 0x4000, cnt_ea = 0x4200;
    vm_write32(cnt_ea, 0xCAFEBABEu);
    w->started = 1;
    unsigned long long t0 = now_ms();
    if (w->is_send) {
        w->ret = cellHttpSendRequest(w->tid, NULL, 0, (u32*)(uintptr_t)cnt_ea);
    } else {
        w->ret = cellHttpRecvResponse(w->tid, (void*)(uintptr_t)buf_ea, 64, (u32*)(uintptr_t)cnt_ea);
    }
    w->elapsed_ms = now_ms() - t0;
    w->out_count = vm_read32(cnt_ea);
    return 0;
}

static void run_concurrent_case(const char* name, int is_send, const char* op)
{
    u32 cid_ea = 0x1000, sent_ea = 0x1004, status_ea = 0x1008;
    u32 buf_ea = 0x4400, cnt_ea = 0x4500;
    char what[200];

    s32 r = cellHttpCreateClient((CellHttpClientId*)(uintptr_t)cid_ea);
    check(r == CELL_OK, name);
    CellHttpClientId cid = vm_read32(cid_ea);
    CellHttpTransId tid = make_trans(cid, is_send ? "/stall-head" : "/stall-body");

    if (!is_send) {
        r = cellHttpSendRequest(tid, NULL, 0, (u32*)(uintptr_t)sent_ea);
        snprintf(what, sizeof what, "%s: pre SendRequest = 0 (got 0x%08x)", name, (unsigned)r);
        check(r == CELL_OK, what);
        r = cellHttpResponseGetStatusCode(tid, (s32*)(uintptr_t)status_ea);
        check(r == CELL_OK && vm_read32(status_ea) == 200, "pre GetStatusCode = 200");
    }

    WorkerState w;
    memset(&w, 0, sizeof w);
    w.tid = tid;
    w.is_send = is_send;

#ifdef _WIN32
    HANDLE th = CreateThread(NULL, 0, worker_fn, &w, 0, NULL);
    check(th != NULL, "CreateThread worker");
#else
    pthread_t th;
    check(pthread_create(&th, NULL, worker_fn, &w) == 0, "pthread_create worker");
#endif

    while (!w.started) nap_ms(1);
    nap_ms(150);   /* let worker block inside recv() */

    unsigned long long t_op = now_ms();
    if (!strcmp(op, "abort"))
        r = cellHttpTransactionAbortConnection(tid);
    else if (!strcmp(op, "close_all"))
        r = cellHttpClientCloseAllConnections(cid);
    else if (!strcmp(op, "destroy_trans"))
        r = cellHttpDestroyTransaction(tid);
    else if (!strcmp(op, "destroy_client"))
        r = cellHttpDestroyClient(cid);
    else if (!strcmp(op, "http_end"))
        r = cellHttpEnd();
    snprintf(what, sizeof what, "%s: %s returned CELL_OK (got 0x%08x)", name, op, (unsigned)r);
    check(r == CELL_OK, what);

#ifdef _WIN32
    WaitForSingleObject(th, 5000);
    CloseHandle(th);
#else
    pthread_join(th, NULL);
#endif
    unsigned long long wake_ms = now_ms() - t_op;

    snprintf(what, sizeof what, "%s: worker returned 0x80710704 NET_EINTR (got 0x%08x)", name, (unsigned)w.ret);
    check((u32)w.ret == (u32)CELL_HTTP_ERROR_NET_EINTR, what);
    snprintf(what, sizeof what, "%s: woke promptly (%llu ms < 1000 ms)", name, wake_ms);
    check(wake_ms < 1000ull, what);
    if (!is_send) {
        snprintf(what, sizeof what, "%s: received == 0 (got %u)", name, w.out_count);
        check(w.out_count == 0, what);
    }

    if (!strcmp(op, "abort")) {
        r = cellHttpRecvResponse(tid, (void*)(uintptr_t)buf_ea, 64, (u32*)(uintptr_t)cnt_ea);
        snprintf(what, sizeof what, "%s: follow-up RecvResponse = 0x80710024 ABORTED (got 0x%08x)", name, (unsigned)r);
        check((u32)r == (u32)CELL_HTTP_ERROR_ABORTED, what);
        check(cellHttpDestroyTransaction(tid) == CELL_OK, "cleanup DestroyTransaction");
        check(cellHttpDestroyClient(cid) == CELL_OK, "cleanup DestroyClient");
    } else if (!strcmp(op, "close_all")) {
        check(cellHttpDestroyTransaction(tid) == CELL_OK, "cleanup DestroyTransaction");
        check(cellHttpDestroyClient(cid) == CELL_OK, "cleanup DestroyClient");
    } else if (!strcmp(op, "destroy_trans")) {
        check(cellHttpDestroyClient(cid) == CELL_OK, "cleanup DestroyClient");
    } else if (!strcmp(op, "http_end")) {
        check(cellHttpInit((void*)(uintptr_t)0x8000, 0x4000) == CELL_OK, "re-init after http_end");
    }
}

int main(void)
{
    vm_base = (uint8_t*)calloc(1, ppu_vm_size);
    if (!vm_base) return 1;

#ifdef _WIN32
    /* Hold an extra WSAStartup ref so cellHttpEnd()'s WSACleanup does not tear
     * down the test's loopback server socket. */
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif

    check(cellHttpInit((void*)(uintptr_t)0x8000, 0x4000) == CELL_OK, "cellHttpInit");
    check(start_server(), "loopback server started");

    /* 1. Single-threaded abort return codes (measured on Sony libhttp.sprx) */
    {
        u32 cid_ea = 0x1000, sent_ea = 0x1004, status_ea = 0x1008, buf_ea = 0x4400, cnt_ea = 0x4500;
        check(cellHttpCreateClient((CellHttpClientId*)(uintptr_t)cid_ea) == CELL_OK, "single CreateClient");
        CellHttpClientId cid = vm_read32(cid_ea);

        /* Invalid transId */
        check((u32)cellHttpTransactionAbortConnection(999) == (u32)CELL_HTTP_ERROR_BAD_TRANS,
              "abort invalid trans -> BAD_TRANS (0x80710011)");

        /* Abort BEFORE SendRequest */
        CellHttpTransId t1 = make_trans(cid, "/ok");
        check(cellHttpTransactionAbortConnection(t1) == CELL_OK, "abort before send -> OK");
        check((u32)cellHttpSendRequest(t1, NULL, 0, (u32*)(uintptr_t)sent_ea) == (u32)CELL_HTTP_ERROR_ABORTED,
              "SendRequest after abort -> 0x80710024");
        check((u32)cellHttpResponseGetStatusCode(t1, (s32*)(uintptr_t)status_ea) == (u32)CELL_HTTP_ERROR_NO_REQUEST_SENT,
              "GetStatusCode after pre-send abort -> 0x80710013");
        check((u32)cellHttpRecvResponse(t1, (void*)(uintptr_t)buf_ea, 64, (u32*)(uintptr_t)cnt_ea) == (u32)CELL_HTTP_ERROR_NO_REQUEST_SENT,
              "RecvResponse after pre-send abort -> 0x80710013");
        check(cellHttpDestroyTransaction(t1) == CELL_OK, "destroy t1");

        /* Abort AFTER SendRequest */
        CellHttpTransId t2 = make_trans(cid, "/stall-body");
        check(cellHttpSendRequest(t2, NULL, 0, (u32*)(uintptr_t)sent_ea) == CELL_OK, "t2 SendRequest");
        check(cellHttpTransactionAbortConnection(t2) == CELL_OK, "t2 abort after send -> OK");
        check((u32)cellHttpResponseGetStatusCode(t2, (s32*)(uintptr_t)status_ea) == (u32)CELL_HTTP_ERROR_ABORTED,
              "GetStatusCode after post-send abort -> 0x80710024");
        check((u32)cellHttpRecvResponse(t2, (void*)(uintptr_t)buf_ea, 64, (u32*)(uintptr_t)cnt_ea) == (u32)CELL_HTTP_ERROR_ABORTED,
              "RecvResponse after post-send abort -> 0x80710024");
        check(cellHttpDestroyTransaction(t2) == CELL_OK, "destroy t2");

        check(cellHttpDestroyClient(cid) == CELL_OK, "single DestroyClient");
    }

    /* 2. Cross-thread abort / close / destroy against blocked RecvResponse & SendRequest */
    run_concurrent_case("recv_vs_abort",          0, "abort");
    run_concurrent_case("send_vs_abort",          1, "abort");
    run_concurrent_case("recv_vs_close_all",      0, "close_all");
    run_concurrent_case("recv_vs_destroy_trans",  0, "destroy_trans");
    run_concurrent_case("recv_vs_destroy_client", 0, "destroy_client");
    run_concurrent_case("recv_vs_http_end",       0, "http_end");
    run_concurrent_case("send_vs_destroy_trans",  1, "destroy_trans");

    /* 3. Verify slots are cleanly reusable afterwards with a normal /ok request */
    {
        u32 cid_ea = 0x1000, sent_ea = 0x1004, buf_ea = 0x4400, cnt_ea = 0x4500;
        check(cellHttpCreateClient((CellHttpClientId*)(uintptr_t)cid_ea) == CELL_OK, "reuse CreateClient");
        CellHttpClientId cid = vm_read32(cid_ea);
        CellHttpTransId t = make_trans(cid, "/ok");
        check(cellHttpSendRequest(t, NULL, 0, (u32*)(uintptr_t)sent_ea) == CELL_OK, "reuse SendRequest /ok");
        check(cellHttpRecvResponse(t, (void*)(uintptr_t)buf_ea, 64, (u32*)(uintptr_t)cnt_ea) == CELL_OK, "reuse RecvResponse /ok");
        check(vm_read32(cnt_ea) == 2 && memcmp(vm_base + buf_ea, "OK", 2) == 0, "reuse body == OK");
        check(cellHttpDestroyTransaction(t) == CELL_OK, "reuse DestroyTransaction");
        check(cellHttpDestroyClient(cid) == CELL_OK, "reuse DestroyClient");
    }

    s_srv_stop = 1;
    http_closesocket(s_srv_fd);
    cellHttpEnd();
#ifdef _WIN32
    WSACleanup();
#endif
    free(vm_base);

    if (s_failed) {
        printf("FAIL (%d failed)\n", s_failed);
        return 1;
    }
    puts("PASS (0 failed)");
    return 0;
}
