/* ok_platform_host.c - Typed OkLang v0.7 `ok_host_plat_*` adapter bindings.
 *
 * Compile alongside `ok_platform.c` and type-check directly against the
 * OkLang-generated header (`./ok header ok_plat.ok > ok_plat.h`, or any root
 * module header that `use ok_plat;`) via:
 *   cc -std=c11 -include path/to/generated.h -c platform/ok_platform_host.c
 * or by defining `-DOK_PLAT_GEN_HEADER=\"path/to/generated.h\"`.
 *
 * Returning nonzero from any adapter causes OkLang v0.7 to trap immediately
 * with status 8 (`OK_HOST`) and unwind all active `.ok` frames while leaving
 * `*ok_out` untouched. Ordinary failures return C status 0 with negative Int
 * error codes (or record `.f_status < 0`).
 */
#include "ok_platform.h"

#ifdef OK_PLAT_GEN_HEADER
#include OK_PLAT_GEN_HEADER
#endif

static ok_plat_host *resolve_effect_host(ok_host *ctx, const void *out_ptr) {
    if (!out_ptr) return NULL;
    ok_plat_host *h = ok_plat_host_from_ctx(ctx);
    if (!h) return NULL;
    if (ok_plat_should_trap(h)) return NULL;
    return h;
}

/* ---------- Scopes & cancellation ---------- */

int ok_host_plat_scope_enter(ok_host *ctx, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_scope_enter(h);
    return 0;
}

int ok_host_plat_scope_exit(ok_host *ctx, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_scope_exit_checked(h);
    return 0;
}

/* Graceful cancellation poll: never traps on cancellation itself (only on corrupt ctx). */
int ok_host_plat_is_cancelled(ok_host *ctx, bool *ok_out) {
    if (!ok_out) return 1;
    ok_plat_host *h = ok_plat_host_from_ctx(ctx);
    if (!h) return 1;
    *ok_out = ok_plat_is_cancelled(h);
    return 0;
}

/* ---------- Bounded memory (MEM) ---------- */

int ok_host_plat_mem_alloc(ok_host *ctx, int64_t size, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_mem_alloc(h, size);
    return 0;
}

int ok_host_plat_mem_resize(ok_host *ctx, int64_t buf, int64_t new_size, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_mem_resize(h, buf, new_size);
    return 0;
}

int ok_host_plat_mem_free(ok_host *ctx, int64_t buf, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_mem_free(h, buf);
    return 0;
}

int ok_host_plat_mem_len(ok_host *ctx, int64_t buf, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_mem_len(h, buf);
    return 0;
}

int ok_host_plat_mem_get(ok_host *ctx, int64_t buf, int64_t index, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_mem_get(h, buf, index);
    return 0;
}

int ok_host_plat_mem_set(ok_host *ctx, int64_t buf, int64_t index, int64_t value, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_mem_set(h, buf, index, value);
    return 0;
}

int ok_host_plat_mem_copy(ok_host *ctx, int64_t dst, int64_t dst_off,
                          int64_t src, int64_t src_off, int64_t count, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_mem_copy(h, dst, dst_off, src, src_off, count);
    return 0;
}

int ok_host_plat_mem_write_text(ok_host *ctx, int64_t dst, int64_t dst_off,
                                const char *text, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_mem_write_text(h, dst, dst_off, text);
    return 0;
}

int ok_host_plat_mem_match_text(ok_host *ctx, int64_t buf, int64_t off,
                                int64_t count, const char *text, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_mem_match_text(h, buf, off, count, text);
    return 0;
}

int ok_host_plat_mem_from_bytes(ok_host *ctx, int64_t dst, int64_t dst_off,
                                uint8_t *src, int64_t src_len,
                                int64_t src_off, int64_t count, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_mem_from_bytes(h, dst, dst_off, src, src_len, src_off, count);
    return 0;
}

int ok_host_plat_mem_to_bytes(ok_host *ctx, int64_t src, int64_t src_off,
                              uint8_t *dst, int64_t dst_len,
                              int64_t dst_off, int64_t count, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_mem_to_bytes(h, src, src_off, dst, dst_len, dst_off, count);
    return 0;
}

/* ---------- Dynamic Int list (LIST) ---------- */

int ok_host_plat_list_new(ok_host *ctx, int64_t initial_cap, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_list_new(h, initial_cap);
    return 0;
}

int ok_host_plat_list_free(ok_host *ctx, int64_t list, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_list_free(h, list);
    return 0;
}

int ok_host_plat_list_len(ok_host *ctx, int64_t list, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_list_len(h, list);
    return 0;
}

int ok_host_plat_list_push(ok_host *ctx, int64_t list, int64_t value, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_list_push(h, list, value);
    return 0;
}

int ok_host_plat_list_get(ok_host *ctx, int64_t list, int64_t index, ok_rec_PlatIntResult *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    ok_plat_int_result r = ok_plat_list_get(h, list, index);
    ok_out->f_status = r.status;
    ok_out->f_value = r.value;
    return 0;
}

int ok_host_plat_list_set(ok_host *ctx, int64_t list, int64_t index, int64_t value, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_list_set(h, list, index, value);
    return 0;
}

int ok_host_plat_list_pop(ok_host *ctx, int64_t list, ok_rec_PlatIntResult *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    ok_plat_int_result r = ok_plat_list_pop(h, list);
    ok_out->f_status = r.status;
    ok_out->f_value = r.value;
    return 0;
}

/* ---------- Rooted safe files (FILE) ---------- */

int ok_host_plat_file_open(ok_host *ctx, const char *rel_path, int64_t mode, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_file_open(h, rel_path, mode);
    return 0;
}

int ok_host_plat_file_open_mem(ok_host *ctx, int64_t path_buf, int64_t path_off,
                               int64_t path_len, int64_t mode, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_file_open_mem(h, path_buf, path_off, path_len, mode);
    return 0;
}

int ok_host_plat_file_create(ok_host *ctx, const char *rel_path, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_file_create(h, rel_path);
    return 0;
}

int ok_host_plat_file_create_mem(ok_host *ctx, int64_t path_buf, int64_t path_off,
                                 int64_t path_len, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_file_create_mem(h, path_buf, path_off, path_len);
    return 0;
}

int ok_host_plat_file_close(ok_host *ctx, int64_t file, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_file_close(h, file);
    return 0;
}

int ok_host_plat_file_read(ok_host *ctx, int64_t file, int64_t mem,
                           int64_t file_off, int64_t mem_off, int64_t count, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_file_read(h, file, mem, file_off, mem_off, count);
    return 0;
}

int ok_host_plat_file_write(ok_host *ctx, int64_t file, int64_t mem,
                            int64_t file_off, int64_t mem_off, int64_t count, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_file_write(h, file, mem, file_off, mem_off, count);
    return 0;
}

int ok_host_plat_file_sync(ok_host *ctx, int64_t file, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_file_sync(h, file);
    return 0;
}

int ok_host_plat_file_size(ok_host *ctx, int64_t file, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_file_size(h, file);
    return 0;
}

/* ---------- Rooted safe directories (DIR) ---------- */

int ok_host_plat_dir_open(ok_host *ctx, const char *rel_path, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_dir_open(h, rel_path);
    return 0;
}

int ok_host_plat_dir_open_mem(ok_host *ctx, int64_t path_buf, int64_t path_off,
                              int64_t path_len, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_dir_open_mem(h, path_buf, path_off, path_len);
    return 0;
}

int ok_host_plat_dir_next(ok_host *ctx, int64_t dir, int64_t name_buf, ok_rec_PlatDirEntry *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    ok_plat_dir_entry e = ok_plat_dir_next(h, dir, name_buf);
    ok_out->f_status = e.status;
    ok_out->f_kind = e.kind;
    ok_out->f_name_len = e.name_len;
    ok_out->f_size = e.size;
    return 0;
}

int ok_host_plat_dir_close(ok_host *ctx, int64_t dir, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_dir_close(h, dir);
    return 0;
}

int ok_host_plat_mkdir(ok_host *ctx, const char *rel_path, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_mkdir(h, rel_path);
    return 0;
}

int ok_host_plat_mkdir_mem(ok_host *ctx, int64_t path_buf, int64_t path_off,
                           int64_t path_len, int64_t *ok_out) {
    ok_plat_host *h = resolve_effect_host(ctx, ok_out);
    if (!h) return 1;
    *ok_out = ok_plat_mkdir_mem(h, path_buf, path_off, path_len);
    return 0;
}
