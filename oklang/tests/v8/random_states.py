#!/usr/bin/env python3
"""Differential fuzzer for states. Run from oklang/ (make fuzz).

The programs are those of random_buffers.py with some of its buffers, and with random nested states: as parameters that can and
that cannot be changed, as buffers of states, and as local variables. Paths with up to 16 steps are read, stored to and
passed on, with indexes that call functions which change what is read next to them; states are copied and cleared. In many calls several
parameters are the same state, a state inside another one, or an array in it. The reference is state_model.py: status, result and
every byte of all memory must agree, also after a runtime error, also the padding, unless a state was copied to there.

The C runs in the six forms of random_buffers.py: with sanitizers and with -O3; with every preflight made to fail; with nothing computed
in int32_t in loops; and the C of two compilers with less of a preflight, one of which writes each loop once, with all checks.

  --programs N --cases N --seed N   how much, and which (default 60, 40, 1)
  --ok PATH    compiler (./ok)      --cc CC    C compiler (cc)
  --dir PATH   work files (build/fuzz-states); a failing program stays there
"""
import argparse
import concurrent.futures
import os
import pathlib
import random
import re
import shlex
import subprocess
import sys

sys.dont_write_bytecode = True  # no __pycache__ in the source tree
HERE = pathlib.Path(__file__).resolve().parent
sys.path[:0] = [str(HERE.parent), str(HERE)]
import float_model
import fuzz
import guarded
import random_buffers
import state_model
from random_buffers import CODES, PARAMS, RANGES

for name in "awhrqz":  # fewer buffers: the states are what this is about
    del PARAMS[name]
WRITABLE = {"S": True, "T": True, "R": False, "G": True, "H": False}  # G and H are buffers


def random_types(r, name):
    """Some states, each of which can have those before it as fields."""
    states = state_model.States()
    for i in range(r.randint(2, 4)):
        fields, size = [], 0
        for k in range(r.randint(1, 6)):
            x = r.random()
            inner = list(states.fields)
            base = r.choice(inner) if inner and x < 0.35 else "Bool" if x < 0.42 else r.choice(["U8", "I32", "F32", "F32", "I64"]) if x < 0.7 else r.choice(list(CODES))
            sizes = tuple(r.choice([1, 2, 3, 4, 8] if base in CODES else [1, 2, 3]) for _ in range(r.choice([0, 0, 0, 1, 1, 1, 2, 3])))
            if sizes and base in ("F32", "I32", "U8") and r.random() < 0.4:
                sizes = (r.choice([12, 16]),) if r.random() < 0.7 else (2, 12)
            t = base, sizes
            if size + states.size(t) > 900:
                t = "U16", ()
            fields.append((f"f{k}" if r.random() < 0.8 else r.choice(["state", "x", "mut", "len", "clear", "n"]) + str(k), t))
            size += states.size(t)
        states.fields[f"{name}_S{i}"] = fields
    return states


class Program(random_buffers.Program):
    states, types = None, None  # set for each file: the states, and those of S and T, R, G, H

    def __init__(self, r, name, helpers=(), helper=False):
        self.roots = {}  # visible states: name -> (state, whether it can be changed, None or the size: "len" for a parameter)
        self.whole = False  # no path as an argument
        self.calls = 0
        # Its own parameters, which block() puts next to those of random_buffers.py: that makes the program in its __init__.
        self.extra = (r.sample(list(WRITABLE), r.randint(1, 3)) if helper else list(WRITABLE))
        for p in self.extra:
            self.roots[p] = self.types[p], WRITABLE[p], "len" if p in "GH" else None
        super().__init__(r, name, helpers, helper)

    def plain_states(self):
        """Those that can be copied, cleared, or be a 'var'."""
        return list(self.states.fields)

    # ---------- paths

    def path(self, wanted, writable=False):
        """A random path to something that is wanted(type), as (its text, the arguments for Python). None if there is none."""
        r = self.r
        some = []
        for root, (name, can, size) in self.roots.items():
            if can or not writable:
                found = [steps for steps, t in self.shapes(name) if wanted(t) and len(steps) + (size is not None) <= 16]
                if found:
                    some.append((root, size, found))
        if not some:
            return None
        root, size, found = r.choice(some)
        steps, ok, py = r.choice(found), root, root
        if size is not None:
            i = self.step((f"len({root})", f"{root}.length")) if size == "len" else self.step(self.number(size), size)
            ok, py = f"{ok}[{i[0]}]", f"{py}, {i[1]}"
        for s in steps:
            if isinstance(s, str):
                ok, py = f"{ok}.{s}", f"{py}, {s!r}"
            else:
                i = self.step(self.number(s), s)
                ok, py = f"{ok}[{i[0]}]", f"{py}, {i[1]}"
        return ok, py

    @classmethod
    def shapes(cls, name):
        cache = cls.states.__dict__.setdefault("shapes", {})
        if name not in cache:
            cache[name] = list(cls.states.paths(name))
        return cache[name]

    def step(self, size, n=None):
        """An index that is mostly valid."""
        r = self.r
        if r.random() < (0.01 if self.tame else 0.2):
            return self.index(1)
        x = r.random()
        last = self.number(n - 1) if n else self.arith("-", size, self.number(1))
        if self.indexes and x < 0.3:
            i = (r.choice(self.indexes),) * 2
            return i if r.random() < (0.5 if (n or 0) >= 8 else 0.05) else self.lower(i, last) if r.random() < 0.6 else self.arith("%", i, size)
        if n and x < 0.65:
            return self.number(r.randrange(n))
        if x < 0.72 or not n:
            i = self.call("Int") if r.random() < 0.5 else self.value(1)
            return self.limit(i or self.number(0), self.number(0), last)
        if n & (n - 1) == 0:
            return self.bits("&", self.value(1), last)
        return self.limit(self.value(1), self.number(0), last)

    def scalar(self, names):
        p = self.path(lambda t: t[0] in names and not t[1])
        return p and (p[0], f"load({p[1]})")

    # ---------- expressions

    def value(self, depth):
        if depth > 0 and self.r.random() < 0.22:
            p = self.scalar(RANGES)
            if p:
                return p
        return super().value(depth)

    def real(self, t, depth):
        p = self.scalar([t]) if self.r.random() < 0.3 else None
        return p or super().real(t, depth)

    def test(self, depth):
        p = self.scalar(["Bool"]) if self.r.random() < 0.12 else None
        return p or super().test(depth)

    def index(self, depth):
        p = self.scalar(["U8", "I8", "I32", "I64"]) if depth > 0 and self.r.random() < 0.05 else None
        return p or super().index(depth)

    def length(self):
        if self.r.random() < 0.15:
            p = self.path(lambda t: t[1])
            if p:
                return (f"len({p[0]})", f"length_of({p[1]})")
        return super().length()

    def linear(self):
        if self.r.random() < 0.15:
            p = self.scalar(["U8", "I16", "I32", "U32", "I64"])
            if p:
                return self.arith("+", p, (self.r.choice(self.indexes),) * 2) if self.indexes and self.r.random() < 0.6 else p
        return super().linear()

    def bounds(self):
        a, b, s = super().bounds()
        p = self.scalar(["U8", "I8", "I32"]) if self.r.random() < 0.08 else None
        return a, p or b, s

    def part(self, row, n):
        """A slice of an array that is given as a path, or all of it."""
        r = self.r
        if r.random() < 0.6:
            return row[0], f"view({row[1]})"
        a, b = self.number(r.randint(0, n)), self.number(n) if r.random() < 0.6 else self.limit(self.value(1), self.number(0), self.number(n))
        return f"{row[0]}[{a[0]}..{b[0]}]", f"cut(({row[1]},), {a[1]}, {b[1]})"

    def view(self, t, writable):
        if self.r.random() < 0.4 and not self.whole:
            sizes = []
            p = self.path(lambda x: x[0] == t and len(x[1]) == 1 and (sizes.append(x[1][0]) or True), writable)
            if p:
                return self.part(p, min(sizes))
        return super().view(t, writable)

    def state(self, name, writable):
        """An argument for a parameter that is a state."""
        p = self.path(lambda t: t == (name, ()), writable)
        return p and (p[0], f"resolve({p[1]})")

    def row(self, name, writable, whole=False):
        """An argument for a buffer of states."""
        r = self.r
        some = [(n, size) for n, (s, can, size) in self.roots.items() if s == name and size is not None and (can or not writable)]
        p = self.path(lambda t: t[0] == name and len(t[1]) == 1, writable) if r.random() < 0.6 or not some else None
        if p:
            return p[0], f"view({p[1]})"
        if not some:
            return None
        n, size = r.choice(some)
        if whole or r.random() < 0.6:
            return n, n
        a = self.number(r.choice([0, 0, 1]))
        return f"{n}[{a[0]}..len({n})]", f"{n}.slice({a[1]}, {n}.length)"

    def call(self, ret):
        can = [h for h in self.helpers if h.ret == ret]
        if not can or self.calls > 1:
            return None
        h = self.r.choice(can)
        self.calls += 1  # those in the arguments; there is an end to that
        args = []
        for p in h.params:
            if p in WRITABLE:
                args.append((self.row if p in "GH" else self.state)(self.types[p], WRITABLE[p]))
            else:
                args.append(self.view(*PARAMS[p][:2]) if p in PARAMS else self.name() if self.r.random() < 0.5 else super(random_buffers.Program, self).value(0))
        self.calls -= 1
        if None in args:
            return None
        return f"{h.id}({', '.join(a[0] for a in args)})", f"{h.id}({', '.join(a[1] for a in args)}, loop)"

    # ---------- statements

    def fitting(self, t):
        r = self.r
        if t == "Bool":
            return super().test(1)
        if t not in RANGES:
            return self.real(t, 2)
        lo, hi = RANGES[t]
        x = r.random()
        if x < 0.25:
            return self.scalar([t])
        v = self.value(2)
        if x < 0.4 and hi >= 0x7F:
            return self.bits("&", v, self.number(min(hi, 0xFFFF) if hi != 0x7F else 0x7F))
        return v if lo == fuzz.MIN or x > (0.95 if self.tame else 0.7) else self.limit(v, self.number(lo), self.number(hi))

    def store(self, depth):
        if self.r.random() < 0.45:
            return super().store(depth)
        some = [t for t in (*CODES, "Bool") if any((t, ()) == x for name, can, _ in self.roots.values() if can for _, x in self.shapes(name))]
        if some:
            t = self.r.choice(some)
            p, v = self.path(lambda x: x == (t, ()), True), self.fitting(t)
            if p and v:
                self.line(depth, f"{p[0]} = {v[0]};", f"store(({p[1]},), {v[1]})")

    def move(self, depth):
        r = self.r
        x = r.random()
        if x < 0.25:
            self.whole = True
            super().move(depth)
            self.whole = False
            return
        if x < 0.5:  # numbers in an array that is in a state
            t = r.choice(["U8", "F32", "F32", "I32", "I64"])
            to = self.path(lambda t2: t2[0] == t and len(t2[1]) == 1, True)
            start = self.path(lambda t2: t2[0] == t and len(t2[1]) == 1)
            start = start and (start[0], f"view({start[1]})")
            names = [n for n, (kind, _) in self.kinds.items() if kind == t]
            if names and (not start or r.random() < 0.5):
                start = (r.choice(names),) * 2
            if to and start and r.random() < 0.7:
                n = (f"min(len({to[0]}), len({start[0]}))", f"min(length_of({to[1]}), {start[1]}.length)")
                self.line(depth, f"copy({to[0]}[0..{n[0]}], {start[0]}[0..{n[0]}]);", f"copy(cut(({to[1]},), 0, {n[1]}), {start[1]}.slice(0, {n[1]}))")
            elif to:
                v, part = self.fitting(t), self.part(to, 1)
                if v:
                    self.line(depth, f"fill({part[0]}, {v[0]});", f"fill({part[1]}, {v[1]})")
            return
        name = r.choice(self.plain_states())
        to = self.path(lambda t: t == (name, ()), True)
        if x < 0.65 and to:
            self.line(depth, f"clear({to[0]});", f"clear({to[1]})")
        elif x < 0.9 and to:
            start = to if r.random() < 0.1 else self.path(lambda t: t == (name, ()))
            self.line(depth, f"{to[0]} = {start[0]};", f"assign(({to[1]},), ({start[1]},))")
        else:
            whole = r.random() < 0.9
            a, b = self.row(name, True, whole), self.row(name, False, whole)
            if a and b and whole:  # of the same length
                n = (f"min(len({a[0]}), len({b[0]}))", f"min({a[1]}.length, {b[1]}.length)")
                a, b = ((f"{v[0]}[0..{n[0]}]", f"{v[1]}.slice(0, {n[1]})") for v in (a, b))
            if a and b:
                self.line(depth, f"copy({a[0]}, {b[0]});", f"copy({a[1]}, {b[1]})")

    def neighbours(self, depth, loops):  # rare here: they stop most calls, and are tested in random_buffers.py
        if self.r.random() < 0.15:
            super().neighbours(depth, loops)

    def nest(self, depth):
        if self.r.random() < 0.15:
            super().nest(depth)

    def declare(self, depth):
        if self.r.random() < 0.4:
            return super().declare(depth)
        state = self.r.choice(self.plain_states())
        n = self.r.choice([None, None, 1, 3, 4])
        if self.states.size((state, ())) * (n or 1) > 4000:
            return None
        name = self.new("w")
        self.line(depth, f"var {name}: {state}{f'[{n}]' if n else ''};", f"{name} = local(STATES_{self.file}, {state!r}{f', {n}' if n else ''})")
        self.roots[name] = state, True, n
        return None

    def fields_first(self, depth):
        """The way to a fast loop: numbers from a state get a name, and then a loop goes over arrays or buffers."""
        r = self.r
        i, n, k = self.new("i"), self.new("t"), self.new("t")
        count, at = self.scalar(["U8", "I32", "U16"]), self.scalar(["I32", "U32", "I64", "I8"])
        x = self.path(lambda t: t[0] == "F32" and len(t[1]) == 1, True)
        if not (count and at):
            return
        self.line(depth, f"let {n} = {count[0]}; let {k} = {at[0]};", f"{n} = {count[1]}; {k} = {at[1]}")
        self.line(depth, f"for {i} in 0..{n} {{", f"for {i} in loop(0, {n}):")
        row = (x[0], f"view({x[1]})") if x and r.random() < 0.5 and "i" not in x[0].split("[", 1)[-1] else ("x", "x") if "x" in self.kinds else None
        if row:
            v = self.arith("+", (k, k), (i, i))
            self.line(depth + 1, f"{row[0]}[{i}] = {row[0]}[{i}] * 0.5 + f32({v[0]});", f"{row[1]}.put({i}, real_F32('+', real_F32('*', {row[1]}.get({i}), 0.5), f32({v[1]})))")
        self.indexes.append(i)
        self.store(depth + 1)
        self.indexes.pop()
        self.line(depth, "}", "    pass")

    def block(self, depth, count, loops):
        if self.extra:
            at = len(PARAMS) if self.params[:len(PARAMS)] == list(PARAMS) else 0
            self.params, self.extra = self.params[:at] + self.extra + self.params[at:], []
        roots = dict(self.roots)
        if loops < 2 and self.loops < 7 and self.r.random() < 0.15 and self.ints:
            self.loops += 1
            self.fields_first(depth)
        if self.r.random() < 0.3:
            self.move(depth)
        if self.r.random() < 0.3:
            self.store(depth)
        super().block(depth, count, loops)
        self.roots = roots

    @property
    def file(self):
        return self.id.split("_")[0]

    def ok_source(self):
        kinds = {p: f"{'mut ' * can}{self.types[p]}{'[]' * (p in 'GH')}" for p, can in WRITABLE.items()}
        params = ", ".join(f"{p}: {kinds.get(p) or (PARAMS[p][2] if p in PARAMS else 'Int')}" for p in self.params)
        text = super().ok_source()
        head = f"fn {self.id}("
        return text[:text.index(head)] + f"{head}{params}{text[text.index(')', text.index(head)):]}"


def random_file(r, name):
    Program.states = random_types(r, name)
    names = list(Program.states.fields)
    big = names[-1]
    inner = [t[0] for _, t in Program.states.paths(big) if t[0] in Program.states.fields]
    Program.types = {"S": big, "T": big if r.random() < 0.6 else r.choice(names), "R": r.choice([big, *inner]), "G": r.choice(names), "H": r.choice(names)}
    if r.random() < 0.5:
        Program.types["H"] = Program.types["G"]
    helpers = []
    for i in range(r.choice([1, 2, 3])):
        helpers.append(Program(r, f"{name}_{i}", tuple(helpers), helper=True))
    return Program.states, dict(Program.types), helpers + [Program(r, name, helpers)]


# ---------------------------------------------------------------- random calls

def random_case(r, states, types):
    """The memory and its mask, whether parameters share some, and what is behind each: (offset, bytes, length), buffers first."""
    memory, mask, places = bytearray(), bytearray(), {}
    overlap, small = r.random() < 0.55, r.random() < 0.85
    count = r.choice([1, 2, 3, 4, 4]) if r.random() < 0.95 else 0
    size = r.choice([12, 12, 16, 16, 40]) if r.random() < 0.85 else r.choice([0, 1, 5])

    def new(name, n):
        nonlocal memory, mask
        pad = -len(memory) % 8
        memory += bytes(pad)
        mask += bytes(pad)
        at = len(memory)
        memory += state_model.random_bytes(r, states, name, n, small)
        mask += states.mask(name) * n if name in states.fields else bytes(states.mask(name) * n)
        return at, n * states.size((name, ())), n

    def inside(at, root, wanted):
        """The offset and the size of something in a state at this offset."""
        some = [(steps, t) for steps, t in Program_shapes(states, root) if wanted(t)]
        if not some:
            return None
        steps, t = r.choice(some)
        ref = state_model.Ref(states, None, at, (root, ()))
        for s in steps:
            ref = ref.step(s if isinstance(s, str) else r.randrange(s))
        return ref.offset, t
    for p in "STRGH":
        places[p] = new(types[p], count + (2 * count if p == "G" and overlap else 0) if p in "GH" else 1)
    if overlap:
        for p in "TR":
            found = inside(places["S"][0], types["S"], lambda t: t == (types[p], ()))
            if found and r.random() < 0.7:
                places[p] = found[0], places[p][1], 1
        if types["G"] == types["H"] and r.random() < 0.7:
            width = states.size((types["G"], ()))
            places["H"] = places["G"][0] + r.randint(0, count) * width, count * width, count
        elif r.random() < 0.5:
            found = inside(places["S"][0], types["S"], lambda t: t[0] == types["H"] and len(t[1]) == 1)
            if found:
                places["H"] = found[0], states.size(found[1]), found[1][1][0]
        places["G"] = places["G"][0], count * states.size((types["G"], ())), count
    for p, (t, _, _) in PARAMS.items():
        n = size if r.random() < 0.8 else r.randint(0, size)
        found = inside(places["S"][0], types["S"], lambda x: x[0] == t and len(x[1]) == 1) if overlap and r.random() < 0.5 else None
        places[p] = (found[0], states.size(found[1]), found[1][1][0]) if found else new(t, n)

    def number():
        x = r.random()
        return r.randint(0, 5) if x < 0.5 else r.choice([size, count]) if x < 0.75 else r.randint(-3, 12) if x < 0.95 else r.choice(random_buffers.NEAR)
    return memory, mask, overlap, [places[p] for p in (*PARAMS, *WRITABLE)], [number() for _ in "nmk"]


def Program_shapes(states, name):
    cache = states.__dict__.setdefault("shapes", {})
    if name not in cache:
        cache[name] = list(states.paths(name))
    return cache[name]


def expected(f, states, types, memory, places, numbers):
    after = state_model.Memory(memory)
    args = [random_buffers.View(after, at, n, t) for (at, _, n), (t, _, _) in zip(places, PARAMS.values())]
    for p, (at, _, n) in zip(WRITABLE, places[len(PARAMS):]):
        args.append(state_model.Row(states, after, at, n, types[p]) if p in "GH" else state_model.Ref(states, after, at, (types[p], ())))
    try:
        return 0, f(*args, *numbers, fuzz.Loops(1500)), after
    except fuzz.Trap as t:
        return t.args[0], fuzz.UNSET, after


VARIANTS = dict(random_buffers.VARIANTS)


def main():
    p = argparse.ArgumentParser(description="differential fuzzer for states")
    p.add_argument("--programs", type=int, default=60)
    p.add_argument("--cases", type=int, default=40)
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--ok", default="./ok")
    p.add_argument("--cc", default=os.environ.get("CC", "cc"))
    p.add_argument("--dir", default="build/fuzz-states")
    a = p.parse_args()
    os.makedirs(a.dir, exist_ok=True)
    path = lambda name: os.path.join(a.dir, name)

    compilers = {2: a.ok, 1: path("ok-near"), 0: path("ok-plain")}  # see OKLANG_PREFLIGHT in ok.c
    for level in 0, 1:
        subprocess.run([*shlex.split(a.cc), "-std=c11", "-O1", *["-DOKLANG_OPTIMIZE"] * os.path.basename(a.ok).endswith("-opt"), f"-DOKLANG_PREFLIGHT={level}", "-o", compilers[level], HERE.parent.parent / "src" / "ok.c"], check=True)
    r = random.Random(a.seed)
    count, numbers_of = len(PARAMS) + len(WRITABLE), 3
    calls = state_model.Calls(path("cases.bin"), count, numbers_of)
    seen = dict.fromkeys(("a path in a fast copy", "an index of a path that is tested", "a copy", "a clear", "a local state", "a path with 8 steps or more"), 0)
    traps = 0
    for i in range(a.programs):
        states, types, programs = random_file(r, f"p{i}")
        ok = states.source() + "".join(program.ok_source() for program in programs)
        python = "".join(program.py_source() for program in programs)
        for name, text in (f"f{i}.ok", ok), (f"f{i}.py", python):
            pathlib.Path(path(name)).write_text(text)
        texts = {}
        for level, compiler in compilers.items():
            emitted = subprocess.run([compiler, "emit", path(f"f{i}.ok")], capture_output=True, text=True)
            if emitted.returncode != 0:
                sys.exit(f"random_states: {emitted.stderr.strip()}")
            texts[level] = emitted.stdout
            if guarded.raw_arithmetic(emitted.stdout):
                sys.exit(f"random_states: arithmetic with an int32_t as it is, in {path(f'f{i}.ok')}: {guarded.raw_arithmetic(emitted.stdout)[0]}")
        seen["a path in a fast copy"] += len(re.findall(r"^ *if \(ok_f\d+(?: && ok_w\d+)?\) \{\n *for .*\n(?:(?! *\}).*\n)*?.*ok_p_\w+->f_", texts[2], re.M))
        seen["an index of a path that is tested"] += len(re.findall(r">= INT64_C\(\d+\)\) return OK_INDEX", texts[2]))
        seen["a copy"] += len(re.findall(r"= \*ok_t\d+;", texts[2]))
        seen["a clear"] += len(re.findall(r"^ {4,}ok_clear_\w+\(", texts[2], re.M))
        seen["a local state"] += len(re.findall(r"^ +ok_st_\w+ ok_v_\w+(?:\[\d+\])? = \{ 0 \};", texts[2], re.M))
        seen["a path with 8 steps or more"] += len(re.findall(r"(?:(?:->|\.)f_\w+|\[\w+(?:\(\d+\))?\]){8,}", texts[2]))
        kinds = [("row", ("" if can else "const ") + state_model.C_TYPES[t]) for t, can, _ in PARAMS.values()]
        kinds += [("row" if p in "GH" else "state", f"{'' if can else 'const '}ok_st_{types[p]}") for p, can in WRITABLE.items()] + [("number", None)] * numbers_of
        for tag, (level, change, _) in VARIANTS.items():
            text = random_buffers.instrument(change(texts[level])) + state_model.call_type(count, numbers_of) + state_model.wrapper(i, f"p{i}", kinds)
            pathlib.Path(path(f"f{i}.{tag}.c")).write_text(text)
        env = dict(state_model.RULES, MIN=fuzz.MIN, MAX=fuzz.MAX, **{f"STATES_p{i}": states})
        exec(python, env)
        for _ in range(a.cases):
            memory, mask, overlap, places, numbers = random_case(r, states, types)
            try:
                status, result, after = expected(env[f"p{i}"], states, types, memory, places, numbers)
            except (fuzz.TooLong, float_model.Unspecified):
                continue
            traps += status != 0
            calls.add(i, memory, mask, places, numbers, overlap, status, result, after)
    calls.close()
    print(f"states seed {a.seed}: {', '.join(f'{n} times {what}' for what, n in seen.items())}")
    if a.programs >= 60 and not all(seen.values()):
        sys.exit("random_states: these programs do not have all that they are for")
    pathlib.Path(path("driver.c")).write_text(state_model.call_type(count, numbers_of) + state_model.driver(a.programs, count))

    failed = False
    clang = "clang" in subprocess.run([*shlex.split(a.cc), "--version"], capture_output=True, text=True).stdout
    strict = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic", "-Wshadow", "-DOK_NO_MAIN", "-Wno-unknown-warning-option", "-Wno-tautological-compare", "-Wno-self-assign", "-Wno-array-bounds",
              "-Wno-stringop-overflow", "-Wno-stringop-overread", "-Wno-maybe-uninitialized", "-Wno-aggressive-loop-optimizations"] + ["-Wtautological-constant-out-of-range-compare"] * clang
    for tag, (_, _, flags) in VARIANTS.items():
        sources = [path(f"f{i}.{tag}.c") for i in range(a.programs)] + [path("driver.c")]

        def build(source):
            run = subprocess.run([*shlex.split(a.cc), *strict, *flags.split(), "-c", source, "-o", f"{source}.{tag}.o"], capture_output=True, text=True)
            return run.stderr if run.returncode else ""
        with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
            errors = [e for e in pool.map(build, sources) if e]
        if errors:
            sys.exit(f"random_states: {a.cc} {flags}:\n{errors[0]}")
        subprocess.run([*shlex.split(a.cc), *flags.split(), *(f"{s}.{tag}.o" for s in sources), "-o", path(tag), "-lm"], check=True)
        run = subprocess.run([path(tag), path("cases.bin")], capture_output=True, text=True, timeout=900)
        print(f"states seed {a.seed} {tag}: {run.stdout.strip()}")
        if run.returncode != 0:
            failed = True
            print("\n".join(run.stderr.splitlines()[:20]), file=sys.stderr)
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
