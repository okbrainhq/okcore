/* ok_platform.h - Reusable OkLang v0.7 native Linux POSIX platform runtime & bridge.
 *
 * Provides:
 *   - Opaque Host bridge (`ok_plat_bridge`) for standalone `ok_plat_host` or
 *     domain-specific stack-allocated host structs (e.g., OkPhotos) without
 *     ever redefining `struct ok_host` across translation units.
 *   - Bounded scoped byte memory (`MEM`), dynamic `Int` lists (`LIST`),
 *     root-confined safe files (`FILE`), and rooted directory iterators (`DIR`).
 *   - Strictly positive 64-bit `Int` tokens validated per host, scope, type,
 *     and generation (never raw pointers; immune to ABA, cross-host, and
 *     escaped-scope misuse).
 *   - Deterministic cleanup on normal exit, errors, cancellation, and OkLang traps.
 *   - Zero mutable globals except an internal atomic monotonic host-ID generator.
 */
#ifndef OK_PLATFORM_H
#define OK_PLATFORM_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque OkLang v0.7 Host handle forward declaration.
 * Never define `struct ok_host` in any translation unit; pass pointers through
 * `ok_plat_as_host(&host)` or `ok_plat_bridge_as_host(&domain.bridge)`. */
typedef struct ok_host ok_host;

typedef struct ok_plat_host ok_plat_host;

/* ---------- Status / error codes (ordinary errors returned as Int, never traps) ---------- */

#define OK_PLAT_OK            0
#define OK_PLAT_ERR_HANDLE   (-1)  /* invalid, stale, wrong-type, cross-host, or out-of-scope token */
#define OK_PLAT_ERR_INVAL    (-2)  /* invalid argument, bounds, byte range, mode, or scope underflow */
#define OK_PLAT_ERR_LIMIT    (-3)  /* quota or handle/depth/size limit exceeded */
#define OK_PLAT_ERR_PATH     (-4)  /* invalid or unsafe path (absolute, '..', NUL, symlink, too long) */
#define OK_PLAT_ERR_NOT_FOUND (-5) /* target file or directory does not exist */
#define OK_PLAT_ERR_EXISTS   (-6)  /* target already exists (create/mkdir never clobbers) */
#define OK_PLAT_ERR_DENIED   (-7)  /* root disabled, handle mode mismatch, or OS permission error */
#define OK_PLAT_ERR_TYPE     (-8)  /* target is not a regular file / not a directory (e.g. FIFO/dir) */
#define OK_PLAT_ERR_TOO_SMALL (-9) /* destination MEM buffer too small (dir_next preserves entry) */
#define OK_PLAT_ERR_IO       (-10) /* underlying POSIX I/O error */
#define OK_PLAT_ERR_CANCELLED (-11) /* graceful cancellation active in soft-cancel mode */
#define OK_PLAT_ERR_NOMEM    (-12) /* system allocation failed */
#define OK_PLAT_ERR_EMPTY    (-13) /* list_pop on an empty list */

/* Open modes for `plat_file_open` / `plat_file_open_mem` (existing files only, never truncates). */
#define OK_PLAT_OPEN_READ    1
#define OK_PLAT_OPEN_WRITE   2
#define OK_PLAT_OPEN_RW      3

/* Directory entry kinds reported by `plat_dir_next`. */
#define OK_PLAT_ENTRY_FILE    1
#define OK_PLAT_ENTRY_DIR     2
#define OK_PLAT_ENTRY_SYMLINK 3
#define OK_PLAT_ENTRY_OTHER   4

/* Cancellation modes for effectful host calls (`plat_is_cancelled` always returns Bool). */
#define OK_PLAT_CANCEL_POLL   0  /* .ok polls plat_is_cancelled; ops continue unless caller stops */
#define OK_PLAT_CANCEL_ERROR  1  /* effectful ops return OK_PLAT_ERR_CANCELLED (-11) when cancelled */
#define OK_PLAT_CANCEL_TRAP   2  /* effectful ops return nonzero C status -> OkLang trap 8 */

/* Hard safety ceilings (cannot be exceeded by config). */
#define OK_PLAT_MAX_SCOPES       32
#define OK_PLAT_HARD_MAX_MEM     4096
#define OK_PLAT_HARD_MAX_LIST    4096
#define OK_PLAT_HARD_MAX_FILE    256
#define OK_PLAT_HARD_MAX_DIR     128
#define OK_PLAT_MAX_PATH         1024
#define OK_PLAT_MAX_COMPONENTS   32

/* Magic tags for bridge/host validation. */
#define OK_PLAT_BRIDGE_MAGIC UINT64_C(0x4F4B504C42524447) /* "OKPLBRDG" */
#define OK_PLAT_HOST_MAGIC   UINT64_C(0x4F4B504C484F5354) /* "OKPLHOST" */
#define OK_PLAT_DOMAIN_NONE  UINT64_C(0)

/* ---------- Documented host bridge ---------- */

/* Place `ok_plat_bridge` as the FIRST member of any domain-specific stack
 * context struct (for example in OkPhotos) so both `ok_host_plat_*` adapters
 * and domain-specific `ok_host_<domain>_*` adapters share one opaque `ok_host *`
 * safely under C11 6.7.2.1p15 without redefining `struct ok_host`.
 *
 * `ok_plat_host` itself embeds `ok_plat_bridge` as its first member, so
 * standalone callers can pass `ok_plat_as_host(&host)` directly. */
typedef struct ok_plat_bridge {
    uint64_t magic;       /* OK_PLAT_BRIDGE_MAGIC when initialized */
    uint64_t domain_tag;  /* caller-defined non-zero type tag for domain adapters */
    ok_plat_host *plat;   /* bound platform runtime (NULL if platform ops disabled) */
    void *domain;         /* borrowed pointer to caller's domain struct (never escapes) */
} ok_plat_bridge;

/* ---------- Configuration, results, and statistics ---------- */

typedef struct ok_plat_config {
    const char *root_path;              /* directory path to open as confinement root, or NULL */
    int root_fd;                        /* borrowed open O_DIRECTORY fd when >= 0 (ignored if root_path != NULL) */
    uint32_t max_mem_handles;           /* 0 -> default (64) */
    uint32_t max_list_handles;          /* 0 -> default (64) */
    uint32_t max_file_handles;          /* 0 -> default (32) */
    uint32_t max_dir_handles;           /* 0 -> default (16) */
    uint64_t max_mem_bytes;             /* total live MEM bytes across host; 0 -> default (16 MiB) */
    uint64_t max_single_alloc;          /* single MEM alloc/resize cap; 0 -> max_mem_bytes */
    uint64_t max_list_items_total;      /* total live Int items across lists; 0 -> default (1000000) */
    uint64_t max_list_items_single;     /* single list item cap; 0 -> max_list_items_total */
    uint64_t max_file_bytes;            /* max file write end offset; 0 -> default (64 MiB) */
    uint64_t max_dir_entries;           /* max entries yielded per DIR handle; 0 -> default (100000) */
    int cancel_mode;                    /* OK_PLAT_CANCEL_POLL / ERROR / TRAP */
    int max_call_depth;                 /* re-entry cap for callbacks; 0 -> default (1) */
    const _Atomic int *external_cancel; /* optional borrowed atomic flag (nonzero == cancelled) */
    bool (*cancel_poll)(void *user);    /* optional: asked after the flags, for a caller with its own cancel state */
    void *cancel_user;                  /* borrowed argument of cancel_poll */
} ok_plat_config;

typedef struct ok_plat_int_result {
    int64_t status;
    int64_t value;
} ok_plat_int_result;

typedef struct ok_plat_dir_entry {
    int64_t status;
    int64_t kind;
    int64_t name_len;
    int64_t size;
} ok_plat_dir_entry;

typedef struct ok_plat_stats {
    uint64_t host_id;
    uint32_t live_mem_handles;
    uint32_t live_list_handles;
    uint32_t live_file_handles;
    uint32_t live_dir_handles;
    uint64_t used_mem_bytes;
    uint64_t used_list_items;
    int scope_depth;
    int scope_floor;
    int call_depth;
    uint64_t trap_count;
} ok_plat_stats;

/* Internal slot forward declarations (opaque pointers stored inside ok_plat_host). */
typedef struct ok_plat_mem_slot  ok_plat_mem_slot;
typedef struct ok_plat_list_slot ok_plat_list_slot;
typedef struct ok_plat_file_slot ok_plat_file_slot;
typedef struct ok_plat_dir_slot  ok_plat_dir_slot;

/* Concrete platform host struct (stack-allocatable; ~512 bytes).
 * Always initialize with `ok_plat_host_init` / `ok_plat_host_init_child` and
 * tear down with `ok_plat_host_destroy`. */
struct ok_plat_host {
    ok_plat_bridge bridge; /* MUST remain first member */
    uint64_t magic;
    uint64_t host_id;
    uint32_t host_tag;
    bool active;

    int root_fd;
    bool owns_root_fd;

    ok_plat_config cfg;
    const _Atomic int *parent_cancel;
    _Atomic int cancelled;
    _Atomic int inject_trap; /* nonzero -> next effectful host adapter returns trap 8 */
    uint64_t trap_count;
    int call_depth;

    int scope_depth;
    int scope_floor;
    uint64_t next_scope_id;
    uint64_t scope_ids[OK_PLAT_MAX_SCOPES];
    uint8_t scope_tags[OK_PLAT_MAX_SCOPES];
    int scope_prev_floor[OK_PLAT_MAX_SCOPES];

    ok_plat_mem_slot *mem_slots;
    ok_plat_list_slot *list_slots;
    ok_plat_file_slot *file_slots;
    ok_plat_dir_slot *dir_slots;

    uint32_t live_mem_handles;
    uint32_t live_list_handles;
    uint32_t live_file_handles;
    uint32_t live_dir_handles;
    uint64_t used_mem_bytes;
    uint64_t used_list_items;
};

/* ---------- Lifecycle & bridge helpers ---------- */

ok_plat_config ok_plat_config_default(void);

int ok_plat_host_init(ok_plat_host *host, const ok_plat_config *cfg);

/* Initializes an isolated child host (fresh host_id, independent handles/scopes/limits)
 * that safely borrows `parent->root_fd` unless `cfg` supplies its own root. */
int ok_plat_host_init_child(ok_plat_host *child, const ok_plat_host *parent, const ok_plat_config *cfg);

void ok_plat_host_destroy(ok_plat_host *host);

/* Standalone bridge conversion (uses host->bridge). */
ok_host *ok_plat_as_host(ok_plat_host *host);

/* Attach optional domain tag + pointer directly onto a standalone ok_plat_host. */
void ok_plat_host_set_domain(ok_plat_host *host, uint64_t domain_tag, void *domain_ptr);

/* Initialize a domain struct's leading `ok_plat_bridge` member. */
void ok_plat_bridge_init(ok_plat_bridge *bridge, ok_plat_host *plat, uint64_t domain_tag, void *domain_ptr);

/* Invalidate a domain bridge after scope exit. */
void ok_plat_bridge_invalidate(ok_plat_bridge *bridge);

/* Convert a domain struct's leading `ok_plat_bridge` into opaque `ok_host *`. */
ok_host *ok_plat_bridge_as_host(ok_plat_bridge *bridge);

/* Resolve the bound `ok_plat_host *` from an opaque `ok_host *`. Returns NULL if invalid. */
ok_plat_host *ok_plat_host_from_ctx(ok_host *ctx);

/* Resolve a domain context pointer from an opaque `ok_host *`, verifying `expected_tag`.
 * Returns NULL if `ctx` is invalid, bridge magic fails, or domain_tag mismatches. */
void *ok_plat_domain_from_ctx(ok_host *ctx, uint64_t expected_tag);

/* ---------- Cancellation, fault injection, re-entry, and scopes ---------- */

void ok_plat_host_cancel(ok_plat_host *host);
void ok_plat_host_clear_cancel(ok_plat_host *host);
void ok_plat_host_set_cancel_mode(ok_plat_host *host, int cancel_mode);
void ok_plat_host_inject_trap(ok_plat_host *host, int count);
bool ok_plat_is_cancelled(const ok_plat_host *host);
bool ok_plat_should_trap(ok_plat_host *host);

int ok_plat_call_enter(ok_plat_host *host);
void ok_plat_call_leave(ok_plat_host *host);

int ok_plat_scope_mark(const ok_plat_host *host);
int64_t ok_plat_scope_enter(ok_plat_host *host);
int64_t ok_plat_scope_enter_isolated(ok_plat_host *host);
int64_t ok_plat_scope_exit(ok_plat_host *host);
/* Exit current scope only if above `scope_floor` (used by `.ok` host adapter). */
int64_t ok_plat_scope_exit_checked(ok_plat_host *host);
void ok_plat_scope_rewind(ok_plat_host *host, int target_depth);

int ok_plat_get_stats(const ok_plat_host *host, ok_plat_stats *out_stats);

/* ---------- Core bounded memory (MEM) ---------- */

int64_t ok_plat_mem_alloc(ok_plat_host *host, int64_t size);
int64_t ok_plat_mem_resize(ok_plat_host *host, int64_t tok, int64_t new_size);
int64_t ok_plat_mem_free(ok_plat_host *host, int64_t tok);
int64_t ok_plat_mem_len(ok_plat_host *host, int64_t tok);
int64_t ok_plat_mem_get(ok_plat_host *host, int64_t tok, int64_t index);
int64_t ok_plat_mem_set(ok_plat_host *host, int64_t tok, int64_t index, int64_t value);
int64_t ok_plat_mem_copy(ok_plat_host *host, int64_t dst_tok, int64_t dst_off,
                         int64_t src_tok, int64_t src_off, int64_t count);
int64_t ok_plat_mem_write_text(ok_plat_host *host, int64_t dst_tok, int64_t dst_off, const char *text);
int64_t ok_plat_mem_match_text(ok_plat_host *host, int64_t tok, int64_t off, int64_t count, const char *text);
int64_t ok_plat_mem_from_bytes(ok_plat_host *host, int64_t dst_tok, int64_t dst_off,
                               const uint8_t *src, int64_t src_len, int64_t src_off, int64_t count);
int64_t ok_plat_mem_to_bytes(ok_plat_host *host, int64_t src_tok, int64_t src_off,
                             uint8_t *dst, int64_t dst_len, int64_t dst_off, int64_t count);

/* C-side borrowed view for native codecs/kernels (e.g., passing MEM buffer to v0.6 Bytes fns).
 * Pointer stays valid only until the next resize/free/scope exit/destroy on `tok`. */
int ok_plat_mem_view(ok_plat_host *host, int64_t tok, uint8_t **out_ptr, int64_t *out_len);

/* ---------- Core dynamic Int list (LIST) ---------- */

int64_t ok_plat_list_new(ok_plat_host *host, int64_t initial_cap);
int64_t ok_plat_list_free(ok_plat_host *host, int64_t tok);
int64_t ok_plat_list_len(ok_plat_host *host, int64_t tok);
int64_t ok_plat_list_push(ok_plat_host *host, int64_t tok, int64_t value);
ok_plat_int_result ok_plat_list_get(ok_plat_host *host, int64_t tok, int64_t index);
int64_t ok_plat_list_set(ok_plat_host *host, int64_t tok, int64_t index, int64_t value);
ok_plat_int_result ok_plat_list_pop(ok_plat_host *host, int64_t tok);

int ok_plat_list_view(ok_plat_host *host, int64_t tok, int64_t **out_ptr, int64_t *out_len);

/* ---------- Core rooted safe files (FILE) ---------- */

int64_t ok_plat_file_open(ok_plat_host *host, const char *rel_path, int64_t mode);
int64_t ok_plat_file_open_mem(ok_plat_host *host, int64_t path_tok, int64_t path_off,
                              int64_t path_len, int64_t mode);
int64_t ok_plat_file_create(ok_plat_host *host, const char *rel_path);
int64_t ok_plat_file_create_mem(ok_plat_host *host, int64_t path_tok, int64_t path_off, int64_t path_len);
int64_t ok_plat_file_close(ok_plat_host *host, int64_t tok);
int64_t ok_plat_file_read(ok_plat_host *host, int64_t file_tok, int64_t mem_tok,
                          int64_t file_off, int64_t mem_off, int64_t count);
int64_t ok_plat_file_write(ok_plat_host *host, int64_t file_tok, int64_t mem_tok,
                           int64_t file_off, int64_t mem_off, int64_t count);
int64_t ok_plat_file_sync(ok_plat_host *host, int64_t file_tok);
int64_t ok_plat_file_size(ok_plat_host *host, int64_t file_tok);

int ok_plat_file_fd(ok_plat_host *host, int64_t tok, int *out_fd, uint32_t *out_mode);

/* ---------- Core rooted safe directories (DIR) ---------- */

int64_t ok_plat_dir_open(ok_plat_host *host, const char *rel_path);
int64_t ok_plat_dir_open_mem(ok_plat_host *host, int64_t path_tok, int64_t path_off, int64_t path_len);
ok_plat_dir_entry ok_plat_dir_next(ok_plat_host *host, int64_t dir_tok, int64_t name_mem_tok);
int64_t ok_plat_dir_close(ok_plat_host *host, int64_t dir_tok);
int64_t ok_plat_mkdir(ok_plat_host *host, const char *rel_path);
int64_t ok_plat_mkdir_mem(ok_plat_host *host, int64_t path_tok, int64_t path_off, int64_t path_len);

#ifdef __cplusplus
}
#endif

#endif /* OK_PLATFORM_H */
