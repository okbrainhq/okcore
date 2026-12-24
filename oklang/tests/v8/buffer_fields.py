#!/usr/bin/env python3
"""Tests of buffer fields and 'ref' (L4, L22 and L23), with src/ok.c: python3 tests/v8/buffer_fields.py

  - programs that must be refused, for every rule: among them every way to change the length of a buffer field, or a state that it is in
    (field_cases.py); and those that must not,
  - states with a buffer field are not plain, with real programs (condition K3a-1),
  - the layout: hand-written C structs, the reference model, and a target where a pointer has 4 bytes,
  - functions that are written twice, in OkLang and in Python with field_model.py: the order of evaluation, authority, NULL, lengths below
    0, ref, and loops that write to what they read. Status, result, every byte of all memory, and all pointers,
  - the outputs of a mixer as in bm_mix_io: many buffer fields that are the same memory, or overlap, or are NULL,
  - the length of a buffer for every type that the field with it can have, at its ends,
  - fields.ok with fields.c: what C owes a running call, what happens if it does not keep it, and calls inside calls,
  - condition K3b-G0: a function that gets buffer fields has the same C, the same fast copies and the same vectorized loops as with buffer
    parameters; and what is left in a loop that uses the field itself.

Random programs are in random_fields.py. Everything runs for both builds of the compiler; functions run in all modes of run.py, and with
sanitizers also without the fast copies, without the narrow ones, and with two compilers that have less of a preflight.

  --rounds N      random inputs for each function that is written twice; 60 if omitted
  --seed N        seed of these
"""
import argparse
import pathlib
import random
import re
import shutil
import sys
import tempfile

sys.dont_write_bytecode = True  # no __pycache__ in the source tree
HERE = pathlib.Path(__file__).resolve().parent
import buffers  # it makes the other directories importable
v8, base = buffers.v8, buffers.base
from run import BUILDS, CC, C_FLAGS, SANITIZE, build, check, run
import field_cases as cases
import guarded
other = sys.modules["fuzz"]  # ../records/fuzz.py; the generators of random programs mean ../fuzz.py
fuzz = v8.load("fuzz", HERE.parent / "fuzz.py")
import field_model as model
import random_fields
import state_model
sys.modules["fuzz"] = other
Buffer = model.Buffer
WARNINGS = buffers.floats.WARNINGS


def states_of(fields):
    states = model.States()
    states.fields.update(fields)
    return states


class Tests(buffers.Tests):
    def errors(self):
        for files, at, message in cases.ERRORS:
            self.refused(self.program(files), at, message, files)

    def valid(self):
        for source, signature in cases.VALID:
            path = self.program({"valid": source})
            r = self.compiler("check", path)
            check((r.returncode, r.stdout, r.stderr) == (0, signature + "\n", ""), f"check: {source!r}\n  {r.stdout}{r.stderr}")
            if r.returncode == 0:
                self.generate(path)
                self.compile_module("valid", ["-O2"], "-D_GNU_SOURCE", *WARNINGS)
        path = self.program({"root": "use a;\nuse b;\nstate Q { s: S[2], p: P, w: mut S[] len p.n }\nfn f(q: mut Q, s: S) -> Int { q.w[1].k = 2; ref t = q.s[1]; return get(t) + len(q.w); }",
                             "a": "state S { x: U8[] len 3, k: I32 }\nfn get(s: S) -> Int { return s.x[2]; }", "b": "state P { n: I16 }"})
        self.generate(path)
        self.compile_module("root", ["-O2"])

    def not_plain(self):
        """Condition K3a-1: the states of K3a's test have a buffer field here, and no switch of the compiler is needed."""
        for statement, at, message in cases.NOT_PLAIN:
            self.refused(self.program({"root": cases.NOT_PLAIN_HEAD + statement + "\n}"}), f"4:{at}", message, statement)
        self.generate(self.program({"fine": cases.NOT_PLAIN_HEAD + cases.STILL_FINE + "\n}"}))
        self.compile_module("fine", ["-O2"], *WARNINGS)

    # ---------------------------------------------------------------- layout

    def layout(self):
        """Size, alignment, offsets and types of all fields, against structs that are written by hand and against the model."""
        states = states_of({**cases.twin_states(Buffer), "Coef0": [("x", ("F32", ()))], "Odd": [("a", ("U8", ())), ("p", (Buffer("U8", False, 3), ())), ("b", ("U8", ()))], "Odds": [("a", ("Bool", ())), ("o", ("Odd", (3,))), ("q", (Buffer("Odd", True, ("n",)), (2, 1, 3))), ("n", ("I8", ()))],
                            "Small": [("p", (Buffer("I64", True, ("n",)), ())), ("n", ("U16", ())), ("m", ("U16", ()))], "Smalls": [("s", ("Small", (3,))), ("c", ("U8", ()))]})
        states.fields.update({f"Io{k}" if k in states.fields else k: v for k, v in cases.io_states(Buffer).items()})
        rnd = random.Random(self.options.seed)
        for i in range(25):
            states.fields.update(random_fields.random_types(rnd, f"r{i}").fields)
        self.generate(self.program({"layout": states.source() + "fn f(x: Int) -> Int { return x; }\n"}))
        out = ['#include "layout.h"', "#include <string.h>"]
        for name, fields in states.fields.items():
            offsets, _ = states.offsets(name)

            def c_type(t):
                b = t[0]
                if isinstance(b, Buffer):
                    return f"{'' if b.can else 'const '}{model.state_model.C_TYPES.get(b.elem) or 'struct ' + b.elem} *"
                return (model.state_model.C_TYPES.get(b) or "struct " + b) + " "
            dims = lambda t: "".join(f"[{n}]" for n in t[1])
            out.append(f"struct {name} {{ {' '.join(f'{c_type(t)}{f}{dims(t)};' for f, t in fields)} }};")
            size, align = states.size((name, ())), states.align(name)
            out.append(f"_Static_assert(sizeof(struct {name}) == {size} && sizeof(ok_st_{name}) == {size} && _Alignof(struct {name}) == {align} && _Alignof(ok_st_{name}) == {align}, \"{name}\");")
            for f, t in fields:
                out.append(f"_Static_assert(offsetof(struct {name}, {f}) == {offsets[f]} && offsetof(ok_st_{name}, f_{f}) == {offsets[f]} && _Generic(&((ok_st_{name} *)0)->f_{f}, {c_type(t).replace('struct ', 'ok_st_')}(*){dims(t)}: 1, default: 0), \"{name}.{f}\");")
        out.append("int main(void) { return 0; }")
        (self.tmp / "layout.c").write_text("\n".join(out) + "\n")
        build(*C_FLAGS, "-I", self.tmp, "-o", self.tmp / "layout", self.tmp / "layout.c", self.compile_module("layout", ["-O2"]))
        if shutil.which("c++"):
            (self.tmp / "layout.cc").write_text('#include "layout.h"\nstatic_assert(sizeof(ok_st_M) == sizeof(ok_st_M), "");\n')
            r = run("c++", "-std=c++11", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-c", "-o", self.tmp / "layout.cc.o", self.tmp / "layout.cc")
            check(r.returncode == 0, f"the header in C++\n{r.stderr[:2000]}")
        # A pointer of 4 bytes: the C compiler for such a target agrees, and one for a target with other alignments does not.
        small = 0
        if shutil.which("clang"):
            for target, good in ("armv7a-none-eabi", True), ("riscv32-unknown-elf", True), ("mipsel-unknown-elf", True), ("i386-unknown-elf", False), ("aarch64-none-elf", True), ("x86_64-unknown-elf", True):
                r = run("clang", f"--target={target}", "-std=c11", "-ffreestanding", "-Wall", "-Wextra", "-Werror", "-I", self.tmp, "-fsyntax-only", "-x", "c", self.tmp / "layout.h")
                if "unable to create target" in r.stderr or "unknown target" in r.stderr:
                    continue
                check((r.returncode == 0) == good and (good or "OkLang needs another layout of state" in r.stderr), f"the header for {target}\n{r.stderr[:1500]}")
                small += good and "64" not in target
            check(small > 0, "no target with pointers of 4 bytes")
        r = run(*CC, "-std=c11", "-fpack-struct=1", "-I", self.tmp, "-fsyntax-only", self.tmp / "layout.c")
        check(r.returncode != 0 and "OkLang needs another layout of state" in r.stderr, f"packed structs: {r.stderr[:300]}")
        print(f"{self.name()}: the layout of {len(states.fields)} states, {sum(map(len, states.fields.values()))} fields, also on {small} targets with small pointers")

    # ---------------------------------------------------------------- calls

    def lesser(self, level):
        """The compiler with less of a preflight."""
        path = self.tmp / f"{self.name()}-{level}"
        if not path.exists():
            build(*C_FLAGS, "-O1", *BUILDS[self.name()][0], f"-DOKLANG_PREFLIGHT={level}", "-o", path, v8.ROOT / "src" / "ok.c")
        return path

    def call_all(self, name, source, states, functions, calls, about):
        """functions: (name, parameters, whether it has a result), a parameter is (kind, type, whether it can be changed). calls: the arguments of Calls.add."""
        count, numbers = max(sum(p[0] != "number" for p in ps) for _, ps, _ in functions), max(1, *(sum(p[0] == "number" for p in ps) for _, ps, _ in functions))
        path = self.program({name: source})
        text = self.generate(path).read_text()
        check(not guarded.raw_arithmetic(text), f"{about}: arithmetic with an int32_t as it is: {guarded.raw_arithmetic(text)[:3]}")
        kinds = [[(k, t and f"{'' if can else 'const '}{state_model.C_TYPES.get(t) or 'ok_st_' + t}") for k, t, can in ps] for _, ps, _ in functions]
        (self.tmp / f"{name}.calls.c").write_text(f'#include "{name}.h"\n' + model.call_type(count, numbers) + "".join(state_model.wrapper(i, f, kinds[i], result) for i, (f, _, result) in enumerate(functions)) + model.driver(len(functions), count))
        file = model.Calls(self.tmp / f"{name}.bin", count, numbers)
        for call in calls:
            file.add(*call)
        file.close()
        sanitized = [m for m in self.modes if any("sanitize" in flag for flag in m)]
        sets = [("", self.modes, text)]
        if guarded.LOOP in text:
            sets.append(("without fast copies", sanitized, guarded.without_fast(text)))
        if guarded.NARROW in text:
            sets.append(("without narrow copies", sanitized, guarded.not_narrow(text)))
        for level, what in (1, "with nothing before the loop around"), (0, "without a preflight"):
            sets.append((what, sanitized, run(self.lesser(level), "emit", path).stdout))
        ran = ""
        for what, modes, changed in sets:
            for mode in modes:
                (self.tmp / f"{name}.gen.c").write_text(guarded.counting(changed) if mode in sanitized else changed)
                build(*C_FLAGS, *mode, "-I", self.tmp, "-o", self.tmp / name, self.tmp / f"{name}.calls.c", self.compile_module(name, mode))
                r = run(self.tmp / name, self.tmp / f"{name}.bin")
                check(r.returncode == 0 and not r.stderr and r.stdout.startswith(f"{len(calls)} calls"), f"{about} {what} {mode}: {r.returncode}\n{r.stdout[:1000]}{r.stderr[:3000]}")
                ran = ran or r.stdout.split(";")[0]
        return ran

    @staticmethod
    def expect(function, world, args, numbers):
        """(status, result, the memory after the call); args makes the arguments from that memory. None if a loop takes too long."""
        after = world.after()
        try:
            return 0, function(*args(after), *numbers, fuzz.Loops(3000)), after
        except fuzz.Trap as trap:
            return trap.args[0], fuzz.UNSET, after
        except fuzz.TooLong:
            return None

    def twins(self):
        rnd = random.Random(self.options.seed)
        states = states_of(cases.twin_states(Buffer))
        head = "m: mut M, k: M, x: mut F32[], b: mut U8[], i: Int, j: Int, v: Int"
        source = states.source() + cases.TWIN_HELPERS + "".join(f"fn twin{n}({head}) -> Int {{ {ok} }}\n" for n, (ok, _) in enumerate(cases.TWINS))
        env = dict(model.RULES, STATES=states)
        exec(cases.TWIN_PYTHON + "".join(f"def twin{n}(m, k, x, b, i, j, v, loop):\n  {python}\n" for n, (_, python) in enumerate(cases.TWINS)), env)
        params = [("state", "M", True), ("state", "M", False), ("row", "F32", True), ("row", "U8", True)] + [("number", None, False)] * 3
        calls, endings, nulls = [], {}, 0
        for n in range(len(cases.TWINS)):
            for turn in range(self.options.rounds * 20):
                if turn >= self.options.rounds and 0 in endings.get(n, ()):  # one of them ends without an error
                    break
                world = model.World(states)
                alias, odd = rnd.choice([0, 0.5, 0.9]), rnd.choice([0, 0, 0.1, 0.3])
                at = [world.block("M", state_model.random_bytes(rnd, states, "M", 1), 1)]
                world.fill(rnd, "M", at[0], alias=alias, odd=odd)
                if rnd.random() < 0.5:
                    at.append(world.block("M", state_model.random_bytes(rnd, states, "M", 1), 1))
                    world.fill(rnd, "M", at[1], alias=alias, odd=odd)
                if turn % 4 == 0:  # the one with a constant as its length: that says nothing about how many elements there are
                    world.set(model.Place(states, world.memory, at[0], ("M", ())).step("tab").offset, 0)
                sizes = rnd.choice([12, 12, 16]), 12
                places = [(world.target(at[0]), 1), (world.target(at[-1]), 1), (world.buffer(rnd, "F32", sizes[0], alias), sizes[0]), (world.buffer(rnd, "U8", 12, alias), 12)]
                numbers = [rnd.choice([0, 1, 1, 2, 3, -1]), rnd.choice([0, 0, 1, 1, 2, -1]), rnd.choice([0, 1, 1, 2, 3, 3, 4, 8, 11, 12, 13, -1, 255, 256, 65536, fuzz.MAX])]
                where = [world.targets[t - 1][0] for t, _ in places]
                got = self.expect(env[f"twin{n}"], world, lambda after: [model.Place(states, after, p, ("M", ())) for p in where[:2]] + [model.View(after, where[2], sizes[0], "F32"), model.View(after, where[3], 12, "U8")], numbers)
                if got:
                    calls.append((n, world, places, numbers, *got))
                    endings.setdefault(n, set()).add(got[0])
        never = [cases.TWINS[n][0] for n in range(len(cases.TWINS)) if 0 not in endings.get(n, ())]
        check(not never, f"no call without an error: {never}")
        check(sum(len(e) > 1 for e in endings.values()) > len(cases.TWINS) * 0.8, "functions that also end with an error")
        ran = self.call_all("twins", source, states, [(f"twin{n}", params, True) for n in range(len(cases.TWINS))], calls, "functions with buffer fields")
        print(f"{self.name()}: {len(cases.TWINS)} functions with buffer fields, {ran}")

    def mix_io(self):
        """The outputs of a block can be the same buffer, or overlap, with each other and with what the mixer reads: 'may share a buffer', says bm_mixer.h. The
        mixer writes through 22 pointers of two states, one of which can only be read."""
        rnd = random.Random(self.options.seed)
        states = states_of(cases.io_states(Buffer))
        env = dict(model.RULES)
        exec(cases.IO_PYTHON, env)
        calls, shared, good = [], 0, 0
        for turn in range(self.options.rounds * 12):
            world = model.World(states)
            frames = rnd.choice([1, 5, 16, 16, 33])
            mixer, io = world.block("Mixer", state_model.random_bytes(rnd, states, "Mixer", 1), 1), world.block("Io", state_model.random_bytes(rnd, states, "Io", 1), 1)
            alias = rnd.choice([0, 0.7, 0.95, 1])
            for t in range(3):
                for s in range(2):
                    c = model.state_model.resolve(model.Place(states, world.memory, mixer, ("Mixer", ())), "trk", t, "gain", s)
                    length = rnd.choice([0, 4, 40])
                    for field, v in ("len", length), ("pos", rnd.randint(0, length)), ("target", rnd.choice([0.0, 1.0, 0.75])):
                        state_model.store((c, field), v)
            world.fill(rnd, "Mixer", mixer, (frames,), alias=rnd.choice([0, 0, 0.5]), odd=rnd.choice([0, 0, 0.1]))
            if rnd.random() < 0.5:  # one large block, and everything somewhere in it
                world.pools["F32"] = [(world.block("F32", state_model.random_bytes(rnd, states, "F32", 2 * frames), 2 * frames), 2 * frames)]
            world.fill(rnd, "Io", io, (frames,), alias=alias, odd=rnd.choice([0, 0.2, 0.5]))
            shared += len({at for at, _ in world.targets}) < len(world.targets)
            places = [(world.target(mixer), 1), (world.target(io), 1)]
            for f, name in enumerate(("mix", "direct")):
                numbers = [rnd.choice([frames, frames, frames, frames - 1, 0, frames + 1, -1])]
                status, result, after = self.expect(lambda m, i, n, loop: env[name](m, i, n), world, lambda after: [model.Place(states, after, mixer, ("Mixer", ())), model.Place(states, after, io, ("Io", ()))], numbers)
                good += status == 0
                calls.append((f, world, places, numbers, status, result, after))
        check(shared > self.options.rounds * 4 and good > len(calls) / 3, f"{shared} calls with outputs that share memory, {good} without an error")
        params = [("state", "Mixer", True), ("state", "Io", False), ("number", None, False)]
        ran = self.call_all("mixio", states.source() + cases.IO, states, [("mix", params, True), ("direct", params, True)], calls, "outputs that share memory")
        print(f"{self.name()}: a mixer with 22 outputs, {shared} times with shared memory, {ran}")

    def lengths(self):
        """A length of each type, at its ends; with and without a pointer. Only elements that are there are read."""
        source, functions, calls, states, env = "", [], [], model.States(), dict(model.RULES)
        python = """
def ends(s, i, j): return fit(wrap_mul(length_of(s, 'b'), 4) + (2 if is_null(s, 'b') else 0) + (1 if length_of(s, 'b') < 256 else 0))
def part(s, i, j): return cut((s, 'b'), i, j).length
def at(s, i, j): return load(s, 'b', i)
def put(s, i, j): store((s, 'b', i), j); return load(s, 'b', 0)
def loop5(s, i, j):
    n = 0
    for k in range(min(length_of(s, 'b'), 5)): n += load(s, 'b', k)
    return n
def past(s, i, j):
    n = length_of(s, 'b')
    return 0 if n == 0 else load(s, 'b', n)
"""
        exec(python, env)
        ok = {"ends": "return wrap_mul(len(s.b), 4) + (if is_null(s.b) then 2 else 0) + (if len(s.b) < 256 then 1 else 0);", "part": "return len(s.b[i..j]);", "at": "return s.b[i];", "put": "s.b[i] = j; return s.b[0];",
              "loop5": "var n = 0; for k in 0..len(s.b) { if k == 5 { break; } n = n + s.b[k]; } return n;", "past": "let n = len(s.b); if n == 0 { return 0; } return s.b[n];"}
        for t, (lo, hi) in state_model.RANGES.items():
            if t == "U64":  # refused: see field_cases.py
                continue
            states.fields[f"In{t}"] = [("c", ("U8", ())), ("n", (t, ()))]
            states.fields[f"Of{t}"] = [("n", (t, ())), ("b", (Buffer("U8", True, ("n",)), ()))]
            states.fields[f"By{t}"] = [("b", (Buffer("U8", True, ("in", "n")), ())), ("in", (f"In{t}", ()))]
            for name in f"Of{t}", f"By{t}":
                for f in ok:
                    functions.append((f"{f}{name}", [("state", name, False)] + [("number", None, False)] * 2, True))
                    for n in sorted({v for v in (lo, lo + 1, -1, 0, 1, 5, 6, 7, 127, 128, 255, 256, hi - 1, hi, 2**31, -2**31, 2**32) if lo <= v <= hi}):
                        for null in False, True:
                            for i, j in (0, 0), (0, 5), (5, 6), (6, 7), (-1, 3), (0, n), (n, n), (n - 1, 9), (n, fuzz.MAX), (fuzz.MIN, 0):
                                there = min(max(n, 0), 9)
                                if not (fuzz.MIN <= i <= fuzz.MAX and fuzz.MIN <= j <= fuzz.MAX) or (f in ("at", "put") and there <= i < n and not null) or (f == "past" and not null and n > 9 and n > 300):
                                    continue
                                world = model.World(states)
                                s = world.block(name, state_model.random_bytes(random.Random(1), states, name, 1), 1)
                                place = model.Place(states, world.memory, s, (name, ()))
                                state_model.store((place, *(("n",) if name[:2] == "Of" else ("in", "n"))), n)
                                if not null:
                                    world.set(place.step("b").offset, world.target(world.block("U8", bytearray(range(1, there + 1)), there)))
                                calls.append((len(functions) - 1, world, [(world.target(s), 1)], [i, j], *self.expect(lambda s, i, j, loop: env[f](s, i, j), world, lambda after: [model.Place(states, after, s, (name, ()))], [i, j])))
        # What is known about the largest length decides which sums need no test: one more than fits, and exactly what fits.
        states.fields["OfConst"] = [("b", (Buffer("U8", True, 300), ()))]
        for name in [n for n in states.fields if n[:2] in ("Of", "By")]:
            hi = 300 if name == "OfConst" else state_model.RANGES[name[2:]][1]
            for more in 0, 1:
                k = fuzz.MAX - hi + more
                if k > fuzz.MAX:
                    continue
                functions.append((f"most{more}{name}", [("state", name, False)] + [("number", None, False)] * 2, True))
                source += f"fn most{more}{name}(s: {name}, i: Int, j: Int) -> Int {{ return len(s.b) + {k}; }}\n"
                for n in (hi, hi - 1, 0) if name != "OfConst" else (300,):
                    world = model.World(states)
                    s = world.block(name, state_model.random_bytes(random.Random(1), states, name, 1), 1)
                    place = model.Place(states, world.memory, s, (name, ()))
                    if name != "OfConst":
                        state_model.store((place, *(("n",) if name[:2] == "Of" else ("in", "n"))), n)
                    world.set(place.step("b").offset, world.target(world.block("U8", bytearray(300), 300)))
                    calls.append((len(functions) - 1, world, [(world.target(s), 1)], [0, 0], *self.expect(lambda s, i, j, loop: fuzz.fit(model.length_of(s, "b") + k), world, lambda after: [model.Place(states, after, s, (name, ()))], [0, 0])))
        for name in states.fields:
            if name[:2] != "In" and name != "OfConst":
                source += "".join(f"fn {f}{name}(s: {name}, i: Int, j: Int) -> Int {{ {text} }}\n" for f, text in ok.items())
        ran = self.call_all("lengths", states.source() + source, states, functions, calls, "lengths at the ends of their type")
        print(f"{self.name()}: {len(functions)} functions with lengths of 7 types, {ran}")

    # ---------------------------------------------------------------- what C owes a call

    def promises(self):
        self.generate(HERE / "fields.ok")
        for mode in self.modes:
            build(*C_FLAGS, *mode, "-I", self.tmp, "-o", self.tmp / "fields", HERE / "fields.c", self.compile_module("fields", mode, *WARNINGS))
            r = run(self.tmp / "fields")
            check(r.returncode == 0 and not r.stdout and not r.stderr, f"fields.c {mode}: {r.returncode}\n{r.stdout[:2000]}{r.stderr[:2000]}")
            if any("address" in flag for flag in mode):  # what the language cannot see, a sanitizer does
                for n in "123":
                    r = run(self.tmp / "fields", "moved", n)
                    check(r.returncode != 0 and "heap-use-after-free" in r.stderr and "ok_fn_fd_" in r.stderr, f"memory that moves under a view, {n}: {r.returncode}\n{r.stdout}{r.stderr[:1500]}")

    # ---------------------------------------------------------------- C

    def compiled_text(self):
        for source, wanted in cases.TEXTS:
            text = self.emitted(source).split("*/\n", 2)[-1]
            found = {n for n in cases.FIELD_TEXT if n in text}
            check(found == set(wanted), f"in the C of {source}\n  want: {sorted(wanted)}\n  got:  {sorted(found)}")
        header = self.emitted("state S { a: mut F32[2][3][] len c.n, c: C, i: S0[] len 5 }\nfn f(s: S) { }".replace("state S", "state C { n: U16 }\nstate S0 { x: U8 }\nstate S"), "header")
        check("typedef struct ok_st_S {\n    float *f_a[2][3];\n    ok_st_C f_c;\n    const ok_st_S0 *f_i;\n} ok_st_S;" in header and "/* state S { a: mut F32[2][3][] len c.n, c: C, i: S0[] len 5 } */" in header, f"the struct\n{header}")
        # Two headers with one state agree about the length and the 'mut', or stop the C compiler.
        for name, field in ("one", "x: F32[] len n, n: I32, m: I32"), ("two", "x: F32[] len n, n: I32, m: I32"), ("three", "x: F32[] len m, n: I32, m: I32"), ("four", "x: mut F32[] len n, n: I32, m: I32"), ("five", "x: F32[] len 8, n: I32, m: I32"):
            self.generate(self.program({name: f"state S {{ {field} }}\nfn {name}(s: S) {{ }}"}, name))
            (self.tmp / "both.c").write_text(f'#include "one.h"\n#include "{name}.h"\nint main(void) {{ return 0; }}\n')
            r = run(*CC, *C_FLAGS, "-I", self.tmp, "-fsyntax-only", self.tmp / "both.c")
            check((r.returncode == 0) == (name in ("one", "two")) and (r.returncode == 0 or "another OkLang file declares state S with other fields" in r.stderr), f"the header of one and {name}: {r.stderr[:500]}")
        # The order: no pointer is read before the tests of what is before it, nor before the value; and each access reads both again.
        text = self.emitted("state T { b: mut F32[2][] len n, n: I32 }\nstate S { t: T[4] }\nfn g() -> Int { return 1; }\nfn f(s: S, i: Int, j: Int, k: Int) { s.t[i].b[j][k] = f32(g()); s.t[i].b[j][k] = 2.0; }")
        lines = [line.strip() for line in text[text.rindex("int ok_fn_f("):].splitlines()]
        first = next(i for i, line in enumerate(lines) if "ok_fn_g(" in line)
        want = [r"const float \w+ = .*", r"if \(ok_v_i < 0 \|\| ok_v_i >= INT64_C\(4\)\) return OK_INDEX;", r"if \(ok_v_j < 0 \|\| ok_v_j >= INT64_C\(2\)\) return OK_INDEX;", r"float \*const (ok_t\d+) = ok_p_s->f_t\[ok_v_i\]\.f_b\[ok_v_j\];",
                r"const int64_t (ok_t\d+) = ok_extent\(ok_t\d+, ok_p_s->f_t\[ok_v_i\]\.f_n\);", r"if \(ok_v_k < 0 \|\| ok_v_k >= ok_t\d+\) return OK_INDEX;", r"ok_t\d+\[ok_v_k\] = .*;"]
        check(all(re.fullmatch(w, line) for w, line in zip(want + want[1:], lines[first + 1:])) and text.count("= ok_extent(") == 2, "the order of the tests\n" + "\n".join(lines))
        # An empty part of a buffer that is NULL: no sanitizer looks for NULL + 0, which C does not have (L22.6).
        text = self.emitted("state S { b: mut F32[] len n, n: I32 }\nfn g(x: F32[]) { }\nfn f(s: S, i: Int, j: Int) { g(s.b[i..j]); }")
        check(re.search(r"float \*const (ok_t\d+) = ok_v_i > 0 \? (ok_t\d+) \+ ok_v_i : \2;", text), f"the start of a slice\n{text}")
        # Nothing about a buffer field is in a test before a loop, and it is in no group; not by a 'ref' and not in a loop around either.
        head = "state T { c: mut F32[] len n, n: I32 }\nstate S { a: mut F32[] len n, n: I32, t: T[8] }\nfn f(s: S, x: mut F32[], n: Int) { "
        for loop in "for i in 0..n { x[i] = 1.0; @ }", "for q in 0..n { x[q * q] = 1.0; for i in 0..n { x[i] = 1.0; @ } }", "for i in 0..n { x[i] = 1.0; ref t = s.t[i & 7]; @ }":
            for use, reads, tests in ("s.a[i + 1] = s.a[i];", 2, 2), ("x[i] = s.a[i] + s.a[i + 1] + s.a[i + 2];", 3, 3), ("s.t[i & 7].c[i] = 1.0;", 1, 1), ("x[len(s.a)] = 2.0;", 1, 0), ("if is_null(s.a) { break; }", 0, 0):
                use = use.replace("s.t[i & 7]", "t") if "ref" in loop else use
                text = self.emitted(head + loop.replace("@", use) + " }")
                part = text[text.rindex("int ok_fn_f("):]
                start = re.search(r"^( *)if \(ok_f\d+\) \{\n *for ", part, re.M)
                check(start, f"no fast copy with {use} in {loop}\n{part}")
                before, fast = part[:start.start()], part[start.start():part.index(f"\n{start[1]}}} else {{", start.start())]
                check("ok_p_s" not in before[before.rindex("bool ok_f"):] and "ok_extent" not in before[before.rindex("bool ok_f"):] and fast.count("= ok_extent(") == reads and fast.count("OK_INDEX") == tests,
                      f"a buffer field in a loop: {use} in {loop}\n{part}")
        # The indexes in the path of a 'ref', and those of arrays of buffers, are covered by the test before a loop like all others.
        for use, reads in ("ref t = s.t[i]; t.n0 = 1;", 0), ("ref t = s.u.t[i]; ref w = t.w[i]; w.k = i;", 0), ("p(s.b[i]);", 1), ("if is_null(s.b[i]) { break; }", 0), ("x[i] = f32(len(s.b[i]));", 1), ("ref w = s.t[i].w[k]; p(w.c);", 1):
            text = self.emitted("state W { c: mut F32[] len 3, k: I64 }\nstate T { n0: U8, w: W[8] }\nstate U { t: T[9] }\nstate S { b: F32[8][] len n, n: I32, t: T[8], u: U }\nfn p(x: F32[]) { }\nfn f(s: mut S, x: mut F32[], n: Int, k: Int) { for i in 0..n { x[i] = 0.0; " + use + " } }")
            part = text[text.rindex("int ok_fn_f("):]
            fast = part[re.search(r"if \(ok_f\d+\) \{\n *for ", part).start():]
            fast = fast[:fast.index("} else {\n")]
            check("OK_INDEX" not in fast and fast.count("= ok_extent(") == reads, f"a test in the fast copy of a loop with {use}\n{part}")
        # An index behind a buffer field is one that stays open: a loop with another one in it is not written twice for the sake of the others.
        for use, copies in ("x[i] = s.a[i];", 1), ("x[i] = 1.0;", 2):
            text = self.emitted("state S { a: mut F32[] len n, n: I32 }\nfn f(s: S, x: mut F32[], n: Int) { for q in 0..n { for i in 0..n { " + use + " } } }")
            check(text.count("for (int64_t ok_v_q") == copies and text.count("for (int64_t ok_v_i") == 2, f"copies of a loop around one with {use}\n{text}")
        # What a C compiler could warn about: the build has -Werror.
        self.generate(self.program({"warn": """state Item { k: I32 }
state S { a: mut U8[] len 4, n: U8, m: I8, w: U32, big: I64, bn: mut F32[] len n, bm: F32[2][] len m, bw: mut I64[] len w, bb: U64[] len big, it: mut Item[] len n, f: Bool[2] }
fn past(s: S) -> Int { return s.a[9]; } fn neg(s: S) -> Int { return s.a[-1]; } fn store(s: S) { s.a[4] = 1; s.bn[7 - 11] = 2.0; s.a[0] = 255; s.it[300].k = 1; }
fn field(s: S) -> Int { return s.a[s.n] + s.bw[s.m] + s.bb[s.w] + s.bb[s.big] + len(s.a) + len(s.bn) + len(s.bm) + len(s.bm[1]) + len(s.bb[0..s.n]) + len(s.a[0..0]); }
fn cmp(s: S) -> Bool { return len(s.bn) < 300 or len(s.bn) >= 0 or len(s.bm[0]) > -500 or len(s.bw) < 5000000000 or -1 < len(s.bw) or len(s.bb) > 5000000000 or len(s.a) == 4 or len(s.a) > 4 or len(s.bn) == len(s.bn) or is_null(s.a) == is_null(s.a) or 2147483648 > len(s.bn); }
fn put(s: mut S, x: mut F32[]) { s.f[0] = is_null(s.a); s.f[1] = s.f[0] == is_null(s.bb); let n = len(s.bn); let w = len(s.bw); s.bw[0] = n + w; s.a[1] = len(s.bn); s.it[0].k = len(s.bm[0]); x[0] = f32(len(s.bn)) + f32(len(s.bw)); }
fn itself(s: mut S, t: mut S) { s.bn[0] = s.bn[0]; copy(s.bn, s.bn); copy(s.a[0..2], t.a[2..4]); fill(s.bn[0..0], 0.0); s.it[0] = s.it[0]; ref u = s; }
fn loops(s: mut S, x: mut F32[]) { for i in 0..99 { s.a[i] = 1; } for i in 0..len(s.bn) { x[i] = s.bn[i]; } for i in len(s.a)..len(s.a) { x[i] = 1.0; } for i in 0..len(s.bw) { x[i] = f32(i + len(s.bn)); } for p in 0..2 { for i in len(s.a)..len(s.a) { x[i] = 1.0; } let h = len(s.bn); for i in h..2147483648 { x[i - h] = 1.0; } } }""".replace(" ref u = s;", "")}))
        for level in "-O0", "-O1", "-O2", "-O3":
            self.compile_module("warn", [level], *WARNINGS)

    # Condition K3b-G0. The kernels of BreadMix's mixer, and how it will call them.
    KERNELS = """fn mix_add(d: mut F32[], s: F32[], gain: F32, n: Int) { for i in 0..n { d[i] = d[i] + s[i] * gain; } }
fn mix_add_ramp(d: mut F32[], s: F32[], start: F32, step: F32, k: Int, n: Int) { for i in 0..n { d[i] = d[i] + s[i] * (start + step * f32(k + i)); } }
fn mix_scale(d: mut F32[], gain: F32, n: Int) { for i in 0..n { d[i] = d[i] * gain; } }
"""
    WITH_FIELDS = """state Coef { target: F32, start: F32, step: F32, pos: I32, len: I32 }
state Track { buf: mut F32[2][] len frames, frames: U32, to_mst: Coef }
state Mixer { trk: Track[8], out: mut F32[4][] len block, block: U32 }
""" + KERNELS + """fn run(m: mut Mixer, b: Int, t: Int) {
    ref c = m.trk[t].to_mst; let n = m.block;
    mix_add_ramp(m.out[b], m.trk[t].buf[1], c.start, c.step, c.pos, n);
    mix_add(m.out[b][0..n], m.trk[t].buf[0], c.target, n);
    mix_scale(m.out[b], 0.5, n);
}
"""
    WITH_BUFFERS = KERNELS + """fn run(d: mut F32[], s: F32[], start: F32, step: F32, k: Int, n: Int) { mix_add_ramp(d, s, start, step, k, n); mix_add(d[0..n], s, start, n); mix_scale(d, 0.5, n); }
"""
    # The same with the fields in the loop, and two more element types.
    DIRECT = """state Mixer { out: mut F32[4][] len block, in: F32[] len block, bytes: mut U8[] len block, src: U8[] len block, words: mut I32[] len block, from: I32[] len block, block: U32 }
fn gain(m: mut Mixer, b: Int, gain: F32) { let n = m.block; for i in 0..n { m.out[b][i] = m.out[b][i] + m.in[i] * gain; } }
fn ramp(m: mut Mixer, b: Int, start: F32, step: F32, k: Int) { let n = m.block; for i in 0..n { m.out[b][i] = m.out[b][i] + m.in[i] * (start + step * f32(k + i)); } }
fn bytes(m: mut Mixer) { for i in 0..len(m.src) { m.bytes[i] = m.src[i] ^ 255; } }
fn words(m: mut Mixer) { for i in 0..len(m.from) { m.words[i] = m.from[i] ^ 255; } }
"""

    @staticmethod
    def kernel(text, name):
        """The C of a function, from its first line to the last one."""
        start = text.index(f"int ok_fn_{name}(", text.index(f"int ok_fn_{name}(") + 1)
        return text[start:text.index("\n}\n", start) + 3]

    def vectorized(self, name):
        """The loops in a generated file that the C compiler has vectorized, by line."""
        clang = "clang" in run(*CC, "--version").stdout
        r = run(*CC, *C_FLAGS, "-O3", "-ffp-contract=off", *(["-Rpass=loop-vectorize"] if clang else ["-fopt-info-vec-optimized"]), "-c", "-o", self.tmp / "vec.o", self.tmp / f"{name}.gen.c")
        check(r.returncode == 0, f"{name}: {r.stderr[:2000]}")
        return {int(n) for n in re.findall(rf"{name}\.gen\.c:(\d+):\d+: (?:remark: vectorized loop|optimized: *loop vectorized)", r.stderr + r.stdout)}

    def same_loops(self):
        texts, fast = {}, {}
        for name, source in ("fields", self.WITH_FIELDS), ("params", self.WITH_BUFFERS):
            texts[name] = self.generate(self.program({name: source})).read_text()
            lines, found = texts[name].splitlines(), self.vectorized(name)
            for k in "mix_add", "mix_add_ramp", "mix_scale":
                start = texts[name][:texts[name].index(self.kernel(texts[name], k))].count("\n") + 1
                loops = [n for n in range(start, start + self.kernel(texts[name], k).count("\n")) if "for (int64_t ok_v_i" in lines[n - 1]]
                copies = [n for n in loops if "} else {" not in lines[n - 2]]
                left = [line for n in copies for line in lines[n:lines.index("        }", n)] if re.search("ok_e|OK_|return", line)]
                check(len(copies) == (2 if k == "mix_add_ramp" else 1) and not left, f"{name}: {k} has {len(copies)} fast copies, with these tests: {left}")
                fast[name, k] = [n in found for n in copies]
                check(fast[name, k][0], f"{name}: the fast copy of {k} is not vectorized; {sorted(found)}\n{self.kernel(texts[name], k)}")
        for k in "mix_add", "mix_add_ramp", "mix_scale":
            check(self.kernel(texts["fields"], k) == self.kernel(texts["params"], k), f"{k} is not the same C with buffer fields as with buffers")
            check(fast["fields", k] == fast["params", k], f"{k}: vectorized are {fast['fields', k]} of the copies with buffer fields, and {fast['params', k]} with buffers")
        # What a call costs: one read of the pointer and the length for each argument, and no loop.
        call = self.kernel(texts["fields"], "run")
        check(call.count("= ok_extent(") == 5 and "for (" not in call, f"the call\n{call}")
        # The field itself in the loop: every access reads the pointer and the length and tests the index, in all copies. What the C compiler can do
        # with that is up to it: a store to an element can change a pointer or a length for all it knows, unless the types are different.
        self.generate(self.program({"direct": self.DIRECT}))
        text, found, which = (self.tmp / "direct.gen.c").read_text(), self.vectorized("direct"), []
        for k, lengths in ("gain", 3), ("ramp", 3), ("bytes", 2), ("words", 2):
            part = self.kernel(text, k)
            first = text[:text.index(part)].count("\n") + 1
            lines = part.splitlines()
            loops = [n for n, line in enumerate(lines) if "for (int64_t ok_v_i" in line]
            for n in loops:
                body = "\n".join(lines[n:lines.index(lines[n][:lines[n].index("for")] + "}", n)])
                check(body.count("= ok_extent(") == lengths and len(re.findall(r"ok_v_i >= ok_t\d+\) return OK_INDEX", body)) == lengths, f"{k}: a loop with the fields themselves\n{body}")
            if first + loops[0] in found:
                which.append(k)
        print(f"{self.name()}: three kernels with buffer fields are the same C as with buffers, and vectorized. Of four loops with the fields themselves, which keep all tests, this C compiler vectorizes {len(which)}: {', '.join(which) or 'none'}")

    # ---------------------------------------------------------------- limits

    def limits(self):
        def answer(source, ok, message, about):
            r = self.compiler("check", self.program({"root": source}))
            check((r.returncode == 0) == ok and (ok or message in r.stderr) and r.stderr.count("\n") == (not ok), f"{about}\n{r.stderr[:300]}")
        f = "fn f() { }\n"
        chain = "state S0 { x: U8, a: mut U8[2][2][] len 4 }\n" + "".join(f"state S{i} {{ s: mut S{i - 1}[] len 2 }}\n" for i in range(1, 9))
        for depth, ok in (6, True), (7, False):  # 2 * depth steps, and 4 for the last
            answer(chain + f"fn f(s: S{depth}) -> Int {{ return s{'.s[1]' * depth}.a[1][1][1]; }}", ok, "a path has at most 16 steps", f"a path through {depth} buffers")
            answer(chain + f"fn f(s: S{depth}) {{ s{'.s[1]' * depth}.a[1][1][1] = 1; }}", ok, "a path has at most 16 steps", f"a store through {depth} buffers")
        deep = "state N0 { n: I32 }\n" + "".join(f"state N{i} {{ s: N{i - 1} }}\n" for i in range(1, 17))
        for n, ok in (14, True), (15, False):
            answer(deep + f"state S {{ x: F32[] len t{'.s' * n}.n, t: N{n} }}\n" + f, ok, "a path has at most 16 steps", f"a length with {n + 2} steps")
        answer(deep + "state S { x: F32[] len t.s.s.n, t: N2 }\nfn f(s: mut S) { ref u = s.t.s; ref w = u.s; w.n = 1; }", False, "'w.n' cannot be changed: 's.t' is the length", "a ref to a ref to what has the length in it")
        for n, ok in (256, True), (257, False):
            answer(f"state S {{ {', '.join(f'x{i}: F32[] len 4' for i in range(n))} }}\n" + f, ok, "more than 256 fields", f"{n} buffer fields")
        answer("state S { p: U8[] len 1, x: U8[2147483632] }\n" + f, True, "", "2^31 - 8 bytes with a pointer")
        answer("state S { p: U8[] len 1, x: U8[2147483633] }\n" + f, False, "a state can have at most 2147483647 bytes", "2^31 bytes with a pointer and padding")
        answer("state S { x: U8[268435455][] len 1 }\n" + f, True, "", "2^28 - 1 pointers")
        answer("state S { x: U8[268435456][] len 1 }\n" + f, False, "a state can have at most 2147483647 bytes", "2^28 pointers")
        for text in "state S { x: U8[] len " + "a." * 300000, "state S { " + "x: U8[] len 1," * 100000, "state S { x: U8[] len " + "(" * 100000, "state C { x: U8 }\nstate S { x: C[2] }\nfn f(s: mut S) { " + "ref t = s.x[0]; " * 50000, "state S { x: mut " * 50000:
            answer(text, False, "", f"{text[:30]}...")

    def guide(self):
        """The examples of the guide with buffer fields or 'ref' compile."""
        guide = (v8.ROOT / "GUIDE.md").read_text()
        blocks = [b for b in re.findall(r"^```\n(.*?)^```$", guide, re.M | re.S) if re.search(r"^state \w+ \{", b, re.M) and re.search(r"\[\] len |\bref \w+ =", b)]
        check(len(blocks) >= 1, f"{len(blocks)} examples with buffer fields in GUIDE.md")
        for i, text in enumerate(blocks):
            path = self.program({f"fields{i}": text}, f"fields{i}")
            self.generate(path)
            self.compile_module(path.stem, ["-O2"], *WARNINGS)

    def malformed(self):
        sources = [files["root"] for files, _, _ in cases.ERRORS if len(files) == 1] + [text for text, _ in cases.VALID + cases.TEXTS] + [(HERE / "fields.ok").read_text(), self.WITH_FIELDS] * 12
        rnd = random.Random(self.options.seed)
        for i in range(30):
            states, _, programs = random_fields.random_file(rnd, f"p{i}")
            sources += [states.source() + "".join(p.ok_source() for p in programs)] * 4
        self.change(sources)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--rounds", type=int, default=60)
    parser.add_argument("--seed", type=int, default=1)
    options = parser.parse_args()
    options.old = None
    with tempfile.TemporaryDirectory(prefix="ok-test-") as tmp:
        tests = Tests(pathlib.Path(tmp), options)
        for name in BUILDS:
            tests.use(name)
            for step in tests.errors, tests.valid, tests.not_plain, tests.layout, tests.twins, tests.mix_io, tests.lengths, tests.promises, tests.compiled_text, tests.same_loops, tests.limits, tests.guide:
                step()
        tests.malformed()
        print(f"{len(cases.ERRORS)} programs with buffer fields that are refused, {len(cases.LENGTH)} of them because of a length, and {len(cases.NOT_PLAIN)} for a state that is not plain")
    print(f"{base.failures} failed" if base.failures else "ok")
    return base.failures != 0


if __name__ == "__main__":
    sys.exit(main())
