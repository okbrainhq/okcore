#!/usr/bin/env python3
"""Tests of the block against GCC PR 126313 in the C of ok (wrapv.py, K2d-NOTES.md): python3 tests/v8/gcc_bounds.py

GCC 14.1 to 16.2 can drop a test for an empty buffer that stands in front of the test of an index. The functions here are the 99 that
GCC 16.2.1 builds wrongly without the block (54 of them also from ok-opt), as many that it builds correctly, and others: indexes with nested
min and max and conditions, loops and loops in a loop that need an element, an invalid clamp, overflow. Each is called with 0 to 4 elements.
Status, result and all memory around the buffer must be those of a model in Python. The C is built for both emitters, with the builtin and the
portable helpers, with -O0, -O1, -O2, -O3, -Os and sanitizers, in four ways:

  the block alone       as it is emitted: must be right
  the flags alone       with -DOK_NO_GCC_WRAPV -fwrapv -fwrapv-pointer: must be right
  both                  must be right
  neither               with -DOK_NO_GCC_WRAPV: with -O2 and -O3 it must be wrong if plain C is wrong with this compiler, and right if that is right.
                        So this test shows on each machine whether it can see the error.

Also
  - the same with buffer fields: a function of the wrong shape gets a field whose length in use is 0, because the length that is stored is 0 or
    -1 or the pointer is NULL. Without the block it is wrong exactly in the builds in which plain C is wrong,
  - the same in a program with a C header ('include'), where the block stands before the header and behind it: for a function of the header with
    that shape, which must be inlined, too, and for one of the 99, also if the header ends by switching the options off. A compiler that leaves
    out the second block gives C that is wrong with such a header, and one that leaves out the first gives C in which the function of the header is.
    What the block cannot do is here as well: a header that is forced in with -include, in front of everything,
  - the same with a function of a C header that OkLang calls ('extern fn'): status 3 for an empty buffer and nothing written, no call left in a loop with -O2
    and -O3, and with the block alone the same assembly as with both flags,
  - the block is in all C once, right behind the includes, and once more behind the C headers of the program if there are any; it is in no header, and
    all else is byte for byte what a compiler gives that does not write it, for every .ok file here,
  - toolchain.py fails with that compiler if plain C is wrong, and only then,
  - the flags with which the tests here build C with sanitizers do report a signed overflow in it. (Below the block GCC does not.)
"""
import collections
import concurrent.futures
import itertools
import os
import pathlib
import re
import struct
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True  # no __pycache__ in the source tree
HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path[:0] = [str(HERE.parent / "records")]  # before this directory: both have a run.py
import run as base
from run import C_FLAGS, check, run
import wrapv

CC = wrapv.bare(base.CC)
EMITTERS = {"ok": [], "ok-opt": ["-DOKLANG_OPTIMIZE"]}
HELPERS = [], ["-DOK_NO_BUILTINS"]
MODES = {"-O0": ["-O0"], "-O1": ["-O1"], "-O2": ["-O2"], "-O3": ["-O3"], "-Os": ["-Os"], "sanitized": ["-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]}
LANES = {"the block alone": [], "the flags alone": [wrapv.OFF, *wrapv.FLAGS], "both": wrapv.FLAGS, "neither": [wrapv.OFF]}
MIN, MAX = -2**63, 2**63 - 1

# ---------------------------------------------------------------- the functions: fn f(x: mut U8[], y: U8[], i: Int, j: Int) -> Int { BODY }

FIRST = ["sink(x[1..len(x)]);", "sink(x[0..1]);", "let p = x[0];"]  # tests that only say that x is not empty
STORE, LOAD = "x[{e}] = 9; return 0;", "return x[{e}];"
WRONG = [f"{first} {use.format(e=e)}" for first, (indexes, uses) in itertools.product(FIRST, [
    (["clamp(1, 0, len(x) - 1)", "min(1, len(x) - 1)", "min(len(x) - 1, 1)"],
     [STORE, LOAD, "let e = {e}; x[e] = 9; x[e] = 7; return e;", "let e = {e}; sink(x[e..len(x)]); x[e] = 9; return e;"]),
    (["min(len(x), 2) - 1", "clamp(len(x) - 1, 0, 1)", "min(1, len(x) - 1) + 0", "min(len(x) - 1, 1) * 1", "1 - min(len(x) - 1, 1)", "max(min(len(x) - 1, 1), 0)", "min(max(len(x) - 1, 0), 1)"],
     [STORE, LOAD, "let e = {e}; if e < 0 {{ return -2; }} x[e] = 9; return e;"])]) for e in indexes for use in uses]
NEIGHBOURS = [f"{first} {use.format(e=e)}".strip() for first, e, use in itertools.chain(
    itertools.product(["", "sink(x[2..len(x)]);", "sink(x[0..2]);", "sink(x[i..len(x)]);", "sink(y[1..len(y)]);", "x[0] = 8;", "let p = x[1];", "if len(x) < 1 { return -1; }"],
                      ["clamp(1, 0, len(x) - 1)", "min(1, len(x) - 1)", "clamp(i, 0, len(x) - 1)", "1 - min(len(x) - 1, 1)", "min(max(len(x) - 1, 0), 1)", "len(x) - 1"], [STORE, LOAD]),
    itertools.product(FIRST, ["clamp(i, 0, len(x) - 1)", "min(i, len(x) - 1)", "len(x) - 1", "min(2, len(x) - 1)", "(len(x) - 1) % 2", "max(0, len(x) - 2)", "i"], [STORE, LOAD]))]
OTHERS = [f"{first} {body}" for first, body in itertools.product(FIRST, [
    *(use.format(e=e) for e in ("max(0, min(1, len(x) - 1))", "-max(-1, 1 - len(x))", "if len(x) > 1 then 1 else len(x) - 1", "min(min(1, len(x)), len(x) - 1)", "max(min(1, len(x) - 1), min(0, len(x) - 1))") for use in (STORE, LOAD)),
    # loops that need an element, and such that need none
    "for k in 0..2 { x[min(k, len(x) - 1)] = 3; } return 0;", "for k in 0..2 { x[k] = 3; } return 0;", "for k in 0..j { x[min(1, len(x) - 1)] = 3; } return 0;",
    "for k in min(1, len(x) - 1)..len(x) { x[k] = 3; } return 0;", "var s = 0; for k in 0..2 { s = s + x[clamp(k, 0, len(x) - 1)]; } return s;", "for k in 0..len(x) { x[k] = 3; } return 0;",
    "for k in 0..2 { for m in 0..2 { x[k + m] = 4; } } return 0;", "for k in 0..2 { for m in 0..2 { x[min(m, len(x) - 1)] = k; } } return 0;",
    "for k in 0..j { for m in 0..2 { x[k + min(m, len(x) - 1)] = 4; } } return 0;", "for k in 0..j { for m in 0..len(x) { x[m] = k; } } return 0;",
    # the first error counts
    "return x[min(1, len(x) - 1)] + 9223372036854775807;", "x[min(1, len(x) - 1)] = 9; return clamp(1, 2, 0);", "x[min(1, len(x) - 1)] = 256; return 0;"])]
OTHERS += ["return clamp(1, 0, len(x) - 1);", "return clamp(i, j, 1);", "return len(x) + 9223372036854775807;", "x[0] = 8; return i - 9223372036854775807;", "return min(1, len(x) - 1);",
           "return x[min(1, len(x) - 1)] * 4611686018427387904;", "for k in 0..2 { for m in 0..2 { x[k + m] = 4; } } return 0;", "for k in 0..len(x) { x[k] = x[len(x) - 1]; } return 0;", "return 0;"]
VOID = {  # of the chat that found it: (x) or (x, i), without a result
    "first": "sink(x[1..len(x)]); x[clamp(1, 0, len(x) - 1)] = 9;", "pick": "sink(x[1..len(x)]); x[clamp(i, 0, len(x) - 1)] = 9;", "bare": "x[0] = 8; x[clamp(i, 0, len(x) - 1)] = 9;"}
FUNCTIONS = [("", body) for body in WRONG + NEIGHBOURS + OTHERS] + list(VOID.items())
CHUNK = 100  # functions in a file

# Functions that get a buffer field. Without the block GCC 16.2.1 builds the first one wrongly with -O2, -O3 and -Os, but for -Os with the C
# of ok-opt and the builtin helpers. There, too, it builds the second one wrongly.
CALLEES = ["sink(x[1..len(x)]); x[clamp(1, 0, len(x) - 1)] = 9;", "sink(x[0..1]); x[clamp(1, 0, len(x) - 1)] = 9;"]
FIELDS = """state T { w: mut U8[2][] len m, m: I16 }
state S { b: mut U8[] len n, n: I32, t: T[2] }
fn sink(q: U8[]) { }
""" + "".join(f"fn callee{c}(x: mut U8[]) {{ {body} }}\nfn field{c}(s: S) {{ callee{c}(s.b); }}\nfn nested{c}(s: S, i: Int, k: Int) {{ callee{c}(s.t[i].w[k]); }}\n" for c, body in enumerate(CALLEES))
FIELDS_LENGTHS = [(0, 0), (0, -1), (0, 1), (0, 2), (0, 3), (1, 0), (1, 2)]  # whether the pointer is NULL, and the length that is stored


# A program with a C header. The header has a function of the wrong shape. Here C that stands behind the emitted C calls it, and below OkLang does.
SHAPE = WRONG[0]
HEADER_PROGRAM = f"""include "shape.h";
extern state shape_at {{ k: U32 }}
fn sink(q: U8[]) {{ }}
fn emitted(x: mut U8[]) -> Int {{ {SHAPE} }}
fn at(s: shape_at) -> Int {{ return s.k; }}
"""
HEADER = """#ifndef SHAPE_H
#define SHAPE_H
#include <stdint.h>
struct shape_at { uint32_t k; };
static inline int header_shape(uint8_t *x, int64_t n) {
    if (1 > n) return 3;
    const int64_t hi = n - 1;
    const int64_t i = 1 > hi ? hi : 1;
    if (i < 0 || i >= n) return 3;
    x[i] = 9;
    return 0;
}
#if defined(__GNUC__) && !defined(__clang__) && !defined(__INTEL_COMPILER)
@END@
#endif
#endif
"""
ENDINGS = {"nothing": "", "reset_options": "#pragma GCC reset_options", "no-wrapv": '#pragma GCC optimize ("no-wrapv")'}
HEADER_UNIT = """#include "@C@"
int call_header(uint8_t *x, int64_t n);
int call_header(uint8_t *x, int64_t n) { return header_shape(x, n); }
int call_loop(uint8_t *x, int64_t n, int64_t times);
int call_loop(uint8_t *x, int64_t n, int64_t times) {
    int all = 0;
    for (int64_t k = 0; k < times; k++) all |= header_shape(x, n);
    return all;
}
"""
HEADER_DRIVER = r"""#include <stdint.h>
#include <stdio.h>
#include <string.h>
int call_header(uint8_t *x, int64_t n);
int call_loop(uint8_t *x, int64_t n, int64_t times);
int ok_fn_emitted(uint8_t *ok_v_x, int64_t ok_n_x, int64_t *ok_out);
int main(void) { /* the function, the length, the status, and all memory around the buffer */
    for (int f = 0; f < 3; f++) for (int64_t n = 0; n < 4; n++) {
        uint8_t x[32];
        int64_t out = 0;
        memset(x, 0x55, sizeof x);
        const int status = f == 0 ? ok_fn_emitted(x + 16, n, &out) : f == 1 ? call_header(x + 16, n) : call_loop(x + 16, n, 3);
        printf("%s %d %d ", f == 0 ? "emitted" : "header", (int)n, status);
        for (size_t k = 0; k < sizeof x; k++) printf("%02x", x[k]);
        puts("");
    }
    return 0;
}
"""

# Functions of a C header that OkLang calls, once and in a loop. ok tests the length that it gives to header_shape, and GCC then knows more about it and
# does not have the error; what header_state finds in memory it does not know.
ACCESSOR_HEADER = HEADER.replace("#if defined(__GNUC__)", """struct shape_buf { uint8_t *x; int64_t n; };
static inline int header_state(struct shape_buf *b) {
    const int64_t n = b->n;
    if (1 > n) return 3;
    const int64_t hi = n - 1;
    const int64_t i = 1 > hi ? hi : 1;
    if (i < 0 || i >= n) return 3;
    b->x[i] = 9;
    return 0;
}
#if defined(__GNUC__)""", 1)
ACCESSOR_PROGRAM = f"""include "shape.h";
extern state shape_buf {{ x: mut U8[] len n, n: I64 }}
extern fn header_shape(x: mut U8[] len n, n: I64) -> I32;
extern fn header_state(b: mut shape_buf) -> I32;
fn sink(q: U8[]) {{ }}
fn emitted(x: mut U8[]) -> Int {{ {SHAPE} }}
fn once(x: mut U8[]) -> Int {{ return header_shape(x); }}
fn loop(x: mut U8[], times: Int) -> Int {{ var all = 0; for k in 0..times {{ all = all | header_shape(x); }} return all; }}
fn state(b: mut shape_buf) -> Int {{ return header_state(b); }}
fn states(b: mut shape_buf, y: mut U8[]) -> Int {{ var all = 0; for k in 0..len(y) {{ y[k] = header_state(b); all = all | y[k]; }} return all; }}
"""
ACCESSOR_DRIVER = r"""#include "shape-gen.h"
#include <stdio.h>
#include <string.h>
int main(void) { /* the function, the length, the status, the result, and all memory around the buffer */
    static const char *const names[] = { "emitted", "once", "loop", "state", "states" };
    for (int f = 0; f < 5; f++) for (int64_t n = 0; n < 4; n++) {
        uint8_t x[32], y[9];
        struct shape_buf b = { x + 16, n };
        int64_t out = 0;
        memset(x, 0x55, sizeof x);
        const int status = f == 0 ? ok_fn_emitted(x + 16, n, &out) : f == 1 ? ok_fn_once(x + 16, n, &out) : f == 2 ? ok_fn_loop(x + 16, n, 3, &out) : f == 3 ? ok_fn_state(&b, &out) : ok_fn_states(&b, y, 9, &out);
        printf("%s %d %d %d ", names[f], (int)n, status, (int)out);
        for (size_t k = 0; k < sizeof x; k++) printf("%02x", x[k]);
        puts("");
    }
    return 0;
}
"""


# ---------------------------------------------------------------- the model: the same text as Python

class Trap(Exception):
    pass


class Int(int):
    """An Int that stops with OK_OVERFLOW."""
    def make(v):
        if not MIN <= v <= MAX:
            raise Trap(1)
        return Int(v)
    __add__ = __radd__ = lambda a, b: Int.make(int(a) + int(b))
    __mul__ = __rmul__ = lambda a, b: Int.make(int(a) * int(b))
    __sub__ = lambda a, b: Int.make(int(a) - int(b))
    __rsub__ = lambda a, b: Int.make(int(b) - int(a))
    __neg__ = lambda a: Int.make(-int(a))

    def __mod__(a, b):
        return Int(abs(int(a)) % abs(b) * (-1 if a < 0 else 1))


class Buffer:
    def __init__(self, values):
        self.values = values

    def __getitem__(self, i):
        n = len(self.values)
        if isinstance(i, slice):
            if not 0 <= i.start <= i.stop <= n:
                raise Trap(3)
            return None  # only passed to sink
        if not 0 <= i < n:
            raise Trap(3)
        return Int(self.values[i])

    def __setitem__(self, i, v):
        self[i]
        if not 0 <= v <= 255:
            raise Trap(4)
        self.values[i] = int(v)


def clamp(x, lo, hi):
    if lo > hi:
        raise Trap(7)
    return max(lo, min(x, hi))


def python(body):
    """The body of one of the functions above as a Python function."""
    body = re.sub(r"\bif ([^;{}]*?) then ([^;{}]*?) else ([^;{}\]]*)", r"(\2 if \1 else \3)", body).replace("..", ":")
    lines, depth = ["def f(x, y, i, j):"], 1
    for part in re.findall(r"[^;{}]*[;{}]", body):
        text, end = part[:-1].strip(), part[-1]
        text = re.sub(r"^(let|var) ", "", text)
        text = re.sub(r"^for (\w+) in (.*):(.*)$", r"for \1 in map(Int, range(\2, \3))", text)
        if text:
            lines.append("    " * depth + text + ":" * (end == "{"))
        depth += {"{": 1, "}": -1, ";": 0}[end]
    env = {"Int": Int, "clamp": clamp, "sink": lambda part: None, "len": lambda b: Int(len(b.values))}
    exec("\n".join(lines), env)
    return env["f"]


def calls(body):
    """(n, i, j, status, result, the elements after it)."""
    f = python(body)
    some = [(0, 0), (1, 1), (-1, 2), (2, 2), (3, 0), (4, 1), (6, -3), (MIN, MAX), (MAX, 2)] if re.search(r"\b[ij]\b", body) else [(0, 0)]
    for n, (i, j) in itertools.product(range(5), some):
        x, y = Buffer([10 + k for k in range(n)]), Buffer([20 + k for k in range((n + 2) % 5)])
        try:
            status, out = 0, f(x, y, Int(i), Int(min(j, 9)))
        except Trap as trap:
            status, out = trap.args[0], None
        yield n, i, min(j, 9), status, 77 if out is None else int(out), x.values


# ---------------------------------------------------------------- the C program

DRIVER = r"""#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int function(uint8_t *, int64_t, const uint8_t *, int64_t, int64_t, int64_t, int64_t *);
@DECLARE@
static function *const table[] = { @TABLE@ };
typedef struct { int64_t f, n, i, j, status, out; uint8_t after[8]; } Call;
int main(int argc, char **argv) {
    static uint8_t x[136], want[136], y[64];
    Call c;
    long calls = 0;
    FILE *const in = argc > 1 ? fopen(argv[1], "rb") : NULL;
    if (!in) return 2;
    while (fread(&c, sizeof c, 1, in) == 1) { /* one line for each call that is wrong: the function, the call, and what it gave */
        int64_t out = 77;
        const int64_t m = (c.n + 2) % 5;
        memset(x, 0x55, sizeof x);
        memset(want, 0x55, sizeof want);
        memset(y, 0x33, sizeof y);
        for (int64_t k = 0; k < c.n; k++) x[64 + k] = (uint8_t)(10 + k);
        for (int64_t k = 0; k < m; k++) y[32 + k] = (uint8_t)(20 + k);
        memcpy(want + 64, c.after, (size_t)c.n);
        const int status = table[c.f](x + 64, c.n, y + 32, m, c.i, c.j, &out);
        if (status != c.status || out != c.out || memcmp(x, want, sizeof x) != 0)
            printf("%d %d %d %d %d %d %d %d\n", (int)c.f, (int)c.n, (int)c.i, (int)c.j, (int)c.status, status, out != c.out, memcmp(x, want, sizeof x) != 0);
        calls++;
    }
    printf("%ld calls\n", calls);
    return ferror(in) != 0;
}
"""

# Prints for each call: function, path, NULL, the length that is stored, the status, and all memory around the buffer.
FIELDS_DRIVER = r"""#include "fields.h"
#include <stdio.h>
#include <string.h>
int main(int argc, char **argv) { /* with an argument also with NULL, to which wrong C writes */
    (void)argv;
    static const int calls[][2] = { @CALLS@ };
    for (int f = 0; f < @COUNT@; f++) for (int path = 0; path < 2; path++) for (size_t c = 0; c < sizeof calls / sizeof *calls; c++) {
        uint8_t x[48];
        ok_st_S s;
        if (calls[c][0] && argc < 2) continue;
        memset(x, 0x55, sizeof x);
        memset(&s, 0, sizeof s);
        uint8_t *const p = calls[c][0] ? NULL : x + 24;
        if (path) { s.f_t[1].f_w[1] = p; s.f_t[1].f_m = (int16_t)calls[c][1]; }
        else { s.f_b = p; s.f_n = calls[c][1]; }
        int status = -1;
        switch (2 * f + path) { @SWITCH@ }
        printf("%d %d %d %d %d ", f, path, calls[c][0], calls[c][1], status);
        for (size_t k = 0; k < sizeof x; k++) printf("%02x", x[k]);
        puts("");
    }
    return 0;
}
"""


def compiled(cc, *argv):
    r = subprocess.run([*cc, *map(str, argv)], capture_output=True, text=True)
    if r.returncode != 0 or r.stderr:
        sys.exit(f"{wrapv.one_line([*cc, *argv])}\n{r.stdout}{r.stderr}")


class Tests:
    def __init__(self, tmp):
        self.tmp = tmp
        self.pool = concurrent.futures.ThreadPoolExecutor(os.cpu_count() or 1)
        # The compiler as it is, one that leaves the block out, and two that leave out one of the two in a program with C headers.
        text, call = (ROOT / "src" / "ok.c").read_text(), "print_gcc_wrapv();"
        first, second = f"    {call}\n    if (includes.count > 0) {{\n", f"        print_includes();\n        {call}\n"
        check(text.count(call) == 2 and text.count(first) == 1 and text.count(second) == 1, "ok.c writes the block at two places")
        self.planted = tmp / "ok-planted.c"
        self.planted.write_text(text.replace(call, "(void)0;"))
        (tmp / "ok-no-second.c").write_text(text.replace(second, "        print_includes();\n"))
        (tmp / "ok-no-first.c").write_text(text.replace(first, f"    if (includes.count == 0) {call}\n    if (includes.count > 0) {{\n"))
        for name, flags in EMITTERS.items():
            compiled(CC, "-std=c11", "-O1", *flags, "-o", tmp / name, ROOT / "src" / "ok.c")
            for fault in "planted", "no-second", "no-first":
                compiled(CC, "-std=c11", "-O1", *flags, "-o", tmp / f"{name}-{fault}", tmp / f"ok-{fault}.c")
        lanes = wrapv.takes_flags(CC)
        self.lanes = {name: flags for name, flags in LANES.items() if lanes or not set(wrapv.FLAGS) & set(flags)}
        if not lanes:
            print(f"note: {CC[0]} does not know {' '.join(wrapv.FLAGS)}; without the builds that need them")

    def emit(self, ok, path, command="emit"):
        r = run(self.tmp / ok, command, path)
        return r.returncode, r.stdout, r.stderr

    def plain(self):
        """For each mode whether this compiler builds plain C wrongly."""
        (self.tmp / "plain.c").write_text(wrapv.PLAIN)
        (self.tmp / "plain-main.c").write_text('#include <stdint.h>\nint plain(int64_t n);\nint main(void) { volatile int64_t n = 0; return plain(n); }\n')
        self.plain_wrong = {}
        for mode, flags in MODES.items():
            compiled(CC, *C_FLAGS, *flags, "-o", self.tmp / "plain", self.tmp / "plain.c", self.tmp / "plain-main.c")
            status = run(self.tmp / "plain").returncode
            check(status in (0, 3), f"plain C {mode}: {status}")
            self.plain_wrong[mode] = status == 0
        self.affected = self.plain_wrong["-O2"]
        check(self.plain_wrong["-O3"] == self.affected, "plain C is wrong with only one of -O2 and -O3")

    def functions(self):
        """Every function, in every build."""
        check(len(set(WRONG)) == 99 and len(NEIGHBOURS) >= 99 and not set(WRONG) & set(NEIGHBOURS), "the functions")
        chunks = [range(k, min(k + CHUNK, len(FUNCTIONS))) for k in range(0, len(FUNCTIONS), CHUNK)]
        declare, table = [], []
        with open(self.tmp / "calls", "wb") as out:
            for f, (name, body) in enumerate(FUNCTIONS):
                for n, i, j, status, result, after in calls(body):
                    out.write(struct.pack("=6q8s", f, n, i, j, status, result, bytes(after)))
                if name:  # an adapter
                    more = "" if name == "first" else ", int64_t"
                    declare.append(f"int ok_fn_{name}(uint8_t *, int64_t{more});\nstatic int call_{name}(uint8_t *x, int64_t n, const uint8_t *y, int64_t m, int64_t i, int64_t j, int64_t *out) "
                                   f"{{ (void)y; (void)m; (void)i; (void)j; (void)out; return ok_fn_{name}(x, n{', i' if more else ''}); }}")
                else:
                    declare.append(f"function ok_fn_f{f};")
                table.append(f"call_{name}" if name else f"ok_fn_f{f}")
        (self.tmp / "driver.c").write_text(DRIVER.replace("@DECLARE@", "\n".join(declare)).replace("@TABLE@", ", ".join(table)))
        for c, chunk in enumerate(chunks):
            text = f"fn sink{c}(q: U8[]) {{ }}\n"
            for f in chunk:
                name, body = FUNCTIONS[f]
                head = f"fn {name}(x: mut U8[]{'' if name == 'first' else ', i: Int'})" if name else f"fn f{f}(x: mut U8[], y: U8[], i: Int, j: Int) -> Int"
                text += f"{head} {{ {body.replace('sink(', f'sink{c}(')} }}\n"
            (self.tmp / f"part{c}.ok").write_text(text)
            for ok in EMITTERS:
                status, code, message = self.emit(ok, self.tmp / f"part{c}.ok")
                if status != 0:
                    sys.exit(f"gcc_bounds: {message}")
                (self.tmp / f"{ok}-{c}.c").write_text(code)

        def one(job):
            """The calls that are wrong in one build."""
            ok, helpers, mode, lane = job
            at = self.tmp / "-".join([ok, str(len(helpers)), mode, lane]).replace(" ", "_")
            compiled(CC, *C_FLAGS, *MODES[mode], *helpers, *self.lanes[lane], "-DOK_NO_MAIN", "-o", at, self.tmp / "driver.c", *(self.tmp / f"{ok}-{c}.c" for c in range(len(chunks))))
            r = run(at, self.tmp / "calls")
            check(r.returncode == 0 and not r.stderr, f"{ok} {helpers} {mode}, {lane}: {r.returncode}\n{r.stderr[:2000]}")
            *wrong, last = r.stdout.splitlines() or [""]
            check(re.fullmatch(r"\d{3,} calls", last), f"{ok} {helpers} {mode}, {lane}: {last}")
            return job, last, [tuple(map(int, line.split())) for line in wrong]

        jobs = list(itertools.product(EMITTERS, HELPERS, MODES, self.lanes))
        count = collections.Counter()
        for (ok, helpers, mode, lane), last, wrong in self.pool.map(one, jobs):
            about = f"{ok}{' ' + helpers[0] if helpers else ''} {mode}, {lane}"
            tell = "\n  ".join(f"{FUNCTIONS[f][1]}  with {n} elements, i = {i}, j = {j}: status {got} and not {want}" for f, n, i, j, want, got, _, _ in wrong[:5])
            if lane != "neither":
                check(not wrong, f"{about}: {len(wrong)} calls are wrong\n  {tell}")
                continue
            # Only an empty buffer that is not noticed is this error. What comes next can stop the function all the same, with another status.
            check(all(n == 0 and want == 3 and got != 3 for _, n, _, _, want, got, _, _ in wrong), f"{about}: wrong in another way\n  {tell}")
            if not self.plain_wrong[mode]:
                check(not wrong, f"{about}: plain C is right, and {len(wrong)} calls are wrong\n  {tell}")
            functions = {f for f, *_ in wrong}
            if mode in ("-O2", "-O3") and self.plain_wrong[mode]:
                check(functions, f"{about}: plain C is wrong, and no function here is: this test does not see the error")
            count[ok, bool(helpers), mode] = sum(f < 99 for f in functions), len(functions)
        rows = len(calls_of := (self.tmp / "calls").read_bytes()) // (6 * 8 + 8)
        check(calls_of and last == f"{rows} calls", "not all calls were made")
        print(f"{len(FUNCTIONS)} functions, {rows} calls in each of {len(jobs)} builds; plain C is {'wrong with ' + ', '.join(m for m, w in self.plain_wrong.items() if w) if any(self.plain_wrong.values()) else 'right'}")
        for ok in EMITTERS:
            print(f"  {ok}: with neither the block nor the flags wrong: " + "; ".join(f"{mode}{' portable' if portable else ''} {a} of the 99, {b} of all" for (o, portable, mode), (a, b) in count.items() if o == ok and mode in ("-O2", "-O3", "-Os")))
        print(f"  with {', '.join(name for name in self.lanes if name != 'neither')}: none wrong" if not base.failures else "  FAILED")

    def fields(self):
        """A buffer field with a length in use of 0, passed to a function of the wrong shape. The error needs a function that is compiled for itself:
        once it is inlined, GCC knows more about the length. So there are builds that keep it one, by a declaration in front of the C."""
        before = base.failures
        (self.tmp / "fields.ok").write_text(FIELDS)
        (self.tmp / "keep.h").write_text("#include <stdint.h>\n" + "".join(f"__attribute__((noinline)) int ok_fn_callee{c}(uint8_t *, int64_t);\n" for c in range(len(CALLEES))))
        for ok in EMITTERS:
            for command, name in ("emit", f"{ok}-fields.c"), ("header", "fields.h"):
                status, text, message = self.emit(ok, self.tmp / "fields.ok", command)
                if status != 0:
                    sys.exit(f"gcc_bounds: {message}")
                (self.tmp / name).write_text(text)
        switch = " ".join(f"case {2 * c}: status = ok_fn_field{c}(&s); break; case {2 * c + 1}: status = ok_fn_nested{c}(&s, 1, 1); break;" for c in range(len(CALLEES)))
        (self.tmp / "fields-driver.c").write_text(FIELDS_DRIVER.replace("@CALLS@", ", ".join(f"{{{null}, {n}}}" for null, n in FIELDS_LENGTHS)).replace("@COUNT@", str(len(CALLEES))).replace("@SWITCH@", switch))
        want = []
        for (c, body), path, (null, n) in itertools.product(enumerate(CALLEES), range(2), FIELDS_LENGTHS):
            memory, x, status = bytearray(b"\x55" * 48), Buffer([0x55] * (0 if null else max(n, 0))), 0
            try:
                python(body)(x, None, None, None)
            except Trap as trap:
                status = trap.args[0]
            memory[24:24 + len(x.values)] = bytes(x.values)
            want.append((c, path, null, n, status, memory.hex()))
        check({w[3] for w in want if w[4] == 3 and not w[2]} == {0, -1} and all(w[4] == 0 for w in want if w[3] > 0 and not w[2]), "the model of the buffer fields")

        def one(job):
            ok, helpers, mode, lane, keep = job
            at = self.tmp / "-".join(["fields", ok, str(len(helpers)), mode, lane, str(keep)]).replace(" ", "_")
            compiled(CC, *C_FLAGS, *MODES[mode], *helpers, *self.lanes[lane], *(["-include", self.tmp / "keep.h"] if keep else []), "-I", self.tmp, "-DOK_NO_MAIN", "-o", at, self.tmp / "fields-driver.c", self.tmp / f"{ok}-fields.c")
            expected = [w for w in want if not w[2] or lane != "neither"]
            r = run(at, *["null"] * (lane != "neither"))
            got = [(*map(int, line.split()[:5]), line.split()[5]) for line in r.stdout.splitlines()]
            check(r.returncode == 0 and not r.stderr and len(got) == len(expected), f"buffer fields, {job}: {r.returncode}\n{r.stderr[:2000]}")
            return job, [(w, g) for w, g in zip(expected, got) if w != g]

        jobs, seen, inlined = list(itertools.product(EMITTERS, HELPERS, MODES, self.lanes, (True, False))), collections.defaultdict(set), 0
        for (ok, helpers, mode, lane, keep), wrong in self.pool.map(one, jobs):
            about = f"a buffer field, {ok}{' ' + helpers[0] if helpers else ''} {mode}, {lane}, {'the function is kept' if keep else 'the function can be inlined'}"
            tell = "\n  ".join(f"{CALLEES[w[0]]}  {'nested' if w[1] else 'direct'}, {'NULL, ' if w[2] else ''}length {w[3]}: status {g[4]} and not {w[4]}, memory {g[5]}" for w, g in wrong[:4])
            if lane != "neither":
                check(not wrong, f"{about}: {len(wrong)} calls are wrong\n  {tell}")
                continue
            check(all(w[4] == 3 and g[4] != 3 for w, g in wrong), f"{about}: wrong in another way\n  {tell}")
            functions = {w[0] for w, _ in wrong}
            if not keep:
                check(self.plain_wrong[mode] or not wrong, f"{about}: plain C is right, and {len(wrong)} calls are wrong\n  {tell}")
                inlined += bool(wrong)
                continue
            # Exactly where plain C is wrong; and then for the stored length 0 and for -1, by both paths, with a write to memory.
            check(bool(functions) == self.plain_wrong[mode], f"{about}: plain C is {'wrong' if self.plain_wrong[mode] else 'right'}, and wrong here are {sorted(functions)}\n  {tell}")
            if mode in ("-O2", "-O3") and self.plain_wrong[mode]:
                check(0 in functions, f"{about}: plain C is wrong, and {CALLEES[0]} is not")
            for c in functions:
                check({(w[1], w[3]) for w, g in wrong if w[0] == c and g[5] != w[5]} == set(itertools.product(range(2), (0, -1))), f"{about}: not each empty field is written to\n  {tell}")
                seen[c].add(f"{ok}{' portable' if helpers else ''} {mode}")
        if base.failures == before:
            print(f"buffer fields, empty ones and others: {len(want)} calls in each of {len(jobs)} builds; as emitted none wrong. With neither the block nor the flags")
            for c, body in enumerate(CALLEES):
                print(f"  {body}  wrong in {len(seen[c])} builds{': ' * bool(seen[c])}{', '.join(sorted(seen[c]))}")
            print(f"  and in {inlined} of the builds where it can be inlined")

    def headers(self):
        """A program with a C header, whose functions the first block is for, and which can end by switching the options off."""
        before = base.failures
        (self.tmp / "shape.ok").write_text(HEADER_PROGRAM)
        (self.tmp / "shape-driver.c").write_text(HEADER_DRIVER)
        for name, end in ENDINGS.items():
            (self.tmp / name).mkdir(exist_ok=True)
            (self.tmp / name / "shape.h").write_text(HEADER.replace("@END@", end))
        compilers = {"as it is": "", "without the second block": "-no-second", "without the first block": "-no-first"}
        for ok, fault in itertools.product(EMITTERS, compilers.values()):
            status, code, message = self.emit(f"{ok}{fault}", self.tmp / "shape.ok")
            if status != 0:
                sys.exit(f"gcc_bounds: {message}")
            check(code.count(wrapv.BLOCK) == 2 - bool(fault) and bool(wrapv.without_block(code)[1]) == bool(fault), f"the C of {ok}{fault}, and what without_block says to it")
            (self.tmp / f"{ok}{fault}-shape.c").write_text(code)
            (self.tmp / f"{ok}{fault}-unit.c").write_text(HEADER_UNIT.replace("@C@", f"{ok}{fault}-shape.c"))
            (self.tmp / f"{ok}{fault}-shape.h").write_text(self.emit(f"{ok}{fault}", self.tmp / "shape.ok", "header")[1])
        want = []
        for f, n in itertools.product(range(3), range(4)):
            x, status = Buffer([0x55] * n), 0
            try:
                python(SHAPE)(x, None, None, None)
            except Trap as trap:
                status = trap.args[0]
            want.append(("emitted" if f == 0 else "header", n, status, (b"\x55" * 16 + bytes(x.values) + b"\x55" * (16 - n)).hex()))
        check([w[2] for w in want] == [3, 0, 0, 0] * 3, "the model of the functions with a header")

        def one(job):
            compiler, ok, helpers, mode, end, lane, forced = job
            at, unit = self.tmp / ("-".join(map(str, ["shape", *job])).replace(" ", "_")), self.tmp / f"{ok}{compilers[compiler]}-unit.c"
            flags = [*C_FLAGS, *MODES[mode], *helpers, *self.lanes[lane], *(["-include", self.tmp / f"{ok}{compilers[compiler]}-shape.h"] if forced else []), "-I", self.tmp / end, "-DOK_NO_MAIN"]
            compiled(CC, *flags, "-o", at, self.tmp / "shape-driver.c", unit)
            r = run(at)
            got = [(line.split()[0], *map(int, line.split()[1:3]), line.split()[3]) for line in r.stdout.splitlines()]
            check(r.returncode == 0 and not r.stderr and len(got) == len(want), f"a program with a C header, {job}: {r.returncode}\n{r.stderr[:2000]}")
            compiled(CC, *flags, "-S", "-o", f"{at}.s", unit)
            return job, [(w, g) for w, g in zip(want, got) if w != g], "header_shape" in pathlib.Path(f"{at}.s").read_text()

        jobs = [job for job in itertools.product(compilers, EMITTERS, HELPERS, MODES, ENDINGS, self.lanes, (False, True)) if job[0] == "as it is" or job[5] == "the block alone" and not job[6]]
        seen = collections.Counter()
        for job, wrong, kept in self.pool.map(one, jobs):
            compiler, ok, helpers, mode, end, lane, forced = job
            about = f"a program with a C header that ends with {end}, {ok}{' ' + helpers[0] if helpers else ''} {mode}, {lane}, {compiler}{', forced in with -include' if forced else ''}"
            tell = "\n  ".join(f"the {w[0]} function, {w[1]} elements: status {g[2]} and not {w[2]}, memory {g[3]}" for w, g in wrong[:4])
            check(all(w[1] == 0 and g[2] == 0 and g[3] != w[3] for w, g in wrong), f"{about}: wrong in another way\n  {tell}")
            which, block, off = {w[0] for w, _ in wrong}, wrapv.OFF not in self.lanes[lane], end == "no-wrapv"
            flags = set(wrapv.FLAGS) <= set(self.lanes[lane])
            # Which of the two functions are without wrapping arithmetic, by what GCC's manual says of the pragmas and flags.
            bare = set()
            if not flags and (not block or forced or compiler == "without the first block"):
                bare.add("header")
            if (not block and (not flags or off)) or (compiler == "without the second block" and end != "nothing"):
                bare.add("emitted")
            check(which <= bare, f"{about}: wrong is {sorted(which)}\n  {tell}")
            check(self.plain_wrong[mode] or not which, f"{about}: plain C is right, and wrong is {sorted(which)}\n  {tell}")
            if mode in ("-O2", "-O3"):
                if self.plain_wrong[mode]:
                    check(which == bare, f"{about}: wrong must be {sorted(bare)}, but is {sorted(which)}: this test does not see the error\n  {tell}")
                if compiler == "as it is" and block and (flags or not forced):
                    check(not kept, f"{about}: the function of the header is not inlined")
                for f in which:
                    seen[compiler if not forced else "forced in", lane, end, f] += 1
        if base.failures == before:
            print(f"a program with a C header: {len(want)} calls in each of {len(jobs)} builds. As emitted none is wrong, and with -O2 and -O3 the function of the header is inlined, however the header ends")
            for (compiler, lane, end, f), n in sorted(seen.items()):
                print(f"  wrong with -O2 and -O3: {compiler}, {lane}, a header that ends with {end}: the {f} function, in {n} builds")

    def accessors(self):
        """A function of a C header with the shape of the error, called from OkLang."""
        before = base.failures
        (self.tmp / "call.ok").write_text(ACCESSOR_PROGRAM)
        (self.tmp / "call-driver.c").write_text(ACCESSOR_DRIVER)
        for name, end in ENDINGS.items():
            (self.tmp / name).mkdir(exist_ok=True)
            (self.tmp / name / "shape.h").write_text(ACCESSOR_HEADER.replace("@END@", end))
        compilers = {"as it is": "", "without the first block": "-no-first"}
        for ok, fault in itertools.product(EMITTERS, compilers.values()):
            for command, end in ("emit", "c"), ("header", "h"):
                status, code, message = self.emit(f"{ok}{fault}", self.tmp / "call.ok", command)
                if status != 0:
                    sys.exit(f"gcc_bounds: {message}")
                (self.tmp / (f"{ok}{fault}-call.c" if end == "c" else "shape-gen.h")).write_text(code)
        want = []
        for f, n in itertools.product(("emitted", "once", "loop", "state", "states"), range(4)):
            after = b"\x55" * 16 + bytes(9 if k == min(1, n - 1) else 0x55 for k in range(n)) + b"\x55" * (16 - n)
            want.append((f, n, 3 if f == "emitted" and n == 0 else 0, 3 if f != "emitted" and n == 0 else 0, after.hex()))

        def one(job):
            compiler, ok, helpers, mode, end, lane = job
            at, unit = self.tmp / "-".join(map(str, ["call", *job])).replace(" ", "_"), self.tmp / f"{ok}{compilers[compiler]}-call.c"
            flags = [*C_FLAGS, *MODES[mode], *helpers, *self.lanes[lane], "-I", self.tmp / end, "-DOK_NO_MAIN"]
            compiled(CC, *flags, "-I", self.tmp, "-o", at, self.tmp / "call-driver.c", unit)
            r = run(at)
            got = [(line.split()[0], *map(int, line.split()[1:4]), line.split()[4]) for line in r.stdout.splitlines()]
            check(r.returncode == 0 and not r.stderr and len(got) == len(want), f"a function of a C header, {job}: {r.returncode}\n{r.stderr[:2000]}")
            compiled(CC, *flags, "-S", "-o", f"{at}.s", unit)
            return job, [(w, g) for w, g in zip(want, got) if w != g], pathlib.Path(f"{at}.s").read_text()

        jobs, seen, same, assembly = [job for job in itertools.product(compilers, EMITTERS, HELPERS, MODES, ENDINGS, self.lanes) if job[0] == "as it is" or job[5] == "the block alone"], collections.Counter(), 0, {}
        for job, wrong, text in self.pool.map(one, jobs):
            compiler, ok, helpers, mode, end, lane = job
            about = f"a function of a C header that ends with {end}, called from OkLang, {ok}{' ' + helpers[0] if helpers else ''} {mode}, {lane}, {compiler}"
            tell = "\n  ".join(f"{w[0]}, {w[1]} elements: status {g[2]}, result {g[3]}, memory {g[4]}" for w, g in wrong[:4])
            block, flags, which = wrapv.OFF not in self.lanes[lane], set(wrapv.FLAGS) <= set(self.lanes[lane]), {w[0] for w, _ in wrong}
            check(all(w[1] == 0 for w, _ in wrong) and (self.plain_wrong[mode] or not wrong), f"{about}: wrong in another way, or plain C is right\n  {tell}")
            if block and compiler == "as it is":
                check(not wrong, f"{about}: {sorted(which)}\n  {tell}")
                if mode in ("-O2", "-O3"):
                    check("header_s" not in text, f"{about}: the function of the header is not inlined")
                if mode != "sanitized":  # -g writes down the flags
                    assembly[ok, bool(helpers), mode, end, lane] = text
            elif mode in ("-O2", "-O3") and self.plain_wrong[mode] and not flags and compiler != "as it is":
                check({"state", "states"} <= which <= {"once", "loop", "state", "states"}, f"{about}: wrong is {sorted(which)}: this test does not see the error\n  {tell}")
            for f in which:
                seen[compiler, lane, end, f] += 1
        for (*job, lane), text in assembly.items():
            if lane == "both":
                check(assembly[(*job, "the block alone")] == text, f"a function of a C header, {job}: the block alone gives other machine code than both flags")
                same += 1
        if base.failures == before:
            print(f"a function of a C header that OkLang calls: {len(want)} calls in each of {len(jobs)} builds. As emitted none is wrong, and with -O2 and -O3 no call of it is left; in {same} pairs of builds the block alone gives the machine code of both flags")
            for (compiler, lane, end, f), n in sorted(seen.items()):
                print(f"  wrong: {compiler}, {lane}, a header that ends with {end}: {f}, in {n} builds")

    def text(self):
        """The block is all that is new in the C."""
        before = base.failures
        good = self.emit("ok", self.tmp / "part0.ok")[1]
        old, last = good.replace(wrapv.BLOCK, ""), "#define OK_OK 0\n"
        check(wrapv.without_block(good) == (old, None), "without_block")
        for bad in old, good.replace(wrapv.BLOCK, wrapv.BLOCK * 2), old.replace(last, last + wrapv.BLOCK), wrapv.BLOCK + old, good.replace("PR 126313", "PR 126314"), good + "/* wrapv */\n":
            check(wrapv.without_block(bad)[1], "without_block takes a wrong block")
        files = [p for p in sorted(ROOT.rglob("*.ok")) if "build" not in p.relative_to(ROOT).parts] + sorted(self.tmp.glob("part*.ok"))

        def one(path):
            emitted = twice = 0
            for ok, command in itertools.product(EMITTERS, ("emit", "emit-v1", "header", "check")):
                now, old = self.emit(ok, path, command), self.emit(f"{ok}-planted", path, command)
                if command.startswith("emit") and now[0] == 0:
                    code, wrong = wrapv.without_block(now[1])
                    check(not wrong, f"{ok} {command} {path}: {wrong}")
                    copies = now[1].count(wrapv.BLOCK)
                    check(copies == 1 + bool(re.search(r"^include\b", path.read_text(), re.M)), f"{ok} {command} {path}: the block is there {copies} times")
                    now = 0, code, now[2]
                    emitted += 1
                    twice += copies == 2
                check(now == old, f"{ok} {command} {path}: more is new than the block")
                check(not any(mark in now[1] + old[1] for mark in wrapv.MARKS), f"{ok} {command} {path}: a part of the block")
            return emitted, twice
        n, twice = map(sum, zip(*self.pool.map(one, files)))
        check(n > 250 and twice >= 4, f"only {n} C files, {twice} with C headers")
        if base.failures == before:
            print(f"{n} C files of {len(files)} programs have the block once behind the includes, {twice} of them once more behind the C headers of the program, and nothing else that is new; no header has it")

    def planted_fault(self):
        """toolchain.py with a compiler that leaves the block out."""
        r = run(sys.executable, HERE / "toolchain.py", "--ok-c", self.planted)
        last = r.stdout.splitlines()[-1] if r.stdout else ""
        if self.affected:
            check(r.returncode == 1 and last == "toolchain: FAILED: this C compiler drops a bounds test in the C of ok", f"toolchain.py with a compiler without the block: {r.returncode} {last}\n{r.stderr}")
        else:
            check(r.returncode == 0 and last == "toolchain: not affected", f"toolchain.py with a compiler without the block: {r.returncode} {last}\n{r.stderr}")
        print(f"toolchain.py with a compiler that leaves the block out: exit status {r.returncode}, {last}")

    def overflow(self):
        """Which builds with sanitizers see a signed overflow in the C: a function whose test for it was taken out."""
        (self.tmp / "add.ok").write_text("fn add(a: Int, b: Int) -> Int { return a + b; }\n")
        code, n = re.subn(r"^    if \(b > 0 \?.*return OK_OVERFLOW;\n", "", self.emit("ok", self.tmp / "add.ok")[1], flags=re.M)
        check(n == 1, "the test for an overflow")
        (self.tmp / "add.c").write_text(code)

        def of(path):
            found = re.findall(r'^SANITIZE = "(.*?)"', path.read_text(), re.M)
            check(len(found) == 1, f"SANITIZE in {path}")
            return found[0].split()

        def reports(flags):
            compiled(CC, *C_FLAGS, *flags, "-o", self.tmp / "add", self.tmp / "add.c")
            r = run(self.tmp / "add", str(MAX), "1")
            return r.returncode != 0 and "signed integer overflow" in r.stderr
        san = ["-fsanitize=undefined", "-fno-sanitize-recover=all"]
        lanes = {"run.sh, -O0": ["-O0", *san, wrapv.OFF], "run.sh, -O1": ["-O1", *san, wrapv.OFF], "records, v7 and v8": base.SANITIZE,
                 "fuzz.py": of(HERE.parent / "fuzz.py"), "random_buffers.py": of(HERE / "random_buffers.py")}
        for name, flags in lanes.items():
            check(reports(flags), f"the sanitizers of {name} do not report a signed overflow in the C: {' '.join(flags)}")
        shell = (HERE.parent / "run.sh").read_text()
        check(shell.count('REPORT="$SAN -DOK_NO_GCC_WRAPV"') == 1 and len(re.findall(r"^ *build \w+ \$REPORT$", shell, re.M)) == 8 and '"-O1 $REPORT"' in shell, "the flags of run.sh are others than here")
        block = {" ".join(flags): reports([*flags, *san]) for flags in (["-O0"], ["-O1"], ["-O2"])}
        print(f"a signed overflow in the C is reported with the sanitizers of: {'; '.join(lanes)}. With the block on: " + ", ".join(f"{mode} {'yes' if yes else 'no'}" for mode, yes in block.items()))


def main():
    with tempfile.TemporaryDirectory(prefix="ok-test-") as folder:
        tests = Tests(pathlib.Path(folder))
        tests.plain()
        for step in tests.functions, tests.fields, tests.headers, tests.accessors, tests.text, tests.planted_fault, tests.overflow:
            step()
    print(f"{base.failures} failed" if base.failures else "ok")
    return base.failures != 0


if __name__ == "__main__":
    sys.exit(main())
