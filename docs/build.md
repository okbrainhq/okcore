# Build, test and SDK

## Prerequisites

| Tool | Needed for | Notes |
| --- | --- | --- |
| GNU make 3.81+ | everything | Linux and macOS (`make` on macOS is GNU make 3.81; `.SECONDARY` keeps stamps and `-i/-n/-t` detection handles both 3.81 and 4+) |
| POSIX `sh`, `find`, `awk`, `sed`, `cmp`, `mktemp` | everything | standard base system (Linux GNU/musl and macOS BSD utilities) |
| C11 `cc` + `ar` | build | GCC, Clang or Apple clang; override with `CC=clang`, `AR=...` |
| `sha256sum`, `shasum` or `sha256` | `check`, `sdk` | whichever exists |
| `curl` | `http`, `sdk` suites | otherwise those suites are `INCOMPLETE` (fails unless `STRICT=0`) |
| `node` | `web` suite only | otherwise `INCOMPLETE` (fails unless `STRICT=0`); never needed to build |

Nothing is downloaded; no git, Go, Python or npm is required. The tree does not
need to be a git checkout.

## Build

`make` (or `make -jN`) produces:

- `build/libokcore.a` — each `src/*.c` compiled individually, archived with `ar rcs`
- `build/ok-embed` — from `tools/embed.c`
- `build/assets.h` — `build/ok-embed /index.html=examples/hello/index.html /app.js=examples/hello/app.js /app.css=examples/hello/app.css /ok/ok.css=web/ok.css /ok/ok.js=web/ok.js > build/assets.h`
- `build/hello` — `examples/hello/*.c` + `assets.h`, linked with `libokcore.a` and libc

`libokcore.a` includes the embeddable HTTP framework (`include/ok/http.h`,
`src/ok_web.c`, plus the private header-only request-head parser
`src/ok_http_head.h` shared with `src/ok_http.c` and `src/ok_front.c`,
[http.md](http.md)). That subset is also built on its own, the way a vendoring
project builds it, as the test `build/test_http_vendor` (strict
`-std=c11 -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes -Wmissing-prototypes
-Wvla -Werror`, no `ok.h`, no `-pthread`, no POSIX feature macros, compiling
only `src/ok_web.c`).
`make vendor-http DEST=/abs/dir` copies `include/ok/http.h`, `src/ok_web.c`,
`src/ok_http_head.h` and `LICENSE` with `VERSION` and `SHA256SUMS` (see
[http.md](http.md#getting-the-source)).

`libokcore.a` also includes the production front (`include/ok/front.h`,
`src/ok_front.c`, plus `src/ok_http_head.h`, [front.md](front.md)). It needs no
other OkCore `.c` source and is built on its own as the test
`build/test_front_vendor` (the same strict flags plus `-pthread`, no
`libokcore.a`, no feature-test macros on the command line).

Compile flags: `-std=c11 -D_POSIX_C_SOURCE=200809L -pthread -Iinclude -Ibuild -Wall -Wextra -Wpedantic`,
plus `CPPFLAGS`, `CFLAGS` (default `-O2`) and `-ffile-prefix-map=<repo>=.` when the
compiler supports it (keeps absolute paths out of debug info). Source files enable
`_GNU_SOURCE` (Linux) or `_DARWIN_C_SOURCE` (macOS) internally as needed, so
downstream C apps and the SDK keep the same portable `-std=c11 -D_POSIX_C_SOURCE=200809L`
flags on both platforms. Link uses `-pthread`
(libokcore.a uses POSIX threads since 0.2) plus `LDFLAGS`/`LDLIBS`; the SDK Makefile does the same.

Incremental and parallel-safe:

- `-MMD -MP` depfiles track every header (public, private `src/*.h`, `build/assets.h`).
- `build/config.stamp` holds make version, `CC` and its `--version`, `AR`, all flags;
  it is rewritten only when that changes, and every object/binary depends on it,
  so changing compiler or flags rebuilds everything.
- `build/lib.stamp` / `build/hello.stamp` hold object lists, so adding or deleting
  a source re-archives/relinks (a deleted `.c` disappears from `libokcore.a`).
- Content stamps hash each input group (SHA-256, else `cksum`) and get a new mtime
  only when the content changes, so edits that keep or restore an *old* mtime
  (`cp -p`, `touch -r`, VCS checkouts, archive extraction) still rebuild:
  `src.stamp` = `src/` + `include/` (library objects, `hello` objects, tests),
  `embed.stamp` = `tools/embed.c`, `assets.stamp` = the embedded web files,
  `example.stamp` = `examples/hello/*.[ch]`, `tests.stamp` = `tests/*.[ch]`.
  A web-only edit therefore regenerates `assets.h`/`hello` but never the library.
  Dotfiles, `*~` and `#*` editor files are not hashed. A no-change `make` only
  re-hashes (milliseconds) and rebuilds nothing.
- Generated files are written to unique `*.tmp.<pid>` files and renamed;
  `.DELETE_ON_ERROR` is set.

Other targets: `make tests` (build `build/test_*` from `tests/test_*.c`),
`make run [PORT=N] [ARGS=...]`, `make oklang` (opt-in: stage `build/sdk` and build
`oklang/ok`, `oklang/ok-opt` and `oklang/okcore/` examples against it),
`make oklang-check` (opt-in: run OkLang default/optimized, `platform/`, `demo/`
and `okcore/` SDK checks), `make release` (publish native SDK + OkLang compiler
and reusable adapters to `OKCORE_HOME`), `make release-verify` (verify
`OKCORE_RELEASE`), `make release-check` (isolated release smoke tests),
`make clean`, `make help`.

## Test suites

| Suite | Runs | Inputs (besides `Makefile`, `tools/check.sh`, unknown files) | Environment |
| --- | --- | --- | --- |
| `unit` | every `build/test_*` built from `tests/test_*.c` (`test_http_vendor` and `test_front_vendor` from their standalone vendored files only, `-Werror`; `test_http_head` covers the shared request-head parser and preserved differences; `test_front` runs the front against a scripted upstream on loopback) | `src/`, `include/`, `tests/*.c`, `tests/*.h` | build config, OS |
| `web` | `node tests/test_web.mjs`, `node --test tests/test_compare.mjs` and `node --test tests/test_live.mjs` | `web/`, non-C files in `examples/hello/`, `tests/*.mjs`, `tests/*.js`, `tests/web/`, `tools/ok-compare.mjs` | `node --version`, OS |
| `http` | `sh tests/test_hello.sh build/hello` | `src/`, `include/`, embedded `web/` files (`ok.css`, `ok.js`), `examples/hello/`, `tools/embed.c`, `tests/test_hello.sh` | build config, OS, `curl --version` |
| `sdk` | `make sdk`, offline-fetch the SDK to a temp dir outside the repo, check every `include/ok/*.h`, `web/*`, `src/ok_web.c` and `src/ok_http_head.h` arrived byte-identical, build it there with only SDK files, run `tests/test_hello.sh` on that binary, verify manifest, reject absolute repo paths, `vendor-http` the embeddable HTTP subset out of the fetched SDK, `vendor-check` it, compare it with the repo and compile `src/ok_web.c` alone with `-Werror` | as `http` plus all of `web/`, `examples/`, `tools/ok-compare.mjs`, `tools/sdk.sh`, `LICENSE` | as `http` |
| `selftest` | `sh tests/test_check.sh` | `tests/test_check.sh`, `tools/sdk.sh` | build config, OS |

`env:curl` / `env:node` are the resolved tool path plus its `--version` line, so
switching to another `curl`/`node` re-runs the suites that use it. `check.sh`
exports `CURL` and `NODE`, so the tests use exactly the tool that was fingerprinted.

Ignored (never trigger tests): `docs/`, top-level `*.md`, `.gitignore`,
`.gitattributes`, `.idea/`, `.vscode/`, `oklang/` (tested via opt-in
`make oklang-check`), and anywhere `.DS_Store`, `*~`, `.*.sw[a-p]`,
`#*#`, `.#*`, plus `build/`, `.git`.
Any other file not matched above is **unknown** and conservatively affects every suite.

Which `web/` files are embedded is read from the Makefile's `ASSET_FILES`
(read-only `make` query; if it fails, every `web/` file counts as embedded).

So: an edit to an embedded web file (`web/ok.css`, `web/ok.js`) runs `web`, `http`,
`sdk` (not `unit`), and rebuilds `assets.h`/`hello` but not the library; an edit to
a non-embedded UI file (`web/live.js`, `web/live.css`) runs only `web` and `sdk` and
rebuilds no C artifact; editing `tests/test_live.mjs` runs only `web`; editing `tools/ok-compare.mjs` runs only
`web` and `sdk` (never `unit`); editing `examples/hello/main.c` runs only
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

A pass is recorded only if the manifest is written and read back intact; if
recording fails the suite is reported `FAIL`, never `PASS`.

`INCOMPLETE` means a requirement is missing (`node`/`curl` not found, or a test file
such as `tests/test_web.mjs`, `tests/test_compare.mjs` or `tests/test_live.mjs` absent). The suite is not run and not recorded, and
`make check`/`make test` **fail** (`ok-summary: FAIL`). `STRICT=0` is the explicit
opt-out: exit status 0, but the summary reads `ok-summary: INCOMPLETE …` and a
warning lists the suites that did not run.

Safety:

- `check`/`test` take the lock `build/check.lock` (a directory holding the pid),
  released on exit, `INT`, `TERM` or `HUP`. A second concurrent run fails at once
  (exit 2) without touching passes, stamps or `build/sdk`; a lock whose pid is dead is
  removed automatically. `check-plan` takes no lock and writes nothing. Parallel
  builds (`make -jN check`) are unaffected.
- `make -i`, `-n` or `-t` with `check`/`test` is refused: they would let suites pass
  on stale or unbuilt binaries. The Makefile stops with an error, and `check.sh`
  probes `$MAKE` itself (so `MAKEFLAGS=i sh tools/check.sh check` is refused too).
  Nothing is run or recorded.

Options (make variables or environment): `SUITES="unit web"` limits suites,
`NODE=/path/node`, `CURL=/path/curl`, `STRICT=0`, plus `CC`, `CFLAGS`, `CPPFLAGS`,
`LDFLAGS`, `LDLIBS`, `AR`. `make clean` drops all recorded passes.

Limits: an edit made within the same filesystem timestamp tick as the previous build
(1 s on some filesystems) can still be missed by make; content fingerprints still
select the suite. Concurrency protection covers `check`/`test`; two plain `make`
runs in the same tree at once are not serialized (temp files are unique, but the
results race). File names with spaces/newlines are not supported.

### Self-test

`sh tests/test_check.sh` (the `selftest` suite) copies `Makefile` and `tools/*.sh` into a
disposable stub project in `$TMPDIR` (not a git repo; fake `node`/`curl`) and proves:
first run runs all, re-run skips all, `check-plan` writes nothing, mtime-only touches
skip, web edit → web+http+sdk with library untouched, `web/live.js`/`live.css` edit →
web+sdk with no C artifact rebuilt (and `test_live.mjs` is run), `tests/test_live.mjs`
edit → web only, `include/ok/jobs.h` edit → unit+http+sdk, `main.c` edit → http+sdk, private
header edit rebuilds via depfiles, a `priv.h` change that keeps its old mtime makes
`unit` fail (and restoring it with `cp -p` passes again), old-mtime edits of web assets,
`embed.c`, the example, a test source and the public header rebuild exactly the right
artifacts for `make`, `make tests` and `make sdk`, source addition/deletion updates the
archive, unknown files run everything, docs and editor metadata run nothing, failures
are never cached, `CFLAGS` change rebuilds objects and reruns C suites only, missing
node/test file (incl. `test_live.mjs`) → `INCOMPLETE` and failure (accepted and labelled with `STRICT=0`),
tool edits rerun all, a different `curl` path reruns http+sdk and `CURL` is exported,
`make -i/-n/-t check` and `MAKEFLAGS=i` are refused, a held lock refuses a second run,
a stale lock is recovered, two concurrent `make test` runs → one runs, one is refused,
an unrecordable pass is `FAIL`, `make test` runs all, `make run`, the SDK layout
(including `jobs.h`, `http.h`, `src/ok_web.c`, `src/ok_http_head.h`, `live.js`, `live.css` in `SHA256SUMS`),
`vendor-http` (relative `DEST` rejected; from the SDK the copy is identical and
recorded; `vendor-check` catches a local edit, which a refresh then keeps unless
`FORCE=1`; unrecorded files are never overwritten; `vendor-check` rejects an
empty, truncated, duplicated, reordered or malformed manifest, a missing file and
a hash command that exits non-zero; `vendor-http` writes no manifest when hashing
fails and refuses an SDK without `SHA256SUMS`, an SDK whose files differ from its
manifest, and a `SRC` that is neither repo nor SDK),
`VERSION` from `OK_VERSION` (mismatching override rejected), `make -C build/sdk fetch`
(relative `DEST` rejected, existing `DEST` untouched; the copy has identical
`jobs.h`/`live.js`/`live.css`), manifest/tamper detection, an SDK lacking
`web/live.js` rejected by verify and fetch even with a consistent manifest, a
copied SDK builds after the source tree is moved away and rebuilds on `CFLAGS` or
old-mtime edits, the `HOST` check, `make clean`, and `make -j8 check`. The fixture is deleted afterwards
(`KEEP=1` keeps it).

## SDK

`make sdk` builds the library, `ok-embed` and `assets.h`, then stages `build/sdk/`:

```
include/ok/*.h  src/ok_web.c  src/ok_http_head.h  lib/libokcore.a  bin/ok-embed  bin/ok-sdk  bin/ok-compare.mjs
web/*  examples/hello/*  Makefile  README.md  LICENSE  VERSION  HOST  SHA256SUMS
```

For 0.6.0 that includes `include/ok/ok.h`, `include/ok/jobs.h`, `include/ok/http.h`,
`include/ok/front.h` (the front is in `lib/libokcore.a`),
`src/ok_web.c` and `src/ok_http_head.h` (the embeddable HTTP source and its
private request-head parser header, for `vendor-http`), `web/ok.css`,
`web/ok.js`, `web/live.js` and `web/live.css`. `ok-sdk verify` (and therefore
`make sdk`'s staging and `fetch` of the source and the copy) also requires these
core files to be listed in `SHA256SUMS`: `VERSION HOST LICENSE Makefile README.md
bin/ok-embed bin/ok-sdk lib/libokcore.a include/ok/ok.h include/ok/jobs.h
include/ok/http.h src/ok_web.c src/ok_http_head.h web/ok.css web/ok.js web/live.js web/live.css`
(reported as `required: <path>`). `live.js`/`live.css`
are shipped for apps to embed themselves; the SDK `hello` embeds only `ok.css`/`ok.js`.

`VERSION` is `OK_VERSION` from `include/ok/ok.h` (the single source of truth);
`make sdk VERSION=x` is rejected unless it equals that value. `HOST` is `uname -sm`
of the build host. The SDK is staged in `build/sdk.tmp.<pid>`, checksummed, verified
and then renamed. It contains no absolute build paths and does not refer back to the
repository. `lib/` and `bin/` are native binaries for the build host.

Offline copy, then use it (no network, no repo needed):

```sh
make sdk
make -C build/sdk fetch DEST="$PWD/vendor/okcore-sdk"   # DEST must be absolute
make -C vendor/okcore-sdk verify      # SHA256SUMS must list exactly the SDK's files
make -C vendor/okcore-sdk             # build/hello using only SDK files
make -C vendor/okcore-sdk run PORT=8080
```

The SDK Makefile keeps a content stamp (`cksum` of its inputs plus compiler and
flags), so `CFLAGS` changes and edits with old mtimes rebuild `build/hello`. It
refuses to build when `HOST` differs from `uname -sm` (`HOST_CHECK=0` overrides).

`sh bin/ok-sdk fetch SRC DEST` verifies a local SDK directory, copies exactly the
files in its manifest to `DEST.partial.<pid>`, verifies the copy and renames it to
`DEST`. It never overwrites: an existing `DEST` (or one appearing during the copy) is
an error, as is a `DEST` inside `SRC`. Any unreadable, missing, modified, unlisted or
non-regular file fails it and the partial copy is removed.
`sh bin/ok-sdk verify [DIR]` reports `required:`, `missing:`, `modified:` and `unlisted:` files.

`make vendor-http DEST=/abs/dir` (in the repo or the SDK; `sh bin/ok-sdk vendor-http
SRC DEST`) copies `include/ok/http.h`, `src/ok_web.c`, `src/ok_http_head.h` and
`LICENSE` into `DEST` and writes `DEST/VERSION` (`OK_HTTP_VERSION`) and
`DEST/SHA256SUMS` for those five files; other files in `DEST` are untouched. It
refuses to overwrite vendored files that no longer match `DEST/SHA256SUMS`, or
such files without a `SHA256SUMS`, unless `FORCE=1`. From an SDK, a missing or
non-verifying SDK `SHA256SUMS` is an error (never treated as a repo checkout).
`sh bin/ok-sdk vendor-check DIR` checks a vendored copy: its manifest must list
exactly those five files in order with well-formed hashes, every file must exist
and every hash command must succeed.

## Per-user release

`make release` (`sh tools/release.sh publish $(VERSION)`) builds and verifies a
self-contained native release in a temporary staging area and publishes it under
`OKCORE_HOME` (default `$(HOME)/.local/share/okcore`) without touching prior
releases or any unrelated paths:

```
$OKCORE_HOME/
  .okcore-home                  # marker ("okcore-home 1") protecting foreign directories
  current -> releases/<id>      # atomically switched relative symlink
  releases/<id>/                # immutable versioned release (<ver>-<os>-<arch>-<12hex>)
    VERSION  HOST  LICENSE  RELEASE  SHA256SUMS  sdk.sha256
    bin/ok  bin/ok-opt
    oklang/src/ok.c  oklang/GUIDE.md  oklang/LICENSE
    oklang/platform/{README.md,ok_plat.ok,ok_platform.h,ok_platform.c,ok_platform_host.c}
    oklang/okcore/{README.md,okcore.ok,okcore_platform.h,okcore_platform.c}
    sdk/                        # exact `make sdk` layout (unchanged)
```

- `sdk.sha256` holds the plain 64-character lowercase hex SHA-256 of
  `sdk/SHA256SUMS` followed by a newline.
- `SHA256SUMS` at the release root covers every regular file in the release
  (except itself) in `LC_ALL=C sort -k2` order (`<64-hex>  <relpath>`), so both
  `make release-verify` (`sh tools/release.sh verify`) and
  `sha256sum -c SHA256SUMS` / `shasum -a 256 -c SHA256SUMS` verify the full tree.
- Before publishing, `tools/release.sh` verifies `sdk/` with `sdk/bin/ok-sdk`,
  checks `sdk.sha256` and release-wide `SHA256SUMS`, and natively smoke-tests
  `sdk/bin/ok-embed`, `sdk/lib/libokcore.a`, `bin/ok`, `bin/ok-opt`, and the
  shipped `.ok` declaration modules.
- Re-running `make release` with identical output verifies and reuses the
  existing immutable `releases/<id>`; any content or flag change publishes a new
  `<id>` and preserves prior releases. Optional `RELEASE_ID=<id>` pins the ID
  and refuses to overwrite an existing release with different contents.
- `OKCORE_HOME` must be an absolute, traversal-free path that is not `/`, not
  `$HOME` itself, not a symlink, and either absent, empty, or an OkCore-managed
  home without unrelated entries or untrusted `current`/`releases` symlinks.
- `make release-check` (`sh tests/test_release.sh`) runs isolated smoke tests
  against temporary `OKCORE_HOME` directories and never touches
  `~/.local/share/okcore`.
