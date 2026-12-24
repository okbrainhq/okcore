#!/usr/bin/env python3
"""Tests of loops in a loop, whose preflights are partly made before the loop around: python3 tests/v8/hoist.py

The reference is src/ok.c built with OKLANG_PREFLIGHT=1, which puts nothing before a loop around, and with 0, which has no
preflight and one copy of each loop. (A preflight that is only made to fail still runs what is before the loop around.)

  - programs that were wrong, with what they must give,
  - every loop around x every start x every end, with every kind of index, and names that change before or after the inner loop.
    Status, result, and all memory must be those of both references, with sanitizers and without,
  - which tests are where in the C of these, so that each combination really is there,
  - comparisons of a number of 32 bits with one that is not: no warning from the C compiler, and no cast that comes too late.

  --seed N        seed of the numbers in the calls
"""
import argparse
import collections
import concurrent.futures
import os
import pathlib
import random
import re
import sys
import tempfile

sys.dont_write_bytecode = True  # no __pycache__ in the source tree
import buffers  # it makes the other directories importable
import cases
v8, base = buffers.v8, buffers.base
from run import BUILDS, C_FLAGS, SANITIZE, build, check, run
import guarded

MIN, MAX, MIN32, MAX32 = buffers.MIN, buffers.MAX, -2**31, 2**31 - 1
fit, wrap = buffers.fit, v8.model.signed


def expected(rule, *args):
    """(status, result) of a rule, which changes the lists that it gets. A result is only there without an error."""
    try:
        return 0, rule(*args)
    except buffers.fuzz.Trap as trap:
        return trap.args[0], None


def at(x, i, v=None):
    if not 0 <= i < len(x):
        raise buffers.fuzz.Trap(3)
    if v is not None:
        x[i] = v
    return x[i]


def pairs(count, start, end, index, skip=-1, v=12):
    """for i in 0..count { if i == skip { continue; } for j in start..end { x[index] = v; } } return 9;"""
    def rule(x):
        for i in range(count):
            for j in range(start, end) if i != skip else ():
                at(x, index(i, j), v)
        return 9
    return rule


class Tests(buffers.Tests):
    def use(self, name):
        super().use(name)
        self.references = []
        for level in 1, 0:
            path = self.tmp / f"{name}-{level}"
            if not path.exists():
                build(*C_FLAGS, *SANITIZE, *BUILDS[name][0], f"-DOKLANG_PREFLIGHT={level}", "-o", path, v8.ROOT / "src" / "ok.c")
            self.references.append(path)

    # ---------------------------------------------------------------- what was wrong

    def programs(self):
        """The source, and calls with their arguments, status, result and memory."""
        # The guard of a preflight is there if something is computed with it, and only then.
        for index, rule in ("i * i + j", lambda i, j: i * i + j), ("i * i * i + j", lambda i, j: i ** 3 + j), ("(i * 7) % 3 + j", lambda i, j: i * 7 % 3 + j), ("i + j", lambda i, j: i + j), ("j", lambda i, j: j):
            source = f"""fn probe(x: mut I32[]) {{ for i in 0..2 {{ for j in 0..12 {{ x[{index}] = 12; }} }} }}
fn skip(x: mut I32[], k: Int) {{ for i in 0..2 {{ if i == k {{ continue; }} for j in 0..12 {{ x[{index}] = 12; }} }} }}
fn stop(x: mut I32[], k: Int) {{ for i in 0..2 {{ if i == k {{ break; }} for j in 0..12 {{ x[{index}] = 12; }} }} }}
fn upto(x: mut I32[], n: Int) -> Int {{ for i in 0..2 {{ for j in 0..n {{ x[{index}] = 12; }} }} return 9; }}
fn more(x: mut I32[], y: I32[], a: Int) -> Int {{ for i in 0..2 {{ for j in 0..12 {{ x[{index}] = y[a + j] + y[a * 2 + j]; }} }} return 9; }}
"""
            calls = []
            for n in 13, 12, 14, 11, 0:
                def call(name, rule, *args, result=None):
                    x = [5] * n
                    status, value = expected(rule, x)
                    calls.append((name, ([5] * n, *args), status, value if result and status == 0 else None, [x]))
                call("probe", pairs(2, 0, 12, rule))
                for k in 0, 1, 2:
                    call("skip", pairs(2, 0, 12, rule, k), k)
                    call("stop", pairs(min(k, 2), 0, 12, rule), k)
                for m in 0, 1, 12, 13, -1, MIN, MAX:
                    call("upto", pairs(2, 0, m if m < 100 else 100, rule), m, result=True)
                y = list(range(30, 42))
                for a in 0, 1, -1, MAX, MIN:
                    def more(x):
                        for i in range(2):
                            for j in range(12):
                                at(x, rule(i, j), at(y, fit(a + j)) + at(y, fit(fit(a * 2) + j)))
                        return 9
                    call("more", more, y, a, result=True)
            yield f"the guard of x[{index}]", source, calls
        # The end of a loop, minus 1, for a name that is an int32_t in C: before the loop around, which may have no pass
        for text, start, end in ("a..stop", None, "z"), ("start..b", "z", None), ("start..stop", "z", "z"), ("-2147483649..stop", MIN32 - 1, "z"), ("start..4294967296", "z", 2**32), ("start..2147483648", "z", 2**31), \
                ("-2147483648..stop", MIN32, "z"), ("start..-2147483648", "z", MIN32), ("0..stop", 0, "z"), ("start..n", "z", "n"):
            first, last = text.split("..")
            source = f"""fn probe(x: mut I32[], n: Int, a: Int, b: Int, z: I32[]) -> Int {{
    let start = z[0]; let stop = z[1];
    for i in 0..2 {{ for j in {text} {{ x[j - a] = 12; }} }}
    return 9;
}}
fn passes(h: Host, x: mut I32[], n: Int, a: Int, b: Int, z: I32[]) -> Int {{
    let start = z[0]; let stop = z[1]; var k = n;
    while k > 0 {{ for j in {text} {{ x[j - a] = 12; }} k = k - 1; }}
    return 9;
}}
fn left(h: Host, x: mut I32[], n: Int, a: Int, b: Int, z: I32[], s: Int) -> Int {{
    let start = z[0]; let stop = z[1]; var k = n;
    while k > 0 {{ k = k - 1; if k == s {{ continue; }} if k == s - 5 {{ break; }} for j in {text} {{ x[j - a] = 12; }} }}
    return 9;
}}
"""
            calls = []
            for z in [MIN32, MIN32], [MIN32, MIN32 + 1], [MIN32 + 1, MIN32], [0, 0], [0, 3], [3, 0], [-5, MAX32], [MAX32, MAX32], [MAX32, MIN32], [MIN32, MAX32]:
                for n in 0, 1, 3:
                    for a in sorted({MIN32 - 1, z[0], MIN, MIN + 1, MAX}):
                        for b in sorted({MIN, MIN32, z[0] + 2, MAX}) if last == "b" else [0]:
                            numbers = {None: a, "z": z[0]}, {None: b, "z": z[1], "n": n}
                            lo, hi = (name if isinstance(name, int) else values[name] for name, values in zip((start, end), numbers))
                            hi = min(hi, lo + 9)  # x has fewer elements
                            for size in 1, 4:
                                def call(name, rule, *more, host=True):
                                    x = [5] * size
                                    status, value = expected(rule, x)
                                    calls.append((name, (*[0] * host, [5] * size, n, a, b, z, *more), status, value, [x]))
                                if n == 0:
                                    call("probe", pairs(2, lo, hi, lambda i, j: fit(j - a)), host=False)
                                call("passes", pairs(n, lo, hi, lambda i, j: fit(j - a)))
                                if n == 3 and size == 4:
                                    call("left", pairs(n, lo, hi, lambda i, j: fit(j - a), 1), 1)
                                    call("left", pairs(0, lo, hi, lambda i, j: fit(j - a)), 7)
            yield f"{text} before the loop around", source, calls

    def wrong(self):
        count = 0
        for about, source, calls in self.programs():
            self.table(source, calls, about)
            count += len(calls)
        # The length of a slice from the first element on is its end, which can be an int32_t too.
        source = """const T: U8[1] = [0];
fn probe() -> Bool { return len(T[0..(0 + 0)]) <= -2147483649; }
fn below(b: U8[], z: I32[]) -> Bool { let n = z[0]; return 4294967296 > len(b[0..n]); }
fn store(b: U8[], u: mut U32[], z: I32[]) { let n = z[0]; u[0] = len(b[0..n]); fill(u[1..2], len(b[0..n])); }
fn bits(b: U8[], z: I32[]) -> F32 { let n = z[0]; return f32_from_bits(len(b[0..n])); }
fn loop(b: U8[], u: mut U32[], z: I32[], m: Int) -> Int { let n = z[0]; for i in 0..m { for j in 0..9 { u[j] = len(b[0..n]); } } return len(b[0..n]) - 1; }
"""
        self.table(source, [("probe", (), 0, False, []), ("below", (b"abc", [3]), 0, True, []), ("below", (b"abc", [4]), 3, None, []), ("below", (b"abc", [MIN32]), 3, None, []), ("store", (b"abc", [9, 9], [2]), 0, None, [[2, 2]]),
                            ("bits", (b"abc", [0]), 0, 0.0, []), ("loop", (b"abc", [7] * 9, [3], 2), 0, 2, [[3] * 9]), ("loop", (b"abc", [7] * 9, [4], 2), 3, None, [])], "the length of a slice")
        # A length that does not fit in 32 bits next to an int32_t, and a loop from something to itself, whose test goes before the loop around. All of that is
        # right, and would be a warning of both C compilers.
        source = """fn test(z: I32[], b: U8[]) -> Bool { let x = z[0]; return x < len(b[0..2147483648]); }
fn rev(z: I32[], b: U8[]) -> Bool { let x = z[0]; return len(b[0..4294967296]) <= x; }
fn self(x: mut I32[], a: Int) { for i in 0..2 { for j in a..a { x[i * i + j] = 12; } } }
fn lengths(x: mut I32[]) { for i in 0..2 { for j in len(x)..len(x) { x[i * i + j] = 12; } } }
fn same32(x: mut I32[], z: I32[]) { let a = z[0]; for i in 0..2 { for j in a..a { x[i * i + j] = 12; } } }
fn stores(u: mut U32[], b: U8[]) { u[0] = len(b[0..5000000000]); fill(u, len(b[0..2147483648])); }
fn more(z: I32[], b: U8[]) -> Bool { return min(z[0], 4) == len(b[0..2147483648]) or 5 < len(b[0..2147483648]) or len(b[0..2147483648]) == len(b[0..7]) or is_nan(f32_from_bits(len(b[0..5000000000]))); }
fn fits(z: I32[], b: U8[]) -> Bool { let x = z[0]; return x < len(b[0..2]) and len(b[0..2]) < 2147483648 and len(b[0..x]) < 4294967296; }
fn past(x: mut I32[], n: Int, k: Int) { for i in 0..n { x[i] = 1; if i == k { x[len(x)] = 1; } } }
"""
        one = [7], b"a"
        self.table(source, [("test", ([5], b"a"), 3, None, []), ("rev", ([MIN32], b"a"), 3, None, []), ("self", ([7], 0), 0, None, [[7]]), ("self", ([7], MIN), 0, None, [[7]]), ("lengths", ([7],), 0, None, [[7]]), ("lengths", (cases.NULL,), 0, None, []),
                            ("same32", ([7], [MIN32]), 0, None, [[7]]), ("same32", ([7], [MAX32]), 0, None, [[7]]), ("stores", one, 3, None, [[7]]), ("more", one, 3, None, []), ("fits", ([1], b"abc"), 0, True, []), ("fits", ([2], b"abc"), 0, False, []), ("fits", ([1], b"a"), 3, None, []),
                            ("past", ([7] * 3, 3, 9), 0, None, [[1] * 3]), ("past", ([7] * 3, 3, 1), 3, None, [[1, 1, 7]])], "numbers of 64 bits next to an int32_t, and x < x")
        print(f"{self.name()}: {count} calls of programs with a loop in a loop")
        # Where the tests are
        text = self.emitted("fn f(x: mut I32[]) { for i in 0..2 { for j in 0..12 { x[i * i + j] = 12; } } }")
        check("ok_g" not in text and re.search(r"bool ok_f\d+ = INT64_C\(0\) < ok_t\d+;", text), f"a preflight with nothing before the loop around\n{text}")
        text = self.emitted("fn f(x: mut I32[], y: I32[], a: Int) { for i in 0..2 { for j in 0..12 { x[i * i + j] = y[a + j]; } } }")
        check(re.search(r"^    bool ok_g(\d+) = INT64_C\(0\) < INT64_C\(12\);.*?^        bool ok_f\1 = ok_g\1;", text, re.M | re.S), f"a preflight with a part before the loop around\n{text}")
        text = self.emitted("fn f(x: mut I32[], a: Int, z: I32[]) { let stop = z[0]; for i in 0..2 { for j in a..stop { x[j - a] = 12; } } }")
        check(re.search(r"^    const int64_t (ok_t\d+) = ok_v_stop;\n    bool ok_g(\d+) = ok_v_a < \1;.*\n    const int64_t ok_h\2 = ok_g\2 \? \1 - 1 : 0;", text, re.M), f"the end of a loop as an int64_t\n{text}")
        text = self.emitted("fn f(x: mut I32[], a: Int, b: Int) { for i in 0..2 { for j in a..b { x[j - a] = 12; } } }")
        check(re.search(r"^    bool ok_g(\d+) = ok_v_a < ok_v_b;.*\n    const int64_t ok_h\1 = ok_g\1 \? ok_v_b - 1 : 0;", text, re.M), f"the end of a loop that is an int64_t\n{text}")
        text = self.emitted("fn f(x: mut I32[], a: Int, z: I64[]) { let stop = z[0]; for i in 0..2 { for j in a..stop { x[j - a] = 12; } } }")
        check(re.search(r"^    bool ok_g(\d+) = ok_v_a < ok_v_stop;.*\n    const int64_t ok_h\1 = ok_g\1 \? ok_v_stop - 1 : 0;", text, re.M), f"the end of a loop that is an int64_t with a name\n{text}")
        # What a function gives has a known range only in the optimizing build, and is an int32_t there; a field of a state is one in both.
        body = "for i in 0..2 { for j in a..stop { x[j - a] = 12; } } }"
        for source, narrow in ("fn last(z: I32[]) -> Int { return z[0]; }\nfn f(x: mut I32[], a: Int, z: I32[]) { let stop = last(z); ", self.name() == "optimized"), ("state S { a: U8, n: I32, w: I64 }\nfn f(x: mut I32[], a: Int, s: S) { let stop = s.n; ", True), \
                ("state S { a: U8, n: I32, w: I64 }\nfn f(x: mut I32[], a: Int, s: S) { let stop = s.w; ", False), ("state S { a: U8, n: I32, w: U32 }\nfn f(x: mut I32[], a: Int, s: S) { let stop = s.w; ", False):
            text = self.emitted(source + body)
            check((" const int32_t ok_v_stop = " in text) == narrow and (" int64_t const ok_v_stop = " in text) != narrow, f"the type of a name\n{text}")
            check(re.search(r"^    const int64_t (ok_t\d+) = ok_v_stop;\n    bool ok_g(\d+) = ok_v_a < \1;.*\n    const int64_t ok_h\2 = ok_g\2 \? \1 - 1 : 0;" if narrow else r"^    bool ok_g(\d+) = ok_v_a < ok_v_stop;.*\n    const int64_t ok_h\1 = ok_g\1 \? ok_v_stop - 1 : 0;", text, re.M),
                  f"the end of a loop as an int64_t\n{text}")

    # ---------------------------------------------------------------- everything with everything

    PASS = {  # The loop around: what comes before {body}, and after it. n is 0, 1 or 3; k is 0 to 2.
        "for": ("for p in 0..2 {", "}"), "for 0 to 3": ("for p in 0..clamp(n, 0, 3) {", "}"), "continue": ("for p in 0..3 { if p == k { continue; }", "}"), "break": ("for p in 0..3 { if p == k { break; }", "}"),
        "while": ("var p = 0; while p < n {", "p = p + 1; }"), "while, continue": ("var p = -1; while p < n - 1 { p = p + 1; if p == k { continue; }", "}"), "own preflight": ("for p in 0..n {", "}"),
    }
    STARTS = {"0": "constant", "-2147483649": "constant", "a": "int64", "lo": "int32", "a1": "int64", "r.lo": "int64", "p": "changes", "v": "changes", "a + w": "expression"}
    ENDS = {"9": "constant", "4294967296": "constant", "b": "int64", "hi": "int32", "b1": "int64", "r.hi": "int64", "len(x)": "int64", "v + 9": "expression"}
    # v is -o and changes by s; o is mostly near the start of the loop.
    BODIES = {
        "only j": "x[j & 7] = c;", "a product": "x[p * p + j - o] = c;", "affine": "x[j - o] = c;", "with a base": "x[v + j] = c;", "base and product": "x[v + j] = c; x[p * p + j - o] = p & 3;",
        "product and more": "x[p * p + j - o] = x[(k * 2 + j) - o - k * 2] ^ 1;", "conversion": "y[j & 7] = f32(j - o); x[j - o] = c;", "nested": "for i in 0..w { if c > 40 { return c; } c = c + 1; x[(j - o) + i] = c; }",
        "nested to int32": "for i in o..hi { if c > 40 { return c; } c = c + 1; x[(j - o) + (i - o)] = c; }", "nested from int32": "for i in w..9 { if c > 40 { return c; } c = c + 1; x[(j - o) + i - w] = c; }",
    }
    CHANGE = {"nothing changes": ("", ""), "before": ("v = wrap_add(v, s); ", ""), "after": ("", " v = wrap_add(v, s);")}
    HEAD = "h: Host, x: mut I32[], y: mut F32[], r: Pair, z: I32[], a: Int, b: Int, o: Int, k: Int, n: Int, s: Int"

    def functions(self):
        """(loop around, start, end, body, change) of each function: all pairs of a start and an end with each loop around, and all bodies and changes with each of them."""
        found, bodies, changes = [], list(self.BODIES), list(self.CHANGE)
        for around in self.PASS:
            for start in self.STARTS:
                for end in self.ENDS:
                    i = len(found)
                    found.append((around, start, end, bodies[i % len(bodies)], changes[i // 2 % 3]))
            for body in bodies:
                for change in changes:
                    for start, end in ("a", "hi"), ("lo", "b"), ("0", "9"):
                        found.append((around, start, end, body, change))
        return found

    def source(self, functions):
        out = ["record Pair { lo: Int, hi: Int }"]
        for i, (around, start, end, body, change) in enumerate(functions):
            (head, tail), (before, after) = self.PASS[around], self.CHANGE[change]
            out.append(f"fn loop{i}({self.HEAD}) -> Int {{ let lo = z[0]; let hi = z[1]; let w = z[2]; let a1 = wrap_add(a, 0); let b1 = wrap_add(b, 0); var v = wrap_mul(o, -1); var c = 0; "
                       f"{head} {before}for j in {start}..{end} {{ if c > 40 {{ return c; }} c = c + 1; {self.BODIES[body]} }}{after} {tail} return c; }}")
        return "\n".join(out) + "\n"

    def inputs(self):
        """x's length, a, b, o, k, n, s, and the three elements of z."""
        rnd = random.Random(self.options.seed)
        def narrow(v):
            return max(MIN32, min(v, MAX32))
        def wide(v):
            return max(MIN, min(v, MAX))
        rows = [(1, MIN32 - 1, MIN32, MIN32 - 1, 0, 1, 0, 0, MIN32, 0), (0, MIN32 - 1, MIN32, MIN32 - 1, 0, 0, 0, 0, MIN32, MIN32), (24, MIN, MIN, MIN, 1, 3, 1, MIN32, MIN32, MIN32), (24, MAX, MIN, 0, 1, 3, 1, MAX32, MIN32, MAX32)]
        for origin in 0, 0, 0, 7, MIN32, MIN32 - 1, MIN32 + 5, MAX32, MAX32 - 12, MAX32 + 3, 2**32, 2**62, MIN, MIN + 3, MAX, MAX - 12:
            for first, last in (0, 12), (0, 12), (0, 9), (0, 13), (0, 0), (3, 1), (0, 1), (-1, 5), (5, -9), (2, 24):
                a, b = wide(origin + first), wide(origin + last)
                rows.append((rnd.choice([24, 24, 13, 12, 9, 0]), a, b, origin, rnd.choice([0, 1, 2]), rnd.choice([0, 1, 3, 3]), rnd.choice([0, 0, 1, -2]), narrow(a), narrow(b), rnd.choice([0, 1, 3, -1, 7, MIN32, MAX32])))
        return rows

    def everything(self):
        functions, rows = self.functions(), self.inputs()
        parts = [functions[i::16] for i in range(16)]
        with concurrent.futures.ThreadPoolExecutor(os.cpu_count() or 1) as pool:
            list(pool.map(self.emit, range(16), parts))
            texts = [(self.tmp / f"n{i}.c").read_text() for i in range(16)]
            self.places(functions, [t for part in texts for t in re.split(r"^(?=int n_\d+_\d+\(.*\{$)", part, flags=re.M)[1:]], parts)
            (self.tmp / "every.c").write_text(EVERY.replace("@N@", str(len(functions))).replace("@DECLARE@", "\n".join(f"F({part}, {i})" for part, some in enumerate(parts) for i in range(len(some))))
                                              .replace("@TABLE@", ", ".join(f"T({part}, {i})" for part, some in enumerate(parts) for i in range(len(some))))
                                              .replace("@ROWS@", ",\n".join("{ " + ", ".join(map(v8.c_int, row)) + " }" for row in rows)))
            for mode in self.modes:
                def compiled(name):
                    build(*C_FLAGS, *mode, "-DOK_NO_MAIN", "-c", "-o", self.tmp / f"{name}.every.o", self.tmp / f"{name}.c")
                    return self.tmp / f"{name}.every.o"
                sanitized = any("sanitize" in flag for flag in mode)
                shared = list(pool.map(compiled, ["every", *(f"{k}{i}" for k in "ab" for i in range(16))]))
                for kind, about in [("g", ""), ("c", "without fast copies"), ("w", "without narrow copies")] if mode is self.modes[0] else [("g" if sanitized else "n", "")]:
                    objects = list(pool.map(compiled, [f"{kind}{i}" for i in range(16)]))
                    build(*mode, "-o", self.tmp / "every", *shared, *objects)
                    r = run(self.tmp / "every")
                    m = re.fullmatch(r"(\d+) calls, (\d+) with an error, (\d+) of them after a store; (\d+) fast loops\n", r.stdout)
                    check(r.returncode == 0 and not r.stderr and m and int(m[1]) == len(functions) * len(rows), f"loops in a loop {about} {mode}: {r.returncode}\n{r.stdout[:3000]}{r.stderr[:3000]}")
                    if m and not about and mode is self.modes[0]:
                        check(int(m[4]) > 20000 and int(m[3]) > 5000, f"what the loops do: {m[0]}")
                        print(f"{self.name()}: {len(functions)} loops in a loop, {m[0].strip()}; the same as without tests before the loop around, and as with one copy")

    def emit(self, i, functions):
        """The C of some functions: as it is (n), with more tests (g), without fast copies (c) and narrow ones (w), and of both references (a, b). The names are ok_fn_NUMBER_f..., a_... and b_..."""
        path = self.tmp / f"every{i}.ok"
        path.write_text(self.source(functions))
        texts = []
        for compiler in self.ok, *self.references:
            r = run(compiler, "emit", path, leaks=False)
            check(r.returncode == 0 and not r.stderr, f"{compiler}: {r.stderr[:1000]}")
            check(not guarded.raw_arithmetic(r.stdout), f"arithmetic with an int32_t as it is: {guarded.raw_arithmetic(r.stdout)[:3]}")
            texts.append(r.stdout)
        text, near, plain = texts
        check(not re.search(r"\bok_[gab]\d+\b", near) and near.count(guarded.LOOP) == text.count(guarded.LOOP), "the reference has tests before the loop around, or not the same loops")
        check(not re.search(r"\bok_[fgw]\d+\b", plain) and "ok_v_x[" not in plain, "the other reference has a preflight")
        counted = "extern long fast_loops;\n" + re.sub(r"^ *(?:\} else )?if \(ok_f\d+(?: && ok_w\d+)?\) \{(?=\n *for )", lambda m: m[0] + " fast_loops++;", text, flags=re.M)
        for kind, t, prefix in ("n", counted, "n"), ("g", guarded.counting(guarded.guarded(counted)[0]), "n"), ("c", guarded.counting(guarded.without_fast(text)), "n"), ("w", guarded.counting(guarded.not_narrow(text)), "n"), ("a", guarded.counting(near), "a"), ("b", plain, "b"):
            (self.tmp / f"{kind}{i}.c").write_text(re.sub(r"\bok_fn_loop(\d+)\b", rf"{prefix}_{i}_\1", t))

    def places(self, functions, texts, parts):
        """Which tests are before the loop around, by the loop, the start and the end: nothing that these tests are for may be missing."""
        order = [f for part in parts for f in part]
        found, limits = collections.Counter(), collections.Counter()
        for (around, start, end, _, _), text in zip(order, texts):
            inner = re.search(r"^ {8}bool ok_f(\d+) = (.*?);", text, re.M)  # of the loop next to the one around
            if re.search(r"^ {4}bool ok_f\d+ = ", text, re.M):
                where = "own"
            elif not inner:
                where = "none"
            else:
                guard = f"ok_g{inner[1]}"
                where = "before" if inner[2] == guard else "both" if inner[2].startswith(guard + " && ") else "in the loop"
                check((where == "in the loop") == (f"bool {guard} = " not in text), f"a guard without a use, or a use without a guard\n{text}")
            found[around, where, self.STARTS[start], self.ENDS[end]] += 1
            limits[around] += "int64_t ok_a" in text
        widths = "constant", "int64", "int32"
        for around in self.PASS:
            seen = {where for a, where, _, _ in found if a == around}
            if around == "own preflight":
                check("own" in seen, "loops whose own preflight has the inner one, too")
                continue
            check({"before", "both", "in the loop"} <= seen and limits[around] >= 10 and found[around, "in the loop", "constant", "constant"], f"{around}: {seen}, {limits[around]}")
            missing = [(a, b) for a in widths for b in widths if not found[around, "before", a, b]]
            check(not missing, f"{around}: no test before the loop for {missing}")
        self.found = found


EVERY = """#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct ok_host ok_host;
typedef struct { int64_t f_lo, f_hi; } ok_rec_Pair;
typedef int fn_t(ok_host *, int32_t *, int64_t, float *, int64_t, const ok_rec_Pair *, const int32_t *, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t *);
#define F(p, i) fn_t n_##p##_##i, a_##p##_##i, b_##p##_##i;
@DECLARE@
#define T(p, i) { n_##p##_##i, a_##p##_##i, b_##p##_##i }
static fn_t *const fns[@N@][3] = { @TABLE@ };
long fast_loops;
static const int64_t rows[][10] = { /* the length of x, a, b, o, k, n, s, z */
@ROWS@ };
int main(void) {
    long calls = 0, errors = 0, partial = 0, bad = 0;
    for (int f = 0; f < @N@; f++) for (size_t c = 0; c < sizeof rows / sizeof *rows; c++) {
        const int64_t *const r = rows[c];
        const size_t size = (size_t)r[0] * sizeof(int32_t);
        struct { int status; int64_t out; float y[8]; int32_t *x; } got[3];
        int32_t old[24];
        for (int i = 0; i < 24; i++) old[i] = 100 + i;
        for (int v = 0; v < 3; v++) { /* memory of the exact size, or none, for AddressSanitizer */
            const ok_rec_Pair pair = { r[1], r[2] };
            int32_t *const z = malloc(3 * sizeof *z);
            got[v].x = size ? malloc(size) : NULL;
            if (!z || (size && !got[v].x)) return 2;
            for (int i = 0; i < 3; i++) z[i] = (int32_t)r[7 + i];
            if (size) memcpy(got[v].x, old, size);
            for (int i = 0; i < 8; i++) got[v].y[i] = 7.0f;
            got[v].out = 77;
            got[v].status = fns[f][v]((ok_host *)(void *)&calls, got[v].x, r[0], got[v].y, 8, &pair, z, 3, r[1], r[2], r[3], r[4], r[5], r[6], &got[v].out);
            free(z);
        }
        for (int v = 1; v < 3; v++)
            if (got[0].status != got[v].status || got[0].out != got[v].out || (size && memcmp(got[0].x, got[v].x, size) != 0) || memcmp(got[0].y, got[v].y, sizeof got[0].y) != 0)
                if (++bad < 10) printf("function %d, row %d: status %d, result %lld; the reference %d has %d, %lld\\n", f, (int)c, got[0].status, (long long)got[0].out, v, got[v].status, (long long)got[v].out);
        if (got[0].status != 0 && got[0].out != 77) bad++, printf("function %d, row %d: a result after an error\\n", f, (int)c);
        calls++;
        errors += got[0].status != 0;
        partial += got[0].status != 0 && size && memcmp(got[0].x, old, size) != 0;
        for (int v = 0; v < 3; v++) free(got[v].x);
    }
    printf("%ld calls, %ld with an error, %ld of them after a store; %ld fast loops\\n", calls, errors, partial, fast_loops);
    return bad != 0;
}
"""


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--seed", type=int, default=1)
    options = parser.parse_args()
    options.old, options.rounds = None, 0
    with tempfile.TemporaryDirectory(prefix="ok-test-") as tmp:
        tests = Tests(pathlib.Path(tmp), options)
        for name in BUILDS:
            tests.use(name)
            tests.wrong()
            tests.everything()
    print(f"{base.failures} failed" if base.failures else "ok")
    return base.failures != 0


if __name__ == "__main__":
    sys.exit(main())
