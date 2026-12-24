# OkLang

OkLang is a small statically typed language that compiles **functions, from one file or several,** to plain C11 for native apps to link. The compiler is a single C file, `src/ok.c`, with no external dependencies.

OkLang originally targeted pure decision rules over `Int`, `Bool`, and `Text` (v0.1–v0.2). That decision-only scope is now superseded: starting in v0.3, extended by the **v0.4 contract** ([systems/v4.md](systems/v4.md)), by functions that call each other in **v0.5**, by records in **v0.6**, by modules, host functions and `while` in **v0.7**, and by what exists of **v0.8**, OkLang expresses bounded in-language systems processing over caller-provided buffers and open file handles (`File`) while keeping memory allocation, file opening/closing, and OS policy on the native C host.

> **Status & scope:** Proof of concept. The compiler and [GUIDE.md](GUIDE.md) implement v0.7 and the first part of v0.8, which is in development ([proposals/v0.8](proposals/v0.8/README.md)). The sibling project OkPhotos, where v0.6 was written, uses it with its own copy of the same compiler source and guide; that work lives in OkPhotos, and **no OkPhotos integration code** is included here. Correctness and timings against C in [systems/RESULTS.md](systems/RESULTS.md) were measured with v0.4, whose programs this version translates to the same C. UI (HTML/JS/CSS) is outside the language, and there is **no frontend or WebAssembly generation target**.

```ok
// v0.4 example (from systems/current/disk.ok): chunked positional copy + sync
fn copy(input: File, output: File, scratch: Bytes, start: Int, count: Int) -> Int {
    let chunk_cap = len(scratch);
    if start < 0 or count < 0 or chunk_cap == 0 or not add_fits(start, count) {
        return -1;
    }
    for copied in 0..count step chunk_cap {
        let want = min(chunk_cap, count - copied);
        if read_at(input, scratch, start + copied, want) != want {
            return -2;
        }
        if write_at(output, scratch, copied, want) != want {
            return -2;
        }
    }
    if sync(output) != 0 {
        return -3;
    }
    return count;
}
```

v0.5 adds direct calls to functions defined earlier in the file:

```ok
fn level(value: Int, white: Int, lift: Int) -> Int {
    return clamp(value * 255 / white + lift, 0, 255);
}

fn levels(pixels: Bytes, count: Int, white: Int, lift: Int) -> Int {
    for i in 0..count {
        for c in 0..3 { pixels[3 * i + c] = level(pixels[3 * i + c], white, lift); }
    }
    return count;
}
```

v0.6 adds records, which are values with named `Int` and `Bool` fields:

```ok
record Edit { rating: Int, pick: Bool }

fn rate(old: Edit, rating: Int) -> Edit {
    if rating < 0 or rating > 5 { return old; }
    return Edit { rating: rating, pick: old.pick or rating == 5 };
}
```

v0.7 adds application control: a program can be split into modules, call functions that the C program defines, and wait in a loop:

```ok
use flow_sync;   // flow_sync.ok declares: host fn sync_step(ctx: Host) -> Int; and the others

fn app_main(ctx: Host) -> Int {
    var done = 0;
    while not sync_stopping(ctx) {
        if sync_step(ctx) > 0 { done = done + 1; } else { let woken = sync_wait(ctx, 60); }
    }
    return done;
}
```

v0.8 so far adds bit operators, constants, functions without a result, `break` and `continue`, `F32` and `F64`, buffers of all number types with slices, arrays and tables, and states with buffers in them:

```ok
const PRIME = 0x100000001B3;

fn mark(seen: Bytes, slot: Int) { seen[slot >> 3] = seen[slot >> 3] | (1 << (slot & 7)); }

fn mark_words(text: Bytes, seen: Bytes, stop: Int) -> Int {     // seen has 32 bytes: one bit for each of 256 hashes
    var hash = 0;
    var words = 0;
    for i in 0..len(text) {
        if text[i] == stop { break; }
        if text[i] != 32 { hash = wrap_mul(hash ^ text[i], PRIME); continue; }
        mark(seen, hash & 0xFF);
        hash = 0;
        words = words + 1;
    }
    return words;
}
```

```ok
const FULL = 32768.0;     // F32 or F64, whatever it is used with

fn gain(samples: Samples, from: F32, to: F32) -> F32 {        // a fade; gives the largest result
    let step = (to - from) / f32(max(len(samples), 1));
    var peak: F32 = 0.0;
    for i in 0..len(samples) {
        let x = f32(samples[i]) * (from + step * f32(i));
        samples[i] = round_sat(x, -32768, 32767);
        peak = max(peak, abs(x));
    }
    return peak / FULL;
}
```

```ok
const FADE: F32[4] = [1.0, 0.75, 0.5, 0.25];

fn add(out: mut F32[], in: F32[], start: F32, step: F32, from: Int) {      // in is only read
    for i in 0..len(out) { out[i] = out[i] + in[i] * (start + step * f32(from + i)); }
}

fn echo(out: mut F32[], in: F32[], delay: Int) {
    for k in 0..len(FADE) {
        let at = min((k + 1) * delay, len(out));
        add(out[at..len(out)], in[0..len(out) - at], FADE[k], 0.0, 0);      // parts of buffers, not copies
    }
}

fn loudest(in: F32[], of: Int) -> Int {                                    // which of up to 8 channels
    var peaks: F32[8];                                                     // an array, all 0
    for i in 0..len(in) { let c = i % clamp(of, 1, 8); peaks[c] = max(peaks[c], abs(in[i])); }
    var best = 0;
    for c in 1..len(peaks) { if peaks[c] > peaks[best] { best = c; } }
    return best;
}
```

```ok
state Ramp { target: F32, start: F32, step: F32, pos: I32, len: I32 }
state Track { on: Bool, gain: Ramp, send: Ramp[8][2], out: F32[256] }      // structs in memory of the C program

fn advance(t: mut Track, n: Int) -> Bool {                                 // t can be changed
    t.gain.pos = min(t.gain.pos + n, t.gain.len);
    for k in 0..8 { if t.send[k][0].pos >= t.send[k][0].len { t.send[k][1] = t.send[k][0]; clear(t.send[k][0]); } }
    return t.gain.pos < t.gain.len;
}

fn add(out: mut F32[], t: Track) {                                         // and not here
    let start = t.gain.start; let step = t.gain.step; let pos = t.gain.pos;
    for i in 0..min(len(out), 256) { out[i] = out[i] + t.out[i] * (start + step * f32(pos + i)); }
}

fn plus(out: mut F32[], in: F32[]) { for i in 0..len(out) { out[i] = out[i] + in[i]; } }

state Block { frames: U32, in: F32[64][2][] len frames, out: mut F32[2][] len frames }     // pointers to buffers of the C program

fn sum(io: Block) {
    for t in 0..64 { for side in 0..2 {
        if not is_null(io.in[t][side]) { plus(io.out[side], io.in[t][side]); }              // a buffer with its length
    } }
}
```

## v0.8 language contract, as far as it exists

v0.4 as defined in [systems/v4.md](systems/v4.md), plus functions, records, modules, host functions and the first part of v0.8. Implemented by `src/ok.c`; [GUIDE.md](GUIDE.md) is the full guide:

- **Bits (v0.8):** `& | ^ << >> ~` on the 64 bits of an `Int`, and hexadecimal literals. A shift count that is not 0 to 63 traps with status 10; `<<` traps on overflow; `>>` rounds down. Next to another operator that computes an `Int`, a bit operator needs parentheses. `wrap_add(a, b)` and `wrap_mul(a, b)` compute modulo 2^64.
- **Floats (v0.8):** `F32` and `F64` are IEEE 754 binary32 and binary64, C's `float` and `double`, as parameters, results, variables and record fields. Arithmetic never traps and never has more precision than its type; results are bit for bit those of C with `-ffp-contract=off`. Nothing is converted by itself: `f32 f64 trunc round_even round_sat f32_bits f32_from_bits` do it, and what has no `Int` value traps with status 9. A literal gets the type of what it is used with, else `F64`, and is rounded once. `abs min max sqrt floor ceil round sin cos tan tanh exp exp2 expm1 log log1p log2 log10 pow copysign is_nan is_finite`; `abs`, `min` and `max` also for `Int`. The emitted C stops the C compiler with an `#error` under `-ffast-math`.
- **Buffers (v0.8):** `T[]` (read-only) and `mut T[]` for elements of the types `U8 I8 U16 I16 U32 I32 U64 I64 F32 F64`. `Bytes` is `mut U8[]` and `Samples` is `mut I16[]`. An `Int` that does not fit an element traps with status 4; a `U64` holds the 64 bits of an `Int`. `buf[from..to]` passes a part of a buffer without a copy, and traps with status 3 unless it is inside. `var NAME: T[SIZE];` is an array on the stack, all 0, and `const NAME: T[SIZE] = [...];` a table. `copy(to, from)` and `fill(buf, value)`; `bytes(text)` passes a `Text` as `U8[]`; `text_len` and `text_is` read up to a 0 that must be there. There is no way from a buffer to a `Text`.
- **States (v0.8):** `state NAME { FIELD: TYPE, ... }` is a C struct that a function can change, passed by reference as `NAME` (read-only) or `mut NAME`. Fields are numbers in memory (`U8` to `I64`, `F32`, `F64`), `Bool`, other states, and arrays of these with up to 3 dimensions. Paths such as `m.trk[i].send[k][0].target` are read, assigned and passed on; every index is checked, and so is every value that is stored. `to = from;` copies a state, `clear(state);` sets it to zero, and `var NAME: STATE;` declares one on the stack. Names can stand for the same memory, and reads and stores keep the order of the program. `ref NAME = m.trk[i];` names a state in a state. A **buffer field** `NAME: [mut] T[] len LENGTH` is a pointer of the C program with its length, a constant or another field; `is_null(field)` asks for the pointer. No program can change the pointer or the length, and both are read again at each use. What the C program must not do while a call runs is in the [guide](GUIDE.md#what-c-owes-a-running-call).
- **What C declares (v0.8):** `include "dir/x.h";` puts an `#include` into the C and the header. `extern const NAME = VALUE;` is an `Int` constant that C has too, and `extern state NAME { ... }` a view of some members of `struct NAME`, with `const` for [members that are const](GUIDE.md#const-members). The C has a `_Static_assert` for each of them (exact type, size, alignment, no shared memory), so a wrong view does not compile. A view is used like a state, but is never copied, cleared or declared as a `var`. `state NAME as TAG { ... }` defines `struct TAG`. The types `Size` (`size_t`: what is no `Int` stops the function), `Char` (0 to 255) and `Void[]` (bytes) are there only for C; see the [guide](GUIDE.md#what-c-declares), also for what no compiler can check.
- **Functions of C (v0.8):** `extern fn bm_file_pread(f: bm_file, buf: mut Void[] len n, n: Size, at: U64) -> I64;` calls a C function with the signature that it has, also a `static inline` one. The C compiler compares the type of the whole function. A number that does not fit, a buffer that is too short, or a `NULL` where none can be stops the program before C is called; the length of a buffer comes from the buffer. `extern handle bm_file;` is a pointer that only C looks into, `extern handle const bm_json;` one to const, and `nullable` says where it can be `NULL`; no program can keep, return or make one. The [guide](GUIDE.md#functions-of-c) says how to bind a function, what must stay in C, and what C owes in return.
- **Constants (v0.8):** `const NAME = VALUE;` above the first use, an `Int` computed from literals and other constants, or one `Text` or float literal. An overflow in one is a compile error. Files share them through modules; their names are unique only among what a file can see.
- **Functions without a result (v0.8):** no `->`, called with a statement `NAME(...);`. In C they return a status and have no `ok_out`. `host fn` can omit the result too. `drop NAME(...);` throws a result away.
- **Loops and variables (v0.8):** `break;` and `continue;` for the innermost loop. A `var` holds an `Int`, a `Bool`, a `Text`, an `F32` or an `F64`.
- **Modules (v0.7):** `use NAME;`, first in a file, makes the functions and records of `NAME.ok` in the same directory visible in that file, and only there. No paths, no symbolic links, no circles; each module is loaded once, before its users, and at most 64 files make a program. Names of functions and records are unique in the whole program. `ok emit` writes one C file with everything in it.
- **Host functions (v0.7):** `host fn NAME(ctx: Host, ...) -> Int;` (or `Bool`, or a record) declares `int ok_host_NAME(ok_host *, ..., int64_t *ok_out)`, which the C program defines. It can also have no result. Any status other than 0 traps the calling functions with status 8. A `Host` is an opaque borrowed parameter that can only be passed on.
- **`while` (v0.7):** `while CONDITION { ... }`, only in functions with a `Host` parameter. The condition, host calls included, is evaluated before each pass.
- **Records (v0.6):** `record NAME { FIELD: TYPE, ... }` above its first use, with 1 to 64 `Int`, `Bool`, `F32` or `F64` fields; up to 256 in a file. A literal gives every field by name, in the declared order; `name.field` reads one. Records never change and are passed by value as parameters, results, `let` values and conditional results. They cannot be compared, nested or held in a `var`.
- **C header (v0.6):** `ok header FILE.ok` prints the C declarations of every function and record of a file. Headers of several files can be included together, also if they declare the same record; one with other fields stops the C compiler.
- **Functions (v0.5):** up to 256 in a file, each callable from the ones below it. Arguments match the parameter types exactly and are evaluated once, left to right; buffers, parts of them and `File` parameters can be passed on. A trap in a called function returns its status from every caller. Every function is exported as `ok_fn_<name>`; `ok check` and the CLI describe the last one. Every v0.2 to v0.7 program gives the same C as before.
- **Types:** scalar `Int` (signed 64-bit), `F32`, `F64`, `Bool`, and `Text`; borrowed parameter-only buffers, among them `Bytes` (mutable `0..255`) and `Samples` (mutable `-32768..32767`), and `File` (open file descriptor). Borrowed values cannot be returned, bound with `let`/`var`, or compared.
- **Bindings & control flow:** immutable parameters and `let`, mutable `var`, `if`/`else` statements, short-circuit `if ... then ... else ...` conditional expressions, definite-return checking on every path, `while` in functions with a `Host`, and bounded half-open loops `for i in 0..UPPER [step STRIDE] { ... }`. Bounds and optional `STRIDE` are evaluated once left-to-right before the loop starts; `STRIDE <= 0` traps even when `UPPER <= 0`, and the final advance past `UPPER` never overflows `Int`.
- **Checked `Int` arithmetic & v0.4 `Int` built-ins:** overflow and `/` or `%` by zero trap at run time instead of wrapping. v0.4 adds `add_fits(x, y) -> Bool` (overflow check without trapping), `min(a, b) -> Int`, and `clamp(x, lo, hi) -> Int` (traps if `lo > hi`).
- **Buffer & file built-ins:** `len(buf)`, checked `buf[i]` reads and `buf[i] = val;` writes (index and element-range traps), `read_at(file, buf, offset, count)` / `write_at(file, buf, offset, count)` (one positional syscall starting at `buf[0]`, retrying `EINTR` only, returning bytes transferred or `-1`), and `sync(file)` (`0` or `-1`).
- **C11 embedding ABI (`-DOK_NO_MAIN`):** emits `int ok_fn_<name>(..., <ret> *ok_out)` returning `0` on success (result stored in `*ok_out`) or a nonzero runtime error code (`*ok_out` untouched). It is the same for every function of a file. Each `Bytes` parameter expands to `(uint8_t *, int64_t)`, `Samples` to `(int16_t *, int64_t)`, `F32[]` to `(const float *, int64_t)`, `mut F32[]` to `(float *, int64_t)` and so on, and `File` to `int` fd. A record `R` is passed as `const ok_rec_R *` and returned through `ok_rec_R *ok_out`. A file whose last function takes and returns only `Int`, `Bool` and `Text` also emits a standalone CLI `main` when compiled without `-DOK_NO_MAIN`.

## Applications: HTTP, jobs, memory, lists and files

Two first-party Linux libraries of host functions let `.ok` code run a whole application:

- [platform/](platform/README.md): scoped memory, dynamic lists, and files and directories confined to one root.
- [okcore/](okcore/README.md): HTTP routes and background jobs on the OkCore C SDK in this repository (`build/sdk`, staged by root `make sdk`).

[okcore/inventory.ok](okcore/inventory.ok) uses all of them in one program: an HTTP route and a cancellable job that list a directory and count the lines of its files. From the repository root, `make oklang` and `make oklang-check` stage the SDK and build/test everything automatically; or from `oklang/` after `make -C .. sdk` (`OKCORE_SDK` defaults to `../../build/sdk` and remains overridable):

```sh
make
make -C okcore test-compose
```

[Memory, lists and files in callbacks](okcore/README.md#memory-lists-and-files-in-callbacks) shows how to start it and explains how the two libraries share a `Host`.

## Real processing vs. current host boundary

| Layer | Responsibility |
|---|---|
| **In OkLang** | Pure scalar decision rules; bounded buffer kernels (e.g., signed PCM16 mixing with saturation in `audio.ok`, 2×2 RGB8 box-filter downsampling in `image.ok`); chunked positional file transfer and flush control (`disk.ok`); checked arithmetic, bounds/range checks, and guaranteed-terminating `for` loops. With host functions: application control, such as the order of effects, retries, waits and lifecycle. |
| **Native C host** | Opening, creating, truncating, and closing files (`File` fds; the language has no paths, [platform/](platform/README.md) adds rooted relative ones); allocating, sizing, and owning buffers; codecs, parsing/serialization, networking, locking, concurrency, `errno` inspection, and platform policy; the definitions of host functions. |
| **Outside OkLang** | All UI code (HTML, JS, CSS). There is no frontend/JS/WASM generation target and no OkPhotos (or other app) integration code here. |

The standalone [demo](demo/README.md) illustrates offline C11 embedding (`-DOK_NO_MAIN`) of a single scalar rule (`demo/fits.ok`); it emulates predicates locally and does not modify or link against OkPhotos.

## Quickstart & test commands

Needs Linux with a C11 compiler (`cc`), `make`, and a POSIX shell. The random-program and record tests also need `python3` (3.8+), and the record tests a compiler with `-fsanitize=address,undefined`; without `python3`, `make test` skips them. `make test-v5`, `make test-v6` and `make test-v7` need `python3` and fail without it. `make test-v5`, `make test-v6` and a part of the v0.7 tests need `patch`. Systems verification (`systems/run.sh`, `systems/score.sh`) additionally needs Linux 5.9+, `nm`, `sha256sum`, and `awk`.

From `oklang/`:

```sh
# Build compiler and try a scalar CLI example
make
./ok check examples/parking.ok
mkdir -p build
./ok emit examples/parking.ok > build/parking.c
cc -std=c11 build/parking.c -o build/parking
./build/parking 130 car false                       # prints 1200

# Optional: the same compiler, but it emits faster C with the same results
make ok-opt
./ok-opt emit examples/parking.ok > build/parking-opt.c

# Core compiler, embedding demo, and historical scalar benchmark
make test                                           # language/compiler tests (default, -v1, records, v0.7, then v0.8) for ok and ok-opt, fuzzing included
make test-v7                                        # every byte of output as with the v0.7 compiler, for every v0.2-v0.7 program here, for random and for invalid ones
make test-v6                                        # the same C as the v0.6 compiler for every program here, and its results as the reference
make test-v5                                        # the same with the v0.5 compiler, for v0.5 programs
make fuzz SEED=2                                    # more random programs; another SEED gives other ones
make toolchain CC=gcc                               # whether this C compiler has one of two known errors
sh demo/test.sh                                     # standalone C11 embedding demo
sh bench/all.sh                                     # v0.1 vs v0.2 scalar benchmark

# Host libraries for applications
sh platform/test.sh                                 # memory, lists, files and directories
make -C okcore test                                 # HTTP and jobs, and both libraries in one program (uses ../../build/sdk from root `make sdk`, or pass OKCORE_SDK=...)

# Systems tasks (audio.ok, image.ok, disk.ok)
sh systems/run.sh systems/base                      # correctness vs C reference (264 + 310 + 255 cases)
sh systems/run.sh systems/base perf                 # correctness + paired timings vs C
sh systems/score.sh systems/v4                      # score all 7 v4 submissions
sh systems/size.sh                                  # static v3 vs v4 code-size & feature-adoption summary
```

## Systems evaluation & benchmarks

- **Systems authoring (v3 vs v4):** [systems/AUTHORING.md](systems/AUTHORING.md) (reproduced by `sh systems/size.sh`) summarizes static code size and v4 feature adoption across all 7 unassisted model submissions (comments and whitespace excluded: **8,963 → 8,017** code chars, **-10.6%**; **497 → 427** code lines, **-14.1%**; 27 v4 feature uses across 7/7 models) plus a descriptive `base .ok` vs `ref C` size comparison. It does not score correctness or performance.
- **Systems correctness & performance:** [systems/RESULTS.md](systems/RESULTS.md) — all 14 submission sets (7 models, v3 and v4) pass every case. Idiomatic v4 took 0.97x to 1.05x the time of plain C on audio, image and disk; the v3 compiler took 1.59x to 2.02x on audio and image. One machine; see the report for noise and caveats, and [systems/results/](systems/results/) for raw data.
- **Earlier scalar benchmark (v0.1 vs v0.2):** [bench/RESULTS.md](bench/RESULTS.md) (all 14 scalar submissions passed 67/67 cases; v0.2 code was 27% smaller on those three decision tasks).

## Limitations

- **Calls only go up the file:** no recursion, forward calls, overloads or function values. In a program with several functions none can have the name of a built-in one of v0.7.
- **Every function is exported, also those of modules:** a module with functions can be part of only one emitted C file per linked program. One with only records and host functions can be part of many. Modules are found only next to the file given to `ok`; there is no search path and no list of dependencies for build tools.
- **Host functions are trusted:** the compiler checks their types through the generated header, not what they do. A cast to the wrong context struct, a kept pointer or unlimited re-entry is not detected, and a `while` ends only if its condition does.
- **Calls are opaque by default:** the compiler assumes nothing about a helper's result, so an index or a stored value that comes from one stays checked (`ok-opt` uses the range of an `Int` result, see [Faster C](GUIDE.md#faster-c-optional)), and a loop that calls a helper is vectorized only if the C compiler can inline the helper and its checks. Compile with `-O3` where a helper runs per element.
- **Few loop forms:** `while` only with a `Host`, and `break` and `continue` only for the innermost loop. A `var` cannot hold a record.
- **Small type and operator set:** no `Text` fields, nested records, comparison of records or states, heap allocation, unsigned integers outside of buffers and states, buffers of records, arrays with several dimensions outside of states, or `Text` operations beyond `==`, `!=` and `bytes`.
- **Host-trusted borrowed arguments:** buffers and `File` cannot be returned or kept, and only small arrays are created in OkLang; runtime checks trust the lengths and descriptors passed by C. Buffers of one type can overlap; memory passed as two types is undefined in C.
- **Runtime traps without rollback:** overflow, `/` or `%` by zero, out-of-bounds/out-of-range buffer ops, slices and copies, bad `read_at`/`write_at` ranges, non-positive `step`, invalid `clamp` (`lo > hi`), wrong shift counts, floats without an `Int` value, and failed host functions trap at run time rather than compile time, and prior buffer or file writes remain visible.
- **Raw single-syscall file I/O:** `read_at`/`write_at` perform one positional syscall (retrying `EINTR` only) and return `-1` without `errno`; short transfers must be handled in OkLang.
- **Scalar representations:** `Int` is signed 64-bit (C callers must range-check larger/unsigned values); `Text` is NUL-terminated `const char *` whose return value may alias an input argument.
- **C11 output only:** no HTML, JS, CSS, or WebAssembly generation target; UI stays outside OkLang.
- **GCC 14 to 16 can drop a bounds test in C** (GCC PR 126313). The emitted C protects itself; other C in the same program needs `-fwrapv -fwrapv-pointer`, see [the guide](GUIDE.md#gcc-14-to-16).
- **Toolchain & maturity:** only the first compile error is reported; tested on Linux x86_64 with POSIX 64-bit `off_t` (systems harness requires Linux 5.9+); OkPhotos uses v0.6; the v0.7 applications here are the examples in `platform/` and `okcore/`.

## More

- [GUIDE.md](GUIDE.md) — full language guide, exit codes, and C embedding ABI
- [systems/v3.md](systems/v3.md) & [systems/v4.md](systems/v4.md) — frozen v3 and v4 syntax mini-guides
- [systems/TASKS.md](systems/TASKS.md) — exact contracts for `audio.ok`, `image.ok`, and `disk.ok`
- [systems/MEASURE.md](systems/MEASURE.md) — correctness and paired-timing harness
- [systems/AUTHORING.md](systems/AUTHORING.md) — v3 vs v4 code-size and feature-adoption summary
- [systems/RESULTS.md](systems/RESULTS.md) — systems correctness and performance results, with raw data in [systems/results/](systems/results/)
- [tests/records](tests/records) — tests of records and `ok header`, from OkPhotos `lang/toolchain/tests` with the paths adapted; they cover both `ok` and `ok-opt`; `ok-v6-to-v5.patch` turns the v0.6 source into the exact v0.5 source (sha256 `920ab9a2…`)
- [tests/v7](tests/v7) — tests of modules, host functions and `while`, with random programs that are also split into modules; `ok-v7-to-v6.patch` turns the stored v0.7 source, `tests/v8/ok-v7.c`, into the exact v0.6 source (sha256 `01f8e3ff…`)
- [tests/v8](tests/v8) — tests of v0.8 with random programs and a reference model (`floats.py`: exact vectors for `F32` and `F64`, and kernels compared with C, `python3 tests/v8/floats.py --kernels`; `buffers.py`: buffers of all types, `python3 tests/v8/buffers.py --time` times two loops against C; `hoist.py`: loops in a loop, against builds of the compiler that make no test before the loop around, or none at all; `states.py` and `random_states.py`: states, against a model of all memory; `buffer_fields.py`, `random_fields.py` and `fields.c`: buffer fields, `ref`, and what C owes a running call; `views.py`, `random_views.py` and `views.c`: views of C structs, with structs and views that do not fit; `externs.py`, `random_externs.py`, `extern_host.c` and `externs.c`: functions and handles of C, with signatures that do not fit, and what C gets, gives and changes; `toolchain.py`: whether the C compiler has a known error with floats, or one that drops a bounds test, and whether the emitted C is right all the same, `make toolchain`; `gcc_bounds.py`, `shapes.py` and `wrapv.py`: the block in the emitted C against the second one; `guarded.py`: tests that are added to the C, such as that a pointer into a buffer points into it), the source of the v0.7 compiler (`ok-v7.c`, sha256 `9353800b…`), and the comparison with it (`compare.py`), which also says which programs that v0.7 refuses can be valid now; notes of each work package
- [demo/README.md](demo/README.md) — standalone offline C11 embedding demo
- [bench/README.md](bench/README.md) & [bench/RESULTS.md](bench/RESULTS.md) — earlier v0.1 vs v0.2 scalar benchmark
