# Build, test and SDK

## Prerequisites

| Tool | Needed for | Notes |
| --- | --- | --- |
| GNU make 3.81+ | everything | Linux and macOS (`make` on macOS is GNU make 3.81) |
| POSIX `sh`, `find`, `awk`, `sed`, `cmp`, `mktemp` | everything | standard base system |
| C11 `cc` + `ar` | build | override with `CC=clang`, `AR=...` |
| `sha256sum`, `shasum` or `sha256` | `check`, `sdk` | whichever exists |
| `curl` | `http`, `sdk` suites | otherwise those suites are `INCOMPLETE` |
| `node` | `web` suite only | otherwise `INCOMPLETE`; never needed to build |

Nothing is downloaded; no git, Go, Python or npm is required. The tree does not
need to be a git checkout.

## Build

`make` (or `make -jN`) produces:

- `build/libokcore.a` — each `src/*.c` compiled individually, archived with `ar rcs`
- `build/ok-embed` — from `tools/embed.c`
- `build/assets.h` — `build/ok-embed /index.html=examples/hello/index.html /app.js=examples/hello/app.js /app.css=examples/hello/app.css /ok/ok.css=web/ok.css /ok/ok.js=web/ok.js > build/assets.h`
- `build/hello` — `examples/hello/*.c` + `assets.h`, linked with `libokcore.a` and libc

Compile flags: `-std=c11 -D_POSIX_C_SOURCE=200809L -Iinclude -Ibuild -Wall -Wextra -Wpedantic`,
plus `CPPFLAGS`, `CFLAGS` (default `-O2`) and `-ffile-prefix-map=<repo>=.` when the
compiler supports it (keeps absolute paths out of debug info). Link uses `LDFLAGS`/`LDLIBS`.

Incremental and parallel-safe:

- `-MMD -MP` depfiles track every header (public, private `src/*.h`, `build/assets.h`).
- `build/config.stamp` holds make version, `CC` and its `--version`, `AR`, all flags;
  it is rewritten only when that changes, and every object/binary depends on it,
  so changing compiler or flags rebuilds everything.
- `build/lib.stamp` / `build/hello.stamp` hold object lists, so adding or deleting
  a source re-archives/relinks (a deleted `.c` disappears from `libokcore.a`).
- Generated files are written to `*.tmp` and renamed; `.DELETE_ON_ERROR` is set.

Other targets: `make tests` (build `build/test_*` from `tests/test_*.c`),
`make run [PORT=N] [ARGS=...]`, `make clean`, `make help`.

## Test suites

| Suite | Runs | Inputs (besides `Makefile`, `tools/check.sh`, unknown files) | Environment |
| --- | --- | --- | --- |
| `unit` | every `build/test_*` built from `tests/test_*.c` | `src/`, `include/`, `tests/*.c`, `tests/*.h` | build config, OS |
| `web` | `node tests/test_web.mjs` | `web/`, non-C files in `examples/hello/`, `tests/*.mjs`, `tests/*.js`, `tests/web/` | `node --version`, OS |
| `http` | `sh tests/test_hello.sh build/hello` | `src/`, `include/`, `web/`, `examples/hello/`, `tools/embed.c`, `tests/test_hello.sh` | build config, OS, `curl --version` |
| `sdk` | `make sdk`, offline-fetch the SDK to a temp dir outside the repo, build it there with only SDK files, run `tests/test_hello.sh` on that binary, verify manifest, reject absolute repo paths | as `http` plus `examples/`, `tools/sdk.sh`, `LICENSE` | as `http` |
| `selftest` | `sh tests/test_check.sh` | `tests/test_check.sh`, `tools/sdk.sh` | build config, OS |

Ignored (never trigger tests): `docs/`, top-level `*.md`, `.gitignore`,
`.gitattributes`, `.DS_Store`, `*~`, `.*.swp`, and `build/`, `.git`.
Any other file not matched above is **unknown** and conservatively affects every suite.

So: a web-only edit runs `web`, `http`, `sdk` (not `unit`), and rebuilds
`assets.h`/`hello` but not the library; editing `examples/hello/main.c` runs only
`http` and `sdk`; editing `src/` runs `unit`, `http`, `sdk`; no change runs nothing.

### `make check-plan` / `make check` / `make test`

`tools/check.sh` hashes the content of every file in the tree (`find` + SHA-256; no git,
so untracked files, additions and deletions all count; mtime-only touches do not).
Each suite's *manifest* is its input files' hashes plus environment lines
(`env:build` = the Makefile's config string, `env:os` = `uname -srm`, `env:node`,
`env:curl`). The manifest of the last successful run is stored in
`build/check/<suite>.pass`.

- `make check-plan` — read-only; prints `ok-plan: <suite> RUN|SKIP <reason>`, e.g.
  `changed(1): web/ok.css`, `added(1): src/extra.c`, `removed(1): …`,
  `no recorded pass`, and `[incomplete here: node not found]`. Writes nothing.
- `make check` — runs suites whose manifest differs, building only what they need.
  The stored pass is deleted *before* a suite runs and rewritten only after it passes,
  so a failure (or interruption) can never leave a stale pass; reverting a file after a
  failure still re-runs. Results: `ok-check: <suite> PASS|FAIL|SKIP|INCOMPLETE` and an
  `ok-summary:` line. Exit status is non-zero if any suite failed.
- `make test` / `make test-full` — runs every requested suite unconditionally
  (and records passes).

`INCOMPLETE` means a requirement is missing (`node`/`curl` not found, or a test file
such as `tests/test_web.mjs` absent). The suite is not run and not recorded; the exit
status stays 0 unless `STRICT=1` (use that in CI).

Options (make variables or environment): `SUITES="unit web"` limits suites,
`NODE=/path/node`, `CURL=/path/curl`, `STRICT=1`, plus `CC`, `CFLAGS`, `CPPFLAGS`,
`LDFLAGS`, `LDLIBS`, `AR`. `make clean` drops all recorded passes.

Limits: like any make build, edits within the same second as a build on a
1-second-mtime filesystem may be missed by make; content fingerprints still select the
suite. File names with spaces/newlines are not supported.

### Self-test

`sh tests/test_check.sh` (the `selftest` suite) copies `Makefile` and `tools/*.sh` into a
disposable stub project in `$TMPDIR` (not a git repo; fake `node`/`curl`) and proves:
first run runs all, re-run skips all, `check-plan` writes nothing, mtime-only touches
skip, web edit → web+http+sdk with library untouched, `main.c` edit → http+sdk, private
header edit rebuilds via depfiles, source addition/deletion updates the archive, unknown
files run everything, docs run nothing, failures are never cached, `CFLAGS` change
rebuilds objects and reruns C suites only, missing node/test file → `INCOMPLETE`
(fails with `STRICT=1`), tool edits rerun all, `make test` runs all, `make run`, the SDK
layout/manifest/fetch/tamper detection, a copied SDK builds after the source tree is
moved away, `make clean`, and `make -j8 check`. The fixture is deleted afterwards
(`KEEP=1` keeps it).

## SDK

`make sdk` builds the library, `ok-embed` and `assets.h`, then stages `build/sdk/`:

```
include/ok/*.h  lib/libokcore.a  bin/ok-embed  bin/ok-sdk
web/*  examples/hello/*  Makefile  README.md  LICENSE  VERSION (0.1.0)  SHA256SUMS
```

It is staged in `build/sdk.tmp`, checksummed, verified and then renamed. It contains
no absolute build paths and does not refer back to the repository. `lib/` and `bin/`
are native binaries for the build host.

From the SDK root (any copy, anywhere):

```sh
make                 # build/hello from examples/hello using only SDK files
make run PORT=8080
make verify          # SHA256SUMS must list exactly the SDK's files (build/ ignored)
make fetch DEST=../vendor/okcore-sdk
```

`sh bin/ok-sdk fetch SRC DEST` is the offline "fetch" for consumers: it verifies a
local SDK directory, copies exactly the files in its manifest to `DEST.partial.<pid>`,
verifies the copy and renames it to `DEST` (refuses an existing `DEST`).
`sh bin/ok-sdk verify [DIR]` reports `missing:`, `modified:` and `unlisted:` files.
