/*
 * A web server on 127.0.0.1 for the cellHttp tests, on a thread of its own:
 * cellHttpSendRequest returns only once the response's headers are there.
 * It takes one connection after the other, answers by path from `pages`, and
 * keeps everything each connection sent. Include it after cellHttp.c.
 */
#ifdef _WIN32
static void nap(int ms) { Sleep((DWORD)ms); }
#else
#include <arpa/inet.h>
#include <pthread.h>
static void nap(int ms) { usleep((useconds_t)ms * 1000); }
#endif

typedef struct {
    const char* path;
    const char* first;    /* sent at once; "%u" in it is the port */
    const char* second;   /* sent 400 ms later */
    int         close;    /* the server closes the connection */
    int         body;     /* bytes of request body to wait for */
} Page;

#define LISTENER_CONNECTIONS 128
static const Page* listener_pages;
static http_socket_t listener_fd;
static u16 listener_port;
static char* listener_got[LISTENER_CONNECTIONS];   /* what each connection sent */
static volatile int listener_done;                 /* connections that have ended */

static void listener_send(http_socket_t c, const char* s)
{
    static char out[32768];
    const char* p = strstr(s, "%u");
    if (p) { snprintf(out, sizeof out, "%.*s%u%s", (int)(p - s), s, listener_port, p + 2); s = out; }
    http_send_all(c, s, (u32)strlen(s));
}

static void listener_serve(http_socket_t c, char* got, size_t cap)
{
    size_t n = 0;
    int answered = 0;
    for (;;) {
        const int r = (int)recv(c, got + n, (int)(cap - 1 - n), 0);
        if (r <= 0) return;
        n += (size_t)r;
        got[n] = 0;
        const char* end = strstr(got, "\r\n\r\n");
        if (answered || !end) continue;
        const Page* p = listener_pages;
        const char* path = strchr(got, ' ') + 1;
        const size_t len = strcspn(path, " ");
        while (p->path && (strlen(p->path) != len || strncmp(p->path, path, len))) p++;
        if (!p->path) { listener_send(c, "HTTP/1.1 404 No Page\r\nContent-Length: 0\r\n\r\n"); answered = 1; continue; }
        if (n - (size_t)(end + 4 - got) < (size_t)p->body) continue;
        answered = 1;
        if (p->first) listener_send(c, p->first);
        if (p->second) { nap(400); listener_send(c, p->second); }
        if (p->close) return;
    }
}

#ifdef _WIN32
static DWORD WINAPI listener_run(LPVOID unused)
#else
static void* listener_run(void* unused)
#endif
{
    (void)unused;
    while (listener_done < LISTENER_CONNECTIONS) {
        const http_socket_t c = accept(listener_fd, NULL, NULL);
        if (c == HTTP_INVALID_SOCKET) break;
        listener_serve(c, listener_got[listener_done] = (char*)calloc(1, 32768), 32768);
        http_closesocket(c);
        listener_done++;
    }
    return 0;
}

/* Pick an unused loopback port and close it so connections to it immediately
 * receive RST / ECONNREFUSED on every OS (macOS drops SYNs to a bound-but-not-
 * listening TCP socket until connect() times out). Needs cellHttpInit. */
static u16 listener_closed_port(void)
{
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t al = sizeof a;
    http_socket_t s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == HTTP_INVALID_SOCKET) return 0;
    const int ok = !bind(s, (struct sockaddr*)&a, sizeof a) &&
                   !getsockname(s, (struct sockaddr*)&a, &al);
    http_closesocket(s);
    return ok ? ntohs(a.sin_port) : 0;
}

/* Take a port for listener_start. Needs cellHttpInit. */
static int listener_bind(void)
{
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t al = sizeof a;
    listener_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listener_fd == HTTP_INVALID_SOCKET || bind(listener_fd, (struct sockaddr*)&a, sizeof a) ||
        getsockname(listener_fd, (struct sockaddr*)&a, &al)) return 0;
    listener_port = ntohs(a.sin_port);
    return 1;
}

static int listener_start(const Page* pages)
{
    listener_pages = pages;
    if (listen(listener_fd, 8)) return 0;
#ifdef _WIN32
    return CreateThread(NULL, 0, listener_run, NULL, 0, NULL) != NULL;
#else
    pthread_t t;
    return pthread_create(&t, NULL, listener_run, NULL) == 0;
#endif
}

/* What connection `i` sent, once it has ended; "" if it does not end. */
static const char* listener_request(int i)
{
    for (int k = 0; k < 500 && listener_done <= i; k++) nap(10);
    return listener_done > i ? listener_got[i] : "";
}
