#!/usr/bin/env python3
"""Tests of F32 and F64, with src/ok.c: python3 tests/v8/floats.py

  - programs that must be refused, and calls with status, result and buffers (float_cases.py),
  - float literals: the bits of each are those of the nearest number, computed with exact fractions,
    and those that the C compiler gives for the same literal; halfway cases, subnormals, long ones,
  - every operation and conversion with operands at every edge, as arguments and as literals; the
    results are those of float_model.py, which computes with fractions,
  - all of the C library's functions, bit by bit against C that calls them,
  - the bits of every kind of number through variables, records and calls, NaNs included,
  - kernels.ok, bit by bit against the same in C (kernels.c), also where the CPU has fused multiply-add,
  - what is in the C, and that it does not compile with flags that change results,
  - random programs with floats (random_floats.py), and changed ones.

Everything runs for both builds of the compiler and in all modes of run.py.

  --rounds N      number of random programs that run; 40 if omitted
  --seed N        seed of the first one
  --kernels       only the table of kernels
"""
import argparse
import concurrent.futures
import importlib.util
import pathlib
import platform
import random
import re
import shutil
import sys
import tempfile
from fractions import Fraction

sys.dont_write_bytecode = True  # no __pycache__ in the source tree
HERE = pathlib.Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("v8_run", HERE / "run.py")
v8 = importlib.util.module_from_spec(spec)
sys.modules["v8_run"] = v8
spec.loader.exec_module(v8)
v7, base, fuzz = v8.v7, v8.base, v8.fuzz
from run import BUILDS, CC, C_FLAGS, build, check, run
import cases
import float_cases
import float_model as model
import random_floats
from float_model import F32, F64, NAN

RULES = model.rules(fuzz.Trap, fuzz.OVERFLOW)
WARNINGS = ["-Wdouble-promotion", "-Wfloat-conversion", "-Wconversion"]  # the C of floats has none of these either
LIBRARY = "sqrt floor ceil round sin cos tan exp exp2 expm1 log log1p log2 log10 tanh".split()
FMA = "-march=x86-64-v3", "-mfma"
INTS = v8.EDGES + [2**24 - 1, 2**24, 2**24 + 1, 2**24 + 2, 2**24 + 3, -2**24 - 1, 2**25 + 2, 2**25 + 6, 2**53 - 1, 2**53, 2**53 + 1, 2**53 + 3, -2**53 - 1, 2**54 + 2, 2**54 + 6, 2**62 + 2**38, 2**62 + 2**38 + 1,
                   2**62 + 2**9, 2**62 + 2**9 + 1, 2**63 - 2**38, 2**63 - 2**38 - 1, 2**63 - 512, 2**63 - 513, 0x3F800000, 0x7F800001, -0x800000, 0xFF7FFFFF]


def exact(x):
    """The decimal text of a Fraction whose denominator is a power of 2."""
    k = x.denominator.bit_length() - 1
    s = str(x.numerator * 5**k).rjust(k + 1, "0")
    return f"{s[:-k]}.{s[-k:]}" if k else s + ".0"


def literals(rnd, count):
    """(format, text) of literals without a sign. Many are at or next to the middle between two numbers."""
    for fmt in F32, F64:
        half = Fraction(2) ** (fmt.lowest - 1)
        end = Fraction(2) ** (fmt.highest + 1) - Fraction(2) ** (fmt.highest - fmt.precision)  # the middle after the largest number
        for x in half, 3 * half, end, Fraction(fmt.largest), Fraction(2) ** (fmt.lowest + fmt.precision - 1) - half:
            for text in exact(x), exact(x) + "0" * 900 + "1", re.sub(r"(\d)$", lambda m: str(int(m[1]) - 1) + "9" * 900, exact(x)) if x.denominator > 1 else exact(x - 1) + "9" * 900:
                yield fmt, text
        for text in "0.0", "0e999999999999", "0.000e-5", "000.5", "1e0", "5e-1", "0.1", "16777217.0", "9007199254740993.0", "1.0000000596046448", "3.14159265358979323846", "2.71828182845904523536", \
                    "0.0000000000000000000000000000001", "1" + "0" * 30 + "e-30", "0." + "0" * 300 + "1e301", "1" + "0" * 400 + "e-400", "0." + "0" * 5000 + "7e5000", "7" + "0" * 5000 + "e-5000", "0." + "0" * 110000 + "12345e110001", "8.5899345920000005e9", "1.17549435e-38", "2.2250738585072011e-308", "4.9e-324", "1.4e-45":
            yield fmt, text
    for _ in range(count):
        fmt, r = rnd.choice([F32, F64]), rnd.random()
        if r < 0.4:  # the middle between two numbers, or almost
            p = fmt.precision
            last = rnd.choice([fmt.lowest, fmt.lowest + 1, rnd.randint(fmt.lowest, fmt.highest - p + 1), rnd.randint(-60, 10), fmt.highest - p + 1])
            n = rnd.choice([1, 2**(p - 1), 2**p - 1, rnd.getrandbits(p) | 1, rnd.getrandbits(p), rnd.randint(0, 9)])
            text = exact((2 * n + 1) * Fraction(2) ** (last - 1))
            how = rnd.random()
            if how < 0.3:
                text += "0" * rnd.choice([0, 5, 900]) + "1"
            elif how < 0.6 and text[-1] not in "0":
                text = text[:-1] + str(int(text[-1]) - 1) + "9" * rnd.choice([1, 3, 900])
        elif r < 0.8:
            digits = ["".join(rnd.choice("0123456789") for _ in range(rnd.randint(1, 25))) for _ in range(2)]
            text = digits[0] + rnd.choice(["", "." + digits[1]]) + f"e{rnd.randint(-60, 45) if fmt is F32 else rnd.randint(-345, 315)}"
        elif r < 0.9:
            text = repr(fmt.of(rnd.getrandbits(31 if fmt is F32 else 63))).replace("+", "")
            if text in ("inf", "nan"):
                continue
        else:
            text = "0." + "0" * rnd.randint(0, 400) + str(rnd.getrandbits(30)) + rnd.choice(["", f"e{rnd.randint(0, 430)}"])
        yield fmt, text


def fits_int(v):
    return v == v and -2**63 <= v < 2**63


class Tests(v8.Tests):
    def errors(self):
        for files, at, message in float_cases.ERRORS:
            self.refused(self.program(files), at, message, files)
        for source, at, message in float_cases.V1_ERRORS:
            self.refused(self.program({"root": source}), at, message, source, ("check-v1", "emit-v1"))

    def valid(self):
        for source, signature in float_cases.VALID:
            path = self.program({"valid": source})
            r = self.compiler("check", path)
            check((r.returncode, r.stdout, r.stderr) == (0, signature + "\n", ""), f"check: {source!r}\n  {r.stdout}{r.stderr}")
            if r.returncode == 0:
                self.generate(path)
                self.compile_module("valid", ["-O1"], *WARNINGS)

    def values(self):
        super().values(float_cases.CALLS)

    # ---------------------------------------------------------------- literals

    def literals(self):
        rnd = random.Random(self.options.seed)
        good, bad, seen = [], 0, set()
        for fmt, text in literals(rnd, 1500):
            if (fmt.name, text) in seen:
                continue
            seen.add((fmt.name, text))
            v = fmt.literal(text)
            if v is not None:
                good.append((fmt, text, v))
                continue
            bad += 1
            what = f"too large for {fmt.name}\n" if model.number(text) > 1 else f"too small for {fmt.name}: it would become 0\n"
            for source, at in (f"fn f() -> {fmt.name} {{ return {text}; }}", "1:24"), (f"fn f() -> {fmt.name} {{ return -{text}; }}", "1:24"):
                self.refused(self.program({"root": source}), at, what, text[:60], ("check",))
        for i in range(0, len(good), 200):
            part = good[i:i + 200]
            source = "".join(f"fn f{k}() -> {fmt.name} {{ return {'-' * (k % 3 == 0)}{text}; }}\n" for k, (fmt, text, _) in enumerate(part))
            path = self.program({"lit": source})
            text = self.generate(path).read_text()
            shown = re.findall(r"^    \*ok_out = (.*);$", text, re.M)
            check(len(shown) == len(part), "one literal in each function")
            for k, ((fmt, literal, v), c) in enumerate(zip(part, shown)):
                want = "0x0p+0" if v == 0 else re.sub(r"\.?0*p", "p", v.hex()) if v >= F64.of(1 << 52) else self.subnormal(v)
                want += "f" * (fmt is F32)
                check(c == (f"(-{want})" if k % 3 == 0 else want), f"the C text of {literal[:60]} is {c}, not {want}")
            # The same literal in C, which GCC and Clang also round directly.
            rows = "\n".join(f"    {{ {fmt.name} r; if (ok_fn_f{k}(&r) != 0 || !same{fmt.name[1:]}(r, {v8.c_bits(fmt.name, -v if k % 3 == 0 else v)}) || r != {'-' * (k % 3 == 0)}{self.c_literal(literal)}{'f' * (fmt is F32)}) "
                             f"{{ printf(\"literal {k}\\n\"); bad = 1; }} }}" for k, (fmt, literal, v) in enumerate(part))
            (self.tmp / "lits.c").write_text(f'#include "lit.h"\n#include <stdio.h>\n#include <string.h>\ntypedef float F32;\ntypedef double F64;\n{v8.FLOATS}int main(void) {{\n    int bad = 0;\n    use_floats();\n{rows}\n    return bad;\n}}\n')
            build(*C_FLAGS, "-Wno-literal-range", "-O1", "-I", self.tmp, "-o", self.tmp / "lits", self.tmp / "lits.c", self.compile_module("lit", ["-O1"]))
            r = run(self.tmp / "lits")
            check(r.returncode == 0, f"literals\n{r.stdout[:2000]}")
        print(f"{len(good)} literals, and {bad} that are too large or too small")

    @staticmethod
    def subnormal(v):
        """The text of a subnormal F64 with a 1 before the point; Python writes a 0."""
        x = Fraction(v)
        e = x.numerator.bit_length() - x.denominator.bit_length()
        return re.sub(r"\.?0*p.*", f"p-{-e}", float(x * Fraction(2) ** -e).hex())

    @staticmethod
    def c_literal(text):
        """The same in C. Clang 23.1.5 takes no exponent beyond 24000, and makes 0 of 0.000...12345e110001; so a very
        long literal is written as 12345.0e-4, which is the same number and not a rounded one."""
        if len(text) < 20000:
            return text
        digits, _, exponent = text.partition("e")
        whole, _, fraction = digits.partition(".")
        return f"{(whole + fraction).lstrip('0')}.0e{int(exponent or 0) - len(fraction)}"

    # ---------------------------------------------------------------- operations

    def vectors(self):
        """Every operation at every edge. A table in C has the operands as bits, and what the model gives."""
        count = 0
        ints, inputs = INTS, {f.name: model.edges(f) for f in (F32, F64)}
        functions = []  # text, types of the parameters, type of the result, rule
        for f in F32, F64:
            t = f.name
            for name, op in ("add", "+"), ("sub", "-"), ("mul", "*"), ("div", "/"):
                functions.append((f"{name}{t}", f"return a {op} b;", (t, t), t, lambda a, b, f=f, op=op: f.arith(op, a, b)))
            for name in "min", "max", "copysign":
                functions.append((f"{name}{t}", f"return {name}(a, b);", (t, t), t, RULES[name]))
            for k, op in enumerate(model.COMPARE):
                functions.append((f"compare{k}{t}", f"return a {op} b;", (t, t), "Bool", model.COMPARE[op]))
            functions += [(f"neg{t}", "return -a;", (t,), t, lambda a: -a), (f"abs{t}", "return abs(a);", (t,), t, abs), (f"sqrt{t}", "return sqrt(a);", (t,), t, f.sqrt),
                          (f"fma{t}", "return a * b + a;", (t, t), t, lambda a, b, f=f: f.add(f.mul(a, b), a))]
            functions += [(f"{name}{t}", f"return {name}(a);", (t,), t, lambda a, f=f, name=name: f.integer(a, name)) for name in ("floor", "ceil", "round")]
            functions += [(f"{name}{t}", f"return {name}(a);", (t,), "Int" if name.startswith(("trunc", "round")) else "Bool", RULES[name]) for name in ("trunc", "round_even", "is_nan", "is_finite")]
            for k, (lo, hi) in enumerate([(-2**23, 2**23 - 1), (-32768, 32767), (-2**31, 2**31 - 1), (-2**51, 2**51), (0, 255), (-7, -2), (3, 3)]):
                functions.append((f"sat{k}{t}", f"return round_sat(a, {lo}, {hi});", (t,), "Int", lambda a, lo=lo, hi=hi: RULES["round_sat"](a, lo, hi)))
            functions.append((f"of_int{t}", f"return {t.lower()}(a);", ("Int",), t, f.convert))
        functions += [("narrow", "return f32(a);", ("F64",), "F32", F32.convert), ("wide", "return f64(a);", ("F32",), "F64", F64.convert), ("narrow_sum", "return f32(f64(a) + f64(b));", ("F32", "F32"), "F32", lambda a, b: F32.convert(F64.add(a, b))),
                      ("bits", "return f32_bits(a);", ("F32",), "Int", RULES["f32_bits"]), ("from_bits", "return f32_from_bits(a);", ("Int",), "F32", RULES["f32_from_bits"]),
                      ("abs_int", "return abs(a);", ("Int",), "Int", RULES["abs"]), ("max_int", "return max(a, b);", ("Int", "Int"), "Int", max), ("max_small", "return max(clamp(a, -9, 300), clamp(b, -300, 9)) * 3;", ("Int", "Int"), "Int",
                                                                                                                                             lambda a, b: max(max(-9, min(a, 300)), max(-300, min(b, 9))) * 3)]
        inputs["Int"] = ints
        # The model of the faster programs is the same as the exact one.
        for f, fast in (F32, model.fast32), (F64, model.fast64):
            for a in inputs[f.name]:
                check(self.same(f, f.sqrt(a), fast.sqrt(a)), f"the two models of sqrt: {a}")
                for b in inputs[f.name]:
                    check(all(self.same(f, f.arith(op, a, b), fast.arith(op, a, b)) for op in "+-*/"), f"the two models: {a}, {b}")
        source = "".join(f"fn {name}({', '.join(f'{p}: {t}' for p, t in zip('ab', types))}) -> {ret} {{ {text} }}\n" for name, text, types, ret, _ in functions)
        self.generate(self.program({"vec": source}))
        c = {"F32": "uint32_t", "F64": "uint64_t", "Int": "int64_t", "Bool": "bool"}
        out = ['#include "vec.h"\n#include <stdio.h>\n#include <string.h>\n' + v8.FLOATS] + \
            [f"static const {c[t]} in{t}[] = {{ {', '.join(v8.c_int(v) if t == 'Int' else v8.c_bits(t, v) for v in values)} }};" for t, values in inputs.items()]
        calls = []
        for name, _, types, ret, rule in functions:
            rows = []
            for a in inputs[types[0]]:
                for b in inputs[types[1]] if len(types) > 1 else [None]:
                    try:
                        status, v = 0, rule(a) if b is None else rule(a, b)
                    except fuzz.Trap as e:
                        status, v = e.args[0], None
                    except model.Unspecified:
                        status, v = -1, None  # any result
                    zero = "0" if status else v8.c_bits(ret, v) if ret in ("F32", "F64") else v8.c_int(v) if ret == "Int" else str(v).lower()
                    rows.append(f"{{{status}, {zero}}}")
            count += len(rows)
            out.append(f"static const struct {{ int status; {c[ret]} value; }} want_{name}[] = {{ {', '.join(rows)} }};")
            args = [f"{'f32_of' if t == 'F32' else 'f64_of' if t == 'F64' else ''}(in{t}[{i}])" for t, i in zip(types, "ik")]
            limit = f"sizeof in{types[1]} / sizeof *in{types[1]}" if len(types) > 1 else "1"
            real = {"F32": "float", "F64": "double"}.get(ret, c[ret])
            same = f"same{ret[1:]}(r, w)" if ret in ("F32", "F64") else "r == w"
            out.append(f"""static int test_{name}(void) {{
    int bad = 0;
    for (size_t i = 0, n = 0; i < sizeof in{types[0]} / sizeof *in{types[0]}; i++)
        for (size_t k = 0; k < {limit}; k++, n++) {{
            {real} r, before;
            memset(&r, 1, sizeof r);
            memcpy(&before, &r, sizeof r);
            const int status = ok_fn_{name}({', '.join(args)}, &r), want = want_{name}[n].status;
            const {c[ret]} w = want_{name}[n].value;
            const int ok = want < 0 ? status == 0 : status == want && (want ? memcmp(&r, &before, sizeof r) == 0 : {same});
            if (!ok && ++bad < 5) printf("{name} %d %d: status %d, want %d\\n", (int)i, (int)k, status, want);
        }}
    return bad;
}}""")
            calls.append(f"test_{name}()")
        out.append("int main(void) {\n    int bad = 0;\n    use_floats();\n" + "".join(f"    bad += {call};\n" for call in calls) + "    return bad != 0;\n}\n")
        (self.tmp / "vectors.c").write_text("\n".join(out))
        for mode in self.modes + self.fma_modes():
            build(*C_FLAGS, *mode, "-I", self.tmp, "-o", self.tmp / "vectors", self.tmp / "vectors.c", self.compile_module("vec", mode, *WARNINGS))
            r = run(self.tmp / "vectors")
            check(r.returncode == 0 and not r.stderr, f"vectors {mode}: {r.returncode}\n{r.stdout[:3000]}{r.stderr[:3000]}")
        if self.modes is BUILDS["default"][1]:
            print(f"{len(functions)} functions with floats, {count} exact vectors")

    @staticmethod
    def same(fmt, a, b):
        return a != a and b != b or fmt.bits(a) == fmt.bits(b)

    def fma_modes(self):
        """For a CPU with fused multiply-add. GCC has to be told not to use it. Clang does not, without options."""
        flags = pathlib.Path("/proc/cpuinfo").read_text() if platform.machine() == "x86_64" and pathlib.Path("/proc/cpuinfo").exists() else ""
        if " fma " not in flags or " avx2 " not in flags:
            return []
        clang = "clang" in run(*CC, "--version").stdout
        return [["-O3", *FMA, "-ffp-contract=off"]] + [["-O3", *FMA]] * clang

    def folded(self):
        """Operations on literals, which C compilers compute, against the model."""
        rnd = random.Random(self.options.seed)
        def number(f):  # as a literal that is the same number
            v = abs(rnd.choice(model.edges(f) + [f.of(rnd.getrandbits(30))] * 20))
            return "-" * rnd.randint(0, 1) + repr(v).replace("+", "") if v < model.INF else number(f)
        source, calls = "", []
        for i in range(400):
            f = rnd.choice([F32, F64])
            a, b, op = number(f), number(f), rnd.choice("+-*/")
            x, y = (f.round(Fraction(t), t.startswith("-")) for t in (a, b))
            source += f"fn f{i}() -> {f.name} {{ return {a} {op} {b}; }}\n"
            calls.append((f"f{i}", (), 0, f.arith(op, x, y), []))
        for i, v in enumerate(INTS):
            source += f"fn i{i}() -> F32 {{ return f32({v}); }}\nfn d{i}() -> F64 {{ return f64({v}); }}\n"
            calls += [(f"i{i}", (), 0, F32.convert(v), []), (f"d{i}", (), 0, F64.convert(v), [])]
        for i, v in enumerate(model.edges(F64)[:len(model.EDGES_64) - 1]):
            text = repr(v).replace("+", "")
            for name, rule in ("trunc", RULES["trunc"]), ("round_even", RULES["round_even"]):
                status, value = v8.result(rule, v)
                source += f"fn {name}{i}() -> Int {{ return {name}({text}); }}\n"
                calls.append((f"{name}{i}", (), status, value, []))
            source += f"fn n{i}() -> F32 {{ return f32(-{text}); }}\n"
            calls.append((f"n{i}", (), 0, F32.convert(-v), []))
        for i in range(0, len(calls), 250):  # a file has at most 256 functions
            part = calls[i:i + 250]
            names = {c[0] for c in part}
            self.table("".join(line + "\n" for line in source.splitlines() if re.match(r"fn (\w+)", line)[1] in names), part, "operations on literals")

    # ---------------------------------------------------------------- the C library

    def library(self):
        """Each function gives the bits that the one of C gives, for the edges and many other numbers."""
        names = [(n, 1) for n in LIBRARY] + [("pow", 2), ("copysign", 2)]
        source = "".join(f"fn {n}{f.name}(a: {f.name}{f', b: {f.name}' * (k - 1)}) -> {f.name} {{ return {n}(a{', b' * (k - 1)}); }}\n" for n, k in names for f in (F32, F64))
        source += "fn absF32(a: F32) -> F32 { return abs(a); }\nfn absF64(a: F64) -> F64 { return abs(a); }\n"
        self.generate(self.program({"lib": source}))
        out = ['#include "lib.h"\n#include <math.h>\n#include <stdio.h>\n#include <string.h>\n' + v8.FLOATS,
               "static uint64_t next(uint64_t *s) { *s ^= *s << 13; *s ^= *s >> 7; *s ^= *s << 17; return *s; }"]
        calls = []
        for f, c, u in (F32, "float", "uint32_t"), (F64, "double", "uint64_t"):
            out.append(f"static const {u} edges{f.name}[] = {{ {', '.join(v8.c_bits(f.name, v) for v in model.edges(f))} }};")
            of, size = f"f{f.name[1:]}_of", len(model.edges(f))
            # Any pattern, and numbers of a moderate size, for which most functions have a result.
            out.append(f"static {c} number{f.name}(int i, uint64_t *s) {{\n    if (i < {size}) return {of}(edges{f.name}[i]);\n    const uint64_t v = next(s);\n"
                       f"    return i % 3 == 0 ? {of}(({u})v) : ({c})((int64_t)(v >> 1) % 2000001 - 1000000) / ({c})(i % 2 ? 1000 : 20000);\n}}")
            for n, k in names + [("abs", 1)]:
                name = ("fabs" if n == "abs" else n) + "f" * (f is F32)
                loops = f"for (int i = 0; i < {size * size if k == 2 else 0} + 20000; i++)"
                a, b = (f"number{f.name}(i % {size}, &s)", f"number{f.name}(i / {size}, &s)") if k == 2 else (f"number{f.name}(i, &s)", "0")
                if k == 2:
                    a = f"(i < {size * size} ? {a} : number{f.name}(i, &s))"
                    b = f"(i < {size * size} ? {b} : number{f.name}(i + 1, &s))"
                out.append(f"static int {n}_{f.name}(void) {{\n    int bad = 0;\n    uint64_t s = 88172645463325252u;\n    {loops} {{\n        const {c} a = {a}, b = {b};\n        {c} r, w = {name}(a{', b' * (k - 1)});\n        (void)b;\n"
                           f"        if (ok_fn_{n}{f.name}(a{', b' * (k - 1)}, &r) != 0 || (w != w ? r == r : memcmp(&r, &w, sizeof r) != 0))\n            if (++bad < 5) printf(\"{name}(%a, %a) = %a, not %a\\n\", (double)a, (double)b, (double)r, (double)w);\n    }}\n    return bad;\n}}")
                calls.append(f"{n}_{f.name}()")
        out.append("int main(void) {\n    use_floats();\n    return (" + " + ".join(calls) + ") != 0;\n}\n")
        (self.tmp / "library.c").write_text("\n".join(out))
        for mode in self.modes + self.fma_modes():
            build(*C_FLAGS, *mode, "-I", self.tmp, "-o", self.tmp / "library", self.tmp / "library.c", self.compile_module("lib", mode, *WARNINGS))
            r = run(self.tmp / "library")
            check(r.returncode == 0 and not r.stderr, f"library {mode}: {r.returncode}\n{r.stdout[:3000]}{r.stderr[:3000]}")

    # ---------------------------------------------------------------- bits, the interface, the text

    def interface(self):
        """floats.c with v8floats.ok: the types in C, host functions, and the bits of every kind of number."""
        self.generate(HERE / "v8floats.ok")
        for mode in self.modes:
            build(*C_FLAGS, *mode, "-I", self.tmp, "-o", self.tmp / "floats", HERE / "floats.c", self.compile_module("v8floats", mode, *WARNINGS))
            r = run(self.tmp / "floats")
            check(r.returncode == 0 and not r.stdout and not r.stderr, f"floats.c {mode}: {r.returncode}\n{r.stdout[:3000]}{r.stderr[:3000]}")
        if shutil.which("c++"):
            (self.tmp / "floats.cc").write_text('#include "v8floats.h"\nint (*const f)(float, double, double *) = ok_fn_v8_mixed;\n')
            r = run("c++", "-std=c++11", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-c", "-o", self.tmp / "floats.cc.o", self.tmp / "floats.cc")
            check(r.returncode == 0, f"the header in C++\n{r.stderr}")

    def emitted(self, source, command="emit"):
        r = self.compiler(command, self.program({"text": source}))
        check(r.returncode == 0, f"{source}\n{r.stderr}")
        return r.stdout

    def compiled_text(self):
        for source, wanted in float_cases.TEXTS:
            text = self.emitted(source).split("*/\n", 2)[-1]  # without the signatures
            text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
            found = {n for n in float_cases.NEW_TEXT if n in text}
            check(found == set(wanted), f"in the C of {source}\n  want: {sorted(wanted)}\n  got:  {sorted(found)}")
        text = self.emitted("fn f(a: Int, x: F64) -> Int { return trunc(x) + f32_bits(f32_from_bits(a)) + (a >> a); }")
        for line in "#define OK_NARROW 4   /* value does not fit the buffer element, or is not the bits of an F32 */", "#define OK_CONVERT 9  /* float has no Int value */", "#define OK_SHIFT 10   /* shift count not in 0..63 */":
            check(f"\n{line}\n" in text, f"'{line}' is not in the C")
        check("return OK_OK" in (text := self.emitted("fn f() -> F64 { return 0." + "0" * 1000000 + "1e1000001; }")) and "*ok_out = 0x1p+0;" in text, "a literal that is nearly as long as a file")
        text = self.emitted("fn f(x: F32) -> F32 { return x; }")
        check("\n#ifdef __clang__\n#pragma STDC FP_CONTRACT OFF " in text, "the pragma for Clang")
        # One operation in each statement, in single precision.
        text = self.emitted("const K = 0.1;\nfn f(x: F32, y: F32) -> F32 { return (x + K) * -y - x / 3.0; }")
        lines = [line.strip() for line in text.splitlines() if "const float" in line]
        check(lines == ["const float ok_t1 = ok_v_x + 0x1.99999ap-4f;", "const float ok_t2 = -ok_v_y;", "const float ok_t3 = ok_t1 * ok_t2;", "const float ok_t4 = ok_v_x / 0x1.8p+1f;", "const float ok_t5 = ok_t3 - ok_t4;"],
              f"one operation in a statement: {lines}")
        # The ranges of the conversions: a sum of these is computed in 32 bits.
        text = self.emitted("fn f(x: F32) -> Int { return (f32_bits(x) & 0xFF) + round_sat(x, -9, 9); }")
        check("ok_add" not in text and "const int32_t ok_t4" in text, f"the ranges of conversions\n{text}")
        # The interface, and no command-line program for a function with floats.
        source = "record R { x: F32, y: F64 }\nhost fn h(ctx: Host, x: F32) -> F64;\nfn f(x: F32, y: F64, r: R) -> F32 { return x; }"
        text, header = self.emitted(source), self.emitted(source, "header")
        for line in "int ok_host_h(ok_host *ok_v_ctx, float ok_v_x, double *ok_out);", "int ok_fn_f(float ok_v_x, double ok_v_y, const ok_rec_R *ok_p_r, float *ok_out);", "    float f_x;", "    double f_y;", "/* fn f(x: F32, y: F64, r: R) -> F32 */":
            check(f"\n{line}\n" in text and f"\n{line}\n" in header, f"'{line}' is not in the C and the header\n{header}")
        check("#error" not in header.replace('#error "another', "") and "math.h" not in header, "guards in a header")
        for source, main in ("fn f(x: F32) -> Int { return 1; }", False), ("fn f(a: Int) -> F64 { return 1.0; }", False), ("fn f(a: Int) -> Int { return trunc(sqrt(f64(a))); }", True), ("fn g(x: F32) { }\nfn f(a: Int) -> Int { return a; }", True):
            check(("int main(" in self.emitted(source)) == main, f"the command-line program of {source}")
        check("only native code can pass and receive F32 and F64" in self.emitted("fn f(x: F32) { }"), "why there is no command-line program")
        for name, source, runs in ("main", "fn f(a: Int) -> Int { let x = f64(a); return trunc(x * x * x * x); }", [("3", (0, "81\n", "")), ("-9223372036854775808", (3, "", "runtime error: float has no Int value\n"))]), \
                                  ("bits", "fn f(a: Int) -> Int { return f32_bits(f32_from_bits(a)) + a; }", [("5", (0, "10\n", "")), ("4294967296", (3, "", "runtime error: value does not fit the buffer element, or is not the bits of an F32\n")),
                                                                                                               ("9223372036854775807", (3, "", "runtime error: value does not fit the buffer element, or is not the bits of an F32\n"))]):
            (self.tmp / "main.c").write_text(self.emitted(source))
            build(*C_FLAGS, "-O1", "-o", self.tmp / name, self.tmp / "main.c")
            for a, want in runs:
                r = run(self.tmp / name, a)
                check((r.returncode, r.stdout, r.stderr) == want, f"the command-line program with {a}: {r}")
        # A record named F32 is another interface than the type of that name.
        a, b = (re.search(r"#ifndef (OK_H_\w+)", self.emitted(s, "header"))[1] for s in ("record F32 { x: Int }\nfn f(x: F32) -> Int { return 1; }", "fn f(x: F32) -> Int { return 1; }\nrecord F32 { x: Int }"))
        check(a != b, "the include guards of two interfaces")

    def flags(self):
        """The C stops the C compiler with an option that changes results, as far as it can see it."""
        (self.tmp / "flags.c").write_text(self.emitted("fn f(x: F32) -> F32 { return x; }"))
        (self.tmp / "other.c").write_text(self.emitted("fn f(x: Int) -> Int { return x; }"))
        clang = "clang" in run(*CC, "--version").stdout
        refused = ["-ffast-math", "-Ofast", "-ffinite-math-only"] + [] if clang else \
            ["-ffast-math", "-Ofast", "-ffinite-math-only", "-funsafe-math-optimizations", "-freciprocal-math", "-fno-signed-zeros", "-frounding-math", "-fassociative-math -fno-signed-zeros -fno-trapping-math"]
        for flag in refused + ["", "-O3", "-ffp-contract=off", "-fno-math-errno", "-fno-trapping-math", "-Wundef"]:
            r = run(*CC, *C_FLAGS, "-Wno-deprecated", *flag.split(), "-fsyntax-only", self.tmp / "flags.c")
            check((r.returncode != 0 and "OkLang needs exact floats" in r.stderr) if flag in refused else r.returncode == 0, f"a file with floats and {flag}: {r.stderr[:500]}")
            r = run(*CC, *C_FLAGS, "-Wno-deprecated", *flag.split(), "-fsyntax-only", self.tmp / "other.c")
            check(r.returncode == 0, f"a file without floats and {flag}: {r.stderr[:500]}")
        if platform.machine() == "x86_64" and not clang:
            r = run(*CC, *C_FLAGS, "-mfpmath=387", "-fsyntax-only", self.tmp / "flags.c")
            check(r.returncode != 0 and "without extra precision" in r.stderr, f"extra precision: {r.stderr[:500]}")

    # ---------------------------------------------------------------- kernels

    def kernels(self):
        """The rows of kernels.c, for each way to compile."""
        self.generate(HERE / "kernels.ok")
        rows = {}
        for mode in self.modes + self.fma_modes():
            contract = [] if any(f.startswith("-ffp-contract") for f in mode) else ["-ffp-contract=off"]  # of the C to compare with
            build(*C_FLAGS, *mode, *contract, "-I", self.tmp, "-c", "-o", self.tmp / "kernels.host.o", HERE / "kernels.c")
            build(*mode, "-o", self.tmp / "kernels", self.tmp / "kernels.host.o", self.compile_module("kernels", mode, *WARNINGS))
            r = run(self.tmp / "kernels")
            check(r.returncode == 0 and not r.stderr and r.stdout, f"kernels.c {mode}: {r.returncode}\n{r.stdout[:3000]}{r.stderr[:3000]}")
            for name, compared, differ in re.findall(r"^(.*?): (\d+) values, (\d+) differ$", r.stdout, re.M):
                n, d, m = rows.get(name, (0, 0, 0))
                rows[name] = n + int(compared), d + int(differ), m + 1
        name = next(n for n in BUILDS if self.ok == self.tmp / n)
        for kernel, (compared, differ, modes) in rows.items():
            print(f"{name:9} {kernel:44} {compared:9} values in {modes} builds, {differ} differ")
        check(len(rows) >= 8, "kernels")

    def guide(self):
        """The examples of the guide with floats compile, and give what the guide says."""
        guide = (v8.ROOT / "GUIDE.md").read_text()
        blocks = [b for b in re.findall(r"^```\n(.*?)^```$", guide, re.M | re.S) if re.match(r"const |fn |record |// \w+\.ok: ", b) and re.search(r"\bF(32|64)\b", b)]
        check(len(blocks) >= 3, f"{len(blocks)} examples with floats in GUIDE.md")
        for i, text in enumerate(blocks):
            path = self.program({f"guide{i}": text}, f"guide{i}")
            self.generate(path)
            self.compile_module(path.stem, ["-O2"], *WARNINGS)

    def malformed(self):
        sources = [files["root"] for files, _, _ in float_cases.ERRORS if len(files) == 1] + [text for text, _ in float_cases.VALID + float_cases.TEXTS] + \
            [source for _, source, _ in float_cases.CALLS if isinstance(source, str)] * 4 + [(HERE / f"{name}.ok").read_text() for name in ("kernels", "v8floats")] * 4
        self.change(sources + [random_floats.FloatProgram(self.options.seed + i).source for i in range(self.options.rounds)] * 4)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--rounds", type=int, default=40)
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--kernels", action="store_true")
    options = parser.parse_args()
    options.old = None
    v7.programs.HostProgram = random_floats.FloatProgram  # for Tests.random()
    with tempfile.TemporaryDirectory(prefix="ok-test-") as tmp:
        tests = Tests(pathlib.Path(tmp), options)
        for name in BUILDS:
            tests.use(name)
            for step in [tests.kernels] if options.kernels else [tests.errors, tests.valid, tests.values, tests.literals, tests.vectors, tests.folded, tests.library, tests.interface,
                                                                 tests.compiled_text, tests.flags, tests.kernels, tests.guide]:
                step()
        if not options.kernels:
            tests.random()
            tests.malformed()
            print(f"{len(float_cases.ERRORS) + len(float_cases.V1_ERRORS)} programs that are refused")
    print(f"{base.failures} failed" if base.failures else "ok")
    return base.failures != 0


if __name__ == "__main__":
    sys.exit(main())
