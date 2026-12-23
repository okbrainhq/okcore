/* ok_platform.c - First-party C11 Linux POSIX implementation of ok_platform.h.
 *
 * Security & safety invariants:
 *   - Every handle token is a strictly positive 64-bit Int encoding:
 *       bits 59..62 (4b)  : resource kind (1=MEM, 2=LIST, 3=FILE, 4=DIR)
 *       bits 39..58 (20b) : non-zero host_tag (unique per host from atomic seq)
 *       bits 31..38 (8b)  : non-zero scope_tag
 *       bits 12..30 (19b) : non-zero per-slot generation (bumped on alloc & free)
 *       bits  0..11 (12b) : slot index
 *   - No raw pointers ever leave C as tokens; no global state except the atomic
 *     host-ID sequence counter `g_ok_plat_host_seq`.
 *   - All filesystem paths are strictly relative, NUL-free, '..'-free, and walked
 *     component-by-component from `host->root_fd` using `openat(..., O_NOFOLLOW |
 *     O_CLOEXEC)` so neither intermediate nor leaf symlinks can escape the root.
 *   - `file_open` opens existing regular files only (never O_CREAT, never O_TRUNC,
 *     verifies `S_ISREG`). `file_create` uses `O_CREAT | O_EXCL | O_NOFOLLOW` so
 *     existing files or symlinks are never accidentally overwritten.
 */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE /* O_NOFOLLOW alongside _POSIX_C_SOURCE on Darwin */
#endif
#define _FILE_OFFSET_BITS 64

#include "ok_platform.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

_Static_assert(sizeof(off_t) == 8, "ok_platform requires 64-bit off_t");

/* Only mutable file-scope state: thread-safe monotonic host ID sequence. */
static _Atomic uint64_t g_ok_plat_host_seq = 0;

/* Resource kind tags (4 bits, 1..15). */
enum {
    KIND_MEM  = 1u,
    KIND_LIST = 2u,
    KIND_FILE = 3u,
    KIND_DIR  = 4u
};

/* Token bit shifts & masks (63 non-negative bits; bit 63 always 0). */
#define TOK_SLOT_MASK   UINT64_C(0xFFF)
#define TOK_GEN_SHIFT   12
#define TOK_GEN_MASK    UINT64_C(0x7FFFF)
#define TOK_SCOPE_SHIFT 31
#define TOK_SCOPE_MASK  UINT64_C(0xFF)
#define TOK_HOST_SHIFT  39
#define TOK_HOST_MASK   UINT64_C(0xFFFFF)
#define TOK_KIND_SHIFT  59
#define TOK_KIND_MASK   UINT64_C(0xF)

#define DEFAULT_MAX_MEM_HANDLES       64u
#define DEFAULT_MAX_LIST_HANDLES      64u
#define DEFAULT_MAX_FILE_HANDLES      32u
#define DEFAULT_MAX_DIR_HANDLES       16u
#define DEFAULT_MAX_MEM_BYTES         (UINT64_C(16) * 1024u * 1024u)
#define DEFAULT_MAX_LIST_ITEMS_TOTAL  UINT64_C(1000000)
#define DEFAULT_MAX_FILE_BYTES        (UINT64_C(64) * 1024u * 1024u)
#define DEFAULT_MAX_DIR_ENTRIES       UINT64_C(100000)
#define DEFAULT_MAX_CALL_DEPTH        1
#define MAX_COMPONENT_LEN             255u

struct ok_plat_mem_slot {
    bool in_use;
    uint32_t generation;
    int scope_depth;
    uint64_t scope_id;
    uint8_t scope_tag;
    uint8_t *data;
    int64_t len;
};

struct ok_plat_list_slot {
    bool in_use;
    uint32_t generation;
    int scope_depth;
    uint64_t scope_id;
    uint8_t scope_tag;
    int64_t *items;
    int64_t len;
    int64_t cap;
};

struct ok_plat_file_slot {
    bool in_use;
    uint32_t generation;
    int scope_depth;
    uint64_t scope_id;
    uint8_t scope_tag;
    int fd;
    uint32_t mode; /* OK_PLAT_OPEN_READ / WRITE / RW */
};

struct ok_plat_dir_slot {
    bool in_use;
    uint32_t generation;
    int scope_depth;
    uint64_t scope_id;
    uint8_t scope_tag;
    DIR *dir;
    uint64_t emitted_count;
    bool has_pending;
    char *pending_name;
    int64_t pending_name_len;
    int64_t pending_kind;
    int64_t pending_size;
};

/* ---------- Internal helpers ---------- */

static uint32_t next_gen(uint32_t g) {
    g = (g + 1u) & (uint32_t)TOK_GEN_MASK;
    return g == 0u ? 1u : g;
}

static uint8_t scope_id_to_tag(uint64_t sid) {
    return (uint8_t)(1u + ((sid - 1u) % 255u));
}

static int64_t make_token(uint32_t kind, uint32_t host_tag, uint8_t scope_tag,
                          uint32_t gen, uint32_t slot) {
    uint64_t raw = ((uint64_t)(kind & TOK_KIND_MASK) << TOK_KIND_SHIFT)
                 | ((uint64_t)(host_tag & TOK_HOST_MASK) << TOK_HOST_SHIFT)
                 | ((uint64_t)(scope_tag & TOK_SCOPE_MASK) << TOK_SCOPE_SHIFT)
                 | ((uint64_t)(gen & TOK_GEN_MASK) << TOK_GEN_SHIFT)
                 | ((uint64_t)(slot & TOK_SLOT_MASK));
    return (int64_t)raw;
}

static bool decode_token(const ok_plat_host *host, int64_t tok, uint32_t expected_kind,
                         uint32_t cap, uint32_t *out_slot, uint32_t *out_gen,
                         uint8_t *out_scope_tag) {
    if (!host || !host->active || host->magic != OK_PLAT_HOST_MAGIC || tok <= 0) {
        return false;
    }
    const uint64_t raw = (uint64_t)tok;
    const uint32_t kind      = (uint32_t)((raw >> TOK_KIND_SHIFT) & TOK_KIND_MASK);
    const uint32_t host_tag  = (uint32_t)((raw >> TOK_HOST_SHIFT) & TOK_HOST_MASK);
    const uint8_t  scope_tag = (uint8_t)((raw >> TOK_SCOPE_SHIFT) & TOK_SCOPE_MASK);
    const uint32_t gen       = (uint32_t)((raw >> TOK_GEN_SHIFT) & TOK_GEN_MASK);
    const uint32_t slot      = (uint32_t)(raw & TOK_SLOT_MASK);

    if (kind != expected_kind || host_tag != host->host_tag || gen == 0u || scope_tag == 0u) {
        return false;
    }
    if (slot >= cap) {
        return false;
    }
    *out_slot = slot;
    *out_gen = gen;
    *out_scope_tag = scope_tag;
    return true;
}

static bool scope_visible(const ok_plat_host *host, int depth, uint64_t sid, uint8_t stag,
                          uint8_t tok_stag) {
    if (stag != tok_stag) return false;
    if (depth < host->scope_floor || depth > host->scope_depth) return false;
    return host->scope_ids[depth] == sid;
}

static bool host_valid(const ok_plat_host *host) {
    return host != NULL && host->active && host->magic == OK_PLAT_HOST_MAGIC;
}

static bool soft_cancelled(const ok_plat_host *host) {
    return host->cfg.cancel_mode == OK_PLAT_CANCEL_ERROR && ok_plat_is_cancelled(host);
}

static ok_plat_mem_slot *lookup_mem(ok_plat_host *host, int64_t tok) {
    uint32_t idx, gen;
    uint8_t stag;
    if (!decode_token(host, tok, KIND_MEM, host->cfg.max_mem_handles, &idx, &gen, &stag)) {
        return NULL;
    }
    ok_plat_mem_slot *s = &host->mem_slots[idx];
    if (!s->in_use || s->generation != gen) return NULL;
    if (!scope_visible(host, s->scope_depth, s->scope_id, s->scope_tag, stag)) return NULL;
    return s;
}

static ok_plat_list_slot *lookup_list(ok_plat_host *host, int64_t tok) {
    uint32_t idx, gen;
    uint8_t stag;
    if (!decode_token(host, tok, KIND_LIST, host->cfg.max_list_handles, &idx, &gen, &stag)) {
        return NULL;
    }
    ok_plat_list_slot *s = &host->list_slots[idx];
    if (!s->in_use || s->generation != gen) return NULL;
    if (!scope_visible(host, s->scope_depth, s->scope_id, s->scope_tag, stag)) return NULL;
    return s;
}

static ok_plat_file_slot *lookup_file(ok_plat_host *host, int64_t tok) {
    uint32_t idx, gen;
    uint8_t stag;
    if (!decode_token(host, tok, KIND_FILE, host->cfg.max_file_handles, &idx, &gen, &stag)) {
        return NULL;
    }
    ok_plat_file_slot *s = &host->file_slots[idx];
    if (!s->in_use || s->generation != gen) return NULL;
    if (!scope_visible(host, s->scope_depth, s->scope_id, s->scope_tag, stag)) return NULL;
    return s;
}

static ok_plat_dir_slot *lookup_dir(ok_plat_host *host, int64_t tok) {
    uint32_t idx, gen;
    uint8_t stag;
    if (!decode_token(host, tok, KIND_DIR, host->cfg.max_dir_handles, &idx, &gen, &stag)) {
        return NULL;
    }
    ok_plat_dir_slot *s = &host->dir_slots[idx];
    if (!s->in_use || s->generation != gen) return NULL;
    if (!scope_visible(host, s->scope_depth, s->scope_id, s->scope_tag, stag)) return NULL;
    return s;
}

static void release_mem_slot(ok_plat_host *host, ok_plat_mem_slot *s) {
    if (!s->in_use) return;
    free(s->data);
    s->data = NULL;
    if ((uint64_t)s->len <= host->used_mem_bytes) {
        host->used_mem_bytes -= (uint64_t)s->len;
    } else {
        host->used_mem_bytes = 0;
    }
    s->len = 0;
    s->in_use = false;
    s->generation = next_gen(s->generation);
    if (host->live_mem_handles > 0) host->live_mem_handles--;
}

static void release_list_slot(ok_plat_host *host, ok_plat_list_slot *s) {
    if (!s->in_use) return;
    free(s->items);
    s->items = NULL;
    if ((uint64_t)s->len <= host->used_list_items) {
        host->used_list_items -= (uint64_t)s->len;
    } else {
        host->used_list_items = 0;
    }
    s->len = 0;
    s->cap = 0;
    s->in_use = false;
    s->generation = next_gen(s->generation);
    if (host->live_list_handles > 0) host->live_list_handles--;
}

static void release_file_slot(ok_plat_host *host, ok_plat_file_slot *s) {
    if (!s->in_use) return;
    if (s->fd >= 0) {
        close(s->fd);
        s->fd = -1;
    }
    s->mode = 0;
    s->in_use = false;
    s->generation = next_gen(s->generation);
    if (host->live_file_handles > 0) host->live_file_handles--;
}

static void release_dir_slot(ok_plat_host *host, ok_plat_dir_slot *s) {
    if (!s->in_use) return;
    if (s->dir != NULL) {
        closedir(s->dir);
        s->dir = NULL;
    }
    free(s->pending_name);
    s->pending_name = NULL;
    s->has_pending = false;
    s->pending_name_len = 0;
    s->pending_kind = 0;
    s->pending_size = 0;
    s->emitted_count = 0;
    s->in_use = false;
    s->generation = next_gen(s->generation);
    if (host->live_dir_handles > 0) host->live_dir_handles--;
}

static void cleanup_scope_depth(ok_plat_host *host, int depth) {
    for (uint32_t i = 0; i < host->cfg.max_mem_handles; i++) {
        if (host->mem_slots[i].in_use && host->mem_slots[i].scope_depth == depth) {
            release_mem_slot(host, &host->mem_slots[i]);
        }
    }
    for (uint32_t i = 0; i < host->cfg.max_list_handles; i++) {
        if (host->list_slots[i].in_use && host->list_slots[i].scope_depth == depth) {
            release_list_slot(host, &host->list_slots[i]);
        }
    }
    for (uint32_t i = 0; i < host->cfg.max_file_handles; i++) {
        if (host->file_slots[i].in_use && host->file_slots[i].scope_depth == depth) {
            release_file_slot(host, &host->file_slots[i]);
        }
    }
    for (uint32_t i = 0; i < host->cfg.max_dir_handles; i++) {
        if (host->dir_slots[i].in_use && host->dir_slots[i].scope_depth == depth) {
            release_dir_slot(host, &host->dir_slots[i]);
        }
    }
}

static int map_open_errno(int err) {
    switch (err) {
    case ENOENT:  return OK_PLAT_ERR_NOT_FOUND;
    case EEXIST:  return OK_PLAT_ERR_EXISTS;
    case ELOOP:   return OK_PLAT_ERR_PATH;
    case ENOTDIR:
    case EISDIR:
    case ENXIO:   return OK_PLAT_ERR_TYPE;
    case EACCES:
    case EPERM:
    case EROFS:   return OK_PLAT_ERR_DENIED;
    case ENOMEM:  return OK_PLAT_ERR_NOMEM;
    case EMFILE:
    case ENFILE:  return OK_PLAT_ERR_LIMIT;
    case ENAMETOOLONG:
    case EINVAL:  return OK_PLAT_ERR_PATH;
    default:      return OK_PLAT_ERR_IO;
    }
}

/* Parse a strictly relative path into components, rejecting absolute paths,
 * embedded NULs, empty segments ('//', trailing '/'), '.' and '..'.
 * If `allow_root_empty` is true, "" and "." yield *out_count = 0 (root dir). */
typedef struct {
    char comps[OK_PLAT_MAX_COMPONENTS][MAX_COMPONENT_LEN + 1];
    int count;
} parsed_path;

static int parse_relative_path(const char *path, size_t len, bool allow_root_empty, parsed_path *out) {
    out->count = 0;
    if (!path && len > 0) return OK_PLAT_ERR_PATH;
    if (len > OK_PLAT_MAX_PATH) return OK_PLAT_ERR_PATH;
    if (len > 0 && memchr(path, '\0', len) != NULL) return OK_PLAT_ERR_PATH;

    if (len == 0) {
        return allow_root_empty ? OK_PLAT_OK : OK_PLAT_ERR_PATH;
    }
    if (len == 1 && path[0] == '.') {
        return allow_root_empty ? OK_PLAT_OK : OK_PLAT_ERR_PATH;
    }
    if (path[0] == '/' || path[len - 1] == '/') {
        return OK_PLAT_ERR_PATH;
    }

    size_t pos = 0;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && path[pos] != '/') pos++;
        size_t clen = pos - start;
        if (clen == 0 || clen > MAX_COMPONENT_LEN) return OK_PLAT_ERR_PATH;
        if (clen == 1 && path[start] == '.') return OK_PLAT_ERR_PATH;
        if (clen == 2 && path[start] == '.' && path[start + 1] == '.') return OK_PLAT_ERR_PATH;
        if (out->count >= OK_PLAT_MAX_COMPONENTS) return OK_PLAT_ERR_PATH;

        memcpy(out->comps[out->count], path + start, clen);
        out->comps[out->count][clen] = '\0';
        out->count++;

        if (pos < len) {
            pos++; /* skip '/' */
            if (pos == len) return OK_PLAT_ERR_PATH; /* trailing '/' */
        }
    }
    return OK_PLAT_OK;
}

/* Walk intermediate directory components [0 .. count-2] starting from `root_fd`
 * with `O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC`.
 * On success, stores the parent dirfd in `*out_parent_fd` and sets `*out_owned`
 * to true if caller must `close(*out_parent_fd)` (false when it equals root_fd). */
static int walk_parent_dir(int root_fd, const parsed_path *pp, int *out_parent_fd, bool *out_owned) {
    int cur = root_fd;
    bool owned = false;
    for (int i = 0; i < pp->count - 1; i++) {
        int next_fd = openat(cur, pp->comps[i], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (next_fd < 0) {
            int saved_err = errno;
            if (saved_err == ENOTDIR) {
                struct stat st;
                if (fstatat(cur, pp->comps[i], &st, AT_SYMLINK_NOFOLLOW) == 0 &&
                    S_ISLNK(st.st_mode)) {
                    if (owned) close(cur);
                    return OK_PLAT_ERR_PATH;
                }
            }
            if (owned) close(cur);
            return map_open_errno(saved_err);
        }
        if (owned) close(cur);
        cur = next_fd;
        owned = true;
    }
    *out_parent_fd = cur;
    *out_owned = owned;
    return OK_PLAT_OK;
}

/* ---------- Lifecycle & bridge ---------- */

ok_plat_config ok_plat_config_default(void) {
    ok_plat_config c;
    memset(&c, 0, sizeof c);
    c.root_path = NULL;
    c.root_fd = -1;
    c.max_mem_handles = DEFAULT_MAX_MEM_HANDLES;
    c.max_list_handles = DEFAULT_MAX_LIST_HANDLES;
    c.max_file_handles = DEFAULT_MAX_FILE_HANDLES;
    c.max_dir_handles = DEFAULT_MAX_DIR_HANDLES;
    c.max_mem_bytes = DEFAULT_MAX_MEM_BYTES;
    c.max_single_alloc = DEFAULT_MAX_MEM_BYTES;
    c.max_list_items_total = DEFAULT_MAX_LIST_ITEMS_TOTAL;
    c.max_list_items_single = DEFAULT_MAX_LIST_ITEMS_TOTAL;
    c.max_file_bytes = DEFAULT_MAX_FILE_BYTES;
    c.max_dir_entries = DEFAULT_MAX_DIR_ENTRIES;
    c.cancel_mode = OK_PLAT_CANCEL_POLL;
    c.max_call_depth = DEFAULT_MAX_CALL_DEPTH;
    c.external_cancel = NULL;
    return c;
}

static uint32_t clamp_u32(uint32_t v, uint32_t def, uint32_t hard_max) {
    if (v == 0u) v = def;
    return v > hard_max ? hard_max : v;
}

static int init_host_common(ok_plat_host *host, const ok_plat_config *in_cfg, int inherited_root_fd) {
    if (!host) return OK_PLAT_ERR_INVAL;
    memset(host, 0, sizeof *host);
    host->root_fd = -1;

    ok_plat_config cfg = in_cfg ? *in_cfg : ok_plat_config_default();
    cfg.max_mem_handles = clamp_u32(cfg.max_mem_handles, DEFAULT_MAX_MEM_HANDLES, OK_PLAT_HARD_MAX_MEM);
    cfg.max_list_handles = clamp_u32(cfg.max_list_handles, DEFAULT_MAX_LIST_HANDLES, OK_PLAT_HARD_MAX_LIST);
    cfg.max_file_handles = clamp_u32(cfg.max_file_handles, DEFAULT_MAX_FILE_HANDLES, OK_PLAT_HARD_MAX_FILE);
    cfg.max_dir_handles = clamp_u32(cfg.max_dir_handles, DEFAULT_MAX_DIR_HANDLES, OK_PLAT_HARD_MAX_DIR);
    if (cfg.max_mem_bytes == 0u) cfg.max_mem_bytes = DEFAULT_MAX_MEM_BYTES;
    if (cfg.max_single_alloc == 0u || cfg.max_single_alloc > cfg.max_mem_bytes) {
        cfg.max_single_alloc = cfg.max_mem_bytes;
    }
    if (cfg.max_list_items_total == 0u) cfg.max_list_items_total = DEFAULT_MAX_LIST_ITEMS_TOTAL;
    if (cfg.max_list_items_single == 0u || cfg.max_list_items_single > cfg.max_list_items_total) {
        cfg.max_list_items_single = cfg.max_list_items_total;
    }
    if (cfg.max_file_bytes == 0u) cfg.max_file_bytes = DEFAULT_MAX_FILE_BYTES;
    if (cfg.max_file_bytes > (uint64_t)INT64_MAX) cfg.max_file_bytes = (uint64_t)INT64_MAX;
    if (cfg.max_dir_entries == 0u) cfg.max_dir_entries = DEFAULT_MAX_DIR_ENTRIES;
    if (cfg.max_call_depth <= 0) cfg.max_call_depth = DEFAULT_MAX_CALL_DEPTH;
    if (cfg.cancel_mode != OK_PLAT_CANCEL_POLL &&
        cfg.cancel_mode != OK_PLAT_CANCEL_ERROR &&
        cfg.cancel_mode != OK_PLAT_CANCEL_TRAP) {
        return OK_PLAT_ERR_INVAL;
    }

    /* Open or validate confinement root directory. */
    if (cfg.root_path != NULL) {
        int rfd = open(cfg.root_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (rfd < 0) {
            return map_open_errno(errno);
        }
        host->root_fd = rfd;
        host->owns_root_fd = true;
    } else if (cfg.root_fd >= 0) {
        struct stat st;
        if (fstat(cfg.root_fd, &st) != 0 || !S_ISDIR(st.st_mode)) {
            return OK_PLAT_ERR_TYPE;
        }
        host->root_fd = cfg.root_fd;
        host->owns_root_fd = false;
    } else if (inherited_root_fd >= 0) {
        struct stat st;
        if (fstat(inherited_root_fd, &st) != 0 || !S_ISDIR(st.st_mode)) {
            return OK_PLAT_ERR_TYPE;
        }
        host->root_fd = inherited_root_fd;
        host->owns_root_fd = false;
    }

    host->mem_slots  = calloc(cfg.max_mem_handles, sizeof(ok_plat_mem_slot));
    host->list_slots = calloc(cfg.max_list_handles, sizeof(ok_plat_list_slot));
    host->file_slots = calloc(cfg.max_file_handles, sizeof(ok_plat_file_slot));
    host->dir_slots  = calloc(cfg.max_dir_handles, sizeof(ok_plat_dir_slot));
    if (!host->mem_slots || !host->list_slots || !host->file_slots || !host->dir_slots) {
        free(host->mem_slots);
        free(host->list_slots);
        free(host->file_slots);
        free(host->dir_slots);
        if (host->owns_root_fd && host->root_fd >= 0) close(host->root_fd);
        memset(host, 0, sizeof *host);
        host->root_fd = -1;
        return OK_PLAT_ERR_NOMEM;
    }

    for (uint32_t i = 0; i < cfg.max_file_handles; i++) {
        host->file_slots[i].fd = -1;
    }

    const uint64_t seq = atomic_fetch_add_explicit(&g_ok_plat_host_seq, 1u, memory_order_relaxed) + 1u;
    host->host_id = seq;
    host->host_tag = (uint32_t)(1u + ((seq - 1u) % (uint64_t)TOK_HOST_MASK));
    host->cfg = cfg;
    atomic_init(&host->cancelled, 0);
    atomic_init(&host->inject_trap, 0);
    host->scope_depth = 0;
    host->scope_floor = 0;
    host->next_scope_id = 1u;
    host->scope_ids[0] = 1u;
    host->scope_tags[0] = scope_id_to_tag(1u);
    host->scope_prev_floor[0] = 0;

    host->magic = OK_PLAT_HOST_MAGIC;
    host->active = true;
    ok_plat_bridge_init(&host->bridge, host, OK_PLAT_DOMAIN_NONE, NULL);
    return OK_PLAT_OK;
}

int ok_plat_host_init(ok_plat_host *host, const ok_plat_config *cfg) {
    return init_host_common(host, cfg, -1);
}

int ok_plat_host_init_child(ok_plat_host *child, const ok_plat_host *parent, const ok_plat_config *cfg) {
    if (!host_valid(parent)) return OK_PLAT_ERR_HANDLE;
    ok_plat_config local = cfg ? *cfg : parent->cfg;
    if (!cfg) {
        /* Inherit borrowed root_fd rather than reopening root_path, and chain cancel. */
        local.root_path = NULL;
        local.root_fd = parent->root_fd;
    }
    int rc = init_host_common(child, &local, parent->root_fd);
    if (rc == OK_PLAT_OK && !cfg) {
        child->parent_cancel = &parent->cancelled;
    }
    return rc;
}

void ok_plat_host_destroy(ok_plat_host *host) {
    if (!host) return;
    if (host->magic != OK_PLAT_HOST_MAGIC) return;

    /* Tear down all scopes from top to root 0. */
    for (int d = host->scope_depth; d >= 0; d--) {
        cleanup_scope_depth(host, d);
    }
    if (host->owns_root_fd && host->root_fd >= 0) {
        close(host->root_fd);
    }
    free(host->mem_slots);
    free(host->list_slots);
    free(host->file_slots);
    free(host->dir_slots);

    host->mem_slots = NULL;
    host->list_slots = NULL;
    host->file_slots = NULL;
    host->dir_slots = NULL;
    host->root_fd = -1;
    host->owns_root_fd = false;
    host->active = false;
    host->magic = 0;
    ok_plat_bridge_invalidate(&host->bridge);
}

ok_host *ok_plat_as_host(ok_plat_host *host) {
    if (!host_valid(host)) return NULL;
    return ok_plat_bridge_as_host(&host->bridge);
}

void ok_plat_host_set_domain(ok_plat_host *host, uint64_t domain_tag, void *domain_ptr) {
    if (!host_valid(host)) return;
    host->bridge.domain_tag = domain_tag;
    host->bridge.domain = domain_ptr;
}

void ok_plat_bridge_init(ok_plat_bridge *bridge, ok_plat_host *plat,
                         uint64_t domain_tag, void *domain_ptr) {
    if (!bridge) return;
    bridge->magic = OK_PLAT_BRIDGE_MAGIC;
    bridge->domain_tag = domain_tag;
    bridge->plat = plat;
    bridge->domain = domain_ptr;
}

void ok_plat_bridge_invalidate(ok_plat_bridge *bridge) {
    if (!bridge) return;
    bridge->magic = 0;
    bridge->domain_tag = 0;
    bridge->plat = NULL;
    bridge->domain = NULL;
}

ok_host *ok_plat_bridge_as_host(ok_plat_bridge *bridge) {
    if (!bridge || bridge->magic != OK_PLAT_BRIDGE_MAGIC) return NULL;
    return (ok_host *)(void *)bridge;
}

ok_plat_host *ok_plat_host_from_ctx(ok_host *ctx) {
    if (!ctx) return NULL;
    ok_plat_bridge *b = (ok_plat_bridge *)(void *)ctx;
    if (b->magic != OK_PLAT_BRIDGE_MAGIC || !b->plat) return NULL;
    if (!host_valid(b->plat)) return NULL;
    return b->plat;
}

void *ok_plat_domain_from_ctx(ok_host *ctx, uint64_t expected_tag) {
    if (!ctx || expected_tag == OK_PLAT_DOMAIN_NONE) return NULL;
    ok_plat_bridge *b = (ok_plat_bridge *)(void *)ctx;
    if (b->magic != OK_PLAT_BRIDGE_MAGIC) return NULL;
    if (b->domain_tag != expected_tag) return NULL;
    return b->domain;
}

/* ---------- Cancellation, traps, re-entry, scopes, stats ---------- */

void ok_plat_host_cancel(ok_plat_host *host) {
    if (!host_valid(host)) return;
    atomic_store_explicit(&host->cancelled, 1, memory_order_release);
}

void ok_plat_host_clear_cancel(ok_plat_host *host) {
    if (!host_valid(host)) return;
    atomic_store_explicit(&host->cancelled, 0, memory_order_release);
}

void ok_plat_host_set_cancel_mode(ok_plat_host *host, int cancel_mode) {
    if (!host_valid(host)) return;
    if (cancel_mode == OK_PLAT_CANCEL_POLL ||
        cancel_mode == OK_PLAT_CANCEL_ERROR ||
        cancel_mode == OK_PLAT_CANCEL_TRAP) {
        host->cfg.cancel_mode = cancel_mode;
    }
}

void ok_plat_host_inject_trap(ok_plat_host *host, int count) {
    if (!host_valid(host)) return;
    atomic_store_explicit(&host->inject_trap, count < 0 ? 0 : count, memory_order_release);
}

bool ok_plat_is_cancelled(const ok_plat_host *host) {
    if (!host_valid(host)) return true;
    if (atomic_load_explicit(&host->cancelled, memory_order_acquire) != 0) return true;
    if (host->cfg.external_cancel != NULL &&
        atomic_load_explicit(host->cfg.external_cancel, memory_order_acquire) != 0) {
        return true;
    }
    if (host->parent_cancel != NULL &&
        atomic_load_explicit(host->parent_cancel, memory_order_acquire) != 0) {
        return true;
    }
    return host->cfg.cancel_poll != NULL && host->cfg.cancel_poll(host->cfg.cancel_user);
}

bool ok_plat_should_trap(ok_plat_host *host) {
    if (!host_valid(host)) return true;
    int inj = atomic_load_explicit(&host->inject_trap, memory_order_acquire);
    if (inj > 0) {
        atomic_fetch_sub_explicit(&host->inject_trap, 1, memory_order_acq_rel);
        host->trap_count++;
        return true;
    }
    if (host->cfg.cancel_mode == OK_PLAT_CANCEL_TRAP && ok_plat_is_cancelled(host)) {
        host->trap_count++;
        return true;
    }
    return false;
}

int ok_plat_call_enter(ok_plat_host *host) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (host->call_depth >= host->cfg.max_call_depth) return OK_PLAT_ERR_LIMIT;
    host->call_depth++;
    return OK_PLAT_OK;
}

void ok_plat_call_leave(ok_plat_host *host) {
    if (!host_valid(host)) return;
    if (host->call_depth > 0) host->call_depth--;
}

int ok_plat_scope_mark(const ok_plat_host *host) {
    if (!host_valid(host)) return -1;
    return host->scope_depth;
}

static int64_t scope_enter_impl(ok_plat_host *host, bool isolated) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    if (host->scope_depth + 1 >= OK_PLAT_MAX_SCOPES) return OK_PLAT_ERR_LIMIT;

    int next_d = host->scope_depth + 1;
    host->next_scope_id++;
    host->scope_depth = next_d;
    host->scope_ids[next_d] = host->next_scope_id;
    host->scope_tags[next_d] = scope_id_to_tag(host->next_scope_id);
    host->scope_prev_floor[next_d] = host->scope_floor;
    if (isolated) {
        host->scope_floor = next_d;
    }
    return (int64_t)next_d;
}

int64_t ok_plat_scope_enter(ok_plat_host *host) {
    return scope_enter_impl(host, false);
}

int64_t ok_plat_scope_enter_isolated(ok_plat_host *host) {
    return scope_enter_impl(host, true);
}

int64_t ok_plat_scope_exit(ok_plat_host *host) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (host->scope_depth <= 0) return OK_PLAT_ERR_INVAL;

    int d = host->scope_depth;
    cleanup_scope_depth(host, d);
    host->scope_floor = host->scope_prev_floor[d];
    host->scope_ids[d] = 0;
    host->scope_tags[d] = 0;
    host->scope_depth = d - 1;
    return OK_PLAT_OK;
}

int64_t ok_plat_scope_exit_checked(ok_plat_host *host) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (host->scope_depth <= host->scope_floor) return OK_PLAT_ERR_INVAL;
    return ok_plat_scope_exit(host);
}

void ok_plat_scope_rewind(ok_plat_host *host, int target_depth) {
    if (!host_valid(host)) return;
    if (target_depth < 0) target_depth = 0;
    while (host->scope_depth > target_depth) {
        (void)ok_plat_scope_exit(host);
    }
}

int ok_plat_get_stats(const ok_plat_host *host, ok_plat_stats *out_stats) {
    if (!host_valid(host) || !out_stats) return OK_PLAT_ERR_INVAL;
    out_stats->host_id = host->host_id;
    out_stats->live_mem_handles = host->live_mem_handles;
    out_stats->live_list_handles = host->live_list_handles;
    out_stats->live_file_handles = host->live_file_handles;
    out_stats->live_dir_handles = host->live_dir_handles;
    out_stats->used_mem_bytes = host->used_mem_bytes;
    out_stats->used_list_items = host->used_list_items;
    out_stats->scope_depth = host->scope_depth;
    out_stats->scope_floor = host->scope_floor;
    out_stats->call_depth = host->call_depth;
    out_stats->trap_count = host->trap_count;
    return OK_PLAT_OK;
}

/* ---------- Bounded memory (MEM) ---------- */

int64_t ok_plat_mem_alloc(ok_plat_host *host, int64_t size) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    if (size < 0) return OK_PLAT_ERR_INVAL;
    if ((uint64_t)size > host->cfg.max_single_alloc) return OK_PLAT_ERR_LIMIT;
    if ((uint64_t)size > host->cfg.max_mem_bytes - host->used_mem_bytes) return OK_PLAT_ERR_LIMIT;
    if ((uint64_t)size > (uint64_t)SIZE_MAX) return OK_PLAT_ERR_LIMIT;

    uint32_t slot_idx = UINT32_MAX;
    for (uint32_t i = 0; i < host->cfg.max_mem_handles; i++) {
        if (!host->mem_slots[i].in_use) {
            slot_idx = i;
            break;
        }
    }
    if (slot_idx == UINT32_MAX) return OK_PLAT_ERR_LIMIT;

    uint8_t *buf = NULL;
    if (size > 0) {
        buf = calloc(1u, (size_t)size);
        if (!buf) return OK_PLAT_ERR_NOMEM;
    }

    ok_plat_mem_slot *s = &host->mem_slots[slot_idx];
    s->in_use = true;
    s->generation = next_gen(s->generation);
    s->scope_depth = host->scope_depth;
    s->scope_id = host->scope_ids[host->scope_depth];
    s->scope_tag = host->scope_tags[host->scope_depth];
    s->data = buf;
    s->len = size;
    host->used_mem_bytes += (uint64_t)size;
    host->live_mem_handles++;

    return make_token(KIND_MEM, host->host_tag, s->scope_tag, s->generation, slot_idx);
}

int64_t ok_plat_mem_resize(ok_plat_host *host, int64_t tok, int64_t new_size) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    ok_plat_mem_slot *s = lookup_mem(host, tok);
    if (!s) return OK_PLAT_ERR_HANDLE;
    if (new_size < 0) return OK_PLAT_ERR_INVAL;
    if ((uint64_t)new_size > host->cfg.max_single_alloc) return OK_PLAT_ERR_LIMIT;
    if ((uint64_t)new_size > (uint64_t)SIZE_MAX) return OK_PLAT_ERR_LIMIT;

    const uint64_t old_size = (uint64_t)s->len;
    const uint64_t base_used = host->used_mem_bytes - old_size;
    if ((uint64_t)new_size > host->cfg.max_mem_bytes - base_used) return OK_PLAT_ERR_LIMIT;

    if (new_size == s->len) return new_size;

    if (new_size == 0) {
        free(s->data);
        s->data = NULL;
        s->len = 0;
        host->used_mem_bytes = base_used;
        return 0;
    }

    uint8_t *nbuf = realloc(s->data, (size_t)new_size);
    if (!nbuf) return OK_PLAT_ERR_NOMEM;
    if ((uint64_t)new_size > old_size) {
        memset(nbuf + old_size, 0, (size_t)((uint64_t)new_size - old_size));
    }
    s->data = nbuf;
    s->len = new_size;
    host->used_mem_bytes = base_used + (uint64_t)new_size;
    return new_size;
}

int64_t ok_plat_mem_free(ok_plat_host *host, int64_t tok) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    ok_plat_mem_slot *s = lookup_mem(host, tok);
    if (!s) return OK_PLAT_ERR_HANDLE;
    release_mem_slot(host, s);
    return OK_PLAT_OK;
}

int64_t ok_plat_mem_len(ok_plat_host *host, int64_t tok) {
    ok_plat_mem_slot *s = lookup_mem(host, tok);
    if (!s) return OK_PLAT_ERR_HANDLE;
    return s->len;
}

int64_t ok_plat_mem_get(ok_plat_host *host, int64_t tok, int64_t index) {
    ok_plat_mem_slot *s = lookup_mem(host, tok);
    if (!s) return OK_PLAT_ERR_HANDLE;
    if (index < 0 || index >= s->len) return OK_PLAT_ERR_INVAL;
    return (int64_t)s->data[index];
}

int64_t ok_plat_mem_set(ok_plat_host *host, int64_t tok, int64_t index, int64_t value) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    ok_plat_mem_slot *s = lookup_mem(host, tok);
    if (!s) return OK_PLAT_ERR_HANDLE;
    if (index < 0 || index >= s->len || value < 0 || value > 255) return OK_PLAT_ERR_INVAL;
    s->data[index] = (uint8_t)value;
    return OK_PLAT_OK;
}

int64_t ok_plat_mem_copy(ok_plat_host *host, int64_t dst_tok, int64_t dst_off,
                         int64_t src_tok, int64_t src_off, int64_t count) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    ok_plat_mem_slot *dst = lookup_mem(host, dst_tok);
    ok_plat_mem_slot *src = lookup_mem(host, src_tok);
    if (!dst || !src) return OK_PLAT_ERR_HANDLE;
    if (dst_off < 0 || src_off < 0 || count < 0) return OK_PLAT_ERR_INVAL;
    if (dst_off > dst->len || count > dst->len - dst_off) return OK_PLAT_ERR_INVAL;
    if (src_off > src->len || count > src->len - src_off) return OK_PLAT_ERR_INVAL;
    if (count > 0) {
        memmove(dst->data + dst_off, src->data + src_off, (size_t)count);
    }
    return count;
}

int64_t ok_plat_mem_write_text(ok_plat_host *host, int64_t dst_tok, int64_t dst_off, const char *text) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    ok_plat_mem_slot *dst = lookup_mem(host, dst_tok);
    if (!dst) return OK_PLAT_ERR_HANDLE;
    if (!text || dst_off < 0 || dst_off > dst->len) return OK_PLAT_ERR_INVAL;
    const size_t tlen = strlen(text);
    if (tlen > (size_t)(dst->len - dst_off)) return OK_PLAT_ERR_TOO_SMALL;
    if (tlen > 0) {
        memcpy(dst->data + dst_off, text, tlen);
    }
    return (int64_t)tlen;
}

int64_t ok_plat_mem_match_text(ok_plat_host *host, int64_t tok, int64_t off,
                               int64_t count, const char *text) {
    ok_plat_mem_slot *s = lookup_mem(host, tok);
    if (!s) return OK_PLAT_ERR_HANDLE;
    if (!text || off < 0 || count < 0 || off > s->len || count > s->len - off) {
        return OK_PLAT_ERR_INVAL;
    }
    const size_t tlen = strlen(text);
    if ((size_t)count != tlen) return 0;
    if (tlen == 0) return 1;
    return memcmp(s->data + off, text, tlen) == 0 ? 1 : 0;
}

int64_t ok_plat_mem_from_bytes(ok_plat_host *host, int64_t dst_tok, int64_t dst_off,
                               const uint8_t *src, int64_t src_len,
                               int64_t src_off, int64_t count) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    ok_plat_mem_slot *dst = lookup_mem(host, dst_tok);
    if (!dst) return OK_PLAT_ERR_HANDLE;
    if (src_len < 0 || (src == NULL && src_len > 0)) return OK_PLAT_ERR_INVAL;
    if (dst_off < 0 || src_off < 0 || count < 0) return OK_PLAT_ERR_INVAL;
    if (dst_off > dst->len || count > dst->len - dst_off) return OK_PLAT_ERR_INVAL;
    if (src_off > src_len || count > src_len - src_off) return OK_PLAT_ERR_INVAL;
    if (count > 0) {
        memcpy(dst->data + dst_off, src + src_off, (size_t)count);
    }
    return count;
}

int64_t ok_plat_mem_to_bytes(ok_plat_host *host, int64_t src_tok, int64_t src_off,
                             uint8_t *dst, int64_t dst_len,
                             int64_t dst_off, int64_t count) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    ok_plat_mem_slot *src = lookup_mem(host, src_tok);
    if (!src) return OK_PLAT_ERR_HANDLE;
    if (dst_len < 0 || (dst == NULL && dst_len > 0)) return OK_PLAT_ERR_INVAL;
    if (src_off < 0 || dst_off < 0 || count < 0) return OK_PLAT_ERR_INVAL;
    if (src_off > src->len || count > src->len - src_off) return OK_PLAT_ERR_INVAL;
    if (dst_off > dst_len || count > dst_len - dst_off) return OK_PLAT_ERR_INVAL;
    if (count > 0) {
        memcpy(dst + dst_off, src->data + src_off, (size_t)count);
    }
    return count;
}

int ok_plat_mem_view(ok_plat_host *host, int64_t tok, uint8_t **out_ptr, int64_t *out_len) {
    if (!out_ptr || !out_len) return OK_PLAT_ERR_INVAL;
    ok_plat_mem_slot *s = lookup_mem(host, tok);
    if (!s) return OK_PLAT_ERR_HANDLE;
    *out_ptr = s->data;
    *out_len = s->len;
    return OK_PLAT_OK;
}

/* ---------- Dynamic Int list (LIST) ---------- */

int64_t ok_plat_list_new(ok_plat_host *host, int64_t initial_cap) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    if (initial_cap < 0) return OK_PLAT_ERR_INVAL;
    if ((uint64_t)initial_cap > host->cfg.max_list_items_single) return OK_PLAT_ERR_LIMIT;
    if ((uint64_t)initial_cap > (uint64_t)(SIZE_MAX / sizeof(int64_t))) return OK_PLAT_ERR_LIMIT;

    uint32_t slot_idx = UINT32_MAX;
    for (uint32_t i = 0; i < host->cfg.max_list_handles; i++) {
        if (!host->list_slots[i].in_use) {
            slot_idx = i;
            break;
        }
    }
    if (slot_idx == UINT32_MAX) return OK_PLAT_ERR_LIMIT;

    int64_t alloc_cap = initial_cap > 1024 ? 1024 : initial_cap;
    int64_t *items = NULL;
    if (alloc_cap > 0) {
        items = calloc((size_t)alloc_cap, sizeof(int64_t));
        if (!items) return OK_PLAT_ERR_NOMEM;
    }

    ok_plat_list_slot *s = &host->list_slots[slot_idx];
    s->in_use = true;
    s->generation = next_gen(s->generation);
    s->scope_depth = host->scope_depth;
    s->scope_id = host->scope_ids[host->scope_depth];
    s->scope_tag = host->scope_tags[host->scope_depth];
    s->items = items;
    s->len = 0;
    s->cap = alloc_cap;
    host->live_list_handles++;

    return make_token(KIND_LIST, host->host_tag, s->scope_tag, s->generation, slot_idx);
}

int64_t ok_plat_list_free(ok_plat_host *host, int64_t tok) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    ok_plat_list_slot *s = lookup_list(host, tok);
    if (!s) return OK_PLAT_ERR_HANDLE;
    release_list_slot(host, s);
    return OK_PLAT_OK;
}

int64_t ok_plat_list_len(ok_plat_host *host, int64_t tok) {
    ok_plat_list_slot *s = lookup_list(host, tok);
    if (!s) return OK_PLAT_ERR_HANDLE;
    return s->len;
}

int64_t ok_plat_list_push(ok_plat_host *host, int64_t tok, int64_t value) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    ok_plat_list_slot *s = lookup_list(host, tok);
    if (!s) return OK_PLAT_ERR_HANDLE;
    if ((uint64_t)s->len >= host->cfg.max_list_items_single) return OK_PLAT_ERR_LIMIT;
    if (host->used_list_items >= host->cfg.max_list_items_total) return OK_PLAT_ERR_LIMIT;

    if (s->len == s->cap) {
        uint64_t ncap = s->cap == 0 ? 8u : (uint64_t)s->cap * 2u;
        if (ncap > host->cfg.max_list_items_single) ncap = host->cfg.max_list_items_single;
        if (ncap <= (uint64_t)s->cap) return OK_PLAT_ERR_LIMIT;
        if (ncap > (uint64_t)(SIZE_MAX / sizeof(int64_t))) return OK_PLAT_ERR_LIMIT;
        int64_t *nitems = realloc(s->items, (size_t)ncap * sizeof(int64_t));
        if (!nitems) return OK_PLAT_ERR_NOMEM;
        s->items = nitems;
        s->cap = (int64_t)ncap;
    }

    s->items[s->len++] = value;
    host->used_list_items++;
    return s->len;
}

ok_plat_int_result ok_plat_list_get(ok_plat_host *host, int64_t tok, int64_t index) {
    ok_plat_int_result r = { OK_PLAT_ERR_HANDLE, 0 };
    ok_plat_list_slot *s = lookup_list(host, tok);
    if (!s) return r;
    if (index < 0 || index >= s->len) {
        r.status = OK_PLAT_ERR_INVAL;
        return r;
    }
    r.status = OK_PLAT_OK;
    r.value = s->items[index];
    return r;
}

int64_t ok_plat_list_set(ok_plat_host *host, int64_t tok, int64_t index, int64_t value) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    ok_plat_list_slot *s = lookup_list(host, tok);
    if (!s) return OK_PLAT_ERR_HANDLE;
    if (index < 0 || index >= s->len) return OK_PLAT_ERR_INVAL;
    s->items[index] = value;
    return OK_PLAT_OK;
}

ok_plat_int_result ok_plat_list_pop(ok_plat_host *host, int64_t tok) {
    ok_plat_int_result r = { OK_PLAT_ERR_HANDLE, 0 };
    if (!host_valid(host)) return r;
    if (soft_cancelled(host)) {
        r.status = OK_PLAT_ERR_CANCELLED;
        return r;
    }
    ok_plat_list_slot *s = lookup_list(host, tok);
    if (!s) return r;
    if (s->len <= 0) {
        r.status = OK_PLAT_ERR_EMPTY;
        return r;
    }
    s->len--;
    if (host->used_list_items > 0) host->used_list_items--;
    r.status = OK_PLAT_OK;
    r.value = s->items[s->len];
    return r;
}

int ok_plat_list_view(ok_plat_host *host, int64_t tok, int64_t **out_ptr, int64_t *out_len) {
    if (!out_ptr || !out_len) return OK_PLAT_ERR_INVAL;
    ok_plat_list_slot *s = lookup_list(host, tok);
    if (!s) return OK_PLAT_ERR_HANDLE;
    *out_ptr = s->items;
    *out_len = s->len;
    return OK_PLAT_OK;
}

/* ---------- Rooted safe files (FILE) ---------- */

static int64_t file_open_raw(ok_plat_host *host, const char *path, size_t len, int64_t mode, bool create_excl) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    if (host->root_fd < 0) return OK_PLAT_ERR_DENIED;

    int os_flags = O_NOFOLLOW | O_CLOEXEC;
    uint32_t perm_mode = 0;
    if (create_excl) {
        os_flags |= O_RDWR | O_CREAT | O_EXCL;
        perm_mode = OK_PLAT_OPEN_RW;
    } else {
        if (mode == OK_PLAT_OPEN_READ) {
            os_flags |= O_RDONLY | O_NONBLOCK;
            perm_mode = OK_PLAT_OPEN_READ;
        } else if (mode == OK_PLAT_OPEN_WRITE) {
            os_flags |= O_WRONLY | O_NONBLOCK;
            perm_mode = OK_PLAT_OPEN_WRITE;
        } else if (mode == OK_PLAT_OPEN_RW) {
            os_flags |= O_RDWR | O_NONBLOCK;
            perm_mode = OK_PLAT_OPEN_RW;
        } else {
            return OK_PLAT_ERR_INVAL;
        }
    }

    /* Reserve a free file slot before touching the filesystem. */
    uint32_t slot_idx = UINT32_MAX;
    for (uint32_t i = 0; i < host->cfg.max_file_handles; i++) {
        if (!host->file_slots[i].in_use) {
            slot_idx = i;
            break;
        }
    }
    if (slot_idx == UINT32_MAX) return OK_PLAT_ERR_LIMIT;

    parsed_path pp;
    int pr = parse_relative_path(path, len, false, &pp);
    if (pr != OK_PLAT_OK) return pr;

    int parent_fd = -1;
    bool owned_parent = false;
    int wr = walk_parent_dir(host->root_fd, &pp, &parent_fd, &owned_parent);
    if (wr != OK_PLAT_OK) return wr;

    const char *leaf = pp.comps[pp.count - 1];
    int fd;
    do {
        fd = create_excl ? openat(parent_fd, leaf, os_flags, (mode_t)0600)
                         : openat(parent_fd, leaf, os_flags);
    } while (fd < 0 && errno == EINTR);
    int saved_err = errno;
    if (owned_parent) close(parent_fd);
    if (fd < 0) return map_open_errno(saved_err);

    struct stat st;
    if (fstat(fd, &st) != 0) {
        saved_err = errno;
        close(fd);
        return map_open_errno(saved_err);
    }
    if (!S_ISREG(st.st_mode)) {
        close(fd);
        return OK_PLAT_ERR_TYPE;
    }
    if (!create_excl) {
        int fl = fcntl(fd, F_GETFL);
        if (fl >= 0 && (fl & O_NONBLOCK) != 0) {
            (void)fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
        }
    }

    ok_plat_file_slot *s = &host->file_slots[slot_idx];
    s->in_use = true;
    s->generation = next_gen(s->generation);
    s->scope_depth = host->scope_depth;
    s->scope_id = host->scope_ids[host->scope_depth];
    s->scope_tag = host->scope_tags[host->scope_depth];
    s->fd = fd;
    s->mode = perm_mode;
    host->live_file_handles++;

    return make_token(KIND_FILE, host->host_tag, s->scope_tag, s->generation, slot_idx);
}

int64_t ok_plat_file_open(ok_plat_host *host, const char *rel_path, int64_t mode) {
    if (!rel_path) return OK_PLAT_ERR_PATH;
    return file_open_raw(host, rel_path, strlen(rel_path), mode, false);
}

int64_t ok_plat_file_open_mem(ok_plat_host *host, int64_t path_tok, int64_t path_off,
                              int64_t path_len, int64_t mode) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    ok_plat_mem_slot *m = lookup_mem(host, path_tok);
    if (!m) return OK_PLAT_ERR_HANDLE;
    if (path_off < 0 || path_len < 0 || path_off > m->len || path_len > m->len - path_off) {
        return OK_PLAT_ERR_INVAL;
    }
    const char *p = path_len > 0 ? (const char *)(m->data + path_off) : "";
    return file_open_raw(host, p, (size_t)path_len, mode, false);
}

int64_t ok_plat_file_create(ok_plat_host *host, const char *rel_path) {
    if (!rel_path) return OK_PLAT_ERR_PATH;
    return file_open_raw(host, rel_path, strlen(rel_path), OK_PLAT_OPEN_RW, true);
}

int64_t ok_plat_file_create_mem(ok_plat_host *host, int64_t path_tok, int64_t path_off, int64_t path_len) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    ok_plat_mem_slot *m = lookup_mem(host, path_tok);
    if (!m) return OK_PLAT_ERR_HANDLE;
    if (path_off < 0 || path_len < 0 || path_off > m->len || path_len > m->len - path_off) {
        return OK_PLAT_ERR_INVAL;
    }
    const char *p = path_len > 0 ? (const char *)(m->data + path_off) : "";
    return file_open_raw(host, p, (size_t)path_len, OK_PLAT_OPEN_RW, true);
}

int64_t ok_plat_file_close(ok_plat_host *host, int64_t tok) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    ok_plat_file_slot *s = lookup_file(host, tok);
    if (!s) return OK_PLAT_ERR_HANDLE;
    release_file_slot(host, s);
    return OK_PLAT_OK;
}

int64_t ok_plat_file_read(ok_plat_host *host, int64_t file_tok, int64_t mem_tok,
                          int64_t file_off, int64_t mem_off, int64_t count) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    ok_plat_file_slot *f = lookup_file(host, file_tok);
    ok_plat_mem_slot *m = lookup_mem(host, mem_tok);
    if (!f || !m) return OK_PLAT_ERR_HANDLE;
    if ((f->mode & OK_PLAT_OPEN_READ) == 0u) return OK_PLAT_ERR_DENIED;
    if (file_off < 0 || mem_off < 0 || count < 0) return OK_PLAT_ERR_INVAL;
    if (mem_off > m->len || count > m->len - mem_off) return OK_PLAT_ERR_INVAL;
    if (count == 0) return 0;

    size_t want = (size_t)count;
    if (want > (size_t)SSIZE_MAX) want = (size_t)SSIZE_MAX;

    ssize_t n;
    do {
        n = pread(f->fd, m->data + mem_off, want, (off_t)file_off);
    } while (n < 0 && errno == EINTR && !ok_plat_is_cancelled(host));
    if (n < 0) {
        if (errno == EINTR && soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
        return OK_PLAT_ERR_IO;
    }
    return (int64_t)n;
}

int64_t ok_plat_file_write(ok_plat_host *host, int64_t file_tok, int64_t mem_tok,
                           int64_t file_off, int64_t mem_off, int64_t count) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    ok_plat_file_slot *f = lookup_file(host, file_tok);
    ok_plat_mem_slot *m = lookup_mem(host, mem_tok);
    if (!f || !m) return OK_PLAT_ERR_HANDLE;
    if ((f->mode & OK_PLAT_OPEN_WRITE) == 0u) return OK_PLAT_ERR_DENIED;
    if (file_off < 0 || mem_off < 0 || count < 0) return OK_PLAT_ERR_INVAL;
    if (mem_off > m->len || count > m->len - mem_off) return OK_PLAT_ERR_INVAL;
    if ((uint64_t)file_off > host->cfg.max_file_bytes ||
        (uint64_t)count > host->cfg.max_file_bytes - (uint64_t)file_off) {
        return OK_PLAT_ERR_LIMIT;
    }
    if (count == 0) return 0;

    size_t want = (size_t)count;
    if (want > (size_t)SSIZE_MAX) want = (size_t)SSIZE_MAX;

    ssize_t n;
    do {
        n = pwrite(f->fd, m->data + mem_off, want, (off_t)file_off);
    } while (n < 0 && errno == EINTR && !ok_plat_is_cancelled(host));
    if (n < 0) {
        if (errno == EINTR && soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
        return OK_PLAT_ERR_IO;
    }
    return (int64_t)n;
}

int64_t ok_plat_file_sync(ok_plat_host *host, int64_t file_tok) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    ok_plat_file_slot *f = lookup_file(host, file_tok);
    if (!f) return OK_PLAT_ERR_HANDLE;
    int rc;
    do {
        rc = fsync(f->fd);
    } while (rc < 0 && errno == EINTR);
    return rc == 0 ? OK_PLAT_OK : OK_PLAT_ERR_IO;
}

int64_t ok_plat_file_size(ok_plat_host *host, int64_t file_tok) {
    ok_plat_file_slot *f = lookup_file(host, file_tok);
    if (!f) return OK_PLAT_ERR_HANDLE;
    struct stat st;
    if (fstat(f->fd, &st) != 0) return OK_PLAT_ERR_IO;
    if (st.st_size < 0) return OK_PLAT_ERR_IO;
    return (int64_t)st.st_size;
}

int ok_plat_file_fd(ok_plat_host *host, int64_t tok, int *out_fd, uint32_t *out_mode) {
    if (!out_fd) return OK_PLAT_ERR_INVAL;
    ok_plat_file_slot *f = lookup_file(host, tok);
    if (!f) return OK_PLAT_ERR_HANDLE;
    *out_fd = f->fd;
    if (out_mode) *out_mode = f->mode;
    return OK_PLAT_OK;
}

/* ---------- Rooted safe directories (DIR) ---------- */

static int64_t dir_open_raw(ok_plat_host *host, const char *path, size_t len) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    if (host->root_fd < 0) return OK_PLAT_ERR_DENIED;

    uint32_t slot_idx = UINT32_MAX;
    for (uint32_t i = 0; i < host->cfg.max_dir_handles; i++) {
        if (!host->dir_slots[i].in_use) {
            slot_idx = i;
            break;
        }
    }
    if (slot_idx == UINT32_MAX) return OK_PLAT_ERR_LIMIT;

    parsed_path pp;
    int pr = parse_relative_path(path, len, true, &pp);
    if (pr != OK_PLAT_OK) return pr;

    int dfd = -1;
    if (pp.count == 0) {
        dfd = openat(host->root_fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dfd < 0) return map_open_errno(errno);
    } else {
        int parent_fd = -1;
        bool owned_parent = false;
        int wr = walk_parent_dir(host->root_fd, &pp, &parent_fd, &owned_parent);
        if (wr != OK_PLAT_OK) return wr;
        dfd = openat(parent_fd, pp.comps[pp.count - 1], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        int saved_err = errno;
        if (dfd < 0 && saved_err == ENOTDIR) {
            struct stat st;
            if (fstatat(parent_fd, pp.comps[pp.count - 1], &st, AT_SYMLINK_NOFOLLOW) == 0 &&
                S_ISLNK(st.st_mode)) {
                if (owned_parent) close(parent_fd);
                return OK_PLAT_ERR_PATH;
            }
        }
        if (owned_parent) close(parent_fd);
        if (dfd < 0) return map_open_errno(saved_err);
    }

    DIR *d = fdopendir(dfd);
    if (!d) {
        int saved_err = errno;
        close(dfd);
        return map_open_errno(saved_err);
    }

    ok_plat_dir_slot *s = &host->dir_slots[slot_idx];
    s->in_use = true;
    s->generation = next_gen(s->generation);
    s->scope_depth = host->scope_depth;
    s->scope_id = host->scope_ids[host->scope_depth];
    s->scope_tag = host->scope_tags[host->scope_depth];
    s->dir = d;
    s->emitted_count = 0;
    s->has_pending = false;
    s->pending_name = NULL;
    s->pending_name_len = 0;
    s->pending_kind = 0;
    s->pending_size = 0;
    host->live_dir_handles++;

    return make_token(KIND_DIR, host->host_tag, s->scope_tag, s->generation, slot_idx);
}

int64_t ok_plat_dir_open(ok_plat_host *host, const char *rel_path) {
    if (!rel_path) return OK_PLAT_ERR_PATH;
    return dir_open_raw(host, rel_path, strlen(rel_path));
}

int64_t ok_plat_dir_open_mem(ok_plat_host *host, int64_t path_tok, int64_t path_off, int64_t path_len) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    ok_plat_mem_slot *m = lookup_mem(host, path_tok);
    if (!m) return OK_PLAT_ERR_HANDLE;
    if (path_off < 0 || path_len < 0 || path_off > m->len || path_len > m->len - path_off) {
        return OK_PLAT_ERR_INVAL;
    }
    const char *p = path_len > 0 ? (const char *)(m->data + path_off) : "";
    return dir_open_raw(host, p, (size_t)path_len);
}

ok_plat_dir_entry ok_plat_dir_next(ok_plat_host *host, int64_t dir_tok, int64_t name_mem_tok) {
    ok_plat_dir_entry out = { OK_PLAT_ERR_HANDLE, 0, 0, 0 };
    if (!host_valid(host)) return out;
    if (soft_cancelled(host)) {
        out.status = OK_PLAT_ERR_CANCELLED;
        return out;
    }
    ok_plat_dir_slot *d = lookup_dir(host, dir_tok);
    ok_plat_mem_slot *m = lookup_mem(host, name_mem_tok);
    if (!d || !m) return out;

    /* Deliver cached entry first if a prior call returned OK_PLAT_ERR_TOO_SMALL. */
    if (d->has_pending) {
        if (d->pending_name_len > m->len) {
            out.status = OK_PLAT_ERR_TOO_SMALL;
            out.kind = d->pending_kind;
            out.name_len = d->pending_name_len;
            out.size = d->pending_size;
            return out;
        }
        if (d->pending_name_len > 0) {
            memcpy(m->data, d->pending_name, (size_t)d->pending_name_len);
        }
        out.status = 1;
        out.kind = d->pending_kind;
        out.name_len = d->pending_name_len;
        out.size = d->pending_size;
        free(d->pending_name);
        d->pending_name = NULL;
        d->has_pending = false;
        d->emitted_count++;
        return out;
    }

    for (;;) {
        errno = 0;
        struct dirent *ent = readdir(d->dir);
        if (!ent) {
            if (errno != 0) {
                out.status = OK_PLAT_ERR_IO;
            } else {
                out.status = 0; /* EOF */
            }
            return out;
        }
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        if (d->emitted_count >= host->cfg.max_dir_entries) {
            out.status = OK_PLAT_ERR_LIMIT;
            return out;
        }

        int64_t kind = OK_PLAT_ENTRY_OTHER;
        int64_t fsize = 0;
        struct stat st;
        int dfd = dirfd(d->dir);
        if (dfd >= 0 && fstatat(dfd, ent->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
            if (S_ISREG(st.st_mode)) {
                kind = OK_PLAT_ENTRY_FILE;
                fsize = st.st_size >= 0 ? (int64_t)st.st_size : 0;
            } else if (S_ISDIR(st.st_mode)) {
                kind = OK_PLAT_ENTRY_DIR;
            } else if (S_ISLNK(st.st_mode)) {
                kind = OK_PLAT_ENTRY_SYMLINK;
            }
        }

        const size_t nlen = strlen(ent->d_name);
        if (nlen > (size_t)m->len) {
            char *copy = malloc(nlen + 1u);
            if (!copy) {
                out.status = OK_PLAT_ERR_NOMEM;
                return out;
            }
            memcpy(copy, ent->d_name, nlen + 1u);
            d->pending_name = copy;
            d->pending_name_len = (int64_t)nlen;
            d->pending_kind = kind;
            d->pending_size = fsize;
            d->has_pending = true;

            out.status = OK_PLAT_ERR_TOO_SMALL;
            out.kind = kind;
            out.name_len = (int64_t)nlen;
            out.size = fsize;
            return out;
        }

        if (nlen > 0) {
            memcpy(m->data, ent->d_name, nlen);
        }
        d->emitted_count++;
        out.status = 1;
        out.kind = kind;
        out.name_len = (int64_t)nlen;
        out.size = fsize;
        return out;
    }
}

int64_t ok_plat_dir_close(ok_plat_host *host, int64_t dir_tok) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    ok_plat_dir_slot *d = lookup_dir(host, dir_tok);
    if (!d) return OK_PLAT_ERR_HANDLE;
    release_dir_slot(host, d);
    return OK_PLAT_OK;
}

static int64_t mkdir_raw(ok_plat_host *host, const char *path, size_t len) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    if (host->root_fd < 0) return OK_PLAT_ERR_DENIED;

    parsed_path pp;
    int pr = parse_relative_path(path, len, false, &pp);
    if (pr != OK_PLAT_OK) return pr;

    int parent_fd = -1;
    bool owned_parent = false;
    int wr = walk_parent_dir(host->root_fd, &pp, &parent_fd, &owned_parent);
    if (wr != OK_PLAT_OK) return wr;

    int rc = mkdirat(parent_fd, pp.comps[pp.count - 1], (mode_t)0700);
    int saved_err = errno;
    if (owned_parent) close(parent_fd);
    if (rc != 0) return map_open_errno(saved_err);
    return OK_PLAT_OK;
}

int64_t ok_plat_mkdir(ok_plat_host *host, const char *rel_path) {
    if (!rel_path) return OK_PLAT_ERR_PATH;
    return mkdir_raw(host, rel_path, strlen(rel_path));
}

int64_t ok_plat_mkdir_mem(ok_plat_host *host, int64_t path_tok, int64_t path_off, int64_t path_len) {
    if (!host_valid(host)) return OK_PLAT_ERR_HANDLE;
    if (soft_cancelled(host)) return OK_PLAT_ERR_CANCELLED;
    ok_plat_mem_slot *m = lookup_mem(host, path_tok);
    if (!m) return OK_PLAT_ERR_HANDLE;
    if (path_off < 0 || path_len < 0 || path_off > m->len || path_len > m->len - path_off) {
        return OK_PLAT_ERR_INVAL;
    }
    const char *p = path_len > 0 ? (const char *)(m->data + path_off) : "";
    return mkdir_raw(host, p, (size_t)path_len);
}
