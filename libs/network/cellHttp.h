/*
 * ps3recomp - cellHttp HLE
 *
 * HTTP client: create connections, send requests, receive responses.
 */

#ifndef PS3RECOMP_CELL_HTTP_H
#define PS3RECOMP_CELL_HTTP_H

#include "ps3emu/ps3types.h"
#include "ps3emu/error_codes.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------------------
 * Error codes, base 0x80710000. The first group was measured with Sony's
 * libhttp.sprx running in RPCS3.
 * -----------------------------------------------------------------------*/
#define CELL_HTTP_ERROR_ALREADY_INITIALIZED     (CELL_ERROR_BASE_HTTP | 0x01)
#define CELL_HTTP_ERROR_NOT_INITIALIZED         (CELL_ERROR_BASE_HTTP | 0x02)
#define CELL_HTTP_ERROR_NO_BUFFER               (CELL_ERROR_BASE_HTTP | 0x04) /* a NULL where the call needs a buffer */
#define CELL_HTTP_ERROR_NO_STRING               (CELL_ERROR_BASE_HTTP | 0x05) /* a NULL header name */
#define CELL_HTTP_ERROR_INSUFFICIENT            (CELL_ERROR_BASE_HTTP | 0x06) /* the pool does not hold the header array */
#define CELL_HTTP_ERROR_INVALID_URI             (CELL_ERROR_BASE_HTTP | 0x07)
#define CELL_HTTP_ERROR_BAD_METHOD              (CELL_ERROR_BASE_HTTP | 0x09)
#define CELL_HTTP_ERROR_BAD_CLIENT              (CELL_ERROR_BASE_HTTP | 0x10)
#define CELL_HTTP_ERROR_BAD_TRANS               (CELL_ERROR_BASE_HTTP | 0x11)
#define CELL_HTTP_ERROR_NO_REQUEST_SENT         (CELL_ERROR_BASE_HTTP | 0x13)
#define CELL_HTTP_ERROR_ALREADY_SENT            (CELL_ERROR_BASE_HTTP | 0x15)
#define CELL_HTTP_ERROR_NO_HEADER               (CELL_ERROR_BASE_HTTP | 0x16)
#define CELL_HTTP_ERROR_NO_CONTENT_LENGTH       (CELL_ERROR_BASE_HTTP | 0x17)
#define CELL_HTTP_ERROR_TOO_MANY_REDIRECTS      (CELL_ERROR_BASE_HTTP | 0x18)
#define CELL_HTTP_ERROR_ABORTED                 (CELL_ERROR_BASE_HTTP | 0x24) /* after abort (libhttp.sprx) */
#define CELL_HTTP_ERROR_NO_HTTPS                (CELL_ERROR_BASE_HTTP | 0x26) /* redirected to https, not set up */
#define CELL_HTTP_ERROR_LINE_TOO_LONG           (CELL_ERROR_BASE_HTTP | 0x45) /* a line of the response's headers */
#define CELL_HTTP_ERROR_USE_PROXY               (CELL_ERROR_BASE_HTTP | 0x54) /* a 305 */
#define CELL_HTTP_ERROR_BODY_CUT                (CELL_ERROR_BASE_HTTP | 0x5A) /* closed within a chunked body */
#define CELL_HTTP_ERROR_CONNECTION_REFUSED      (CELL_ERROR_BASE_HTTP | 0x53D)
#define CELL_HTTP_ERROR_NET_EINTR               (CELL_ERROR_BASE_HTTP | 0x704) /* blocked send/recv woken by abort/destroy */
#define CELL_HTTP_ERROR_POOL_TOO_SMALL          (CELL_ERROR_BASE_HTTP | 0x1001) /* the strings do not fit */
#define CELL_HTTP_ERROR_NO_POOL                 (CELL_ERROR_BASE_HTTP | 0x1002) /* neither a pool nor `required` */
#define CELL_HTTP_ERROR_NO_RESPONSE             (CELL_ERROR_BASE_HTTP | 0x1008) /* closed, or no status line */
/* Not measured: this runtime's own values, some of which the library uses for
 * something else. */
#define CELL_HTTP_ERROR_NO_MEMORY               (CELL_ERROR_BASE_HTTP | 0x03)
#define CELL_HTTP_ERROR_CONNECTION_FAILED       (CELL_ERROR_BASE_HTTP | 0x07)
#define CELL_HTTP_ERROR_SEND_FAILED             (CELL_ERROR_BASE_HTTP | 0x08)
#define CELL_HTTP_ERROR_RECV_FAILED             (CELL_ERROR_BASE_HTTP | 0x09)
#define CELL_HTTP_ERROR_UNKNOWN                 (CELL_ERROR_BASE_HTTP | 0xFF)

/* ---------------------------------------------------------------------------
 * HTTP methods
 * -----------------------------------------------------------------------*/
#define CELL_HTTP_METHOD_GET        "GET"
#define CELL_HTTP_METHOD_POST       "POST"
#define CELL_HTTP_METHOD_HEAD       "HEAD"
#define CELL_HTTP_METHOD_PUT        "PUT"
#define CELL_HTTP_METHOD_DELETE     "DELETE"

/* ---------------------------------------------------------------------------
 * Status codes
 * -----------------------------------------------------------------------*/
#define CELL_HTTP_STATUS_OK                 200
#define CELL_HTTP_STATUS_CREATED            201
#define CELL_HTTP_STATUS_NO_CONTENT         204
#define CELL_HTTP_STATUS_MOVED_PERMANENTLY  301
#define CELL_HTTP_STATUS_FOUND              302
#define CELL_HTTP_STATUS_NOT_MODIFIED       304
#define CELL_HTTP_STATUS_BAD_REQUEST        400
#define CELL_HTTP_STATUS_UNAUTHORIZED       401
#define CELL_HTTP_STATUS_FORBIDDEN          403
#define CELL_HTTP_STATUS_NOT_FOUND          404
#define CELL_HTTP_STATUS_INTERNAL_ERROR     500
#define CELL_HTTP_STATUS_SERVICE_UNAVAIL    503

/* ---------------------------------------------------------------------------
 * Types
 * -----------------------------------------------------------------------*/
typedef u32 CellHttpClientId;
typedef u32 CellHttpTransId;

/* Guest layout (4-byte EAs): scheme +0, hostname +4, username +8,
 * password +12, path +16, port +20, reserved +24. cellHttp.c reads it by
 * guest offset; this host declaration only names the fields in order. */
typedef struct CellHttpUri {
    const char* scheme;
    const char* hostname;
    const char* username;
    const char* password;
    const char* path;
    u32         port;
    u8          reserved[4];
} CellHttpUri;

/* Max number of concurrent clients and transactions */
#define CELL_HTTP_MAX_CLIENTS       8
#define CELL_HTTP_MAX_TRANSACTIONS  32

/* ---------------------------------------------------------------------------
 * Functions
 * -----------------------------------------------------------------------*/

s32 cellHttpInit(void* pool, u32 poolSize);
s32 cellHttpEnd(void);

s32 cellHttpCreateClient(CellHttpClientId* clientId);
s32 cellHttpDestroyClient(CellHttpClientId clientId);

s32 cellHttpCreateTransaction(CellHttpTransId* transId, CellHttpClientId clientId,
                              const char* method, const CellHttpUri* uri);
s32 cellHttpDestroyTransaction(CellHttpTransId transId);

s32 cellHttpSendRequest(CellHttpTransId transId, const void* buf, u32 size,
                        u32* sent);
s32 cellHttpRecvResponse(CellHttpTransId transId, void* buf, u32 size,
                         u32* received);

/* The response, after cellHttpSendRequest (CellHttpHeader** headers; size_t items/poolSize/required are 32-bit guest values) */
s32 cellHttpResponseGetStatusCode(CellHttpTransId transId, s32* code);
s32 cellHttpResponseGetContentLength(CellHttpTransId transId, u64* length);
s32 cellHttpResponseGetAllHeaders(CellHttpTransId transId, void* headers, u32* items, void* pool, u32 poolSize,
                                  u32* required);
s32 cellHttpResponseGetHeader(CellHttpTransId transId, void* header, const char* name, void* pool, u32 poolSize,
                              u32* required);
s32 cellHttpResponseGetStatusLine(CellHttpTransId transId, void* line, void* pool, u32 poolSize, u32* required);

s32 cellHttpSetResolveTimeOut(CellHttpTransId transId, u32 usec);
s32 cellHttpSetConnectTimeOut(CellHttpTransId transId, u32 usec);
s32 cellHttpSetSendTimeOut(CellHttpTransId transId, u32 usec);
s32 cellHttpSetRecvTimeOut(CellHttpTransId transId, u32 usec);

/* The request's headers. A CellHttpHeader is two guest pointers, { name, value }. */
s32 cellHttpRequestSetHeader(CellHttpTransId transId, const void* header);
s32 cellHttpRequestAddHeader(CellHttpTransId transId, const void* header);
s32 cellHttpRequestDeleteHeader(CellHttpTransId transId, const char* name);
s32 cellHttpRequestGetHeader(CellHttpTransId transId, void* header, const char* name, void* pool, u32 poolSize,
                             u32* required);
s32 cellHttpRequestGetAllHeaders(CellHttpTransId transId, void* headers, u32* items, void* pool, u32 poolSize,
                                 u32* required);
s32 cellHttpRequestSetContentLength(CellHttpTransId transId, u64 length);
s32 cellHttpRequestGetContentLength(CellHttpTransId transId, u64* length);
/* Works before cellHttpInit too. No cookie is kept. */
s32 cellHttpInitCookie(void* pool, u32 poolSize);
s32 cellHttpEndCookie(void);
s32 cellHttpAbortTransaction(CellHttpTransId transId);
s32 cellHttpTransactionAbortConnection(CellHttpTransId transId);
s32 cellHttpClientCloseAllConnections(CellHttpClientId clientId);

#ifdef __cplusplus
}
#endif

#endif /* PS3RECOMP_CELL_HTTP_H */
