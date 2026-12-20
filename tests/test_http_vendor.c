/* The embeddable HTTP tests (test_http_embed.c) built the way a vendoring
 * project builds the pair: only include/ok/http.h + src/ok_web.c, strict
 * -Werror flags, no ok.h, no libokcore.a, no -pthread, no POSIX feature macros
 * (see the Makefile rule for build/test_http_vendor). */
#define OK_HTTP_VENDOR_TEST 1
#include "test_http_embed.c"
