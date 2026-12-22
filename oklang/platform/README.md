# OkLang v0.7 Native Platform (`platform/`)

First-party C11 Linux POSIX platform runtime, typed `ok_host_plat_*` adapters, reusable `.ok` declarations (`ok_plat.ok`), and a multi-module OkLang v0.7 application (`app_main.ok`, `app_worker.ok`, `app_buf.ok`, `app_cli.c`).

## Files

| File | Role |
|---|---|
| `ok_plat.ok` | Pure-declaration OkLang v0.7 module (`record` + `host fn` only, zero `fn` bodies). Safe to `use ok_plat;` from **many** root `.ok` files linked into one binary. |
| `ok_platform.h` | Public C11 API: opaque `ok_host`, documented `ok_plat_bridge`, `ok_plat_host`, limits, scopes, cancellation, and core MEM/LIST/FILE/DIR operations. |
| `ok_platform.c` | First-party C11 POSIX implementation (component-walked `openat`/`O_NOFOLLOW`, `O_CREAT \| O_EXCL`, `fstat` regular-file checks, 63-bit tagged tokens, deterministic cleanup). Only mutable file-scope state is an atomic monotonic host-ID counter. |
| `ok_platform_host.c` | Typed `ok_host_plat_*` adapter bindings matching `./ok header platform/ok_plat.ok`. |
| `app_buf.ok` | Reusable application helper module (dynamic MEM growth, decimal formatting via LIST, checksums, ASCII transform, cancellation-aware file read/write). |
| `app_worker.ok` | Scoped per-file processor and sorted manifest writer (`use ok_plat; use app_buf;`). |
| `app_main.ok` | Multi-module application root (`app_main(ctx: Host) -> Int` and `app_run_batch(ctx: Host) -> AppScanSummary`) driving directory scan, filtering, per-file scopes, manifest output, and cancellation. |
| `app_cli.c` | Minimal C11 CLI bootstrap (`--root <dir>`) that initializes `ok_plat_host`, runs `ok_fn_app_main`, and tears down the host. |
| `test_bridge.ok` | Secondary root module (`use ok_plat;` + domain `host fn dom_record_event`) linked alongside `app_main.ok` in `test_platform.c`. |
| `test_platform.c` | Comprehensive C11 + OkLang test suite (functionality, path/token/cross-host isolation, limits, traps + FD-leak checks, cancellation modes, bridge reuse, end-to-end app). |
| `test.sh` | Build & test runner (`sh platform/test.sh`). |

## Security & Resource Model

- **Opaque `Host`, zero `struct ok_host` redefinition:** `struct ok_host` is forward-declared only (`typedef struct ok_host ok_host;`). Never define `struct ok_host` in any translation unit.
- **Validated 63-bit positive `Int` tokens:** Every MEM, LIST, FILE, and DIR handle encodes `(kind:4, host_tag:20, scope_tag:8, generation:19, slot:12)` (bit 63 is always `0`, so every valid token is `> 0`; raw pointers never cross into `.ok`). Lookups reject invalid, wrong-type, stale/ABA, exited-scope, hidden-isolated-scope, and foreign-host tokens with `-1` (`OK_PLAT_ERR_HANDLE`).
- **Root-confined POSIX filesystem:** Every path must be strictly relative (no leading/trailing `/`, no `//`, no `.` or `..`, no embedded NUL). Paths are walked component-by-component from `root_fd` with `openat(..., O_NOFOLLOW | O_CLOEXEC)`.
  - `plat_file_open*` opens existing regular files only (`O_NONBLOCK` during open + `S_ISREG` check so FIFOs/directories/symlinks never block or open, and existing files are never truncated).
  - `plat_file_create*` uses `O_CREAT | O_EXCL | O_NOFOLLOW` (mode `0600`) so existing files or symlinks are never accidentally overwritten (`-6` / `OK_PLAT_ERR_EXISTS`).
  - `plat_dir_open*` opens independent directory descriptors (`openat(root_fd, ".", ...)` for `""` / `"."`) and `plat_dir_next` uses `fstatat(..., AT_SYMLINK_NOFOLLOW)`. If `name_buf` is too small, it returns `status = -9` (`OK_PLAT_ERR_TOO_SMALL`) with required `name_len` and preserves the pending entry for retry after `plat_mem_resize`.
- **Errors vs. Traps:** Ordinary failures return negative `Int` error codes (or record `.status < 0`) with C status `0`. Returning nonzero from any `ok_host_*` adapter triggers OkLang trap status `8` (used only for corrupt/destroyed `Host`, `NULL` out pointers, invalid domain tag, injected traps, or `OK_PLAT_CANCEL_TRAP`).
- **Deterministic cleanup on exit, error, cancellation, or trap:** Call `ok_plat_scope_mark` before invoking `.ok` and `ok_plat_scope_rewind` afterward (or `ok_plat_host_destroy` at host end) to deterministically free all MEM/LIST allocations and close all FILE/DIR descriptors.

## Error Codes & Constants (`ok_plat.ok`)

| Code | Constant | Meaning |
|---:|---|---|
| `0` | `OK_PLAT_OK` | Success |
| `-1` | `OK_PLAT_ERR_HANDLE` | Invalid, stale, wrong-type, cross-host, or out-of-scope token |
| `-2` | `OK_PLAT_ERR_INVAL` | Invalid argument, bounds, byte value, or scope underflow |
| `-3` | `OK_PLAT_ERR_LIMIT` | Memory, handle, list, file size, dir entry, scope, or re-entry limit exceeded |
| `-4` | `OK_PLAT_ERR_PATH` | Unsafe/invalid path (absolute, `..`, NUL, symlink, trailing `/`) |
| `-5` | `OK_PLAT_ERR_NOT_FOUND` | File or directory does not exist |
| `-6` | `OK_PLAT_ERR_EXISTS` | File or directory already exists (prevents accidental overwrite) |
| `-7` | `OK_PLAT_ERR_DENIED` | Root disabled, mode mismatch, or OS permission error |
| `-8` | `OK_PLAT_ERR_TYPE` | Not a regular file / not a directory (e.g., FIFO or directory) |
| `-9` | `OK_PLAT_ERR_TOO_SMALL` | MEM buffer too small (`plat_dir_next` preserves entry for retry) |
| `-10` | `OK_PLAT_ERR_IO` | Underlying POSIX I/O error |
| `-11` | `OK_PLAT_ERR_CANCELLED` | Soft cancellation active (`OK_PLAT_CANCEL_ERROR`) |
| `-12` | `OK_PLAT_ERR_NOMEM` | System allocation failed |
| `-13` | `OK_PLAT_ERR_EMPTY` | `plat_list_pop` on empty list |

- Open modes: `1 = READ`, `2 = WRITE`, `3 = RW`.
- Directory entry kinds: `1 = FILE`, `2 = DIR`, `3 = SYMLINK`, `4 = OTHER`.

## Reusing in Domain Hosts (e.g. OkPhotos Bridge Pattern)

Because `use NAME;` in OkLang v0.7 resolves `NAME.ok` only as a regular sibling file in the same directory as the root `.ok` file (no paths, no symlinks):

1. **Copy `ok_plat.ok`** into your `.ok` module directory (e.g., `lang/linux/ok_plat.ok`) and add `use ok_plat;` at the top of any root module (`op_*.ok`) or helper (`flow_*.ok`) that needs platform ops. Because `ok_plat.ok` contains only `record` and `host fn` declarations, multiple root `.ok` files in the same binary can `use ok_plat;` without duplicate `ok_fn_*` symbols.
2. **Compile `ok_platform.c` and `ok_platform_host.c` once** into your application, type-checking `ok_platform_host.c` against `-include ok_plat.h` (from `./ok header ok_plat.ok > ok_plat.h`).
3. **Embed `ok_plat_bridge` as the FIRST member** of your stack-allocated domain context struct:

```c
#include "ok_platform.h"

#define MY_DOMAIN_TAG UINT64_C(0x4F4B50484F544F31)

typedef struct {
    ok_plat_bridge bridge; /* MUST be first member */
    /* borrowed domain state (never escapes this C stack frame) */
    my_catalog *cat;
    int processed;
} my_domain_ctx;

int ok_host_my_record_item(ok_host *ctx, int64_t id, int64_t *ok_out) {
    if (!ok_out) return 1;
    my_domain_ctx *dom = (my_domain_ctx *)ok_plat_domain_from_ctx(ctx, MY_DOMAIN_TAG);
    if (!dom) return 1; /* trap 8 on wrong domain tag or invalid bridge */
    dom->processed++;
    *ok_out = id;
    return 0;
}

int run_domain_workflow(ok_plat_host *plat, my_catalog *cat) {
    int mark = ok_plat_scope_mark(plat);
    if (ok_plat_call_enter(plat) != OK_PLAT_OK) return -1;

    my_domain_ctx dom = { .cat = cat, .processed = 0 };
    ok_plat_bridge_init(&dom.bridge, plat, MY_DOMAIN_TAG, &dom);

    int64_t res = 0;
    int status = ok_fn_my_workflow(ok_plat_bridge_as_host(&dom.bridge), &res);

    ok_plat_bridge_invalidate(&dom.bridge);
    ok_plat_scope_rewind(plat, mark);
    ok_plat_call_leave(plat);
    return status == 0 ? (int)res : -status;
}
```

- Both `ok_host_plat_*` adapters (via `ok_plat_host_from_ctx`) and `ok_host_my_*` adapters (via `ok_plat_domain_from_ctx(ctx, MY_DOMAIN_TAG)`) safely share the same opaque `ok_host *` under C11 6.7.2.1p15 without redefining `struct ok_host`.
- For isolated callbacks, wrap the call in `ok_plat_scope_enter_isolated(plat)` / `ok_plat_scope_exit(plat)` (or use `ok_plat_host_init_child` for a completely separate host ID and quotas). Inside an isolated scope, `.ok` cannot see outer tokens and cannot pop below `scope_floor` via `plat_scope_exit`.

- If the caller has its own cancel state, set `cancel_poll` and `cancel_user` in `ok_plat_config`; it is asked in addition to `external_cancel`.
- [`okcore/`](../okcore/README.md#memory-lists-and-files-in-callbacks) uses this pattern for HTTP and job callbacks; `okcore/inventory.ok` is a complete example.

## Building & Testing

```sh
# With a v0.7 ./ok binary:
sh platform/test.sh

# Or specifying explicit v0.7 compiler binaries (e.g., from scratch build/):
OK=./build/ok_v7 OK_OPT=./build/ok_v7_opt sh platform/test.sh
```
