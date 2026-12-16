# OkCore host (milestone 1, v0.1.0)

OkCore is a small C11/POSIX static library (`libokcore.a`, public header
`<ok/ok.h>`) that lets a C program serve a local, read-only web UI: a table of
JSON routes and a table of embedded files, over HTTP/1.1 on `127.0.0.1`.
It links against libc only and runs on Linux; the code is written to work on macOS too.

This is a local development host. It is **not** a production web server: there is
no TLS, no auth, no request bodies, no keep-alive and no writes.

## Build contract

```
CFLAGS = -std=c11 -D_POSIX_C_SOURCE=200809L -Iinclude -Ibuild -Wall -Wextra -Wpedantic
src/*.c            -> each compiled separately -> build/libokcore.a
tools/embed.c      -> build/ok-embed (standalone, no library)
build/ok-embed /index.html=examples/hello/index.html /app.js=examples/hello/app.js \
               /app.css=examples/hello/app.css /ok/ok.css=web/ok.css /ok/ok.js=web/ok.js \
               > build/assets.h
examples/hello/main.c (+ build/assets.h) + libokcore.a -> build/hello
tests/test_host.c + libokcore.a -> test binary (uses only <ok/ok.h>)
sh tests/test_hello.sh build/hello      # needs curl (CURL=path overrides)
```

`src/ok_internal.h` is private. Nothing is generated except `build/assets.h`.

## Minimal app

```c
#include <ok/ok.h>
#include "assets.h"   /* from ok-embed */

static int status(const ok_request *req, ok_response *res, void *user) {
    ok_json_field f[] = { OK_JSON_BOOLEAN("ok", 1), OK_JSON_STR("version", OK_VERSION) };
    (void)req; (void)user;
    return ok_res_json(res, 200, f, OK_COUNTOF(f));
}

int main(void) {
    static const ok_route routes[] = { { "/api/status", status } };
    ok_config cfg = { 0 };                 /* port 0 = ephemeral */
    cfg.routes = routes;  cfg.route_count = OK_COUNTOF(routes);
    cfg.assets = ok_embedded_assets;  cfg.asset_count = OK_EMBEDDED_ASSET_COUNT;
    ok_app *app = ok_app_open(&cfg);       /* NULL + errno on failure */
    if (!app || ok_app_stop_on_signals(app)) return 1;
    printf("http://127.0.0.1:%u/\n", ok_app_port(app)); fflush(stdout);
    int rc = ok_app_run(app);              /* blocks until SIGINT/SIGTERM/ok_app_stop */
    ok_app_free(app);
    return rc ? 1 : 0;
}
```

## API summary

| Function | Notes |
|---|---|
| `ok_version()`, `OK_VERSION`, `OK_VERSION_MAJOR/MINOR/PATCH` | `"0.1.0"` |
| `ok_app_open(cfg)` | Validates config, binds `127.0.0.1:cfg->port`. NULL + `errno` (`EINVAL`, `EADDRINUSE`, `ENOMEM`, …). |
| `ok_app_port(app)` | Bound port. |
| `ok_app_run(app)` | Single-threaded poll loop. 0 after a graceful stop, -1 + `errno` on a fatal error. Run it once. |
| `ok_app_stop(app)` | Async-signal-safe and thread-safe: it only writes one byte to the app's self-pipe (no shared flag). Works from a handler, a signal handler, another thread, or before `run`. `app` must not be freed while a call is in progress. |
| `ok_app_stop_on_signals(app)` | SIGINT/SIGTERM → stop. One app per process (`EBUSY`); `ok_app_free` restores the old handlers. |
| `ok_app_free(app)` | Not while `run` is active. |
| `ok_req_method/path/query(req)` | `"GET"`/`"HEAD"`; raw path; raw query or `""`. |
| `ok_req_param(req, key, out, cap, &len)` / `ok_query_param(query, …)` | Form decoding (`+`→space, `%XX`) of keys (any length) and values, strict UTF-8, no NUL, duplicate key = invalid. Returns `OK_PARAM_OK`, `OK_PARAM_MISSING`, `OK_PARAM_INVALID`, `OK_PARAM_TOO_LONG` (more than `cap-1` bytes). |
| `ok_res_json(res, status, fields, n)` | Flat object of typed fields: `OK_JSON_STR`, `OK_JSON_NUM` (long long), `OK_JSON_BOOLEAN`, `OK_JSON_NIL`. |
| `ok_res_error(res, status, msg)` | `{"error":msg}`. |
| `ok_res_bytes(res, status, mime, data, len)` | Copies the body (≤ `OK_MAX_BODY`) and the mime (printable ASCII, < 128 bytes). |
| `ok_json_escape(dst, cap, src, len)` | snprintf-style; `(size_t)-1` on invalid UTF-8. |
| `ok_json_write(dst, cap, fields, n, &len)` | 0, or -1 with `EINVAL`/`ENOSPC`. |

Handlers have the type `int handler(const ok_request *, ok_response *, void *user)` and
return 0 after setting a response. A non-zero return, a missing response or a
failed setter (for example JSON larger than 16 KiB) produces
`500 {"error":"internal error"}`. Status must be 200–599, but not 204, 205 or 304.
The request and response objects are valid only during the call. Handlers run on the
loop thread and must not block.

Config (`ok_config`): `port` (0 = ephemeral, ≤ 65535), `routes`/`route_count`,
`assets`/`asset_count` (both arrays are **borrowed**; keep them alive), `user`,
`max_clients` (0 → 32, ≤ 1024), `timeout_ms` (0 → 5000, ≤ 60000). Route and asset
paths must start with `/` and contain only visible ASCII, without `?` or `#`. They
must also be unique. Asset `data` may be NULL only when `size` is 0.

## HTTP behaviour

* Dispatch: exact, case-sensitive match on the raw, undecoded path. Routes come first,
  then assets (`/` is served as `/index.html`), else `404 {"error":"not found"}`.
  The query is ignored for assets. Paths are never mapped to the filesystem.
* HEAD runs the GET handler and sends identical headers without a body. Error
  replies to HEAD also have no body, including those raised before the head is
  complete (400 bare LF, 414, 431, 408): a request that starts with `HEAD ` never
  gets one.
* Every response has `Content-Length`, `Connection: close`, `Cache-Control: no-store`,
  `X-Content-Type-Options: nosniff`, `Referrer-Policy: no-referrer` and
  `Cross-Origin-Resource-Policy: same-origin`. JSON is `application/json`. There are
  no CORS headers.
* Each connection carries exactly one request. After the response the server
  half-closes and drains the client for up to 1 s or 64 KiB, so a pipelined or
  unread tail cannot RST away the response. Pipelined extra requests are ignored.

| Condition | Status |
|---|---|
| Method other than GET/HEAD (valid token) | 405 + `Allow: GET, HEAD` |
| Bad method token, double space, bare CR/LF, NUL, obs-fold, space before `:`, control chars in values, non-origin-form target (`http://…`, `*`), `#` | 400 |
| Version not exactly `HTTP/1.1` (`HTTP/x.y` → 505, other → 400) | 505 / 400 |
| Missing or duplicate `Host`, duplicate `Origin` | 400 |
| `Host` not `127.0.0.1:PORT` or `localhost:PORT` (exact listener port; `:PORT` may be omitted only when bound to port 80) | 403 |
| `Origin` present but not `http://127.0.0.1:PORT` or `http://localhost:PORT` (same port rule) | 403 |
| `Transfer-Encoding` or `Content-Length` ≠ `0` (bodies refused) | 400 |
| Target > 2048 bytes, or request line not finished within 8 KiB | 414 |
| Head > 8 KiB or > 64 header lines | 431 |
| Partial request at timeout / silent connection at timeout | 408 / closed |
| More than `max_clients` connections | 503 with no body (`Content-Length: 0`), sent immediately |

Error bodies are `{"error":"…"}`. Host and Origin checks block DNS rebinding and
cross-site use of the API.

## Lifecycle, timeouts and shutdown

* Sockets are non-blocking and close-on-exec. One `poll(2)` loop handles every
  connection, so a slow client never blocks the others.
* `timeout_ms` applies to each phase separately: from accept to a complete request
  head (a fixed deadline that is not extended per byte), then again for writing the
  whole response. A large asset to a very slow reader is cut off at that deadline.
* Fd exhaustion (`EMFILE`) pauses `accept` for 100 ms instead of spinning.
* On stop, the listener closes at once, so new connects are refused. Connections
  without a complete request, including idle ones, close at once. Responses still
  being written get at most 1 s to finish. Then `ok_app_run` returns 0.
* A stop wins over all other work as soon as the loop sees it: if the wake-up
  arrives in the same `poll` batch as readable clients or a readable listener,
  nothing more is read or accepted. A stop from a handler is checked right after
  that handler, so later requests in the same batch are not served; the stopping
  handler's own response is still delivered.
* SIGPIPE is suppressed per send with `MSG_NOSIGNAL`. If a platform does not define
  it (some macOS SDKs under strict POSIX), `ok_app_run` ignores SIGPIPE for the whole
  process.

## Embedding assets (`ok-embed`)

`ok-embed /url/path=file …` writes a header with `static const ok_asset
ok_embedded_assets[]` and `OK_EMBEDDED_ASSET_COUNT`:

* Entries are sorted by URL path, so the output depends only on the given paths and
  file bytes. Argument order, timestamps and file names have no effect.
* Each entry has an explicit path, mime type and size. Every data array also gets a
  trailing `0x00` that is not counted in the size, so empty files work.
* URL paths must look like `/seg/seg` with segments of `[A-Za-z0-9._~-]`. Empty,
  `.` and `..` segments, duplicates and a bare `/` are rejected (pass `/index.html`).
  Files are limited to 64 MiB. Nothing is written to stdout on error, and the exit
  status is 2 for usage errors and 1 for I/O errors.
* The mime type comes from the URL extension, case-insensitive: html/htm, js/mjs,
  css, json, map, txt, svg, png, jpg/jpeg, gif, webp, ico, wasm, woff2. Text types
  get `; charset=utf-8`. Anything else is `application/octet-stream`.

## hello demo contract

`build/hello [--port N]` (N in 0..65535; any other argument → usage on stderr, exit 2).

* The first stdout line is exactly `http://127.0.0.1:PORT/`, flushed. Nothing else
  goes to stdout. On bind failure it prints a message to stderr and exits 1.
* `GET /api/hello?name=…` returns `{"message":"Hello, NAME!","version":"0.1.0"}`.
  `name` is form-decoded and must be valid UTF-8 of at most 80 bytes. If it is missing
  or empty, NAME is `World`. Too long → `400 {"error":"name too long"}`. Bad escape,
  invalid UTF-8, NUL or a duplicate `name` → `400 {"error":"invalid name"}`.
* `GET /api/status` returns `{"ok":true,"version":"0.1.0"}`.
* Embedded assets are served at `/` (`/index.html`), `/app.js`, `/app.css`, `/ok/ok.css`
  and `/ok/ok.js`.
* SIGINT/SIGTERM → graceful stop, exit 0.

## Tests

* `tests/test_host.c` (181 checks, about 1 s) covers:
  * JSON escaping and writing, and query and UTF-8 decoding (including keys over
    128 bytes, escaped and duplicated).
  * White-box Host/Origin parsing for a port-80 listener, without binding it (this
    part includes the private `src/ok_internal.h`).
  * Config validation, `EADDRINUSE`, signal registration rules, stop-before-run
    (also with a queued client and with a full wake pipe), stop from a handler
    (also with a second request in the same poll batch) and stop from several
    threads while running. Build it with `-fsanitize=thread` to check for races.
  * Every error status above, sent as raw sockets to forked servers.
  * HEAD semantics (including bodyless 400/403/414/431/505/408), binary and empty
    assets, pipelining and byte-at-a-time requests.
  * Idle timeout, 408, the bodyless `max_clients` 503 and slot recovery.
  * SIGTERM/SIGINT with idle and partial clients connected, and the port being
    released afterwards.
  * Isolation: two apps with separate routes, user pointers and Host checks.
  * On Linux, that the server cannot be reached via 127.0.0.2.
* `tests/test_hello.sh` (58 checks) starts its own `hello` instances and talks to them
  with `$CURL` (default `curl`, always `--noproxy '*'`):
  * The exact first stdout line and the API contract, including UTF-8, escaping, the
    80/81-byte boundary and invalid input.
  * Byte-exact asset comparisons against the source files, HEAD, 403/404/405/505, and
    20 parallel requests.
  * SIGTERM with a stalled client (needs curl telnet support), clean stdout and
    stderr, `--port`, port-in-use and bad arguments.
  * It cleans up its processes and temp dir on exit. Assets are compared with the
    source files next to the script, so it works from any directory.

## Limitations (by design for milestone 1)

* GET/HEAD only, with no request bodies, keep-alive, chunked encoding, ranges,
  ETags, compression or TLS. IPv4 loopback only; IPv6 `[::1]` is refused.
* One request per connection, handled by one synchronous thread. Handlers must be
  fast and non-blocking.
* Dynamic bodies are at most 16 KiB. JSON is flat objects only, with no
  nesting or arrays. Integers are `long long`; there are no floats.
* There is no percent-decoding or normalisation of paths, and query decoding covers
  form encoding only.
* `ok_app_stop_on_signals` covers one app per process. Other code that installs
  SIGINT/SIGTERM handlers afterwards takes precedence. Call it and `ok_app_free`
  while no other thread can deliver those signals to a handler mid-flight: the
  registration is a plain `sig_atomic_t` fd, not an atomic shared across threads.
* macOS: written for it (no `accept4`/`pipe2`/`epoll`, and a SIGPIPE fallback) but
  only tested on Linux (gcc 16, clang 23, ASan+UBSan).
