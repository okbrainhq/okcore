# OkCore front (`ok/front.h`, since 0.6.0)

A bounded HTTP/1.1 server for the request path of a production web app: a
blocking handler per request on a fixed worker pool, strict request parsing,
complete and streamed responses, and a streaming relay to one loopback
upstream (for example a Next.js server on `127.0.0.1`).

It is a separate API. The local-only host (`ok/ok.h`, [host.md](host.md)) and the
sans-I/O framework (`ok/http.h`, [http.md](http.md)) are unchanged and not used
by it.

| | |
| --- | --- |
| Files | `include/ok/front.h`, `src/ok_front.c`, `src/ok_http_head.h` (private request-head parser header; in `libokcore.a`, compiled as one `.c` file) |
| Needs | C11, POSIX.1-2008, POSIX threads (`-pthread`), `MSG_NOSIGNAL` or `SO_NOSIGPIPE`; Linux and macOS |
| Contract revision | `OK_FRONT_API` = 1 |
| Tests | `tests/test_front.c` (loopback only), `tests/test_front_vendor.c` (`src/ok_front.c` built alone with `ok_http_head.h`, `-Werror`), `tests/test_http_head.c` (shared request-head parser and preserved differences) |

## Deployment

Plain HTTP/1.1 only. Public TLS, HTTP/2 and HTTP/3 are terminated by a reverse
proxy or load balancer in front of it; the front listens on loopback or a
private address behind that proxy. The TCP peer (`ok_front_req_peer`) is the
proxy. `Forwarded` / `X-Forwarded-*` / `X-Real-IP` from the request are plain
header data for the handler and are never passed to the upstream unless the
handler re-adds them (see [Relay](#relay)).

The front has had functional and defensive testing on loopback (below). It has
not had an independent security audit; see [Limits and risks](#limits-and-risks).

## Quick start

```c
#include <ok/front.h>
#include <string.h>

static int handle(ok_front_req *req, ok_front_res *res, void *user) {
    const char *path = ok_front_req_path(req);            /* raw, not decoded */

    if (!strcmp(path, "/healthz"))                         /* answer now */
        return ok_front_res_send(res, 200, "text/plain; charset=utf-8", "ok\n", 3);

    if (!strcmp(path, "/api/echo")) {                      /* bounded body */
        static _Thread_local char body[65536];             /* the per-route cap */
        size_t n;
        int rc = ok_front_req_read_all(req, body, sizeof body, &n);
        if (rc) return rc;                                 /* 413 / 400 / 408 by the front */
        ok_front_res_header(res, "Cache-Control", "no-store");
        return ok_front_res_send(res, 200, "application/octet-stream", body, n);
    }

    {                                                      /* everything else: relay */
        ok_front_field set[] = { { "X-Forwarded-Proto", "https" } };
        ok_front_upstream up = { .port = 3000, .set = set, .n_set = 1,
                                 .idle_timeout_ms = 120000 };
        int rc = ok_front_forward(req, res, &up);
        if (rc == OK_FRONT_E_UPSTREAM_CONNECT && !ok_front_res_started(res)) {
            ok_front_res_header(res, "Retry-After", "1");
            return ok_front_res_error(res, 503);
        }
        return rc;                                         /* 0, or 502 / 504 / 413 / 400 / 408 */
    }
}

int main(void) {
    ok_front_config cfg = { .port = 8080, .handler = handle, .workers = 32 };
    ok_front *f = ok_front_open(&cfg);
    if (!f) return 1;
    ok_front_stop_on_signals(f);
    int rc = ok_front_run(f);                              /* until SIGINT/SIGTERM, then drains */
    ok_front_free(f);
    return rc ? 1 : 0;
}
```

Build: `cc -std=c11 -D_POSIX_C_SOURCE=200809L -pthread -I<okcore>/include app.c <okcore>/build/libokcore.a`,
or compile `src/ok_front.c` into the program (see [Vendoring](#vendoring)).

## Model

- **Loop thread** (the caller of `ok_front_run`): accepts, reads request heads
  with non-blocking I/O, enforces the idle and head deadlines, answers
  `431`/`408`/`503` itself, and lingers on closing sockets so a final response is
  not lost to a reset. Idle keep-alive connections and slow or incomplete heads
  never occupy a worker.
- **Workers** (`workers` threads, 1 MiB stacks, `SIGINT`/`SIGTERM`/`SIGHUP`/
  `SIGQUIT`/`SIGPIPE` blocked): take a connection whose head is complete, parse
  it, call the handler, finish the response and hand the connection back. The
  handler runs after the head and **before any body byte is read**; it may
  block. Up to `workers` handlers run at once, so shared state needs locking.
- `req`, `res` and every string obtained from them are valid until the handler
  returns, on the handler's thread only.

A handler does exactly one of:

| Answer | Call |
| --- | --- |
| complete response from memory | `ok_front_res_send`, `ok_front_res_error`, `ok_front_res_redirect` |
| a regular file | `ok_front_res_file` |
| a stream of unknown length (also SSE) | `ok_front_res_begin`, then `ok_front_res_write` any number of times |
| the upstream's response | `ok_front_forward` |
| a plain-text error by the front | return a status `400..599` or a negative `OK_FRONT_E_*` without starting a response |

Returning `0` (or any other value) without a response is a `500`. Headers added
with `ok_front_res_header` / `ok_front_res_cookie` before returning a status are
sent with that error. Once a response has started the return value is ignored;
an incomplete response closes the connection so the client can tell.

| Handler result (nothing started) | Answer |
| --- | --- |
| `400..599` | that status, `text/plain` body `"<status> <reason>\n"` |
| `OK_FRONT_E_TOO_LARGE` | 413 |
| `OK_FRONT_E_BAD` | 400 |
| `OK_FRONT_E_TIMEOUT` | 408 |
| `OK_FRONT_E_NOT_FOUND` | 404 |
| `OK_FRONT_E_UPSTREAM_CONNECT`, `OK_FRONT_E_UPSTREAM` | 502 |
| `OK_FRONT_E_UPSTREAM_TIMEOUT` | 504 |
| `OK_FRONT_E_CLOSED` | none (the connection is closed) |
| `0`, `OK_FRONT_E_INVALID`, anything else | 500 |

## Configuration

`ok_front_config` fields; `0` selects the default.

| Field | Default | Cap | Meaning |
| --- | --- | --- | --- |
| `bind_ipv4` | `"127.0.0.1"` | | numeric IPv4 to listen on |
| `port` | ephemeral | | see `ok_front_port` |
| `handler`, `user` | required | | |
| `workers` | 16 | 256 | handler threads = requests in flight |
| `max_conns` | 256 | 4096 | open connections; at the cap the longest-idle one is evicted, else the new one is closed |
| `queue` | 64 | 4096 | complete requests waiting for a worker; more get `503` + `Retry-After: 1` |
| `hosts` | any | | `NULL`-terminated allow list for `Host` (exact, case-insensitive, port included); else `421` |
| `max_head` | 16384 | 65536 (min 1024) | request line + headers; `431` |
| `max_target` | 8192 | `max_head` | request-target; `414` |
| `max_body` | 1 MiB | 2^63-1 | request body ceiling for every route; `413` |
| `head_timeout_ms` | 10000 | 24 h | first byte to complete head; `408` |
| `idle_timeout_ms` | 5000 | 24 h | wait for the first byte, and between keep-alive requests |
| `io_timeout_ms` | 30000 | 24 h | no progress while reading a body or writing a response |
| `drain_ms` | 10000 | 24 h | time given to requests in flight after `ok_front_stop` |
| `keepalive_requests` | 100 | | requests per connection |

At most `OK_FRONT_MAX_HEADERS` (100) request header lines (`431`); a handler
may add `OK_FRONT_MAX_RES_HEADERS` (64) lines of `OK_FRONT_MAX_RES_HEADER_BYTES`
(16384) in total.

Memory: about 250 KiB of buffers per worker, plus `max_head` per connection
that has sent something. Bodies are never buffered whole or spooled.

## Wire contract

Request head (refused requests are answered and the connection is closed;
nothing that follows them is parsed):

| Rule | Status |
| --- | --- |
| lines end in CRLF; no bare LF or CR, no folded lines, no whitespace before `:` | 400 |
| header names are RFC 9110 tokens; values have no control bytes or DEL (HTAB, SP and bytes ≥ 0x80 are allowed) | 400 |
| `METHOD SP target SP HTTP/1.x`, single spaces, method a token of at most 32 bytes | 400 |
| target is origin-form: starts with `/`, visible ASCII only, no `#` | 400 |
| version `HTTP/1.0` or `HTTP/1.1` (1.0 never keeps the connection) | 505 otherwise |
| exactly one `Host` on HTTP/1.1, of `A-Z a-z 0-9 . - _ : [ ]` | 400 |
| `Host` in `hosts` when that is set | 421 |
| `CONNECT`, `TRACE` | 405 |
| head size, header count | 431 |
| target length | 414 |
| `Expect` other than one `100-continue` | 417 |

Up to the limits, empty lines before a request line are ignored. Every other
method reaches the handler.

Request body:

| Rule | Status |
| --- | --- |
| `Content-Length`: one header, 1..18 digits | 400 |
| `Transfer-Encoding`: one header, exactly `chunked`, HTTP/1.1 only | 501 (other codings), 400 |
| `Content-Length` together with `Transfer-Encoding` | 400 |
| chunk size: 1..16 hex digits then CRLF; no chunk extensions; CRLF after chunk data | 400 |
| trailers: at most 8 KiB, valid bytes; read and dropped | 400 |
| body larger than `max_body` (declared: before the handler; chunked: while reading) | 413 |

`Expect: 100-continue` is answered with `100 Continue` when the handler first
reads the body; if the handler answers without reading, the response closes
the connection.

Responses written by the front carry `Date`, `Content-Type` (when given),
`Content-Length` or `Transfer-Encoding: chunked` (HTTP/1.0 clients get a
close-delimited stream), `X-Content-Type-Options: nosniff` (unless the handler
added that header itself), the handler's lines in call order, and
`Connection: close` when the connection will not be reused. `204` and `304`
have no body and no length. A `HEAD` request runs the same handler and gets
the same head without a body.

Keep-alive: pipelined requests are served in order. The connection closes
after a refused request, a failed body read, an unread body (except an unread
`Content-Length` body of at most 64 KiB, which is read off for up to 2 s),
HTTP/1.0, `Connection: close`, `keepalive_requests`, and while stopping.

## Request API

| Call | Result |
| --- | --- |
| `ok_front_req_method/_path/_query/_target` | as sent; path and query raw (not decoded) |
| `ok_front_req_peer` | numeric IPv4 of the TCP peer |
| `ok_front_req_header(req, name)` | first value or `NULL`; `ok_front_req_header_count` for repeats |
| `ok_front_req_headers`, `ok_front_req_header_at` | every line in wire order |
| `ok_front_req_cookie` | one cookie by exact name; a repeated cookie or `Cookie` header is `OK_FRONT_E_BAD` |
| `ok_front_req_body_length` | `Content-Length`, `0` without a body, `-1` when chunked |
| `ok_front_req_read` | streams the decoded body |
| `ok_front_req_read_all` | whole body into a caller buffer (`cap-1` bytes, NUL-terminated), else `OK_FRONT_E_TOO_LARGE` |
| `ok_front_req_cancelled` | client gone (or half-closed), or the drain time of a stop is over |
| `ok_front_path_ok` | whether a raw path is safe to append to a directory name |

Query strings are not decoded here; `ok_query_param` from `ok/ok.h` works on
`ok_front_req_query(req)` when the program links `libokcore.a`.

## Relay

`ok_front_forward(req, res, &up)` sends the request once to
`http://127.0.0.1:<up.port>` over a new connection (`Connection: close`) and
relays the response as it arrives. Only loopback can be reached.

- **Request head**: rebuilt from the parsed request, never copied. The target
  is `up.target` or the request-target as sent; `Host` is `up.host` or the
  client's. Dropped from the client's headers: `Connection` and every header it
  names, `Keep-Alive`, `Proxy-*`, `TE`, `Trailer`, `Transfer-Encoding`,
  `Upgrade`, `Expect`, `Content-Length` (rewritten from the validated framing),
  `Forwarded`, `X-Forwarded-*`, `X-Real-IP`, the Next.js internals
  `x-middleware-*` (except `x-middleware-prefetch`), `x-invoke-*`,
  `x-matched-path`, `x-now-route-matches`, `x-prerender-revalidate*`,
  `x-next-revalidat*`, `x-nextjs-internal*`, `next-resume`, everything matching
  `up.strip`, and every name in `up.set`. For all of these `_` in a client
  header name is read as `-` (`X_Forwarded_For` is dropped like
  `X-Forwarded-For`), because some upstreams treat the two alike; other names
  with `_` pass unchanged. Then `up.set` is appended in order.
  With `OK_FRONT_UP_EXACT` no client header is copied and `up.set` is the whole
  list. `up.set` names must be tokens other than `Host` and the framing and
  hop-by-hop names; values must not contain control bytes.
- **Request body**: streamed through a 64 KiB buffer, as `Content-Length` or
  re-chunked; capped by `up.max_body`, which can lower the server's `max_body`
  for one call but not raise it. A declared length
  over the cap is refused before the upstream is contacted. A body the handler
  already started to read cannot be relayed (`OK_FRONT_E_INVALID`).
- **Response head**: `1xx` interim responses are dropped, `101` and anything
  that is not HTTP/1.x with a status `200..599` is `OK_FRONT_E_UPSTREAM`, and so
  is a response with both framings, two lengths, folded or bare-LF lines.
  Redirects are relayed, never followed. Dropped: `Connection` and what it names,
  `Keep-Alive`, `Proxy-Connection`, `Proxy-Authenticate`, `Transfer-Encoding`,
  `TE`, `Trailer`, `Upgrade`, everything matching `up.hide`, and lines the
  `up.filter` callback drops (it may also replace a value). Lines added with
  `ok_front_res_header` before the call are appended and replace upstream lines
  of the same name; `Set-Cookie` is kept from both. Repeated upstream lines stay
  separate and in order. `Date` is added if the upstream sent none.
- **Response body**: `Content-Length` bodies keep their length; chunked and
  close-delimited bodies are sent chunked (close-delimited to HTTP/1.0 clients);
  trailers are dropped. Each upstream read is written to the client at once, so
  server-sent events are not delayed.
- **Backpressure**: the upstream is not read while the client cannot take
  data, and the client's body is not read while the upstream cannot take it.
- **Cancellation**: a client that disconnects (or half-closes), a client that
  takes nothing for `io_timeout_ms`, or the end of the drain time closes the
  upstream connection immediately. On Linux the client's FIN is noticed even
  behind unread pipelined bytes (`POLLRDHUP`); elsewhere such a client is only
  noticed when a write to it fails or the stream ends.
- **Never replayed**: once a connection to the upstream exists the request is
  not sent again by the front, whatever happens. Only after
  `OK_FRONT_E_UPSTREAM_CONNECT` may the handler call `ok_front_forward` again.

| Result | Meaning | `ok_front_res_started` |
| --- | --- | --- |
| `OK_FRONT_OK` | response relayed completely | 1 |
| `OK_FRONT_E_UPSTREAM_CONNECT` | refused or `connect_timeout_ms` passed; nothing was sent | 0 |
| `OK_FRONT_E_UPSTREAM_TIMEOUT` | no response head within `head_timeout_ms` | 0 |
| | no upstream byte for `idle_timeout_ms` mid-body | 1 |
| `OK_FRONT_E_UPSTREAM` | closed early or invalid HTTP | 0 before the head, 1 mid-body |
| `OK_FRONT_E_TOO_LARGE`, `_BAD`, `_TIMEOUT` | the client's request body | 0 |
| `OK_FRONT_E_CLOSED` | client gone or server cancelling | 0 or 1 |
| `OK_FRONT_E_INVALID` | bad options, second call, or a response already started | unchanged |

With `started == 0` nothing reached the client: the handler may answer itself
(for example `503`) or return the result. With `started == 1` the response
was cut short and the client connection is closed.

Upstream timeouts default to 2 s (connect), 60 s (response head) and 60 s
(gap between body bytes; set `idle_timeout_ms` above the heartbeat interval of
an event stream).

If an upstream answers before the request body has been sent completely, the
front stops sending, relays that response and closes the client connection.

## Stopping

`ok_front_stop` (async-signal-safe; `ok_front_stop_on_signals` wires it to
`SIGINT`/`SIGTERM`) makes `ok_front_run`:

1. close the listener (new connections are refused) and idle connections;
2. let requests in flight, and requests already received, finish for
   `drain_ms`; their responses carry `Connection: close`, and each connection
   is half-closed and read off for up to 1 s afterwards so a pipelined request
   cannot reset the response just sent;
3. then shut down the client and upstream sockets of what is left, so their
   I/O fails with `OK_FRONT_E_CLOSED` (event streams end here), and wait for
   every handler to return.

A handler that blocks on something other than the front's I/O must bound that
wait itself (poll `ok_front_req_cancelled`).

## Vendoring

`include/ok/front.h`, `src/ok_front.c` and the private header-only request-head
parser `src/ok_http_head.h` (shared with `src/ok_http.c` and `src/ok_web.c`)
need no other OkCore file: copy them (with `LICENSE`, keeping `ok_http_head.h`
beside `ok_front.c`) and compile `ok_front.c` with `-std=c11 -pthread`; no
feature-test macro is needed on the command line. `build/test_front_vendor`
builds `src/ok_front.c` alone that way with `-Wall -Wextra -Wpedantic -Wshadow
-Wstrict-prototypes -Wmissing-prototypes -Wvla -Werror`.

## Tests

`make build/test_front && build/test_front` (part of `make check` / `make test`,
suite `unit`). It starts front instances and a scripted upstream on ephemeral
loopback ports and uses a temporary directory; no other service, no network
beyond `127.0.0.1`. It covers the API guards; local responses, keep-alive,
pipelining, bodies, `Expect`, streams, files, cookies and header rules; about
70 malformed or ambiguous requests (line endings, targets, versions, `Host`,
`Content-Length`/`Transfer-Encoding` combinations, chunk syntax, limits); the
relay's header policy, both framings in both directions, 1xx, redirects, SSE
without buffering, backpressure with a 64 MiB body, client disconnect, early
upstream answers and every failure result without a second attempt; timeouts,
the worker/queue/connection bounds; graceful stop, cancellation after the
drain time, signals and descriptor leaks.

## Limits and risks

- No TLS, HTTP/2, WebSocket or other upgrades (the relay strips `Upgrade`; an
  upstream `101` is a `502`), no IPv6 listener, no compression, no `Range` or
  conditional handling in `ok_front_res_file`, no trailers in either direction.
- The relay reaches `127.0.0.1` only, opens one connection per request (no
  pooling) and never retries.
- Timeouts are gaps without progress, not minimum rates: a client that keeps
  sending or reading a few bytes within every `io_timeout_ms` holds a worker
  for as long as it likes. A buffering reverse proxy in front bounds this; size
  `workers` for the streams the app keeps open (each relayed event stream holds
  one worker).
- A client that half-closes its connection before the response is complete is
  treated as gone during a relay.
- The `408`/`431`/`503` answers written by the listener thread are one
  best-effort `send`: a client that pipelined requests and stopped reading can
  see such an answer cut short before the connection closes.
- Errors the front answers by itself (`400`, `408`, `431`, `503`, ...) are not
  reported to the application; there is no access log or metrics hook.
- The path is passed raw: the front does not decode, normalize or reject `..`
  or `%2e` segments. Use `ok_front_path_ok` before naming files, and do not
  compare raw paths for access decisions that the upstream then decodes
  differently.
- The Next.js header list reflects the internals known when this was written;
  an upstream that grows new trusted request headers needs them added through
  `up.strip` (or use `OK_FRONT_UP_EXACT`).
- Tested on Linux (loopback, ASan/UBSan/TSan runs). The macOS paths
  (`SO_NOSIGPIPE`, plain `accept`) follow the rest of OkCore but have not been
  run for this file. One internal adversarial read-through of the source was
  done and its findings fixed; that is not an audit. No fuzzing campaign and
  no independent security review have been done.
