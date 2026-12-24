#!/usr/bin/env python3
"""Differential fuzzer for buffers of all types. Run from oklang/ (make fuzz).

The programs are those of random_loops.py with 14 buffers, two of some types, read-only and not, and with slices,
arrays, tables of constants, copy, fill, text_len, text_is, bytes and max and abs in indexes; and with many
conversions from Int in loops, for numbers around the ends of 32 and 64 bits. Each program runs on random buffers and
numbers twice: as C, and as Python that follows the rules and knows nothing of the compiler. Status, result
and every element must agree, also after a runtime error, when buffers of one type overlap, and when empty ones are NULL.

The C runs with sanitizers and with -O3; with sanitizers also with every preflight made to fail, and with every
question whether a loop can compute in int32_t answered with no. And then the C of two other builds of src/ok.c, with
OKLANG_PREFLIGHT=1, which puts no test before the loop around, and with 0, where each loop has one copy with all checks.

  --programs N --cases N --seed N   how much, and which (default 60, 40, 1)
  --ok PATH    compiler (./ok)      --cc CC    C compiler (cc)
  --dir PATH   work files (build/fuzz-buffers); a failing program stays there
"""
import argparse
import concurrent.futures
import os
import pathlib
import random
import re
import shlex
import struct
import subprocess
import sys

sys.dont_write_bytecode = True  # no __pycache__ in the source tree
HERE = pathlib.Path(__file__).resolve().parent
sys.path[:0] = [str(HERE.parent), str(HERE)]
import float_model
import fuzz
import guarded
import random_loops

MIN, MAX, UNSET = fuzz.MIN, fuzz.MAX, fuzz.UNSET
CODES = {"U8": "B", "I8": "b", "U16": "H", "I16": "h", "U32": "I", "I32": "i", "U64": "Q", "I64": "q", "F32": "f", "F64": "d"}  # of struct
C_TYPES = {"U8": "uint8_t", "I8": "int8_t", "U16": "uint16_t", "I16": "int16_t", "U32": "uint32_t", "I32": "int32_t", "U64": "uint64_t", "I64": "int64_t", "F32": "float", "F64": "double"}
RANGES = {"U8": (0, 255), "I8": (-128, 127), "U16": (0, 65535), "I16": (-32768, 32767), "U32": (0, 2**32 - 1), "I32": (-2**31, 2**31 - 1), "U64": (MIN, MAX), "I64": (MIN, MAX)}
# The parameters of the last function: name, type of the elements, whether they can be changed, and the spelling
PARAMS = {"b": ("U8", True, "mut U8[]"), "c": ("U8", False, "U8[]"), "v": ("I16", True, "Samples"), "w": ("I16", False, "I16[]"), "a": ("I8", True, "mut I8[]"), "h": ("U16", True, "mut U16[]"),
          "u": ("U32", True, "mut U32[]"), "s": ("I32", True, "mut I32[]"), "r": ("I32", False, "I32[]"), "q": ("U64", True, "mut U64[]"), "l": ("I64", True, "mut I64[]"),
          "x": ("F32", True, "mut F32[]"), "y": ("F32", False, "F32[]"), "z": ("F64", True, "mut F64[]")}
NEAR = [e + d for e in (2**31, -2**31, 0) for d in (-40, -12, -3, -2, -1, 0, 1, 2, 5)] + [2**32, 2**33 + 5, -2**40, 2**62, MAX, MAX - 1, MAX - 30, MIN, MIN + 1, MIN + 30]
TEXTS = ["", "a", "ab", "hello"]


# ---------------------------------------------------------------- the rules, in Python

class View:
    """length elements of a type, from a byte offset of some memory on."""

    def __init__(self, memory, offset, length, t):
        self.memory, self.offset, self.length, self.t = memory, offset, length, t
        self.code = "<" + CODES[t]
        self.size = struct.calcsize(self.code)

    def at(self, i):
        if not 0 <= i < self.length:
            raise fuzz.Trap(fuzz.INDEX)
        return self.offset + i * self.size

    def get(self, i):
        v = struct.unpack_from(self.code, self.memory, self.at(i))[0]
        return v - 2**64 if self.t == "U64" and v >= 2**63 else v

    def put(self, i, v):
        p = self.at(i)
        struct.pack_into(self.code, self.memory, p, self.stored(v))

    def stored(self, v):
        if self.t in RANGES:
            lo, hi = RANGES[self.t]
            if not lo <= v <= hi:
                raise fuzz.Trap(fuzz.NARROW)
        return v % 2**64 if self.t == "U64" else v

    def slice(self, start, end):
        if not 0 <= start <= end <= self.length:
            raise fuzz.Trap(fuzz.INDEX)
        return View(self.memory, self.offset + start * self.size, end - start, self.t)

    def text_len(self):
        for i in range(self.length):
            if self.get(i) == 0:
                return i
        raise fuzz.Trap(fuzz.INDEX)


def array(t, n):
    return View(bytearray(n * struct.calcsize(CODES[t])), 0, n, t)


def table(t, values):
    v = array(t, len(values))
    for i, x in enumerate(values):
        v.put(i, x)
    return v


def text(s):
    return table("U8", s.encode())


def text_is(b, s):
    return bytes(b.get(i) for i in range(b.text_len())) == s.encode()


def copy(to, start):
    if to.length != start.length:
        raise fuzz.Trap(fuzz.INDEX)
    if to.length > 0:
        n = to.length * to.size
        to.memory[to.offset:to.offset + n] = bytes(start.memory[start.offset:start.offset + n])


def fill(b, v):
    v = b.stored(v)
    for i in range(b.length):
        struct.pack_into(b.code, b.memory, b.offset + i * b.size, v)


RULES = dict(fuzz.RULES, **random_loops.RULES, **random_loops.FLOATS, array=array, table=table, text=text, text_is=text_is, copy=copy, fill=fill)


# ---------------------------------------------------------------- random programs

class Program(random_loops.NewProgram):
    def __init__(self, rng, name, helpers=(), helper=False):
        r = self.r = rng
        self.v3, self.id, self.helpers = False, name, helpers
        self.tame = r.random() < 0.85
        self.names = 0
        self.consts = {f"{name}_K{i}": r.choice([0, 1, 3, 7, 15, 63, 255, 2**31 - 1, 2**31, -2**31, r.randint(-9, 99)]) for i in range(r.randint(0, 2))}
        self.reals, self.vars, self.indexes = [], [], []
        self.kinds = {}  # visible buffers: name -> (type of the elements, whether they can be changed)
        self.tables, self.sizes = {}, {}  # of arrays and tables
        for i in range(r.randint(0, 2)):
            t = r.choice(list(CODES))
            self.tables[f"{name}_T{i}"] = t, [self.literal(t)[0] if t in ("F32", "F64") else r.choice([r.randint(max(RANGES[t][0], -20), 20), *RANGES[t]]) for _ in range(r.choice([1, 4, 8, 16]))]
        if helper:
            self.params = r.sample("nmk", r.randint(1, 3)) + [f"{p}" for p in r.sample(list(PARAMS), r.randint(0, 5))]
            r.shuffle(self.params)
            self.ret = r.choice(["Int", "Int", "Bool", None])
        else:
            self.params, self.ret = list(PARAMS) + list("nmk"), "Int"
        self.kinds = {p: PARAMS[p][:2] for p in self.params if p in PARAMS}
        self.kinds.update((n, (t, False)) for n, (t, _) in self.tables.items())
        self.sizes.update((n, len(values)) for n, (_, values) in self.tables.items())
        self.ints = [p for p in self.params if p not in PARAMS]
        self.loops = r.choice([4, 5, 6]) if helper else 0
        self.ok, self.py = [], []
        self.block(1, r.randint(0, 3) if helper else r.randint(3, 6), 0)
        if self.ret:
            e = self.result(2)
            self.line(1, f"return {e[0]};", f"return {e[1]}")

    @property
    def buffers(self):
        """Those that hold an Int."""
        return [n for n, (t, _) in self.kinds.items() if t in RANGES]

    @buffers.setter
    def buffers(self, _):
        pass

    def buffer(self, kinds=None, writable=False):
        some = [n for n in self.buffers if (not writable or self.kinds[n][1]) and (kinds is None or self.kinds[n][0] in ("U8", "I8", "U16"))]
        return self.r.choice(some or self.buffers)

    def length(self):
        if not self.kinds:
            return self.name()
        b = self.r.choice(list(self.kinds))
        if self.r.random() < 0.1:
            v = self.view(self.kinds[b][0], False)
            return (f"len({v[0]})", f"{v[1]}.length")
        return (f"len({b})", f"{b}.length")

    # ---------- views

    def bound(self, b):
        """The start of a slice."""
        r = self.r
        n = (f"len({b})", f"{b}.length")
        x = r.random()
        if x < 0.35:
            return self.number(0)
        if x < 0.6 and self.indexes:
            i = (r.choice(self.indexes),) * 2
            return i if r.random() < 0.5 else (f"min({i[0]}, {n[0]})", f"min({i[1]}, {n[1]})")
        if x < 0.9:
            return self.limit(self.number(r.randint(0, 9)), self.number(0), n)
        return self.index(1) if x < 0.97 else self.name()

    def view(self, t, writable):
        """An argument for a buffer of these elements, or None."""
        r = self.r
        if t == "U8" and not writable and r.random() < 0.12:
            s = r.choice(TEXTS)
            return (f"bytes({random_quoted(s)})", f"text({s!r})")
        some = [n for n, (kt, can) in self.kinds.items() if kt == t and (can or not writable)]
        if not some:
            return None
        b = r.choice(some)
        if r.random() < 0.55:
            return (b, b)
        start = self.bound(b)
        x = r.random()
        end = (f"len({b})", f"{b}.length")
        if x < 0.3:
            k = self.number(r.choice([0, 1, 4, 8]))
            end = self.lower(self.arith("+", start, k), end) if self.tame else self.arith("+", start, k)
        elif x < 0.33:
            end = self.bound(b)
        return (f"{b}[{start[0]}..{end[0]}]", f"{b}.slice({start[1]}, {end[1]})")

    def call(self, ret):
        can = [h for h in self.helpers if h.ret == ret]
        if not can:
            return None
        h = self.r.choice(can)
        args = [self.view(*PARAMS[p][:2]) if p in PARAMS else self.name() if self.r.random() < 0.5 else self.value(1) for p in h.params]
        if None in args:
            return None
        return (f"{h.id}({', '.join(a[0] for a in args)})", f"{h.id}({', '.join(a[1] for a in args)}, loop)")

    # ---------- expressions

    def subscript(self, b):
        """Mostly a valid index, if the buffers of the call have one length."""
        r = self.r
        if not self.tame or r.random() < 0.05:
            return self.index(2)
        size = self.sizes.get(b)
        if size:
            a = self.index(1)
            if r.random() < 0.5 or size & (size - 1):
                return self.limit(a, self.number(0), self.number(size - 1)) if r.random() < 0.8 else self.number(r.randrange(size))
            return self.bits("&", a, self.number(size - 1))
        if self.indexes and r.random() < 0.85:
            i = (self.indexes[-1] if r.random() < 0.7 else r.choice(self.indexes),) * 2
            x = r.random()
            return i if x < 0.75 else self.arith("/", i, self.number(r.randint(1, 4))) if x < 0.85 else self.back(i) if x < 0.95 else self.tame_index(b)
        return self.tame_index(b)

    def back(self, i):
        """Some elements before i, but not before the first one."""
        k = self.r.randint(0, 5)
        if self.r.random() < 0.7:
            return (f"max({i[0]} - {k}, 0)", f"max(fit({i[1]} - {k}), 0)")
        return (f"abs({i[0]} - {k})", f"abs(fit({i[1]} - {k}))")

    def linear(self):
        """What programs convert to a float in a loop: a sum of an index and of numbers that stay the same."""
        r = self.r
        i = (r.choice(self.indexes),) * 2 if self.indexes else self.name()
        a, b = ((r.choice(self.ints + self.vars),) * 2 if self.ints else self.number(3) for _ in range(2))
        x = r.random()
        if x < 0.15:
            return i
        if x < 0.45:
            return self.arith("+", *r.choice([(a, i), (i, a)]))
        if x < 0.55:
            return self.arith("-", *r.choice([(a, i), (i, a)]))
        if x < 0.65:
            return self.arith("+", self.arith("*", i, self.number(r.choice([2, 3, -1, 48000]))), a)
        if x < 0.75:
            return self.arith("+", self.arith("-", self.arith("+", a, b), b), i)
        if x < 0.85:
            return self.arith("+", self.arith("-", self.arith("+", i, b), b), a)
        if x < 0.9:
            return self.arith("-", self.arith("+", i, a), self.arith("-", a, b))
        if x < 0.95:
            return self.arith(r.choice("%/"), self.arith("+", i, a), b)
        return self.arith("*", i, a)

    def real(self, t, depth):
        r = self.r
        some = [n for n, (kt, _) in self.kinds.items() if kt == t]
        x = r.random()
        if x < 0.3 and some:
            b = r.choice(some)
            return self.element(self.subscript(b), b)
        if x < 0.5:
            a = self.linear()
            return (f"{t.lower()}({a[0]})", f"{t.lower()}({a[1]})")
        return super().real(t, depth)

    def value(self, depth):
        if self.r.random() < 0.01:
            v = self.view("U8", False)
            if v:
                return (f"text_len({v[0]})", f"{v[1]}.text_len()")
        return super().value(depth)

    def test(self, depth):
        if self.r.random() < 0.02:
            v, s = self.view("U8", False), self.r.choice(TEXTS)
            if v:
                return (f"text_is({v[0]}, {random_quoted(s)})", f"text_is({v[1]}, {s!r})")
        return super().test(depth)

    def stored(self, b):
        """A value for an element of b that mostly fits."""
        r, t = self.r, self.kinds[b][0]
        if t not in RANGES:
            return self.real(t, 2)
        lo, hi = RANGES[t]
        x = r.random() * (0.93 if self.tame else 1)
        same = [n for n in self.buffers if self.kinds[n][0] == t]
        if x < 0.3 or lo == MIN:
            v = self.value(2)
            return v if lo == MIN else self.limit(v, self.number(lo), self.number(hi))
        if x < 0.55:
            c = r.choice(same)
            return self.element(self.subscript(c), c)
        if x < 0.7:
            return self.cut(lo, hi)
        if x < 0.85:
            return self.bits("&", self.value(2), self.number(max(hi if r.random() < 0.7 else 15, 0)))
        return self.value(2)

    # ---------- statements

    def store(self, depth):
        b = self.r.choice([n for n, (_, can) in self.kinds.items() if can] or [None])
        if b:
            i, e = self.subscript(b), self.stored(b)
            self.line(depth, f"{b}[{i[0]}] = {e[0]};", f"{b}.put({i[1]}, {e[1]})")

    def neighbours(self, depth, loops):
        """A loop over groups of elements that are next to each other: bytes that are put together, or taken apart, or both."""
        r = self.r
        width, first = r.choice([1, 1, 2, 3, 4]), r.choice([0, 0, 0, 1, -1, -2])
        some = [n for n, (t, _) in self.kinds.items() if t in ("U8", "I8", "U16")]
        out = [n for n, (_, can) in self.kinds.items() if can]
        b = r.choice(some or [None])
        if not b or not out:
            return
        i, at, u, size = self.new("i"), self.new("t"), self.new("t"), (f"len({b})", f"{b}.length")
        end = self.arith("/", size, self.number(width)) if r.random() < 0.8 else self.name()
        self.line(depth, f"for {i} in {-min(first, 0)}..{end[0]} {{", f"for {i} in loop({-min(first, 0)}, {end[1]}):")
        base = self.arith("*", (i, i), self.number(width)) if width > 1 or r.random() < 0.3 else (i, i)
        if first:
            base = self.arith("+", base, self.number(first))
        if r.random() < 0.6:  # a name for the first index
            self.line(depth + 1, f"let {at} = {base[0]};", f"{at} = {base[1]}")
            base = (at, at)
        def near(name):
            k = r.randrange(width + (r.random() < 0.3))
            index = base if k == 0 and r.random() < 0.8 else self.arith("+", *r.choice([(base, self.number(k)), (self.number(k), base)])) if r.random() < 0.9 else self.arith("-", base, self.number(-k))
            return self.element(index, name), index
        parts = [near(b)[0] for _ in range(r.randint(1, 4))]
        v = parts[0]
        for n, part in enumerate(parts[1:], 1):
            part = self.bits("<<", part, self.number(r.choice([8, 8 * n, 8 * n, 15, 24]))) if r.random() < 0.8 else part
            v = self.bits(r.choice("||^&"), v, part)
        if r.random() < 0.5:
            sign = self.number(r.choice([0x80, 0x8000, 0x800000, 0x80000000]))
            v = self.arith("-", self.bits("^", v, sign), sign)
        self.line(depth + 1, f"let {u} = {v[0]};", f"{u} = {v[1]}")
        for _ in range(r.randint(1, 3)):
            c = b if r.random() < 0.3 and self.kinds[b][1] else r.choice(out)
            t, index = self.kinds[c][0], near(c)[1] if r.random() < 0.6 else (i, i)
            if t in RANGES:
                low = self.bits(">>", (u, u), self.number(r.choice([0, 1, 4, 8, 16, 24, 31, 33]))) if r.random() < 0.7 else (u, u)
                value = self.bits("&", *r.choice([(low, self.number(127)), (self.number(127), low), (low, self.number(127)), (low, self.number(0xFFFF))])) if t != "I64" or r.random() < 0.5 else low
                if RANGES[t][1] < 0xFFFF:
                    value = self.bits("&", value, self.number(127))
            else:
                value = (f"{t.lower()}({u})", f"{t.lower()}({u})")
            self.line(depth + 1, f"{c}[{index[0]}] = {value[0]};", f"{c}.put({index[1]}, {value[1]})")
        self.line(depth, "}", "    pass")

    def nest(self, depth):
        """A short loop around another one, whose tests can go before it: with bounds and a base that have 32 or 64 bits in C, and do or do not change."""
        r = self.r
        b = self.buffer(writable=True)
        if not self.kinds[b][1]:
            return
        i, j, v = self.new("i"), self.new("i"), self.new("x")

        def bound(about):
            x = r.random()
            if x < 0.3:
                return about
            e = self.limit(self.name() if x < 0.6 else about, self.number(-2**31), self.number(2**31 - 1)) if x < 0.85 else self.name()  # an int32_t, or not
            n = self.new("t")
            self.line(depth, f"let {n} = {e[0]};", f"{n} = {e[1]}")
            return n, n
        start = bound(self.number(r.choice([0, 0, 0, 3, -2**31, -2**31 - 1])))
        end = bound(r.choice([(f"len({b})", f"{b}.length"), self.number(r.choice([9, 12, 2**32]))]))
        base = self.number(0) if r.random() < 0.6 else self.name()
        self.line(depth, f"var {v} = {base[0]};", f"{v} = {base[1]}")
        passes, left, word = r.choice([2, 3]), r.choice([0, 1]), r.choice(["break", "continue"])
        self.line(depth, f"for {i} in 0..{passes} {{", f"for {i} in loop(0, {passes}):")
        if r.random() < 0.3:
            self.line(depth + 1, f"if {i} == {left} {{ {word}; }}", f"if {i} == {left}: {word}")
        change = self.arith("+", (v, v), self.number(r.choice([1, -1, 2])))
        early = r.random() < 0.4
        if early:
            self.line(depth + 1, f"{v} = {change[0]};", f"{v} = {change[1]}")
        self.line(depth + 1, f"for {j} in {start[0]}..{end[0]} {{", f"for {j} in loop({start[1]}, {end[1]}):")
        for _ in range(r.randint(1, 3)):
            index = r.choice([lambda: (j, j), lambda: self.arith("-", (j, j), start), lambda: self.arith("+", (v, v), (j, j)), lambda: self.arith("+", self.arith("*", (i, i), (i, i)), (j, j)), lambda: self.arith("+", (j, j), self.name())])()
            value = self.number(r.randint(0, 15)) if r.random() < 0.6 else self.bits("&", self.element(index, b), self.number(127))
            self.line(depth + 2, f"{b}[{index[0]}] = {value[0]};", f"{b}.put({index[1]}, {value[1]})")
        self.line(depth + 1, "}", "    pass")
        if not early and r.random() < 0.6:
            self.line(depth + 1, f"{v} = {change[0]};", f"{v} = {change[1]}")
        self.line(depth, "}", "    pass")

    def move(self, depth):
        r = self.r
        t = r.choice(list(CODES))
        to = self.view(t, True)
        if not to:
            return
        if r.random() < 0.5:
            start = self.view(t, False)
            m = re.fullmatch(r"(\w+)\[(.*)\.\.(.*)\]", to[0])
            if r.random() < 0.93 and not m and not start[0].startswith("bytes"):  # of the same length
                b = start[0].split("[")[0]
                n = (f"min(len({to[0]}), len({b}))", f"min({to[1]}.length, {b}.length)")
                to, start = ((f"{v}[0..{n[0]}]", f"{v}.slice(0, {n[1]})") for v in (to[0], b))
            self.line(depth, f"copy({to[0]}, {start[0]});", f"copy({to[1]}, {start[1]})")
        else:
            e = self.real(t, 1) if t not in RANGES else self.number(0) if r.random() < 0.3 else self.limit(self.value(1), self.number(RANGES[t][0]), self.number(RANGES[t][1])) if r.random() < 0.8 else self.value(1)
            self.line(depth, f"fill({to[0]}, {e[0]});", f"fill({to[1]}, {e[1]})")

    def declare(self, depth):
        t, n = self.r.choice(list(CODES)), self.r.choice([1, 3, 8, 8, 16, 40])
        name = self.new("w")
        self.line(depth, f"var {name}: {t}[{n}];", f"{name} = array('{t}', {n})")
        self.kinds[name], self.sizes[name] = (t, True), n

    def block(self, depth, count, loops):
        r = self.r
        marks, kinds = (len(self.ints), len(self.vars), len(self.indexes), len(self.reals)), dict(self.kinds)
        for _ in range(count + r.randint(0, 1)):
            if loops < 2 and self.loops < 6 and self.buffers and self.ints and r.random() < 0.06:
                self.loops += 2
                self.nest(depth)
            x = r.random()
            if x < 0.05 and depth < 4:
                self.declare(depth)
            elif x < 0.13:
                self.move(depth)
            elif x < 0.16 and loops < 2 and self.loops < 7:
                self.loops += 1
                self.neighbours(depth, loops)
            elif x < 0.18:
                call = self.call(None)
                if call:
                    self.line(depth, f"{call[0]};", call[1])
            elif x < 0.24:
                self.real_statement(depth)
            elif x < 0.34:
                e, n = self.index(2) if r.random() < 0.6 else self.value(2), self.new("t")
                self.line(depth, f"let {n} = {e[0]};", f"{n} = {e[1]}")
                self.ints.append(n)
            elif x < 0.38:
                e, n = self.value(1), self.new("x")
                self.line(depth, f"var {n} = {e[0]};", f"{n} = {e[1]}")
                self.vars.append(n)
            elif x < 0.44 and self.vars:
                n = r.choice(self.vars)
                e = self.arith("+", (n, n), self.value(1)) if r.random() < 0.6 else self.value(2)
                self.line(depth, f"{n} = {e[0]};", f"{n} = {e[1]}")
            elif x < 0.72 and (loops or r.random() < 0.3):
                self.store(depth)
            elif x < 0.78 and depth < 6:
                c = self.test(1)
                self.line(depth, f"if {c[0]} {{", f"if {c[1]}:")
                self.block(depth + 1, 1, loops)
                if r.random() < 0.4:
                    self.line(depth, "} else {", "else:")
                    self.block(depth + 1, 1, loops)
                self.line(depth, "}", "    pass")
            elif x < 0.80 and loops:
                c, word = self.test(1), r.choice(["break", "continue"])
                self.line(depth, f"if {c[0]} {{ {word}; }}", f"if {c[1]}: {word}")
            elif x < 0.81 and loops and self.ret:
                c, e = self.test(1), self.result(1)
                self.line(depth, f"if {c[0]} {{ return {e[0]}; }}", f"if {c[1]}: return {e[1]}")
            elif loops < 3 and self.loops < 7:
                self.loops += 1
                a, b, s = self.bounds()
                i = self.new("i")
                self.line(depth, f"for {i} in {a[0]}..{b[0]}{' step ' + s[0] if s else ''} {{", f"for {i} in loop({a[1]}, {b[1]}{', ' + s[1] if s else ''}):")
                self.indexes.append(i)
                if r.random() < 0.7:
                    self.store(depth + 1)
                self.block(depth + 1, r.randint(1, 2), loops + 1)
                self.indexes.pop()
                self.line(depth, "}", "    pass")
        self.line(depth, "", "pass")
        del self.ints[marks[0]:], self.vars[marks[1]:], self.indexes[marks[2]:], self.reals[marks[3]:]
        self.kinds = kinds

    def bounds(self):
        if self.tame and self.r.random() < 0.6:
            b = self.r.choice([n for n in self.kinds if n not in self.sizes] or list(self.kinds) or [None])
            if b:
                return self.number(0), (f"len({b})", f"{b}.length"), None
        a, b, s = super().bounds()
        return a, b, s if self.r.random() < 0.6 else None

    def ok_source(self):
        params = ", ".join(f"{p}: {PARAMS[p][2] if p in PARAMS else 'Int'}" for p in self.params)
        return "".join(f"const {n} = {v};\n" for n, v in self.consts.items()) + "".join(f"const {n}: {t}[{len(v)}] = [{', '.join(map(str, v))}];\n" for n, (t, v) in self.tables.items()) + \
            f"fn {self.id}({params}){f' -> {self.ret}' if self.ret else ''} {{\n" + "\n".join(x for x in self.ok if x.strip()) + "\n}\n"

    def py_source(self):
        def item(t, v):
            return f"lit_{t}('{v}')" if t in ("F32", "F64") else str(v)
        return "".join(f"{n} = table('{t}', [{', '.join(item(t, x) for x in v)}])\n" for n, (t, v) in self.tables.items()) + super().py_source()


def random_quoted(s):
    return '"' + s + '"'


def random_file(r, name):
    helpers = []
    for i in range(r.choice([0, 1, 2, 3])):
        helpers.append(Program(r, f"{name}_{i}", tuple(helpers), helper=True))
    return helpers + [Program(r, name, helpers)]


# ---------------------------------------------------------------- random calls

FLOATS = [0.0, -0.0, 1.0, -1.0, 0.5, 2.0, 100.25, 1e-3, 1e20, -3.75, float("inf"), 16777216.0, 1e-40]


def random_case(r):
    """The memory, whether buffers of one type overlap, (offset, bytes) of each buffer, the lengths and the numbers."""
    memory, views, lengths = bytearray(), [], []
    overlap, same = r.random() < 0.35, r.random() < 0.8  # same: all have one length
    size = r.choice([0, 1, 5, 12, 12, 40, 40, 200])
    starts = {}  # where the memory of each type is, for buffers that overlap
    for t, _, _ in PARAMS.values():
        width = struct.calcsize(CODES[t])
        n = size if same else r.randint(0, size)
        if t in starts:  # in the memory of the first buffer of the type, which has more than that one needs
            offset = starts[t] + r.choice([0, 1, r.randint(0, size), size]) * width if size else starts[t]
        else:
            memory += bytes(-len(memory) % 8)
            offset = len(memory)
            used, n = n, 2 * size if overlap else n
            if overlap:
                starts[t] = offset
            if t in RANGES:
                lo, hi = RANGES[t]
                how = r.choice([lambda: r.randint(0, 12), lambda: r.randint(max(lo, -300), min(hi, 300)), lambda: r.choice([lo, hi, 0, 1])])
                data = [how() % 2**64 if t == "U64" else how() for _ in range(n)]
            else:
                data = [(float_model.fast32 if t == "F32" else float_model.fast64).convert(r.choice(FLOATS) if r.random() < 0.4 else r.uniform(-9, 9)) for _ in range(n)]
            memory += struct.pack(f"<{n}{CODES[t]}", *data)
            n = used
        views.append((offset, n * width))
        lengths.append(n if r.random() < 0.99 else -r.choice([1, 7, 2**40, -MIN]))

    def number():
        x = r.random()
        return r.choice(lengths) if x < 0.45 else r.randint(-3, 12) if x < 0.75 else r.choice(NEAR)
    return memory, overlap, views, lengths, [number() for _ in "nmk"]


def expected(f, memory, views, lengths, numbers):
    after = bytearray(memory)
    buffers = [View(after, v[0], n, t) for v, n, (t, _, _) in zip(views, lengths, PARAMS.values())]
    try:
        return 0, f(*buffers, *numbers, fuzz.Loops(1500)), after
    except fuzz.Trap as t:
        return t.args[0], UNSET, after


N = len(PARAMS)
DRIVER = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int fn_t(@TYPES@, int64_t, int64_t, int64_t, int64_t *);
long fuzz_loops, fuzz_fast, fuzz_wide;
#define F(i) fn_t ok_fn_p##i;
@DECLARE@
static fn_t *const fns[] = { @TABLE@ };
enum { N = @N@ };
static const int kind[N] = { @KINDS@ }; /* 4 and 8: a float with so many bytes */
typedef struct { int64_t fn, number, size, overlap, offset[N], bytes[N], length[N], arg[3], status, result; } Case;
static int differ(const uint8_t *a, const uint8_t *b, size_t size, int kind) { /* where; -1 for nowhere. A NaN can be any NaN. */
    if (kind == 0) { for (size_t i = 0; i < size; i++) if (a[i] != b[i]) return (int)i; }
    for (size_t i = 0; kind != 0 && i < size; i += (size_t)kind) {
        if (memcmp(a + i, b + i, (size_t)kind) == 0) continue;
        float x[2]; double y[2];
        if (kind == 4) { memcpy(&x[0], a + i, 4); memcpy(&x[1], b + i, 4); if (x[0] == x[0] || x[1] == x[1]) return (int)i; }
        else { memcpy(&y[0], a + i, 8); memcpy(&y[1], b + i, 8); if (y[0] == y[0] || y[1] == y[1]) return (int)i; }
    }
    return -1;
}
int main(int argc, char **argv) {
    FILE *in = argc == 2 ? fopen(argv[1], "rb") : NULL;
    static Case c;
    long cases = 0, traps = 0;
    int bad = 0;
    if (!in) return 2;
    while (fread(&c, sizeof c, 1, in) == 1) {
        const size_t size = (size_t)c.size;
        uint8_t *mem = malloc(size + 1), *want = malloc(size + 1), *p[N];
        int64_t out = 0x5A5A5A5A;
        if (!mem || !want || fread(mem, 1, size, in) != size || fread(want, 1, size, in) != size) return 2;
        for (int i = 0; i < N; i++) { /* buffers that do not overlap get an allocation of their exact size, or none */
            if (c.overlap) { p[i] = mem + c.offset[i]; continue; }
            p[i] = c.bytes[i] ? malloc((size_t)c.bytes[i]) : NULL;
            if (c.bytes[i]) memcpy(p[i], mem + c.offset[i], (size_t)c.bytes[i]);
        }
        const int status = fns[c.fn](@ARGS@, c.arg[0], c.arg[1], c.arg[2], &out);
        int wrong = -1, at = -1;
        for (int i = 0; i < N; i++) {
            if (!c.overlap && c.bytes[i]) memcpy(mem + c.offset[i], p[i], (size_t)c.bytes[i]);
            if (!c.overlap) free(p[i]);
            if (wrong < 0 && (at = differ(mem + c.offset[i], want + c.offset[i], (size_t)c.bytes[i], kind[i])) >= 0) wrong = i;
        }
        if (status != c.status || out != c.result || wrong >= 0) {
            fprintf(stderr, "f%lld case %lld: status %d, want %lld; result %lld, want %lld; first wrong buffer %d, byte %d\n", (long long)c.fn, (long long)c.number, status,
                    (long long)c.status, (long long)out, (long long)c.result, wrong, at);
            if (++bad == 10) return 1;
        }
        cases++;
        traps += status != 0;
        free(mem);
        free(want);
    }
    printf("%ld calls, %ld trapped; of %ld preflighted loops %ld took the fast copy and %ld the one that is not narrow\n", cases, traps, fuzz_loops, fuzz_fast, fuzz_wide);
    return bad != 0;
}
"""
SANITIZE = "-O1 -g -fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=all -DOK_NO_GCC_WRAPV"  # the last one as in ../fuzz.py
VARIANTS = {  # which build of the compiler, how its C is changed, and the flags
    "san": (2, lambda c: guarded.counting(guarded.guarded(c)[0]), SANITIZE),
    "o3": (2, lambda c: c, "-O3 -ffp-contract=off"),
    "checked": (2, lambda c: guarded.counting(guarded.without_fast(c)), SANITIZE),
    "wide": (2, lambda c: guarded.counting(guarded.not_narrow(c)), SANITIZE),
    "near": (1, lambda c: guarded.counting(guarded.guarded(c)[0]), SANITIZE),
    "plain": (0, lambda c: c, SANITIZE),
}


def instrument(c):
    c = re.sub(r"^( *)(bool ok_f\d+ = .*)$", r"\1fuzz_loops++; \2", c, flags=re.M)
    c = re.sub(r"^( *(?:\} else )?if \(ok_f(\d+)(?: && ok_w\2)?\) \{)(?=\n *for )", lambda m: m[1] + (" fuzz_wide++;" if "else" in m[1] else " fuzz_fast++;"), c, flags=re.M)
    return "extern long fuzz_loops, fuzz_fast, fuzz_wide;\n" + c


def main():
    p = argparse.ArgumentParser(description="differential fuzzer for buffers of all types")
    p.add_argument("--programs", type=int, default=60)
    p.add_argument("--cases", type=int, default=40)
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--ok", default="./ok")
    p.add_argument("--cc", default=os.environ.get("CC", "cc"))
    p.add_argument("--dir", default="build/fuzz-buffers")
    a = p.parse_args()
    os.makedirs(a.dir, exist_ok=True)
    path = lambda name: os.path.join(a.dir, name)

    # The compiler with less of a preflight: see OKLANG_PREFLIGHT in ok.c
    compilers = {2: a.ok, 1: path("ok-near"), 0: path("ok-plain")}
    for level in 0, 1:
        subprocess.run([*shlex.split(a.cc), "-std=c11", "-O1", *["-DOKLANG_OPTIMIZE"] * os.path.basename(a.ok).endswith("-opt"), f"-DOKLANG_PREFLIGHT={level}", "-o", compilers[level], HERE.parent.parent / "src" / "ok.c"], check=True)
    r = random.Random(a.seed)
    sources, before, pointers, counters = [], 0, 0, 0
    with open(path("cases.bin"), "wb") as data:
        for i in range(a.programs):
            programs = random_file(r, f"p{i}")
            with open(path(f"f{i}.ok"), "w") as f:
                f.write("".join(program.ok_source() for program in programs))
            with open(path(f"f{i}.py"), "w") as f:
                f.write("".join(program.py_source() for program in programs))
            texts = {}
            for level, compiler in compilers.items():
                emitted = subprocess.run([compiler, "emit", path(f"f{i}.ok")], capture_output=True, text=True)
                if emitted.returncode != 0:
                    sys.exit(f"random_buffers: {emitted.stderr.strip()}")
                texts[level] = emitted.stdout
                if guarded.raw_arithmetic(emitted.stdout):
                    sys.exit(f"random_buffers: arithmetic with an int32_t as it is, in {path(f'f{i}.ok')}: {guarded.raw_arithmetic(emitted.stdout)[0]}")
            if re.search(r"\bok_[gab]\d+\b", texts[1]) or re.search(r"\bok_[fgabw]\d+\b", texts[0]) or texts[1].count(guarded.LOOP) != texts[2].count(guarded.LOOP):
                sys.exit(f"random_buffers: the compilers with less of a preflight, {path(f'f{i}.ok')}")
            before += len(re.findall(r"bool ok_g\d+ = ", texts[2]))
            pointers += guarded.guarded(texts[2])[1]
            counters += texts[2].count("ok_counter(ok_v")
            for tag, (level, change, _) in VARIANTS.items():
                with open(path(f"f{i}.{tag}.c"), "w") as f:
                    f.write(instrument(change(texts[level])))
            env = dict(RULES, MIN=MIN, MAX=MAX)
            exec("".join(program.py_source() for program in programs), env)
            for number in range(a.cases):
                memory, overlap, views, lengths, numbers = random_case(r)
                try:
                    status, result, after = expected(env[f"p{i}"], memory, views, lengths, numbers)
                except (fuzz.TooLong, float_model.Unspecified):
                    continue
                data.write(struct.pack(f"={9 + 3 * N}q", i, number, len(memory), overlap, *(v[0] for v in views), *(v[1] for v in views), *lengths, *numbers, status, result) + memory + after)
    print(f"buffers seed {a.seed}: {before} loops with a test before the loop around, {pointers} elements behind the pointer of a group, {counters} uses of a counter")
    if a.programs >= 60 and not (before and pointers and counters):
        sys.exit("random_buffers: these programs do not have all that they are for")
    kinds = [t for t, _, _ in PARAMS.values()]
    const = ["" if can else "const " for _, can, _ in PARAMS.values()]
    driver = {"@DECLARE@": "\n".join(f"F({i})" for i in range(a.programs)), "@TABLE@": ", ".join(f"ok_fn_p{i}" for i in range(a.programs)), "@N@": str(N),
              "@TYPES@": ", ".join(f"{c}{C_TYPES[t]} *, int64_t" for c, t in zip(const, kinds)), "@KINDS@": ", ".join({"F32": "4", "F64": "8"}.get(t, "0") for t in kinds),
              "@ARGS@": ", ".join(f"({C_TYPES[t]} *)(void *)p[{i}], c.length[{i}]" for i, t in enumerate(kinds))}
    text = DRIVER
    for old, new in driver.items():
        text = text.replace(old, new)
    with open(path("driver.c"), "w") as f:
        f.write(text)

    failed = False
    # As in ../fuzz.py: a random program can do silly things that compilers warn about.
    clang = "clang" in subprocess.run([*shlex.split(a.cc), "--version"], capture_output=True, text=True).stdout
    strict = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic", "-DOK_NO_MAIN", "-Wno-unknown-warning-option", "-Wno-tautological-compare", "-Wno-self-assign", "-Wno-array-bounds",
              "-Wno-stringop-overflow", "-Wno-stringop-overread", "-Wno-maybe-uninitialized", "-Wno-aggressive-loop-optimizations"] + ["-Wtautological-constant-out-of-range-compare"] * clang  # what -Wtype-limits is for GCC
    for tag, (_, _, flags) in VARIANTS.items():
        sources = [path(f"f{i}.{tag}.c") for i in range(a.programs)] + [path("driver.c")]

        def build(source):
            run = subprocess.run([a.cc, *strict, *flags.split(), "-c", source, "-o", f"{source}.{tag}.o"], capture_output=True, text=True)
            return run.stderr if run.returncode else ""
        with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
            errors = [e for e in pool.map(build, sources) if e]
        if errors:
            sys.exit(f"random_buffers: {a.cc} {flags}:\n{errors[0]}")
        subprocess.run([a.cc, *flags.split(), *(f"{s}.{tag}.o" for s in sources), "-o", path(tag), "-lm"], check=True)
        run = subprocess.run([path(tag), path("cases.bin")], capture_output=True, text=True, timeout=900)
        print(f"buffers seed {a.seed} {tag}: {run.stdout.strip()}")
        if run.returncode != 0:
            failed = True
            print("\n".join(run.stderr.splitlines()[:20]), file=sys.stderr)
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
