# OkCore

A small C11 core library (`libokcore.a`, version 0.6.0 = `OK_VERSION`) with an
embedded web UI toolkit, an asset embedder (`ok-embed`) and a `hello` example
server. 0.2 adds optional handler worker threads (`workers` 0..16, 64-job queue)
and bounded large responses (inline ≤ 16 KiB, heap copy ≤ 2 MiB); see
[docs/host.md](docs/host.md). 0.3 adds bounded cancellable jobs (`ok/jobs.h`,
[docs/jobs.md](docs/jobs.md)) and opt-in live web helpers (`web/live.js`,
`web/live.css`, [docs/live.md](docs/live.md)); all three ship in the SDK.
0.4 adds an opt-in service listener for a dedicated file backend
(`bind_ipv4`, `service_listener`; GET/HEAD, POST/PATCH and the WebDAV methods
to `write_handler` only), `ok_req_peer_ipv4` and larger reply-header limits;
the default host is unchanged. Rebuild against 0.4: `ok_config` grew.
0.4.1 (same ABI) adds the opt-in strict `html_isolation` modes
`OK_HTML_POLICY_BLOB` (2) and `OK_HTML_POLICY_FORM` (3): CSP, COOP and `Date`
on every reply ([docs/host.md](docs/host.md#html-isolation-opt-in)).
0.4.2 (same ABI) lifts `OK_MAX_UPLOAD` from 1 GiB to 1 TiB on 64-bit platforms
(keeping the 1 GiB upper bound on 32-bit, the opt-in `write_handler` gate and
the 32 MiB default when `max_upload` is 0).
0.5.0 (same `ok.h` ABI; additive) adds `ok/http.h`, an embeddable sans-I/O HTTP/1.x
framework for programs that own their socket and event loop: incremental head
parsing, GET-only/no-body rules, exact/prefix/reserved routes, safe static files
through a caller file callback, hardened answer heads and errors with validated
fields, and WebSocket upgrade heads. No threads, allocation or OS headers;
`include/ok/http.h` + `src/ok_web.c` (with its private request-head parser
header `src/ok_http_head.h`) can be vendored on their own
(`make vendor-http DEST=/abs/dir`); see [docs/http.md](docs/http.md).
0.6.0 (same `ok.h` and `ok/http.h` API; additive) adds `ok/front.h`, a separate
bounded HTTP/1.1 server for the request path of a production web app behind a
TLS-terminating proxy: blocking handlers on a fixed worker pool, strict request
parsing and framing, bounded bodies, complete/file/streamed responses,
`Set-Cookie`, graceful stop, and a streaming relay (bodies and SSE, both
framings, backpressure, cancellation, header stripping and injection, never
replayed) to one loopback upstream. The local-only host is unchanged.
`include/ok/front.h` + `src/ok_front.c` (with `src/ok_http_head.h`) are
self-contained; see
[docs/front.md](docs/front.md).

## Quick start

Needs only a C11 compiler (`cc`), `ar`, GNU make (3.81+) and a POSIX shell — offline, no downloads. Supports Linux and macOS (Darwin / Apple clang).

```sh
make              # build/libokcore.a, build/ok-embed, build/hello
make run          # prints the loopback URL; make run PORT=8080 -> --port 8080
make check-plan   # read-only: which test suites would run, and why
make check        # run only suites affected since their last pass
make test         # run every suite (alias: make test-full)
make sdk          # stage a copyable SDK in build/sdk (version = OK_VERSION)
make vendor-http DEST=/abs/dir  # copy ok/http.h + src/ok_web.c + src/ok_http_head.h + LICENSE
make oklang       # opt-in: stage SDK and build oklang/ (ok, ok-opt, okcore examples)
make oklang-check # opt-in: run oklang default/optimized, platform, demo and okcore SDK checks
make release      # publish offline per-user SDK + OkLang compiler/adapters to OKCORE_HOME
make release-verify  # verify OKCORE_RELEASE (default: OKCORE_HOME/current)
make release-check   # run isolated release smoke tests (temporary OKCORE_HOME)
make clean        # remove build/
```

`curl` is needed for the HTTP checks and `node` for the web checks; when one is
missing that suite is reported `INCOMPLETE` and the check fails (never cached as
passed). `make check STRICT=0` accepts that explicitly and labels the run INCOMPLETE.
Copy the SDK offline with `make -C build/sdk fetch DEST=/abs/dir`, then
`make -C /abs/dir verify` and `make -C /abs/dir run`.

## Layout

| Path | What |
| --- | --- |
| `include/ok/*.h` | public API (`ok/ok.h`, `ok/jobs.h`, `ok/http.h`, `ok/front.h`) |
| `src/*.c`, `src/*.h` | library sources and private headers |
| `tools/embed.c` | standalone asset embedder → `build/ok-embed` |
| `web/ok.css`, `web/ok.js` | web UI toolkit (embedded in `hello`) |
| `web/live.js`, `web/live.css` | opt-in live events/jobs/transfer helpers (SDK only, not embedded) |
| `examples/hello/` | example server (`main.c`) and its UI |
| `tests/` | unit, HTTP, web and tooling tests |
| `tools/*.sh` | test selection (`check.sh`), SDK helper (`sdk.sh`), and per-user release publisher (`release.sh`) |
| `tools/ok-compare.mjs` | optional loopback C vs Go HTTP comparison tool (Node, also in SDK `bin/`) |
| `oklang/` | canonical home of the OkLang v0.7 compiler, language tests, `platform/` host library, and `okcore/` SDK examples (opt-in; MIT licensed) |

## OkLang

[`oklang/`](oklang/README.md) in this repository is the canonical home of OkLang (v0.7) — it is maintained here alongside OkCore rather than in a separate repository.

OkLang is **opt-in**: default OkCore targets (`make`, `make check`, `make test`, `make sdk`, `make vendor-http`) are unchanged and neither require nor package `oklang/`.

```sh
make oklang        # stage build/sdk and build oklang/ok, oklang/ok-opt, and oklang/okcore examples
make oklang-check  # run oklang compiler (default + optimized), platform/, demo/, and okcore/ SDK checks
```

- Both root targets build and test the `oklang/okcore/` examples (`okcore-app` and `inventory-app`) directly against this repository's staged SDK (`build/sdk`) with no separate checkout.
- You can also invoke `make -C oklang` or `make -C oklang/okcore test` directly (`OKCORE_SDK` defaults to `../../build/sdk` and remains overridable).
- See [oklang/README.md](oklang/README.md), [oklang/GUIDE.md](oklang/GUIDE.md), [oklang/platform/README.md](oklang/platform/README.md), and [oklang/okcore/README.md](oklang/okcore/README.md).

## Per-user release (`make release`)

`make release` builds and verifies a complete native offline release (OkCore SDK,
`ok` and `ok-opt` compilers, OkLang source/guide, reusable `oklang/platform` and
`oklang/okcore` adapters, licenses, metadata and release-wide `SHA256SUMS`),
publishes it into an immutable directory under `$(OKCORE_HOME)/releases/<id>`,
and atomically switches the relative symlink `$(OKCORE_HOME)/current` to it.

- `OKCORE_HOME` defaults to `$(HOME)/.local/share/okcore`.
- `OKCORE_RELEASE` defaults to `$(OKCORE_HOME)/current` (consumers can override it to pin a specific `releases/<id>` directory).
- No `sudo`, no network, no `PATH` or shell config edits, and prior releases under `releases/` are never removed.
- Refuses relative/invalid paths, symlinks at `OKCORE_HOME`, non-empty foreign directories, and untrusted `current` links.

```sh
make release                                # publish to ~/.local/share/okcore/current
make release OKCORE_HOME=/tmp/okcore-test   # isolated publish to a custom directory
make release-verify                         # verify ~/.local/share/okcore/current
make release-verify OKCORE_RELEASE=/path/to/release
make release-check                          # run isolated smoke tests (never touches ~/.local/share/okcore)
```

Rollback to a prior release by repointing the relative symlink `current` (e.g.
on Linux `ln -s releases/<old-id> "$OKCORE_HOME/.cur" && mv -Tf "$OKCORE_HOME/.cur" "$OKCORE_HOME/current"`,
or on macOS `mv -hf`), or by passing `OKCORE_RELEASE="$OKCORE_HOME/releases/<old-id>"`
to a consumer build. See [docs/build.md](docs/build.md#per-user-release) for the
exact release layout.

## Docs

- [docs/build.md](docs/build.md) — build, test selection and SDK details
- [docs/host.md](docs/host.md) — C host API
- [docs/web.md](docs/web.md) — web toolkit
- [docs/http.md](docs/http.md) — embeddable sans-I/O HTTP framework (`ok/http.h`)
- [docs/front.md](docs/front.md) — production HTTP/1.1 front and loopback relay (`ok/front.h`)
- [docs/jobs.md](docs/jobs.md) — jobs API (`ok/jobs.h`)
- [docs/live.md](docs/live.md) — live web helpers
- [docs/compare.md](docs/compare.md) — optional `ok-compare.mjs` tool

License: MIT (see `LICENSE`).
