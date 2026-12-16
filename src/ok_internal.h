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

struct ok_request {
    const char *method;
    const char *path;
    const char *query;
    const char *headers;   /* parsed header lines (see ok__parse_request) */
    size_t headers_len;
    int is_head;
};

#define OK_RES_EXTRA_MAX 384 /* bytes of ok_res_header lines per response */
#define OK_MIME_MAX 200      /* longest Content-Type: asset limit; ok_response.mime is shorter */
/* Reply head buffer. ok_http.c asserts at compile time that the worst case
 * (longest status line, OK_MIME_MAX type, 20-digit length, immutable policy,
 * OK_MAX_ETAG tag, base headers, Allow, full extras, NUL) fits. */
#define OK_HEAD_MAX 1280

struct ok_response {
    int status;            /* 0 = not set */
    int overload;          /* a setter failed with ENOBUFS/ENOMEM -> 503 */
    char mime[128];        /* validated Content-Type */
    size_t len;
    char *heap;            /* owned body of len bytes when len > OK_MAX_BODY */
    ok_budget *budget;     /* heap is accounted here */
    /* Reply metadata; cleared by every successful body setter. */
    int immutable;         /* 1 = private immutable Cache-Control, else no-store */
    unsigned nextra;       /* lines in extra[] (<= OK_MAX_RES_HEADERS) */
    char etag[OK_MAX_ETAG + 1];   /* unquoted opaque tag or "" */
    char extra[OK_RES_EXTRA_MAX + 1]; /* validated "X-Name: value\r\n" lines + NUL */
    char body[OK_MAX_BODY]; /* must stay last: jobs clear everything before it */
};

/* Free res->heap (returning its budget) and clear the response. */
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

/* Parse a complete header block buf[0..len) that ends with CRLF CRLF.
 * Mutates buf (NUL-terminates fields). Returns 0 or an HTTP status. On 0,
 * req->headers[0..headers_len) holds every header line as
 * "name NUL [OWS] value NUL... LF" (trailing OWS and CR replaced by NUL);
 * it contains NULs, so copy it with memcpy. */
int ok__parse_request(char *buf, size_t len, unsigned port, ok_request *req);

/* Serialize the status line and headers. `meta` (NULL for host replies)
 * adds a handler's Cache-Control policy, ETag and X- lines; 304 gets no
 * Content-Type or Content-Length. Returns length or 0 if no fit. */
size_t ok__head(char *dst, size_t cap, int status, const char *mime,
                size_t body_len, const ok_response *meta);

#endif
