# OkCore embeddable HTTP (`ok/http.h`, since 0.5.0)

A sans-I/O HTTP/1.x request framework for programs that **own their sockets
and event loop** (a single-threaded `poll` loop, a WebSocket server, a LAN
service, a daemon with its own I/O layer). It is the part of a web server
that is the same everywhere: parse the request head as bytes arrive, apply
the request rules, route, serve static files safely, and write correct,
hardened answer heads and errors. Your program keeps the sockets, the timers,
the files and the protocol after an upgrade.

`ok_app` (`ok/ok.h`, [host.md](host.md)) is unchanged and unrelated: it owns
its own listener, threads and loop. Use `ok/http.h` when you cannot hand the
loop over.

| | |
| --- | --- |
| Files | `include/ok/http.h`, `src/ok_web.c`, `src/ok_http_head.h` (private request-head parser header; in `libokcore.a` and in the SDK) |
| Needs | a C11 compiler; `<stdbool.h> <stddef.h> <stdint.h> <string.h>` only |
| Does not | include OS headers, allocate, start threads, keep global state, read clocks |
| Prefix | `ok_http_*`, `OK_HTTP_*` (no clash with `ok.h`) |
| Version | `OK_HTTP_VERSION` = `OK_VERSION` of the release (`"0.6.0"`; the API is unchanged since 0.5.0) |
| License | MIT (`LICENSE`), keep it next to vendored copies |

Every function is reentrant; there is no shared state, so separate
connections (or threads, if you have them) need no locking.

## Getting the source

Link `libokcore.a` (it contains `ok_web.o`), or vendor the files into your
tree — `src/ok_web.c` (with its private sibling header `src/ok_http_head.h`,
shared with `src/ok_http.c` and `src/ok_front.c`) compiles as a single
translation unit with strict flags such as
`-std=c11 -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes
-Wmissing-prototypes -Wvla -Werror` (OkCore's `build/test_http_vendor` is built
exactly that way, without `ok.h`, `-pthread` or POSIX feature macros).

```sh
# from an OkCore checkout (offline):
make vendor-http DEST=/abs/path/to/yourapp/third_party/okcore
# or from a staged / fetched SDK (offline):
make -C /abs/okcore-sdk vendor-http DEST=/abs/path/to/yourapp/third_party/okcore
# later, in CI or before a refresh:
sh /abs/okcore-sdk/bin/ok-sdk vendor-check /abs/path/to/yourapp/third_party/okcore
```

`vendor-http` writes exactly:

```
DEST/include/ok/http.h
DEST/src/ok_web.c
DEST/src/ok_http_head.h
DEST/LICENSE
DEST/VERSION        # OK_HTTP_VERSION, e.g. 0.6.0
DEST/SHA256SUMS     # "hash  path" for the five files above (sha256sum -c compatible)
```

Other files in `DEST` (your own README, build glue) are left alone. A refresh
over an existing copy is refused if the vendored files no longer match
`DEST/SHA256SUMS` (a local patch) or if `DEST` has such files without a
`SHA256SUMS`; `FORCE=1` overwrites. From an SDK (`bin/ok-sdk`, `HOST`, `lib/` or
`SHA256SUMS` present), the SDK's own manifest must exist and verify first, and
the copied bytes must match it; an SDK without `SHA256SUMS` is refused, never
treated as a repo checkout. `vendor-check` requires `DEST/SHA256SUMS` to list
exactly the five files above, in that order, each with a well-formed hash, and
fails if any file is missing or the hash command fails. Without the tooling, copy the four files by hand and record
`sha256sum include/ok/http.h src/ok_web.c src/ok_http_head.h LICENSE`.

Build it into your program like any other source:

```make
CPPFLAGS += -Ithird_party/okcore/include
SRCS     += third_party/okcore/src/ok_web.c
```

## The loop

```c
#include <ok/http.h>

typedef struct conn {
    char in[OK_HTTP_MAX_HEAD];  /* the request head is never longer */
    size_t in_len;
    ok_http_parser parser;      /* ok_http_parser_init() when the connection opens */
    ok_http_out out;            /* { conn_write, conn } */
    int mode;                   /* yours: REQUEST, RESPOND, WAIT, WS, ... */
} conn;

static int conn_write(void *ctx, const void *data, size_t len)
{
    conn *c = ctx;
    return queue_append(c, data, len);   /* 0, or -1: then drop the connection */
}

/* after recv() appended bytes to c->in: */
size_t head;
switch (ok_http_serve(&site, &c->parser, &c->out, c->in, c->in_len, &head)) {
case OK_HTTP_NEED_MORE: break;                          /* wait for more bytes */
case OK_HTTP_DONE:      c->mode = RESPOND; break;       /* send the queue, then close */
case OK_HTTP_DEFERRED:  c->mode = WAIT; break;          /* a handler answers later */
case OK_HTTP_UPGRADED:  c->mode = WS;                   /* 101 is queued */
                        ws_input(c, c->in + head, c->in_len - head);  /* frames sent along */
                        break;
case OK_HTTP_FAILED:    drop(c); break;                 /* write() failed */
}
```

Timeouts stay yours: for a request that never completes, answer
`ok_http_respond_error(&c->out, 408, NULL, 0, true)` (or just close a
connection that never sent a byte). Every answer says `Connection: close`;
after `DONE`, stop reading, flush, shut down the write side and close.

`ok_http_serve` keeps only the scan position in `ok_http_parser`; the bytes
stay in your buffer, which must only grow (append) between calls. Without a
parser (`NULL`) each call rescans from the start, with the same results.
`ok_http_parse` / `ok_http_parser_feed` are the parser alone, and
`ok_http_dispatch` runs everything after parsing for a request you parsed
yourself.

## The site

```c
static const ok_http_route routes[] = {
    { "/ws",          0,              on_ws,      &server },
    { "/api/version", 0,              on_version, &server },
    { "/api/takes/",  OK_HTTP_PREFIX, on_take,    &server },
    { "/api/",        OK_HTTP_PREFIX, NULL,       NULL },   /* reserved: 404 */
};
static const ok_http_site site = {
    .routes = routes, .n_routes = sizeof routes / sizeof routes[0],
    .admit = host_policy,          /* e.g. Host / Origin; NULL admits all */
    .root = "/srv/app/web",        /* NULL: no static files */
    .index = NULL,                 /* "/" serves "/index.html" */
    .file = serve_file,            /* opens and streams; NULL: no static files */
    .user = &server,
};
```

Routes are tried in order; the first match wins. A route matches the raw,
undecoded path (no query) exactly, or as a prefix with `OK_HTTP_PREFIX`
(`"/api/"` matches `/api/` and `/api/x`, not `/api`). A route whose handler is
`NULL` reserves its namespace: the answer is `404` and nothing below it is
ever looked up as a file, even if such a file exists under the web root.

### Handlers

```c
static int on_version(ok_http_out *out, const ok_http_request *req, void *user)
{
    const char *json = "{\"version\":\"1.0\"}";
    return ok_http_respond(out, 200, "application/json", json, strlen(json), NULL, 0) == 0
               ? OK_HTTP_DONE : OK_HTTP_FAILED;
}
```

`out->ctx` is your connection; `user` is the route's pointer. Return:

| Return | Meaning |
| --- | --- |
| `OK_HTTP_DONE` | a complete answer was written (head, and body or a body you will stream) |
| `OK_HTTP_UPGRADED` | a 101 was written; the bytes after the head belong to the new protocol |
| `OK_HTTP_DEFERRED` | nothing written yet; you answer later with `ok_http_respond*` on the same `ok_http_out` (e.g. after a worker or a disk read finished) |
| `OK_HTTP_NEXT` | not mine: matching continues with the next route (write nothing first) |
| `400`..`599` | write nothing; OkCore answers with that error |

Writing nothing and returning `DONE`/`UPGRADED` (for example because a
response was refused, see below), or returning anything else, is answered
with `500`. Having written something and then returning `NEXT`, a status or
`DEFERRED` cannot be repaired and gives `OK_HTTP_FAILED`. The request (and the
strings in it, which point into your buffer) is valid only during the call;
copy what a deferred answer needs.

### Admission

`admit(req, user)` runs after a successful parse and before the method check;
return `0` to go on or a status (`403`) to refuse. That is the place for a
Host allow-list (DNS-rebinding defense) and, if every route needs it, an
Origin check. OkCore keeps `Host` and `Origin` exactly as received (minus
surrounding blanks) and has no opinion on them; a check that only matters for
one route (Origin on `/ws`) belongs in that route's handler.

### Static files

Anything no route took is a file request. `/` means `index` (default
`/index.html`); any other path must pass `ok_http_path_ok`: only
`A-Z a-z 0-9 . _ - /`, no empty segment (so no `//`, no trailing `/`), no
segment starting with `.` (so no `..`, no `.git`), no `%` escapes. Anything
else is `404` without calling you. The path is joined to `root` (trailing
`/` on `root` dropped, `"/"` kept) into a buffer of `OK_HTTP_MAX_FILE_PATH`
bytes (longer: `404`), and your callback gets that file name and its
Content-Type:

```c
static int serve_file(ok_http_out *out, const ok_http_request *req,
                      const char *file, const char *type, void *user)
{
    conn *c = out->ctx;
    /* check the type first: a directory opens but cannot be read, and a named
     * pipe would block the loop */
    if (!is_regular_file(file) || !open_for_streaming(c, file)) return 404;
    if (ok_http_respond_head(out, 200, type, c->file_size, NULL, 0) != 0) return OK_HTTP_FAILED;
    return OK_HTTP_DONE;             /* your loop streams c->file_size bytes */
}
```

Content types (`ok_http_content_type`): `.html` `.css` `.js` `.txt` with
`; charset=utf-8`, `.json` `application/json`, `.svg` `image/svg+xml`, `.png`,
`.ico` `image/x-icon`, `.woff2` `font/woff2`, anything else
`application/octet-stream` (so with `nosniff` a script must be `.js` to run).
`site.types` adds or overrides extensions (`{ ".webp", "image/webp" }`),
matched case-insensitively and consulted first.

## Wire contract

Request heads (`ok_http_parse`):

- request line + headers + empty line at most `OK_HTTP_MAX_HEAD` (8192) bytes
  and `OK_HTTP_MAX_HEADERS` (64) header lines, else `-431`;
- lines end with CR LF; a bare CR or LF, an empty request line, obsolete line
  folding, a header name that is not an RFC 9110 token, a value with a control
  character (HTAB allowed) or DEL, NUL anywhere: `-400`;
- `METHOD SP origin-form SP HTTP/1.x`, with exactly single spaces, a token
  method (any; the rules below refuse non-GET), a target starting with `/` and
  made of visible ASCII (no absolute-form, no `*`); `HTTP/` + digit `.` digit:
  another major version is `-505`, anything else `-400`; `1.0` gives
  `minor` 0, `1.1`..`1.9` give 1;
- the query is split off at the first `?` and ignored for routing;
- returns the head length; what follows is not looked at (it belongs to the
  upgraded protocol, or is ignored).

Order of decisions in `ok_http_serve`:

1. parse errors: `400`, `431`, `505` (with body);
2. `admit` (e.g. `403`);
3. method: anything but `GET` is `405` with `Allow: GET` (`HEAD` included);
4. no bodies (`ok_http_check_get`): any `Transfer-Encoding`, a `Content-Length`
   other than exactly `0`, or **more than one `Content-Length`** is `400` —
   bytes after the head could otherwise be taken for another request;
5. routes, then static files, then `404`.

A `HEAD` request refused in steps 2 or 3 gets the full head (with the
`Content-Length` the error body would have) and no body.

Every answer head (`ok_http_format_head`) is, in this order:

```
HTTP/1.1 <status> <reason>
Content-Type: <type>
Content-Length: <length>
Cache-Control: no-cache
Connection: close
X-Content-Type-Options: nosniff
X-Frame-Options: DENY
Cross-Origin-Resource-Policy: same-origin
<your fields, in order>
<empty line>
```

No CORS headers are ever sent. Errors are `text/plain; charset=utf-8` with the
body `<status> <reason>\n` (e.g. `404 Not Found\n`). Reasons are the RFC 9110
phrases (`ok_http_reason`), `Error` for unknown codes.

**No raw header text.** Extra headers are `ok_http_field { name, value }`
pairs: the name must be a token and not one OkCore writes itself
(`Content-Type`, `Content-Length`, `Cache-Control`, `Connection`, the three
security headers, `Transfer-Encoding`); the value may contain only visible
ASCII, SP and HTAB. A CR, LF, NUL or byte >= 0x7F anywhere, or a head longer
than `OK_HTTP_MAX_RESPONSE_HEAD` (4096) bytes, refuses the whole response:
nothing is written and the call returns `-1` (`out->error` is not set; it
latches only when your `write()` fails, after which nothing more is written).
`Upgrade` is allowed in ordinary answers (a `426` needs it).

## WebSocket upgrade

OkCore checks the handshake and writes the heads; computing
`Sec-WebSocket-Accept` (SHA-1 + base64) and the frames stay with you.

```c
static int on_ws(ok_http_out *out, const ok_http_request *req, void *user)
{
    ok_http_str key;
    char accept[29];
    if (!origin_ok(req, user)) return 403;
    int st = ok_http_ws_check(req, &key);         /* 0, 426 or 400 */
    if (st) return ok_http_ws_refuse(out, st) == 0 ? OK_HTTP_DONE : OK_HTTP_FAILED;
    if (too_many_clients(user)) return 503;
    my_ws_accept_key(key.s, key.len, accept);     /* cannot fail for a checked key */
    return ok_http_ws_respond(out, accept) == 0 ? OK_HTTP_UPGRADED : OK_HTTP_FAILED;
}
```

- `ok_http_ws_check`: `426` unless HTTP/1.1, an `Upgrade` token `websocket`, a
  `Connection` token `Upgrade` and exactly one `Sec-WebSocket-Version: 13`;
  then `400` unless exactly one `Sec-WebSocket-Key` that is the canonical
  base64 of 16 bytes (24 characters: 22 of the alphabet, the last of them `A`,
  `Q`, `g` or `w`, then `==`). Extensions and subprotocols are not looked at.
- `ok_http_ws_respond(out, accept)`: `HTTP/1.1 101 Switching Protocols`,
  `Upgrade: websocket`, `Connection: Upgrade`, `Sec-WebSocket-Accept: <accept>`
  and nothing else; `accept` must be 28 base64 characters.
- `ok_http_ws_refuse(out, 426)`: the `426` error plus `Upgrade: websocket` and
  `Sec-WebSocket-Version: 13`; other statuses are plain errors.
- `ok_http_respond_switch(out, protocol, fields, n)` is the generic 101.

After `OK_HTTP_UPGRADED`, `buf[head..len)` are the first bytes of the new
protocol (a client may send frames right behind the request).

## Coming from a hand-written server

| Hand-written | `ok/http.h` |
| --- | --- |
| `parse(buf, len, &req)` → head length / 0 / −status | `ok_http_parse` (same results), `ok_http_parser_feed` |
| `{const char *s; size_t len}` | `ok_http_str` |
| header count + first value, comma-token match | `ok_http_header`, `ok_http_has_token` |
| `eq`, `eq_nocase`, `starts_with` | `ok_http_eq`, `ok_http_eq_nocase`, `ok_http_starts_with` |
| method / body checks in the router | `ok_http_check_get`, or done by `ok_http_dispatch` |
| `if/else` chain on paths | `ok_http_route` table, `OK_HTTP_PREFIX`, `NULL` handler = reserved |
| safe path + root join + MIME | done by dispatch; your `file` callback opens and streams |
| `snprintf` of the answer head with a raw `extra` string | `ok_http_respond_head` + `ok_http_field` |
| error answer, HEAD without body | `ok_http_respond_error(out, st, fields, n, with_body)` |
| 101 / 426 heads | `ok_http_ws_respond`, `ok_http_ws_refuse` |

Limits are fixed (`OK_HTTP_MAX_HEAD` 8192, `OK_HTTP_MAX_HEADERS` 64,
`OK_HTTP_MAX_RESPONSE_HEAD` 4096, `OK_HTTP_MAX_FILE_PATH` 4096) and part of the
contract; a release that changes one says so.

## Tests

`tests/test_http_embed.c` (run by `make check` / `make test`, unit suite):
the parser on valid, malformed (every historical vector), incomplete and
size-limit heads, incremental feeding over every split, header helpers, the
GET/no-body rules, paths and content types, answer heads byte-compared with
the reference `snprintf` template, header-injection refusals and sink
failures, the upgrade checks (key rule compared with a strict base64 decoder
over a sweep and 200 000 random keys), dispatch order, exact/prefix/reserved
routes, the handler contract, static files and a seeded mutation fuzz
(incremental equals stateless; every complete head gets an answer). It is
built twice: `build/test_http_embed` against `libokcore.a`, and
`build/test_http_vendor` from only the vendored files with `-Werror`.
`tests/test_http_head.c` tests the shared private request-head parser
(`src/ok_http_head.h`) directly and verifies the preserved policy differences
across `ok_http.c`, `ok_web.c` and `ok_front.c`. The SDK
suite vendors the embeddable HTTP subset out of a fetched SDK and compiles
`src/ok_web.c` on its own.
