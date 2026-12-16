# OkCore host (v0.2.0)

OkCore is a small C11/POSIX static library (`libokcore.a`, public header
`<ok/ok.h>`) that lets a C program serve a local, read-only web UI: a table of
JSON routes and a table of embedded files, over HTTP/1.1 on `127.0.0.1`.
It needs only libc with POSIX threads (`-pthread`; on glibc ≥ 2.34 and musl
the threads live in libc itself) and runs on Linux; the code is written to work on
macOS too.

This is a local development host. It is **not** a production web server: there is
no TLS, no auth, no request bodies, no keep-alive and no writes.

## Build contract

```
CFLAGS = -std=c11 -D_POSIX_C_SOURCE=200809L -pthread -Iinclude -Ibuild -Wall -Wextra -Wpedantic
src/*.c            -> each compiled separately -> build/libokcore.a
every link of libokcore.a also passes -pthread
tools/embed.c      -> build/ok-embed (standalone, no library)
build/ok-embed /index.html=examples/hello/index.html /app.js=examples/hello/app.js \
               /app.css=examples/hello/app.css /ok/ok.css=web/ok.css /ok/ok.js=web/ok.js \
               > build/assets.h
examples/hello/main.c (+ build/assets.h) + libokcore.a -> build/hello
tests/test_host.c, tests/test_workers.c, tests/test_http_api.c + libokcore.a -> test binaries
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
| `ok_version()`, `OK_VERSION`, `OK_VERSION_MAJOR/MINOR/PATCH` | `"0.2.0"` |
| `ok_app_open(cfg)` | Validates config, binds `127.0.0.1:cfg->port`. NULL + `errno` (`EINVAL`, `EADDRINUSE`, `ENOMEM`, …). |
| `ok_app_port(app)` | Bound port. |
| `ok_app_run(app)` | One poll loop thread (plus `cfg.workers` handler threads, started here and joined before it returns). 0 after a graceful stop, -1 + `errno` on a fatal error (including `pthread_create` failure). Run it once. |
| `ok_app_stop(app)` | Async-signal-safe and thread-safe: it only writes one byte to the app's self-pipe (no shared flag). Works from a handler, a signal handler, another thread, or before `run`. `app` must not be freed while a call is in progress. |
| `ok_app_stop_on_signals(app)` | SIGINT/SIGTERM → stop. One app per process (`EBUSY`); `ok_app_free` restores the old handlers. |
| `ok_app_free(app)` | Not while `run` is active. |
| `ok_req_method/path/query(req)` | `"GET"`/`"HEAD"`; raw path; raw query or `""`. |
| `ok_req_param(req, key, out, cap, &len)` / `ok_query_param(query, …)` | Form decoding (`+`→space, `%XX`) of keys (any length) and values, strict UTF-8, no NUL, duplicate key = invalid. Returns `OK_PARAM_OK`, `OK_PARAM_MISSING`, `OK_PARAM_INVALID`, `OK_PARAM_TOO_LONG` (more than `cap-1` bytes). |
| `ok_req_header(req, name, out, cap)` | Request header value, see [Consumer headers and caching](#consumer-headers-and-caching). |
| `ok_res_cache(res, etag, immutable)` / `ok_res_not_modified(res, etag)` / `ok_res_header(res, name, value)` | ETag, cache policy, 304 and `X-` reply headers, see the same section. |
| `ok_res_json(res, status, fields, n)` | Flat object of typed fields: `OK_JSON_STR`, `OK_JSON_NUM` (long long), `OK_JSON_BOOLEAN`, `OK_JSON_NIL`. |
| `ok_res_error(res, status, msg)` | `{"error":msg}`. |
| `ok_res_bytes(res, status, mime, data, len)` | Copies the body (≤ `OK_MAX_BYTES` = 2 MiB, else `ENOSPC`) and the mime (printable ASCII, < 128 bytes). Bodies ≤ `OK_MAX_BODY` are stored inline as before; larger ones get a heap copy owned by the host (see below). |
| `ok_json_escape(dst, cap, src, len)` | snprintf-style; `(size_t)-1` on invalid UTF-8. |
| `ok_json_write(dst, cap, fields, n, &len)` | 0, or -1 with `EINVAL`/`ENOSPC`. |

Handlers have the type `int handler(const ok_request *, ok_response *, void *user)` and
return 0 after setting a response. A non-zero return, a missing response or a
failed setter (for example JSON larger than 16 KiB) produces
`500 {"error":"internal error"}`; if a setter failed for lack of reply memory
(`ENOBUFS`/`ENOMEM`, see below) and the handler then fails, it is
`503 {"error":"busy"}` instead. Status must be 200–599, but not 204, 205 or 304.
The last successful setter wins; a failed one leaves the previous response as it was.
The request and response objects are valid only during the call. With `workers = 0`
handlers run on the loop thread and must not block.

Config (`ok_config`): `port` (0 = ephemeral, ≤ 65535), `routes`/`route_count`,
`assets`/`asset_count` (both arrays are **borrowed**; keep them alive), `user`,
`max_clients` (0 → 32, ≤ 1024), `timeout_ms` (0 → 5000, ≤ 60000),
`workers` (0 = inline, default; 1..`OK_MAX_WORKERS` = 16 handler threads) and
`fallback` (NULL = 404). Both new fields are appended at the end, so a
zero-initialised 0.1 config keeps the 0.1 behaviour. Route and asset
paths must start with `/` and contain only visible ASCII, without `?` or `#`. They
must also be unique. Asset `data` may be NULL only when `size` is 0.

## Workers, fallback and large bodies (0.2)

**Fallback.** `cfg.fallback` is called for every GET/HEAD that passed all HTTP,
Host and Origin checks but matches no route and no asset. It receives the raw,
undecoded path (visible ASCII, no `?`/`#`, may contain `%XX`, `..`, `//`) and must
validate it itself, for example against an allow-list or a strict
`/thumb/<[a-z0-9.]+>` shape; never pass it to the filesystem unchecked. It
returns its own error status (such as `ok_res_error(res, 404, …)`) for anything it
does not serve. It runs exactly like a route handler (inline or on a worker).

**Workers.** With `workers = N` (1..16), `ok_app_run` starts N POSIX threads. Route
and fallback handlers run on them; the poll thread keeps doing all socket I/O,
parsing, asset replies and error replies, so a handler that blocks (running a CLI,
decoding an image) never delays static assets or other clients. Up to N handlers
run at once; further requests wait in a FIFO queue of at most 64 jobs, beyond
which the client immediately gets `503 {"error":"busy"}`. The connection limit
(`max_clients`) still applies to everything.

Thread-safety contract for handlers when `workers > 0`:

* Handlers run concurrently with each other (also the same handler) and with
  the loop. The `user` pointer is shared: the app must synchronise any state behind
  it. `req` and `res` belong to that one call on that one thread; do not keep them
  or hand them to other threads.
* All `ok_req_*`, `ok_res_*`, `ok_query_param` and `ok_json_*` functions are
  reentrant. `ok_app_stop` and `ok_app_port` may be called from a handler.
  `ok_app_run`, `ok_app_free` and `ok_app_stop_on_signals` must never be.
* Handlers may block, but **must bound their own run time**: set a finite deadline
  for every child process, pipe read or lock wait they do (for example
  `posix_spawn` + `poll` on its pipe with a timeout, then `kill` + `waitpid`). The host
  never cancels, kills or interrupts a handler thread, because forced thread
  cancellation would leak locks, memory and child processes. A connection that waits
  for a handler has no host timeout and is not watched for a client hang-up; it ends
  when the handler returns (the reply then fails fast if the client left) or at stop.
* Prefer `posix_spawn` over `fork` from a handler (other threads exist). All host
  file descriptors are close-on-exec; on Linux accepted sockets get it atomically
  (`accept4`), elsewhere there is a tiny window in which a concurrent `fork`+`exec`
  could inherit one client socket.
* Signals are not blocked in worker threads, so a blocking call in a handler may see
  `EINTR` when SIGINT/SIGTERM arrive (the OkCore signal handler uses `SA_RESTART`).
  The handler mask is otherwise that of the thread calling `ok_app_run`, which child
  processes inherit.

**Large bodies and reply memory.** `ok_res_bytes` copies up to `OK_MAX_BYTES`
(2 MiB). Up to `OK_MAX_BODY` (16 KiB) it uses the response's inline buffer exactly as
in 0.1; above that it allocates a heap copy that the host owns from then on. All heap
bodies of one app, whether in a handler's response, waiting for a slow client, or
being written, are counted against `OK_MAX_REPLY_MEMORY` (16 MiB, i.e. eight 2 MiB
replies). When that budget is used up, `ok_res_bytes` fails with `ENOBUFS` (and
`ENOMEM` if `malloc` fails), leaving the previous response untouched; a handler that
passes the failure on produces `503 {"error":"busy"}`. A heap body is freed, and its
budget returned, as soon as it is fully sent, and also when it is overwritten by
another setter, dropped for HEAD (headers still carry the full `Content-Length`),
discarded after a failed handler, or when its client disconnects, times out (the
normal `timeout_ms` write deadline), or is closed by stop. JSON stays limited to
`OK_MAX_BODY` (`ENOSPC`), as before. Memory per app is therefore bounded by about
`max_clients × 51 KiB` (a connection plus at most one handler job each, a job
carrying its own copy of the request headers) + 16 MiB (heap bodies).

## Consumer headers and caching

Four small functions let an app enforce its own request headers (for example
`X-OKDisk-Admin` or `Sec-Fetch-Site`), answer `If-None-Match` and send
cacheable, revision-tagged replies. This is not a header proxy: requests expose
only lookups by name, and replies only get a fixed cache policy, an ETag and a few
validated `X-` lines.

**`int ok_req_header(req, name, out, cap)`** copies one request header value into
`out[cap]` (always NUL-terminated; `""` unless it returns OK).

* `name` is matched ASCII case-insensitively and must be a valid HTTP token.
* Leading and trailing spaces/tabs are removed; inner ones are kept. An empty value
  is `OK_PARAM_OK` with `""`.
* `OK_PARAM_MISSING`: not sent. `OK_PARAM_INVALID`: bad arguments (NULL, `cap` 0,
  bad name), the header was sent **more than once** (in any case; lists split over
  several lines count too), or the value has a byte outside visible ASCII, SP and
  HTAB (obs-text). `OK_PARAM_TOO_LONG`: the value needs more than `cap-1` bytes.
* The request line, Host/Origin checks and other host guards run before any
  handler, exactly as before; `Host` and `Origin` can be read but are already valid.
* Inline handlers read the connection buffer directly; worker jobs carry their own
  copy of the header block, so the call is equally safe in both modes and on HEAD.
  If-None-Match matching (lists, `W/`, `*`) is up to the app.

**Reply metadata** belongs to the body it was set for: every successful
`ok_res_json`, `ok_res_error` or `ok_res_bytes` clears it, so an error that replaces a
cached body is sent with `no-store` and without ETag or `X-` lines. A failed call
of any of the four functions changes nothing and sets `errno`. Metadata is stored
inline in the response (no heap), so overwrites, failed handlers, HEAD, worker
completion and disconnects cannot leak it. Error replies the host makes itself
(400–505, busy, a failed handler's 500) never carry it.

* ETag values are passed **without quotes**: 1..`OK_MAX_ETAG` (96) bytes of
  `[A-Za-z0-9._~:+/=-]`, sent as a strong `ETag: "value"`. Anything else is `EINVAL`.
  This fits OkPhotos tags `t-<64 chars>-<int64>` (at most 87 bytes). The reply head
  buffer (1280 bytes) is checked at compile time against the worst case: longest
  status line, a 200-byte Content-Type, 20-digit length, immutable policy, a
  96-byte ETag, base headers, `Allow` and a full 384-byte extras block (≈1 KiB).
* **`int ok_res_cache(res, etag, immutable)`**: only after a successful body setter
  with status 200 (else `EINVAL`). `etag` may be NULL (no ETag). `immutable` = 1
  sends `Cache-Control: private, max-age=31536000, immutable`; 0 keeps
  `Cache-Control: no-store` (other values: `EINVAL`). Calling it again replaces
  both.
* **`int ok_res_not_modified(res, etag)`** replaces the response with
  `304 Not Modified`, `ETag: "etag"` and the same private immutable policy. A 304 has
  no `Content-Type`, no `Content-Length` and no body (any heap body is freed at once);
  the connection still closes after it. It clears earlier `X-` lines and
  `ok_res_cache` afterwards fails (not 200). `etag` is required.
* **`int ok_res_header(res, name, value)`**: only after a body setter or
  `ok_res_not_modified` (`EINVAL` before). `name` is `X-` followed by
  `[A-Za-z0-9-]+`, at most 64 bytes, and not `X-Content-Type-Options` (a host
  header); `value` is 1..128 printable ASCII bytes without leading or trailing space.
  `EINVAL` otherwise, `EEXIST` if that name (case-insensitive) is already set,
  `ENOSPC` beyond `OK_MAX_RES_HEADERS` (4) lines or 384 bytes of lines. Lines are
  sent after the host headers, in call order. Host headers (`Content-Type`,
  `Cache-Control`, `Connection`, …) can never be set or overridden.

```c
static int photo(const ok_request *req, ok_response *res, void *user) {
    char inm[80];
    if (ok_req_header(req, "If-None-Match", inm, sizeof inm) == OK_PARAM_OK &&
        strcmp(inm, "\"r42\"") == 0)
        return ok_res_not_modified(res, "r42") || ok_res_header(res, "X-OKPhotos-Rev", "42");
    if (ok_res_bytes(res, 200, "image/jpeg", data, len) != 0) return -1;
    return ok_res_cache(res, "r42", 1) || ok_res_header(res, "X-OKPhotos-Rev", "42");
}
```

## HTTP behaviour

* Dispatch: exact, case-sensitive match on the raw, undecoded path. Routes come first,
  then assets (`/` is served as `/index.html`), then `cfg.fallback` if set, else
  `404 {"error":"not found"}`.
  The query is ignored for assets. Paths are never mapped to the filesystem.
* HEAD runs the GET handler and sends identical headers without a body. Error
  replies to HEAD also have no body, including those raised before the head is
  complete (400 bare LF, 414, 431, 408): a request that starts with `HEAD ` never
  gets one.
* Every response has `Content-Length`, `Connection: close`, `Cache-Control: no-store`,
  `X-Content-Type-Options: nosniff`, `Referrer-Policy: no-referrer` and
  `Cross-Origin-Resource-Policy: same-origin`. JSON is `application/json`. There are
  no CORS headers. The only exceptions are handler replies that use `ok_res_cache`
  (private immutable `Cache-Control`, `ETag`) or `ok_res_not_modified` (304 without
  `Content-Type`/`Content-Length`), see above; assets always stay `no-store`.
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
| Worker queue full (64 waiting jobs), or a handler failed after `ENOBUFS`/`ENOMEM` from `ok_res_bytes` | 503 `{"error":"busy"}` |

Error bodies are `{"error":"…"}`. Host and Origin checks block DNS rebinding and
cross-site use of the API.

## Lifecycle, timeouts and shutdown

* Sockets are non-blocking and close-on-exec. One `poll(2)` loop handles every
  connection, so a slow client never blocks the others. With workers, a finished
  handler wakes the loop through a second internal pipe (not the stop pipe).
* `timeout_ms` applies to each phase separately: from accept to a complete request
  head (a fixed deadline that is not extended per byte), then again for writing the
  whole response. A large asset to a very slow reader is cut off at that deadline.
* Fd exhaustion (`EMFILE`) pauses `accept` for 100 ms instead of spinning.
* On stop, the listener closes at once, so new connects are refused. Connections
  without a complete request, including idle ones, close at once. Responses still
  being written get at most 1 s to finish. With workers, jobs still waiting in the
  queue are dropped (their clients are closed without a reply, the handler never
  runs) and jobs already running count as responses in flight: if the handler
  returns within that 1 s its reply is sent, otherwise its client is closed at the
  deadline and the result is discarded. `ok_app_run` then waits for every running
  handler to return (no forced cancellation; this is why handlers must bound their own
  time), joins all worker threads, frees every job and heap body, and returns 0.
  Nothing of the app runs after `ok_app_run` returns, so `user` may be freed then.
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
* `GET /api/hello?name=…` returns `{"message":"Hello, NAME!","version":"0.2.0"}`.
  `name` is form-decoded and must be valid UTF-8 of at most 80 bytes. If it is missing
  or empty, NAME is `World`. Too long → `400 {"error":"name too long"}`. Bad escape,
  invalid UTF-8, NUL or a duplicate `name` → `400 {"error":"invalid name"}`.
* `GET /api/status` returns `{"ok":true,"version":"0.2.0"}`.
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
* `tests/test_workers.c` (82 checks, about 9 s; servers run in-process on a thread so
  ASan/LSan and TSan see everything) covers, for inline and threaded modes:
  * White-box `ok_res_bytes`: inline vs heap at the 16 KiB boundary, budget
    accounting, `ENOBUFS`/`ENOSPC`/`EINVAL` leaving the previous response, sources
    aliasing the current body, and JSON/error overwrites freeing the heap.
  * Config bounds (`workers` ≤ 16), apps freed without running, stop before run.
  * Byte-exact binary bodies of 0, 1, 16 KiB, 16 KiB + 1, 64 KiB, 1 MiB + 3 and 2 MiB,
    and 2 MiB + 1 → 500; 20 × HEAD/failed/overwritten 2 MiB replies (a leak would show
    up as 503 because 20 × 2 MiB exceeds the budget).
  * Fallback precedence (route > asset > fallback), raw paths, HEAD, app-level
    400/404, method checks before fallback, and 404 without fallback.
  * A 1.2 s handler while assets, another route and a 64 KiB body are served in
    < 0.9 s; clients that disconnect while their 2 MiB job runs.
  * 16 simultaneous clients × 15 mixed requests, byte-exact, inline and with 4 workers.
  * 14 stalled 2 MiB readers: 8 held, 6 get 503 busy, assets still served, budget back
    after they leave; 80 requests behind one busy worker: 64 queued, 16 × 503.
  * Stop: a running job is delivered within the drain and queued jobs never start; a
    1.8 s handler outlives the 1 s drain (client closed at ~1 s, run waits for the
    handler); stop from a worker handler; 12 rounds of stop (also from several callers)
    while 6 clients hammer; stop with a stalled 2 MiB reply in flight.
* `tests/test_http_api.c` (90 checks, under 1 s; in-process servers like
  `test_workers.c`) covers the consumer header/caching API:
  * White-box `ok_req_header` on parsed requests: case-insensitive names, OWS
    trimming, empty values, missing, duplicates in any case, `cap` boundary,
    obs-text and bad arguments.
  * White-box setters: order rules, every rejected ETag/name/value, duplicates,
    the 4-line and 384-byte limits, metadata kept on failed setters and cleared by
    body setters, 304 freeing a heap body, the exact 304 head, and a worst-case
    head (200-byte type, 96-byte ETag, full extras) fitting the head buffer.
  * Raw HTTP, inline and with 2 workers, GET and HEAD: `X-OKDisk-Admin`,
    `Sec-Fetch-Site` and `If-None-Match` lookups; 200 with ETag, immutable policy
    and `X-OKPhotos-Rev` (small and 64 KiB heap bodies); a real-length 86-byte
    OkPhotos ETag as 200 and 304; 304 without
    Content-Type/Length or body; no-store with ETag; error overwrite, failed handler
    and 304-then-body all back to plain `no-store`; assets unchanged; Origin 403 and
    405 still enforced; 20 overwritten/HEAD 2 MiB cached replies without leaking
    the reply budget.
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

## Limitations (by design)

* GET/HEAD only, with no request bodies, keep-alive, chunked encoding, ranges,
  compression or TLS. ETag/304 exist only for handlers that set them; the host
  never evaluates `If-None-Match` itself and assets have no ETag. IPv4 loopback only; IPv6 `[::1]` is refused.
* One request per connection. Without workers, handlers run on the loop thread and
  must be fast and non-blocking. With workers they may block but must bound their own
  time; the host never cancels them, and stop waits for them.
* JSON bodies are at most 16 KiB and flat objects only, with no nesting or arrays.
  Integers are `long long`; there are no floats. Binary bodies are at most 2 MiB and
  are copied (no streaming, no zero-copy, no ranges); 16 MiB of such bodies per app
  at once.
* The worker count, the 64-job queue and the 16 MiB reply budget are fixed, not
  configurable; queued jobs are FIFO with no priorities.
* There is no percent-decoding or normalisation of paths, and query decoding covers
  form encoding only.
* `ok_app_stop_on_signals` covers one app per process. Other code that installs
  SIGINT/SIGTERM handlers afterwards takes precedence. Call it and `ok_app_free`
  while no other thread can deliver those signals to a handler mid-flight: the
  registration is a plain `sig_atomic_t` fd, not an atomic shared across threads.
* macOS: written for it (no `accept4`/`pipe2`/`epoll`, and a SIGPIPE fallback) but
  only tested on Linux (gcc 16, clang 23, ASan+UBSan).
