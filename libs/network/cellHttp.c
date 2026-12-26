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
static SRWLOCK s_http_lock = SRWLOCK_INIT;
#define HTTP_LOCK()   AcquireSRWLockExclusive(&s_http_lock)
#define HTTP_UNLOCK() ReleaseSRWLockExclusive(&s_http_lock)
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <netdb.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <pthread.h>
typedef int http_socket_t;
#define HTTP_INVALID_SOCKET (-1)
#define http_closesocket close
static pthread_mutex_t s_http_lock = PTHREAD_MUTEX_INITIALIZER;
#define HTTP_LOCK()   pthread_mutex_lock(&s_http_lock)
#define HTTP_UNLOCK() pthread_mutex_unlock(&s_http_lock)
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

/* A header; one allocation holds both strings, freed through `name`. */
typedef struct {
    char* name;
    char* value;
} HttpHeader;

typedef struct {
    HttpHeader* h;
    u32         count;
} HttpHeaderList;

/* Limits of this runtime on what a server may make it store. */
#define HTTP_MAX_RESPONSE_HEADERS 4096
#define HTTP_MAX_FOLDED           (1u << 20)

typedef struct {
    int                  in_use;
    CellHttpClientId     client;
    char                 method[16];
    char                 hostname[256];
    char*                path;
    u32                  port;
    volatile int         aborted;

    /* The request: the headers the title set, in order, and its body */
    HttpHeaderList       headers;
    u64                  request_content_length;
    int                  request_content_length_set;
    int                  request_sent;     /* the request's headers are out */
    u64                  request_body_sent;

    /* The response, once cellHttpSendRequest has read its headers */
    int                  responded;
    s32                  response_error;   /* it could not be read: every later call says so */
    int                  http_major, http_minor, status_code;
    char*                reason;
    HttpHeaderList       response;
    u64                  content_length;
    int                  content_length_known;

    /* Its body */
    int                  chunked;
    int                  chunk_open;       /* a chunk came before: its line break is still to be read */
    u64                  chunk_left;
    u64                  body_received;
    int                  body_done;
    s32                  body_error;

    http_socket_t        sock;
    int                  busy;             /* (s_http_lock) in-flight send/recv calls using this slot */
    int                  close_pending;    /* (s_http_lock) connection closed while busy */
    int                  release_pending;  /* (s_http_lock) slot destroyed while busy: free on last exit */
    char                 in[4096];         /* read ahead of the body */
    u32                  in_at, in_len;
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

static void http_free_list(HttpHeaderList* l)
{
    for (u32 i = 0; i < l->count; i++) free(l->h[i].name);
    free(l->h);
    l->h = NULL;
    l->count = 0;
}

/* Wake any thread currently blocked in recv/send on t->sock (s_http_lock held).
 * POSIX: shutdown() wakes blocked calls while keeping the fd reserved until
 * the last user exits (http_done). Winsock: shutdown() does NOT wake a blocked
 * recv(), so detach t->sock and close it immediately under the lock. */
static void http_wake_locked(HttpTransSlot* t)
{
    if (t->sock == HTTP_INVALID_SOCKET)
        return;
#ifdef _WIN32
    http_socket_t s = t->sock;
    t->sock = HTTP_INVALID_SOCKET;
    http_closesocket(s);
#else
    shutdown(t->sock, SHUT_RDWR);
#endif
}

/* Close the socket and drop cached response headers (s_http_lock held, !busy). */
static void http_close_now_locked(HttpTransSlot* t)
{
    if (t->sock != HTTP_INVALID_SOCKET) {
        http_closesocket(t->sock);
        t->sock = HTTP_INVALID_SOCKET;
    }
    http_free_list(&t->response);
    free(t->reason);
    t->reason = NULL;
    t->responded = 0;
    t->in_at = t->in_len = 0;
}

/* Free every allocation in a slot and mark it reusable (s_http_lock held, !busy). */
static void http_release_now_locked(HttpTransSlot* t)
{
    http_close_now_locked(t);
    http_free_list(&t->headers);
    free(t->path);
    memset(t, 0, sizeof *t);
    t->sock = HTTP_INVALID_SOCKET;
}

/* Close the socket in a transaction slot; defer cleanup if another thread is in I/O. */
static void http_close_slot_socket(HttpTransSlot* t)
{
    HTTP_LOCK();
    if (t->busy) {
        t->close_pending = 1;
        http_wake_locked(t);
    } else {
        http_close_now_locked(t);
    }
    HTTP_UNLOCK();
}

/* Destroy a slot; if another thread is currently in I/O on it, wake the wait
 * and leave freeing and slot reuse until the last active call exits (http_done). */
static void http_release_slot(HttpTransSlot* t)
{
    HTTP_LOCK();
    t->in_use = 0;
    t->aborted = 1;
    if (t->busy) {
        t->release_pending = 1;
        t->close_pending = 1;
        http_wake_locked(t);
    } else {
        http_release_now_locked(t);
    }
    HTTP_UNLOCK();
}

/* Acquire a busy reference on an active transaction slot for blocking I/O. */
static HttpTransSlot* http_begin_io(CellHttpTransId transId, s32* err)
{
    HTTP_LOCK();
    if (!s_http_initialized) {
        HTTP_UNLOCK();
        *err = CELL_HTTP_ERROR_NOT_INITIALIZED;
        return NULL;
    }
    if (transId >= CELL_HTTP_MAX_TRANSACTIONS || !s_transactions[transId].in_use) {
        HTTP_UNLOCK();
        *err = CELL_HTTP_ERROR_BAD_TRANS;
        return NULL;
    }
    HttpTransSlot* t = &s_transactions[transId];
    t->busy++;
    HTTP_UNLOCK();
    *err = CELL_OK;
    return t;
}

/* Release a busy reference acquired by http_begin_io and finish deferred cleanup. */
static void http_done(HttpTransSlot* t)
{
    HTTP_LOCK();
    if (--t->busy == 0) {
        if (t->release_pending) {
            http_release_now_locked(t);
        } else if (t->close_pending) {
            t->close_pending = 0;
            if (t->sock != HTTP_INVALID_SOCKET) {
                http_closesocket(t->sock);
                t->sock = HTTP_INVALID_SOCKET;
            }
        }
    }
    HTTP_UNLOCK();
}

/* Snapshot the socket for an in-flight I/O call, returning INVALID if aborted/closing. */
static http_socket_t http_sock_get(HttpTransSlot* t)
{
    HTTP_LOCK();
    http_socket_t s = (t->aborted || t->close_pending || t->release_pending)
                          ? HTTP_INVALID_SOCKET
                          : t->sock;
    HTTP_UNLOCK();
    return s;
}

static int http_is_interrupted(HttpTransSlot* t)
{
    HTTP_LOCK();
    int interrupted = (t->aborted || t->close_pending || t->release_pending);
    HTTP_UNLOCK();
    return interrupted;
}

static char* http_copy(const char* s, size_t len)
{
    char* c = (char*)malloc(len + 1);
    if (c) { memcpy(c, s, len); c[len] = 0; }
    return c;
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

static HttpHeader* http_find_header(const HttpHeaderList* l, const char* name)
{
    for (u32 i = 0; i < l->count; i++)
        if (http_same_name(l->h[i].name, name)) return &l->h[i];
    return NULL;
}

/* A new entry at the end, or `at` with new strings. Returns 0 without memory. */
static int http_store_strings(HttpHeaderList* l, HttpHeader* at, const char* name, size_t nl, const char* value, size_t vl)
{
    char* both = (char*)malloc(nl + vl + 2);
    if (!both) return 0;
    memcpy(both, name, nl);
    both[nl] = 0;
    memcpy(both + nl + 1, value, vl);
    both[nl + 1 + vl] = 0;
    if (at) free(at->name);
    else {
        HttpHeader* grown = (HttpHeader*)realloc(l->h, (l->count + 1u) * sizeof *grown);
        if (!grown) { free(both); return 0; }
        l->h = grown;
        at = &grown[l->count++];
    }
    at->name = both;
    at->value = both + nl + 1;
    return 1;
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

/* ---------------------------------------------------------------------------
 * Reading the response. What is accepted, and the error for what is not, was
 * measured with Sony's libhttp.sprx running in RPCS3.
 * -----------------------------------------------------------------------*/

/* Up to `len` bytes, from what was read ahead or else from one recv(): the
 * count, 0 at the end of the connection, negative on an error. */
static int http_read_some(HttpTransSlot* t, char* to, u32 len)
{
    if (t->in_at < t->in_len) {
        const u32 have = t->in_len - t->in_at, n = len < have ? len : have;
        memcpy(to, t->in + t->in_at, n);
        t->in_at += n;
        return (int)n;
    }
    http_socket_t s = http_sock_get(t);
    if (s == HTTP_INVALID_SOCKET) return -1;
    return (int)recv(s, to, (int)(len > 0x40000000u ? 0x40000000u : len), 0);
}

/* The library takes a line of 4998 bytes and its line break, and not one of 5010. */
#define HTTP_LINE_MAX 4998
enum { HTTP_LINE_END = 0, HTTP_LINE_OK = 1, HTTP_LINE_ERROR = -1, HTTP_LINE_LONG = -2 };

/* One line without its CRLF or LF. The end of the connection ends a line too;
 * with nothing before it, it is HTTP_LINE_END. */
static int http_read_line(HttpTransSlot* t, char line[HTTP_LINE_MAX + 2])
{
    u32 n = 0;
    for (;;) {
        if (t->in_at == t->in_len) {
            http_socket_t s = http_sock_get(t);
            if (s == HTTP_INVALID_SOCKET) return HTTP_LINE_ERROR;
            const int got = (int)recv(s, t->in, (int)sizeof t->in, 0);
            if (got < 0) return HTTP_LINE_ERROR;
            if (got == 0) { if (!n) return HTTP_LINE_END; break; }
            t->in_at = 0;
            t->in_len = (u32)got;
        }
        const char c = t->in[t->in_at++];
        if (c == '\n') break;
        if (n > HTTP_LINE_MAX) return HTTP_LINE_LONG;   /* room for the CR of a full line */
        line[n++] = c;
    }
    if (n && line[n - 1] == '\r') n--;
    if (n > HTTP_LINE_MAX) return HTTP_LINE_LONG;
    line[n] = 0;
    return HTTP_LINE_OK;
}

static s32 http_line_error(HttpTransSlot* t, int line)
{
    if (http_is_interrupted(t)) return CELL_HTTP_ERROR_NET_EINTR;
    return line == HTTP_LINE_LONG ? CELL_HTTP_ERROR_LINE_TOO_LONG
         : line == HTTP_LINE_END  ? CELL_HTTP_ERROR_NO_RESPONSE : CELL_HTTP_ERROR_RECV_FAILED;
}

/* Header lines up to the empty one, or to the end of the connection. A line
 * that starts with a blank continues the one before, joined by one space; a
 * line without a colon is dropped. */
static s32 http_read_header_lines(HttpTransSlot* t, char line[HTTP_LINE_MAX + 2])
{
    for (;;) {
        const int r = http_read_line(t, line);
        if (r == HTTP_LINE_END || (r == HTTP_LINE_OK && !line[0])) return CELL_OK;
        if (r != HTTP_LINE_OK) return http_line_error(t, r);
        if (t->response.count >= HTTP_MAX_RESPONSE_HEADERS) return CELL_HTTP_ERROR_NO_MEMORY;
        const int more = line[0] == ' ' || line[0] == '\t';
        const char* colon = more ? line : strchr(line, ':');
        if (!colon || (!more && colon == line)) continue;
        const char* v = more ? line : colon + 1;
        while (*v == ' ' || *v == '\t') v++;
        size_t vl = strlen(v);
        while (vl && (v[vl - 1] == ' ' || v[vl - 1] == '\t')) vl--;
        int stored = 1;
        if (!more) stored = http_store_strings(&t->response, NULL, line, (size_t)(colon - line), v, vl);
        else if (t->response.count && vl) {
            HttpHeader* last = &t->response.h[t->response.count - 1];
            const size_t had = strlen(last->value);
            if (had + vl > HTTP_MAX_FOLDED) return CELL_HTTP_ERROR_NO_MEMORY;
            char* joined = (char*)malloc(had + vl + 2);
            stored = joined != NULL;
            if (joined) {
                memcpy(joined, last->value, had);
                joined[had] = ' ';
                memcpy(joined + had + 1, v, vl);
                stored = http_store_strings(&t->response, last, last->name, strlen(last->name), joined, had + 1 + vl);
                free(joined);
            }
        }
        if (!stored) return CELL_HTTP_ERROR_NO_MEMORY;
    }
}

/* The status line and the headers, past any 1xx response. */
static s32 http_read_response(HttpTransSlot* t)
{
    char line[HTTP_LINE_MAX + 2];
    do {
        http_free_list(&t->response);
        free(t->reason);
        t->reason = NULL;
        const int r = http_read_line(t, line);
        if (r != HTTP_LINE_OK) return http_line_error(t, r);
        int at = 0;
        if (sscanf(line, "HTTP/%d.%d %d%n", &t->http_major, &t->http_minor, &t->status_code, &at) < 3)
            return CELL_HTTP_ERROR_NO_RESPONSE;
        while (line[at] == ' ') at++;
        t->reason = http_copy(line + at, strlen(line + at));
        if (!t->reason) return CELL_HTTP_ERROR_NO_MEMORY;
        const s32 err = http_read_header_lines(t, line);
        if (err != CELL_OK) return err;
    } while (t->status_code >= 100 && t->status_code < 200);

    const HttpHeader* length = http_find_header(&t->response, "Content-Length");
    const HttpHeader* coding = http_find_header(&t->response, "Transfer-Encoding");
    t->content_length_known = length != NULL;
    t->content_length = length ? strtoull(length->value, NULL, 10) : 0;
    t->chunked = coding && http_same_name(coding->value, "chunked");   /* it wins over a length */
    t->chunk_left = 0;
    t->chunk_open = 0;
    t->body_received = 0;
    t->body_error = CELL_OK;
    t->body_done = !strcmp(t->method, "HEAD") || t->status_code == 204 || t->status_code == 304;
    t->responded = 1;
    printf("[cellHttp]   Response status: %d, %u headers\n", t->status_code, t->response.count);
    return CELL_OK;
}

/* To the next chunk's data. The last chunk's trailer lines join the headers. */
static s32 http_next_chunk(HttpTransSlot* t)
{
    char line[HTTP_LINE_MAX + 2];
    int r = HTTP_LINE_OK;
    if (t->chunk_open) r = http_read_line(t, line);   /* the line break after the data */
    if (r == HTTP_LINE_OK) r = http_read_line(t, line);
    if (r == HTTP_LINE_END) return CELL_HTTP_ERROR_BODY_CUT;
    if (r != HTTP_LINE_OK) return http_line_error(t, r);
    t->chunk_open = 1;
    t->chunk_left = strtoull(line, NULL, 16);
    if (t->chunk_left) return CELL_OK;
    t->body_done = 1;                                  /* so does a size that is no number */
    return http_read_header_lines(t, line);
}

static HttpTransSlot* http_slot(CellHttpTransId transId, s32* err)
{
    *err = CELL_OK;
    if (!s_http_initialized) { *err = CELL_HTTP_ERROR_NOT_INITIALIZED; return NULL; }
    if (transId >= CELL_HTTP_MAX_TRANSACTIONS || !s_transactions[transId].in_use) { *err = CELL_HTTP_ERROR_BAD_TRANS; return NULL; }
    return &s_transactions[transId];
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

    HTTP_LOCK();
    memset(s_clients, 0, sizeof(s_clients));
    /* Keep any slot an earlier cellHttpEnd left to a worker thread still
     * unwinding out of recv/send; http_done will release it on exit. */
    for (u32 i = 0; i < CELL_HTTP_MAX_TRANSACTIONS; i++) {
        HttpTransSlot* t = &s_transactions[i];
        if (t->busy || t->close_pending || t->release_pending)
            continue;
        memset(t, 0, sizeof(*t));
        t->sock = HTTP_INVALID_SOCKET;
    }
    s_http_initialized = 1;
    HTTP_UNLOCK();
    return CELL_OK;
}

s32 cellHttpEnd(void)
{
    printf("[cellHttp] End()\n");

    if (!s_http_initialized)
        return CELL_HTTP_ERROR_NOT_INITIALIZED;

    int any_busy = 0;
    HTTP_LOCK();
    s_http_initialized = 0;
    for (u32 i = 0; i < CELL_HTTP_MAX_TRANSACTIONS; i++) {
        HttpTransSlot* t = &s_transactions[i];
        if (t->busy) {
            t->in_use = 0;
            t->aborted = 1;
            t->release_pending = 1;
            t->close_pending = 1;
            http_wake_locked(t);
            any_busy = 1;
        } else if (t->in_use || t->close_pending || t->release_pending) {
            http_release_now_locked(t);
        } else {
            memset(t, 0, sizeof(*t));
            t->sock = HTTP_INVALID_SOCKET;
        }
    }
    memset(s_clients, 0, sizeof(s_clients));
    HTTP_UNLOCK();

#ifdef _WIN32
    if (s_wsa_initialized && !any_busy) {
        WSACleanup();
        s_wsa_initialized = 0;
    }
#else
    (void)any_busy;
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
            http_release_slot(&s_transactions[i]);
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
        HttpTransSlot* t = &s_transactions[i];
        HTTP_LOCK();
        const int free_slot = !t->in_use && !t->busy && !t->close_pending && !t->release_pending;
        if (free_slot) {
            memset(t, 0, sizeof(*t));
            t->in_use = 1;
            t->sock   = HTTP_INVALID_SOCKET;
        }
        HTTP_UNLOCK();
        if (free_slot) {
            t->client = clientId;

            strncpy(t->method, method, sizeof(t->method) - 1);
            t->method[sizeof(t->method) - 1] = '\0';

            /* Store hostname, path, port separately for socket connect */
            strncpy(t->hostname,
                    uri_hostname ? uri_hostname : "unknown",
                    sizeof(t->hostname) - 1);
            t->hostname[sizeof(t->hostname) - 1] = '\0';

            if (!uri_path) uri_path = "/";
            t->path = http_copy(uri_path, strlen(uri_path));
            if (!t->path) {
                HTTP_LOCK();
                t->in_use = 0;
                HTTP_UNLOCK();
                return CELL_HTTP_ERROR_NO_MEMORY;
            }

            t->port = uri_port ? uri_port : 80;

            vm_write32((u32)(uintptr_t)transId, (u32)i);
            printf("[cellHttp] CreateTransaction(client=%u, %s %s://%s:%u%s) -> trans=%u\n",
                   clientId, method, uri_scheme ? uri_scheme : "http", t->hostname, t->port, t->path, i);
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

    http_release_slot(&s_transactions[transId]);
    printf("[cellHttp] DestroyTransaction(trans=%u)\n", transId);
    return CELL_OK;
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
        if (!all[i][1] || http_find_header(&t->headers, all[i][0])) continue;
        d->h[d->count].name = all[i][0];
        d->h[d->count++].value = all[i][1];
    }
}

/* Resolve the host and connect (called under http_begin_io). */
static s32 http_connect(HttpTransSlot* t)
{
    /* Close any prior connection (e.g. redirect) owned by this busy call. */
    HTTP_LOCK();
    if (t->aborted || t->close_pending || t->release_pending) {
        HTTP_UNLOCK();
        return CELL_HTTP_ERROR_NET_EINTR;
    }
    http_close_now_locked(t);
    const u32 send_to = s_clients[t->client].send_timeout;
    const u32 recv_to = s_clients[t->client].recv_timeout;
    HTTP_UNLOCK();

    char port_str[12];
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
        return CELL_HTTP_ERROR_CONNECTION_FAILED;
    }

    /* Every address the name has: "localhost" is often ::1 first. */
    s32 err = CELL_HTTP_ERROR_CONNECTION_FAILED;
    for (const struct addrinfo* a = result; a; a = a->ai_next) {
        http_socket_t sock = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (sock == HTTP_INVALID_SOCKET) continue;
        /* Apply timeouts from the owning client */
        http_apply_timeout(sock, 1, send_to);
        http_apply_timeout(sock, 0, recv_to);
        if (connect(sock, a->ai_addr, (int)a->ai_addrlen) == 0) {
            HTTP_LOCK();
            if (t->aborted || t->close_pending || t->release_pending) {
                HTTP_UNLOCK();
                http_closesocket(sock);
                err = CELL_HTTP_ERROR_NET_EINTR;
            } else {
                t->sock = sock;
                HTTP_UNLOCK();
                err = CELL_OK;
            }
            break;
        }
#ifdef _WIN32
        const int refused = WSAGetLastError() == WSAECONNREFUSED;
#else
        const int refused = errno == ECONNREFUSED;
#endif
        err = refused ? CELL_HTTP_ERROR_CONNECTION_REFUSED : CELL_HTTP_ERROR_CONNECTION_FAILED;
        http_closesocket(sock);
    }
    freeaddrinfo(result);
    printf("[cellHttp]   %s %s:%u\n", err == CELL_OK ? "Connected to" : "connect() failed to", t->hostname, t->port);
    return err;
}

/* The request line and the headers. Returns 0 on success. */
static int http_send_head(HttpTransSlot* t)
{
    HttpDefaults d;
    http_defaults(t, &d);
    size_t cap = strlen(t->method) + strlen(t->path) + 16;
    for (u32 i = 0; i < d.count; i++) cap += strlen(d.h[i].name) + strlen(d.h[i].value) + 4;
    for (u32 i = 0; i < t->headers.count; i++) cap += strlen(t->headers.h[i].name) + strlen(t->headers.h[i].value) + 4;
    char* req = (char*)malloc(cap);
    if (!req) return -1;
    size_t len = (size_t)snprintf(req, cap, "%s %s HTTP/1.1\r\n", t->method, t->path);
    for (u32 i = 0; i < d.count; i++)
        len += (size_t)snprintf(req + len, cap - len, "%s: %s\r\n", d.h[i].name, d.h[i].value);
    for (u32 i = 0; i < t->headers.count; i++)
        len += (size_t)snprintf(req + len, cap - len, "%s: %s\r\n", t->headers.h[i].name, t->headers.h[i].value);
    len += (size_t)snprintf(req + len, cap - len, "\r\n");
    http_socket_t s = http_sock_get(t);
    const int failed = (s == HTTP_INVALID_SOCKET) ? -1 : http_send_all(s, req, (u32)len);
    free(req);
    return failed;
}

/* Point the transaction at a Location. One with a scheme names the host (port
 * 80 without one); one that starts with a slash is the path, "//host/x" too;
 * any other goes after the last slash of the current path. */
static s32 http_go_to(HttpTransSlot* t, const char* location)
{
    char* path;
    const char* host = strstr(location, "://");
    const size_t plain = strcspn(location, "/?#");
    if (host && host + 1 == location + plain) {
        if (plain == 6 && (location[4] == 's' || location[4] == 'S')) return CELL_HTTP_ERROR_NO_HTTPS;
        host += 3;
        const char* end = host + strcspn(host, "/?#");
        for (const char* p = host; p < end; p++) if (*p == '@') host = p + 1;
        const char* colon = memchr(host, ':', (size_t)(end - host));
        const size_t hl = (size_t)((colon ? colon : end) - host);
        if (!hl || hl >= sizeof t->hostname) return CELL_HTTP_ERROR_INVALID_URI;
        path = (char*)malloc(strlen(end) + 2);
        if (!path) return CELL_HTTP_ERROR_NO_MEMORY;
        sprintf(path, "%s%s", *end == '/' ? "" : "/", end);
        memcpy(t->hostname, host, hl);
        t->hostname[hl] = 0;
        t->port = colon ? (u32)strtoul(colon + 1, NULL, 10) : 80;
    } else if (location[0] == '/') {
        path = http_copy(location, strlen(location));
        if (!path) return CELL_HTTP_ERROR_NO_MEMORY;
    } else {
        size_t dir = strcspn(t->path, "?#");
        while (dir && t->path[dir - 1] != '/') dir--;
        path = (char*)malloc(dir + strlen(location) + 2);
        if (!path) return CELL_HTTP_ERROR_NO_MEMORY;
        memcpy(path, t->path, dir);
        if (!dir) path[dir++] = '/';
        /* "../" and "./" at the front */
        for (;;) {
            if (!strncmp(location, "./", 2)) location += 2;
            else if (!strncmp(location, "../", 3)) {
                location += 3;
                if (dir > 1) do dir--; while (dir > 1 && path[dir - 1] != '/');
            } else break;
        }
        strcpy(path + dir, location);
    }
    free(t->path);
    t->path = path;
    return CELL_OK;
}

/* The library follows this many redirects. */
#define HTTP_MAX_REDIRECTS 6

/* Whether this response sends the request elsewhere: a GET or HEAD goes along
 * with all of these, another method becomes a GET with 301 to 303, is repeated
 * with 307, and is not followed with 300 and 308. */
static int http_is_redirect(const HttpTransSlot* t)
{
    const int read_only = !strcmp(t->method, "GET") || !strcmp(t->method, "HEAD");
    switch (t->status_code) {
    case 301: case 302: case 303: case 305: case 307: return 1;
    case 300: case 308: return read_only;
    default: return 0;
    }
}

/* What is left of the request, then the response's headers, following redirects.
 * Where it fails before a response, the title can try again. */
static s32 http_send(HttpTransSlot* t, const char* buf, u32 body)
{
    s32 err;
    for (int redirects = 0;; redirects++) {
        if (!t->request_sent) {
            err = http_connect(t);
            if (err == CELL_OK && http_send_head(t) != 0) err = CELL_HTTP_ERROR_SEND_FAILED;
            if (err != CELL_OK) break;
            t->request_sent = 1;
        }
        if (body) {
            http_socket_t s = http_sock_get(t);
            if (s == HTTP_INVALID_SOCKET || http_send_all(s, buf, body) != 0) {
                err = CELL_HTTP_ERROR_SEND_FAILED;
                break;
            }
        }
        t->request_body_sent += body;
        if (t->request_content_length_set && t->request_body_sent < t->request_content_length)
            return CELL_OK;

        err = http_read_response(t);
        if (err != CELL_OK) {
            const int interrupted = http_is_interrupted(t);
            HTTP_LOCK();
            http_close_now_locked(t);
            HTTP_UNLOCK();
            if (interrupted) {
                t->response_error = CELL_HTTP_ERROR_ABORTED;
                return CELL_HTTP_ERROR_NET_EINTR;
            }
            t->response_error = err;
            return err;
        }
        if (!http_is_redirect(t)) return CELL_OK;
        if (redirects == HTTP_MAX_REDIRECTS) return CELL_HTTP_ERROR_TOO_MANY_REDIRECTS;   /* this response can be read */
        if (t->status_code == 305) { err = CELL_HTTP_ERROR_USE_PROXY; break; }
        const HttpHeader* location = http_find_header(&t->response, "Location");
        if (!location) { err = CELL_HTTP_ERROR_NO_HEADER; break; }
        /* A body that came in parts cannot be repeated: the 307 is the response. */
        if (t->status_code == 307 && t->request_body_sent != body) return CELL_HTTP_ERROR_ALREADY_SENT;
        err = http_go_to(t, location->value);
        if (err != CELL_OK) break;
        printf("[cellHttp]   Redirected to %s:%u%s\n", t->hostname, t->port, t->path);
        if (t->status_code >= 301 && t->status_code <= 303 && strcmp(t->method, "HEAD")) {
            strcpy(t->method, "GET");
            t->request_content_length_set = 0;
            body = 0;
        }
        t->request_sent = 0;
        t->request_body_sent = 0;
    }
    const int interrupted = http_is_interrupted(t);
    HTTP_LOCK();
    http_close_now_locked(t);
    HTTP_UNLOCK();
    t->request_sent = 0;
    t->request_body_sent = 0;
    return interrupted ? CELL_HTTP_ERROR_NET_EINTR : err;
}

/* With the last of the request's body this also waits for the status line and
 * the headers of the response, so it is the call that reports a bad one. */
s32 cellHttpSendRequest(CellHttpTransId transId, const void* buf, u32 size,
                        u32* sent)
{
    s32 err;
    HttpTransSlot* t = http_begin_io(transId, &err);
    if (!t) return err;

    if (t->response_error != CELL_OK) {   /* the request is not sent again */
        if (sent) vm_write32((u32)(uintptr_t)sent, 0);
        err = t->response_error;
        http_done(t);
        return err;
    }

    /* The body is what cellHttpRequestSetContentLength announced, in as many
     * calls as the title likes. Without that length nothing of buf is sent,
     * and a Content-Length header of the title's own does not count. */
    const u64 body_left = t->request_content_length_set ? t->request_content_length - t->request_body_sent : 0;
    const u32 body = !buf ? 0 : size < body_left ? size : (u32)body_left;
    if (t->request_sent && !body_left) {
        http_done(t);
        return CELL_HTTP_ERROR_ALREADY_SENT;
    }

    if (http_is_interrupted(t)) {
        printf("[cellHttp] SendRequest(trans=%u) - transaction aborted\n", transId);
        http_done(t);
        return CELL_HTTP_ERROR_ABORTED;
    }

    printf("[cellHttp] SendRequest(trans=%u, %s %s:%u%s, bodySize=%u)\n",
           transId, t->method, t->hostname, t->port, t->path, size);
    err = http_send(t, GUEST_PTR(buf, const char*), body);
    if (err != CELL_OK) printf("[cellHttp]   SendRequest: 0x%08X\n", (u32)err);
    if (sent && err != CELL_HTTP_ERROR_ALREADY_SENT)
        vm_write32((u32)(uintptr_t)sent, t->request_sent ? body : 0);
    http_done(t);
    return err;
}

/* CELL_OK once the response's headers are there. Matches Sony's libhttp.sprx:
 * abort before SendRequest still yields NO_REQUEST_SENT; abort after yields ABORTED. */
static s32 http_response_ready(const HttpTransSlot* t)
{
    if (t->response_error != CELL_OK) return t->response_error;
    if (!t->request_sent && !t->responded) return CELL_HTTP_ERROR_NO_REQUEST_SENT;
    if (t->aborted) return CELL_HTTP_ERROR_ABORTED;
    if (t->responded) return CELL_OK;
    return CELL_HTTP_ERROR_NO_REQUEST_SENT;
}

/* A plain body comes as it arrives, so a call can return less than `size`; a
 * chunked one fills the buffer unless the body ends. */
s32 cellHttpRecvResponse(CellHttpTransId transId, void* buf, u32 size,
                         u32* received)
{
    s32 err;
    HttpTransSlot* t = http_begin_io(transId, &err);
    if (!t) return err;
    err = http_response_ready(t);
    if (err != CELL_OK) {
        http_done(t);
        return err;
    }

    u32 filled = 0;
    if (!buf || !size) err = CELL_HTTP_ERROR_NO_BUFFER;
    else err = t->body_error;
    while (err == CELL_OK && filled < size && !t->body_done) {
        if (t->chunked && !t->chunk_left) {
            err = http_next_chunk(t);
            continue;
        }
        u32 want = size - filled;
        const u64 left = t->chunked ? t->chunk_left
                       : t->content_length_known ? t->content_length - t->body_received : want;
        if (want > left) want = (u32)left;
        if (!want) { t->body_done = 1; break; }
        char* to = GUEST_PTR(buf, char*) + filled;
        vm_note_host_write(to, want);   /* kernel write into guest memory */
        const int n = http_read_some(t, to, want);
        if (n <= 0 && http_is_interrupted(t)) {
            err = CELL_HTTP_ERROR_NET_EINTR;
        } else if (n < 0) {
            err = CELL_HTTP_ERROR_RECV_FAILED;
        } else if (n == 0) {              /* the server closed: only a chunked body shows that it is cut */
            if (t->chunked) err = CELL_HTTP_ERROR_BODY_CUT;
            else t->body_done = 1;
        } else {
            filled += (u32)n;
            t->body_received += (u32)n;
            if (t->chunked) t->chunk_left -= (u32)n;
            else break;
        }
    }
    if (err == CELL_HTTP_ERROR_BODY_CUT) t->body_error = err;
    if (received) vm_write32((u32)(uintptr_t)received, filled);
    http_done(t);
    return err;
}

/* ---------------------------------------------------------------------------
 * Headers into guest memory: a request's and a response's go the same way.
 * -----------------------------------------------------------------------*/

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

/* A pool too small for the strings, and the struct of `size` that would point into it, are cleared. */
static s32 http_pool_too_small(u32 out_ea, u32 size, u32 pool_ea, u32 poolSize)
{
    vm_note_host_write(vm_base + pool_ea, poolSize);
    memset(vm_base + pool_ea, 0, poolSize);
    vm_note_host_write(vm_base + out_ea, size);
    memset(vm_base + out_ea, 0, size);
    return CELL_HTTP_ERROR_POOL_TOO_SMALL;
}

/* With no pool, or nowhere to put the header, only *required is written. */
static s32 http_give_header(const HttpHeaderList* own, const HttpDefaults* d, const char* name, void* header,
                            void* pool, u32 poolSize, u32* required)
{
    const HttpHeader* h = http_find_header(own, name);
    const char* n = h ? h->name : NULL;
    const char* v = h ? h->value : NULL;
    for (u32 i = 0; !n && d && i < d->count; i++)
        if (http_same_name(d->h[i].name, name)) { n = d->h[i].name; v = d->h[i].value; }
    if (!n) return CELL_HTTP_ERROR_NO_HEADER;
    const u32 need = (u32)strlen(n) + (u32)strlen(v) + 2u;
    const u32 header_ea = (u32)(uintptr_t)header, pool_ea = (u32)(uintptr_t)pool;
    if (!pool_ea && !required) return CELL_HTTP_ERROR_NO_POOL;
    if (pool_ea && header_ea) {
        if (poolSize < need) return http_pool_too_small(header_ea, 8, pool_ea, poolSize);
        http_store_header(header_ea, pool_ea, n, v);
    }
    if (required) vm_write32((u32)(uintptr_t)required, need);
    return CELL_OK;
}

/* An array of { name, value }, then the strings. A request's list (`d`) starts
 * with the library's own headers; the library leaves 12 bytes for each of them
 * between the two, and counts them in *required. Without a pool the call says
 * how many headers there are and how much they need. */
static s32 http_give_headers(const HttpHeaderList* own, const HttpDefaults* d, void* headers, u32* items,
                             void* pool, u32 poolSize, u32* required)
{
    const u32 headers_ea = (u32)(uintptr_t)headers, items_ea = (u32)(uintptr_t)items;
    const u32 pool_ea = (u32)(uintptr_t)pool, required_ea = (u32)(uintptr_t)required;
    const u32 defaults = d ? d->count : 0;
    const u32 count = defaults + own->count, array = count * 8u + defaults * 12u;
    u32 used = array;
    if (pool_ea && poolSize && poolSize < array) {
        if (d && items_ea) vm_write32(items_ea, defaults);
        return CELL_HTTP_ERROR_INSUFFICIENT;
    }
    s32 err = CELL_OK;
    for (u32 i = 0; i < count; i++) {
        const char* n = i < defaults ? d->h[i].name  : own->h[i - defaults].name;
        const char* v = i < defaults ? d->h[i].value : own->h[i - defaults].value;
        const u32 len = (u32)strlen(n) + (u32)strlen(v) + 2u;
        if (pool_ea) {
            if (used > poolSize || len > poolSize - used) {
                if (i < defaults) {
                    if (items_ea) vm_write32(items_ea, defaults);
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

/* ---------------------------------------------------------------------------
 * The response. cellHttpSendRequest has read its headers already. Which wrong
 * argument is reported first is the library's order.
 * -----------------------------------------------------------------------*/

s32 cellHttpResponseGetStatusCode(CellHttpTransId transId, s32* code)
{
    s32 err;
    HttpTransSlot* t = http_slot(transId, &err);
    if (!t) return err;
    if (!code) return CELL_HTTP_ERROR_NO_BUFFER;
    err = http_response_ready(t);
    if (err != CELL_OK) return err;
    vm_write32((u32)(uintptr_t)code, (u32)t->status_code);
    return CELL_OK;
}

s32 cellHttpResponseGetContentLength(CellHttpTransId transId, u64* length)
{
    s32 err;
    HttpTransSlot* t = http_slot(transId, &err);
    if (!t) return err;
    if (!length) return CELL_HTTP_ERROR_NO_BUFFER;
    err = http_response_ready(t);
    if (err != CELL_OK) return err;
    if (!t->content_length_known) return CELL_HTTP_ERROR_NO_CONTENT_LENGTH;
    vm_write64((u32)(uintptr_t)length, (u64)t->content_length);
    return CELL_OK;
}

/* CellHttpStatusLine is { const char* protocol; u32 major, minor; const char*
 * reason; s32 code; u32 0 } to the guest; the pool gets the two strings. */
s32 cellHttpResponseGetStatusLine(CellHttpTransId transId, void* line, void* pool, u32 poolSize, u32* required)
{
    s32 err;
    HttpTransSlot* t = http_slot(transId, &err);
    if (!t) return err;
    err = http_response_ready(t);
    if (err != CELL_OK) return err;
    static const char protocol[] = "HTTP";
    const u32 rl = (u32)strlen(t->reason) + 1u, need = (u32)sizeof protocol + rl;
    const u32 line_ea = (u32)(uintptr_t)line, pool_ea = (u32)(uintptr_t)pool;
    if (!pool_ea && !required) return CELL_HTTP_ERROR_NO_POOL;
    if (pool_ea && line_ea) {
        if (poolSize < need) return http_pool_too_small(line_ea, 24, pool_ea, poolSize);
        vm_note_host_write(vm_base + pool_ea, need);
        memcpy(vm_base + pool_ea, protocol, sizeof protocol);
        memcpy(vm_base + pool_ea + sizeof protocol, t->reason, rl);
        vm_write32(line_ea, pool_ea);
        vm_write32(line_ea + 4u, (u32)t->http_major);
        vm_write32(line_ea + 8u, (u32)t->http_minor);
        vm_write32(line_ea + 12u, pool_ea + (u32)sizeof protocol);
        vm_write32(line_ea + 16u, (u32)t->status_code);
        vm_write32(line_ea + 20u, 0);
    }
    if (required) vm_write32((u32)(uintptr_t)required, need);
    return CELL_OK;
}

s32 cellHttpResponseGetHeader(CellHttpTransId transId, void* header, const char* name, void* pool, u32 poolSize,
                              u32* required)
{
    s32 err;
    HttpTransSlot* t = http_slot(transId, &err);
    if (!t) return err;
    if (!name) return CELL_HTTP_ERROR_NO_STRING;
    err = http_response_ready(t);
    if (err != CELL_OK) return err;
    return http_give_header(&t->response, NULL, GUEST_PTR(name, const char*), header, pool, poolSize, required);
}

s32 cellHttpResponseGetAllHeaders(CellHttpTransId transId, void* headers, u32* items, void* pool, u32 poolSize,
                                  u32* required)
{
    s32 err;
    HttpTransSlot* t = http_slot(transId, &err);
    if (!t) return err;
    if (!required && (!pool || (!headers && !items))) return CELL_HTTP_ERROR_NO_BUFFER;
    err = http_response_ready(t);
    if (err != CELL_OK) return err;
    return http_give_headers(&t->response, NULL, headers, items, pool, poolSize, required);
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
    HTTP_LOCK();
    if (t->sock != HTTP_INVALID_SOCKET)
        http_apply_timeout(t->sock, 1, usec);
    HTTP_UNLOCK();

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
    HTTP_LOCK();
    if (t->sock != HTTP_INVALID_SOCKET)
        http_apply_timeout(t->sock, 0, usec);
    HTTP_UNLOCK();

    printf("[cellHttp] SetRecvTimeOut(trans=%u, %u us)\n", transId, usec);
    return CELL_OK;
}

/* ---------------------------------------------------------------------------
 * The request's headers. Return values, layouts and what goes out on the wire
 * were measured with Sony's libhttp.sprx running in RPCS3.
 * -----------------------------------------------------------------------*/

/* Names and values are taken as they are: empty, with a colon or with a line
 * break, as the library takes them. A NULL one is an empty string. */
static s32 http_put_header(CellHttpTransId transId, const void* header, int replace)
{
    s32 err;
    HttpTransSlot* t = http_slot(transId, &err);
    if (!t) return err;
    if (!header) return CELL_HTTP_ERROR_NO_BUFFER;
    if (t->request_sent) return CELL_HTTP_ERROR_ALREADY_SENT;
    const u32 ea = (u32)(uintptr_t)header, name_ea = vm_read32(ea), value_ea = vm_read32(ea + 4u);
    const char* name  = name_ea  ? (const char*)vm_base + name_ea  : "";
    const char* value = value_ea ? (const char*)vm_base + value_ea : "";
    HttpHeader* h = replace ? http_find_header(&t->headers, name) : NULL;   /* the first of that name */
    return http_store_strings(&t->headers, h, name, strlen(name), value, strlen(value)) ? CELL_OK : CELL_HTTP_ERROR_NO_MEMORY;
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
    HttpTransSlot* t = http_slot(transId, &err);
    if (!t) return err;
    if (!name) return CELL_HTTP_ERROR_NO_STRING;
    if (t->request_sent) return CELL_HTTP_ERROR_ALREADY_SENT;
    HttpHeader* h = http_find_header(&t->headers, GUEST_PTR(name, const char*));
    if (!h) return CELL_HTTP_ERROR_NO_HEADER;
    free(h->name);
    memmove(h, h + 1, (size_t)(t->headers.h + t->headers.count - (h + 1)) * sizeof *h);
    t->headers.count--;
    return CELL_OK;
}

s32 cellHttpRequestGetHeader(CellHttpTransId transId, void* header, const char* name, void* pool, u32 poolSize,
                             u32* required)
{
    s32 err;
    HttpTransSlot* t = http_slot(transId, &err);
    if (!t) return err;
    if (!name) return CELL_HTTP_ERROR_NO_STRING;
    HttpDefaults d;
    http_defaults(t, &d);
    return http_give_header(&t->headers, &d, GUEST_PTR(name, const char*), header, pool, poolSize, required);
}

s32 cellHttpRequestGetAllHeaders(CellHttpTransId transId, void* headers, u32* items, void* pool, u32 poolSize,
                                 u32* required)
{
    s32 err;
    HttpTransSlot* t = http_slot(transId, &err);
    if (!t) return err;
    if (!required && (!pool || (!headers && !items))) return CELL_HTTP_ERROR_NO_BUFFER;
    HttpDefaults d;
    http_defaults(t, &d);
    return http_give_headers(&t->headers, &d, headers, items, pool, poolSize, required);
}

s32 cellHttpRequestSetContentLength(CellHttpTransId transId, u64 length)
{
    s32 err;
    HttpTransSlot* t = http_slot(transId, &err);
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
    HttpTransSlot* t = http_slot(transId, &err);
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

s32 cellHttpTransactionAbortConnection(CellHttpTransId transId)
{
    HTTP_LOCK();
    if (!s_http_initialized) {
        HTTP_UNLOCK();
        return CELL_HTTP_ERROR_NOT_INITIALIZED;
    }

    if (transId >= CELL_HTTP_MAX_TRANSACTIONS || !s_transactions[transId].in_use) {
        HTTP_UNLOCK();
        return CELL_HTTP_ERROR_BAD_TRANS;
    }

    HttpTransSlot* t = &s_transactions[transId];
    t->aborted = 1;
    if (t->busy) {
        t->close_pending = 1;
        http_wake_locked(t);
    } else if (t->sock != HTTP_INVALID_SOCKET) {
        http_closesocket(t->sock);
        t->sock = HTTP_INVALID_SOCKET;
    }
    HTTP_UNLOCK();
    printf("[cellHttp] TransactionAbortConnection(trans=%u)\n", transId);
    return CELL_OK;
}

s32 cellHttpAbortTransaction(CellHttpTransId transId)
{
    return cellHttpTransactionAbortConnection(transId);
}

s32 cellHttpClientCloseAllConnections(CellHttpClientId clientId)
{
    HTTP_LOCK();
    if (!s_http_initialized) {
        HTTP_UNLOCK();
        return CELL_HTTP_ERROR_NOT_INITIALIZED;
    }
    if (clientId >= CELL_HTTP_MAX_CLIENTS || !s_clients[clientId].in_use) {
        HTTP_UNLOCK();
        return CELL_HTTP_ERROR_BAD_CLIENT;
    }
    for (u32 i = 0; i < CELL_HTTP_MAX_TRANSACTIONS; i++) {
        HttpTransSlot* t = &s_transactions[i];
        if (!t->in_use || t->client != clientId)
            continue;
        if (t->busy) {
            t->close_pending = 1;
            http_wake_locked(t);
        } else if (t->sock != HTTP_INVALID_SOCKET) {
            http_closesocket(t->sock);
            t->sock = HTTP_INVALID_SOCKET;
        }
    }
    HTTP_UNLOCK();
    printf("[cellHttp] ClientCloseAllConnections(client=%u)\n", clientId);
    return CELL_OK;
}
