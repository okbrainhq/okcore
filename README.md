# OkCore

A small C11 core library (`libokcore.a`, version 0.2.0 = `OK_VERSION`) with an
embedded web UI toolkit, an asset embedder (`ok-embed`) and a `hello` example
server. 0.2 adds optional handler worker threads (`workers` 0..16, 64-job queue)
and bounded large responses (inline ≤ 16 KiB, heap copy ≤ 2 MiB); see
[docs/host.md](docs/host.md).

## Quick start

Needs only a C11 compiler (`cc`), `ar`, GNU make and a POSIX shell — offline, no downloads.

```sh
make              # build/libokcore.a, build/ok-embed, build/hello
make run          # prints the loopback URL; make run PORT=8080 -> --port 8080
make check-plan   # read-only: which test suites would run, and why
make check        # run only suites affected since their last pass
make test         # run every suite (alias: make test-full)
make sdk          # stage a copyable SDK in build/sdk (version = OK_VERSION)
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
| `include/ok/*.h` | public API (`ok/ok.h`) |
| `src/*.c`, `src/*.h` | library sources and private headers |
| `tools/embed.c` | standalone asset embedder → `build/ok-embed` |
| `web/ok.css`, `web/ok.js` | web UI toolkit |
| `examples/hello/` | example server (`main.c`) and its UI |
| `tests/` | unit, HTTP, web and tooling tests |
| `tools/*.sh` | test selection (`check.sh`) and SDK helper (`sdk.sh`) |
| `tools/ok-compare.mjs` | optional loopback C vs Go HTTP comparison tool (Node, also in SDK `bin/`) |

## Docs

- [docs/build.md](docs/build.md) — build, test selection and SDK details
- [docs/host.md](docs/host.md) — C host API
- [docs/web.md](docs/web.md) — web toolkit
- [docs/compare.md](docs/compare.md) — optional `ok-compare.mjs` tool

License: MIT (see `LICENSE`).
