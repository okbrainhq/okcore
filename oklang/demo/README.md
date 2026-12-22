# OkLang C11 Embedding Demo (`fits`)

Standalone, offline demonstration of embedding a pure OkLang rule into a native
C11 host via `-DOK_NO_MAIN`.

## Concrete OkPhotos Discrepancy

Given already-resolved non-negative byte counts (`free >= 0`, `bytes >= 0`,
`reserve >= 0`):

- **`native/import.c:938`** checks `free - bytes >= reserve`.
- **`internal/server/static/modules/import/model.js:349-353`** clamps
  `free - reserve` to `0` (`available = Math.max(0, free - reserve)`) and checks
  `bytes <= available`.

When `free < reserve` and `bytes == 0`, the native predicate returns `false`
(disk is already below reserve), while the web model clamps `available` to `0`
and evaluates `0 <= 0` as `true`.

`demo/fits.ok` defines a single pure rule:

```
fn fits(free: Int, bytes: Int, reserve: Int) -> Bool
```

It rejects any negative input to `false` without arithmetic overflow, then
requires `free >= reserve` and `free - reserve >= bytes`, matching
`native/import.c:938` across all non-negative signed 64-bit integers up to
`INT64_MAX`.

## Files

- `demo/fits.ok` — pure OkLang rule.
- `demo/host.c` — C11 host linking against `ok_fn_fits` (`-DOK_NO_MAIN`),
  emulating both OkPhotos predicates and testing normal cases, equality
  boundaries, the `bytes == 0` below-reserve discrepancy, extreme signed values
  (`INT64_MIN`/`INT64_MAX`), and negative-input rejection.
- `demo/test.sh` — builds into a temporary directory using `./ok` and `cc`,
  runs the host test, and removes all temporary build artifacts.

## Run

From `oklang/`:

```sh
sh demo/test.sh
```

## What This Does NOT Integrate

- Does **not** modify, link against, or integrate with OkPhotos (`native/import.c`
  or `internal/server/static/modules/import/model.js`); both predicates are
  emulated locally in `demo/host.c`.
- Does **not** query filesystems (`statvfs`), compute or resolve storage reserve
  policies, or handle real import jobs.
- Does **not** provide a JavaScript/WebAssembly/FFI runtime, shared library,
  build-system hook, or SDK.
- Does **not** use the network, external libraries, or any code outside
  `oklang/demo/`.
