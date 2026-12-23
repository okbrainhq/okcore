#!/usr/bin/env python3
"""Tests of typed buffers, slices, arrays, tables, copy and fill, with src/ok.c: python3 tests/v8/buffers.py

  - programs that must be refused, and calls with status, result and every element (buffer_cases.py): NULL, empty,
    overlapping and invalid views, the order of evaluation, every kind of trap,
  - every type of elements, read, written, copied, filled and converted into every other one, at all edges,
  - Int to float in loops (L11): the copy that computes in int32_t, the one in int64_t and the one with all checks
    against exact numbers, for operands around the ends of 32 and 64 bits,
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
        text = self.generate(self.program({"conv": source})).read_text()
        cases = " ".join(f"case {2 * n}: status = ok_fn_f32_{n}(f, 12, r.start, r.k, r.m); break; case {2 * n + 1}: status = ok_fn_f64_{n}(d, 12, r.start, r.k, r.m); break;\n" for n in range(len(self.CONVERSIONS)))
        (self.tmp / "rows.c").write_text(ROWS.replace("@CASES@", cases))
        narrow = len(re.findall(r"bool ok_w\d+ = true", text))
        check(narrow == 2 * 21, f"{narrow} functions have a narrow copy")
        # How often each kind of copy runs
        counted = re.sub(r"^ *if \(ok_f(\d+) && ok_w\1\) \{$", lambda m: m[0] + " conv_ran[0]++;", text, flags=re.M)
        ran = [None, "?", "?"]
        counted = re.sub(r"^ *\} else if \(ok_f\d+\) \{$", lambda m: m[0] + " conv_ran[1]++;", counted, flags=re.M)
        for about, t in ("", "extern long conv_ran[2];\n" + counted), ("without fast copies", re.sub(r" bool (ok_f\d+) = ", r" bool \1 = false && ", text)), ("without narrow copies", re.sub(r" bool (ok_w\d+) = true", r" bool \1 = false", text)):
            for mode in self.modes:
                (self.tmp / "conv.gen.c").write_text(t)
                build(*C_FLAGS, *mode, "-I", self.tmp, "-o", self.tmp / "rows", self.tmp / "rows.c", self.compile_module("conv", mode))
                r = run(self.tmp / "rows", self.tmp / "rows.bin")
                m = re.fullmatch(rf"{len(rows)} rows, (\d+) narrow, (\d+) wide\n", r.stdout)
                check(r.returncode == 0 and not r.stderr and m and (about or min(int(m[1]), int(m[2])) > 500), f"conversions {about} {mode}: {r.returncode}\n{r.stdout[:3000]}{r.stderr[:3000]}")
                if not about and m:
                    ran = m
        print(f"{self.name()}: {2 * len(self.CONVERSIONS)} functions that convert in a loop, {len(rows)} calls, {traps} with a runtime error; {ran[1]} computed in int32_t, {ran[2]} in int64_t and narrowed")

    def name(self):
        return next(n for n in BUILDS if self.ok == self.tmp / n)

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
        check(re.findall(r"= \(int32_t\)\w+ [-+*/%] \(int32_t\)\w+;", narrow) == [m for m in re.findall(r"= .*;", narrow) if "+ (int32_t)ok_v_i" in m] and "ok_mod(" in narrow and narrow.count("(int32_t)ok_v_i") == 1
              and "(int64_t)ok_v_k + (int64_t)ok_v_m" in narrow, f"what is computed in int32_t\n{narrow}")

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
    }

    def vectorized(self):
        """GCC and Clang say which loops they have vectorized."""
        clang = "clang" in run(*CC, "--version").stdout
        for name, (text, copies) in self.VECTORIZED.items():
            self.generate(self.program({"vec": f"fn f(d: mut F32[], s: F32[], w: mut I32[], v: I16[], g: F32, k: Int, n: Int) {{ for i in 0..n {{ {text} }} }}"}))
            c = (self.tmp / "vec.gen.c").read_text()
            loops = [n for n, line in enumerate(c.splitlines(), 1) if "for (int64_t ok_v_i" in line]
            check(len(loops) == copies + 1, f"{name}: {len(loops)} copies")
            r = run(*CC, *C_FLAGS, "-O3", "-ffp-contract=off", *(["-Rpass=loop-vectorize"] if clang else ["-fopt-info-vec-optimized"]), "-c", "-o", self.tmp / "vec.o", self.tmp / "vec.gen.c")
            found = {int(n) for n in re.findall(r"vec\.gen\.c:(\d+):\d+: (?:remark: vectorized loop|optimized: *loop vectorized)", r.stderr + r.stdout)}
            check(r.returncode == 0 and set(loops[:copies]) <= found, f"{name}: vectorized are the loops at {sorted(found)}, not all of {loops[:copies]}\n{r.stderr[:2000]}")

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
    ]

    def fast_copies(self):
        """Which copy of a loop runs. The one with all checks gives 77 here."""
        source = "".join(f"fn f{i}(d: mut I32[], s: I32[], x: mut F32[], q: I64[], u: U32[], b: U8[], k: Int, n: Int) {{ {text} }}\n" for i, (text, _, _) in enumerate(self.FAST))
        path = self.generate(self.program({"fast": source}))
        text, n = re.subn(r"^( *)\} else \{\n(?= *for \()", r"\g<0>\1    if (n77) return 77;\n", path.read_text(), flags=re.M)
        path.write_text("extern int n77;\n" + text)
        check(n == len(self.FAST), f"{n} loops with an additional copy")
        (self.tmp / "which.c").write_text('#include "fast.h"\n#include <stdio.h>\nint n77 = 1;\nint main(void) {\n    static int32_t d[64], s[64];\n    static float x[64];\n    static const int64_t q[64];\n    static const uint32_t u[64];\n    static const uint8_t b[64];\n    int bad = 0, r;\n'
                                          + "".join(f"    if ((r = ok_fn_f{i}(d, 64, s, 64, x, 64, q, 64, u, 64, b, 64, {v8.c_int(k)}, 64)) != {0 if fast else 77}) {{ printf(\"%d: %d\\n\", {i}, r); bad = 1; }}\n" for i, (_, k, fast) in enumerate(self.FAST)) + "    return bad;\n}\n")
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


ROWS = """#include "conv.h"
#include <stdio.h>
#include <string.h>
typedef struct { int64_t fn, start, k, m, status; union { float f[12]; double d[12]; } want; } Row;
long conv_ran[2];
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
    printf("%ld rows, %ld narrow, %ld wide\\n", n, conv_ran[0], conv_ran[1]);
    return bad != 0;
}
"""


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
            for step in [tests.time] if options.time else [tests.errors, tests.numbers_only, tests.valid, tests.values, tests.elements, tests.conversions, tests.interface, tests.compiled_text, tests.vectorized, tests.fast_copies,
                                                           tests.limits, tests.guide]:
                step()
        if not options.time:
            tests.malformed()
            print(f"{len(cases.ERRORS) + len(cases.NUMBERS_ONLY)} programs that are refused")
    print(f"{base.failures} failed" if base.failures else "ok")
    return base.failures != 0


if __name__ == "__main__":
    sys.exit(main())
