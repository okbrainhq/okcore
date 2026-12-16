# OkCore

A small C11 core library (`libokcore.a`) with an embedded web UI toolkit,
an asset embedder (`ok-embed`) and a `hello` example server.

## Quick start

Needs only a C11 compiler (`cc`), `ar`, GNU make and a POSIX shell — offline, no downloads.

```sh
make              # build/libokcore.a, build/ok-embed, build/hello
make run          # prints the loopback URL; make run PORT=8080 -> --port 8080
make check-plan   # read-only: which test suites would run, and why
make check        # run only suites affected since their last pass
make test         # run every suite (alias: make test-full)
make sdk          # stage a copyable SDK in build/sdk (version 0.1.0)
make clean        # remove build/
```

`curl` is needed for the HTTP checks and `node` for the web checks; when one is
missing that suite is reported `INCOMPLETE` (never cached as passed).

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

## Docs

- [docs/build.md](docs/build.md) — build, test selection and SDK details
- [docs/host.md](docs/host.md) — C host API
- [docs/web.md](docs/web.md) — web toolkit

License: MIT (see `LICENSE`).
