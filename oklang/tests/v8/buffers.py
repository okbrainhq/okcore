#!/usr/bin/env python3
"""Tests of typed buffers, slices, arrays, tables, copy and fill, with src/ok.c: python3 tests/v8/buffers.py

  - programs that must be refused, and calls with status, result and every element (buffer_cases.py): NULL, empty,
    overlapping and invalid views, the order of evaluation, every kind of trap,
  - every type of elements, read, written, copied, filled and converted into every other one, at all edges,
  - Int to float in loops (L11): the copy that computes in int32_t, the one in int64_t and the one with all checks
    against exact numbers, for operands around the ends of 32 and 64 bits,
  - loops that count in int32_t in the narrow copy, from and to numbers around the ends of 32 and 64 bits,
  - elements that are next to each other, which the fast copies read and write through one pointer,
  - loops in a loop, whose tests are made before it as far as possible, for numbers around the ends of 64 bits,
  - the closer ranges of & | ^ << >> in the fast copies, at their ends,
  - buffers.ok with buffers.c: the types in C, host functions, and loops of audio programs against the same in C,
  - what is in the C, and which loops the C compiler vectorizes,
  - random programs (random_buffers.py, on its own), and changed ones.

Everything runs for both builds of the compiler and in all modes of run.py. Each loop with a preflight also runs
with one that fails, and each narrow copy also as the other one.

  --rounds N      number of random programs of random_programs.py that are changed; 40 if omitted
  --seed N        seed of the first one
  --time          only the time of two loops against C, for the C compiler $CC; needs a quiet machine
"""
import argparse
import pathlib
import re
import shutil
import struct
import sys
import tempfile

sys.dont_write_bytecode = True  # no __pycache__ in the source tree
HERE = pathlib.Path(__file__).resolve().parent
import floats  # it makes the other directories importable
v8, base, fuzz = floats.v8, floats.base, floats.fuzz
from run import BUILDS, CC, C_FLAGS, build, check, run
import buffer_cases as cases
import float_model as model
import guarded
import random_floats

MIN, MAX = fuzz.MIN, fuzz.MAX
RANGES = {"U8": (0, 255), "I8": (-128, 127), "U16": (0, 65535), "I16": (-32768, 32767), "U32": (0, 2**32 - 1), "I32": (-2**31, 2**31 - 1), "U64": (MIN, MAX), "I64": (MIN, MAX)}
FLOATS = {"F32": model.fast32, "F64": model.fast64}


def inside(t, v):
    return RANGES[t][0] <= v <= RANGES[t][1]


class Tests(floats.Tests):
    def errors(self):
        for files, at, message in cases.ERRORS:
            self.refused(self.program(files), at, message, files)

    def numbers_only(self):
        """Condition K2-1: copy and fill refuse everything but buffers of numbers."""
        for call, at, message in cases.NUMBERS_ONLY:
            self.refused(self.program({"root": cases.NUMBERS_ONLY_HEAD + call + "\n}"}), f"3:{at}", message, call)
        # and accept all of those
        for t in (*RANGES, *FLOATS):
            value = "0.5" if t in FLOATS else "1"
            path = self.program({"good": f"fn f(d: mut {t}[], s: {t}[]) {{ copy(d, s); fill(d, {value}); }}"})
            check(self.compiler("check", path).returncode == 0, f"copy and fill of {t}")

    def valid(self):
        for source, signature in cases.VALID:
            path = self.program({"valid": source})
            r = self.compiler("check", path)
            check((r.returncode, r.stdout, r.stderr) == (0, signature + "\n", ""), f"check: {source!r}\n  {r.stdout}{r.stderr}")
            if r.returncode == 0:
                self.generate(path)
                self.compile_module("valid", ["-O1"], *floats.WARNINGS)

    def values(self):
        v8.Tests.values(self, cases.CALLS)

    # ---------------------------------------------------------------- elements

    def elements(self):
        """Each type of elements: get, put, copy, fill, arrays and tables; and a loop from each to each other one."""
        values = sorted({v + d for lo, hi in RANGES.values() for v in (lo, hi) for d in (-1, 0, 1) if inside("I64", v + d)} | {-7, 7, 2**62, 0x9E3779B1})
        source, calls = "", []
        for t in RANGES:
            fit = [v for v in values if inside(t, v)]
            source += f"const T{t}: {t}[{len(fit)}] = [{', '.join(map(str, fit))}];\n"
            source += f"""fn get{t}(b: {t}[], i: Int) -> Int {{ return b[i]; }}
fn put{t}(b: mut {t}[], i: Int, v: Int) {{ b[i] = v; }}
fn fill{t}(b: mut {t}[], v: Int) {{ fill(b, v); }}
fn array{t}(v: Int) -> Int {{ var a: {t}[3]; a[1] = v; return a[0] + a[1] + a[2]; }}
fn table{t}(i: Int) -> Int {{ return T{t}[i]; }}
fn loop{t}(b: mut {t}[], v: Int) {{ for i in 0..len(b) {{ b[i] = v; }} }}
fn sum{t}(b: {t}[]) -> Int {{ var t = 0; for i in 0..len(b) {{ t = wrap_add(t, b[i]); }} return t; }}
"""
            for i, v in enumerate(fit):
                calls += [(f"get{t}", (fit, i), 0, v, []), (f"table{t}", (i,), 0, v, [])]
            for v in values:
                status = 0 if inside(t, v) else 4
                after = [[5, v, 6]] if status == 0 else []
                calls += [(f"put{t}", ([5, 0, 6], 1, v), status, None, after), (f"put{t}", ([5, 0, 6], 3, v), 3, None, []), (f"put{t}", ([5, 0, 6], -1, v), 3, None, []), (f"fill{t}", ([5, 6], v), status, None, [[v, v]] if status == 0 else []),
                          (f"array{t}", (v,), status, v, []), (f"loop{t}", ([5] * 9, v), status, None, [[v] * 9] if status == 0 else [])]
            calls += [(f"get{t}", (fit, len(fit)), 3, None, []), (f"get{t}", (fit, -1), 3, None, []), (f"table{t}", (len(fit),), 3, None, []), (f"table{t}", (MIN,), 3, None, []),
                      (f"get{t}", (cases.NULL, 0), 3, None, []), (f"sum{t}", (fit * 3,), 0, v8.model.signed(sum(fit) * 3), [])]
        self.table(source, calls, "elements")
        source, calls = "", []
        for a in RANGES:
            fit = [v for v in values if inside(a, v)]
            for b in RANGES:
                source += f"fn from{a}to{b}(d: mut {b}[], s: {a}[], n: Int) {{ for i in 0..n {{ d[i] = s[i]; }} }}\n"
                good = [v for v in fit if inside(b, v)]
                calls.append((f"from{a}to{b}", ([1] * len(good), good, len(good)), 0, None, [good]))
                for wrong in [v for v in fit if not inside(b, v)][:4]:
                    s = good[:10] + [wrong] + good[:3]
                    calls.append((f"from{a}to{b}", ([1] * len(s), s, len(s)), 4, None, [good[:10] + [1] * (len(s) - len(good[:10]))]))
        for t, f in FLOATS.items():
            numbers = [x for x in model.edges(f) if x == x]
            source += f"""fn copy{t}(d: mut {t}[], s: {t}[], n: Int) {{ for i in 0..n {{ d[i] = s[i]; }} }}
fn neg{t}(d: mut {t}[], s: {t}[], n: Int) {{ for i in 0..n {{ d[i] = -s[i]; }} }}
fn get{t}(b: {t}[], i: Int) -> {t} {{ return b[i]; }}
fn put{t}(b: mut {t}[], i: Int, v: {t}) {{ b[i] = v; }}
fn fill{t}(b: mut {t}[], v: {t}) {{ fill(b, v); }}
"""
            calls += [(f"copy{t}", ([0.0] * len(numbers), numbers, len(numbers)), 0, None, [numbers]), (f"neg{t}", ([0.0] * len(numbers), numbers, len(numbers)), 0, None, [[-x for x in numbers]])]
            calls += [call for i, x in enumerate(numbers) for call in ((f"get{t}", (numbers, i), 0, x, []), (f"put{t}", ([1.0, 2.0], 1, x), 0, None, [[1.0, x]]), (f"fill{t}", ([1.0, 2.0], x), 0, None, [[x, x]]))]
            calls += [(f"get{t}", (numbers, len(numbers)), 3, None, []), (f"put{t}", ([1.0], -1, 2.0), 3, None, [])]
            for a in RANGES:  # Int to float and back, with the ranges of the elements
                fit = [v for v in values if inside(a, v)]
                source += f"fn {a}to{t}(d: mut {t}[], s: {a}[], n: Int) {{ for i in 0..n {{ d[i] = {t.lower()}(s[i]); }} }}\n"
                calls.append((f"{a}to{t}", ([0.0] * len(fit), fit, len(fit)), 0, None, [[f.convert(v) for v in fit]]))
        self.table(source, calls, "from one type to another")
        # The bits of a signalling NaN survive a loop, copy and an array.
        source = "fn f(d: mut F32[], s: F32[], n: Int) { for i in 0..n { d[i] = s[i]; } }\nfn g(d: mut F32[], s: F32[]) { var a: F32[2]; copy(a, s); d[0] = a[0]; d[1] = a[1]; }\n" \
                 "fn h(d: mut F64[], s: F64[], n: Int) { for i in 0..n { d[i] = s[i]; } }"
        self.generate(self.program({"nan": source}))
        (self.tmp / "bits.c").write_text('''#include "nan.h"
#include <string.h>
int main(void) {
    const uint32_t s[9] = { 0x7F800001u, 0xFF812345u, 0x7FC00001u, 0xFFFFFFFFu, 0x7FBFFFFFu, 1u, 0x80000000u, 0x7F800000u, 0xFF800001u };
    const uint64_t w[9] = { UINT64_C(0x7FF0000000000001), UINT64_C(0xFFF123456789ABCD), 1u, 2u, 3u, UINT64_C(0xFFFFFFFFFFFFFFFF), 5u, 6u, UINT64_C(0x7FF7FFFFFFFFFFFF) };
    float a[9], b[9]; double c[9], d[9];
    memcpy(a, s, sizeof a);
    memcpy(c, w, sizeof c);
    if (ok_fn_f(b, 9, a, 9, 9) != 0 || memcmp(b, s, sizeof b) != 0) return 1;
    memset(b, 0, sizeof b);
    if (ok_fn_g(b, 2, a, 2) != 0 || memcmp(b, s, 2 * sizeof *b) != 0) return 2;
    return ok_fn_h(d, 9, c, 9, 9) != 0 || memcmp(d, w, sizeof d) != 0 ? 3 : 0;
}
''')
        for mode in self.modes:
            build(*C_FLAGS, *mode, "-I", self.tmp, "-o", self.tmp / "bits", self.tmp / "bits.c", self.compile_module("nan", mode, *floats.WARNINGS))
            r = run(self.tmp / "bits")
            check(r.returncode == 0 and not r.stderr, f"the bits of NaNs {mode}: {r.returncode} {r.stderr[:1000]}")

    # ---------------------------------------------------------------- Int to float in loops

    # The operand of f32 and f64, the same in Python, and the 'let' that it uses.
    CONVERSIONS = [
        ("i", lambda i, k, m: i), ("k", lambda i, k, m: k), ("k + i", lambda i, k, m: fit(k + i)), ("i + k", lambda i, k, m: fit(i + k)), ("k - i", lambda i, k, m: fit(k - i)), ("i - k", lambda i, k, m: fit(i - k)),
        ("-(k + i)", lambda i, k, m: fit(-fit(k + i))), ("-i", lambda i, k, m: fit(-i)), ("i * k", lambda i, k, m: fit(i * k)), ("k * 3 + i", lambda i, k, m: fit(fit(k * 3) + i)), ("(i + 1) * (k - i)", lambda i, k, m: fit(fit(i + 1) * fit(k - i))),
        # Condition K2-2: the value fits in 32 bits, and what it is made of does not. First what does not change in the loop is too large, and then what does.
        ("(k + m) - m + i", lambda i, k, m: fit(fit(fit(k + m) - m) + i)), ("(i + m) - m + k", lambda i, k, m: fit(fit(fit(i + m) - m) + k)), ("i - m + (m + k)", lambda i, k, m: fit(fit(i - m) + fit(m + k))),
        ("(i * m) - (i * m) + k", lambda i, k, m: fit(fit(fit(i * m) - fit(i * m)) + k)), ("(m + i) - (m - k)", lambda i, k, m: fit(fit(m + i) - fit(m - k))),
        # Then operators for which it is not enough that both operands and the result fit: -2^31 % -1, and 0 << 32.
        # A sum in 64 bits of what is computed in 32: here k + i need not fit, although k and i do.
        ("(k + i) - 3000000000", lambda i, k, m: fit(fit(k + i) - 3000000000)), ("4000000000 - (k + i)", lambda i, k, m: fit(4000000000 - fit(k + i))), ("(k - i) + (m + i) * 3", lambda i, k, m: fit(fit(k - i) + fit(fit(m + i) * 3))),
        ("(k + i) % m", lambda i, k, m: arith("%", fit(k + i), m)), ("k % (i - 3)", lambda i, k, m: arith("%", k, i - 3)), ("(k + i) / m", lambda i, k, m: arith("/", fit(k + i), m)), ("k / (i - 3)", lambda i, k, m: arith("/", k, i - 3)),
        ("(k & 0) << (i + 30)", lambda i, k, m: 0), ("(k + i) & 0xFF", lambda i, k, m: fit(k + i) & 255), ("(k + i) >> 1", lambda i, k, m: fit(k + i) >> 1), ("wrap_add(k, i)", lambda i, k, m: v8.model.signed(k + i)), ("~(k + i)", lambda i, k, m: -fit(k + i) - 1),
        # through other forms and names
        ("min(k + i, m)", lambda i, k, m: min(fit(k + i), m)), ("max(k + i, m)", lambda i, k, m: max(fit(k + i), m)), ("clamp(k + i, -9, 9)", lambda i, k, m: max(-9, min(fit(k + i), 9))), ("abs(k + i)", lambda i, k, m: fit(abs(fit(k + i)))),
        ("if i % 2 == 0 then k + i else m - i", lambda i, k, m: fit(k + i) if i % 2 == 0 else fit(m - i)), ("p", lambda i, k, m: fit(k + i), "k + i"), ("p - k", lambda i, k, m: fit(fit(k + i) - k), "k + i"), ("q + i", lambda i, k, m: fit(fit(k - m) + i)),
        ("p", lambda i, k, m: fit(fit(k + i) - 1) if i % 2 else k, "if i & 1 == 1 then k + i - 1 else k"), ("len(d) + k - i", lambda i, k, m: fit(fit(12 + k) - i)), ("t[(i + 100) % 5] + k", lambda i, k, m: fit((i + 100) % 5 * 1000 + k)),
    ]

    def conversions(self):
        """f32 and f64 of an Int in a loop, L11, with every copy of the loop. A table in a file has what the model gives."""
        ks = [0, 1, -5, 2**24 + 1, *(e + d for e in (-2**31, 2**31) for d in (-13, -12, -11, -10, -2, -1, 0, 1, 2)), 2**32 - 5, -2**32, 2**40 + 1, MAX, MAX - 11, MAX - 12, MIN, MIN + 1, MIN + 12]
        ms = [1, -1, 3, 0, 2**31 - 1, -2**31, 2**31, 2**33 + 1, -2**45, 2**62, MAX, MIN]
        source, rows, traps = "", [], 0
        for n, (text, rule, *names) in enumerate(self.CONVERSIONS):
            uses_m = bool(re.search(r"\b[mq]\b", text))
            for t, f, code in ("f32", model.fast32, "f"), ("f64", model.fast64, "d"):
                source += f"""fn {t}_{n}(d: mut {t.upper()}[], from: Int, k: Int, m: Int) {{
    let q = {"k - m" if "q" in text else "0"};
    var t: I32[5]; for j in 0..5 {{ t[j] = j * 1000; }}
    for i in from..from + 12 {{ let p = {names[0] if names else "i"}; d[i - from] = {t}({text}); }}
}}
"""
                for start in 0, -4:
                    for k in ks:
                        for m in ms if uses_m else [0]:
                            out, status = [7.0] * 12, 0
                            for i in range(12):
                                try:
                                    out[i] = f.convert(rule(start + i, k, m))
                                except fuzz.Trap as trap:
                                    status = trap.args[0]
                                    break
                            rows.append(struct.pack(f"<5q12{code}", 2 * n + (t == "f64"), start, k, m, status, *out).ljust(5 * 8 + 12 * 8, b"\0"))
                            traps += status != 0
        (self.tmp / "rows.bin").write_bytes(b"".join(rows))
        text = self.generate(self.program({"rows": source})).read_text()
        cases = " ".join(f"case {2 * n}: status = ok_fn_f32_{n}(f, 12, r.start, r.k, r.m); break; case {2 * n + 1}: status = ok_fn_f64_{n}(d, 12, r.start, r.k, r.m); break;\n" for n in range(len(self.CONVERSIONS)))
        (self.tmp / "rows.c").write_text(ROWS.replace("@CASES@", cases))
        narrow = len(re.findall(r"bool ok_w\d+ = true", text))
        check(narrow == 2 * 21, f"{narrow} functions have a narrow copy")
        ran = self.in_all_copies(text, len(rows), "conversions", 500)
        print(f"{self.name()}: {2 * len(self.CONVERSIONS)} functions that convert in a loop, {len(rows)} calls, {traps} with a runtime error; {ran[1]} computed in int32_t, {ran[2]} in int64_t and narrowed")

    def in_all_copies(self, text, rows, name, least):
        """Runs rows.c with rows.bin and this C: as it is, without fast copies, and without narrow ones. How often each kind of copy ran."""
        check(not guarded.raw_arithmetic(text), f"{name}: arithmetic with an int32_t as it is: {guarded.raw_arithmetic(text)[:3]}")
        counted = re.sub(r"^ *if \(ok_f(\d+) && ok_w\1\) \{$", lambda m: m[0] + " rows_ran[0]++;", text, flags=re.M)
        ran = [None, "?", "?"]
        counted = re.sub(r"^ *\} else if \(ok_f\d+\) \{$", lambda m: m[0] + " rows_ran[1]++;", counted, flags=re.M)
        counted = re.sub(r"^ *if \(ok_f\d+\) \{(?=\n *for )", lambda m: m[0] + " rows_ran[2]++;", counted, flags=re.M)
        for about, t in ("", "extern long rows_ran[3];\n" + counted), ("without fast copies", guarded.without_fast(text)), ("without narrow copies", guarded.not_narrow(text)), \
                ("with the counter of the other C compiler", text.replace("#ifdef __clang__\n    (void)n;", "#ifndef __clang__\n    (void)n;")):
            for mode in self.modes:
                (self.tmp / "rows.gen.c").write_text(guarded.counting(t) if any("sanitize" in flag for flag in mode) else t)
                build(*C_FLAGS, *mode, "-I", self.tmp, "-o", self.tmp / "rows.run", self.tmp / "rows.c", self.compile_module("rows", mode))
                r = run(self.tmp / "rows.run", self.tmp / "rows.bin")
                m = re.fullmatch(rf"{rows} rows, (\d+) narrow, (\d+) wide, (\d+) fast\n", r.stdout)
                check(r.returncode == 0 and not r.stderr and m and (about or min(int(m[1]), int(m[2])) > least), f"{name} {about} {mode}: {r.returncode}\n{r.stdout[:3000]}{r.stderr[:3000]}")
                if not about and m:
                    ran = m
        return ran

    # Loops that count in int32_t if both ends fit. Each stops after 5 passes, so "from" and "to" can be anything; span() has these 5.
    COUNTERS = [
        ("for i in from..to { if i - from == 5 { break; } d[i & 15] = f32(i); e[i & 15] = i; }", "for i in span(a, b): d[i & 15] = f32(i); e[i & 15] = i"),
        ("for i in from..to step 1 { if i - from == 5 { break; } d[i & 15] = f32(k + i); e[i & 15] = i; }", "for i in span(a, b): d[i & 15] = f32(fit(k + i)); e[i & 15] = i"),
        ("for i in from..to { if i - from == 5 { break; } if i & 1 == 1 { continue; } d[i & 15] = f32(k - i); e[i & 15] = i; }", "for i in span(a, b):\n  if i % 2 == 0: d[i & 15] = f32(fit(k - i)); e[i & 15] = i"),
        ("for i in from..to { if i - from == 5 { break; } d[i & 15] = f32(i * 3 - k); }", "for i in span(a, b): d[i & 15] = f32(fit(fit(i * 3) - k))"),
        ("for i in from..to { let j = i - from; if j == 5 { break; } d[j & 15] = f32(-i); e[j & 15] = i; }", "for i in span(a, b): d[i - a] = f32(fit(-i)); e[i - a] = i"),
        # The inner loop starts or ends somewhere else each time. Where it does not run, its start can be too large for 32 bits.
        ("for a in 0..3 { let s = from + a * k; for i in s..to { if i - s == 5 { break; } d[i & 15] = f32(i); e[(a + i) & 15] = i; } }",
         "for n in range(3):\n  s = fit(a + fit(n * k))\n  for i in span(s, b): d[i & 15] = f32(i); e[fit(n + i) & 15] = i"),
        ("for a in 0..3 { for i in from..to - a * k { if i - from == 5 { break; } d[i & 15] = f32(i + a); e[i & 15] = i; } }",
         "for n in range(3):\n  for i in span(a, fit(b - fit(n * k))): d[i & 15] = f32(fit(i + n)); e[i & 15] = i"),
        # The same in one fast copy, which has both loops
        ("for a in k..k + 3 { for i in from + a..to { if i - (from + a) == 5 { break; } d[i & 15] = f32(i); e[a & 15] = i; } }",
         "for n in span(k, fit(k + 3)):\n  for i in span(fit(a + n), b): d[i & 15] = f32(i); e[n & 15] = i"),
        ("for i in from..to { if i - from == 5 { break; } if i < 2147483645 { d[i & 15] = f32(i + 1); } else if i < 3000000000 { e[i & 15] = i; } }",
         "for i in span(a, b):\n  if i < 2147483645: d[i & 15] = f32(i + 1)\n  elif i < 3000000000: e[i & 15] = i"),
        ("for i in from..to step 3 { if i - from == 15 { break; } d[i & 15] = f32(k + i); }", "for i in span(a, b, 3): d[i & 15] = f32(fit(k + i))"),
    ]

    def counters(self):
        """The narrow copy counts in int32_t only if start and end fit, and not just the last index."""
        near = [e + d for e in (-2**31, 2**31) for d in (-7, -6, -5, -2, -1, 0, 1, 2)]
        starts = [0, 1, -3, *near, 2**32 - 3, 2**32, MAX - 7, MAX - 5, MAX - 1, MAX, MIN, MIN + 1]
        ends = {0, 3, -1, *near, 2**32, 2**32 + 4, 2**33, MAX - 6, MAX - 1, MAX, MIN, MIN + 1, MIN + 3}
        ks = [0, 1, -1, 7, 2**30, 2**31 - 4, 2**31, -2**31, 2**32, 2**32 + 1, MAX, MIN]
        names = {"fit": fit, "f32": model.fast32.convert, "span": lambda a, b, step=1: [i for i in range(a, a + 5 * step, step) if i < b]}
        source, rows, traps, beyond = "", [], 0, 0
        for n, (text, rule) in enumerate(self.COUNTERS):
            source += f"fn f{n}(d: mut F32[], e: mut I64[], from: Int, to: Int, k: Int) {{ {text} }}\n"
            rule = compile(rule, text, "exec")
            for a in starts:
                for b in sorted(ends | {v for v in (a - 1, a, a + 1, a + 5, a + 6) if inside("I64", v)}):
                    for k in ks if re.search(r"\bk\b", text) else [0]:
                        d, e, status = [7.0] * 16, [7] * 16, 0
                        try:
                            exec(rule, dict(names, a=a, b=b, k=k, d=d, e=e))
                        except fuzz.Trap as trap:
                            status = trap.args[0]
                        rows.append(struct.pack("<5q16f16q", n, a, b, k, status, *d, *e))
                        traps += status != 0
                        beyond += b == 2**31 and 2**31 > a >= -2**31
        (self.tmp / "rows.bin").write_bytes(b"".join(rows))
        text = self.generate(self.program({"rows": source})).read_text()
        loops = len(re.findall(r"int32_t ok_i\d+ = ", text))
        check(loops == 9, f"{loops} loops count in int32_t")
        (self.tmp / "rows.c").write_text(COUNTED.replace("@CASES@", " ".join(f"case {n}: status = ok_fn_f{n}(d, 16, e, 16, r.from, r.to, r.k); break;\n" for n in range(len(self.COUNTERS)))))
        ran = self.in_all_copies(text, len(rows), "counters", 1000)
        print(f"{self.name()}: {len(self.COUNTERS)} loops from and to the ends of 32 and 64 bits, {len(rows)} calls, {traps} with a runtime error, {beyond} with an end of 2^31; {ran[1]} narrow, {ran[2]} wide")

    # ---------------------------------------------------------------- neighbours

    # b and c are U8, x F32, w I64, all of length 24 or less; n and k are Int. How many pointers are in the C, and the same in Python.
    NEIGHBOURS = [
        ("for i in 0..n { let at = i * k; let u = b[at] | (b[at + 1] << 8); x[i] = f32((u ^ 0x8000) - 0x8000); }", 2, lambda b, c, x, w, n, k: [x.put(i, sign(b.get(i * k) | b.get(i * k + 1) << 8, 16)) for i in range(n)]),
        ("for i in 0..n { let at = i * 3; x[i] = f32(((b[at] | (b[at + 1] << 8) | (b[at + 2] << 16)) ^ 0x800000) - 0x800000); }", 3, lambda b, c, x, w, n, k: [x.put(i, sign(b.get(i * 3) | b.get(i * 3 + 1) << 8 | b.get(i * 3 + 2) << 16, 24)) for i in range(n)]),
        ("for i in 0..n { let at = i * 4; let u = b[at] | (b[at + 1] << 8) | (b[at + 2] << 16) | (b[at + 3] << 24); w[i] = u; x[i] = f32((u ^ 0x80000000) - 0x80000000); }", 4,
         lambda b, c, x, w, n, k: [(w.put(i, v := sum(b.get(i * 4 + j) << 8 * j for j in range(4))), x.put(i, sign(v, 32))) for i in range(n)]),
        ("for i in 0..n { let at = i * k; let v = c[i]; b[at] = v & 15; b[at + 1] = v >> 4; }", 2, lambda b, c, x, w, n, k: [(v := c.get(i), b.put(i * k, v & 15), b.put(i * k + 1, v >> 4)) for i in range(n)]),
        # An order that matters: a store that the next load sees, in the same pass or in the next one.
        ("for i in 0..n { b[i + 1] = b[i]; }", 2, lambda b, c, x, w, n, k: [b.put(i + 1, b.get(i)) for i in range(n)]), ("for i in 0..n { b[i] = b[i + 1]; }", 2, lambda b, c, x, w, n, k: [b.put(i, b.get(i + 1)) for i in range(n)]),
        ("for i in 0..n { b[n - i] = b[n - i - 1]; }", 2, lambda b, c, x, w, n, k: [b.put(n - i, b.get(n - i - 1)) for i in range(n)]), ("for i in 0..n { b[i + 2] = c[i] ^ c[i + 1]; b[i] = c[i + 1]; }", 5, lambda b, c, x, w, n, k: [(b.put(i + 2, c.get(i) ^ c.get(i + 1)), b.put(i, c.get(i + 1))) for i in range(n)]),
        # The part of the index that changes is no index itself: before the first element, or after the last.
        ("for i in -3..n { b[i + 3] = c[i + 4] ^ c[i + 3]; }", 2, lambda b, c, x, w, n, k: [b.put(i + 3, c.get(i + 4) ^ c.get(i + 3)) for i in range(-3, n)]), ("for i in 5..n { b[i - 5] = c[i - 4] ^ c[i - 5]; }", 2, lambda b, c, x, w, n, k: [b.put(i - 5, c.get(i - 4) ^ c.get(i - 5)) for i in range(5, n)]),
        ("for i in 0..n { w[i] = c[k + i + 1] + c[k + i]; }", 2, lambda b, c, x, w, n, k: [w.put(i, c.get(fit(k + i + 1)) + c.get(k + i)) for i in range(n)]),
        # Constants on both sides and of both signs; what is not a group
        ("for i in 0..n { w[i] = c[1 + i] * 100 + c[(3 + i) - 1] * 10 + c[i - (-1) - 1]; }", 3, lambda b, c, x, w, n, k: [w.put(i, c.get(i + 1) * 100 + c.get(i + 2) * 10 + c.get(i)) for i in range(n)]),
        ("for i in 0..n { w[i] = c[i] + b[i + 1] + c[k + i] + c[i] + w[3]; }", 0, lambda b, c, x, w, n, k: [w.put(i, 2 * c.get(i) + b.get(i + 1) + c.get(fit(k + i)) + w.get(3)) for i in range(n)]),
        # a number minus something is no such index; other names, numbers and operators; an element before the first one that is only tested when it comes
        ("for i in 0..n { b[7 - i] = b[6 - i]; }", 0, lambda b, c, x, w, n, k: [b.put(7 - i, b.get(6 - i)) for i in range(n)]), ("for i in 2..n { b[i - 2] = b[k] ^ 1; }", 0, lambda b, c, x, w, n, k: [b.put(i - 2, b.get(k) ^ 1) for i in range(2, n)]),
        ("for i in 1..n { b[i * 4 - 4] = b[i * 2] ^ b[i / 4]; }", 0, lambda b, c, x, w, n, k: [b.put(i * 4 - 4, b.get(i * 2) ^ b.get(i // 4)) for i in range(1, n)]), ("for i in 0..n { b[i + 3] = 5; if i > 0 { b[i - 1] = 1; } b[i] = b[i + 1]; }", 3,
         lambda b, c, x, w, n, k: [(b.put(i + 3, 5), b.put(i - 1, 1) if i > 0 else 0, b.put(i, b.get(i + 1))) for i in range(n)]),
        # In branches, in a nest, and next to an index that is only tested when it comes
        ("for i in 0..n { if i % 3 == k { b[i + 1] = 1; } else if i % 3 == 1 { b[i + 2] = b[i + 1]; } }", 3, lambda b, c, x, w, n, k: [b.put(i + 1, 1) if i % 3 == k else b.put(i + 2, b.get(i + 1)) if i % 3 == 1 else 0 for i in range(n)]),
        ("for i in 0..n { for j in min(i, 2)..4 { b[i * 4 + j + 1] = c[i * 4 + j]; b[i * 4 + j] = j; } }", 2, lambda b, c, x, w, n, k: [(b.put(i * 4 + j + 1, c.get(i * 4 + j)), b.put(i * 4 + j, j)) for i in range(n) for j in range(min(i, 2), 4)]),
        ("for i in 0..n { b[i] = c[c[i]] & 7; b[i + 1] = 9; w[c[i] & 1] = i; }", 2, lambda b, c, x, w, n, k: [(b.put(i, c.get(c.get(i)) & 7), b.put(i + 1, 9), w.put(c.get(i) & 1, i)) for i in range(n)]),
        # Arrays and tables, whose indexes need no test, and other elements
        ("for i in 0..n { let j = c[i] & 7; w[i] = SQUARES[j + 1] - SQUARES[j]; }", 2, lambda b, c, x, w, n, k: [w.put(i, 2 * (c.get(i) & 7) + 1) for i in range(n)]),
        ("var a: U16[9]; for i in 0..n { let j = c[i] & 7; a[j + 1] = i; a[j] = c[i]; w[i] = a[3]; }", 2, lambda b, c, x, w, n, k: (a := [0] * 9, [(a.__setitem__((c.get(i) & 7) + 1, i), a.__setitem__(c.get(i) & 7, c.get(i)), w.put(i, a[3])) for i in range(n)])),
        ("for i in 0..n { w[2 * i + 1] = w[2 * i]; w[2 * i] = i; x[2 * i] = x[2 * i + 1] + 1.0; }", 5, lambda b, c, x, w, n, k: [(w.put(2 * i + 1, w.get(2 * i)), w.put(2 * i, i), x.put(2 * i, x.get(2 * i + 1) + 1)) for i in range(n)]),
    ]

    def neighbours(self):
        """Elements that are next to each other: values, order, overlap, traps, and where the pointers point to. Its C is that of guarded()."""
        head = f"const SQUARES: I32[10] = [{', '.join(str(i * i) for i in range(10))}];\n"
        source = head + "".join(f"fn f{i}(b: mut U8[], c: U8[], x: mut F32[], w: mut I64[], n: Int, k: Int) {{ {text} }}\n" for i, (text, _, _) in enumerate(self.NEIGHBOURS))
        text = self.generate(self.program({"rows": source})).read_text()
        found = [guarded.guarded(part)[1] for part in re.split(r"^(?=int ok_fn_f\d+\(.*\{$)", text, flags=re.M)[1:]]
        wanted = [n for _, n, _ in self.NEIGHBOURS]
        check(found == wanted, "elements behind a pointer to the first of a group: " + "; ".join(f"{self.NEIGHBOURS[i][0]}: {f}, want {w}" for i, (f, w) in enumerate(zip(found, wanted)) if f != w))
        rows, traps, memory = [], 0, bytes(range(7, 31)) + bytes((i * 37 + 200) % 256 for i in range(24))
        for f, (_, _, rule) in enumerate(self.NEIGHBOURS):
            for n in 0, 1, 2, 5, 6, 8, 11, 12, 23, 24, 25, MAX, -4:
                for k in 0, 1, 2, 4, -1, 2**40, MAX:
                    for start, length in (24, 24), (0, 24), (1, 23), (2, 9), (24, 0), (23, 3):  # of c, in the memory after b or in that of b
                        data = bytearray(memory)
                        b, c = View(data, 0, 24, "U8"), View(data, start, length, "U8")
                        x, w = View(bytearray(struct.pack("<24f", *range(24))), 0, 24, "F32"), View(bytearray(struct.pack("<24q", *range(24))), 0, 24, "I64")
                        try:
                            rule(b, c, x, w, n, k)
                            status = 0
                        except fuzz.Trap as trap:
                            status = trap.args[0]
                        rows.append(struct.pack("<6q", f, start, length, n, k, status) + data + x.memory + w.memory)
                        traps += status != 0
        (self.tmp / "rows.bin").write_bytes(b"".join(rows))
        cases = "".join(f"case {i}: status = ok_fn_f{i}(m, 24, r.length ? m + r.start : NULL, r.length, x, 24, w, 24, r.n, r.k); break;\n" for i in range(len(self.NEIGHBOURS)))
        (self.tmp / "rows.c").write_text(NEAR.replace("@CASES@", cases).replace("@MEMORY@", ", ".join(map(str, memory))))
        self.in_all_copies(guarded.guarded(text)[0], len(rows), "neighbours", -1)
        print(f"{self.name()}: {len(self.NEIGHBOURS)} loops with elements next to each other, {len(rows)} calls, {traps} with a runtime error")

    # ---------------------------------------------------------------- tests in a loop

    # A loop without a fast copy, since v changes, around some that have one. d has 24 elements, x 16. The same in Python, and how many names have limits.
    INNER = [
        ("var v = a; for p in 0..3 { for i in b..c { d[v + i] = p; } v = wrap_add(v, k); }", 1, "v = a\nfor p in range(3):\n  for i in loop(b, c): put(fit(v + i), p)\n  v = wrap(v + k)"),
        ("var v = a; for p in 0..3 { for i in 0..c { d[v - b + i] = p; } v = wrap_add(v, k); }", 1, "v = a\nfor p in range(3):\n  for i in loop(0, c): put(fit(fit(v - b) + i), p)\n  v = wrap(v + k)"),
        ("var v = a; for p in 0..3 { for i in 0..c { for j in i..c { d[(i * b + v) + j] = p; } } v = wrap_add(v, k); }", 1, "v = a\nfor p in range(3):\n  for i in loop(0, c):\n    for j in loop(i, c): put(fit(fit(fit(i * b) + v) + j), p)\n  v = wrap(v + k)"),
        ("var v = a; var w = b; for p in 0..3 { for i in 0..c { d[i + v] = d[w + i]; } v = wrap_add(v, k); w = wrap_add(w, 1); }", 2,
         "v, w = a, b\nfor p in range(3):\n  for i in loop(0, c): at = fit(i + v); put(at, get(fit(w + i)))\n  v = wrap(v + k)\n  w = wrap(w + 1)"),
        ("var v = a; for p in 0..3 { for i in b..c { d[(v + k) + i] = p; } v = wrap_add(v, 1); }", 1, "v = a\nfor p in range(3):\n  for i in loop(b, c): put(fit(fit(v + k) + i), p)\n  v = wrap(v + 1)"),
        ("var v = a; for p in 0..3 { for i in 0..c { for j in 0..b { d[(v + i) + j] = p; } } v = wrap_add(v, k); }", 1, "v = a\nfor p in range(3):\n  for i in loop(0, min(c, 30) if b <= 0 else c):\n    for j in loop(0, b): put(fit(fit(v + i) + j), p)\n  v = wrap(v + k)"),
        ("var v = a; for p in 0..3 { let w = v; for i in 0..2 { for j in w..c { d[j + (i + 1) - 1] = p; } } for i in 0..k { for j in w..c { d[j] = 1; } for j in b..w { d[j] = 2; } } v = wrap_add(v, 1); }", 1,
         "v = a\nfor p in range(3):\n  for i in range(2):\n    for j in loop(v, c): put(fit(fit(j + i + 1) - 1), p)\n  for i in loop(0, k):\n    for j in loop(v, c): put(j, 1)\n    for j in loop(b, v): put(j, 2)\n  v = wrap(v + 1)"),
        # a sum that overflows on the way to an index that would be valid
        ("var v = a; for p in 0..3 { for i in b..c { let t = v + i; let u = v + k; d[t] = p; d[(u - k) + i] = 1; } v = wrap_add(v, 1); }", 1,
         "v = a\nfor p in range(3):\n  for i in loop(b, c): t = fit(v + i); u = fit(v + k); put(t, p); put(fit(fit(u - k) + i), 1)\n  v = wrap(v + 1)"),
        ("var v = a; for p in 0..3 { for i in 0..c { d[v * b + i] = p; d[max(v, 0) + i] = 1; } v = wrap_add(v, k); }", 0, "v = a\nfor p in range(3):\n  for i in loop(0, c): put(fit(fit(v * b) + i), p); put(fit(max(v, 0) + i), 1)\n  v = wrap(v + k)"),
        # what is not one name plus a range: 0 - v, 2 * v, v + w
        ("var v = a; for p in 0..3 { let w = min(v, b); for i in 0..c { d[(b - v) + i] = p; d[v + w + i] = i & 3; } v = wrap_add(v, k); }", 0,
         "v = a\nfor p in range(3):\n  w = min(v, b)\n  for i in loop(0, c): put(fit(fit(b - v) + i), p); put(fit(fit(v + w) + i), i & 3)\n  v = wrap(v + k)"),
        # an end that changes, and one that is not a name
        ("var v = a; for p in 0..3 { let e = v; for i in b..e { d[i - k] = p; d[i - b] = 1; } v = wrap_add(v, 1); }", 0, "v = a\nfor p in range(3):\n  for i in loop(b, v): put(fit(i - k), p); put(fit(i - b), 1)\n  v = wrap(v + 1)"),
        ("var v = a; for p in 0..3 { for i in min(b, 5)..c { d[v + (i + k) - k] = p; } v = wrap_add(v, 1); }", 0, "v = a\nfor p in range(3):\n  for i in loop(min(b, 5), c): put(fit(fit(v + fit(i + k)) - k), p)\n  v = wrap(v + 1)"),
        # conversions; the index of the loop around; a while loop around, and a name from inside that does not change; a record
        ("var v = a; for p in 0..3 { for i in 0..c { x[i] = f32(v + i); } v = wrap_add(v, k); }", 1, "v = a\nfor p in range(3):\n  for i in loop(0, c):\n    t = fit(v + i); putx(i, t)\n  v = wrap(v + k)"),
        ("for q in 0..3 { let u = q * k; for i in b..c { d[i + (q + 3)] = q; d[u + a + i] = 7; } }", 2, "for q in range(3):\n  u = fit(q * k)\n  for i in loop(b, c): put(fit(i + (q + 3)), q); put(fit(fit(u + a) + i), 7)"),
        ("let r = Pair { a: a, b: b }; for p in 0..3 { let s = Pair { a: wrap_mul(p, k), b: 1 }; for i in r.b..c { d[s.a + r.a + i] = p; } }", 1, "for p in range(3):\n  s = wrap(p * k)\n  for i in loop(b, c): put(fit(fit(s + a) + i), p)"),
        ("var v = a; var p = 0; for z in 0..9 { for i in 0..len(d) { d[v + i - b] = p; } for i in 0..c { d[i + v] = 5; } if p == 2 { break; } p = p + 1; v = wrap_add(v, k); }", 2,
         "v, p = a, 0\nwhile True:\n  for i in range(24): put(fit(fit(v + i) - b), p)\n  for i in loop(0, c): put(fit(i + v), 5)\n  if p == 2: break\n  p += 1; v = wrap(v + k)"),
    ]

    def inner_loops(self):
        """Tests that go before the loop around: what they allow is what the tests in the loop would, for all numbers."""
        head = "record Pair { a: Int, b: Int }\n"
        source = head + "".join(f"fn f{i}(d: mut U8[], x: mut F32[], a: Int, b: Int, c: Int, k: Int) {{ {text} }}\n" for i, (text, _, _) in enumerate(self.INNER))
        text = self.generate(self.program({"rows": source})).read_text()
        found = [len(re.findall(r"int64_t ok_a\d+ = INT64_MIN", part)) for part in re.split(r"^(?=int ok_fn_f\d+\(.*\{$)", text, flags=re.M)[1:]]
        check(found == [n for _, n, _ in self.INNER], f"names with limits: {found}")
        numbers = [0, 1, 3, -1, -5, 8, 20, 23, 24, 25, 2**62, -2**62, MAX, MAX - 1, MAX - 23, MAX - 24, MIN, MIN + 1, MIN + 23, MIN + 24]
        rows, traps = [], 0
        for n, (about, _, rule) in enumerate(self.INNER):
            rule = compile(rule, about, "exec")
            for a in numbers:
                for b in numbers:
                    for c in 0, 1, 4, 24, 25, -1, MAX, MIN, MIN + 5:
                        for k in 0, 1, -3, 2**62, MAX, MIN:
                            if (c == MAX and b <= 0 and "for j in 0..b" in about) or (k > 1 and "0..k" in about):
                                continue  # it does nothing, too often
                            d, x, status = bytearray(range(24)), [7.0] * 16, 0
                            view = View(d, 0, 24, "U8")

                            def putx(i, v):
                                if not 0 <= i < 16:
                                    raise fuzz.Trap(3)
                                x[i] = model.fast32.convert(v)
                            try:
                                exec(rule, dict(a=a, b=b, c=c, k=k, put=view.put, get=view.get, putx=putx, fit=fit, wrap=v8.model.signed, loop=range))
                            except fuzz.Trap as trap:
                                status = trap.args[0]
                            rows.append(struct.pack("<6q", n, a, b, c, k, status) + d + struct.pack("<16f", *x))
                            traps += status != 0
        (self.tmp / "rows.bin").write_bytes(b"".join(rows))
        cases = "".join(f"case {i}: status = ok_fn_f{i}(d, 24, x, 16, r.a, r.b, r.c, r.k); break;\n" for i in range(len(self.INNER)))
        (self.tmp / "rows.c").write_text(INNER.replace("@CASES@", cases))
        ran = self.in_all_copies(text, len(rows), "inner loops", -1)
        check(int(ran[3]) > 5000, f"only {ran[3]} loops without a test")
        print(f"{self.name()}: {len(self.INNER)} loops in a loop, {len(rows)} calls, {traps} with a runtime error; {ran[3]} loops without a test, {ran[1]} narrow, {ran[2]} wide")
        # The two helpers against exact numbers
        functions = "".join(re.search(rf"^static int64_t ok_{name}\(.*?^\}}\n", text, re.M | re.S)[0] for name in ("least", "end"))
        (self.tmp / "limits.c").write_text("#include <stdint.h>\n#include <stdio.h>\n#include <stdbool.h>\n__extension__ typedef __int128 Wide;\n" + functions + f"static const int64_t e[] = {{ {', '.join(map(v8.c_int, sorted({*v8.EDGES, *numbers})))} }};\nenum {{ N = sizeof e / sizeof *e }};\n" + """int main(void) {
    int bad = 0;
    for (int l = 0; l < N; l++) for (int f = 0; f < N; f++) for (int a = 0; a < N; a++) for (int i = 0; i < N; i++) {
        const int64_t v = e[i];
        if (v < INT64_MAX && (v >= ok_least(e[l], e[f], e[a])) != (v >= e[a] && (Wide)v + e[l] >= e[f])) bad++;
        if ((v < ok_end(e[l], e[f], e[a])) != (v < e[a] && (Wide)v + e[l] < e[f])) bad++;
    }
    if (bad) printf("%d wrong limits\\n", bad);
    return bad != 0;
}
""")
        for mode in self.modes:
            build(*C_FLAGS, *mode, "-o", self.tmp / "limits", self.tmp / "limits.c")
            r = run(self.tmp / "limits")
            check(r.returncode == 0 and not r.stderr, f"ok_least and ok_end {mode}: {r.stdout}{r.stderr[:1000]}")

    # ---------------------------------------------------------------- closer ranges

    def closer_ranges(self):
        """What the fast copies assume about & | ^ << >>: every pair of ranges, at all ends. A result that is out of its range would lose bits here."""
        def between(lo, hi):
            return lambda v: max(lo, min(v, hi))
        def bits(op, f, g=None):
            return lambda a, b: v8.RULES["bits"](op, f(a), g(b))
        values = {"X": lambda v: v, "(X & 255)": lambda v: v & 255, "clamp(X, 0, 3)": between(0, 3), "clamp(X, -300, 300)": between(-300, 300), "clamp(X, -9, -2)": between(-9, -2), "clamp(X, 5, 0x7FFFFFFF)": between(5, 2**31 - 1),
                  "clamp(X, 0, 0xFFFFFFFF)": between(0, 2**32 - 1), "clamp(X, -2147483648, 2147483647)": between(-2**31, 2**31 - 1), "max(X, 0)": lambda v: max(v, 0), "((X & 255) << 24)": lambda v: (v & 255) << 24,
                  "((X & 0xFFFF) << 15)": lambda v: (v & 0xFFFF) << 15, "(clamp(X, -300, 300) << 8)": lambda v: max(-300, min(v, 300)) << 8, "(clamp(X, -2147483648, 2147483647) >> 7)": lambda v: max(-2**31, min(v, 2**31 - 1)) >> 7}
        counts = {"X": lambda v: v, "8": lambda v: 8, "24": lambda v: 24, "31": lambda v: 31, "32": lambda v: 32, "clamp(X, 0, 3)": between(0, 3), "clamp(X, 3, 24)": between(3, 24), "clamp(X, 0, 31)": between(0, 31), "clamp(X, 1, 32)": between(1, 32),
                  "clamp(X, 0, 63)": between(0, 63), "clamp(X, -1, 7)": between(-1, 7), "clamp(X, 60, 64)": between(60, 64)}
        functions = [(f"{left.replace('X', 'a')} {op} {right.replace('X', 'b')}", bits(op, f, g)) for left, f in values.items() for op in ("&", "|", "^", "<<", ">>") for right, g in (counts if op in ("<<", ">>") else values).items()
                     if op in ("<<", ">>") or list(values).index(left) <= list(values).index(right) or left == "((X & 255) << 24)"]
        functions += [  # A lower end above 0 decides about a division.
            ("1000 / (clamp(a, 16, 300) >> clamp(b, 0, 7))", lambda a, b: arith("/", 1000, max(16, min(a, 300)) >> max(0, min(b, 7)))), ("1000 / (clamp(a, 0, 3) << clamp(b, 1, 3))", lambda a, b: arith("/", 1000, max(0, min(a, 3)) << max(1, min(b, 3)))),
            ("1000 % (clamp(a, 1, 9) & clamp(b, 1, 9))", lambda a, b: arith("%", 1000, max(1, min(a, 9)) & max(1, min(b, 9)))), ("1000 / (clamp(a, 1, 9) ^ clamp(b, 1, 9))", lambda a, b: arith("/", 1000, max(1, min(a, 9)) ^ max(1, min(b, 9))))]
        small = between(-2**31, 2**31 - 1)
        for shift, count in ("1", lambda v: 1), ("8", lambda v: 8), ("24", lambda v: 24), ("31", lambda v: 31), ("clamp(b, 1, 9)", between(1, 9)), ("clamp(b, 1, 32)", between(1, 32)), ("clamp(b, 0, 8)", between(0, 8)):
            for mask in 0, 1, 255, 511, 2**23 - 1, 2**24 - 1, 2**25 - 1, 2**31 - 1, 2**32 - 1, 2**33 - 1:  # with a bit of the sign, or without
                functions.append((f"(clamp(a, -2147483648, 2147483647) >> {shift}) & {mask}", lambda a, b, count=count, mask=mask: small(a) >> count(b) & mask))
        rows = [[v8.result(rule, a, b) for a in v8.EDGES for b in v8.EDGES] for _, rule in functions]
        # The result is stored, converted, and part of a sum: these are what the range decides about.
        form = "fn g{i}(d: mut I64[], x: mut F64[], n: Int, a: Int, b: Int) {{ for i in 0..n {{ let r = {text}; d[i] = r; x[i] = f64(r); d[i + 1] = if r < 9223372036854775807 then r + 1 else r; }} }}\n" \
               "fn op{i}(a: Int, b: Int) -> Int {{ var d: I64[2]; var x: F64[1]; g{i}(d, x, 1, a, b); return if x[0] == f64(d[0]) and (d[1] - 1 == d[0] or d[0] == 9223372036854775807) then d[0] else 12345; }}\n"
        fit32 = 0
        for i in range(0, len(functions), 120):
            text = self.operator_file(functions[i:i + 120], rows[i:i + 120], form)
            fit32 += len(re.findall(r"const int32_t ok_v_r = ", text))
        check(fit32 == 305, f"{fit32} results are known to fit in int32_t")
        print(f"{self.name()}: {len(functions)} loops with a bit operator, {fit32} known to fit in int32_t, {len(functions) * len(v8.EDGES) ** 2} calls")

    def name(self):
        return next(n for n in BUILDS if self.ok == self.tmp / n)

    def range_ends(self):
        """No range is too small, not even by one: a result plus a number that takes its true end just out of 32 bits must not be computed in them."""
        operands = [(-9, -2), (-9, 5), (0, 3), (3, 9), (1, 1), (-3, 0), (16, 40)]
        counts = [(0, 3), (2, 3), (0, 0), (1, 4)]
        rules = {"&": lambda a, b: a & b, "|": lambda a, b: a | b, "^": lambda a, b: a ^ b, "<<": lambda a, b: a << b, ">>": lambda a, b: a >> b, "if": lambda a, b: a if a & 1 else b, "min": min, "max": max}
        source, rows, n = "", [], 0
        for op, rule in rules.items():
            for a in operands:
                for b in counts if op in ("<<", ">>") else operands:
                    x, y = (f"clamp({name}, {lo}, {hi})" for name, (lo, hi) in (("a", a), ("b", b)))
                    text = f"{op}({x}, {y})" if op in ("min", "max") else f"if a & 1 == 1 then {x} else {y}" if op == "if" else f"{x} {op} {y}"
                    text = text.replace("a & 1 == 1", "(a & 1) == 1")
                    values = {(i, j): rule(i, j) for i in range(a[0], a[1] + 1) for j in range(b[0], b[1] + 1)}
                    for more in 2**31 - max(values.values()), -2**31 - 1 - min(values.values()):
                        source += f"fn g{n}(d: mut F64[], n: Int, a: Int, b: Int) {{ for i in 0..n {{ let u = {text}; let r = u + {more}; d[i] = f64(r); }} }}\n".replace("+ -", "- ")
                        rows += [struct.pack("<4q", n, i, j, v + more) for (i, j), v in values.items()]
                        n += 1
        wrong = []
        for part in range(0, n, 200):
            some = [line for line in source.splitlines() if part <= int(re.match(r"fn g(\d+)", line)[1]) < part + 200]
            self.generate(self.program({"ends": "\n".join(some)}))
            (self.tmp / "ends.bin").write_bytes(b"".join(r for r in rows if part <= struct.unpack_from("<q", r)[0] < part + 200))
            cases = "".join(f"case {i}: ok_fn_g{i}(&d, 1, 1, r[1], r[2]); break;\n" for i in range(part, min(n, part + 200)))
            (self.tmp / "ends.c").write_text(f'''#include "ends.h"
#include <stdio.h>
int main(int argc, char **argv) {{
    FILE *in = argc == 2 ? fopen(argv[1], "rb") : NULL;
    int64_t r[4];
    if (!in) return 2;
    while (fread(r, sizeof r, 1, in) == 1) {{
        double d = 0;
        switch (r[0]) {{
        {cases}}}
        if (d != (double)r[3]) printf("%d ", (int)r[0]);
    }}
    return 0;
}}
''')
            for mode in self.modes[:2]:
                build(*C_FLAGS, *mode, "-I", self.tmp, "-o", self.tmp / "ends", self.tmp / "ends.c", self.compile_module("ends", mode))
                r = run(self.tmp / "ends", self.tmp / "ends.bin")
                check(r.returncode == 0 and not r.stderr, f"ends of ranges {mode}: {r.returncode} {r.stderr[:1000]}")
                wrong += r.stdout.split()
        lines = source.splitlines()
        check(not wrong, "a range is too small: " + "; ".join(lines[int(i)] for i in sorted(set(wrong), key=int)[:9]))
        print(f"{self.name()}: {n} sums at the ends of a range, {len(rows)} calls")

    # ---------------------------------------------------------------- C

    def compiled_text(self):
        for source, wanted in cases.TEXTS:
            text = self.emitted(source).split("*/\n", 2)[-1]  # without the signatures
            text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
            found = {n for n in cases.NEW_TEXT if n in text}
            check(found == set(wanted), f"in the C of {source}\n  want: {sorted(wanted)}\n  got:  {sorted(found)}")
        source = "const T: U8[3] = [1, 2, 3];\nconst UNUSED: U8[1] = [9];\nfn g(b: U8[], x: mut F32[]) { }\nfn f(b: Bytes, x: mut F32[], y: F64[], i: Int) -> Int { g(b[i..i + 1], x); return T[i]; }"
        text, header = self.emitted(source), self.emitted(source, "header")
        for line in "int ok_fn_g(const uint8_t *ok_v_b, int64_t ok_n_b, float *ok_v_x, int64_t ok_n_x);", "int ok_fn_f(uint8_t *ok_v_b, int64_t ok_n_b, float *ok_v_x, int64_t ok_n_x, const double *ok_v_y, int64_t ok_n_y, int64_t ok_v_i, int64_t *ok_out);", \
                    "/* fn f(b: Bytes, x: mut F32[], y: F64[], i: Int) -> Int */":
            check(f"\n{line}\n" in text and f"\n{line}\n" in header, f"'{line}' is not in the C and the header\n{header}")
        check("UNUSED" not in text and "static const uint8_t ok_c1_T[3] = {" in text and "ok_c1" not in header, "tables")
        check("#define OK_INDEX 3    /* index or slice out of range, copy of another length, or a text without its 0 */" in text, "the status OK_INDEX")
        check("only native code can pass buffers" in text and "int main(" not in text, "why there is no command-line program")
        # The two spellings of a type give the same C, and Bytes is what it was.
        a, b = (re.sub(r"/\*.*?\*/|OK_H_\w+", "", self.emitted(f"fn f(b: {t}, w: {u}) -> Int {{ b[0] = w[1]; return len(w); }}", c)) for t, u, c in (("Bytes", "Samples", "header"), ("mut U8[]", "mut I16[]", "header")))
        check(a == b, "the interface of Bytes and mut U8[]")
        # C has no NULL + 0, and no sanitizer finds it any more: a slice that can start at 0 adds nothing then. The test of the slice comes before the pointer.
        text = self.emitted("fn g(b: U8[]) { }\nfn f(b: U8[], i: Int, n: Int) { g(b[i..n]); g(b[0..n]); g(b[(i & 3) + 1..n]); }")
        body = text[text.rindex("(void)ok_v_n;"):]
        check(re.findall(r"ok_slice|const uint8_t \*const \w+ = .*;|ok_fn_g\(ok_v_b, ok_v_n\)", body) ==
              ["ok_slice", "const uint8_t *const ok_t1 = ok_v_i > 0 ? ok_v_b + ok_v_i : ok_v_b;", "ok_slice", "ok_fn_g(ok_v_b, ok_v_n)", "ok_slice", "const uint8_t *const ok_t5 = ok_v_b + ok_t4;"], f"pointers of slices\n{body}")
        # Arrays and tables: no test of an index that is certainly valid, also outside loops, and no fast copy for it.
        text = self.emitted("const DIGITS: U8[64] = [" + ", ".join(["65"] * 64) + "];\nfn f(b: Bytes, v: Int) -> Int { var w: U32[16]; for i in 0..16 { w[i] = i; } w[v & 15] = 1; for i in 0..len(b) { b[i] = DIGITS[b[i] & 63]; } return w[(v >> 3) & 15] + DIGITS[63] + len(w) + len(DIGITS); }")
        check("ok_get_u32" not in text and "ok_put_u32" not in text and "static const uint8_t" in text and text.count("bool ok_f") == 1, f"indexes that are certainly valid\n{text}")
        # A function whose errors come from its own array has them in the command-line program.
        for source, runs in ("fn f(i: Int) -> Int { var w: I8[3]; w[i] = i * 100; return w[1]; }", [("1", (0, "100\n", "")), ("3", (3, "", "runtime error: buffer index out of range\n")), ("2", (3, "", "runtime error: value does not fit the buffer element\n"))]), \
                            ("const T: I32[2] = [7, 8];\nfn f(i: Int, t: Text) -> Int { var w: U8[4]; copy(w[0..i], bytes(t)); return T[i] + text_len(w); }", [("1", (0, "9\n", "")), ("0", (3, "", "runtime error: index or slice out of range, copy of another length, or a text without its 0\n"))]):
            (self.tmp / "main.c").write_text(self.emitted(source))
            build(*C_FLAGS, "-O1", "-o", self.tmp / "main", self.tmp / "main.c")
            for a, want in runs:
                r = run(self.tmp / "main", a, *["x"] * ("Text" in source))
                check((r.returncode, r.stdout, r.stderr) == want, f"the command-line program with {a}: {r}")
        # Whole programs without one of the new types keep the message of the wrapper.
        check("only native code can pass Bytes, Samples and File" in self.emitted("fn f(b: Bytes) { }"), "the note about Bytes")
        # The operations of the narrow copy
        text = self.emitted("fn f(d: mut F32[], k: Int, m: Int, n: Int) { for i in 0..n { d[i] = f32((k + m) - m + i) + f32((k + i) % m); } }")
        narrow = text[text.index("&& ok_w"):text.index("} else if")]
        check(len(re.findall(r"const int32_t \w+ = \(int32_t\)\w+ \+ ok_counter\(ok_v_i, ok_i\d+\);", narrow)) == 1 and narrow.count("int32_t ok_t") == 1 and "ok_mod(" in narrow and narrow.count("ok_counter") == 1
              and "(int64_t)ok_v_k + (int64_t)ok_v_m" in narrow, f"what is computed in int32_t\n{narrow}")

        # Bytes that are put together: 32 bits, one pointer, and no test
        text = self.emitted("fn f(b: U8[], x: mut F32[], k: Int, n: Int) { for i in 0..n { let at = i * k; let u = b[at] | (b[at + 1] << 8); x[i] = f32((u ^ 0x8000) - 0x8000); } }")
        fast = text[text.index("        for ("):text.index("} else {")]
        pointer = r"const uint8_t \*const ok_t\d+ = ok_v_b \+ ok_v_at;"
        check(re.findall(r"int64_t const (\w+) = |int64_t (\w+) = ", fast)[:1] and len(re.findall(pointer, fast)) == 2 and len(re.findall(r"= ok_t\d+\[[01]\];", fast)) == 2 and "ok_e" not in fast and "ok_signed" not in fast and fast.count("int64_t") <= 9
              and "(float)(int32_t)" in fast, f"two bytes to F32\n{fast}")
        # In the checked copy, outside loops and in a v0.7 program nothing of that is there.
        check(not re.search(pointer, text[text.index("} else {"):]), f"pointers in the checked copy\n{text}")
        text = self.emitted("fn f(b: U8[], x: Int) -> F32 { let u = b[x] | (b[x + 1] << 8); return f32((u ^ 0x8000) - 0x8000); }")
        check("(int32_t)" not in text[text.rindex("(void)ok_v_x;"):] and "ok_v_b +" not in text, f"closer ranges outside a loop\n{text}")
        text = self.emitted("fn f(b: mut U8[], x: I32[]) { let v = x[0]; b[0] = (v >> 8) & 255; }")
        check("ok_shift_down(ok_v_v, INT64_C(8))" in text, f"a shift under a mask outside a loop\n{text}")
        text = self.emitted("fn f(b: Bytes, n: Int) { for i in 0..n { b[i + 1] = b[i]; } }")
        check("ok_v_b[ok_v_i]" in text and "ok_v_b +" not in text, f"neighbours in a v0.7 program\n{text}")

    def interface(self):
        """buffers.c with buffers.ok: the types in C, the host, and loops against the same loops in C."""
        self.generate(HERE / "buffers.ok")
        rows = {}
        for mode in self.modes + self.fma_modes():
            contract = [] if any(f.startswith("-ffp-contract") for f in mode) else ["-ffp-contract=off"]  # of the C to compare with
            build(*C_FLAGS, *mode, *contract, "-I", self.tmp, "-c", "-o", self.tmp / "buffers.host.o", HERE / "buffers.c")
            build(*mode, "-o", self.tmp / "buffers", self.tmp / "buffers.host.o", self.compile_module("buffers", mode, "-D_GNU_SOURCE", *floats.WARNINGS))
            r = run(self.tmp / "buffers")
            check(r.returncode == 0 and not r.stderr and r.stdout, f"buffers.c {mode}: {r.returncode}\n{r.stdout[:3000]}{r.stderr[:3000]}")
            for name, compared, differ in re.findall(r"^(.*?): (\d+) values, (\d+) differ$", r.stdout, re.M):
                n, d, m = rows.get(name, (0, 0, 0))
                rows[name] = n + int(compared), d + int(differ), m + 1
        for kernel, (compared, differ, modes) in rows.items():
            print(f"{self.name():9} {kernel:44} {compared:9} values in {modes} builds, {differ} differ")
        check(len(rows) >= 8, "loops")
        if shutil.which("c++"):
            (self.tmp / "buffers.cc").write_text('#include "buffers.h"\nint (*const f)(const uint8_t *, int64_t, const char *, bool *) = ok_fn_kb_is_sha1;\n')
            r = run("c++", "-std=c++11", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-c", "-o", self.tmp / "buffers.cc.o", self.tmp / "buffers.cc")
            check(r.returncode == 0, f"the header in C++\n{r.stderr}")

    # Loops whose fast copy the C compiler must vectorize at -O3, and how many copies it has.
    VECTORIZED = {
        "gain": ("d[i] = d[i] + s[i] * g;", 1), "ramp": ("d[i] = d[i] + s[i] * (g + g * f32(k + i));", 2), "ramp from the start": ("d[i] = d[i] + s[i] * (g + g * f32(i));", 1),
        "ramp of a difference": ("d[i] = s[i] * f32((k + n) - k + i);", 2), "32 bits to F32": ("d[i] = f32(w[i]) * g;", 1), "F32 to 32 bits": ("w[i] = round_sat(s[i] * 8388608.0, -8388608, 8388607);", 1),
        "16 bits to F32": ("d[i] = f32(v[2 * i]) * g;", 1),
        "4 bytes to F32": ("let at = i * k; d[i] = f32(((b[at] | (b[at + 1] << 8) | (b[at + 2] << 16) | (b[at + 3] << 24)) ^ 0x80000000) - 0x80000000);", 1),
    }

    def vectorized(self):
        """GCC and Clang say which loops they have vectorized."""
        clang = "clang" in run(*CC, "--version").stdout
        for name, (text, copies) in self.VECTORIZED.items():
            self.generate(self.program({"vec": f"fn f(d: mut F32[], s: F32[], w: mut I32[], v: I16[], b: U8[], g: F32, k: Int, n: Int) {{ for i in 0..n {{ {text} }} }}"}))
            c = (self.tmp / "vec.gen.c").read_text()
            loops = [n for n, line in enumerate(c.splitlines(), 1) if "for (int64_t ok_v_i" in line]
            check(len(loops) == copies + 1, f"{name}: {len(loops)} copies")
            r = run(*CC, *C_FLAGS, "-O3", "-ffp-contract=off", *(["-Rpass=loop-vectorize"] if clang else ["-fopt-info-vec-optimized"]), "-c", "-o", self.tmp / "vec.o", self.tmp / "vec.gen.c")
            found = {int(n) for n in re.findall(r"vec\.gen\.c:(\d+):\d+: (?:remark: vectorized loop|optimized: *loop vectorized)", r.stderr + r.stdout)}
            check(r.returncode == 0 and set(loops[:copies]) <= found, f"{name}: vectorized are the loops at {sorted(found)}, not all of {loops[:copies]}\n{r.stderr[:2000]}")

    def joined(self):
        """What GCC says about loops that it did not see through before: bytes next to each other are one load or one store, and a ramp needs no vectors of int64_t."""
        if "clang" in run(*CC, "--version").stdout or not run(*CC, "-dumpversion").stdout.strip().isdigit() and "GCC" not in run(*CC, "--version").stdout:
            return
        for name, source, dump, wanted, unwanted in [
                ("load of 2 bytes", "fn f(x: mut F32[], b: U8[], k: Int, n: Int) { for i in 0..n { let at = i * k; let u = b[at] | (b[at + 1] << 8); x[i] = f32((u ^ 0x8000) - 0x8000); } }", "bswap", "16 bit load in target endianness", None),
                ("store of 4 bytes", "fn f(x: I32[], b: mut U8[], k: Int, n: Int) { for i in 0..n { let at = i * k; let v = x[i]; b[at] = v & 255; b[at + 1] = (v >> 8) & 255; b[at + 2] = (v >> 16) & 255; b[at + 3] = (v >> 24) & 255; } }",
                 "store-merging", "Merging successful", None),
                ("ramp", "fn f(d: mut F32[], s: F32[], g: F32, k: Int, n: Int) { for i in 0..n { d[i] = d[i] + s[i] * (g + g * f32(k + i)); } }", "optimized", "vector(4) float", "VEC_PACK_TRUNC_EXPR")]:
            text = self.generate(self.program({"join": source})).read_text()
            (self.tmp / "join.gen.c").write_text(re.sub(r"\} else if \(ok_f\d+\) \{", "} else if (false) {", text))  # not the wide copy
            r = run(*CC, *C_FLAGS, "-O3", "-ffp-contract=off", f"-fdump-tree-{dump}-details=/dev/stdout", "-c", "-o", self.tmp / "join.o", self.tmp / "join.gen.c")
            check(r.returncode == 0 and wanted in r.stdout and not (unwanted and unwanted in r.stdout), f"{name}: '{wanted}' {'and no ' + unwanted if unwanted else ''} is not what GCC says\n{r.stderr[:1000]}")

    # Loops, and whether the test before one lets the fast copy run, for buffers with 64 elements, n = 64 and this k.
    FAST = [
        ("for i in 0..n { d[i] = s[i]; }", 0, True), ("for i in 0..n + k { d[i] = s[i]; }", 1, False), ("for i in 0..n { d[abs(i - k)] = max(s[max(i - 1, 0)], 3); }", 5, True), ("for i in 0..n { d[abs(i - k)] = 1; }", 64, False),
        ("for i in 0..n { x[i] = f32(k + i); }", 7, True), ("for i in 0..n { x[i] = f32(k + i); }", 2**31 - 64, True), ("for i in 0..n { x[i] = f32(k + i); }", 2**31 - 63, False), ("for i in 0..n { x[i] = f32(i - k); }", 2**31, True),
        ("for i in 0..n { x[i] = f32(i - k); }", 2**31 + 1, False), ("for i in 0..n { x[i] = f32((k + 9) - k + i); }", 2**60, True), ("for i in 0..n { x[i] = f32((i + k) - k); }", 2**60, True),
        # what does not change in the loop is no question, and what is not known is none either
        ("for i in 0..n { x[i] = f32(k); }", 2**60, True), ("for i in 0..n { x[i] = f32(k * 2 - n); }", 2**60, True), ("for i in 0..n { x[i] = f32(q[i]); }", 0, True), ("for i in 0..n { x[i] = f32(q[i] + k); }", 5, True),
        # an index that is only tested when it comes does not stop the others
        ("for i in 0..n { d[i] = 1; d[q[i] + k] = 2; }", 5, True), ("for i in 0..n { d[i] = 1; d[u[i]] = 2; }", 0, True), ("var w: I32[9]; for i in 0..n { d[i] = 1; w[b[i]] = 2; }", 0, True), ("var w: I32[256]; for i in 0..n { d[i] = 1; w[b[i]] = 2; }", 0, True),
        ("var h: F32[64]; for i in 0..64 { h[i] = f32(k + i); }", 7, True), ("var h: F32[64]; for i in 0..64 { h[i] = f32(k + i); }", 2**40, False), ("var h: I32[64]; for i in 0..n { h[i] = s[i]; } copy(d, h);", 0, True),
        ("for i in 0..n { for j in 0..n { d[(i + j) / 2] = s[j]; } }", 0, True), ("for i in 0..n { let a = i / 2; let c = k + a; x[a] = f32(c); }", 2**31 - 32, True), ("for i in 0..n { let a = i / 2; let c = k + a; x[a] = f32(c); }", 2**31 - 31, False),
        # a loop without a fast copy around one that has: the limits of v are exact
        *((f"var v = {a}; for z in 0..2 {{ for i in 0..n {{ {b} }} v = {a}; }}", k, fast) for a, b, k, fast in [
            ("k", "d[v + i] = 1;", 0, True), ("k", "d[v + i] = 1;", 1, False), ("k", "d[v + i] = 1;", -1, False), ("k + 5", "d[(v - k) + i - 5] = s[i];", 7, True), ("k", "d[(v + i) / 2] = 1;", 64, True), ("k", "d[(v + i) / 2] = 1;", 65, False)]),
        # bits: their ranges are known, and a loop that only fills an array has something to gain from that
        ("for i in 0..n / 2 { let v = b[2 * i] | (b[2 * i + 1] << 8); x[i] = f32((v ^ 0x8000) - 0x8000); }", 0, True), ("for i in 0..n { x[i] = f32((b[i] << 24) | b[k]); }", 63, True), ("for i in 0..n { x[i] = f32((b[i] << 24) | b[k]); }", 64, False),
        ("for i in 0..n { d[(b[i] >> 3) | 32] = 1; }", 0, True), ("for i in 0..n { d[(b[i] >> 1) | 32] = 1; }", 0, False), ("var h: F32[64]; for i in 0..64 { h[i] = f32((i << 20) ^ (i * 5)); }", 0, True),
    ]

    def fast_copies(self):
        """Which copy of a loop runs. The one with all checks gives 77 here."""
        source = "".join(f"fn loop{i}(d: mut I32[], s: I32[], x: mut F32[], q: I64[], u: U32[], b: U8[], k: Int, n: Int) {{ {text} }}\n" for i, (text, _, _) in enumerate(self.FAST))
        path = self.generate(self.program({"fast": source}))
        text, n = re.subn(r"^( *)\} else \{\n(?= *for \()", r"\g<0>\1    if (n77) return 77;\n", path.read_text(), flags=re.M)
        path.write_text("extern int n77;\n" + text)
        check(n == len(self.FAST), f"{n} loops with an additional copy")
        (self.tmp / "which.c").write_text('#include "fast.h"\n#include <stdio.h>\nint n77 = 1;\nint main(void) {\n    static int32_t d[64], s[64];\n    static float x[64];\n    static const int64_t q[64];\n    static const uint32_t u[64];\n    static const uint8_t b[64];\n    int bad = 0, r;\n'
                                          + "".join(f"    if ((r = ok_fn_loop{i}(d, 64, s, 64, x, 64, q, 64, u, 64, b, 64, {v8.c_int(k)}, 64)) != {0 if fast else 77}) {{ printf(\"%d: %d\\n\", {i}, r); bad = 1; }}\n" for i, (_, k, fast) in enumerate(self.FAST)) + "    return bad;\n}\n")
        build(*C_FLAGS, *self.modes[0], "-I", self.tmp, "-o", self.tmp / "which", self.tmp / "which.c", self.compile_module("fast", self.modes[0]))
        r = run(self.tmp / "which")
        check(r.returncode == 0 and not r.stderr, "which copy runs: " + "; ".join(f"{self.FAST[int(i)]} gives {status}" for i, status in re.findall(r"^(\d+): (\d+)$", r.stdout, re.M)) + r.stderr[:1000])

    def limits(self):
        f = "fn f(i: Int) -> Int { return i; }\n"
        for size, ok in (4096, True), (4097, False):
            path = self.program({"root": f"const T: U8[{size}] = [{', '.join(str(i % 256) for i in range(size))}];\nfn f(i: Int) -> Int {{ return T[i]; }}"})
            r = self.compiler("emit", path)
            check((r.returncode == 0) == ok and (ok or "1:13: error: a table has at most 4096 elements" in r.stderr), f"a table with {size} elements\n{r.stderr[:300]}")
        for a, b, ok in (32768, 16384, True), (32768, 16385, False), (65536, 1, False), (65535, 0, True), (1, 65536, False):
            text = f"var a: U8[{a}]; " + f"if i > 0 {{ var b: I16[{b}]; b[0] = 1; }} " * (b > 0)
            r = self.compiler("check", self.program({"root": f"fn f(i: Int) -> Int {{ {text}return i; }}"}))
            check((r.returncode == 0) == ok and (ok or "the arrays of a function can have 65536 bytes" in r.stderr), f"arrays of {a} and {2 * b} bytes\n{r.stderr}")
        # The limit is per function, and older kinds of variables do not count.
        r = self.compiler("check", self.program({"root": "fn g() { var a: F64[8192]; }\nfn h() { var a: F64[8192]; g(); }\nrecord R { x: Int }\nfn f(r: R) { " + " ".join(f"let r{i} = r;" for i in range(900)) + " var a: F64[8192]; }"}))
        check(r.returncode == 0, f"64 KiB in each function\n{r.stderr}")
        # 1024 tables in a file are constants like all others.
        r = self.compiler("check", self.program({"root": "".join(f"const T{i}: U8[1] = [1];\n" for i in range(1025)) + f}))
        check("1025:1: error: more than 1024 constants" in r.stderr, r.stderr[:300])
        for n, ok in (99, True), (100, False):  # nesting of slices
            r = self.compiler("check", self.program({"root": f"fn f(b: U8[]) -> Int {{ return {'len(b[0..' * (n // 2)}0{'])' * (n // 2)}; }}"}))
            check((r.returncode == 0) == ok and (ok or "nesting is deeper than 100 levels" in r.stderr), f"{n // 2} slices in slices\n{r.stderr}")
        for n, ok in (45, True), (55, False):  # operations in the end of a slice count for those around it
            r = self.compiler("check", self.program({"root": f"fn f(b: U8[], n: Int) -> Int {{ return len(b[0..n{' + n' * n}]){' + n' * n}; }}"}))
            check((r.returncode == 0) == ok and (ok or "expression nests more than 100 operations" in r.stderr), f"{n} operations in a slice\n{r.stderr}")
        for text in "const T: U8[4096] = [" * 40000, "fn f(b: U8[]) { copy(b[" * 40000, "fn f() { " + "var a: U8[1]; " * 70000, "const T: U8[2] = [" + "1," * 500000:
            r = self.compiler("check", self.program({"root": text}))
            check(r.returncode == 1 and r.stderr.count("\n") == 1, f"{text[:30]}...: {r.returncode} {r.stderr[:300]}")

    def guide(self):
        """The examples of the guide with these types compile."""
        guide = (v8.ROOT / "GUIDE.md").read_text()
        blocks = [b for b in re.findall(r"^```\n(.*?)^```$", guide, re.M | re.S) if re.match(r"const |fn |record |// \w+\.ok: ", b) and re.search(r"\b[UIF]\d+\[", b)]
        check(len(blocks) >= 4, f"{len(blocks)} examples with buffers in GUIDE.md")
        for i, text in enumerate(blocks):
            path = self.program({f"guide{i}": text}, f"guide{i}")
            self.generate(path)
            self.compile_module(path.stem, ["-O2"], *floats.WARNINGS)

    def malformed(self):
        sources = [files["root"] for files, _, _ in cases.ERRORS if len(files) == 1] + [text for text, _ in cases.VALID + cases.TEXTS] + \
            [source for _, source, _ in cases.CALLS if isinstance(source, str)] * 6 + [(HERE / "buffers.ok").read_text()] * 8
        self.change(sources + [random_floats.FloatProgram(self.options.seed + i).source for i in range(self.options.rounds)])

    def time(self):
        """Two loops against C as A3 of the proposal builds them: the C of ok at -O3, other C at -O2 and at -O3."""
        self.generate(HERE / "buffers.ok")
        for level in "-O2", "-O3":
            build(*C_FLAGS, level, "-ffp-contract=off", "-I", self.tmp, "-c", "-o", self.tmp / "buffers.host.o", HERE / "buffers.c")
            build("-O3", "-o", self.tmp / "buffers", self.tmp / "buffers.host.o", self.compile_module("buffers", ["-O3", "-ffp-contract=off", "-D_GNU_SOURCE"]))
            print(f"{self.name()}, {' '.join(CC)}; other C with {level}\n{run(self.tmp / 'buffers', 'time').stdout}", end="")


ROWS = """#include "rows.h"
#include <stdio.h>
#include <string.h>
typedef struct { int64_t fn, start, k, m, status; union { float f[12]; double d[12]; } want; } Row;
long rows_ran[3];
int main(int argc, char **argv) {
    FILE *in = argc == 2 ? fopen(argv[1], "rb") : NULL;
    Row r;
    int bad = 0;
    long n = 0;
    if (!in) return 2;
    for (; fread(&r, sizeof r, 1, in) == 1; n++) {
        float f[12];
        double d[12];
        int status = -1;
        for (int i = 0; i < 12; i++) f[i] = 7.0f, d[i] = 7.0;
        switch (r.fn) {
        @CASES@
        default: return 3;
        }
        if (status != r.status || (r.fn % 2 ? memcmp(d, r.want.d, sizeof d) : memcmp(f, r.want.f, sizeof f)) != 0)
            if (++bad < 10) printf("f%d_%d(%lld, %lld, %lld): status %d, want %d; the first number is %a\\n", r.fn % 2 ? 64 : 32, (int)r.fn / 2, (long long)r.start, (long long)r.k, (long long)r.m,
                                   status, (int)r.status, r.fn % 2 ? d[0] : (double)f[0]);
    }
    fclose(in);
    printf("%ld rows, %ld narrow, %ld wide, %ld fast\\n", n, rows_ran[0], rows_ran[1], rows_ran[2]);
    return bad != 0;
}
"""


COUNTED = """#include "rows.h"
#include <stdio.h>
#include <string.h>
typedef struct { int64_t fn, from, to, k, status; float d[16]; int64_t e[16]; } Row;
long rows_ran[3];
int main(int argc, char **argv) {
    FILE *in = argc == 2 ? fopen(argv[1], "rb") : NULL;
    Row r;
    int bad = 0;
    long n = 0;
    if (!in) return 2;
    for (; fread(&r, sizeof r, 1, in) == 1; n++) {
        float d[16];
        int64_t e[16];
        int status = -1;
        for (int i = 0; i < 16; i++) d[i] = 7.0f, e[i] = 7;
        switch (r.fn) {
        @CASES@
        default: return 3;
        }
        if (status != r.status || memcmp(d, r.d, sizeof d) != 0 || memcmp(e, r.e, sizeof e) != 0)
            if (++bad < 10) printf("f%d(%lld, %lld, %lld): status %d, want %d\\n", (int)r.fn, (long long)r.from, (long long)r.to, (long long)r.k, status, (int)r.status);
    }
    fclose(in);
    printf("%ld rows, %ld narrow, %ld wide, %ld fast\\n", n, rows_ran[0], rows_ran[1], rows_ran[2]);
    return bad != 0;
}
"""


NEAR = """#include "rows.h"
#include <stdio.h>
#include <string.h>
typedef struct { int64_t fn, start, length, n, k, status; uint8_t m[48]; float x[24]; int64_t w[24]; } Row;
long rows_ran[3];
int main(int argc, char **argv) {
    FILE *in = argc == 2 ? fopen(argv[1], "rb") : NULL;
    Row r;
    int bad = 0;
    long n = 0;
    if (!in) return 2;
    for (; fread(&r, sizeof r, 1, in) == 1; n++) {
        uint8_t m[48] = { @MEMORY@ };
        float x[24];
        int64_t w[24];
        int status = -1;
        for (int i = 0; i < 24; i++) x[i] = (float)i, w[i] = i;
        switch (r.fn) {
        @CASES@
        default: return 3;
        }
        if (status != r.status || memcmp(m, r.m, sizeof m) != 0 || memcmp(x, r.x, sizeof x) != 0 || memcmp(w, r.w, sizeof w) != 0)
            if (++bad < 10) printf("f%d(%lld, %lld, %lld, %lld): status %d, want %d\\n", (int)r.fn, (long long)r.start, (long long)r.length, (long long)r.n, (long long)r.k, status, (int)r.status);
    }
    fclose(in);
    printf("%ld rows, %ld narrow, %ld wide, %ld fast\\n", n, rows_ran[0], rows_ran[1], rows_ran[2]);
    return bad != 0;
}
"""


INNER = """#include "rows.h"
#include <stdio.h>
#include <string.h>
typedef struct { int64_t fn, a, b, c, k, status; uint8_t d[24]; float x[16]; } Row;
long rows_ran[3];
int main(int argc, char **argv) {
    FILE *in = argc == 2 ? fopen(argv[1], "rb") : NULL;
    Row r;
    int bad = 0;
    long n = 0;
    if (!in) return 2;
    for (; fread(&r, sizeof r, 1, in) == 1; n++) {
        uint8_t d[24];
        float x[16];
        int status = -1;
        for (int i = 0; i < 24; i++) d[i] = (uint8_t)i;
        for (int i = 0; i < 16; i++) x[i] = 7.0f;
        switch (r.fn) {
        @CASES@
        default: return 3;
        }
        if (status != r.status || memcmp(d, r.d, sizeof d) != 0 || memcmp(x, r.x, sizeof x) != 0)
            if (++bad < 10) printf("f%d(%lld, %lld, %lld, %lld): status %d, want %d\\n", (int)r.fn, (long long)r.a, (long long)r.b, (long long)r.c, (long long)r.k, status, (int)r.status);
    }
    fclose(in);
    printf("%ld rows, %ld narrow, %ld wide, %ld fast\\n", n, rows_ran[0], rows_ran[1], rows_ran[2]);
    return bad != 0;
}
"""


class View:
    """length elements of a type in some memory, from the element start on."""

    def __init__(self, memory, start, length, t):
        self.memory, self.start, self.length, self.code = memory, start, length, "<" + v8.ELEMENTS[t][1]

    def at(self, i):
        if not 0 <= i < self.length:
            raise fuzz.Trap(3)
        return (self.start + i) * struct.calcsize(self.code)

    def get(self, i):
        return struct.unpack_from(self.code, self.memory, self.at(i))[0]

    def put(self, i, v):
        struct.pack_into(self.code, self.memory, self.at(i), v)


def sign(v, bits):
    """The number with these lowest bits, in two's complement."""
    return (v ^ 1 << (bits - 1)) - (1 << (bits - 1))


def fit(x):
    return fuzz.checked(x)


def arith(op, a, b):
    return fuzz.arith(op, a, b)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--rounds", type=int, default=40)
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--time", action="store_true")
    options = parser.parse_args()
    options.old = None
    with tempfile.TemporaryDirectory(prefix="ok-test-") as tmp:
        tests = Tests(pathlib.Path(tmp), options)
        for name in BUILDS:
            tests.use(name)
            for step in [tests.time] if options.time else [tests.errors, tests.numbers_only, tests.valid, tests.values, tests.elements, tests.conversions, tests.counters, tests.neighbours, tests.inner_loops, tests.closer_ranges, tests.range_ends, tests.interface, tests.compiled_text, tests.vectorized, tests.joined, tests.fast_copies,
                                                           tests.limits, tests.guide]:
                step()
        if not options.time:
            tests.malformed()
            print(f"{len(cases.ERRORS) + len(cases.NUMBERS_ONLY)} programs that are refused")
    print(f"{base.failures} failed" if base.failures else "ok")
    return base.failures != 0


if __name__ == "__main__":
    sys.exit(main())
