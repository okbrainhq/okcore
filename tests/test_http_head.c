/* Focused regression tests for the shared zero-allocation HTTP request-head
 * parser (src/ok_http_head.h) and for the policy/error/lifetime differences
 * preserved across src/ok_http.c, src/ok_web.c and src/ok_front.c.
 *
 * Prints "ok N - name" / "not ok N - name"; exit status 0 iff all pass. */
#include "ok/front.h"
#include "ok/http.h"
#include "ok/ok.h"
#include "../src/ok_http_head.h"
#include "../src/ok_internal.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int g_run, g_fail;

#define CHECK(name, cond)                                                      \
    do {                                                                       \
        int ok_ = (cond);                                                      \
        g_run++;                                                               \
        if (!ok_) g_fail++;                                                    \
        if (!ok_ || getenv("OK_VERBOSE")) {                                    \
            printf("%s %d - %s\n", ok_ ? "ok" : "not ok", g_run, (name));      \
            if (!ok_) printf("#   at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            fflush(stdout);                                                    \
        }                                                                      \
    } while (0)

static ok_hhead_slice sl(const char *s)
{
    ok_hhead_slice r;
    r.p = s;
    r.len = s ? strlen(s) : 0;
    return r;
}

static int sl_eq(ok_hhead_slice s, const char *want)
{
    size_t n = strlen(want);
    return s.len == n && (n == 0 || memcmp(s.p, want, n) == 0);
}

/* ---- 1. Common parser unit tests (src/ok_http_head.h) --------------------- */

static void test_common_predicates(void)
{
    static const char tchars[] = "!#$%&'*+-.^_`|~0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    int all_t = 1;
    for (size_t i = 0; tchars[i]; i++)
        if (!ok_hhead_is_tchar((unsigned char)tchars[i])) all_t = 0;
    CHECK("common: all RFC 9110 tchars accepted", all_t);
    CHECK("common: delimiters/controls/high bytes rejected as tchar",
          !ok_hhead_is_tchar(' ') && !ok_hhead_is_tchar('\t') && !ok_hhead_is_tchar(':') &&
              !ok_hhead_is_tchar('/') && !ok_hhead_is_tchar('(') && !ok_hhead_is_tchar('\0') &&
              !ok_hhead_is_tchar('\r') && !ok_hhead_is_tchar('\n') && !ok_hhead_is_tchar(0x7F) &&
              !ok_hhead_is_tchar(0x80));
    CHECK("common: token_ok rejects empty/NULL",
          !ok_hhead_is_token("", 0) && !ok_hhead_is_token(NULL, 0) && !ok_hhead_is_token(NULL, 3) &&
              ok_hhead_is_token("X-Custom_1", 10) && !ok_hhead_is_token("X Y", 3));
    CHECK("common: visible_ok boundaries",
          ok_hhead_visible_ok("/a?b=1#~", 8) && ok_hhead_visible_ok("", 0) &&
              !ok_hhead_visible_ok(" ", 1) && !ok_hhead_visible_ok("\t", 1) &&
              !ok_hhead_visible_ok("\x7f", 1) && !ok_hhead_visible_ok("\x80", 1) &&
              !ok_hhead_visible_ok("\0", 1));
    CHECK("common: value_ok ascii vs obs-text",
          ok_hhead_value_ok("a \t b", 5, 1) && ok_hhead_value_ok("caf\xc3\xa9", 5, 0) &&
              !ok_hhead_value_ok("caf\xc3\xa9", 5, 1) && !ok_hhead_value_ok("a\x01", 2, 0) &&
              !ok_hhead_value_ok("a\x7f", 2, 0) && !ok_hhead_value_ok("a\0b", 3, 0) &&
              !ok_hhead_value_ok("a\rb", 3, 0) && !ok_hhead_value_ok("a\nb", 3, 0));
    CHECK("common: ieqn",
          ok_hhead_ieqn("Content-Length", 14, "content-length") &&
              !ok_hhead_ieqn("Content-Length", 13, "content-length") &&
              !ok_hhead_ieqn("Content-Length", 14, "content-lengt") &&
              ok_hhead_ieqn(NULL, 0, "") && !ok_hhead_ieqn("a", 1, NULL));
}

static void test_common_scan_end(void)
{
    static const char msg[] = "GET /a HTTP/1.1\r\nHost: x\r\n\r\nBODY";
    size_t head_len = strlen(msg) - 4;
    size_t scanned = 0, got = 0;

    CHECK("scan_end: stateless complete head ignores trailing body",
          ok_hhead_scan_end(msg, strlen(msg), 128, &scanned, &got) == 1 && got == head_len &&
              scanned == 0);

    int split_ok = 1;
    for (size_t split = 0; split <= strlen(msg); split++) {
        scanned = 0;
        got = 0;
        int a = ok_hhead_scan_end(msg, split, 128, &scanned, &got);
        int want_a = split >= head_len ? 1 : 0;
        if (a != want_a || (want_a == 1 && got != head_len)) split_ok = 0;
        if (a == 0) {
            int b = ok_hhead_scan_end(msg, strlen(msg), 128, &scanned, &got);
            if (b != 1 || got != head_len || scanned != 0) split_ok = 0;
        }
    }
    CHECK("scan_end: every 2-way split matches stateless", split_ok);

    scanned = 0;
    CHECK("scan_end: exact max_head accepted",
          ok_hhead_scan_end(msg, strlen(msg), head_len, &scanned, &got) == 1 && got == head_len);
    scanned = 0;
    CHECK("scan_end: max_head - 1 gives -431",
          ok_hhead_scan_end(msg, strlen(msg), head_len - 1, &scanned, &got) == -431);
    scanned = 0;
    CHECK("scan_end: bare CR split across feeds -> -400",
          ok_hhead_scan_end("GET /\r", 6, 64, &scanned, &got) == 0 &&
              ok_hhead_scan_end("GET /\rx", 7, 64, &scanned, &got) == -400);
    scanned = 0;
    CHECK("scan_end: bare LF and leading CRLF -> -400",
          ok_hhead_scan_end("GET / HTTP/1.1\n", 15, 64, &scanned, &got) == -400 &&
              (scanned = 0, ok_hhead_scan_end("\r\nGET / HTTP/1.1\r\n\r\n", 20, 64, &scanned, &got) == -400));
    scanned = 0;
    CHECK("scan_end: shrunken buffer rescans safely",
          ok_hhead_scan_end("GET / HTTP/1.1\r\n", 16, 64, &scanned, &got) == 0 &&
              ok_hhead_scan_end("\r\n\r\n", 4, 64, &scanned, &got) == -400);
    scanned = 0;
    CHECK("scan_end: NULL guards",
          ok_hhead_scan_end(NULL, 0, 64, &scanned, &got) == 0 &&
              ok_hhead_scan_end(NULL, 1, 64, &scanned, &got) == -400 &&
              ok_hhead_scan_end(msg, 5, 64, NULL, &got) == -400 &&
              ok_hhead_scan_end(msg, 5, 64, &scanned, NULL) == -400);
}

static void test_common_request_line_and_headers(void)
{
    ok_hhead_policy pol = { 0, 0, 0, OK_HHEAD_VER_1X, OK_HHEAD_LIMIT_AFTER_SYNTAX, 0 };
    ok_hhead_parser hp;
    ok_hhead_req_line rl;
    ok_hhead_field hf;

    static const char raw[] =
        "POST /p/q?a=1&b=? HTTP/1.7\r\n"
        "Host: example.test\r\n"
        "X-Pad:  \t hello \t world \t \r\n"
        "X-Empty:\r\n"
        "X-Blank:   \t  \r\n"
        "X-Obs: caf\xc3\xa9\r\n"
        "\r\n";
    char copy[sizeof raw];
    memcpy(copy, raw, sizeof raw);

    CHECK("req_line: valid parse with query",
          ok_hhead_begin(&hp, copy, sizeof raw - 1, &pol, &rl) == 0 &&
              sl_eq(rl.method, "POST") && sl_eq(rl.target, "/p/q?a=1&b=?") &&
              sl_eq(rl.path, "/p/q") && sl_eq(rl.query, "a=1&b=?") && rl.has_query == 1 &&
              rl.major == 1 && rl.minor == 7);

    int hcount = 0;
    int all_hdr = 1;
    static const char *const want_n[] = { "Host", "X-Pad", "X-Empty", "X-Blank", "X-Obs" };
    static const char *const want_v[] = { "example.test", "hello \t world", "", "", "caf\xc3\xa9" };
    int rc;
    while ((rc = ok_hhead_next_header(&hp, &hf)) == OK_HHEAD_HEADER) {
        if (hcount >= 5 || !sl_eq(hf.name, want_n[hcount]) || !sl_eq(hf.value, want_v[hcount]) ||
            *hf.colon != ':' || *hf.line_end != '\r')
            all_hdr = 0;
        hcount++;
    }
    CHECK("headers: 5 validated headers, trimmed values, exact end",
          all_hdr && hcount == 5 && rc == OK_HHEAD_DONE && hp.cur == copy + sizeof raw - 1);
    CHECK("headers: calling next_header after DONE returns BAD",
          ok_hhead_next_header(&hp, &hf) == OK_HHEAD_BAD);
    CHECK("headers: read-only buffer is never mutated", memcmp(copy, raw, sizeof raw) == 0);

    /* Query absent and empty query. */
    CHECK("req_line: no query -> has_query=0, empty non-NULL slice",
          ok_hhead_begin(&hp, "GET /x HTTP/1.1\r\n\r\n", 19, &pol, &rl) == 0 &&
              sl_eq(rl.path, "/x") && rl.query.len == 0 && rl.query.p != NULL && rl.has_query == 0 &&
              ok_hhead_next_header(&hp, &hf) == OK_HHEAD_DONE);
    CHECK("req_line: trailing '?' -> has_query=1, empty query",
          ok_hhead_begin(&hp, "GET /x? HTTP/1.1\r\n\r\n", 20, &pol, &rl) == 0 &&
              sl_eq(rl.path, "/x") && sl_eq(rl.target, "/x?") && rl.query.len == 0 && rl.has_query == 1);

    /* Policy axes: version modes, fragment flag, precedence, method/target caps, prescan. */
    {
        ok_hhead_policy p11 = { 0, 8, 2, OK_HHEAD_VER_11_ONLY, OK_HHEAD_LIMIT_AFTER_NAME,
                                OK_HHEAD_NO_FRAGMENT | OK_HHEAD_PRESCAN_CRLF_NUL };
        ok_hhead_policy p10 = { 4, 8, 2, OK_HHEAD_VER_10_11, OK_HHEAD_LIMIT_BEFORE_SYNTAX,
                                OK_HHEAD_NO_FRAGMENT | OK_HHEAD_VERSION_BEFORE_TARGET };
        ok_hhead_policy p1x = { 0, 0, 2, OK_HHEAD_VER_1X, OK_HHEAD_LIMIT_AFTER_SYNTAX, 0 };

        CHECK("policy: VER_11_ONLY accepts 1.1, rejects 1.0/1.2/2.0 with 505",
              ok_hhead_begin(&hp, "GET / HTTP/1.1\r\n\r\n", 18, &p11, &rl) == 0 &&
                  ok_hhead_begin(&hp, "GET / HTTP/1.0\r\n\r\n", 18, &p11, &rl) == 505 &&
                  ok_hhead_begin(&hp, "GET / HTTP/1.2\r\n\r\n", 18, &p11, &rl) == 505 &&
                  ok_hhead_begin(&hp, "GET / HTTP/2.0\r\n\r\n", 18, &p11, &rl) == 505);
        CHECK("policy: VER_10_11 accepts 1.0 & 1.1, rejects 1.2/0.9/2.0 with 505",
              ok_hhead_begin(&hp, "GET / HTTP/1.0\r\n\r\n", 18, &p10, &rl) == 0 && rl.minor == 0 &&
                  ok_hhead_begin(&hp, "GET / HTTP/1.1\r\n\r\n", 18, &p10, &rl) == 0 && rl.minor == 1 &&
                  ok_hhead_begin(&hp, "GET / HTTP/1.2\r\n\r\n", 18, &p10, &rl) == 505 &&
                  ok_hhead_begin(&hp, "GET / HTTP/0.9\r\n\r\n", 18, &p10, &rl) == 505);
        CHECK("policy: VER_1X accepts 1.0..1.9, rejects 0.9/2.0 with 505",
              ok_hhead_begin(&hp, "GET / HTTP/1.9\r\n\r\n", 18, &p1x, &rl) == 0 && rl.minor == 9 &&
                  ok_hhead_begin(&hp, "GET / HTTP/2.0\r\n\r\n", 18, &p1x, &rl) == 505);
        CHECK("policy: NO_FRAGMENT rejects '#' only when set",
              ok_hhead_begin(&hp, "GET /a#b HTTP/1.1\r\n\r\n", 21, &p11, &rl) == 400 &&
                  ok_hhead_begin(&hp, "GET /a#b HTTP/1.1\r\n\r\n", 21, &p10, &rl) == 400 &&
                  ok_hhead_begin(&hp, "GET /a#b HTTP/1.1\r\n\r\n", 21, &p1x, &rl) == 0 &&
                  sl_eq(rl.path, "/a#b"));
        CHECK("policy: VERSION_BEFORE_TARGET decides PRI * HTTP/2.0 (505 vs 400)",
              ok_hhead_begin(&hp, "PRI * HTTP/2.0\r\n\r\n", 18, &p10, &rl) == 505 &&
                  ok_hhead_begin(&hp, "PRI * HTTP/2.0\r\n\r\n", 18, &p11, &rl) == 400 &&
                  ok_hhead_begin(&hp, "PRI * HTTP/2.0\r\n\r\n", 18, &p1x, &rl) == 400);
        CHECK("policy: bare CR in target -> 505 with HTTP/2.0 under VERSION_BEFORE_TARGET, else 400",
              ok_hhead_begin(&hp, "GET /a\rb HTTP/2.0\r\n\r\n", 21, &p10, &rl) == 505 &&
                  ok_hhead_begin(&hp, "GET /a\rb HTTP/1.1\r\n\r\n", 21, &p10, &rl) == 400 &&
                  ok_hhead_begin(&hp, "GET /a\rb HTTP/2.0\r\n\r\n", 21, &p11, &rl) == 400 &&
                  ok_hhead_begin(&hp, "GET /a\rb HTTP/2.0\r\n\r\n", 21, &p1x, &rl) == 400);
        CHECK("policy: bad method still beats bad version",
              ok_hhead_begin(&hp, "G@T / HTTP/2.0\r\n\r\n", 18, &p10, &rl) == 400 &&
                  ok_hhead_begin(&hp, "G@T / HTTP/2.0\r\n\r\n", 18, &p1x, &rl) == 400);
        CHECK("policy: max_method enforced when non-zero",
              ok_hhead_begin(&hp, "POST / HTTP/1.1\r\n\r\n", 19, &p10, &rl) == 0 &&
                  ok_hhead_begin(&hp, "PATCH / HTTP/1.1\r\n\r\n", 20, &p10, &rl) == 400 &&
                  ok_hhead_begin(&hp, "PATCH / HTTP/1.1\r\n\r\n", 20, &p1x, &rl) == 0);
        CHECK("policy: max_target 414 vs 400 precedence (visible scan vs SP-delimited)",
              ok_hhead_begin(&hp, "GET /1234567 HTTP/1.1\r\n\r\n", 25, &p11, &rl) == 0 &&
                  ok_hhead_begin(&hp, "GET /12345678 HTTP/1.1\r\n\r\n", 26, &p11, &rl) == 414 &&
                  ok_hhead_begin(&hp, "GET /12345678\r\n\r\n", 17, &p11, &rl) == 414 &&
                  ok_hhead_begin(&hp, "GET /1234567\r\n\r\n", 16, &p11, &rl) == 400 &&
                  ok_hhead_begin(&hp, "GET /a\t12345678 HTTP/1.1\r\n\r\n", 28, &p11, &rl) == 400 &&
                  ok_hhead_begin(&hp, "GET /12345678 HTTP/2.0\r\n\r\n", 26, &p10, &rl) == 414 &&
                  ok_hhead_begin(&hp, "GET /12345678\r\n\r\n", 17, &p10, &rl) == 400);
        CHECK("policy: PRESCAN_CRLF_NUL rejects later bare CR/LF/NUL before 505",
              ok_hhead_begin(&hp, "GET / HTTP/1.0\r\nX: a\rb\r\n\r\n", 26, &p11, &rl) == 400 &&
                  ok_hhead_begin(&hp, "GET / HTTP/2.0\r\nX: a\rb\r\n\r\n", 26, &p10, &rl) == 505);
        static const char nul_later[] = "GET / HTTP/1.0\r\nX: a\0b\r\n\r\n";
        CHECK("policy: PRESCAN_CRLF_NUL rejects later NUL before 505",
              ok_hhead_begin(&hp, nul_later, sizeof nul_later - 1, &p11, &rl) == 400);

        /* Header-count limit precedence across the three OK_HHEAD_LIMIT_* modes. */
        {
            static const char h_del[] = "A: 1\r\nB: 2\r\nC: x\x7f" "y\r\n\r\n";
            static const char h_nocol[] = "A: 1\r\nB: 2\r\nNoColon\r\n\r\n";
            static const char h_barelf[] = "A: 1\r\nB: 2\r\nC: 3\n\r\n";
            int r_after_syn, r_after_name, r_before_syn;

            ok_hhead_init_headers(&hp, h_del, sizeof h_del - 1, 2, OK_HHEAD_LIMIT_AFTER_SYNTAX);
            ok_hhead_next_header(&hp, &hf);
            ok_hhead_next_header(&hp, &hf);
            r_after_syn = ok_hhead_next_header(&hp, &hf);

            ok_hhead_init_headers(&hp, h_del, sizeof h_del - 1, 2, OK_HHEAD_LIMIT_AFTER_NAME);
            ok_hhead_next_header(&hp, &hf);
            ok_hhead_next_header(&hp, &hf);
            r_after_name = ok_hhead_next_header(&hp, &hf);

            ok_hhead_init_headers(&hp, h_del, sizeof h_del - 1, 2, OK_HHEAD_LIMIT_BEFORE_SYNTAX);
            ok_hhead_next_header(&hp, &hf);
            ok_hhead_next_header(&hp, &hf);
            r_before_syn = ok_hhead_next_header(&hp, &hf);

            CHECK("limit_mode: 3rd header with DEL in value (AFTER_SYNTAX=BAD, AFTER_NAME/BEFORE=TOO_MANY)",
                  r_after_syn == OK_HHEAD_BAD && r_after_name == OK_HHEAD_TOO_MANY &&
                      r_before_syn == OK_HHEAD_TOO_MANY);

            ok_hhead_init_headers(&hp, h_nocol, sizeof h_nocol - 1, 2, OK_HHEAD_LIMIT_AFTER_SYNTAX);
            ok_hhead_next_header(&hp, &hf);
            ok_hhead_next_header(&hp, &hf);
            r_after_syn = ok_hhead_next_header(&hp, &hf);

            ok_hhead_init_headers(&hp, h_nocol, sizeof h_nocol - 1, 2, OK_HHEAD_LIMIT_AFTER_NAME);
            ok_hhead_next_header(&hp, &hf);
            ok_hhead_next_header(&hp, &hf);
            r_after_name = ok_hhead_next_header(&hp, &hf);

            ok_hhead_init_headers(&hp, h_nocol, sizeof h_nocol - 1, 2, OK_HHEAD_LIMIT_BEFORE_SYNTAX);
            ok_hhead_next_header(&hp, &hf);
            ok_hhead_next_header(&hp, &hf);
            r_before_syn = ok_hhead_next_header(&hp, &hf);

            CHECK("limit_mode: 3rd line missing colon (AFTER_SYNTAX/AFTER_NAME=BAD, BEFORE=TOO_MANY)",
                  r_after_syn == OK_HHEAD_BAD && r_after_name == OK_HHEAD_BAD &&
                      r_before_syn == OK_HHEAD_TOO_MANY);

            ok_hhead_init_headers(&hp, h_barelf, sizeof h_barelf - 1, 2, OK_HHEAD_LIMIT_BEFORE_SYNTAX);
            ok_hhead_next_header(&hp, &hf);
            ok_hhead_next_header(&hp, &hf);
            CHECK("limit_mode: bare LF on 3rd line still BAD under BEFORE_SYNTAX",
                  ok_hhead_next_header(&hp, &hf) == OK_HHEAD_BAD);
        }
    }

    /* Header error cases and init_headers (response header path). */
    {
        static const char *const bad_hdrs[] = {
            "NoColon\r\n\r\n",
            ": empty-name\r\n\r\n",
            "Space : before-colon\r\n\r\n",
            " folded: line\r\n\r\n",
            "\tfolded: tab\r\n\r\n",
            "Bad@Name: 1\r\n\r\n",
            "X: bad\x01val\r\n\r\n",
            "X: bad\x7fval\r\n\r\n",
            "X: bare\rcr\r\n\r\n",
            "X: bare\nlf\r\n\r\n",
            "X: missing-empty-line\r\n",
        };
        int all_bad = 1;
        for (size_t i = 0; i < sizeof bad_hdrs / sizeof bad_hdrs[0]; i++) {
            ok_hhead_init_headers(&hp, bad_hdrs[i], strlen(bad_hdrs[i]), 0, OK_HHEAD_LIMIT_AFTER_SYNTAX);
            int r = ok_hhead_next_header(&hp, &hf);
            if (r == OK_HHEAD_HEADER) r = ok_hhead_next_header(&hp, &hf);
            if (r != OK_HHEAD_BAD) all_bad = 0;
        }
        CHECK("headers: malformed header vectors rejected", all_bad);
        static const char nul_val[] = "X: a\0b\r\n\r\n";
        ok_hhead_init_headers(&hp, nul_val, sizeof nul_val - 1, 0, OK_HHEAD_LIMIT_AFTER_SYNTAX);
        CHECK("headers: NUL byte in value rejected", ok_hhead_next_header(&hp, &hf) == OK_HHEAD_BAD);
        static const char trailing[] = "A: 1\r\n\r\nEXTRA";
        ok_hhead_init_headers(&hp, trailing, sizeof trailing - 1, 0, OK_HHEAD_LIMIT_AFTER_SYNTAX);
        CHECK("headers: trailing bytes after empty line detectable via cur != buf_end",
              ok_hhead_next_header(&hp, &hf) == OK_HHEAD_HEADER && sl_eq(hf.name, "A") &&
                  sl_eq(hf.value, "1") && ok_hhead_next_header(&hp, &hf) == OK_HHEAD_DONE &&
                  hp.cur < hp.buf_end && (size_t)(hp.buf_end - hp.cur) == 5);
    }
}

static void test_common_content_length(void)
{
    uint64_t v = 99;
    CHECK("cl: 0 accepted for max_dig 1, 18, 19",
          ok_hhead_parse_content_length(sl("0"), 1, &v) == 0 && v == 0 &&
              ok_hhead_parse_content_length(sl("0"), OK_HHEAD_CL_I64_DIGITS, &v) == 0 && v == 0 &&
              ok_hhead_parse_content_length(sl("0"), OK_HHEAD_CL_MAX_DIGITS, &v) == 0 && v == 0);
    CHECK("cl: '00' rejected for max_dig=1, accepted as 0 for max_dig>=2",
          ok_hhead_parse_content_length(sl("00"), 1, &v) == -1 &&
              ok_hhead_parse_content_length(sl("00"), OK_HHEAD_CL_I64_DIGITS, &v) == 0 && v == 0);
    CHECK("cl: exact 18-digit boundary",
          ok_hhead_parse_content_length(sl("999999999999999999"), OK_HHEAD_CL_I64_DIGITS, &v) == 0 &&
              v == 999999999999999999ULL &&
              ok_hhead_parse_content_length(sl("1000000000000000000"), OK_HHEAD_CL_I64_DIGITS, &v) == -1);
    CHECK("cl: exact 19-digit boundary (no uint64 overflow)",
          ok_hhead_parse_content_length(sl("9999999999999999999"), OK_HHEAD_CL_MAX_DIGITS, &v) == 0 &&
              v == 9999999999999999999ULL &&
              ok_hhead_parse_content_length(sl("10000000000000000000"), OK_HHEAD_CL_MAX_DIGITS, &v) == -1 &&
              ok_hhead_parse_content_length(sl("18446744073709551616"), OK_HHEAD_CL_MAX_DIGITS, &v) == -1);
    {
        static const char *const bad[] = { "", "+0", "-1", "0x1", " 1", "1 ", "1 2", "1, 1", "1a" };
        int all_bad = 1;
        for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
            if (ok_hhead_parse_content_length(sl(bad[i]), OK_HHEAD_CL_MAX_DIGITS, &v) != -1) all_bad = 0;
        CHECK("cl: non-digits, signs, spaces, lists, empty rejected", all_bad);
    }
    CHECK("cl: embedded NUL and invalid args rejected",
          ok_hhead_parse_content_length((ok_hhead_slice){ "1\0", 2 }, 19, &v) == -1 &&
              ok_hhead_parse_content_length((ok_hhead_slice){ NULL, 0 }, 19, &v) == -1 &&
              ok_hhead_parse_content_length(sl("1"), 0, &v) == -1 &&
              ok_hhead_parse_content_length(sl("1"), 20, &v) == -1 &&
              ok_hhead_parse_content_length(sl("1"), 19, NULL) == -1);
}

/* ---- 2. Preserved differences across ok_http.c, ok_web.c, ok_front.c ------ */

static int parse_host(const char *text, int flags, ok_request *req)
{
    static char buf[16384];
    size_t n = strlen(text);
    memcpy(buf, text, n + 1);
    memset(req, 0, sizeof *req);
    return ok__parse_request_ex(buf, n, 8080, flags, req);
}

static int front_handler(ok_front_req *req, ok_front_res *res, void *user)
{
    char body[256];
    int n;
    (void)user;
    n = snprintf(body, sizeof body, "method=%s path=%s query=%s cl=%lld", ok_front_req_method(req),
                 ok_front_req_path(req), ok_front_req_query(req),
                 (long long)ok_front_req_body_length(req));
    return ok_front_res_send(res, 200, "text/plain", body, (size_t)n);
}

static void *front_thread(void *arg)
{
    static int rc;
    rc = ok_front_run(arg);
    return &rc;
}

/* Sends one raw request to the loopback front and returns the HTTP status
 * code (or -1 on I/O failure). Optionally copies response body into `body`. */
static int front_once(uint16_t port, const char *raw, size_t len, char *body, size_t bcap)
{
    struct sockaddr_in sa;
    char buf[4096];
    size_t got = 0;
    ssize_t n;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (body && bcap) body[0] = '\0';
    if (fd < 0) return -1;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    if (inet_pton(AF_INET, "127.0.0.1", &sa.sin_addr) != 1 ||
        connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        close(fd);
        return -1;
    }
    if (send(fd, raw, len, 0) != (ssize_t)len) {
        close(fd);
        return -1;
    }
    shutdown(fd, SHUT_WR);
    while (got < sizeof buf - 1 && (n = recv(fd, buf + got, sizeof buf - 1 - got, 0)) > 0)
        got += (size_t)n;
    close(fd);
    buf[got] = '\0';
    if (got < 12 || memcmp(buf, "HTTP/1.", 7) != 0) return -1;
    if (body && bcap) {
        char *sep = strstr(buf, "\r\n\r\n");
        if (sep) snprintf(body, bcap, "%s", sep + 4);
    }
    return atoi(buf + 9);
}

static void test_preserved_differences(void)
{
    ok_front_config cfg;
    ok_front *front;
    pthread_t th;
    void *trc = NULL;
    uint16_t port;
    ok_request hreq;
    ok_http_request wreq;
    char body[256];

    memset(&cfg, 0, sizeof cfg);
    cfg.handler = front_handler;
    cfg.workers = 2;
    cfg.max_target = 256;
    cfg.max_body = 1024;
    front = ok_front_open(&cfg);
    CHECK("diff: loopback front opens", front != NULL && ok_front_port(front) != 0);
    if (!front) return;
    port = ok_front_port(front);
    if (pthread_create(&th, NULL, front_thread, front) != 0) {
        ok_front_free(front);
        CHECK("diff: front thread starts", 0);
        return;
    }

    /* 1. Version policy: HTTP/1.0 and HTTP/1.7 */
    {
        static const char v10[] = "GET /v10 HTTP/1.0\r\nHost: 127.0.0.1:8080\r\n\r\n";
        static const char v17[] = "GET /v17 HTTP/1.7\r\nHost: 127.0.0.1:8080\r\n\r\n";
        CHECK("diff version HTTP/1.0: host=505, web=ok(minor 0), front=200",
              parse_host(v10, 0, &hreq) == 505 &&
                  ok_http_parse(v10, sizeof v10 - 1, &wreq) == (int)(sizeof v10 - 1) && wreq.minor == 0 &&
                  front_once(port, v10, sizeof v10 - 1, NULL, 0) == 200);
        CHECK("diff version HTTP/1.7: host=505, web=ok(minor 1), front=505",
              parse_host(v17, 0, &hreq) == 505 &&
                  ok_http_parse(v17, sizeof v17 - 1, &wreq) == (int)(sizeof v17 - 1) && wreq.minor == 1 &&
                  front_once(port, v17, sizeof v17 - 1, NULL, 0) == 505);
    }

    /* 2. Fragment '#' in target */
    {
        static const char frag[] = "GET /a#frag HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nConnection: close\r\n\r\n";
        CHECK("diff fragment '#': host=400, web=ok, front=400",
              parse_host(frag, 0, &hreq) == 400 &&
                  ok_http_parse(frag, sizeof frag - 1, &wreq) == (int)(sizeof frag - 1) &&
                  ok_http_eq(wreq.path, "/a#frag") &&
                  front_once(port, frag, sizeof frag - 1, NULL, 0) == 400);
    }

    /* 3. Version-before-target precedence on PRI * HTTP/2.0 */
    {
        static const char pri[] = "PRI * HTTP/2.0\r\n\r\n";
        CHECK("diff PRI * HTTP/2.0: host=400, web=-400, front=505",
              parse_host(pri, 0, &hreq) == 400 &&
                  ok_http_parse(pri, sizeof pri - 1, &wreq) == -400 &&
                  front_once(port, pri, sizeof pri - 1, NULL, 0) == 505);
    }

    /* 4. Method max length (33-byte valid token method) */
    {
        static const char m33[] =
            "MMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMM /m HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nConnection: close\r\n\r\n";
        CHECK("diff 33-byte method: host=405, web=parsed(405 in check_get), front=400",
              parse_host(m33, 0, &hreq) == 405 &&
                  ok_http_parse(m33, sizeof m33 - 1, &wreq) == (int)(sizeof m33 - 1) &&
                  ok_http_check_get(&wreq) == 405 &&
                  front_once(port, m33, sizeof m33 - 1, NULL, 0) == 400);
    }

    /* 5. Target length limits (front=256, host=2048, web=head-bounded) */
    {
        char big[3000];
        size_t n;
        n = (size_t)snprintf(big, sizeof big, "GET /");
        memset(big + n, 'a', 256); /* target length 257 > front max_target(256) */
        n += 256;
        n += (size_t)snprintf(big + n, sizeof big - n, " HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nConnection: close\r\n\r\n");
        CHECK("diff target 257: host=0, web=ok, front(max_target=256)=414",
              parse_host(big, 0, &hreq) == 0 && ok_http_parse(big, n, &wreq) == (int)n &&
                  front_once(port, big, n, NULL, 0) == 414);

        n = (size_t)snprintf(big, sizeof big, "GET /");
        memset(big + n, 'a', OK_MAX_TARGET); /* target length 2049 > host OK_MAX_TARGET(2048) */
        n += OK_MAX_TARGET;
        n += (size_t)snprintf(big + n, sizeof big - n, " HTTP/1.1\r\nHost: 127.0.0.1:8080\r\n\r\n");
        CHECK("diff target 2049: host=414, web=ok",
              parse_host(big, 0, &hreq) == 414 && ok_http_parse(big, n, &wreq) == (int)n);
    }

    /* 6. Content-Length digit cap (18 vs 19 digits) and GET zero/duplicate CL */
    {
        static const char cl18[] =
            "POST /w HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nContent-Length: 999999999999999999\r\nConnection: close\r\n\r\n";
        static const char cl19[] =
            "POST /w HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nContent-Length: 9999999999999999999\r\nConnection: close\r\n\r\n";
        static const char cl00[] =
            "GET /z HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nContent-Length: 00\r\nConnection: close\r\n\r\n";
        static const char dup0[] =
            "GET /z HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nContent-Length: 0\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        CHECK("diff CL 18 digits: host=ok(exact), front=413 (parsed, > max_body)",
              parse_host(cl18, OK_PARSE_WRITES, &hreq) == 0 &&
                  hreq.content_length == 999999999999999999ULL &&
                  front_once(port, cl18, sizeof cl18 - 1, NULL, 0) == 413);
        CHECK("diff CL 19 digits: host=ok(exact), front=400 (over 18-digit cap)",
              parse_host(cl19, OK_PARSE_WRITES, &hreq) == 0 &&
                  hreq.content_length == 9999999999999999999ULL &&
                  front_once(port, cl19, sizeof cl19 - 1, NULL, 0) == 400);
        CHECK("diff GET CL '00': host=400, web(check_get)=400, front=200(cl=0)",
              parse_host(cl00, 0, &hreq) == 400 &&
                  ok_http_parse(cl00, sizeof cl00 - 1, &wreq) == (int)(sizeof cl00 - 1) &&
                  ok_http_check_get(&wreq) == 400 &&
                  front_once(port, cl00, sizeof cl00 - 1, body, sizeof body) == 200 &&
                  strstr(body, "cl=0") != NULL);
        CHECK("diff GET dup CL '0': host=0(!keepalive), web(check_get)=400, front=400",
              parse_host(dup0, OK_PARSE_WRITES | OK_PARSE_SERVICE, &hreq) == 0 && !hreq.keepalive_req &&
                  ok_http_parse(dup0, sizeof dup0 - 1, &wreq) == (int)(sizeof dup0 - 1) &&
                  ok_http_check_get(&wreq) == 400 &&
                  front_once(port, dup0, sizeof dup0 - 1, NULL, 0) == 400);
    }

    /* 7. Missing Host, leading CRLF, read-only web buffer, host HEAD error flag */
    {
        static const char nohost[] = "GET /nh HTTP/1.1\r\nConnection: close\r\n\r\n";
        static const char lead[] = "\r\nGET /lead HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nConnection: close\r\n\r\n";
        static const char web_in[] = "GET /ro?k=1 HTTP/1.1\r\nHost: a\r\nX-A:  v  \r\n\r\n";
        char web_buf[sizeof web_in];
        memcpy(web_buf, web_in, sizeof web_in);

        CHECK("diff missing Host on 1.1: host=400, web=ok, front=400",
              parse_host(nohost, 0, &hreq) == 400 &&
                  ok_http_parse(nohost, sizeof nohost - 1, &wreq) == (int)(sizeof nohost - 1) &&
                  front_once(port, nohost, sizeof nohost - 1, NULL, 0) == 400);
        CHECK("diff leading CRLF: host=400, web=-400, front=200 (ignored)",
              parse_host(lead, 0, &hreq) == 400 &&
                  ok_http_parse(lead, sizeof lead - 1, &wreq) == -400 &&
                  front_once(port, lead, sizeof lead - 1, NULL, 0) == 200);
        CHECK("diff web read-only: input buffer byte-identical after parse",
              ok_http_parse(web_buf, sizeof web_in - 1, &wreq) == (int)(sizeof web_in - 1) &&
                  memcmp(web_buf, web_in, sizeof web_in) == 0);
        CHECK("diff host HEAD early error preserves is_head=1",
              parse_host("HEAD / HTTP/1.0\r\n\r\n", 0, &hreq) == 505 && hreq.is_head == 1 &&
                  parse_host("HEAD / HTTP/1.1\r\nHost: 127.0.0.1:8080\rX\r\n\r\n", 0, &hreq) == 400 &&
                  hreq.is_head == 1);
    }

    /* 8. Header count caps across all three (host=64, web=64, front=100) + lifetimes */
    {
        char big[4096];
        size_t n;
        int i;

        /* 65 valid headers: host=431, web=-431, front=200 */
        n = (size_t)snprintf(big, sizeof big, "GET /h?k=1 HTTP/1.1\r\nHost: 127.0.0.1:8080\r\n");
        for (i = 0; i < 64; i++) n += (size_t)snprintf(big + n, sizeof big - n, "X-%d: v\r\n", i);
        n += (size_t)snprintf(big + n, sizeof big - n, "\r\n");
        CHECK("diff 65 headers: host=431, web=-431, front=200",
              parse_host(big, 0, &hreq) == 431 && ok_http_parse(big, n, &wreq) == -431 &&
                  front_once(port, big, n, body, sizeof body) == 200 &&
                  strstr(body, "path=/h query=k=1") != NULL);

        /* 101 valid headers: front=431 */
        n = (size_t)snprintf(big, sizeof big, "GET /h HTTP/1.1\r\nHost: 127.0.0.1:8080\r\n");
        for (i = 0; i < 100; i++) n += (size_t)snprintf(big + n, sizeof big - n, "X-%d: v\r\n", i);
        n += (size_t)snprintf(big + n, sizeof big - n, "\r\n");
        CHECK("diff 101 headers: front=431", front_once(port, big, n, NULL, 0) == 431);

        /* 9. Status-precedence compatibility regressions across host, web, front */
        /* Host: 65th header with valid name and DEL in value -> 431 (web -> -400; 64th with DEL -> 400; 65th no colon -> 400) */
        n = (size_t)snprintf(big, sizeof big, "GET /h HTTP/1.1\r\nHost: 127.0.0.1:8080\r\n");
        for (i = 0; i < 63; i++) n += (size_t)snprintf(big + n, sizeof big - n, "X-%d: v\r\n", i);
        n += (size_t)snprintf(big + n, sizeof big - n, "X-65: a\x7f" "b\r\n\r\n");
        CHECK("compat host/web: 65th valid-name header with DEL -> host=431, web=-400",
              parse_host(big, 0, &hreq) == 431 && ok_http_parse(big, n, &wreq) == -400);

        n = (size_t)snprintf(big, sizeof big, "GET /h HTTP/1.1\r\nHost: 127.0.0.1:8080\r\n");
        for (i = 0; i < 63; i++) n += (size_t)snprintf(big + n, sizeof big - n, "X-%d: v\r\n", i);
        n += (size_t)snprintf(big + n, sizeof big - n, "NoColon65\r\n\r\n");
        CHECK("compat host/web: 65th line missing colon -> host=400, web=-400",
              parse_host(big, 0, &hreq) == 400 && ok_http_parse(big, n, &wreq) == -400);

        n = (size_t)snprintf(big, sizeof big, "GET /h HTTP/1.1\r\nHost: 127.0.0.1:8080\r\n");
        for (i = 0; i < 62; i++) n += (size_t)snprintf(big + n, sizeof big - n, "X-%d: v\r\n", i);
        n += (size_t)snprintf(big + n, sizeof big - n, "X-64: a\x7f" "b\r\n\r\n");
        CHECK("compat host: 64th header with DEL still rejected with 400",
              parse_host(big, 0, &hreq) == 400);

        /* Host: 2049-byte visible target with no version/second space -> 414; 2048-byte -> 400 */
        n = (size_t)snprintf(big, sizeof big, "GET /");
        memset(big + n, 'a', OK_MAX_TARGET); /* 2049 visible bytes */
        n += OK_MAX_TARGET;
        n += (size_t)snprintf(big + n, sizeof big - n, "\r\nHost: 127.0.0.1:8080\r\n\r\n");
        CHECK("compat host: 2049-byte visible target with no version/SP -> 414",
              parse_host(big, 0, &hreq) == 414);

        n = (size_t)snprintf(big, sizeof big, "GET /");
        memset(big + n, 'a', OK_MAX_TARGET - 1); /* 2048 visible bytes */
        n += OK_MAX_TARGET - 1;
        n += (size_t)snprintf(big + n, sizeof big - n, "\r\nHost: 127.0.0.1:8080\r\n\r\n");
        CHECK("compat host: 2048-byte visible target with no version/SP -> 400",
              parse_host(big, 0, &hreq) == 400);

        /* Host: overlong target with early tab and valid version -> 400 (not 414) */
        n = (size_t)snprintf(big, sizeof big, "GET /a\t");
        memset(big + n, 'a', OK_MAX_TARGET);
        n += OK_MAX_TARGET;
        n += (size_t)snprintf(big + n, sizeof big - n, " HTTP/1.1\r\nHost: 127.0.0.1:8080\r\n\r\n");
        CHECK("compat host: overlong target with early tab and valid version -> 400",
              parse_host(big, 0, &hreq) == 400);

        /* Front: 101st line missing colon or with DEL in value -> 431 (while 100th -> 400) */
        n = (size_t)snprintf(big, sizeof big, "GET /h HTTP/1.1\r\nHost: 127.0.0.1:8080\r\n");
        for (i = 0; i < 99; i++) n += (size_t)snprintf(big + n, sizeof big - n, "X-%d: v\r\n", i);
        n += (size_t)snprintf(big + n, sizeof big - n, "NoColon101\r\n\r\n");
        CHECK("compat front: 101st line missing colon -> 431",
              front_once(port, big, n, NULL, 0) == 431);

        n = (size_t)snprintf(big, sizeof big, "GET /h HTTP/1.1\r\nHost: 127.0.0.1:8080\r\n");
        for (i = 0; i < 99; i++) n += (size_t)snprintf(big + n, sizeof big - n, "X-%d: v\r\n", i);
        n += (size_t)snprintf(big + n, sizeof big - n, "X-101: a\x7f" "b\r\n\r\n");
        CHECK("compat front: 101st line with DEL in value -> 431",
              front_once(port, big, n, NULL, 0) == 431);

        n = (size_t)snprintf(big, sizeof big, "GET /h HTTP/1.1\r\nHost: 127.0.0.1:8080\r\n");
        for (i = 0; i < 98; i++) n += (size_t)snprintf(big + n, sizeof big - n, "X-%d: v\r\n", i);
        n += (size_t)snprintf(big + n, sizeof big - n, "NoColon100\r\n\r\n");
        CHECK("compat front: 100th line missing colon still rejected with 400",
              front_once(port, big, n, NULL, 0) == 400);

        n = (size_t)snprintf(big, sizeof big, "GET /h HTTP/1.1\r\nHost: 127.0.0.1:8080\r\n");
        for (i = 0; i < 98; i++) n += (size_t)snprintf(big + n, sizeof big - n, "X-%d: v\r\n", i);
        n += (size_t)snprintf(big + n, sizeof big - n, "X-100: a\x7f" "b\r\n\r\n");
        CHECK("compat front: 100th line with DEL still rejected with 400",
              front_once(port, big, n, NULL, 0) == 400);

        /* Front: bare CR in target with HTTP/2.0 -> 505; with HTTP/1.1 -> 400 (host/web -> 400) */
        {
            static const char cr20[] = "GET /a\rb HTTP/2.0\r\nHost: 127.0.0.1:8080\r\n\r\n";
            static const char cr11[] = "GET /a\rb HTTP/1.1\r\nHost: 127.0.0.1:8080\r\n\r\n";
            CHECK("compat front: bare CR in target with HTTP/2.0 -> 505, with HTTP/1.1 -> 400",
                  front_once(port, cr20, sizeof cr20 - 1, NULL, 0) == 505 &&
                      front_once(port, cr11, sizeof cr11 - 1, NULL, 0) == 400 &&
                      parse_host(cr20, 0, &hreq) == 400 &&
                      ok_http_parse(cr20, sizeof cr20 - 1, &wreq) == -400);
        }

        /* Host obs-text parses cleanly in ok__parse_request_ex, rejected in ok_req_header */
        {
            char v[32];
            CHECK("diff host obs-text parsed then rejected by ok_req_header",
                  parse_host("GET /o?q=1 HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nX-Pad: \t a b \t\r\n"
                             "X-Obs: caf\xc3\xa9\r\n\r\n",
                             0, &hreq) == 0 &&
                      strcmp(hreq.path, "/o") == 0 && strcmp(hreq.query, "q=1") == 0 &&
                      ok_req_header(&hreq, "x-pad", v, sizeof v) == OK_PARAM_OK && strcmp(v, "a b") == 0 &&
                      ok_req_header(&hreq, "x-obs", v, sizeof v) == OK_PARAM_INVALID);
        }
    }

    ok_front_stop(front);
    CHECK("diff: front stops cleanly", pthread_join(th, &trc) == 0 && trc && *(int *)trc == 0);
    ok_front_free(front);
}

int main(void)
{
    test_common_predicates();
    test_common_scan_end();
    test_common_request_line_and_headers();
    test_common_content_length();
    test_preserved_differences();
    printf("%s %d checks, %d failed\n", g_fail ? "not ok" : "ok", g_run, g_fail);
    return g_fail ? 1 : 0;
}
