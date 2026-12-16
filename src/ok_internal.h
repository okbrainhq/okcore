/* Private to libokcore; not installed. */
#ifndef OK_INTERNAL_H
#define OK_INTERNAL_H

#include <ok/ok.h>

struct ok_request {
    const char *method;
    const char *path;
    const char *query;
    int is_head;
};

struct ok_response {
    int status;            /* 0 = not set */
    char mime[128];        /* validated Content-Type */
    size_t len;
    char body[OK_MAX_BODY];
};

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

/* Parse a complete header block buf[0..len) that ends with CRLF CRLF.
 * Mutates buf (NUL-terminates fields). Returns 0 or an HTTP status. */
int ok__parse_request(char *buf, size_t len, unsigned port, ok_request *req);

/* Serialize the status line and headers. Returns length or 0 if no fit. */
size_t ok__head(char *dst, size_t cap, int status, const char *mime,
                size_t body_len, const char *extra);

#endif
