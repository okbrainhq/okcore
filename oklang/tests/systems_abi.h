/* The C interface of the functions in run.sh that have buffers, written by
 * hand from GUIDE.md. run.sh also appends it to the emitted C, so a difference
 * between the two is a compile error. Needs <stdint.h> and <stdbool.h>. */
int ok_fn_elem(int64_t op, uint8_t *b, int64_t b_len, int16_t *s, int64_t s_len, int64_t i, int64_t v, int64_t *ok_out);
int ok_fn_order(int64_t op, int file, uint8_t *b, int64_t b_len, int64_t i, int64_t d, int64_t *ok_out);
int ok_fn_io(int64_t op, int file, uint8_t *b, int64_t b_len, int64_t offset, int64_t count, int64_t *ok_out);
int ok_fn_sort(uint8_t *b, int64_t b_len, int64_t *ok_out);
int ok_fn_gain(int16_t *s, int64_t s_len, int64_t num, int64_t den, int64_t *ok_out);
int ok_fn_shift(int file, uint8_t *buf, int64_t buf_len, int64_t size, int64_t by, int64_t *ok_out);
int ok_fn_kinds(uint8_t *b, int64_t b_len, const char *t, bool p, int file, bool *ok_out);
int ok_fn_reach(int64_t op, uint8_t *d, int64_t d_len, uint8_t *s, int64_t s_len, int64_t from, int64_t to, int64_t by,
                int64_t scale, int64_t off, int64_t *ok_out);
int ok_fn_tick(uint8_t *log, int64_t log_len, int64_t id, int64_t *ok_out);
int ok_fn_yes(uint8_t *log, int64_t log_len, int64_t id, bool *ok_out);
int ok_fn_weigh(int64_t a, int64_t b, int64_t c, int64_t d, int64_t *ok_out);
int ok_fn_both(uint8_t *a, int64_t a_len, uint8_t *b, int64_t b_len, int64_t *ok_out);
int ok_fn_trail(int64_t op, uint8_t *log, int64_t log_len, int64_t d, int64_t *ok_out);
int ok_fn_level(int64_t value, int64_t white, int64_t lift, bool keep, int64_t *ok_out);
int ok_fn_pick(uint8_t *b, int64_t b_len, int64_t i, int64_t *ok_out);
int ok_fn_poke(uint8_t *b, int64_t b_len, int64_t i, int64_t v, int64_t *ok_out);
int ok_fn_tones(int64_t op, uint8_t *s, int64_t s_len, uint8_t *d, int64_t d_len, int64_t count, int64_t white,
                int64_t lift, int64_t *ok_out);
int ok_fn_load(int file, uint8_t *b, int64_t b_len, int64_t at, int64_t count, bool *ok_out);
int ok_fn_u16(uint8_t *b, int64_t b_len, int64_t at, bool big, int64_t *ok_out);
int ok_fn_u32(uint8_t *b, int64_t b_len, int64_t at, bool big, int64_t *ok_out);
int ok_fn_orientation(int file, uint8_t *b, int64_t b_len, int64_t *ok_out);
