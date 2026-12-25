/*
 * ps3recomp - cellHttp HLE implementation
 *
 * Real HTTP client using native sockets (Winsock2 on Windows, POSIX elsewhere).
 * Resolves hostnames, connects via TCP, sends HTTP/1.1 requests, and receives
 * responses with header parsing and body streaming.
 */

#include "../../runtime/memory/vm_watch_hooks.h"
#include "cellHttp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../runtime/ppu/ppu_memory.h"   /* vm_write*: guest EA -> host, byte-swapped */

/* ---------------------------------------------------------------------------
 * Platform socket abstraction
 * -----------------------------------------------------------------------*/
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
typedef SOCKET http_socket_t;
#define HTTP_INVALID_SOCKET INVALID_SOCKET
#define http_closesocket closesocket
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <netdb.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
typedef int http_socket_t;
#define HTTP_INVALID_SOCKET (-1)
#define http_closesocket close
#endif
#include "host_socket_send.h"

/* Guest-EA marshalling: the generic HLE adapter passes PPC r3.. verbatim, so
 * pointer arguments are guest effective addresses, not host pointers. Translate
 * through vm_base before dereferencing. */
extern uint8_t* vm_base;
#define GUEST_PTR(p, T) ((T)((p) ? (void*)(vm_base + (uint32_t)(uintptr_t)(p)) : (void*)0))

/* ---------------------------------------------------------------------------
 * Internal state
 * -----------------------------------------------------------------------*/

static int s_http_initialized = 0;
#ifdef _WIN32
static int s_wsa_initialized = 0;
#endif

typedef struct {
    int                  in_use;
    u32                  resolve_timeout;
    u32                  connect_timeout;
    u32                  send_timeout;
    u32                  recv_timeout;
} HttpClientSlot;

/* A request header the title set; one allocation holds both strings. */
typedef struct {
    char* name;
    char* value;
} HttpHeader;

/* Header receive buffer size - enough for typical HTTP response headers */
#define HTTP_HDR_BUF_SIZE 8192

typedef struct {
    int                  in_use;
    CellHttpClientId     client;
    char                 method[16];
    char                 url[1024];
    char                 hostname[256];
    char                 path[512];
    u32                  port;
    s32                  status_code;
    u64                  content_length;
    int                  content_length_known;
    u64                  request_content_length;
    int                  request_content_length_set;
    int                  aborted;

    /* The headers the title set, in order */
    HttpHeader*          headers;
    u32                  header_count;

    int                  request_sent;     /* the request's headers are out */
    u64                  request_body_sent;

    /* Socket and recv state */
    http_socket_t        sock;
    int                  headers_parsed;
    u32                  body_received;
    int                  conn_close;       /* server sent Connection: close */
    int                  eof_reached;

    /* Buffer for accumulating response header bytes */
    char                 hdr_buf[HTTP_HDR_BUF_SIZE];
    u32                  hdr_buf_len;
    /* Leftover body bytes that arrived with the header read */
    char*                body_overflow;
    u32                  body_overflow_len;
} HttpTransSlot;

static HttpClientSlot s_clients[CELL_HTTP_MAX_CLIENTS];
static HttpTransSlot  s_transactions[CELL_HTTP_MAX_TRANSACTIONS];

/* ---------------------------------------------------------------------------
 * Helpers
 * -----------------------------------------------------------------------*/

/* Apply a timeout (in microseconds) to the transaction's socket. */
static void http_apply_timeout(http_socket_t sock, int send, u32 usec)
{
    if (sock == HTTP_INVALID_SOCKET)
        return;

#ifdef _WIN32
    /* Winsock SO_RCVTIMEO/SO_SNDTIMEO takes milliseconds as DWORD */
    DWORD ms = usec / 1000;
    if (ms == 0 && usec > 0)
        ms = 1;
    setsockopt(sock, SOL_SOCKET, send ? SO_SNDTIMEO : SO_RCVTIMEO,
               (const char*)&ms, sizeof(ms));
#else
    struct timeval tv;
    tv.tv_sec  = usec / 1000000;
    tv.tv_usec = usec % 1000000;
    setsockopt(sock, SOL_SOCKET, send ? SO_SNDTIMEO : SO_RCVTIMEO,
               &tv, sizeof(tv));
#endif
}

/* Close the socket in a transaction slot if open, reset state. */
static void http_close_slot_socket(HttpTransSlot* t)
{
    if (t->sock != HTTP_INVALID_SOCKET) {
        http_closesocket(t->sock);
        t->sock = HTTP_INVALID_SOCKET;
    }
    t->headers_parsed = 0;
    t->body_received  = 0;
    t->hdr_buf_len    = 0;
    t->conn_close     = 0;
    t->eof_reached    = 0;
    if (t->body_overflow) {
        free(t->body_overflow);
        t->body_overflow = NULL;
    }
    t->body_overflow_len = 0;
}

static void http_free_headers(HttpTransSlot* t)
{
    for (u32 i = 0; i < t->header_count; i++) free(t->headers[i].name);
    free(t->headers);
    t->headers = NULL;
    t->header_count = 0;
}

/* Send all bytes on a socket, handling partial sends. Returns 0 on success. */
static int http_send_all(http_socket_t sock, const char* data, u32 len)
{
    u32 total = 0;
    while (total < len) {
        int n = send(sock, data + total, (int)(len - total), PS3_NET_HOST_SEND_FLAGS);
        if (n <= 0)
            return -1;
        total += (u32)n;
    }
    return 0;
}

/* Find "\r\n\r\n" in a buffer, return pointer to start of body or NULL. */
static const char* http_find_header_end(const char* buf, u32 len)
{
    if (len < 4)
        return NULL;
    for (u32 i = 0; i <= len - 4; i++) {
        if (buf[i] == '\r' && buf[i+1] == '\n' &&
            buf[i+2] == '\r' && buf[i+3] == '\n')
            return buf + i + 4;
    }
    return NULL;
}

/* Case-insensitive strstr for header matching. */
static const char* http_strcasestr(const char* haystack, const char* needle)
{
    if (!haystack || !needle)
        return NULL;
    size_t nlen = strlen(needle);
    if (nlen == 0)
        return haystack;
    for (; *haystack; haystack++) {
        int match = 1;
        for (size_t i = 0; i < nlen; i++) {
            char a = haystack[i];
            char b = needle[i];
            if (a >= 'A' && a <= 'Z') a += 32;
            if (b >= 'A' && b <= 'Z') b += 32;
            if (a != b) { match = 0; break; }
        }
        if (match)
            return haystack;
    }
    return NULL;
}

/* Parse the response headers that have been accumulated in hdr_buf.
 * Extracts status code, Content-Length, Connection: close.
 * Returns 0 on success, -1 on parse failure. */
static int http_parse_response_headers(HttpTransSlot* t, const char* hdr_end)
{
    u32 hdr_len = (u32)(hdr_end - t->hdr_buf);

    /* Null-terminate the header section for string ops (we have room) */
    char saved = *hdr_end;
    /* We can't write past hdr_buf if hdr_end points there, but hdr_end is
     * within hdr_buf or at the boundary. We'll work with the length instead. */

    /* Parse status line: "HTTP/1.x SSS reason\r\n" */
    int major = 0, minor = 0, status = 0;
    if (sscanf(t->hdr_buf, "HTTP/%d.%d %d", &major, &minor, &status) < 3) {
        printf("[cellHttp]   Failed to parse status line\n");
        return -1;
    }
    t->status_code = (s32)status;
    printf("[cellHttp]   Response status: %d\n", status);

    /* Temporarily null-terminate header section for searching */
    char term_buf[HTTP_HDR_BUF_SIZE];
    if (hdr_len >= HTTP_HDR_BUF_SIZE)
        hdr_len = HTTP_HDR_BUF_SIZE - 1;
    memcpy(term_buf, t->hdr_buf, hdr_len);
    term_buf[hdr_len] = '\0';

    /* Content-Length */
    t->content_length_known = 0;
    const char* cl = http_strcasestr(term_buf, "content-length:");
    if (cl) {
        cl += 15; /* skip "content-length:" */
        while (*cl == ' ') cl++;
        t->content_length = (u64)strtoull(cl, NULL, 10);
        t->content_length_known = 1;
        printf("[cellHttp]   Content-Length: %llu\n",
               (unsigned long long)t->content_length);
    }

    /* Connection: close */
    t->conn_close = 0;
    const char* conn = http_strcasestr(term_buf, "connection:");
    if (conn) {
        conn += 11;
        while (*conn == ' ') conn++;
        if (http_strcasestr(conn, "close"))
            t->conn_close = 1;
    }

    /* Store leftover body bytes */
    u32 total_in_buf = t->hdr_buf_len;
    u32 body_start   = (u32)(hdr_end - t->hdr_buf);
    u32 leftover     = total_in_buf - body_start;
    if (leftover > 0) {
        t->body_overflow = (char*)malloc(leftover);
        if (t->body_overflow) {
            memcpy(t->body_overflow, hdr_end, leftover);
            t->body_overflow_len = leftover;
        }
    }

    t->headers_parsed = 1;
    return 0;
}

/* ---------------------------------------------------------------------------
 * API implementations
 * -----------------------------------------------------------------------*/

s32 cellHttpInit(void* pool, u32 poolSize)
{
    printf("[cellHttp] Init(pool=%p, poolSize=%u)\n", pool, poolSize);

    if (s_http_initialized)
        return CELL_HTTP_ERROR_ALREADY_INITIALIZED;

#ifdef _WIN32
    if (!s_wsa_initialized) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            printf("[cellHttp] WSAStartup failed\n");
            return CELL_HTTP_ERROR_UNKNOWN;
        }
        s_wsa_initialized = 1;
    }
#endif

    memset(s_clients, 0, sizeof(s_clients));
    memset(s_transactions, 0, sizeof(s_transactions));

    /* Ensure all sockets are marked invalid */
    for (u32 i = 0; i < CELL_HTTP_MAX_TRANSACTIONS; i++) {
        s_transactions[i].sock = HTTP_INVALID_SOCKET;
    }

    s_http_initialized = 1;
    return CELL_OK;
}

s32 cellHttpEnd(void)
{
    printf("[cellHttp] End()\n");

    if (!s_http_initialized)
        return CELL_HTTP_ERROR_NOT_INITIALIZED;

    /* Close any open sockets */
    for (u32 i = 0; i < CELL_HTTP_MAX_TRANSACTIONS; i++) {
        if (s_transactions[i].in_use) {
            http_close_slot_socket(&s_transactions[i]);
            http_free_headers(&s_transactions[i]);
        }
    }

    memset(s_clients, 0, sizeof(s_clients));
    memset(s_transactions, 0, sizeof(s_transactions));

    /* Re-invalidate sockets after memset */
    for (u32 i = 0; i < CELL_HTTP_MAX_TRANSACTIONS; i++) {
        s_transactions[i].sock = HTTP_INVALID_SOCKET;
    }

    s_http_initialized = 0;

#ifdef _WIN32
    if (s_wsa_initialized) {
        WSACleanup();
        s_wsa_initialized = 0;
    }
#endif

    return CELL_OK;
}

s32 cellHttpCreateClient(CellHttpClientId* clientId)
{
    if (!s_http_initialized)
        return CELL_HTTP_ERROR_NOT_INITIALIZED;

    if (!clientId)
        return CELL_HTTP_ERROR_NO_BUFFER;

    for (u32 i = 0; i < CELL_HTTP_MAX_CLIENTS; i++) {
        if (!s_clients[i].in_use) {
            s_clients[i].in_use = 1;
            s_clients[i].resolve_timeout = 30000000; /* 30s default */
            s_clients[i].connect_timeout = 30000000;
            s_clients[i].send_timeout    = 120000000;
            s_clients[i].recv_timeout    = 120000000;
            vm_write32((u32)(uintptr_t)clientId, i);
            printf("[cellHttp] CreateClient(id=%u)\n", i);
            return CELL_OK;
        }
    }

    return CELL_HTTP_ERROR_NO_MEMORY;
}

s32 cellHttpDestroyClient(CellHttpClientId clientId)
{
    if (!s_http_initialized)
        return CELL_HTTP_ERROR_NOT_INITIALIZED;

    if (clientId >= CELL_HTTP_MAX_CLIENTS || !s_clients[clientId].in_use)
        return CELL_HTTP_ERROR_BAD_CLIENT;

    /* Destroy all transactions belonging to this client */
    for (u32 i = 0; i < CELL_HTTP_MAX_TRANSACTIONS; i++) {
        if (s_transactions[i].in_use && s_transactions[i].client == clientId) {
            http_close_slot_socket(&s_transactions[i]);
            http_free_headers(&s_transactions[i]);
            s_transactions[i].in_use = 0;
        }
    }

    s_clients[clientId].in_use = 0;
    printf("[cellHttp] DestroyClient(id=%u)\n", clientId);
    return CELL_OK;
}

s32 cellHttpCreateTransaction(CellHttpTransId* transId, CellHttpClientId clientId,
                              const char* method, const CellHttpUri* uri)
{
    if (!s_http_initialized)
        return CELL_HTTP_ERROR_NOT_INITIALIZED;

    if (!transId) return CELL_HTTP_ERROR_NO_BUFFER;
    if (!method)  return CELL_HTTP_ERROR_BAD_METHOD;
    if (!uri)     return CELL_HTTP_ERROR_INVALID_URI;

    /* CellHttpUri is { const char* scheme, hostname, username, password,
     * path; u32 port; u8 reserved[4]; } -- five 4-byte EAs then the port,
     * twenty-eight bytes to the guest, so nothing but scheme lines up if you
     * cast. Pull each field out by guest offset: the path is the fifth
     * pointer (+16); +8 is the username, NULL in most requests. */
    u32 uri_ea = (u32)(uintptr_t)uri;
    u32 ea_scheme   = vm_read32(uri_ea +  0);
    u32 ea_hostname = vm_read32(uri_ea +  4);
    u32 ea_path     = vm_read32(uri_ea + 16);
    u32 uri_port    = vm_read32(uri_ea + 20);
    const char* uri_scheme   = ea_scheme   ? (const char*)(vm_base + ea_scheme)   : NULL;
    const char* uri_hostname = ea_hostname ? (const char*)(vm_base + ea_hostname) : NULL;
    const char* uri_path     = ea_path     ? (const char*)(vm_base + ea_path)     : NULL;
    method = GUEST_PTR(method, const char*);

    if (clientId >= CELL_HTTP_MAX_CLIENTS || !s_clients[clientId].in_use)
        return CELL_HTTP_ERROR_BAD_CLIENT;

    for (u32 i = 0; i < CELL_HTTP_MAX_TRANSACTIONS; i++) {
        if (!s_transactions[i].in_use) {
            HttpTransSlot* t = &s_transactions[i];
            memset(t, 0, sizeof(*t));

            t->in_use  = 1;
            t->client  = clientId;
            t->sock    = HTTP_INVALID_SOCKET;
            t->aborted = 0;
            t->request_content_length_set = 0;

            strncpy(t->method, method, sizeof(t->method) - 1);
            t->method[sizeof(t->method) - 1] = '\0';

            /* Store hostname, path, port separately for socket connect */
            strncpy(t->hostname,
                    uri_hostname ? uri_hostname : "unknown",
                    sizeof(t->hostname) - 1);
            t->hostname[sizeof(t->hostname) - 1] = '\0';

            strncpy(t->path,
                    uri_path ? uri_path : "/",
                    sizeof(t->path) - 1);
            t->path[sizeof(t->path) - 1] = '\0';

            t->port = uri_port ? uri_port : 80;

            /* Build URL string for logging */
            snprintf(t->url, sizeof(t->url), "%s://%s:%u%s",
                     uri_scheme   ? uri_scheme   : "http",
                     t->hostname, t->port, t->path);

            vm_write32((u32)(uintptr_t)transId, (u32)i);
            printf("[cellHttp] CreateTransaction(client=%u, %s %s) -> trans=%u\n",
                   clientId, method, t->url, i);
            return CELL_OK;
        }
    }

    return CELL_HTTP_ERROR_NO_MEMORY;
}

s32 cellHttpDestroyTransaction(CellHttpTransId transId)
{
    if (!s_http_initialized)
        return CELL_HTTP_ERROR_NOT_INITIALIZED;

    if (transId >= CELL_HTTP_MAX_TRANSACTIONS || !s_transactions[transId].in_use)
        return CELL_HTTP_ERROR_BAD_TRANS;

    http_close_slot_socket(&s_transactions[transId]);
    http_free_headers(&s_transactions[transId]);
    s_transactions[transId].in_use = 0;
    printf("[cellHttp] DestroyTransaction(trans=%u)\n", transId);
    return CELL_OK;
}

/* ASCII, case-insensitive. */
static int http_same_name(const char* a, const char* b)
{
    for (;; a++, b++) {
        int x = (unsigned char)*a, y = (unsigned char)*b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return 0;
        if (!x) return 1;
    }
}

static HttpHeader* http_find_header(HttpTransSlot* t, const char* name)
{
    for (u32 i = 0; i < t->header_count; i++)
        if (http_same_name(t->headers[i].name, name)) return &t->headers[i];
    return NULL;
}

/* The headers the library adds by itself, in its order: listed and sent before
 * the title's, each left out once the title sets one of that name. */
typedef struct {
    struct { const char* name; const char* value; } h[5];
    u32  count;
    char host[sizeof(((HttpTransSlot*)0)->hostname) + 12];
    char length[24];
} HttpDefaults;

static void http_defaults(HttpTransSlot* t, HttpDefaults* d)
{
    if (t->port == 80) snprintf(d->host, sizeof d->host, "%s", t->hostname);
    else               snprintf(d->host, sizeof d->host, "%s:%u", t->hostname, t->port);
    snprintf(d->length, sizeof d->length, "%llu", (unsigned long long)t->request_content_length);
    const char* const all[5][2] = {
        {"Host", d->host},
        {"User-Agent", "PS3Application libhttp/4.9.3-000 (CellOS)"},   /* as firmware 4.93 has it */
        {"Connection", "Keep-Alive"},
        {"Content-Length", t->request_content_length_set ? d->length : NULL},
        {"Accept-Encoding", "identity"},
    };
    d->count = 0;
    for (u32 i = 0; i < 5; i++) {
        if (!all[i][1] || http_find_header(t, all[i][0])) continue;
        d->h[d->count].name = all[i][0];
        d->h[d->count++].value = all[i][1];
    }
}

s32 cellHttpSendRequest(CellHttpTransId transId, const void* buf, u32 size,
                        u32* sent)
{
    if (!s_http_initialized)
        return CELL_HTTP_ERROR_NOT_INITIALIZED;

    if (transId >= CELL_HTTP_MAX_TRANSACTIONS || !s_transactions[transId].in_use)
        return CELL_HTTP_ERROR_BAD_TRANS;

    HttpTransSlot* t = &s_transactions[transId];

    /* The body is what cellHttpRequestSetContentLength announced, in as many
     * calls as the title likes. Without that length nothing of buf is sent,
     * and a Content-Length header of the title's own does not count. */
    const u64 body_left = t->request_content_length_set ? t->request_content_length - t->request_body_sent : 0;
    const u32 body = !buf ? 0 : size < body_left ? size : (u32)body_left;
    if (t->request_sent && !body_left)
        return CELL_HTTP_ERROR_ALREADY_SENT;

    if (t->aborted) {
        printf("[cellHttp] SendRequest(trans=%u) - transaction aborted\n", transId);
        return CELL_HTTP_ERROR_ABORTED;
    }

    printf("[cellHttp] SendRequest(trans=%u, %s %s, bodySize=%u)\n",
           transId, t->method, t->url, size);

    if (t->request_sent) goto send_body;
    http_close_slot_socket(t);

    /* ---- Resolve hostname ---- */
    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%u", t->port);

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family   = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    struct addrinfo* result = NULL;
    int gai = getaddrinfo(t->hostname, port_str, &hints, &result);
    if (gai != 0 || !result) {
        printf("[cellHttp]   getaddrinfo failed for '%s': %d\n", t->hostname, gai);
        if (result) freeaddrinfo(result);
        if (sent) vm_write32((u32)(uintptr_t)sent, (u32)0);
        return CELL_HTTP_ERROR_CONNECTION_FAILED;
    }

    /* ---- Create socket and connect ---- */
    http_socket_t sock = socket(result->ai_family, result->ai_socktype,
                                result->ai_protocol);
    if (sock == HTTP_INVALID_SOCKET) {
        printf("[cellHttp]   socket() failed\n");
        freeaddrinfo(result);
        if (sent) vm_write32((u32)(uintptr_t)sent, (u32)0);
        return CELL_HTTP_ERROR_CONNECTION_FAILED;
    }

    /* Apply timeouts from the owning client */
    HttpClientSlot* c = &s_clients[t->client];
    http_apply_timeout(sock, 1, c->send_timeout);
    http_apply_timeout(sock, 0, c->recv_timeout);

    if (connect(sock, result->ai_addr, (int)result->ai_addrlen) != 0) {
#ifdef _WIN32
        const int refused = WSAGetLastError() == WSAECONNREFUSED;
#else
        const int refused = errno == ECONNREFUSED;
#endif
        printf("[cellHttp]   connect() failed to %s:%u\n", t->hostname, t->port);
        http_closesocket(sock);
        freeaddrinfo(result);
        if (sent) vm_write32((u32)(uintptr_t)sent, (u32)0);
        return refused ? CELL_HTTP_ERROR_CONNECTION_REFUSED : CELL_HTTP_ERROR_CONNECTION_FAILED;
    }

    freeaddrinfo(result);
    printf("[cellHttp]   Connected to %s:%u\n", t->hostname, t->port);

    /* ---- Send the request line and the headers ---- */
    HttpDefaults d;
    http_defaults(t, &d);
    size_t cap = strlen(t->method) + strlen(t->path) + 16;
    for (u32 i = 0; i < d.count; i++) cap += strlen(d.h[i].name) + strlen(d.h[i].value) + 4;
    for (u32 i = 0; i < t->header_count; i++) cap += strlen(t->headers[i].name) + strlen(t->headers[i].value) + 4;
    char* req = (char*)malloc(cap);
    size_t req_len = 0;
    int failed = !req;
    if (req) {
        req_len = (size_t)snprintf(req, cap, "%s %s HTTP/1.1\r\n", t->method, t->path);
        for (u32 i = 0; i < d.count; i++)
            req_len += (size_t)snprintf(req + req_len, cap - req_len, "%s: %s\r\n", d.h[i].name, d.h[i].value);
        for (u32 i = 0; i < t->header_count; i++)
            req_len += (size_t)snprintf(req + req_len, cap - req_len, "%s: %s\r\n", t->headers[i].name,
                                        t->headers[i].value);
        req_len += (size_t)snprintf(req + req_len, cap - req_len, "\r\n");
        failed = http_send_all(sock, req, (u32)req_len) != 0;
        free(req);
    }
    if (failed) {
        printf("[cellHttp]   Failed to send request headers\n");
        http_closesocket(sock);
        if (sent) vm_write32((u32)(uintptr_t)sent, (u32)0);
        return CELL_HTTP_ERROR_SEND_FAILED;
    }
    t->sock = sock;
    t->request_sent = 1;

    /* ---- Send body if provided ---- */
send_body:
    if (body && http_send_all(t->sock, GUEST_PTR(buf, const char*), body) != 0) {
        printf("[cellHttp]   Failed to send request body\n");
        http_close_slot_socket(t);
        if (sent) vm_write32((u32)(uintptr_t)sent, (u32)0);
        return CELL_HTTP_ERROR_SEND_FAILED;
    }
    t->request_body_sent += body;
    printf("[cellHttp]   Request sent (%u body bytes of %u)\n", body, size);

    if (sent)
        vm_write32((u32)(uintptr_t)sent, body);

    return CELL_OK;
}

s32 cellHttpRecvResponse(CellHttpTransId transId, void* buf, u32 size,
                         u32* received)
{
    if (!s_http_initialized)
        return CELL_HTTP_ERROR_NOT_INITIALIZED;

    if (transId >= CELL_HTTP_MAX_TRANSACTIONS || !s_transactions[transId].in_use)
        return CELL_HTTP_ERROR_BAD_TRANS;

    HttpTransSlot* t = &s_transactions[transId];

    if (t->aborted) {
        printf("[cellHttp] RecvResponse(trans=%u) - transaction aborted\n", transId);
        if (received) vm_write32((u32)(uintptr_t)received, (u32)0);
        return CELL_HTTP_ERROR_ABORTED;
    }

    if (!t->request_sent)
        return CELL_HTTP_ERROR_NO_REQUEST_SENT;

    if (t->sock == HTTP_INVALID_SOCKET) {
        printf("[cellHttp] RecvResponse(trans=%u) - no socket (send first)\n",
               transId);
        if (received) vm_write32((u32)(uintptr_t)received, (u32)0);
        return CELL_HTTP_ERROR_CONNECTION_FAILED;
    }

    /* ---- Parse response headers on first call ---- */
    if (!t->headers_parsed) {
        printf("[cellHttp] RecvResponse(trans=%u) - reading response headers\n",
               transId);

        /* Read until we find \r\n\r\n */
        while (t->hdr_buf_len < HTTP_HDR_BUF_SIZE - 1) {
            int n = recv(t->sock, t->hdr_buf + t->hdr_buf_len,
                         (int)(HTTP_HDR_BUF_SIZE - 1 - t->hdr_buf_len), 0);
            if (n <= 0) {
                printf("[cellHttp]   recv() failed during header read (n=%d)\n", n);
                http_close_slot_socket(t);
                if (received) vm_write32((u32)(uintptr_t)received, (u32)0);
                return (n == 0) ? CELL_HTTP_ERROR_RECV_FAILED
                                : CELL_HTTP_ERROR_RECV_FAILED;
            }
            t->hdr_buf_len += (u32)n;

            const char* hdr_end = http_find_header_end(t->hdr_buf,
                                                       t->hdr_buf_len);
            if (hdr_end) {
                if (http_parse_response_headers(t, hdr_end) != 0) {
                    http_close_slot_socket(t);
                    if (received) vm_write32((u32)(uintptr_t)received, (u32)0);
                    return CELL_HTTP_ERROR_RECV_FAILED;
                }
                break;
            }
        }

        if (!t->headers_parsed) {
            printf("[cellHttp]   Header buffer overflow, no \\r\\n\\r\\n found\n");
            http_close_slot_socket(t);
            if (received) vm_write32((u32)(uintptr_t)received, (u32)0);
            return CELL_HTTP_ERROR_RECV_FAILED;
        }
    }

    /* ---- Return body data ---- */
    if (!buf || size == 0) {
        if (received) vm_write32((u32)(uintptr_t)received, (u32)0);
        return CELL_OK;
    }

    /* Check if we've already received all expected body bytes */
    if (t->content_length_known && t->body_received >= t->content_length) {
        if (received) vm_write32((u32)(uintptr_t)received, (u32)0);
        return CELL_OK;
    }

    if (t->eof_reached) {
        if (received) vm_write32((u32)(uintptr_t)received, (u32)0);
        return CELL_OK;
    }

    u32 filled = 0;

    /* First drain any leftover body bytes from the header read */
    if (t->body_overflow && t->body_overflow_len > 0) {
        u32 copy = t->body_overflow_len;
        if (copy > size)
            copy = size;
        memcpy(GUEST_PTR(buf, void*), t->body_overflow, copy);
        filled += copy;
        t->body_received += copy;

        if (copy < t->body_overflow_len) {
            /* Still have overflow remaining */
            u32 remain = t->body_overflow_len - copy;
            memmove(t->body_overflow, t->body_overflow + copy, remain);
            t->body_overflow_len = remain;
        } else {
            free(t->body_overflow);
            t->body_overflow = NULL;
            t->body_overflow_len = 0;
        }
    }

    /* Read more from socket if caller wants more */
    while (filled < size) {
        /* If content-length known, don't read past it */
        u32 want = size - filled;
        if (t->content_length_known) {
            u64 remaining = t->content_length - t->body_received;
            if (remaining == 0)
                break;
            if (want > remaining)
                want = (u32)remaining;
        }

        if (want == 0)
            break;

        /* buf is a guest address (the overflow copy above already translates
         * it); recv() into the raw value wrote to the host address of the same
         * number whenever a body outgrew the header read. */
        vm_note_host_write(GUEST_PTR(buf, char*) + filled, want);   /* kernel write into guest memory */
        int n = recv(t->sock, GUEST_PTR(buf, char*) + filled, (int)want, 0);
        if (n < 0) {
            /* Error - if we already have some data, return it */
            if (filled > 0)
                break;
            printf("[cellHttp]   recv() error during body read\n");
            if (received) vm_write32((u32)(uintptr_t)received, (u32)0);
            return CELL_HTTP_ERROR_RECV_FAILED;
        }
        if (n == 0) {
            /* Connection closed by peer */
            t->eof_reached = 1;
            if (!t->content_length_known) {
                /* For Connection: close responses, EOF is normal end */
                t->content_length = t->body_received;
                t->content_length_known = 1;
            }
            break;
        }

        filled += (u32)n;
        t->body_received += (u32)n;
    }

    if (received)
        vm_write32((u32)(uintptr_t)received, (u32)filled);

    return CELL_OK;
}

/* The response getters under their SDK names (the NIDs are computed from
 * these names); the older cellHttpGetStatusCode / cellHttpGetResponseContentLength
 * below keep their names. Titles call these after cellHttpSendRequest and
 * before the first cellHttpRecvResponse, so they read the response headers
 * first. Without them the three imports took the unresolved-NID path (CELL_OK,
 * the code unset, a NULL header array) and a title gave up on every response. */
static HttpTransSlot* http_resp_slot(CellHttpTransId transId, s32* err)
{
    *err = CELL_OK;
    if (!s_http_initialized) { *err = CELL_HTTP_ERROR_NOT_INITIALIZED; return NULL; }
    if (transId >= CELL_HTTP_MAX_TRANSACTIONS || !s_transactions[transId].in_use) { *err = CELL_HTTP_ERROR_BAD_TRANS; return NULL; }
    HttpTransSlot* t = &s_transactions[transId];
    if (!t->headers_parsed) {
        *err = cellHttpRecvResponse(transId, NULL, 0, NULL);   /* reads and parses the headers only */
        if (*err != CELL_OK) return NULL;
    }
    return t;
}

s32 cellHttpResponseGetStatusCode(CellHttpTransId transId, s32* code)
{
    s32 err;
    HttpTransSlot* t = http_resp_slot(transId, &err);
    if (!t) return err;
    if (!code) return CELL_HTTP_ERROR_NO_BUFFER;
    vm_write32((u32)(uintptr_t)code, (u32)t->status_code);
    return CELL_OK;
}

s32 cellHttpResponseGetContentLength(CellHttpTransId transId, u64* length)
{
    s32 err;
    HttpTransSlot* t = http_resp_slot(transId, &err);
    if (!t) return err;
    if (!length) return CELL_HTTP_ERROR_NO_BUFFER;
    if (!t->content_length_known) return CELL_HTTP_ERROR_NO_CONTENT_LENGTH;
    vm_write64((u32)(uintptr_t)length, (u64)t->content_length);
    return CELL_OK;
}

/* CellHttpHeader is { const char* name; const char* value; } (two guest pointers). With no pool (or one too small)
 * only *required is written; with a pool of *required bytes the array comes first, then the NUL-terminated strings,
 * and *headers / *items point at it. The header bytes are the server's: only copied, never longer than the
 * header buffer. */
s32 cellHttpResponseGetAllHeaders(CellHttpTransId transId, void* headers, u32* items, void* pool, u32 poolSize,
                                  u32* required)
{
    s32 err;
    HttpTransSlot* t = http_resp_slot(transId, &err);
    if (!t) return err;
    const char* end = http_find_header_end(t->hdr_buf, t->hdr_buf_len);
    if (!end) return CELL_HTTP_ERROR_RECV_FAILED;
    const char* p = memchr(t->hdr_buf, '\n', (size_t)(end - t->hdr_buf));   /* skip the status line */
    u32 pool_ea = (u32)(uintptr_t)pool;
    u32 count = 0, strings = 0;
    for (int pass = 0; pass < 2; pass++) {
        u32 at = pool_ea + count * 8u, k = 0;          /* pass 1: strings after the array of `count` entries */
        for (const char* l = p ? p + 1 : end; l < end;) {
            const char* nl = memchr(l, '\n', (size_t)(end - l));
            const char* le = nl ? nl : end;
            const char* lt = (le > l && le[-1] == '\r') ? le - 1 : le;
            const char* colon = memchr(l, ':', (size_t)(lt - l));
            if (colon && colon > l) {
                const char* v = colon + 1;
                while (v < lt && (*v == ' ' || *v == '\t')) v++;
                u32 nlen = (u32)(colon - l), vlen = (u32)(lt - v);
                if (pass == 0) { count++; strings += nlen + 1 + vlen + 1; }
                else {
                    memcpy(vm_base + at, l, nlen); vm_base[at + nlen] = 0;
                    vm_write32(pool_ea + k * 8u, at);
                    at += nlen + 1;
                    memcpy(vm_base + at, v, vlen); vm_base[at + vlen] = 0;
                    vm_write32(pool_ea + k * 8u + 4u, at);
                    at += vlen + 1;
                    k++;
                }
            }
            l = le + 1;
        }
        if (pass == 0) {
            u32 need = count * 8u + strings;
            if (required) vm_write32((u32)(uintptr_t)required, need);
            if (!pool_ea || poolSize < need) {
                if (items) vm_write32((u32)(uintptr_t)items, 0);
                return pool_ea ? CELL_HTTP_ERROR_INSUFFICIENT : CELL_OK;
            }
        }
    }
    if (headers) vm_write32((u32)(uintptr_t)headers, pool_ea);
    if (items) vm_write32((u32)(uintptr_t)items, count);
    return CELL_OK;
}

s32 cellHttpGetResponseContentLength(CellHttpTransId transId, u64* length)
{
    if (!s_http_initialized)
        return CELL_HTTP_ERROR_NOT_INITIALIZED;

    if (transId >= CELL_HTTP_MAX_TRANSACTIONS || !s_transactions[transId].in_use)
        return CELL_HTTP_ERROR_BAD_TRANS;

    if (!length)
        return CELL_HTTP_ERROR_NO_BUFFER;

    vm_write64((u32)(uintptr_t)length, (u64)s_transactions[transId].content_length);
    return CELL_OK;
}

s32 cellHttpGetStatusCode(CellHttpTransId transId, s32* code)
{
    if (!s_http_initialized)
        return CELL_HTTP_ERROR_NOT_INITIALIZED;

    if (transId >= CELL_HTTP_MAX_TRANSACTIONS || !s_transactions[transId].in_use)
        return CELL_HTTP_ERROR_BAD_TRANS;

    if (!code)
        return CELL_HTTP_ERROR_NO_BUFFER;

    vm_write32((u32)(uintptr_t)code, (u32)s_transactions[transId].status_code);
    return CELL_OK;
}

s32 cellHttpSetResolveTimeOut(CellHttpTransId transId, u32 usec)
{
    if (!s_http_initialized)
        return CELL_HTTP_ERROR_NOT_INITIALIZED;

    if (transId >= CELL_HTTP_MAX_TRANSACTIONS || !s_transactions[transId].in_use)
        return CELL_HTTP_ERROR_BAD_TRANS;

    HttpTransSlot* t = &s_transactions[transId];
    HttpClientSlot* c = &s_clients[t->client];
    c->resolve_timeout = usec;
    printf("[cellHttp] SetResolveTimeOut(trans=%u, %u us)\n", transId, usec);
    return CELL_OK;
}

s32 cellHttpSetConnectTimeOut(CellHttpTransId transId, u32 usec)
{
    if (!s_http_initialized)
        return CELL_HTTP_ERROR_NOT_INITIALIZED;

    if (transId >= CELL_HTTP_MAX_TRANSACTIONS || !s_transactions[transId].in_use)
        return CELL_HTTP_ERROR_BAD_TRANS;

    HttpTransSlot* t = &s_transactions[transId];
    HttpClientSlot* c = &s_clients[t->client];
    c->connect_timeout = usec;
    printf("[cellHttp] SetConnectTimeOut(trans=%u, %u us)\n", transId, usec);
    return CELL_OK;
}

s32 cellHttpSetSendTimeOut(CellHttpTransId transId, u32 usec)
{
    if (!s_http_initialized)
        return CELL_HTTP_ERROR_NOT_INITIALIZED;

    if (transId >= CELL_HTTP_MAX_TRANSACTIONS || !s_transactions[transId].in_use)
        return CELL_HTTP_ERROR_BAD_TRANS;

    HttpTransSlot* t = &s_transactions[transId];
    HttpClientSlot* c = &s_clients[t->client];
    c->send_timeout = usec;

    /* Apply immediately if socket is already open */
    if (t->sock != HTTP_INVALID_SOCKET)
        http_apply_timeout(t->sock, 1, usec);

    printf("[cellHttp] SetSendTimeOut(trans=%u, %u us)\n", transId, usec);
    return CELL_OK;
}

s32 cellHttpSetRecvTimeOut(CellHttpTransId transId, u32 usec)
{
    if (!s_http_initialized)
        return CELL_HTTP_ERROR_NOT_INITIALIZED;

    if (transId >= CELL_HTTP_MAX_TRANSACTIONS || !s_transactions[transId].in_use)
        return CELL_HTTP_ERROR_BAD_TRANS;

    HttpTransSlot* t = &s_transactions[transId];
    HttpClientSlot* c = &s_clients[t->client];
    c->recv_timeout = usec;

    /* Apply immediately if socket is already open */
    if (t->sock != HTTP_INVALID_SOCKET)
        http_apply_timeout(t->sock, 0, usec);

    printf("[cellHttp] SetRecvTimeOut(trans=%u, %u us)\n", transId, usec);
    return CELL_OK;
}

/* ---------------------------------------------------------------------------
 * The request's headers. Return values, layouts and what goes out on the wire
 * were measured with Sony's libhttp.sprx running in RPCS3.
 * -----------------------------------------------------------------------*/

static HttpTransSlot* http_req_slot(CellHttpTransId transId, s32* err)
{
    *err = CELL_OK;
    if (!s_http_initialized) { *err = CELL_HTTP_ERROR_NOT_INITIALIZED; return NULL; }
    if (transId >= CELL_HTTP_MAX_TRANSACTIONS || !s_transactions[transId].in_use) { *err = CELL_HTTP_ERROR_BAD_TRANS; return NULL; }
    return &s_transactions[transId];
}

/* Names and values are taken as they are: empty, with a colon or with a line
 * break, as the library takes them. A NULL one is an empty string. */
static s32 http_put_header(CellHttpTransId transId, const void* header, int replace)
{
    s32 err;
    HttpTransSlot* t = http_req_slot(transId, &err);
    if (!t) return err;
    if (!header) return CELL_HTTP_ERROR_NO_BUFFER;
    if (t->request_sent) return CELL_HTTP_ERROR_ALREADY_SENT;
    const u32 ea = (u32)(uintptr_t)header, name_ea = vm_read32(ea), value_ea = vm_read32(ea + 4u);
    const char* name  = name_ea  ? (const char*)vm_base + name_ea  : "";
    const char* value = value_ea ? (const char*)vm_base + value_ea : "";
    const size_t nl = strlen(name) + 1, vl = strlen(value) + 1;
    char* both = (char*)malloc(nl + vl);
    if (!both) return CELL_HTTP_ERROR_NO_MEMORY;
    memcpy(both, name, nl);
    memcpy(both + nl, value, vl);
    HttpHeader* h = replace ? http_find_header(t, both) : NULL;   /* the first of that name */
    if (h) free(h->name);
    else {
        HttpHeader* grown = (HttpHeader*)realloc(t->headers, (t->header_count + 1u) * sizeof *grown);
        if (!grown) { free(both); return CELL_HTTP_ERROR_NO_MEMORY; }
        t->headers = grown;
        h = &grown[t->header_count++];
    }
    h->name = both;
    h->value = both + nl;
    return CELL_OK;
}

s32 cellHttpRequestSetHeader(CellHttpTransId transId, const void* header)
{
    return http_put_header(transId, header, 1);
}

s32 cellHttpRequestAddHeader(CellHttpTransId transId, const void* header)
{
    return http_put_header(transId, header, 0);
}

/* The first header of that name. The library's own cannot be deleted. */
s32 cellHttpRequestDeleteHeader(CellHttpTransId transId, const char* name)
{
    s32 err;
    HttpTransSlot* t = http_req_slot(transId, &err);
    if (!t) return err;
    if (!name) return CELL_HTTP_ERROR_NO_STRING;
    if (t->request_sent) return CELL_HTTP_ERROR_ALREADY_SENT;
    HttpHeader* h = http_find_header(t, GUEST_PTR(name, const char*));
    if (!h) return CELL_HTTP_ERROR_NO_HEADER;
    free(h->name);
    memmove(h, h + 1, (size_t)(t->headers + t->header_count - (h + 1)) * sizeof *h);
    t->header_count--;
    return CELL_OK;
}

/* Both strings to guest memory at `at`, their addresses to `entry`; returns the end. */
static u32 http_store_header(u32 entry, u32 at, const char* name, const char* value)
{
    const u32 nl = (u32)strlen(name) + 1u, vl = (u32)strlen(value) + 1u;
    vm_note_host_write(vm_base + at, nl + vl);
    memcpy(vm_base + at, name, nl);
    memcpy(vm_base + at + nl, value, vl);
    vm_write32(entry, at);
    vm_write32(entry + 4u, at + nl);
    return at + nl + vl;
}

/* With no pool, or nowhere to put the header, only *required is written. */
s32 cellHttpRequestGetHeader(CellHttpTransId transId, void* header, const char* name, void* pool, u32 poolSize,
                             u32* required)
{
    s32 err;
    HttpTransSlot* t = http_req_slot(transId, &err);
    if (!t) return err;
    if (!name) return CELL_HTTP_ERROR_NO_STRING;
    name = GUEST_PTR(name, const char*);
    const HttpHeader* own = http_find_header(t, name);
    const char* n = own ? own->name : NULL;
    const char* v = own ? own->value : NULL;
    HttpDefaults d;
    http_defaults(t, &d);
    for (u32 i = 0; !n && i < d.count; i++)
        if (http_same_name(d.h[i].name, name)) { n = d.h[i].name; v = d.h[i].value; }
    if (!n) return CELL_HTTP_ERROR_NO_HEADER;
    const u32 need = (u32)strlen(n) + (u32)strlen(v) + 2u;
    const u32 header_ea = (u32)(uintptr_t)header, pool_ea = (u32)(uintptr_t)pool;
    if (!pool_ea && !required) return CELL_HTTP_ERROR_NO_POOL;
    if (pool_ea && header_ea) {
        if (poolSize < need) {
            vm_note_host_write(vm_base + pool_ea, poolSize);
            memset(vm_base + pool_ea, 0, poolSize);
            vm_write32(header_ea, 0);
            vm_write32(header_ea + 4u, 0);
            return CELL_HTTP_ERROR_POOL_TOO_SMALL;
        }
        http_store_header(header_ea, pool_ea, n, v);
    }
    if (required) vm_write32((u32)(uintptr_t)required, need);
    return CELL_OK;
}

/* The library's own headers, then the title's: an array of { name, value },
 * then the strings. The library leaves 12 bytes for each of its own headers
 * between the two, and counts them in *required. Without a pool the call says
 * how many there are and how much they need. */
s32 cellHttpRequestGetAllHeaders(CellHttpTransId transId, void* headers, u32* items, void* pool, u32 poolSize,
                                 u32* required)
{
    s32 err;
    HttpTransSlot* t = http_req_slot(transId, &err);
    if (!t) return err;
    if (!required && (!pool || (!headers && !items))) return CELL_HTTP_ERROR_NO_BUFFER;
    const u32 headers_ea = (u32)(uintptr_t)headers, items_ea = (u32)(uintptr_t)items;
    const u32 pool_ea = (u32)(uintptr_t)pool, required_ea = (u32)(uintptr_t)required;
    HttpDefaults d;
    http_defaults(t, &d);
    const u32 count = d.count + t->header_count, array = count * 8u + d.count * 12u;
    u32 used = array;
    if (pool_ea && poolSize && poolSize < array) {
        if (items_ea) vm_write32(items_ea, d.count);
        return CELL_HTTP_ERROR_INSUFFICIENT;
    }
    err = CELL_OK;
    for (u32 i = 0; i < count; i++) {
        const char* n = i < d.count ? d.h[i].name  : t->headers[i - d.count].name;
        const char* v = i < d.count ? d.h[i].value : t->headers[i - d.count].value;
        const u32 len = (u32)strlen(n) + (u32)strlen(v) + 2u;
        if (pool_ea) {
            if (used > poolSize || len > poolSize - used) {
                if (i < d.count) {
                    if (items_ea) vm_write32(items_ea, d.count);
                    return CELL_HTTP_ERROR_POOL_TOO_SMALL;
                }
                err = CELL_HTTP_ERROR_POOL_TOO_SMALL;   /* the outputs then say how far it got */
                break;
            }
            http_store_header(pool_ea + i * 8u, pool_ea + used, n, v);
        }
        used += len;
    }
    if (headers_ea)  vm_write32(headers_ea, pool_ea);
    if (items_ea)    vm_write32(items_ea, count);
    if (required_ea) vm_write32(required_ea, used);
    return err;
}

s32 cellHttpRequestSetContentLength(CellHttpTransId transId, u64 length)
{
    s32 err;
    HttpTransSlot* t = http_req_slot(transId, &err);
    if (!t) return err;
    if (t->request_sent) return CELL_HTTP_ERROR_ALREADY_SENT;
    t->request_content_length     = length;
    t->request_content_length_set = 1;
    return CELL_OK;
}

/* What cellHttpRequestSetContentLength set, not a header of that name. */
s32 cellHttpRequestGetContentLength(CellHttpTransId transId, u64* length)
{
    s32 err;
    HttpTransSlot* t = http_req_slot(transId, &err);
    if (!t) return err;
    if (!length) return CELL_HTTP_ERROR_NO_BUFFER;
    if (!t->request_content_length_set) return CELL_HTTP_ERROR_NO_CONTENT_LENGTH;
    vm_write64((u32)(uintptr_t)length, t->request_content_length);
    return CELL_OK;
}

/* No cookie is kept or sent. The library did not send back a cookie it was
 * given either, with nothing but this call made for it. */
static int s_cookie_initialized;

s32 cellHttpInitCookie(void* pool, u32 poolSize)
{
    if (!pool || !poolSize) return CELL_HTTP_ERROR_NO_BUFFER;
    if (s_cookie_initialized) return CELL_HTTP_ERROR_ALREADY_INITIALIZED;
    s_cookie_initialized = 1;
    return CELL_OK;
}

s32 cellHttpEndCookie(void)
{
    if (!s_cookie_initialized) return CELL_HTTP_ERROR_NOT_INITIALIZED;
    s_cookie_initialized = 0;
    return CELL_OK;
}

s32 cellHttpAbortTransaction(CellHttpTransId transId)
{
    if (!s_http_initialized)
        return CELL_HTTP_ERROR_NOT_INITIALIZED;

    if (transId >= CELL_HTTP_MAX_TRANSACTIONS || !s_transactions[transId].in_use)
        return CELL_HTTP_ERROR_BAD_TRANS;

    HttpTransSlot* t = &s_transactions[transId];
    t->aborted = 1;
    http_close_slot_socket(t);
    printf("[cellHttp] AbortTransaction(trans=%u)\n", transId);
    return CELL_OK;
}
