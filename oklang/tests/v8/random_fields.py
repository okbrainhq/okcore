#!/usr/bin/env python3
"""Differential fuzzer for buffer fields and 'ref'. Run from oklang/ (make fuzz).

The programs are those of random_states.py, but their states also have buffer fields: read-only and 'mut', of numbers and of states, alone and in
arrays, with a constant or a field as the length, also one in a state inside, and several with one length. Paths go
through them, they are passed on, whole and in part, copied and filled; is_null and len ask for them, and a 'ref' gives names to
states on the way. Behind the pointers is memory of its own, or an array in one of the states, or what another pointer or
parameter has; some are NULL, and some lengths are negative. The reference is field_model.py: status, result and every byte
of all memory must agree, and all pointers must be what they were.

The C runs in the six forms of random_buffers.py: with sanitizers and with -O3; with every preflight made to fail; with nothing computed
in int32_t in loops; and the C of two compilers with less of a preflight: one puts nothing before the loop around, and one writes each
loop once, with all checks. Each block of memory has its exact size.

  --programs N --cases N --seed N   how much, and which (default 60, 40, 1)
  --ok PATH    compiler (./ok)      --cc CC    C compiler (cc)
  --dir PATH   work files (build/fuzz-fields); a failing program stays there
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
import field_model
import float_model
import fuzz
import guarded
import random_buffers
import random_states
import state_model
from field_model import ANY, Buffer
from random_buffers import CODES, PARAMS, RANGES
from random_states import VARIANTS, WRITABLE

LENGTHS = ["U8", "I8", "U16", "I16", "U32", "I32", "I32", "I64"]  # a U64 cannot be one


def random_types(r, name):
    """Some states. The first one is plain; the last one has a buffer field."""
    while True:
        states = field_model.States()
        for i in range(r.randint(2, 4)):
            fields, size = [], 0

            def add(t):
                nonlocal size
                if size + states.size(t) <= 600:
                    fields.append((f"f{len(fields)}" if r.random() < 0.85 else r.choice(["ref", "len", "is_null", "mut", "n", "state"]) + str(len(fields)), t))
                    size += states.size(t)
                    return fields[-1][0]
                return None
            for _ in range(r.randint(1, 4)):
                x = r.random()
                inner = list(states.fields)
                base = r.choice(inner) if inner and x < 0.4 else "Bool" if x < 0.45 else r.choice(["U8", "I32", "F32", "F32", "I64"]) if x < 0.75 else r.choice(list(CODES))
                sizes = tuple(r.choice([1, 2, 3, 4, 8] if base in CODES else [1, 2, 3]) for _ in range(r.choice([0, 0, 0, 1, 1, 2])))
                if sizes and base in ("F32", "I32", "U8") and r.random() < 0.5:
                    sizes = (r.choice([12, 16]),)
                add((base, sizes))
            if i == 0:
                add((r.choice(LENGTHS), ()))
            for _ in range(r.choice([1, 1, 2, 3]) if i else 0):  # a length, and buffers that have it
                within = [(f, k) for f, t in fields if t[0] in states.fields and not t[1] for k, kt in states.fields[t[0]] if kt[0] in LENGTHS and not kt[1]]
                x = r.random()
                length = r.choice([1, 2, 8, 12]) if x < 0.25 else r.choice(within) if within and x < 0.6 else (add((r.choice(LENGTHS), ())),)
                if length == (None,):
                    continue
                for _ in range(r.choice([1, 1, 2])):
                    inner = list(states.fields)
                    elem = r.choice(inner) if r.random() < 0.3 and (not isinstance(length, int) or length <= 2) else r.choice(["F32", "F32", "F32", "U8", "I32", "I64"]) if r.random() < 0.7 else r.choice(list(CODES))
                    add((Buffer(elem, r.random() < 0.6, length), r.choice([(), (), (), (2,), (3,), (2, 2)])))
            r.shuffle(fields)  # the length can be above or below
            states.fields[f"{name}_S{i}"] = fields
        if any(isinstance(t[0], Buffer) for _, t in fields):
            return states


class Program(random_states.Program):
    def plain_states(self):
        return [s for s in self.states.fields if self.states.plain(s)]

    @classmethod
    def places(cls, name):
        cache = cls.states.__dict__.setdefault("all_places", {})
        if name not in cache:
            cache[name] = [p for p in cls.states.places(name) if len(p[0]) <= 16]
        return cache[name]

    @classmethod
    def shapes(cls, name):
        return [(steps, t) for steps, t, _ in cls.places(name)]

    def path(self, wanted, writable=False, direct=False):
        """As in random_states.py. With 'direct', a place in the memory of the root that is not the root. self.last is what kind of place it is."""
        r = self.r
        some = []
        for root, (name, can, size) in self.roots.items():
            found = [(steps, t, can if c is None else c) for steps, t, c in self.places(name)
                     if wanted(t) and (not writable or (can if c is None else c)) and len(steps) + (size is not None) <= 16 and not (direct and (ANY in steps or not steps and size is None))]
            if found and not (direct and size == "len"):
                some.append((root, size, found))
        if not some:
            return None
        root, size, found = r.choice(some)
        steps, t, can = r.choice(found)
        ok = py = root
        if size is not None:
            i = self.step((f"len({root})", f"{root}.length")) if size == "len" else self.step(self.number(size), size)
            ok, py = f"{ok}[{i[0]}]", f"{py}, {i[1]}"
        for s in steps:
            if isinstance(s, str) and s != ANY:
                ok, py = f"{ok}.{s}", f"{py}, {s!r}"
                continue
            i = self.step(self.number(s), s) if s != ANY else self.step((f"len({ok})", f"length_of({py})")) if len(ok) < 300 and r.random() < 0.8 else self.number(0)
            ok, py = f"{ok}[{i[0]}]", f"{py}, {i[1]}"
        self.last = t, can
        return ok, py

    # ---------- expressions

    def length(self):
        if self.r.random() < 0.12:
            p = self.path(lambda t: isinstance(t[0], Buffer) and not t[1])
            if p:
                return (f"len({p[0]})", f"length_of({p[1]})")
        return super().length()

    def test(self, depth):
        if self.r.random() < 0.08:
            p = self.path(lambda t: isinstance(t[0], Buffer) and not t[1])
            if p:
                return (f"is_null({p[0]})", f"is_null({p[1]})")
        return super().test(depth)

    def field(self, t, writable):
        """A buffer field of these elements as an argument: all of it, or a part."""
        r = self.r
        p = self.path(lambda x: isinstance(x[0], Buffer) and x[0].elem == t and not x[1] and (x[0].can or not writable))
        if not p or r.random() < 0.6:
            return p and (p[0], f"view({p[1]})")
        n = f"len({p[0]})", f"length_of({p[1]})"
        a = self.number(0) if r.random() < 0.5 else self.limit(self.value(1), self.number(0), n)
        b = n if r.random() < 0.6 else self.lower(self.arith("+", a, self.number(r.randint(0, 4))), n)
        return f"{p[0]}[{a[0]}..{b[0]}]", f"cut(({p[1]},), {a[1]}, {b[1]})"

    def view(self, t, writable):
        if self.r.random() < 0.45 and not self.whole:
            v = self.field(t, writable)
            if v:
                return v
        return super().view(t, writable)

    def row(self, name, writable, whole=False):
        v = self.field(name, writable) if self.r.random() < 0.4 else None
        return v if v and not (whole and v[0].endswith("]")) else super().row(name, writable, whole)

    # ---------- statements

    def move(self, depth):
        r = self.r
        if r.random() < 0.7:
            super().move(depth)
            return
        t = r.choice(["F32", "F32", "U8", "I32", "I64", *self.plain_states()])
        to, start = self.field(t, True), self.field(t, False)
        if not to or to[0].endswith("]"):
            return
        if t in CODES and r.random() < 0.5:
            v = self.fitting(t)
            if v:
                self.line(depth, f"fill({to[0]}, {v[0]});", f"fill({to[1]}, {v[1]})")
        elif start and not start[0].endswith("]"):
            if r.random() < 0.8:
                n = f"min(len({to[0]}), len({start[0]}))", f"min({to[1]}.length, {start[1]}.length)"
                to, start = ((f"{v[0]}[0..{n[0]}]", f"{v[1]}.slice(0, {n[1]})") for v in (to, start))
            self.line(depth, f"copy({to[0]}, {start[0]});", f"copy({to[1]}, {start[1]})")

    def over(self, depth):
        """A loop over a buffer field, with the field in the loop or a name for a number of it."""
        r = self.r
        p = self.path(lambda t: isinstance(t[0], Buffer) and not t[1] and t[0].elem in ("F32", "I32", "I64") and t[0].can)
        if not p:
            return
        i, t = self.new("i"), self.last[0][0].elem
        n = (f"len({p[0]})", f"length_of({p[1]})")
        if r.random() < 0.3:  # beyond the end
            n = self.arith("+", n, self.number(1))
        if r.random() < 0.5:
            name = self.new("t")
            self.line(depth, f"let {name} = {n[0]};", f"{name} = {n[1]}")
            n = name, name
        self.line(depth, f"for {i} in 0..{n[0]} {{", f"for {i} in loop(0, {n[1]}):")
        self.indexes.append(i)
        if r.random() < 0.7:
            old = f"{p[0]}[{i}]", f"load({p[1]}, {i})"
            v = (f"{old[0]} + {t.lower()}({i})", f"real_{t}('+', {old[1]}, {t.lower()}({i}))") if t == "F32" else self.bits("^", old, (i, i))
            self.line(depth + 1, f"{p[0]}[{i}] = {v[0]};", f"store(({p[1]}, {i}), {v[1]})")
        self.store(depth + 1)
        self.indexes.pop()
        self.line(depth, "}", "    pass")

    def block(self, depth, count, loops):
        roots = dict(self.roots)
        if not self.extra:
            self.fields(depth, loops)
        super().block(depth, count, loops)
        self.roots = roots

    def declare(self, depth):  # once in a while, so that a 'ref' can also come later in a block
        if self.r.random() < 0.5:
            self.name_state(depth)
            return None
        return super().declare(depth)

    def name_state(self, depth):
        p = self.path(lambda t: t[0] in self.states.fields and not t[1], direct=True)
        if p:
            (name, _), can = self.last
            e = self.new("e")
            self.line(depth, f"ref {e} = {p[0]};", f"{e} = resolve({p[1]})")
            self.roots[e] = name, can, None

    def fields(self, depth, loops):
        if self.r.random() < 0.35:
            self.name_state(depth)
        if loops < 2 and self.loops < 7 and self.r.random() < 0.2:
            self.loops += 1
            self.over(depth)


def random_file(r, name, random_types=random_types, Program=Program):
    states = Program.states = random_states.Program.states = random_types(r, name)
    names = list(states.fields)
    big = names[-1]
    inner = [t[0] for _, t in states.paths(big) if t[0] in states.fields]
    Program.types = {"S": big, "T": big if r.random() < 0.6 else r.choice(names), "R": r.choice([big, *inner]), "G": r.choice(names), "H": r.choice(names)}
    if r.random() < 0.5:
        Program.types["H"] = Program.types["G"]
    helpers = []
    for i in range(r.choice([1, 2, 3])):
        helpers.append(Program(r, f"{name}_{i}", tuple(helpers), helper=True))
    return states, dict(Program.types), helpers + [Program(r, name, helpers)]


# ---------------------------------------------------------------- random calls

def random_case(r, states, types):
    """The memory of a call, (number of the pointer, length) of each parameter, and the numbers."""
    world = field_model.World(states)
    small, places = r.random() < 0.85, {}
    alias, odd = r.choice([0, 0.4, 0.8]), r.choice([0, 0, 0.02, 0.2])

    def new(name, count):
        at = world.block(name, state_model.random_bytes(r, states, name, count, small), count)
        for k in range(count):
            world.fill(r, name, at + k * states.size((name, ())), alias=alias, odd=odd)
        return at
    s = new(types["S"], 1)
    places["S"] = world.target(s), 1
    root = field_model.Place(states, world.memory, s, (types["S"], ()))
    for p in "TR":  # often the same state, or one inside it that has no length of S
        some = [steps for steps, t, can in states.places(types["S"]) if t == (types[p], ()) and can is None and ANY not in steps]
        at = r.choice(list(field_model.every(root, r.choice(some)))).offset if some and r.random() < alias else new(types[p], 1)
        places[p] = world.target(at), 1
    for p in "GH":
        n = r.choice([1, 2, 3, 4, 4]) if r.random() >= odd else 0
        same = [(at, count) for at, count in world.pools.get(types[p], ()) if count >= n]
        if same and r.random() < alias:
            at, count = r.choice(same)
            at += r.randint(0, count - n) * states.size((types[p], ()))
        else:
            at = new(types[p], n)
            world.pools.setdefault(types[p], []).append((at, n))
        places[p] = (world.target(at) if n or r.random() < 0.5 else 0), n
    size = r.choice([12, 12, 16, 16, 40]) if r.random() < 0.85 else r.choice([0, 1, 5])
    for p, (t, _, _) in PARAMS.items():
        n = size if r.random() < 0.8 else r.randint(0, size)
        places[p] = world.buffer(r, t, n, alias) if n or r.random() < 0.5 else 0, n

    def number():
        x = r.random()
        return r.randint(0, 5) if x < 0.5 else r.choice([size, 2]) if x < 0.75 else r.randint(-3, 12) if x < 0.95 else r.choice(random_buffers.NEAR)
    return world, [places[p] for p in (*PARAMS, *WRITABLE)], [number() for _ in "nmk"]


def expected(f, states, types, world, places, numbers):
    after = world.after()
    at = lambda target: world.targets[target - 1][0] if target else 0
    args = [state_model.View(after, at(k), n, t) for (k, n), (t, _, _) in zip(places, PARAMS.values())]
    for p, (k, n) in zip(WRITABLE, places[len(PARAMS):]):
        args.append(field_model.Rows(states, after, at(k), n, types[p]) if p in "GH" else field_model.Place(states, after, at(k), (types[p], ())))
    try:
        return 0, f(*args, *numbers, fuzz.Loops(1500)), after
    except fuzz.Trap as t:
        return t.args[0], fuzz.UNSET, after


class Fields:
    """What main() makes programs of. random_views.py has another one."""
    name, what = "fields", "buffer fields"

    def random_file(self, r, name):
        return random_file(r, name)

    def source(self, directory, name, states):
        """What comes before the functions of a program."""
        return states.source()

    def c_type(self, states, name):
        return f"ok_st_{name}"

    def seen(self, text):
        """How often the C of a program has what this is for."""
        return {
            "a buffer field": text.count(" = ok_extent("),
            "a buffer field in a loop with a fast copy": len(re.findall(r"^ *if \(ok_f\d+(?: && ok_w\d+)?\) \{\n *for .*\n(?:(?! *\}).*\n)*?.*ok_extent\(", text, re.M)),
            "a buffer behind another one": len(re.findall(r"= ok_t\d+\[.*\]\.f_\w+(?:\[.*\])*;\n.*ok_extent\(", text)),
            "a ref": len(re.findall(r"\*const ok_v_e\d+ = &", text)),
            "a ref that is read-only": len(re.findall(r"const ok_st_\w+ \*const ok_v_e\d+ = &", text)),
            "is_null": text.count(" == NULL;"),
            "a length in a state inside": len(re.findall(r"ok_extent\(ok_t\d+, .*f_\w+\.f_\w+\)", text)),
            "a store below a read-only state": len(re.findall(r"^ +(?!const )\w+ \*const ok_t\d+ = \(?\*?ok_p_[RH]\b", text, re.M)),
        }


def main(kind=Fields()):
    p = argparse.ArgumentParser(description=f"differential fuzzer for {kind.what}")
    p.add_argument("--programs", type=int, default=60)
    p.add_argument("--cases", type=int, default=40)
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--ok", default="./ok")
    p.add_argument("--cc", default=os.environ.get("CC", "cc"))
    p.add_argument("--dir", default=f"build/fuzz-{kind.name}")
    a = p.parse_args()
    os.makedirs(a.dir, exist_ok=True)
    path = lambda name: os.path.join(a.dir, name)

    compilers = {2: a.ok, 1: path("ok-near"), 0: path("ok-plain")}  # see OKLANG_PREFLIGHT in ok.c
    for level in 0, 1:
        subprocess.run([*shlex.split(a.cc), "-std=c11", "-O1", *["-DOKLANG_OPTIMIZE"] * os.path.basename(a.ok).endswith("-opt"), f"-DOKLANG_PREFLIGHT={level}", "-o", compilers[level], HERE.parent.parent / "src" / "ok.c"], check=True)
    r = random.Random(a.seed)
    count, numbers_of = len(PARAMS) + len(WRITABLE), 3
    calls = field_model.Calls(path("cases.bin"), count, numbers_of)
    seen = dict.fromkeys(kind.seen(""), 0)
    traps = 0
    for i in range(a.programs):
        states, types, programs = kind.random_file(r, f"p{i}")
        ok = kind.source(a.dir, f"p{i}", states) + "".join(program.ok_source() for program in programs)
        python = "".join(program.py_source() for program in programs)
        for name, text in (f"f{i}.ok", ok), (f"f{i}.py", python):
            pathlib.Path(path(name)).write_text(text)
        texts = {}
        for level, compiler in compilers.items():
            emitted = subprocess.run([compiler, "emit", path(f"f{i}.ok")], capture_output=True, text=True)
            if emitted.returncode != 0:
                sys.exit(f"random_{kind.name}: {emitted.stderr.strip()}")
            texts[level] = emitted.stdout
            if guarded.raw_arithmetic(emitted.stdout):
                sys.exit(f"random_{kind.name}: arithmetic with an int32_t as it is, in {path(f'f{i}.ok')}: {guarded.raw_arithmetic(emitted.stdout)[0]}")
        for what, n in kind.seen(texts[2]).items():
            seen[what] += n
        kinds = [("row", ("" if can else "const ") + state_model.C_TYPES[t]) for t, can, _ in PARAMS.values()]
        kinds += [("row" if p in "GH" else "state", f"{'' if can else 'const '}{kind.c_type(states, types[p])}") for p, can in WRITABLE.items()] + [("number", None)] * numbers_of
        for tag, (level, change, _) in VARIANTS.items():
            text = random_buffers.instrument(change(texts[level])) + field_model.call_type(count, numbers_of) + state_model.wrapper(i, f"p{i}", kinds)
            pathlib.Path(path(f"f{i}.{tag}.c")).write_text(text)
        env = dict(field_model.RULES, MIN=fuzz.MIN, MAX=fuzz.MAX, **{f"STATES_p{i}": states})
        exec(python, env)
        for _ in range(a.cases):
            world, places, numbers = random_case(r, states, types)
            try:
                status, result, after = expected(env[f"p{i}"], states, types, world, places, numbers)
            except (fuzz.TooLong, float_model.Unspecified):
                continue
            traps += status != 0
            calls.add(i, world, places, numbers, status, result, after)
    calls.close()
    print(f"{kind.name} seed {a.seed}: {', '.join(f'{n} times {what}' for what, n in seen.items())}")
    if a.programs >= 60 and not all(seen.values()):
        sys.exit(f"random_{kind.name}: these programs do not have all that they are for")
    pathlib.Path(path("driver.c")).write_text(field_model.call_type(count, numbers_of) + field_model.driver(a.programs, count))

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
            sys.exit(f"random_{kind.name}: {a.cc} {flags}:\n{errors[0]}")
        subprocess.run([*shlex.split(a.cc), *flags.split(), *(f"{s}.{tag}.o" for s in sources), "-o", path(tag), "-lm"], check=True)
        run = subprocess.run([path(tag), path("cases.bin")], capture_output=True, text=True, timeout=900)
        print(f"{kind.name} seed {a.seed} {tag}: {run.stdout.strip()}")
        if run.returncode != 0:
            failed = True
            print("\n".join(run.stderr.splitlines()[:20]), file=sys.stderr)
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
