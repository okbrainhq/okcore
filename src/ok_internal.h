/* Private to libokcore; not installed. */
#ifndef OK_INTERNAL_H
#define OK_INTERNAL_H

#include <ok/ok.h>

#include <pthread.h>

/* Byte budget shared by all heap response bodies of one app
 * (OK_MAX_REPLY_MEMORY). Thread-safe; NULL means unlimited (tests). */
typedef struct ok_budget {
    pthread_mutex_t mu;
    size_t used, cap;
} ok_budget;

int ok__budget_take(ok_budget *b, size_t n); /* 0, or -1 if over cap */
void ok__budget_give(ok_budget *b, size_t n);

/* Request body framing found by ok__parse_request_ex (write methods only). */
enum { OK_BODY_NONE = 0, OK_BODY_LENGTH, OK_BODY_CHUNKED };

struct ok_request {
    const char *method;
    const char *path;
    const char *query;
    const char *headers;   /* parsed header lines (see ok__parse_request) */
    size_t headers_len;
    int is_head;
    int is_write;          /* a write method (only with writes enabled) */
    int body_mode;         /* OK_BODY_* */
    int expect_continue;   /* "Expect: 100-continue" */
    int keepalive_req;     /* 1 iff service-listener request allows HTTP/1.1 reuse */
    unsigned long long content_length; /* OK_BODY_LENGTH */
    int body_fd;           /* spooled body; meaningful only if body_size > 0 */
    size_t body_size;
    char peer[16];         /* numeric IPv4 peer from accept(2), or "" */
};

#define OK_RES_EXTRA_MAX OK_MAX_RES_HEADER_BYTES /* bytes of ok_res_header lines per response */
#define OK_MIME_MAX 200      /* longest Content-Type: asset limit; ok_response.mime is shorter */
/* Reply head buffer. ok_http.c asserts at compile time that the worst case
 * (longest status line, OK_MIME_MAX type, 20-digit length, immutable policy,
 * OK_MAX_ETAG tag, base headers, Allow, longest CSP + COOP, Date, full extras,
 * NUL) fits. */
#define OK_HEAD_MAX 9344

/* ok_response.kind: what the body is. FILE, SSE and STREAM own `fd`. */
enum { OK_RK_BODY = 0, OK_RK_FILE, OK_RK_SSE, OK_RK_STREAM };

struct ok_response {
    int status;            /* 0 = not set */
    int overload;          /* a setter failed with ENOBUFS/ENOMEM -> 503 */
    char mime[128];        /* validated Content-Type ("" = none) */
    size_t len;
    char *heap;            /* owned body of len bytes when len > OK_MAX_BODY */
    ok_budget *budget;     /* heap is accounted here */
    /* Body kind; reset by every successful body setter (the fd is closed). */
    int kind;              /* OK_RK_* */
    int fd;                /* owned dup when kind != OK_RK_BODY */
    long long file_off;    /* FILE: first byte to send */
    long long file_len;    /* FILE: bytes to send (Content-Length) */
    long long file_size;   /* FILE 206 / 416: complete length for Content-Range */
    unsigned long long stream_len; /* STREAM: fixed Content-Length */
    int crange;            /* 0 none, 1 "bytes a-b/size", 2 "bytes STAR/size" (416) */
    /* Reply metadata; cleared by every successful body setter. */
    int immutable;         /* 1 = private immutable Cache-Control, else no-store */
    unsigned nextra;       /* lines in extra[] (<= OK_MAX_RES_HEADERS) */
    char etag[OK_MAX_ETAG + 1];   /* unquoted opaque tag or "" */
    char extra[OK_RES_EXTRA_MAX + 1]; /* validated "X-Name: value\r\n" lines + NUL; keep before body */
    char body[OK_MAX_BODY]; /* extra and body must stay last: jobs clear everything before extra */
};

/* Free res->heap (returning its budget), close an owned fd and clear the
 * response. */
void ok__res_reset(ok_response *res);

/* Bounded string builder; `overflow` latches once cap is exceeded. */
typedef struct ok_buf {
    char *p;
    size_t cap;
    size_t len; /* logical length, may exceed cap */
} ok_buf;

void ok__put(ok_buf *b, const char *s, size_t n);
void ok__puts(ok_buf *b, const char *s);
int ok__put_escaped(ok_buf *b, const char *s, size_t n); /* -1 bad UTF-8 */

int ok__utf8_valid(const unsigned char *s, size_t n);
int ok__status_ok(int status);
const char *ok__reason(int status);
int ok__header_value_ok(const char *s); /* printable, no CR/LF */
int ok__ieq(const char *a, const char *b); /* ASCII case-insensitive equality */
/* ok_response.extra already has a line named `name` (case-insensitive). */
int ok__extra_has(const char *extra, const char *name);

/* Parse a complete header block buf[0..len) that ends with CRLF CRLF.
 * Mutates buf (NUL-terminates fields). Returns 0 or an HTTP status. On 0,
 * req->headers[0..headers_len) holds every header line as
 * "name NUL [OWS] value NUL... LF" (trailing OWS and CR replaced by NUL);
 * it contains NULs, so copy it with memcpy. */
int ok__parse_request(char *buf, size_t len, unsigned port, ok_request *req);

/* ok__parse_request_ex flags. */
#define OK_PARSE_WRITES 1  /* write methods enabled (cfg.write_handler) */
#define OK_PARSE_SERVICE 2 /* service listener (cfg.service_listener) */
#define OK_PARSE_BROWSER 4 /* service listener passes browser requests on */

/* Same, with write methods enabled when OK_PARSE_WRITES is set: POST, PUT,
 * PATCH, DELETE and the WebDAV methods are accepted (req->is_write) with
 * strict body framing: one Content-Length of 1..19 digits, or exactly one
 * "Transfer-Encoding: chunked" (other codings 501), never both (400). They
 * also need an "Expect" of 100-continue if any (else 417) and a
 * Sec-Fetch-Site of same-origin or none if any (else 403). GET/HEAD and
 * flags == 0 behave exactly like ok__parse_request.
 * OK_PARSE_SERVICE (with OK_PARSE_WRITES): Host and Origin values are only
 * checked for syntax (400), not against `port`/loopback; every write method
 * (POST and PATCH too) reaches write_handler with the same framing and
 * Sec-Fetch-Site checks; duplicated DAV/precondition/range headers and PUT with Content-Range
 * are 400; without OK_PARSE_BROWSER any Origin or Sec-Fetch-* header is 403. */
int ok__parse_request_ex(char *buf, size_t len, unsigned port, int flags, ok_request *req);
int ok__is_write_method(const char *method);

/* ok__head_ex flags. */
#define OK_HEAD_WRITES 1         /* a 405 Allow lists the write methods */
#define OK_HEAD_HTML_ISOLATION 2 /* text/html replies get CSP + COOP unless set */
#define OK_HEAD_POLICY_BLOB 4    /* every reply: strict CSP (img blob:) + COOP */
#define OK_HEAD_POLICY_FORM 8    /* every reply: strict CSP (form-action 'self') + COOP */
#define OK_HEAD_DATE 16          /* every reply: RFC 9110 Date (UTC, C names) */
#define OK_HEAD_KEEPALIVE 32     /* omit Connection: close (opted-in service keep-alive) */

/* Serialize the status line and headers. `meta` (NULL for host replies)
 * adds a handler's Cache-Control policy, ETag and ok_res_header lines and its body
 * kind (file: Content-Length from the range, Accept-Ranges, Content-Range;
 * stream: fixed 64-bit Content-Length; event stream: no Content-Length); 204/304
 * get no Content-Type or Content-Length, an empty mime no Content-Type. Returns
 * length or 0 if no fit. ok__head_ex takes OK_HEAD_* flags; a handler's own
 * Allow line replaces the host's 405 Allow. */
size_t ok__head(char *dst, size_t cap, int status, const char *mime,
                size_t body_len, const ok_response *meta);
size_t ok__head_ex(char *dst, size_t cap, int status, const char *mime,
                   size_t body_len, const ok_response *meta, int flags);

#endif
