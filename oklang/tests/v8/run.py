#!/usr/bin/env python3
"""Tests of what v0.8 adds, with src/ok.c: python3 tests/v8/run.py

  - programs that must be refused, with the position and the message (cases.py),
  - calls with their status, result and buffers (cases.py); every loop also with a preflight
    that is made to fail, so that both copies of it run,
  - the operators, computed by the function, by a constant, and with operands of known ranges,
    for numbers at every edge; the results are those of model.py,
  - what is in the C and in the header, and what is there only if the program needs it,
  - functions without a result and constants of modules, called from C (host.c),
  - what v0.7 refused for a missing feature, with the compiler of v0.7 (legacy.py),
  - random programs (random_programs.py), as one file and as modules,
  - all these programs with a few tokens or bytes changed (malformed.py).

Everything runs for both builds of the compiler, whose own code runs with AddressSanitizer and
UBSan, and for the C with sanitizers, -O2 and -O3, that of the optimized build also without the
builtin functions of the C compiler. Needs what ../records/run.py needs.

  --rounds N      number of random programs that run; 60 if omitted
  --seed N        seed of the first one
"""
import argparse
import concurrent.futures
import importlib.util
import os
import pathlib
import random
import re
import struct
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True  # no __pycache__ in the source tree
HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent.parent


def load(name, path):
    """A Python file as a module of that name: the tests have several run.py."""
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


v7 = load("v7_run", HERE.parent / "v7" / "run.py")  # it makes ../records, ../v7 and this directory importable
base, fuzz = v7.base, v7.fuzz
from run import BUILDS, CC, C_FLAGS, build, check, run
import cases
import float_model
import guarded
import legacy
import malformed
import model
import old
import random_programs

for _, modes in BUILDS.values():  # GCC's "undefined" does not have it
    for mode in modes:
        if any("undefined" in flag for flag in mode) and "-fsanitize=float-cast-overflow" not in mode:
            mode.append("-fsanitize=float-cast-overflow")

MIN, MAX = fuzz.MIN, fuzz.MAX
EDGES = [0, 1, -1, 2, 3, -3, 62, 63, 64, 255, 256, -256, 2**31 - 1, 2**31, -2**31, -2**31 - 1, 2**32 - 1, 2**32, 2**62, MAX, MIN, MIN + 1, 0x9E3779B97F4A7C15 - 2**64]
RULES = model.rules(fuzz.Trap, fuzz.OVERFLOW)


def result(f, *args):
    """(status, value) of a rule."""
    try:
        return 0, f(*args)
    except fuzz.Trap as t:
        return t.args[0], None


def c_int(v):
    return "INT64_MIN" if v == MIN else f"INT64_C({v})"


# ---------------------------------------------------------------- a C program that makes the calls of a table

FLOATS = """static float f32_of(uint32_t bits) { float x; memcpy(&x, &bits, sizeof x); return x; }
static double f64_of(uint64_t bits) { double x; memcpy(&x, &bits, sizeof x); return x; }
/* Whether x has these bits. A NaN can be any. */
static int same32(float x, uint32_t bits) { const float y = f32_of(bits); return y != y ? x != x : memcmp(&x, &y, sizeof x) == 0; }
static int same64(double x, uint64_t bits) { const double y = f64_of(bits); return y != y ? x != x : memcmp(&x, &y, sizeof x) == 0; }
static void use_floats(void) { (void)same32; (void)same64; }
"""
CHECK = """#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef const char *text;
static int failed;
static void check(int ok, const char *call, const char *what) {
    if (!ok) { printf("%s: wrong %s\\n", call, what); failed = 1; }
}
static uint8_t *buffer(const void *bytes, size_t n) { /* of the exact size, for AddressSanitizer */
    uint8_t *p = malloc(n);
    if (n && !p) exit(2);
    if (n) memcpy(p, bytes, n);
    return p;
}
""" + FLOATS


def c_bits(t, v):
    """The bits of a float, and whether t can hold it."""
    if t == "F64":
        return f"UINT64_C(0x{float_model.bits64(v):016x})"
    assert v != v or float_model.of32(float_model.bits32(v)) == v, v
    return f"UINT32_C(0x{float_model.bits32(v):08x})"


def c_bytes(b):
    return '"' + "".join(f"\\x{x:02x}" for x in b) + '"'


C_TYPES = {"F32": "float", "F64": "double"}
ELEMENTS = {"U8": ("uint8_t", "B"), "I8": ("int8_t", "b"), "U16": ("uint16_t", "H"), "I16": ("int16_t", "h"), "U32": ("uint32_t", "I"), "I32": ("int32_t", "i"),
            "U64": ("uint64_t", "Q"), "I64": ("int64_t", "q"), "F32": ("float", "f"), "F64": ("double", "d")}  # the type in C, and the one of struct


def memory(t, values):
    """The bytes of a buffer. An element of a U64 is the Int with the same 64 bits."""
    if isinstance(values, bytes):
        return values
    return struct.pack(f"<{len(values)}{ELEMENTS[t][1]}", *(v % 2**64 if t == "U64" else v for v in values))


def caller(header, calls):
    """calls: (function, arguments, status, result, what is in the buffers that can be written after the call)."""
    signatures = {m[1]: (re.findall(r"\w+: ((?:mut )?\w+(?:\[\])?)", m[2]), m[3]) for m in re.finditer(r"^/\* fn (\w+)\((.*?)\)(?: -> (\w+))? \*/$", header, re.M)}
    out = ['#include "table.h"', CHECK]
    for n, (name, args, status, value, after) in enumerate(calls):
        types, ret = signatures[name]
        assert len(types) == len(args), (name, args)
        label = '"' + f"{name}{args}"[:200].replace("\\", "\\\\").replace('"', "'") + '"'
        out.append(f"static void call{n}(void) {{")
        passed, end = [], []
        for i, (t, v) in enumerate(zip(types, args)):
            m = re.fullmatch(r"(mut )?(\w+)\[\]|(Bytes)|(Samples)", t)
            if m:
                elem, writable = m[2] or ("U8" if m[3] else "I16"), not m[2] or bool(m[1])
                c = ("" if writable else "const ") + ELEMENTS[elem][0]
                if v == cases.NULL or isinstance(v, cases.Part):
                    passed.append("NULL, 0" if v == cases.NULL else f"({c} *)(void *)b{v.of} + {v.start}, {v.length}")
                    continue
                data = memory(elem, v)
                out.append(f"    uint8_t *b{i} = buffer({c_bytes(data)}, {len(data)});")
                passed.append(f"({c} *)(void *)b{i}, {len(v)}")
                want = memory(elem, after.pop(0)) if after and writable else data
                assert len(want) == len(data), (name, args)
                end.append(f"    check(memcmp(b{i} ? b{i} : (const void *)\"\", {c_bytes(want)}, {len(data)}) == 0, {label}, \"bytes\");\n    free(b{i});")
            else:
                passed.append({"Int": c_int, "Host": lambda v: "(ok_host *)(void *)&failed", "Bool": lambda v: "true" if v else "false", "Text": lambda v: random_programs.quoted(v, True),
                               "F32": lambda v: f"f32_of({c_bits(t, v)})", "F64": lambda v: f"f64_of({c_bits(t, v)})"}[t](v))
        if ret:
            out.append(f"    {C_TYPES.get(ret) or random_programs.NewProgram.c_type(ret)} out, before;\n    memset(&out, 0x5a, sizeof out);\n    memcpy(&before, &out, sizeof out);")
            passed.append("&out")
        out.append(f"    check(ok_fn_{name}({', '.join(passed)}) == {status}, {label}, \"status\");")
        if ret and status:
            out.append(f"    check(memcmp(&out, &before, sizeof out) == 0, {label}, \"result after an error\");")
        elif ret == "Text":
            out.append(f"    if (!failed) check(strcmp(out, {random_programs.quoted(value, True)}) == 0, {label}, \"result\");")
        elif ret in C_TYPES:
            out.append(f"    if (!failed) check(same{ret[1:]}(out, {c_bits(ret, value)}), {label}, \"result\");")
        elif ret:
            out.append(f"    if (!failed) check(out == {c_int(value) if ret == 'Int' else str(value).lower()}, {label}, \"result\");")
        out += end + ["}"]
    out += ["int main(void) {\n    (void)buffer;\n    use_floats();"] + [f"    call{n}();" for n in range(len(calls))] + ["    return failed;\n}"]
    return "\n".join(out) + "\n"


class Tests(v7.Tests):
    def errors(self):
        for files, at, message in cases.ERRORS:
            self.refused(self.program(files), at, message, files)
        for source, at, message in cases.V1_ERRORS:
            self.refused(self.program({"root": source}), at, message, source, ("check-v1", "emit-v1"))

    def valid(self):
        for source, signature in cases.VALID:
            path = self.program({"valid": source})
            r = self.compiler("check", path)
            check((r.returncode, r.stdout, r.stderr) == (0, signature + "\n", ""), f"check: {source!r}\n  {r.stdout}{r.stderr}")
            if r.returncode == 0:
                self.generate(path)
                self.compile_module("valid", ["-O1"])

    def legacy(self):
        """What v0.7 says, and what this version says instead."""
        old.write(7, self.tmp / "ok-v7.c")
        name = next(n for n in BUILDS if self.ok == self.tmp / n)
        build("-std=c11", "-O1", *BUILDS[name][0], "-o", self.tmp / "v7", self.tmp / "ok-v7.c")
        now, self.ok = self.ok, self.tmp / "v7"
        for files, at, message, _ in legacy.ERRORS:
            self.refused(self.program(files), at, message, files)
        self.ok = now
        for files, _, _, today in legacy.ERRORS:
            path = self.program(files)
            if today:
                self.refused(path, *today, files)
                continue
            for command in v7.COMMANDS:
                r = self.compiler(command, path)
                check(r.returncode == 0 and r.stdout and not r.stderr, f"{command}: valid since v0.8: {files}\n{r.stderr}")

    def table(self, source, calls, about, twin=True):
        """Makes the calls in all modes, and once more without the copies of loops that a preflight allows."""
        path = self.program({"table": source} if isinstance(source, str) else source)
        text = self.generate(path).read_text()
        (self.tmp / "table.c").write_text(caller((self.tmp / "table.h").read_text(), calls))
        check(not guarded.raw_arithmetic(text), f"{about}: arithmetic with an int32_t as it is: {guarded.raw_arithmetic(text)[:3]}")
        texts = [text] + [guarded.without_fast(text)] * (twin and " bool ok_f" in text) + [guarded.not_narrow(text)] * (twin and " bool ok_w" in text)
        for mode in self.modes:
            build(*C_FLAGS, *mode, "-I", self.tmp, "-c", "-o", self.tmp / "table.calls.o", self.tmp / "table.c")
            for i, t in enumerate(texts):
                (self.tmp / "table.gen.c").write_text(guarded.counting(guarded.guarded(t)[0]) if any("sanitize" in flag for flag in mode) else t)
                build(*mode, "-o", self.tmp / "table", self.tmp / "table.calls.o", self.compile_module("table", mode))
                r = run(self.tmp / "table")
                check(r.returncode == 0 and not r.stdout and not r.stderr, f"{about} {mode}{['', ' without fast copies', ' without narrow copies'][i]}: {r.returncode}\n{r.stdout[:3000]}{r.stderr[:3000]}")
        return len(texts) > 1

    def values(self, table=cases.CALLS):
        count, traps = 0, 0
        for about, source, calls in table:
            full = []
            for name, args, want, *after in calls:
                status, value = (want.status, None) if isinstance(want, cases.Status) else (0, want)
                full.append((name, args, status, value, list(after)))
            self.table(source, full, about)
            count += len(calls)
            traps += sum(c[2] != 0 for c in full)
        print(f"{next(n for n in BUILDS if self.ok == self.tmp / n)}: {len(table)} programs, {count} calls, {traps} with a runtime error")

    def operators(self):
        """Every operator with operands of every range, at every edge. One C function has 23 * 23 calls."""
        forms = {"a": lambda v: v, "clamp(a, 0, 255)": lambda v: max(0, min(v, 255)), "clamp(a, -300, 300)": lambda v: max(-300, min(v, 300)), "clamp(a, -300, 3)": lambda v: max(-300, min(v, 3)),
                 "clamp(a, -2147483648, 2147483647)": lambda v: max(-2**31, min(v, 2**31 - 1)), "clamp(a, 0, 0xFFFFFFFF)": lambda v: max(0, min(v, 2**32 - 1)),
                 "(-1)": lambda v: -1, "0x3F": lambda v: 63, "60": lambda v: 60, "0xFFFFFFFF": lambda v: 2**32 - 1}
        small = {k: f for k, f in forms.items() if k != "a"}
        functions = []
        for left, f in forms.items():
            for right, g in (forms if left == "a" else {"a": forms["a"], "clamp(a, 0, 63)": lambda v: max(0, min(v, 63)), **small}).items():
                for op in model.BITS:
                    # The result goes on: into a sum, which is computed in 32 bits if everything is known to fit, and into a comparison.
                    functions.append((f"let r = {left} {op} {right.replace('a,', 'b,') if right != 'a' else 'b'}; return if r < 5 then r else r - 1;",
                                      lambda a, b, f=f, g=g, op=op: (lambda r: r if r < 5 else r - 1)(RULES["bits"](op, f(a), g(b)))))
        for name in "wrap_add", "wrap_mul":
            for left, f in forms.items():
                functions.append((f"return {name}({left}, b);", lambda a, b, f=f, name=name: RULES[name](f(a), b)))
        for left, f in forms.items():
            functions.append((f"return (~{left}) ^ b;", lambda a, b, f=f: RULES["bits"]("^", RULES["flip"](f(a)), b)))
        rows = [[result(g, a, b) for a in EDGES for b in EDGES] for _, g in functions]
        for i in range(0, len(functions), 200):
            self.operator_file(functions[i:i + 200], rows[i:i + 200])
        if self.modes is BUILDS["default"][1]:
            print(f"{len(functions)} functions with operators, {len(functions) * len(EDGES) ** 2} calls, "
                  f"{sum(s != 0 for row in rows for s, _ in row)} with a runtime error")

    def operator_file(self, functions, rows, form="fn op{i}(a: Int, b: Int) -> Int {{ {text} }}\n"):
        source = "".join(form.format(i=i, text=text) for i, (text, _) in enumerate(functions))
        path = self.program({"ops": source})
        text = self.generate(path).read_text()
        (self.tmp / "ops.c").write_text('#include "ops.h"\n#include <stdio.h>\n'
            f"static const int64_t edges[] = {{ {', '.join(map(c_int, EDGES))} }};\n"
            f"static const struct {{ int status; int64_t value; }} want[][{len(EDGES) ** 2}] = {{\n"
            + ",\n".join("{ " + ", ".join(f"{{ {s}, {c_int(v if s == 0 else 77)} }}" for s, v in row) + " }" for row in rows) + " };\n"
            f"static int (*const fns[])(int64_t, int64_t, int64_t *) = {{ {', '.join(f'ok_fn_op{i}' for i in range(len(functions)))} }};\n"
            "int main(void) {\n    int bad = 0;\n"
            f"    for (int f = 0; f < {len(functions)}; f++)\n        for (int i = 0; i < {len(EDGES) ** 2}; i++) {{\n            int64_t r = 77;\n"
            f"            const int64_t a = edges[i / {len(EDGES)}], b = edges[i % {len(EDGES)}];\n            const int status = fns[f](a, b, &r);\n"
            "            if ((status != want[f][i].status || r != want[f][i].value) && ++bad < 20)\n"
            '                printf("f%d(%lld, %lld): %d, %lld; want %d, %lld\\n", f, (long long)a, (long long)b, status, (long long)r, want[f][i].status, (long long)want[f][i].value);\n'
            "        }\n    return bad != 0;\n}\n")
        for mode in self.modes:
            build(*C_FLAGS, *mode, "-I", self.tmp, "-o", self.tmp / "ops", self.tmp / "ops.c", self.compile_module("ops", mode))
            r = run(self.tmp / "ops")
            check(r.returncode == 0 and not r.stdout and not r.stderr, f"operators {mode}: {r.returncode}\n{r.stdout[:3000]}{r.stderr[:3000]}\n{source[:300]}")
        return text

    def constants(self):
        """A constant is what the same operators give in a function, or an error where the function stops."""
        def number(v):
            return str(v) if v >= 0 else f"({v})"
        good, calls, bad = [], [], []
        for op in (*model.BITS, "+", "-", "*", "/", "%", "wrap_add", "wrap_mul"):
            for a in EDGES:
                for b in EDGES:
                    rule = (lambda a, b: RULES["bits"](op, a, b)) if op in model.BITS else RULES[op] if op in RULES else lambda a, b: fuzz.arith(op, a, b)
                    status, value = result(rule, a, b)
                    text = f"{op}({a}, {b})" if op in RULES else f"{number(a)} {op} {number(b)}"
                    if status == 0:
                        good.append((text, value))
                    else:
                        bad.append((text, status))
        for chunk in range(0, len(good), 1000):
            part = good[chunk:chunk + 1000]
            source = "".join(f"const K{i} = {text};\n" for i, (text, _) in enumerate(part)) + "fn wrong() -> Int {\n" + \
                "".join(f"    if K{i} != {number(v)} {{ return {i}; }}\n" for i, (_, v) in enumerate(part)) + "    return -1;\n}\n"
            self.table(source, [("wrong", (), 0, -1, [])], "constants")
        messages = {fuzz.OVERFLOW: "Int overflow in a constant", fuzz.DIV_ZERO: "division by zero in a constant", model.SHIFT: "the shift count in a constant is"}
        # One of each kind at every place in an expression, and a part of the others.
        for i, (text, status) in enumerate(bad):
            if i % 7 == 0:
                path = self.program({"bad": f"const K = 1 + ({text});\nfn f() -> Int {{ return 1; }}"})
                r = self.compiler("check", path)
                check(r.returncode == 1 and f"bad.ok:1:" in r.stderr and messages[status] in r.stderr, f"constant {text}: {r.stderr}")

    def compiled_text(self):
        """What is in the C, and what is not."""
        def emitted(source, command="emit"):
            r = self.compiler(command, self.program({"text": source}))
            check(r.returncode == 0, f"{source}\n{r.stderr}")
            return r.stdout
        new = "ok_signed", "ok_shl", "ok_shr", "ok_shift_down", "OK_SHIFT", "without a result", "no result"
        for source, wanted in cases.TEXTS:
            text = emitted(source)
            found = {n for n in new if n in text}
            check(found == set(wanted), f"in the C of {source}\n  want: {sorted(wanted)}\n  got:  {sorted(found)}")
        check("#define OK_SHIFT 10   /* shift count not in 0..63 */\n" in emitted("fn f(a: Int) -> Int { return 1 << a; }"), "the status OK_SHIFT")
        text = emitted("const LIMIT = 77;\nconst NAME = \"abc\";\nfn f(a: Int) -> Bool { let t = NAME; return a < LIMIT; }")
        check("LIMIT" not in text and "NAME" not in text and "INT64_C(77)" in text and '"abc"' in text, "constants are values in the C")
        # In the fast copy, an index with a constant mask needs no check.
        text = emitted("fn f(b: Bytes, n: Int) -> Int { for i in 0..n { b[i & 63] = b[(i >> 3) & 7]; } return n; }")
        fast = text[text.index("if (ok_f", text.index("bool ok_f") + 100):]
        fast = fast[fast.index("for ("):fast.index("} else {")]
        check("INT64_C(63) < ok_n_b" in text and "INT64_C(7) < ok_n_b" in text and "ok_get" not in fast and "ok_put" not in fast, f"masks in a fast copy\n{text}")
        # The interface
        source = "record R { x: Int }\nhost fn h(ctx: Host);\nhost fn g(ctx: Host, r: R, t: Text);\nfn n() { }\nfn f(ctx: Host, b: Bytes, r: R) { h(ctx); g(ctx, r, \"\"); }"
        text, header = emitted(source), emitted(source, "header")
        for line in "int ok_fn_n(void);", "int ok_fn_f(ok_host *ok_v_ctx, uint8_t *ok_v_b, int64_t ok_n_b, const ok_rec_R *ok_p_r);", "int ok_host_h(ok_host *ok_v_ctx);", \
                    "int ok_host_g(ok_host *ok_v_ctx, const ok_rec_R *ok_p_r, const char *ok_v_t);", "/* fn n() */", "/* host fn g(ctx: Host, r: R, t: Text) */":
            check(f"\n{line}\n" in text and f"\n{line}\n" in header, f"'{line}' is not in the C and the header\n{header}")
        check(emitted(source, "check") == "fn f(ctx: Host, b: Bytes, r: R)\n", "the signature of a function without a result")
        check(header.count("without a result") == 2, "the notes in a header")
        # The command-line program is that of the last function, if it has a result.
        check("int main(" not in emitted("fn g() -> Int { return 1; }\nfn f() { }"), "a main without a result")
        text = emitted("fn g() { }\nfn f(a: Int) -> Int { g(); return a << a; }")
        (self.tmp / "main.c").write_text(text)
        build(*C_FLAGS, "-O1", "-o", self.tmp / "main", self.tmp / "main.c")
        for a, want in ("3", (0, "24\n", "")), ("64", (3, "", "runtime error: shift count not in 0..63\n")), ("62", (3, "", "runtime error: Int overflow\n")):
            r = run(self.tmp / "main", a)
            check((r.returncode, r.stdout, r.stderr) == want, f"the command-line program with {a}: {r}")

    def interface(self):
        """host.c with v8app.ok and its module, and bits.ok, which is also in the guide."""
        self.generate(HERE / "v8app.ok")
        for mode in self.modes:
            build(*C_FLAGS, *mode, "-I", self.tmp, "-o", self.tmp / "host", HERE / "host.c", self.compile_module("v8app", mode))
            r = run(self.tmp / "host")
            check(r.returncode == 0 and not r.stdout and not r.stderr, f"host.c {mode}: {r.returncode}\n{r.stdout[:3000]}{r.stderr[:3000]}")
        source = (HERE / "bits.ok").read_text()
        check(f"```\n{source}```\n" in (ROOT / "GUIDE.md").read_text(), "bits.ok is not in GUIDE.md as it is")
        def word(v):
            return v % 2**32
        words = [0, 1, 2, 0x7FFFFFFF, 0x80000000, 0x9E3779B1, 0xFFFFFFFE, 0xFFFFFFFF]
        calls = [("rotate_left32", (v, n), 0, word(v << n | v >> (32 - n)), []) for v in words for n in (0, 1, 7, 16, 31)]
        calls += [("add32", (a, b), 0, word(a + b), []) for a in words for b in words]
        calls += [("multiply32", (a, b), 0, word(a * b), []) for a in words for b in words]
        calls += [("join64", (a, b), 0, model.signed(a << 32 | b), []) for a in words for b in words]
        calls += [("shift_right64", (a, n), 0, model.signed(a % 2**64 >> n), []) for a in EDGES for n in (0, 1, 2, 31, 32, 62, 63)]
        self.table(source, calls, "bits.ok")

    def limits(self):
        """Every limit, and one more."""
        f = "fn f() -> Int { return 1; }\n"
        def many(n, prefix="K"):
            return "".join(f"const {prefix}{i} = {i};\n" for i in range(n))
        check(self.compiler("check", self.program({"root": many(1024) + f})).returncode == 0, "1024 constants in a file")
        self.refused(self.program({"root": many(1025) + f}), "1025:1", "more than 1024 constants", "1025 constants")
        modules = {f"m{m}": many(1024, "ABCD"[m]) for m in range(4)}
        root = "".join(f"use m{m};\n" for m in range(4))
        r = self.compiler("check", self.program({"root": root + f, **modules}))
        check(r.returncode == 0, f"4096 constants\n{r.stderr}")
        self.refused(self.program({"root": root + "const K = 1;\n" + f, **modules}), "5:1", "more than 4096 constants in the program", "4097 constants")
        # 100 levels, of what is new
        for n, ok in (49, True), (50, False):  # each ~( ... ) is two levels, and the function one
            r = self.compiler("check", self.program({"root": f"fn f(a: Int) -> Int {{ return {'~(' * n}a{')' * n}; }}"}))
            check((r.returncode == 0) == ok and (ok or "nesting is deeper than 100 levels" in r.stderr), f"{n} times ~(\n{r.stderr}")
        for n, ok in (100, True), (101, False):
            r = self.compiler("check", self.program({"root": f"fn f(a: Int) -> Int {{ return a{' | a' * n}; }}\nconst K = 1{' ^ 1' * n};"}))
            check((r.returncode == 0) == ok and (ok or "expression nests more than 100 operations" in r.stderr), f"{n} times |\n{r.stderr}")
        check(self.compiler("check", self.program({"root": "const K = 1" + " + 1" * 100 + ";\nconst L = K" + " + K" * 100 + ";\n" + f})).returncode == 0, "a constant of a constant")
        # Long and unfinished text does not take long. Each of these would, if the search for a ")" started again and again.
        for text in "f(" * 400000, "f();" * 200000, "while (" * 100000, "f(\"" * 200000, "f(//" * 200000 + "\n", "drop f(" * 100000:
            r = self.compiler("check", self.program({"root": "fn g() { " + text}))
            check(r.returncode == 1 and r.stderr.count("\n") == 1, f"{text[:20]}...: {r.returncode} {r.stderr[:300]}")

    def guide(self):
        """Every block of the guide that is marked as v0.8 is in a program that compiles."""
        guide = (ROOT / "GUIDE.md").read_text()
        blocks = [b for b in re.findall(r"^```\n(.*?)^```$", guide, re.M | re.S) if re.match(r"const |fn |// \w+\.ok: ", b)]
        news = [b for b in blocks if re.search(r"^const |<<|\bbreak;|\bdrop |^fn \w+\([^)]*\) \{", b, re.M)]
        check(len(news) >= 3, f"{len(news)} examples of v0.8 in GUIDE.md")
        for i, text in enumerate(news):
            path = self.program({f"guide{i}": text}, f"guide{i}")
            self.generate(path)
            self.compile_module(path.stem, ["-O2"])


    def malformed(self):
        sources = [files["root"] for files, _, _ in cases.ERRORS if len(files) == 1] + [text for text, _ in cases.VALID + cases.TEXTS] + \
            [source for _, source, _ in cases.CALLS if isinstance(source, str)] * 4 + [(HERE / f"{name}.ok").read_text() for name in ("bits", "v8bits")] * 4
        self.change(sources + [random_programs.NewProgram(self.options.seed + i).source for i in range(self.options.rounds)] * 4)

    def change(self, sources):
        """Every changed program has an answer: an error, or C that compiles. Both builds give the same one."""
        rnd = random.Random(self.options.seed)
        with concurrent.futures.ThreadPoolExecutor(min(8, os.cpu_count() or 1)) as pool:
            valid = sum(pool.map(self.answer, range(len(sources)), [malformed.changed(s.encode(), rnd) for s in sources]))
        print(f"{len(sources)} changed programs, {valid} of them valid")
        check(0 < valid < len(sources) / 2, "changed programs that are valid")

    def is_complete(self, source):
        """Whether the C of a valid program compiles by itself."""
        return True

    def answer(self, i, source):
        path = self.tmp / f"changed{i}.ok"
        path.write_bytes(source)
        answers = {}
        for name in BUILDS:
            for command in v7.COMMANDS:
                r = subprocess.run([self.tmp / name, command, path], capture_output=True, timeout=300, env=dict(os.environ, LC_ALL="C", ASAN_OPTIONS="detect_leaks=0"))
                answers[name, command] = r.returncode, r.stdout if command != "emit" else b"", r.stderr
                if command == "emit" and r.returncode == 0 and self.is_complete(source):
                    path.with_suffix(".c").write_bytes(r.stdout)
                    c = run(*CC, *C_FLAGS, "-Wno-tautological-compare", "-Wno-self-assign", "-Wno-unknown-warning-option", "-fsyntax-only", path.with_suffix(".c"))
                    check(c.returncode == 0, f"the C of a changed program, {name}:\n{source.decode('latin-1')}\n{c.stderr[:2000]}")
        status, _, error = answers["default", "check"]
        check(status in (0, 1) and (status == 0) == (error == b"") and (status == 0 or re.fullmatch(rb"[^\n]*:\d+:\d+: error: [^\n]*\n", error)), f"{source!r}\n{status} {error[:2000]!r}")
        for (name, command), a in answers.items():
            check((a[0], a[2]) == (status, error) and a[1] == answers["default", command][1], f"{name} {command} does not agree with check: {source!r}\n{a[0]} {a[2][:2000]!r}")
        return status == 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--rounds", type=int, default=60)
    parser.add_argument("--seed", type=int, default=1)
    options = parser.parse_args()
    options.old = None
    v7.programs.HostProgram = random_programs.NewProgram  # for Tests.random()
    with tempfile.TemporaryDirectory(prefix="ok-test-") as tmp:
        tests = Tests(pathlib.Path(tmp), options)
        for name in BUILDS:
            tests.use(name)
            for step in tests.errors, tests.valid, tests.legacy, tests.values, tests.operators, tests.constants, tests.compiled_text, tests.interface, tests.limits, tests.guide:
                step()
        tests.random()
        tests.malformed()
        print(f"{len(cases.ERRORS) + len(cases.V1_ERRORS)} programs that are refused, and {len(legacy.ERRORS)} that v0.7 refused")
    print(f"{base.failures} failed" if base.failures else "ok")
    return base.failures != 0


if __name__ == "__main__":
    sys.exit(main())
