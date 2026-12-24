#!/usr/bin/env python3
"""Differential fuzzer for the emitted C. Run from oklang/ (make fuzz).

Writes random programs, runs each on random buffers and numbers twice: through
`ok emit` and a C compiler, and through a translation to Python that knows
nothing of the compiler (Python integers have no limit, every rule of GUIDE.md
is checked on the spot). Status, result and every byte of memory must agree,
also after a runtime error and when the buffers overlap. Most programs have
functions that the last one and each other call; they read and write the same
buffers. The C is compiled with sanitizers and with -O3.

  --programs N --cases N --seed N   how much, and which (default 60, 40, 1)
  --ok PATH    compiler (./ok)      --cc CC    C compiler (cc)
  --v3         only what v0.3 has: compares an old compiler, or old programs
  --dir PATH   work files (build/fuzz); a failing program stays there
"""
import argparse
import concurrent.futures
import os
import random
import re
import struct
import subprocess
import sys

MIN, MAX = -2**63, 2**63 - 1
OVERFLOW, DIV_ZERO, INDEX, NARROW, STEP, CLAMP = 1, 2, 3, 4, 6, 7
UNSET = 0x5A5A5A5A
BUFFERS = ("b", "c", "v", "w")  # two Bytes, two Samples
PARAMS = {"b": "Bytes", "c": "Bytes", "v": "Samples", "w": "Samples", "n": "Int", "m": "Int", "k": "Int"}
EDGES = [0, 1, -1, 255, 256, 32767, 32768, -32768, 2**31 - 1, 2**31, -2**31, -2**31 - 1, 2**32, 3037000500,
         MAX, MAX - 1, MAX // 2, MIN, MIN + 1, MIN // 2]


# ---------------------------------------------------------------- the rules, in Python

class Trap(Exception):
    pass


class TooLong(Exception):
    pass


def fit(x):
    if not MIN <= x <= MAX:
        raise Trap(OVERFLOW)
    return x


def div(a, b):
    if b == 0:
        raise Trap(DIV_ZERO)
    q = abs(a) // abs(b)
    return fit(q if (a < 0) == (b < 0) else -q)


def mod(a, b):
    if b == 0:
        raise Trap(DIV_ZERO)
    r = abs(a) % abs(b)
    return -r if a < 0 else r


def clamp(x, lo, hi):
    if lo > hi:
        raise Trap(CLAMP)
    return lo if x < lo else hi if x > hi else x


class Buffer:
    """length elements at byte offset of the arena; length is what the function is told."""

    def __init__(self, arena, offset, length, size):
        self.arena, self.offset, self.length, self.size = arena, offset, length, size

    def at(self, i):
        if not 0 <= i < self.length:
            raise Trap(INDEX)
        return self.offset + i * self.size

    def get(self, i):
        p = self.at(i)
        return self.arena[p] if self.size == 1 else struct.unpack_from("<h", self.arena, p)[0]

    def put(self, i, x):
        p = self.at(i)
        if self.size == 1:
            if not 0 <= x <= 255:
                raise Trap(NARROW)
            self.arena[p] = x
        else:
            if not -32768 <= x <= 32767:
                raise Trap(NARROW)
            struct.pack_into("<h", self.arena, p, x)


class Loops:
    def __init__(self, budget):
        self.left = budget

    def __call__(self, start, end, step=1):
        if step <= 0:
            raise Trap(STEP)
        for i in range(start, end, step):
            self.left -= 1
            if self.left < 0:
                raise TooLong
            yield i


RULES = {"fit": fit, "div": div, "mod": mod, "clamp": clamp, "min": min}


# ---------------------------------------------------------------- random programs

class Program:
    """Builds the same function twice: as OkLang and as Python source.

    helpers are the programs before it in the file, which it can call. A helper
    itself has some of the parameters, in any order, and returns Int or Bool."""

    def __init__(self, rng, v3, name, helpers=(), helper=False):
        self.r, self.v3, self.id, self.helpers = rng, v3, name, helpers
        self.tame = rng.random() < 0.8  # mostly valid indexes and values, to get past the first statement
        self.names = 0
        self.params = list(PARAMS)
        self.ret = "Int"
        if helper:
            some = rng.sample("nmk", rng.randint(1, 3))
            if rng.random() < 0.7:
                some += rng.sample("bc", rng.randint(1, 2)) + rng.sample("vw", rng.randint(0, 2))
            self.params = rng.sample(some, len(some))
            self.ret = rng.choice(["Int", "Int", "Bool"])
        self.buffers = [p for p in self.params if p in BUFFERS]
        self.ints = [p for p in self.params if p not in BUFFERS]  # visible Int names
        self.vars, self.indexes = [], []
        self.loops = rng.choice([4, 5, 6]) if helper else 0
        self.ok, self.py = [], []
        self.block(1, rng.randint(0, 3) if helper else rng.randint(2, 5), 0)
        e = self.result(2)
        self.line(1, f"return {e[0]};", f"return {e[1]}")

    def result(self, depth):
        return self.test(depth) if self.ret == "Bool" else self.value(depth)

    def call(self, ret):
        """A call of an earlier function with this result, or None. A buffer may be passed twice."""
        can = [h for h in self.helpers if h.ret == ret and all(self.kind(p) for p in h.params)]
        if not can:
            return None
        h = self.r.choice(can)
        args = []
        for p in h.params:
            if p in BUFFERS:
                args.append((self.r.choice(self.kind(p)),) * 2)
            else:
                args.append(self.name() if self.r.random() < 0.5 else self.value(1))
        return (f"{h.id}({', '.join(a[0] for a in args)})", f"{h.id}({', '.join(a[1] for a in args)}, loop)")

    def kind(self, p):
        """What can be passed for the parameter p of a helper."""
        return [b for b in self.buffers if PARAMS[b] == PARAMS[p]] if p in BUFFERS else self.ints

    def line(self, depth, ok, py):
        self.ok.append("    " * depth + ok)
        self.py.append("    " * depth + py)

    def new(self, prefix):
        self.names += 1
        return f"{prefix}{self.names}"

    # An expression is a pair (OkLang, Python). Everything is parenthesized.
    def number(self, x):
        return (str(x), f"({x})")

    def buffer(self, kinds=BUFFERS):
        return self.r.choice([b for b in kinds if b in self.buffers])

    def length(self):
        if not self.buffers:
            return self.name()
        b = self.buffer()
        return (f"len({b})", f"{b}.length")

    def arith(self, op, a, b):
        ok = f"({a[0]} {op} {b[0]})"
        if op in "/%":
            return (ok, f"{'div' if op == '/' else 'mod'}({a[1]}, {b[1]})")
        return (ok, f"fit({a[1]} {op} {b[1]})")

    def choose(self, c, a, b):
        return (f"(if {c[0]} then {a[0]} else {b[0]})", f"({a[1]} if {c[1]} else {b[1]})")

    def lower(self, a, b):
        if self.v3:
            return self.choose((f"{a[0]} < {b[0]}", f"{a[1]} < {b[1]}"), a, b)
        return (f"min({a[0]}, {b[0]})", f"min({a[1]}, {b[1]})")

    def limit(self, x, lo, hi):
        if self.v3:
            return self.choose((f"{x[0]} < {lo[0]}", f"{x[1]} < {lo[1]}"), lo,
                               self.choose((f"{x[0]} > {hi[0]}", f"{x[1]} > {hi[1]}"), hi, x))
        return (f"clamp({x[0]}, {lo[0]}, {hi[0]})", f"clamp({x[1]}, {lo[1]}, {hi[1]})")

    def name(self):
        r = self.r
        n = r.choice(self.indexes) if self.indexes and r.random() < 0.7 else r.choice(self.ints + self.vars)
        return (n, n)

    def element(self, index, buffer=None):
        b = buffer or self.buffer()
        return (f"{b}[{index[0]}]", f"{b}.get({index[1]})")

    def tame_index(self, b):
        """An index that is probably valid for buffer b."""
        r = self.r
        n = (f"len({b})", f"{b}.length")
        last = self.arith("-", n, self.number(1))
        x = r.random()
        if not self.indexes or x < 0.25:
            a = self.index(1)
            if x < 0.15:
                return self.limit(a, self.number(0), last)
            return self.choose((f"{a[0]} >= 0 and {a[0]} < {n[0]}", f"{a[1]} >= 0 and {a[1]} < {n[1]}"), a, self.number(0))
        i = r.choice(self.indexes)
        i = (i, i)
        if x < 0.60:
            return i
        if x < 0.68:
            return self.arith("+", i, self.number(r.randint(0, 3)))
        if x < 0.75:
            return self.arith("/", i, self.number(r.randint(1, 4)))
        if x < 0.82:
            return self.arith("-", last, i)
        if x < 0.88:
            return self.arith("%", i, n)
        j = (r.choice(self.indexes),) * 2
        k = self.number(r.randint(1, 6))
        if x < 0.94:
            return self.arith("+", self.arith("*", i, k), j)
        return self.arith("+", self.arith("/", i, k), self.arith("/", j, k))

    def subscript(self, b):
        return self.tame_index(b) if self.tame and self.r.random() < 0.9 else self.index(2)

    def index(self, depth):
        """Mostly a linear function of loop indexes, as in real programs."""
        r = self.r
        x = r.random()
        if depth <= 0 or x < 0.30:
            return self.name()
        if self.helpers and r.random() < 0.06:
            return self.call("Int") or self.name()
        a = self.index(depth - 1)
        if x < 0.52:
            return self.arith("+", a, self.number(r.randint(0, 3)) if r.random() < 0.6 else self.index(depth - 1))
        if x < 0.60:
            return self.arith("-", a, self.number(r.randint(0, 3)))
        if x < 0.68:
            return self.arith("*", a, self.number(r.choice([1, 2, 3, 3, 6, -1])) if r.random() < 0.8 else self.name())
        if x < 0.74:
            return self.arith("-", self.arith("-", self.length(), self.number(1)), a)
        if x < 0.78:
            return self.arith("/", a, self.number(r.choice([1, 2, 3, 7])) if r.random() < 0.8 else self.name())
        if x < 0.83:
            return self.arith("%", a, r.choice([self.length(), self.number(r.randint(1, 9)), self.name()]))
        if x < 0.88:
            return self.limit(a, self.number(0), self.arith("-", self.length(), self.number(1)))
        if x < 0.91:
            return self.lower(a, self.index(depth - 1))
        if x < 0.95 and self.buffers:
            return self.element(a, self.buffer("bc"))
        if x < 0.97:
            return (f"(-{a[0]})", f"fit(-{a[1]})")
        return self.choose(self.test(1), a, self.index(depth - 1))

    def value(self, depth):
        r = self.r
        x = r.random()
        if depth <= 0 or x < 0.12:
            y = r.random()
            if y < 0.25:
                return self.number(r.randint(-4, 20))
            if y < (0.27 if self.tame else 0.35):
                return self.number(r.choice(EDGES))
            return self.name() if y < 0.85 else self.length()
        if self.helpers and r.random() < 0.2:
            return self.call("Int") or self.name()
        if x < 0.45 and self.buffers:
            b = self.buffer()
            return self.element(self.subscript(b), b)
        a, b = self.value(depth - 1), self.value(depth - 1)
        if x < 0.75:
            return self.arith(r.choice("++-*"), a, self.number(r.randint(-9, 9)) if self.tame and r.random() < 0.6 else b)
        if x < 0.83:
            return self.arith(r.choice("/%"), a, self.number(r.choice([1, 2, 4, 5, 256, -1, -3])) if r.random() < 0.8 else b)
        if x < 0.87:
            return self.lower(a, b)
        if x < 0.92:
            return self.limit(a, *(self.number(y) for y in r.choice([(0, 255), (-32768, 32767), (-5, 5), (3, 3)]))) \
                if r.random() < 0.85 else self.limit(a, b, self.value(depth - 1))
        if x < 0.94:
            return (f"(-{a[0]})", f"fit(-{a[1]})")
        return self.choose(self.test(depth - 1), a, b)

    def test(self, depth):
        r = self.r
        x = r.random()
        if self.helpers and r.random() < 0.2:
            c = self.call("Bool")
            if c:
                return c
        a, b = self.value(max(depth - 1, 0)), self.value(max(depth - 1, 0))
        if x < 0.10 and not self.v3:
            return (f"add_fits({a[0]}, {b[0]})", f"(MIN <= {a[1]} + {b[1]} <= MAX)")
        op = r.choice(["<", "<=", ">", ">=", "==", "!="])
        c = (f"{a[0]} {op} {b[0]}", f"({a[1]} {op} {b[1]})")
        if depth > 0 and x < 0.30:
            d = self.test(depth - 1)
            word = r.choice(["and", "or"])
            return (f"({c[0]}) {word} ({d[0]})", f"({c[1]} {word} {d[1]})")
        if x < 0.36:
            return (f"(not {c[0]})", f"(not {c[1]})")
        return c

    def stored(self, buffer):
        """A value that usually fits the element."""
        r = self.r
        x = r.random() * (0.9 if self.tame else 1)
        v = self.value(2)
        lo, hi = (0, 255) if buffer in "bc" else (-32768, 32767)
        def similar():
            b = self.buffer("bc" if buffer in "bc" else BUFFERS)
            return self.element(self.subscript(b), b)
        if self.helpers and r.random() < 0.15:
            return self.call("Int") or v
        if x < 0.40:
            return self.limit(v, self.number(lo), self.number(hi))
        if x < 0.55:
            return similar()
        if x < 0.75:
            return self.arith("/", self.arith("+", similar(), similar()), self.number(2))
        if x < 0.80:
            return self.arith("%", similar() if r.random() < 0.5 else v, self.number(r.choice([200, hi + 1, hi + 2])))
        if x < 0.85:  # the largest product just fits, or just does not
            a, b = similar(), similar()
            a = self.arith("*", a, b if r.random() < 0.7 else self.number(-255))
            return self.arith("/", a, self.number(r.choice([255, 254, 32768, 32767])))
        return v

    def bounds(self):
        """start, end and step (None if there is no step) of a loop."""
        r = self.r
        x = r.random()
        if x < (0.01 if self.tame else 0.08):
            start = r.choice([MAX - 20, 2**31 - 6, -2**31 - 5, MIN, MIN + 3])
            end = self.number(min(start + r.randint(0, 20), MAX))
            start = self.number(start)
        else:
            start = self.number(0) if r.random() < 0.7 else r.choice([self.number(r.randint(-3, 9)), self.name()])
            if self.indexes and r.random() < 0.4:  # a triangle: inner bounds that vary
                i = (r.choice(self.indexes),) * 2
                i = i if r.random() < 0.4 else self.arith("+", i, self.number(r.randint(1, 3)))
                start, end = (start, i) if r.random() < 0.6 else (i, self.length())
            else:
                end = r.choice([self.length, self.length, self.name, lambda: self.number(r.randint(0, 12)),
                                lambda: self.arith("-", self.length(), self.number(r.randint(0, 6))),
                                lambda: self.arith("/", self.length(), self.number(r.randint(1, 6))),
                                lambda: self.lower(self.length(), self.length()),
                                lambda: self.call("Int") or self.length()])()
        step = None
        if not self.v3 and r.random() < 0.35:
            step = self.number(r.randint(1, 7))
            if r.random() < (0.2 if self.tame else 0.6):
                step = r.choice([self.name(), self.number(r.choice([0, -1, MAX, MAX - 5, 2**40])), self.length()])
        return start, end, step

    def block(self, depth, count, loops):
        r = self.r
        marks = len(self.ints), len(self.vars), len(self.indexes)
        for _ in range(count):
            x = r.random()
            if x < 0.17:
                e = self.index(2) if r.random() < 0.6 else self.value(2)
                n = self.new("t")
                self.line(depth, f"let {n} = {e[0]};", f"{n} = {e[1]}")
                self.ints.append(n)
            elif x < 0.23:
                e = self.value(1) if r.random() < 0.7 else self.number(r.randint(0, 5))
                n = self.new("x")
                self.line(depth, f"var {n} = {e[0]};", f"{n} = {e[1]}")
                self.vars.append(n)
            elif x < 0.32 and self.vars:
                n = r.choice(self.vars)
                e = self.arith("+", (n, n), self.value(1)) if r.random() < 0.6 else self.value(2)
                self.line(depth, f"{n} = {e[0]};", f"{n} = {e[1]}")
            elif x < 0.58 and self.buffers and (loops or r.random() < 0.3):
                b = self.buffer()
                i, e = self.subscript(b), self.stored(b)
                self.line(depth, f"{b}[{i[0]}] = {e[0]};", f"{b}.put({i[1]}, {e[1]})")
            elif x < 0.68 and depth < 6:
                c = self.test(1)
                self.line(depth, f"if {c[0]} {{", f"if {c[1]}:")
                self.block(depth + 1, r.randint(1, 2), loops)
                if r.random() < 0.4:
                    self.line(depth, "} else {", "else:")
                    self.block(depth + 1, r.randint(1, 2), loops)
                self.line(depth, "}", "    pass")
            elif x < 0.70 and depth > 1 and loops:
                c, e = self.test(1), self.result(1)
                self.line(depth, f"if {c[0]} {{ return {e[0]}; }}", f"if {c[1]}: return {e[1]}")
            elif loops < 3 and self.loops < 6:
                self.loops += 1
                a, b, s = self.bounds()
                i = self.new("i")
                self.line(depth, f"for {i} in {a[0]}..{b[0]}{' step ' + s[0] if s else ''} {{",
                          f"for {i} in loop({a[1]}, {b[1]}{', ' + s[1] if s else ''}):")
                self.indexes.append(i)
                self.block(depth + 1, r.randint(1, 3), loops + 1)
                self.indexes.pop()
                self.line(depth, "}", "    pass")
        self.line(depth, "", "pass")
        del self.ints[marks[0]:], self.vars[marks[1]:], self.indexes[marks[2]:]

    def ok_source(self):
        return f"fn {self.id}({', '.join(f'{p}: {PARAMS[p]}' for p in self.params)}) -> {self.ret} {{\n" \
            + "\n".join(x for x in self.ok if x.strip()) + "\n}\n"

    def py_source(self):
        return f"def {self.id}({', '.join(self.params)}, loop):\n" + "\n".join(self.py) + "\n"


def random_file(r, v3, name):
    """The functions of one file. The last one has all parameters."""
    helpers = []
    for i in range(0 if v3 else r.choice([0, 1, 2, 3])):
        helpers.append(Program(r, v3, f"{name}_{i}", tuple(helpers), helper=True))
    return helpers + [Program(r, v3, name, helpers)]


# ---------------------------------------------------------------- random calls

def random_case(r):
    size = r.choice([0, 6, 40, 80, 80, 160, 1200])
    arena = bytearray(r.choice([lambda: r.randrange(256), lambda: r.randrange(12), lambda: r.choice([0, 1, 127, 128, 255])])()
                      for _ in range(size))
    overlap = r.random() < 0.3
    views = []
    if overlap:
        for width in (1, 1, 2, 2):
            offset = r.randrange(0, size + 1, width)
            views.append((offset, r.randint(0, (size - offset) // width), width))
    else:  # four pieces, often of the same length
        q = size // 4 // 2 * 2
        same = r.randint(0, q // 2)
        for i, width in enumerate((1, 1, 2, 2)):
            views.append((q * i, same if r.random() < 0.9 else r.randint(0, q // width), width))
    lengths = [v[1] if r.random() < 0.98 else -r.choice([1, 7, 2**40, -MIN]) for v in views]
    def number():
        x = r.random()
        if x < 0.5:
            return r.choice(lengths)
        return r.randint(-3, 12) if x < 0.93 else r.choice(EDGES)
    return arena, overlap, views, lengths, [number() for _ in "nmk"]


def expected(f, arena, views, lengths, numbers):
    memory = bytearray(arena)
    buffers = [Buffer(memory, v[0], length, v[2]) for v, length in zip(views, lengths)]
    try:
        return 0, f(*buffers, *numbers, Loops(3000)), memory
    except Trap as t:
        return t.args[0], UNSET, memory


DRIVER = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int fn_t(uint8_t *, int64_t, uint8_t *, int64_t, int16_t *, int64_t, int16_t *, int64_t, int64_t, int64_t, int64_t, int64_t *);
long fuzz_loops, fuzz_fast;
#define F(i) fn_t ok_fn_p##i;
@DECLARE@
static fn_t *const fns[] = { @TABLE@ };
typedef struct { int64_t fn, number, size, overlap, offset[4], bytes[4], length[4], arg[3], status, result; } Case;
int main(int argc, char **argv) {
    FILE *in = argc == 2 ? fopen(argv[1], "rb") : NULL;
    Case c;
    long cases = 0, traps = 0;
    int bad = 0;
    if (!in) return 2;
    while (fread(&c, sizeof c, 1, in) == 1) {
        const size_t size = (size_t)c.size;
        uint8_t *mem = malloc(size + 1), *want = malloc(size + 1), *p[4];
        int64_t out = 0x5A5A5A5A;
        if (!mem || !want || fread(mem, 1, size, in) != size || fread(want, 1, size, in) != size) return 2;
        for (int i = 0; i < 4; i++) { /* buffers that do not overlap get an allocation of their exact size */
            if (c.overlap) { p[i] = mem + c.offset[i]; continue; }
            p[i] = malloc((size_t)c.bytes[i]);
            if (c.bytes[i]) memcpy(p[i], mem + c.offset[i], (size_t)c.bytes[i]);
        }
        const int status = fns[c.fn](p[0], c.length[0], p[1], c.length[1], (int16_t *)(void *)p[2], c.length[2],
                                     (int16_t *)(void *)p[3], c.length[3], c.arg[0], c.arg[1], c.arg[2], &out);
        for (int i = 0; i < 4 && !c.overlap; i++) {
            if (c.bytes[i]) memcpy(mem + c.offset[i], p[i], (size_t)c.bytes[i]);
            free(p[i]);
        }
        if (status != c.status || out != c.result || memcmp(mem, want, size) != 0) {
            size_t at = 0;
            while (at < size && mem[at] == want[at]) at++;
            fprintf(stderr, "f%lld case %lld: status %d, want %lld; result %lld, want %lld; first wrong byte %lld of %lld\n",
                    (long long)c.fn, (long long)c.number, status, (long long)c.status, (long long)out,
                    (long long)c.result, at < size ? (long long)at : -1LL, (long long)size);
            if (++bad == 10) return 1;
        }
        cases++;
        traps += status != 0;
        free(mem);
        free(want);
    }
    printf("%ld calls, %ld trapped; %ld of %ld preflighted loops took the fast copy\n", cases, traps, fuzz_fast, fuzz_loops);
    return bad != 0;
}
"""


def instrument(c):
    """Counts preflights, and how often the fast copy is taken."""
    c = re.sub(r"^( *)(bool ok_f\d+ = .*)$", r"\1fuzz_loops++; \2", c, flags=re.M)
    c = re.sub(r"^( *if \(ok_f\d+\) \{)(?=\n *for )", r"\1 fuzz_fast++;", c, flags=re.M)
    return "extern long fuzz_loops, fuzz_fast;\n" + c


# GCC reports a signed overflow only without the block in the C against an error of GCC (v8/wrapv.py), which -O1 does not have.
SANITIZE = "-O1 -g -fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=all -DOK_NO_GCC_WRAPV"


def main():
    p = argparse.ArgumentParser(description="differential fuzzer for the emitted C")
    p.add_argument("--programs", type=int, default=60)
    p.add_argument("--cases", type=int, default=40)
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--ok", default="./ok")
    p.add_argument("--cc", default=os.environ.get("CC", "cc"))
    p.add_argument("--dir", default="build/fuzz")
    p.add_argument("--v3", action="store_true")
    a = p.parse_args()
    os.makedirs(a.dir, exist_ok=True)
    path = lambda name: os.path.join(a.dir, name)

    r = random.Random(a.seed)
    data = open(path("cases.bin"), "wb")
    sources = []
    for i in range(a.programs):
        programs = random_file(r, a.v3, f"p{i}")  # f32 and f64 are built-in functions since v0.8
        with open(path(f"f{i}.ok"), "w") as f:
            f.write("".join(program.ok_source() for program in programs))
        emitted = subprocess.run([a.ok, "emit", path(f"f{i}.ok")], capture_output=True, text=True)
        if emitted.returncode != 0:
            sys.exit(f"fuzz: {emitted.stderr.strip()}")
        with open(path(f"f{i}.c"), "w") as f:
            f.write(instrument(emitted.stdout))
        sources.append(path(f"f{i}.c"))
        env = dict(RULES, MIN=MIN, MAX=MAX)
        exec("".join(program.py_source() for program in programs), env)
        f = env[f"p{i}"]
        for number in range(a.cases):
            arena, overlap, views, lengths, numbers = random_case(r)
            try:
                status, result, memory = expected(f, arena, views, lengths, numbers)
            except TooLong:
                continue
            data.write(struct.pack("=21q", i, number, len(arena), overlap, *(v[0] for v in views),
                                   *(v[1] * v[2] for v in views), *lengths, *numbers, status, result))
            data.write(arena + memory)
    data.close()
    with open(path("driver.c"), "w") as f:
        f.write(DRIVER.replace("@DECLARE@", "\n".join(f"F({i})" for i in range(a.programs)))
                .replace("@TABLE@", ", ".join(f"ok_fn_p{i}" for i in range(a.programs))))
    sources.append(path("driver.c"))

    failed = False
    # Not worth stopping for: random programs compare a name with itself, assign it to itself and use indexes near
    # 2^63, and GCC sometimes thinks that a value is used although the check before it has returned. It also warns
    # of overflow in a loop that cannot be reached (`if n != n`).
    strict = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic", "-DOK_NO_MAIN", "-Wno-unknown-warning-option",
              "-Wno-tautological-compare", "-Wno-self-assign", "-Wno-array-bounds", "-Wno-stringop-overflow",
              "-Wno-stringop-overread", "-Wno-maybe-uninitialized", "-Wno-aggressive-loop-optimizations"]
    for tag, flags in (("san", SANITIZE), ("o3", "-O3")):
        def build(source):
            run = subprocess.run([a.cc, *strict, *flags.split(), "-c", source, "-o", f"{source}.{tag}.o"],
                                 capture_output=True, text=True)
            return run.stderr if run.returncode else ""
        with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
            errors = [e for e in pool.map(build, sources) if e]
        if errors:
            sys.exit(f"fuzz: {a.cc} {flags}:\n{errors[0]}")
        objects = [f"{s}.{tag}.o" for s in sources]
        subprocess.run([a.cc, *flags.split(), *objects, "-o", path(tag), "-lm"], check=True)
        run = subprocess.run([path(tag), path("cases.bin")], capture_output=True, text=True, timeout=900)
        print(f"fuzz seed {a.seed} {tag}: {run.stdout.strip()}")
        if run.returncode != 0:
            failed = True
            print("\n".join(run.stderr.splitlines()[:20]), file=sys.stderr)
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
