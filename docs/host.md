# OkCore host (v0.6.0)

OkCore is a small C11/POSIX static library (`libokcore.a`, public header
`<ok/ok.h>`) that lets a C program serve a local web UI: a table of
JSON routes and a table of embedded files, over HTTP/1.1 on `127.0.0.1`, plus
opt-in uploads, file downloads and server-sent events.
It needs only libc with POSIX threads (`-pthread`; on glibc ≥ 2.34, musl and
macOS/Darwin the threads live in libc/libSystem itself) and supports both Linux
and macOS (Darwin).

This is a local development host. It is **not** a production web server: there is
no TLS, no auth and no keep-alive. Request bodies, write methods and `OPTIONS` are
refused unless the app opts in with `cfg.write_handler` (see
[Transport](#transport-uploads-downloads-and-event-streams-opt-in)). A separate,
explicitly opted-in [service listener](#service-listener-opt-in) can serve a
dedicated file backend on another local IPv4 address; the default host never does.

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
tests/test_host.c, tests/test_workers.c, tests/test_http_api.c, tests/test_transfer.c,
tests/test_compat.c
                   + libokcore.a -> test binaries
sh tests/test_hello.sh build/hello      # needs curl (CURL=path overrides)
```

`src/ok_internal.h` and `src/ok_http_head.h` are private (`src/ok_http_head.h` is
the zero-allocation HTTP request-head parser shared with `src/ok_web.c` and
`src/ok_front.c`). Nothing is generated except `build/assets.h`.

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
| `ok_version()`, `OK_VERSION`, `OK_VERSION_MAJOR/MINOR/PATCH` | `"0.6.0"` |
| `ok_app_open(cfg)` | Validates config, binds `127.0.0.1:cfg->port` (a [service listener](#service-listener-opt-in) may bind `cfg->bind_ipv4` instead). NULL + `errno` (`EINVAL`, `EADDRINUSE`, `EADDRNOTAVAIL`, `ENOMEM`, …). |
| `ok_app_port(app)` | Bound port. |
| `ok_app_set_service_keepalive(app, enable)` | Opt-in bounded HTTP/1.1 connection reuse for service listeners (`#define OK_HAS_SERVICE_KEEPALIVE 1`, default off); call before `ok_app_run`. `0`, or `-1` + `EINVAL`/`EBUSY`. |
| `ok_app_run(app)` | One poll loop thread (plus `cfg.workers` handler threads, started here and joined before it returns). 0 after a graceful stop, -1 + `errno` on a fatal error (including `pthread_create` failure). Run it once. |
| `ok_app_stop(app)` | Async-signal-safe and thread-safe: it only writes one byte to the app's self-pipe (no shared flag). Works from a handler, a signal handler, another thread, or before `run`. `app` must not be freed while a call is in progress. |
| `ok_app_stop_on_signals(app)` | SIGINT/SIGTERM → stop. One app per process (`EBUSY`); `ok_app_free` restores the old handlers. |
| `ok_app_free(app)` | Not while `run` is active. |
| `ok_req_method/path/query(req)` | `"GET"`/`"HEAD"` (or the write method / `"OPTIONS"` in `write_handler`); raw path; raw query or `""`. |
| `ok_req_body_fd(req)` / `ok_req_body_size(req)` | Complete request body of a write request as a borrowed, rewindable, unlinked regular fd (-1 if empty); its exact size. See [Transport](#transport-uploads-downloads-and-event-streams-opt-in). |
| `ok_req_param(req, key, out, cap, &len)` / `ok_query_param(query, …)` | Form decoding (`+`→space, `%XX`) of keys (any length) and values, strict UTF-8, no NUL, duplicate key = invalid. Returns `OK_PARAM_OK`, `OK_PARAM_MISSING`, `OK_PARAM_INVALID`, `OK_PARAM_TOO_LONG` (more than `cap-1` bytes). |
| `ok_req_header(req, name, out, cap)` | Request header value, see [Consumer headers and caching](#consumer-headers-and-caching). |
| `ok_req_peer_ipv4(req)` | Numeric IPv4 peer from `accept(2)` (never from headers), `""` if unknown; valid until the handler returns (0.4.0, see [Service listener](#service-listener-opt-in)). |
| `ok_res_cache(res, etag, immutable)` / `ok_res_not_modified(res, etag)` / `ok_res_header(res, name, value)` | ETag, cache policy, 304 and `X-` / allowlisted standard reply headers, see the same section. |
| `ok_res_json(res, status, fields, n)` | Flat object of typed fields: `OK_JSON_STR`, `OK_JSON_NUM` (long long), `OK_JSON_BOOLEAN`, `OK_JSON_NIL`. |
| `ok_res_error(res, status, msg)` | `{"error":msg}`. |
| `ok_res_bytes(res, status, mime, data, len)` | Copies the body (≤ `OK_MAX_BYTES` = 2 MiB, else `ENOSPC`) and the mime (printable ASCII, < 128 bytes). Bodies ≤ `OK_MAX_BODY` are stored inline as before; larger ones get a heap copy owned by the host (see below). |
| `ok_res_empty(res, status)` | Empty body: 204 (no `Content-Type`/`Content-Length`) or any status allowed above (`Content-Length: 0`). |
| `ok_res_file(res, req, fd, mime)` | Streams a regular file of any size from a duplicate of `fd`; single `Range` → 206/416. |
| `ok_res_sse(res, read_fd)` | `text/event-stream` relayed from a pipe read end that another thread writes to. |
| `ok_res_stream(res, status, read_fd, length, mime)` | Fixed-length (`Content-Length`) async stream (200 or 206) from a pipe or `AF_UNIX` stream socket; guarded by `#define OK_HAS_RES_STREAM 1`. |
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
`workers` (0 = inline, default; 1..`OK_MAX_WORKERS` = 16 handler threads),
`fallback` (NULL = 404), `write_handler` (NULL = writes refused as before) and
`max_upload` (0 → `OK_DEFAULT_MAX_UPLOAD` = 32 MiB, ≤ `OK_MAX_UPLOAD` = 1 TiB on
64-bit / 1 GiB on 32-bit, also bounded by `size_t`/`off_t`,
else `EINVAL`; only used with `write_handler`) and `html_isolation` (0 = off,
default; 1 = CSP + COOP on HTML replies; 2/3 = strict CSP + COOP + `Date` on
every reply, see [HTML isolation](#html-isolation-opt-in); other values `EINVAL`), then `bind_ipv4` and `service_listener` (NULL / 0 =
the default host; see [Service listener](#service-listener-opt-in)). New fields are appended at the end,
so a zero-initialised 0.1 config keeps the 0.1 behaviour. Route and asset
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

**Workers.** With `workers = N` (1..16), `ok_app_run` starts N POSIX threads. Route,
fallback and write handlers run on them; the poll thread keeps doing all socket I/O
(including request bodies, file streaming and event-stream relaying),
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
`max_clients × 67 KiB` (a connection plus at most one handler job each, a job
carrying its own copy of the request headers) + 256 KiB (one shared streaming
buffer on the poll thread) + 16 MiB (heap bodies).

## Transport: uploads, downloads and event streams (opt-in)

Everything in this section is opt-in. With `write_handler == NULL` the host
behaves exactly as before: only GET/HEAD, `405` + `Allow: GET, HEAD` for other
methods (including `OPTIONS`), `400` for any body. GET/HEAD dispatch (routes, assets, fallback, HEAD)
is unchanged in both modes; bodies on GET/HEAD are always `400`.

### Write methods and request bodies

With `cfg.write_handler` set, `POST`, `PUT`, `PATCH`, `DELETE`, the WebDAV
methods `PROPFIND`, `PROPPATCH`, `MKCOL`, `COPY`, `MOVE`, `LOCK`, `UNLOCK`, and
`OPTIONS` on **any path** go to that one handler (never to routes, assets or the
fallback; it validates the raw path itself, like the fallback). `OPTIONS` follows
exactly the same rules as the write methods below (origin-form path only, so
`OPTIONS *` is `400`; a cross-site `Origin`/`Sec-Fetch-Site` is `403`, so CORS
preflights never reach it). The handler answers it itself, typically
`ok_res_empty(res, 200)` + `ok_res_header(res, "DAV", "1, 2")` +
`ok_res_header(res, "Allow", "…")`. Method names are case-sensitive; anything else
(`TRACE`, `post`, …) is `405` with an `Allow` that lists GET, HEAD, the write
methods and `OPTIONS`.

Before the handler runs, the host checks, in order:

1. The normal request-line, header, `Host` and `Origin` rules (a cross-site or
   `null` `Origin` is `403`, so a browser page from another origin, port or
   rebinding DNS name cannot write).
2. `Sec-Fetch-Site`, if sent (browsers send it), must be `same-origin` or `none`
   (direct navigation); `same-site`, `cross-site` or anything else is `403`.
   Requests without `Origin`/`Sec-Fetch-Site` (curl, scripts) are allowed, so an
   app that needs more (a token, `X-OKDisk-Admin`, a CSRF header) checks it with
   `ok_req_header` in the handler and replies `401`/`403` itself.
3. Body framing, strictly (RFC 9112), with no tolerance for anything two parsers
   could read differently: at most one `Content-Length` of 1–19 ASCII digits (no
   sign, list, spaces or hex), **or** exactly one `Transfer-Encoding: chunked`
   (case-insensitive); both together, duplicates or lists are `400`, other
   transfer codings `501`. Chunked bodies are parsed byte by byte: hex sizes of at
   most 16 digits, CRLF everywhere (a bare LF is `400`), and **no chunk extensions
   and no trailer fields** (both `400`). No framing, or `Content-Length: 0`, means
   an empty body.
4. Size: a `Content-Length` above `max_upload` is `413` at once, before a byte of
   the body is read (also with `Expect: 100-continue`, which then gets no `100`). A
   chunk whose size would push the total over `max_upload` is `413` as soon as its
   size line arrives. `Expect: 100-continue` (the only supported expectation;
   others are `417`) gets an interim `HTTP/1.1 100 Continue` before the body is
   read.

The poll thread reads the body through one shared 256 KiB buffer (bounded O(1)
memory regardless of `max_clients`, coalescing `Content-Length` and chunked
writes) and appends it to a **spool file**: an anonymous `O_TMPFILE` (mode
0600, never linked) in `$TMPDIR` (read once in `ok_app_open`; must be absolute),
else `/var/tmp`, else `/tmp`; where `O_TMPFILE` is not supported, a `mkostemp` file
that is unlinked at once. No directory usable → `500` (`503` when out of fds,
`507` when the disk is full). Disk use is bounded by connections × `max_upload`.

**The handler runs only after the complete body has arrived and passed framing
checks**, so it can never see a partial or truncated body:

* EOF before the end (Content-Length short, chunked without its final `0` chunk) →
  `400`; a reset → the connection is simply closed. Neither reaches the handler.
* Slow clients: from the end of the head, the body must keep arriving at
  ≥ 64 KiB of body bytes (chunk framing does not count) per `timeout_ms` window
  (each window that sees 64 KiB starts a new one; ≈ 13 KB/s at the default 5 s).
  Otherwise `408` and the spool is dropped. A trickling upload never blocks other
  clients.
* Bytes after the body (pipelining) are ignored, as for GET.

In the handler, `ok_req_body_fd(req)` is the spool positioned at offset 0 (or -1
for an empty body) and `ok_req_body_size(req)` its exact length. The fd is
**borrowed**: valid until the handler returns, regular, seekable (`read`, `pread`,
`lseek`, `fstat`, copying with `copy_file_range`/`sendfile` all work), and closed by
the host afterwards; never close it. With workers the job owns the spool, so a
client that leaves while the handler runs cannot invalidate it. Inline write
handlers (`workers = 0`) run on the poll thread like any inline handler: keep them
short, or use workers for anything that touches the disk heavily.

### Responses: `ok_res_empty`, `ok_res_file`, `ok_res_sse`, `ok_res_stream`

All four behave like the other setters (last successful call wins, a failed call
changes nothing, `ok_res_header` may follow) and work from inline, worker, route,
fallback and write handlers alike.

**`int ok_res_empty(res, status)`**: `204 No Content` without `Content-Type` or
`Content-Length`, or any status `ok_res_bytes` accepts with `Content-Length: 0` and
no `Content-Type` (for example `201` after a `PUT`). Other statuses: `EINVAL`.

**`int ok_res_file(res, req, fd, mime)`** streams a regular file of any size:

* `fd` must be a readable regular file (else `EINVAL`); it is duplicated
  close-on-exec, so the caller closes its own `fd` (immediately is fine). The size
  is taken at this call; bytes are read with `pread`, so the caller's file offset is
  never used or changed. If the file shrinks while it is sent, the connection is
  closed early (the client sees a short body, never wrong bytes for the length).
  `EMFILE`/`ENFILE`/`ENOMEM` from the duplicate mark the reply busy (a handler that
  then fails gets `503`).
* Replies carry `Accept-Ranges: bytes`. For GET and HEAD a `Range` header with
  **one** valid `bytes=` range is honoured: `first-last`, `first-` and `-suffix`,
  clamped to the file → `206 Partial Content` + `Content-Range: bytes a-b/size`;
  a range that starts at or after the end (or `-0`) → `416` with
  `Content-Range: bytes */size` and `{"error":"range not satisfiable"}`. On an empty
  file `first-` is `416` and a suffix range gets the (empty) `200`.
  Several ranges, invalid syntax, `first > last`, a duplicate `Range`, any
  `If-Range` (the host has no validator to compare), other methods or `req == NULL`
  → the full `200`. HEAD answers with the same headers and no body.
* `ok_res_cache` works on file replies (200 and 206), e.g. for an ETag.
* The poll thread streams it without holding a worker: small files are coalesced
  into the reply buffer with the headers; larger files use zero-copy `sendfile(2)`
  on Linux (with per-call `SIGPIPE` suppression and transparent fallback) and
  256 KiB `pread` + `sendmsg`/`send` chunks from the shared poll-thread
  buffer elsewhere (including macOS). Accepted sockets enable `TCP_NODELAY` where supported, and
  headers + static/heap bodies are coalesced via `sendmsg(2)`. Like uploads, the
  client must take ≥ 64 KiB per `timeout_ms` window, otherwise it is cut and the
  file closed. Progress is judged by what the client's TCP stack acknowledged
  (`SIOCOUTQ` on Linux, `SO_NWRITE` on macOS), not by `POLLOUT`, so a multi-megabyte
  kernel send buffer can neither cut a steady reader nor hide a stalled one for more
  than a window or two. A client that disconnects releases the file at once; on stop
  it gets the normal 1 s drain.

**`int ok_res_sse(res, read_fd)`** turns the reply into an event stream:

* `read_fd` is the read end of a pipe (or an `AF_UNIX` stream socket); anything
  else, or a write-only end, is `EINVAL`. The host duplicates it (close-on-exec) and
  sets `O_NONBLOCK`, which is shared with the caller's copy: **close your copy of the
  read end right after the call**. Keep the write end in a producer thread (or hand
  it to one) and write complete SSE frames (`id: …\ndata: …\n\n`) to it; the host
  relays the bytes verbatim, without parsing or buffering beyond one 17 KiB chunk.
  If several threads share one pipe, write each event with a single `write` of at
  most `PIPE_BUF` (4096) bytes so events cannot interleave.
* Reply: `200`, `Content-Type: text/event-stream`, `Cache-Control: no-store`, no
  `Content-Length`, `Connection: close` (the stream ends with the connection).
  HEAD gets the headers only. `ok_res_cache` is `EINVAL`; `X-` headers are allowed.
* The host reads the pipe only when everything read so far has been sent, so a slow
  client fills the pipe and the producer's `write` blocks (or returns `EAGAIN` if it
  made its end non-blocking): backpressure, never unbounded buffering. While data is
  backlogged the client must take ≥ 64 KiB per `timeout_ms` window, judged like file
  replies; a client that stops reading is cut. An idle stream has no deadline and
  costs no CPU (it waits in `poll`) and no worker (the handler returned long ago).
* The stream ends when the producer closes the write end (remaining data is sent,
  then the connection is closed normally), when the client disconnects (noticed even
  while idle; a client that half-closes its side with `shutdown(SHUT_WR)` counts as
  gone), when a stalled client is cut, or at stop (streams are closed at once, not
  drained). In every case the host closes its read end, so the producer's next
  `write` fails with **`EPIPE` — and raises `SIGPIPE`**: the app must ignore
  `SIGPIPE` (`signal(SIGPIPE, SIG_IGN)`), block it in producer threads (on Linux),
  set `fcntl(wfd, F_SETNOSIGPIPE, 1)` on the pipe write end (on macOS, where XNU
  delivers pipe `SIGPIPE` process-wide even when blocked on the writing thread),
  or use a `socketpair` with `MSG_NOSIGNAL` / `SO_NOSIGPIPE`. Producers must treat
  `EPIPE` as "client gone" and exit.
* At most `max_clients / 2` (at least 1) streams are open at once; a handler that
  returns a stream beyond that gets `503 {"error":"busy"}` (its pipe is closed), so
  long-lived streams cannot take every connection slot.

**`int ok_res_stream(res, status, read_fd, length, mime)`** (`#define OK_HAS_RES_STREAM 1`)
streams a fixed-length body asynchronously from a pipe or `AF_UNIX` `SOCK_STREAM` socketpair
(for verified/decrypted/virtual large reads that cannot use `ok_res_file` / `sendfile` on a
regular file):

* `status` must be `200` (any `unsigned long long` `length`, including `0` and `> 4 GiB`) or
  `206` (`length > 0`). `mime` is validated like `ok_res_file`. `read_fd` must be a readable
  pipe or `AF_UNIX` `SOCK_STREAM` socket (else `EINVAL`). It is duplicated close-on-exec and
  set `O_NONBLOCK` (shared with the caller's copy: **close your copy of `read_fd` right after
  the call**). `EMFILE`/`ENFILE`/`ENOMEM` from `dup` mark the reply busy (`503` if the handler
  then fails). Replacing the response, returning an error, `HEAD`, or `length == 0` closes the
  duplicated fd automatically.
* Framing and headers: emits ordinary `Content-Type: <mime>` and 64-bit
  `Content-Length: <length>` with **no** automatic `Range` parsing, `Accept-Ranges` or
  `Content-Range`. For `206`, add `Content-Range` via `ok_res_header` (validated against
  `length`); `Accept-Ranges` (`bytes` or `none`), `ok_res_cache` (200 and 206), and all other
  `ok_res_header` headers work normally. For `HEAD`, headers are sent and `read_fd` is closed
  without reading any body bytes.
* Pumping and backpressure: the poll thread pumps up to 2 MiB per turn without blocking a
  handler or worker — using zero-copy `splice(2)` with per-call `SIGPIPE` suppression on
  Linux pipes (disambiguating `EAGAIN` via `FIONREAD` so neither full socket nor empty pipe
  busy-loops) and bounded `read`/`send` through the connection's existing `out` buffer
  elsewhere (`AF_UNIX` socketpairs, non-Linux). No extra per-connection heap buffer is
  allocated; a slow client exerts backpressure through the pipe/socketpair buffer.
* Exact framing and lifecycle:
  * **Short stream** (producer hits EOF before `length` bytes): the connection is aborted
    immediately so the client observes a truncated response (`< Content-Length`).
  * **Excess bytes** (producer writes past `length`): the host never reads or sends past
    `length`, closes its duplicated `read_fd` as soon as `length` bytes have been consumed
    (signalling `EPIPE` to a producer that writes more), and ends the HTTP response cleanly.
  * **Cancellation, timeouts and shutdown**: both a stalled client and a stalled producer are
    cut if fewer than 64 KiB of progress occur per `timeout_ms` window (judged via `SIOCOUTQ`
    on Linux / `SO_NWRITE` on macOS, like `ok_res_file`). Client disconnect is detected promptly
    (including while waiting on the producer; legitimate client `shutdown(SHUT_WR)` half-closes
    are preserved on both Linux and macOS); on `ok_app_stop` active streams get the normal 1 s
    drain window. In every case the host closes its duplicated `read_fd`, so the producer sees
    `EPIPE` (ignore `SIGPIPE`, set `F_SETNOSIGPIPE` on macOS pipes, or use a `socketpair` with
    `MSG_NOSIGNAL`/`SO_NOSIGPIPE`). Bounded by `max_clients`.

```c
static int verified_get(const ok_request *req, ok_response *res, void *user) {
    int p[2];
    if (pipe(p) != 0) return -1;
    if (ok_res_stream(res, 206, p[0], range_len, "application/octet-stream") != 0) {
        close(p[0]); close(p[1]); return -1;
    }
    close(p[0]);
    char cr[96];
    snprintf(cr, sizeof cr, "bytes %llu-%llu/%llu", first, first + range_len - 1, total);
    if (ok_res_header(res, "Content-Range", cr) != 0 ||
        ok_res_header(res, "Accept-Ranges", "bytes") != 0 ||
        ok_res_cache(res, etag, 1) != 0) {
        close(p[1]); return -1;
    }
    if (strcmp(ok_req_method(req), "HEAD") == 0) { close(p[1]); return 0; }
    start_verified_reader(p[1], first, range_len); /* writes range_len bytes, exits on EPIPE */
    return 0;
}
```

```c
static int put(const ok_request *req, ok_response *res, void *user) {  /* cfg.write_handler */
    char tok[64];
    if (ok_req_header(req, "X-OKDisk-Admin", tok, sizeof tok) != OK_PARAM_OK || strcmp(tok, "1"))
        return ok_res_error(res, 403, "forbidden");
    if (strcmp(ok_req_method(req), "PUT") != 0) return ok_res_error(res, 405, "use PUT");
    int fd = ok_req_body_fd(req);                 /* complete body, or -1 if empty */
    size_t n = ok_req_body_size(req);
    /* ... validate ok_req_path(req), copy n bytes from fd to the destination ... */
    return ok_res_empty(res, 204);
}

static int events(const ok_request *req, ok_response *res, void *user) {  /* GET route */
    int p[2];
    if (pipe(p) != 0) return -1;
    if (ok_res_sse(res, p[0]) != 0) { close(p[0]); close(p[1]); return -1; }
    close(p[0]);
    start_producer(p[1]);   /* app thread: write(p[1], "data: hi\n\n", 10) ...; close(p[1]) on EPIPE/end */
    return 0;
}
```

## Service listener (opt-in)

A **separate** `ok_app` can serve one dedicated read/write file backend (for
example a WebDAV-style handler) to non-browser file clients on a selected local
IPv4 address. It is off by default and changes nothing about the default host,
which keeps binding `127.0.0.1` with all of its Host/Origin/method guards. It is
still a local tool, not a production server: no TLS, no authentication and no
keep-alive are added, and exposing it beyond a trusted local network is out of scope.

```c
ok_config svc = {0};
svc.write_handler = files_backend;       /* required: the only handler */
svc.service_listener = OK_SERVICE_FILES; /* 1; OK_SERVICE_BROWSER = 2 */
svc.bind_ipv4 = "127.0.0.1";             /* NULL = 127.0.0.1; or one LAN address */
svc.max_upload = 64 << 20;
ok_app *files = ok_app_open(&svc);       /* run next to the normal UI app */
```

Config rules (`EINVAL` otherwise):

* `service_listener` is `OK_SERVICE_OFF` (0, default), `OK_SERVICE_FILES` (1) or
  `OK_SERVICE_BROWSER` (2). Non-zero needs `write_handler` and **no** `routes`,
  `assets` or `fallback`: static assets are never served through this mode.
* `bind_ipv4` is allowed only with `service_listener`. It must be a numeric
  dotted quad (four decimal octets, no leading zeros, spaces, ports, masks or
  short forms) of a unicast address: `0.0.0.0/8` (including the wildcard),
  multicast `224/4`, reserved `240/4` and broadcast are refused, so it can only
  ever bind one specific address. An address that does not belong to this host
  fails in `bind(2)` (`EADDRNOTAVAIL`). NULL means `127.0.0.1`. The string is
  borrowed only during `ok_app_open`.

Request policy on a service listener (everything else, including framing,
timeouts, limits and shutdown, is exactly as for `write_handler` above):

* **Every** accepted request goes to `write_handler`: `GET` and `HEAD` (HEAD
  drops the body as usual; `ok_res_file` honours `Range`) and every write method:
  `POST`, `PUT`, `PATCH`, `DELETE`, `PROPFIND`, `PROPPATCH`, `MKCOL`, `COPY`,
  `MOVE`, `LOCK`, `UNLOCK`, `OPTIONS` (since 0.4.0 `POST`/`PATCH` too, because
  file APIs such as `/_okdisk/v1` and `/v1` write with them). Everything else
  (`TRACE`, `CONNECT`, `post`, unknown tokens) is `405` with the same `Allow` as
  the default host with writes: `GET, HEAD, POST, PUT, PATCH, DELETE, PROPFIND,
  PROPPATCH, MKCOL, COPY, MOVE, LOCK, UNLOCK, OPTIONS`. `POST`/`PATCH` get
  exactly the guards of the other write methods (framing, `Expect`,
  `max_upload`, browser markers, `Sec-Fetch-Site`, duplicated headers); only the
  partial-`PUT` rule is `PUT`-specific. Because a plain HTML form can `POST`
  cross-origin, `OK_SERVICE_FILES` (which refuses any `Origin`) is the right mode
  for non-browser clients; with `OK_SERVICE_BROWSER` the handler must check
  `Origin` on every `POST`/`PATCH`.
* **Peer address.** `ok_req_peer_ipv4(req)` returns the numeric IPv4 address
  (`"a.b.c.d"`) of the TCP peer as returned by `accept(2)` on the listening
  socket. It is never derived from headers: `Forwarded`, `X-Forwarded-For`,
  `X-Real-IP` and the like are ordinary headers the host ignores. It is `""` if
  unknown (or `req` is NULL), never NULL, and it stays valid until the handler
  returns, inline or on a worker (a worker job carries its own copy, so it
  survives the client disconnecting mid-handler); copy it to keep it longer. A
  backend can use it for a per-peer allow-list next to its Host policy. It works
  on the default host too (always a loopback address there).
* **Host and Origin are the backend's policy.** The host does not compare them
  with the bound address or port; it requires exactly one `Host` and at most one
  `Origin`, checks only that they are unambiguous (`host` = `[` IPv6 literal `]`
  or `[A-Za-z0-9._~-]+`, optional `:port` of 1–5 digits ≤ 65535, ≤ 261 bytes, no
  userinfo, percent-escapes or empty port; `Origin` = `null` or
  `http(s)://` + the same), and returns `400` otherwise. Both stay available
  verbatim through `ok_req_header(req, "Host" / "Origin", …)`. The handler
  **must** compare `Host` with the exact authorities it serves (and refuse
  others, e.g. with `421`), which is what stops DNS-rebinding pages.
* **No browser pass-through by default.** With `OK_SERVICE_FILES`, any `Origin`
  or `Sec-Fetch-*` header is `403` before the handler. `OK_SERVICE_BROWSER`
  passes them to the handler, which then owns the Origin check; even there a
  write method with `Sec-Fetch-Site` other than `same-origin`/`none` stays `403`.
  Browsers that send neither header cannot be told apart from file clients, so
  the handler's Host check remains the real guard.
* **Ambiguous requests are `400`:** a second line of `Destination`, `Depth`,
  `Overwrite`, `If`, `Lock-Token`, `Timeout`, `Range`, `If-Range`, `If-Match`,
  `If-None-Match`, `If-Modified-Since`, `If-Unmodified-Since`, `Content-Type`,
  `Content-Range` or `Authorization` (on top of the framing rules above), and a
  `PUT` with `Content-Range` (partial PUT, RFC 9110 §14.5). Absolute-form and
  `*` targets stay `400`.
* Request bodies: `Content-Length` or `Transfer-Encoding: chunked` (the usual
  DAV `PUT` framing of file clients), `Expect: 100-continue` (interim `100`
  only once a body is actually going to be read; an oversized `Content-Length`
  is `413` without it), `max_upload` per request, empty chunked bodies (fd -1,
  size 0), interrupted bodies (`400` on EOF, close on reset) and slow bodies
  (`408`), with the spool always closed and never linked — exactly the
  transport rules above.
* Replies carry up to 16 `ok_res_header` lines / 8192 bytes of DAV metadata.

### Opt-in service keep-alive (`OK_HAS_SERVICE_KEEPALIVE`)

By default, even on a service listener, OkCore sends `Connection: close` and
closes every connection after one request. A service listener may opt in to
bounded HTTP/1.1 connection reuse before `ok_app_run` without changing
`ok_config` ABI:

```c
#ifdef OK_HAS_SERVICE_KEEPALIVE
if (ok_app_set_service_keepalive(files, 1) != 0) /* EINVAL or EBUSY */ ...
#endif
```

* Only valid on `cfg.service_listener != OK_SERVICE_OFF` before `ok_app_run`
  starts (`EINVAL` on the default host or invalid `enable`; `EBUSY` once started
  or stopped). Default host listeners never reuse connections.
* Eligibility is decided **before** response head serialization (`Connection: close`
  is omitted only when eligible) and rearms only on regular `C_WRITE` completion:
  * **Eligible requests**: HTTP/1.1 `GET`, `HEAD`, `PROPFIND`, `POST` and `PUT`
    with exact framing (`OK_BODY_NONE` or single `Content-Length`), no
    `Transfer-Encoding` (never chunked), no `Expect`, no `Upgrade`, no
    `Proxy-Connection`/`TE`/`Trailer`, no `Connection: close` or unknown
    `Connection` tokens, no duplicate `Content-Length`, no read-ahead/pipelining
    bytes, and no peer half-close (`SHUT_WR`).
  * **Eligible responses**: `2xx` (e.g. `200`, `201`, `204`, `206`, `207`) and
    `304` regular body (`ok_res_json`/`ok_res_bytes`/`ok_res_empty`/`ok_res_not_modified`)
    or regular file (`ok_res_file`) replies. Errors (`4xx`/`5xx`, including
    `416`), `ok_res_sse`, `ok_res_stream` and responses while stopping always
    send `Connection: close` and never rearm.
* On rearm, all response ownership (heap body/budget, file/spool fds) is
  released, per-request state and fd sentinels are reset, and only the socket,
  accepted peer IPv4 and request counter are preserved. Every subsequent request
  is freshly parsed and authorized with a fresh `timeout_ms` header deadline.
* **Bounds**: idle connections expire silently after at most
  `min(timeout_ms, OK_KEEPALIVE_IDLE_MS)` (5 s), at most
  `max(1, max_clients / 2)` connections may sit idle at once (and the oldest
  idle connection is evicted if `max_clients` is reached by a new accept), and
  each connection serves at most `OK_KEEPALIVE_MAX_REQUESTS` (128) requests
  (the final request sends `Connection: close`). On `ok_app_stop`, idle
  connections close immediately and active writes never rearm.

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
  buffer (9344 bytes) is checked at compile time against the worst case: longest
  status line, a 200-byte Content-Type, 20-digit length, immutable policy, a
  96-byte ETag, base headers, `Allow`, CSP + COOP and a full 8192-byte extras block.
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
  `ok_res_not_modified` (`EINVAL` before). `name` is either `X-` followed by
  `[A-Za-z0-9-]+`, at most 64 bytes, and not `X-Content-Type-Options` (a host
  header), or exactly one of the standard headers `DAV`, `Allow`, `Last-Modified`,
  `Content-Location`, `Location`, `Lock-Token`, `Retry-After`, `ETag`,
  `Content-Disposition`, `Content-Range`, `Accept-Ranges` (matched
  case-insensitively, sent in that spelling).
  `value` is 1..`OK_MAX_RES_HEADER_VALUE` (1024) printable ASCII bytes (no CR,
  LF, tab, other controls or non-ASCII) without leading or trailing space; an
  `ETag` value must be a quoted entity-tag (`"r42"` or `W/"r42"`);
  `Content-Range` is allowed only on non-file `206` (`bytes first-last/total` or
  `bytes first-last/*` matching the response length) and `416` (`bytes */total`)
  replies; `Accept-Ranges` is allowed only on non-file replies with value `bytes`
  or `none` (`EEXIST` on `ok_res_file` or a host-emitted `Content-Range`).
  `EINVAL` otherwise, `EEXIST` if that name (case-insensitive) is already set, `ENOSPC`
  beyond `OK_MAX_RES_HEADERS` (16) lines or `OK_MAX_RES_HEADER_BYTES` (8192)
  bytes of `Name: value` CRLF lines (standard and `X-` lines share both limits;
  0.3.0 had 4 lines, 128-byte values and 384 bytes, enlarged for DAV metadata
  such as long `Content-Location`, `Lock-Token` and `Allow` lines). Values are
  validated when set and copied into the head verbatim, so they can never add
  or split a header line. Lines are
  sent after the host headers, in call order. Framing and host headers
  (`Content-Length`, `Transfer-Encoding`, `Content-Type`,
  `Cache-Control`, `Connection`, `Set-Cookie`, …) can never be set or overridden.
  Conflicts are refused rather than merged: `ETag` is `EEXIST` after
  `ok_res_cache(res, tag, …)` or `ok_res_not_modified` (they already send one),
  and `ok_res_cache` with a non-NULL tag is `EEXIST` after an `ETag` line
  (`ok_res_cache(res, NULL, 1)` still sets the immutable policy). A handler's own
  `Allow` on a 405 replaces the host's `Allow` line, so there is only ever one.

```c
static int photo(const ok_request *req, ok_response *res, void *user) {
    char inm[80];
    if (ok_req_header(req, "If-None-Match", inm, sizeof inm) == OK_PARAM_OK &&
        strcmp(inm, "\"r42\"") == 0)
        return ok_res_not_modified(res, "r42") || ok_res_header(res, "X-OKPhotos-Rev", "42");
    if (ok_res_bytes(res, 200, "image/jpeg", data, len) != 0) return -1;
    return ok_res_cache(res, "r42", 1) || ok_res_header(res, "X-OKPhotos-Rev", "42");
}

static int dav(const ok_request *req, ok_response *res, void *user) {  /* cfg.write_handler */
    if (strcmp(ok_req_method(req), "OPTIONS") == 0)
        return ok_res_empty(res, 200) || ok_res_header(res, "DAV", "1, 2") ||
               ok_res_header(res, "Allow", "GET, HEAD, OPTIONS, PROPFIND, PUT, DELETE");
    if (strcmp(ok_req_method(req), "PUT") == 0)  /* after storing the body */
        return ok_res_empty(res, 201) || ok_res_header(res, "Location", ok_req_path(req)) ||
               ok_res_header(res, "ETag", "\"v7\"");
    return ok_res_error(res, 405, "method not allowed") ||
           ok_res_header(res, "Allow", "GET, HEAD, OPTIONS, PROPFIND, PUT, DELETE");
}
```

### HTML isolation (opt-in)

`cfg.html_isolation = 1` adds two headers to every reply whose `Content-Type` is
`text/html` (any case, with or without parameters) — embedded assets and
handler replies alike, GET and HEAD:

```
Content-Security-Policy: default-src 'self'; object-src 'none'; base-uri 'self'; form-action 'self'; frame-ancestors 'self'
Cross-Origin-Opener-Policy: same-origin
```

Each is added only if the reply does not already carry it (`ok_res_header` cannot
set either today, so in practice both are always added). Other types, 204/304 and
host error replies are unchanged. The policy blocks inline `<script>`/`<style>`,
`style=` attributes, `eval` and every cross-origin load, so pages must keep
scripts and styles in same-origin files (as `examples/hello` does). The default
(0) sends neither header; values other than 0..3 make `ok_app_open` fail with
`EINVAL`.

```c
ok_config cfg = { .assets = assets, .asset_count = OK_COUNTOF(assets), .html_isolation = 1 };
```

#### Strict modes (0.4.1, same ABI)

Two named values of the same `int` field (`OK_HTML_POLICY_OFF` = 0 and
`OK_HTML_POLICY_HTML` = 1 name the existing modes) put one fixed policy on
**every** reply: any `Content-Type`, any status, embedded assets, handler
replies, 204/304, event streams and host errors (400/403/404/405/408/413/414/
431/500/503/505, including the 503 sent to connections over `max_clients`):

| Mode | `Content-Security-Policy` |
|---|---|
| `OK_HTML_POLICY_BLOB` (2) | `default-src 'none'; script-src 'self'; style-src 'self'; font-src 'self'; connect-src 'self'; img-src 'self' blob:; form-action 'none'; frame-ancestors 'none'; base-uri 'none'` |
| `OK_HTML_POLICY_FORM` (3) | `default-src 'none'; script-src 'self'; style-src 'self'; font-src 'self'; connect-src 'self'; img-src 'self'; form-action 'self'; frame-ancestors 'none'; base-uri 'none'` |

plus, in both modes:

```
Cross-Origin-Opener-Policy: same-origin
Date: Wed, 16 Dec 2026 10:00:00 GMT
```

next to the headers every reply already has (`X-Content-Type-Options: nosniff`,
`Referrer-Policy: no-referrer`, `Cross-Origin-Resource-Policy: same-origin`,
`Connection: close`). Each header appears exactly once: handlers cannot set
`Content-Security-Policy`, `Cross-Origin-Opener-Policy`, `Date` or the base
headers through `ok_res_header` (`EINVAL`). `Date` is the RFC 9110 IMF-fixdate
in UTC, built from fixed English day/month names (never the C locale or
`TZ`); it is omitted only if the system clock is unusable (before 1970 or past
9999). Modes 0 and 1 send no `Date`. Nothing else changes: `Connection: close`,
one request per connection, the request checks and the 1xx `100 Continue`
interim line (no headers) stay as they are. Pages must load scripts, styles,
fonts and images from same-origin files (BLOB also allows `blob:` images),
may only `fetch` the same origin, and cannot be framed; BLOB forbids form
submission, FORM allows same-origin forms.

```c
ok_config cfg = { .assets = assets, .asset_count = OK_COUNTOF(assets),
                  .html_isolation = OK_HTML_POLICY_BLOB };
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
  no CORS headers. With `cfg.html_isolation = 1`, HTML replies also get CSP and
  COOP; with 2 or 3 every reply gets the strict CSP, COOP and `Date` (see [HTML isolation](#html-isolation-opt-in)). The only exceptions are handler replies that use `ok_res_cache`
  (private immutable `Cache-Control`, `ETag`) or `ok_res_not_modified` (304 without
  `Content-Type`/`Content-Length`), see above; assets always stay `no-store`.
* Each connection carries exactly one request. After the response the server
  half-closes and drains the client for up to 1 s or 64 KiB, so a pipelined or
  unread tail cannot RST away the response. Pipelined extra requests are ignored.

| Condition | Status |
|---|---|
| Method other than GET/HEAD (valid token) | 405 + `Allow: GET, HEAD` (with `write_handler`: write methods and `OPTIONS` go to it; others 405 + `Allow` listing them too) |
| Bad method token, double space, bare CR/LF, NUL, obs-fold, space before `:`, control chars in values, non-origin-form target (`http://…`, `*`), `#` | 400 |
| Version not exactly `HTTP/1.1` (`HTTP/x.y` → 505, other → 400) | 505 / 400 |
| Missing or duplicate `Host`, duplicate `Origin` | 400 |
| `Host` not `127.0.0.1:PORT` or `localhost:PORT` (exact listener port; `:PORT` may be omitted only when bound to port 80) | 403 |
| `Origin` present but not `http://127.0.0.1:PORT` or `http://localhost:PORT` (same port rule) | 403 |
| `Transfer-Encoding` or `Content-Length` ≠ `0` (bodies refused; with `write_handler` only on GET/HEAD) | 400 |
| Write request: duplicate/invalid `Content-Length`, CL + TE, duplicate TE/`Expect`/`Sec-Fetch-Site`, chunk extension, trailer, bad chunk framing, body cut short | 400 |
| Write request: `Sec-Fetch-Site` other than `same-origin`/`none` | 403 |
| Write request: body over `max_upload` (declared or while chunked) | 413 |
| Write request: `Expect` other than `100-continue` | 417 |
| Write request: `Transfer-Encoding` other than exactly `chunked` | 501 |
| Write request: body slower than 64 KiB per `timeout_ms` | 408 |
| Write request: spool file unavailable / disk full | 500 or 503 / 507 |
| Event stream beyond `max_clients / 2` open streams | 503 `{"error":"busy"}` |
| `ok_res_file` range not satisfiable | 416 + `Content-Range: bytes */size` |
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
  Request bodies and `ok_res_file` replies instead need ≥ 64 KiB of progress per
  `timeout_ms` window (so they may take as long as they keep moving); so does an
  event stream while data is backlogged, and it has no deadline while idle.
* Fd exhaustion (`EMFILE`) pauses `accept` for 100 ms instead of spinning.
* On stop, the listener closes at once, so new connects are refused. Connections
  without a complete request, including idle ones, uploads still receiving their
  body (the write handler never runs) and event streams, close at once. Responses still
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
* SIGPIPE is suppressed per send with `MSG_NOSIGNAL` and per accepted socket with
  `SO_NOSIGPIPE` where available (closing the accepted socket if `SO_NOSIGPIPE`
  fails on a platform without `MSG_NOSIGNAL`). Only if a platform defines neither
  does `ok_app_run` ignore SIGPIPE for the whole process.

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
* `GET /api/hello?name=…` returns `{"message":"Hello, NAME!","version":"0.6.0"}`.
  `name` is form-decoded and must be valid UTF-8 of at most 80 bytes. If it is missing
  or empty, NAME is `World`. Too long → `400 {"error":"name too long"}`. Bad escape,
  invalid UTF-8, NUL or a duplicate `name` → `400 {"error":"invalid name"}`.
* `GET /api/status` returns `{"ok":true,"version":"0.6.0"}`.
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
* `tests/test_http_api.c` (103 checks, under 1 s; in-process servers like
  `test_workers.c`) covers the consumer header/caching API:
  * White-box `ok_req_header` on parsed requests: case-insensitive names, OWS
    trimming, empty values, missing, duplicates in any case, `cap` boundary,
    obs-text and bad arguments.
  * White-box setters: order rules, every rejected ETag/name/value, duplicates,
    the 16-line, 1024-byte-value and 8192-byte limits (exact boundary, full
    budget rendered once in a 405 head), metadata kept on failed setters and cleared by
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
* `tests/test_transfer.c` (262 checks, about 15 s; in-process servers, inline and
  with workers; counts `/proc/self/fd` and the spool directory before and after)
  covers the opt-in transport:
  * White-box framing: every duplicate/list/signed/hex/overflowing
    `Content-Length`, CL + TE, `chunked` in any case vs other codings (501),
    `Expect`, `Sec-Fetch-Site`, foreign/`null`/other-port `Origin`, WebDAV verbs
    only with writes, `OPTIONS` only with writes (403/400 guards), `TRACE`/lowercase
    405, the 0.2 rules with writes
    off, bodies on GET/HEAD, and the 405 `Allow` lists.
  * White-box setters: `ok_res_empty` heads (204, 201), `ok_res_file`/`ok_res_sse`
    argument checks (pipe, write-only, -1, bad mime, regular file), close-on-exec
    duplicates and fds closed on replacement, 20 `Range` cases (206/416/ignored),
    the 206/416 heads, HEAD vs POST ranges, cache rules.
  * Uploads (inline and workers): small/empty/zero/no-body writes, DELETE,
    PROPFIND with body, routes ignored; 3 MiB + 17 by Content-Length and chunked
    (mixed sizes, hex case, leading zeros), 300 one-byte chunks, exactly
    `max_upload`; `Expect: 100-continue` (interim reply first, 413 without it over
    the cap, 417); 17 malformed/oversized framings; cumulative chunked limit;
    truncated CL, truncated chunk, missing last chunk, reset mid-body; Origin and
    Sec-Fetch-Site 403 and app token 401 — none of which reach the handler (call
    counter); 204/201 empty replies; GET/HEAD fast path unchanged.
  * 8 concurrent 2.5 MiB uploads with 2 workers; a trickling upload cut with 408
    near `timeout_ms` while other requests stay fast; a steady upload that outlasts
    `timeout_ms`; stop during an upload.
  * Large upload caps (`OK_MAX_UPLOAD` = 1 TiB on 64-bit / 1 GiB on 32-bit, 5 GiB
    configured cap, default 32 MiB still enforced, `OK_MAX_UPLOAD + 1` and
    `SIZE_MAX` `EINVAL`): >1 GiB / >4 GiB / 1 TiB declared `Content-Length` +
    `Expect: 100-continue` (interim `100` vs immediate `413` above cap), half-close
    `400` and RST abort cleanup, chunked >1 GiB single/cumulative/overflow guards,
    progress timeout keeping steady >1 GiB and chunked uploads alive past
    `timeout_ms` while cutting stalls with `408`, and fault-injected mid-upload
    spool `ENOSPC`/`EFBIG` (`507` + immediate spool/fd cleanup and recovery).
  * Downloads (inline and workers): 3 MiB + 5 byte-exact, HEAD, ETag, six 206
    ranges byte-exact, 416, HEAD + Range, multiple ranges and If-Range → 200, empty
    file (and its suffix-range 200); the handler's own offset untouched; a client
    leaving mid-download and a stalled 16 MiB reader both release the file; stop
    with a stalled download; steady 1.6 MB/s readers of a file and of a flooding
    event stream are not cut with a 200 ms timeout although large socket buffers
    delay `POLLOUT` far beyond it.
  * Event streams (inline and workers): exact events then EOF, HEAD, 16 concurrent
    streams × 40 events while plain requests stay fast, client close → producer
    `EPIPE`, a flooding producer throttled by the pipe and cut with `EPIPE` when
    its client stalls, idle CPU (< 60 ms over 1.2 s with two open streams), one
    worker still free, the `max_clients / 2` cap (503) and recovery, stop with live
    streams (immediate, producers see `EPIPE`), no fd left after each part.
* `tests/test_compat.c` (110 checks, about 1 s; in-process servers, inline and with 2
  workers) covers the consumer compatibility additions: every allowlisted
  standard name (case, canonical spelling), framing/cache/host/policy names
  refused, CR/LF/control/1025-byte values refused, the 16-line limit, entity-tag syntax and the ETag conflicts with `ok_res_cache` /
  `ok_res_not_modified`, a handler `Allow` replacing the host one on 405;
  `OPTIONS`, `PROPFIND` 207, `LOCK`, `MOVE` 201 and 503 `Retry-After` replies
  through `write_handler`; CSP + COOP on HTML assets, HTML routes and HEAD only
  with `html_isolation = 1`, never on JS/JSON/404; with modes 2 and 3 (inline
  and workers) exactly one strict CSP (per mode), COOP, IMF-fixdate `Date`,
  nosniff, no-referrer, CORP and `Connection: close` on HTML/JS assets, JSON
  routes, 404, host 400/405 and handler 207/201/503 replies; the busy 503
  (`max_clients` = 1); `Date` format and locale independence; defaults
  (`OPTIONS` 405, no CSP/COOP/`Date`) and `EINVAL` for -1 and 4.
* `tests/test_service.c` (161 checks, about 1 s; in-process servers on
  `127.0.0.1` only, nothing binds or dials another address; counts
  `/proc/self/fd` and the spool directory) covers the service listener:
  * Config: `bind_ipv4` without `service_listener`, missing `write_handler`,
    routes/assets/fallback, out-of-range modes, and 24 refused addresses
    (wildcard, broadcast, multicast, reserved, short, padded, leading zeros,
    names, IPv6, ports, masks) are `EINVAL`; defaults and explicit `127.0.0.1`
    open.
  * White-box parsing (a LAN-style `Host` is parsed, never bound): defaults keep
    the loopback Host/Origin `403`; service Host/Origin kept verbatim for
    `ok_req_header`; 18 malformed Hosts and malformed/duplicate Origins `400`;
    browser markers `403` unless `OK_SERVICE_BROWSER`; cross-site writes `403`
    in both modes; `POST`/`PATCH` and file verbs accepted, `TRACE`/`CONNECT`/
    lower-case/unknown `405`; `POST`/`PATCH` with browser markers `403`, with
    ambiguous framing or `Content-Type` `400`, chunked + Expect parsed;
    forwarding headers never set the peer; `ok_req_peer_ipv4(NULL)` is `""`; 14
    duplicated DAV/precondition/framing headers and partial `PUT` `400`; the
    405 `Allow` line (with `POST`/`PATCH`).
  * Live, in files mode (default address, inline), files mode (explicit
    `127.0.0.1`, 2 workers) and browser mode: GET/Range/HEAD of a file through
    the backend, `GET /` reaching it (no assets), foreign Host refused by the
    backend's own policy with the full value seen, malformed Host / Origin /
    cross-site / foreign-Origin `POST` / cross-site `PATCH` / duplicate
    `Content-Length` / duplicate `Destination` / partial PUT never reaching it;
    `TRACE` 405 with the full `Allow`; `POST` by Content-Length, chunked `PATCH`
    with `Expect: 100-continue`, empty `POST`, `POST` over the cap (413, no 100);
    `ok_req_peer_ipv4` equal to `127.0.0.1` despite `X-Forwarded-For`/
    `Forwarded`/`X-Real-IP`, and a per-peer allow-list refusing then serving;
    a `PROPFIND` 207 with 16 header lines (> 5 KB head); `PUT` by
    Content-Length and by chunks with `Expect: 100-continue`, empty chunked,
    `Content-Length: 0` + Expect (no interim reply), 413 by Content-Length,
    by one chunk size and cumulatively, a half-closed chunk (400) and a reset
    mid-chunk; `OK_MAX_UPLOAD` (1 TiB on 64-bit) cap with >1 GiB `PUT` + `Expect`
    cleanup and cap+1 `413`; the default host's guards and 405 `Allow` unchanged and its peer
    `127.0.0.1`.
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

* GET/HEAD only unless `write_handler` is set; no keep-alive, compression or TLS.
  Request bodies only for write methods, spooled whole before the handler runs (no
  streaming into the handler, no chunk extensions or trailers, no `OPTIONS *`, no
  access check before the body is received: an unauthorised client can make the
  host spool up to `max_upload` bytes per connection, on disk, before the handler
  refuses it). Ranges only for `ok_res_file`, one range per request, no
  `If-Range` evaluation and no multipart/byteranges. Event streams are relayed
  verbatim (the host does not validate SSE framing or UTF-8). Responses can only
  add `X-` headers and the nine allowlisted standard headers (16 lines, 8192
  bytes, 1024-byte values). ETag/304 exist only for handlers that set them; the host
  never evaluates `If-None-Match` itself and assets have no ETag. IPv4 loopback only; IPv6 `[::1]` is refused.
  The only exception is an explicit service listener, which binds one specific
  unicast IPv4 address (never a wildcard or IPv6) for a single file-backend
  handler that must enforce its own Host/Origin and access policy; the host adds
  no authentication or TLS for it.
* One request per connection. Without workers, handlers run on the loop thread and
  must be fast and non-blocking. With workers they may block but must bound their own
  time; the host never cancels them, and stop waits for them.
* JSON bodies are at most 16 KiB and flat objects only, with no nesting or arrays.
  Integers are `long long`; there are no floats. `ok_res_bytes` bodies are at most
  2 MiB and are copied; 16 MiB of such bodies per app at once. Larger replies use
  `ok_res_file`, which streams from a file with `pread` on the poll thread (as do
  spool writes: a very slow disk delays the loop).
* The worker count, the 64-job queue and the 16 MiB reply budget are fixed, not
  configurable; queued jobs are FIFO with no priorities.
* There is no percent-decoding or normalisation of paths, and query decoding covers
  form encoding only.
* `ok_app_stop_on_signals` covers one app per process. Other code that installs
  SIGINT/SIGTERM handlers afterwards takes precedence. Call it and `ok_app_free`
  while no other thread can deliver those signals to a handler mid-flight: the
  registration is a plain `sig_atomic_t` fd, not an atomic shared across threads.
* macOS (Darwin): supported and tested with Apple clang and macOS default GNU
  make 3.81 (`_DARWIN_C_SOURCE` is enabled internally in library/test `.c` files
  so callers keep `-std=c11 -D_POSIX_C_SOURCE=200809L`). Uses `accept`+`fcntl`
  (no `accept4`), `mkstemp`+`unlink` (no `O_TMPFILE`), `pread`+`sendmsg`/`send`
  (no Linux `sendfile`/`splice`), `SO_NWRITE` (for `SIOCOUTQ`), `SO_ERROR`
  disambiguation for half-closed TCP `POLLHUP` in `ok_res_stream`, and
  `MSG_NOSIGNAL`/`SO_NOSIGPIPE`. Pipe producers on macOS should ignore `SIGPIPE`
  or set `F_SETNOSIGPIPE` on the pipe write end (or use an `AF_UNIX` socketpair
  with `MSG_NOSIGNAL`/`SO_NOSIGPIPE`), because XNU delivers pipe `SIGPIPE`
  process-wide even when blocked on the writing thread. Linux retains `accept4`,
  `O_TMPFILE`, `sendfile(2)`, `splice(2)` and `SIOCOUTQ` unchanged.
