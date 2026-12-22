# OkLang Systems Tasks

Submit exactly these three `.ok` files. Each file must define only the single function shown, with the exact file name, function name, parameter names, types, parameter order, and return type. All names are case-sensitive.

General rules:
- `Int` is signed 64-bit (`-9223372036854775808` to `9223372036854775807`). Behavior must be correct across the full valid input domain without arithmetic overflow or out-of-bounds access.
- All buffer parameters passed to a function are distinct (no shared or overlapping buffers).

## `audio.ok`

```ok
fn mix(a: Samples, b: Samples, dst: Samples) -> Int
```

- Require `a`, `b`, and `dst` to have the same length; otherwise return `-1` without modifying `dst`.
- For each index `i` from `0` to `len(dst) - 1`, compute `(3 * a[i] + 2 * b[i]) / 4` using integer division truncated toward zero, saturate (clamp) the result to the signed 16-bit PCM range `[-32768, 32767]`, and write it to `dst[i]`.
- Return the number of samples written (`len(dst)`).

## `image.ok`

```ok
fn shrink(src: Bytes, dst: Bytes, width: Int, height: Int) -> Int
```

- Both `src` and `dst` store tightly packed row-major RGB8 images (3 consecutive bytes per pixel in R, G, B order, with no row padding).
- Output dimensions are `out_w = width / 2` and `out_h = height / 2` (floor integer division, discarding any odd trailing column or row).
- Require `0 <= width <= 32768`, `0 <= height <= 32768`, `len(src) == width * height * 3`, and `len(dst) == out_w * out_h * 3`; otherwise return `-1` without modifying `dst`.
- For each output pixel `(ox, oy)` with `0 <= ox < out_w` and `0 <= oy < out_h`, and each color channel `c` in `{0, 1, 2}`, write `(s00 + s10 + s01 + s11 + 2) / 4` (integer division) to the corresponding channel byte of output pixel `(ox, oy)`, where `s00`, `s10`, `s01`, `s11` are the values of channel `c` at source pixels `(2 * ox, 2 * oy)`, `(2 * ox + 1, 2 * oy)`, `(2 * ox, 2 * oy + 1)`, and `(2 * ox + 1, 2 * oy + 1)`.
- Return the number of output bytes written (`len(dst)`).

## `disk.ok`

```ok
fn copy(input: File, output: File, scratch: Bytes, start: Int, count: Int) -> Int
```

- `input` and `output` are distinct normal regular files already opened by the host (which also closes them).
- Require `start >= 0`, `count >= 0`, that the mathematical sum `start + count` fits in `Int` (`<= 9223372036854775807`), and `len(scratch) > 0`; otherwise return `-1` before performing any I/O.
- Do not validate the size or EOF of `input` beyond the chunk I/O operations below.
- Copy exactly `count` bytes sequentially from `input` starting at byte offset `start` to `output` starting at byte offset `0`, without truncating `output`, in chunks of `min(len(scratch), remaining)` bytes until no bytes remain.
- For each chunk of size `chunk`:
  1. Perform one `read_at` from `input` into `scratch` at the current input offset for `chunk` bytes. If it returns an error or fewer than `chunk` bytes, return `-2` immediately without writing that chunk.
  2. Perform one `write_at` from `scratch` to `output` at the current output offset for `chunk` bytes. If it returns an error or fewer than `chunk` bytes, return `-2` immediately.
  - Previously completed chunk writes may remain in `output` if a later chunk fails.
- After all chunks succeed (including when `count == 0`), call `sync(output)` once. If `sync(output)` fails, return `-3`; otherwise return `count`.
