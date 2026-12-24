#!/usr/bin/env python3
"""Tests of states (L4; buffer fields and ref are in buffer_fields.py), with src/ok.c: python3 tests/v8/states.py

  - programs that must be refused, for every rule of L4, and those that must not (state_cases.py),
  - states that count as not plain: no way to copy, clear or declare them (condition K3a-1),
  - the layout: hand-written C structs, and what the reference model computes, for fixed and for random states,
  - functions that are written twice, in OkLang and in Python with state_model.py: the order of evaluation, aliases, copies,
    clears, local states, and loops that change what they read. Status, result and every byte of all memory,
  - numbers of every storage type that go from a field to a 'let', and then are the bound of a loop, the index in a ramp, or
    the bounds of an inner loop, at the ends of each type: which copy of the loop runs, and what it does (condition K3a-G0),
  - states.ok with states.c: a small mixer against the same in C, and states for a host function,
  - what is in the C, what the C compiler vectorizes, limits, headers of several files, the guide, and changed programs.

Random programs are in random_states.py. Everything runs for both builds of the compiler and in all modes of run.py: with
sanitizers, -O2 and -O3, with the builtin and the portable helpers; each loop also without its fast copy, and without its narrow one.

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
import guarded
import state_cases as cases
other = sys.modules["fuzz"]  # ../records/fuzz.py; the generators of random programs mean ../fuzz.py
fuzz = v8.load("fuzz", HERE.parent / "fuzz.py")
import random_states
import state_model as model
sys.modules["fuzz"] = other

MIN, MAX = fuzz.MIN, fuzz.MAX
RANGES = model.RANGES


def declared(text):
    """The states in a program, for the model."""
    states = model.States()
    for name, fields in re.findall(r"^state (\w+) \{ (.*?) \}$", text, re.M):
        states.fields[name] = [(f, (t, tuple(map(int, re.findall(r"\d+", sizes))))) for f, t, sizes in re.findall(r"(\w+): (\w+)((?:\[\d+\])*)", fields)]
    return states


class Tests(buffers.Tests):
    def errors(self):
        for files, at, message in cases.ERRORS:
            self.refused(self.program(files), at, message, files)
        for source in "state S { x: U8 }\nfn f(a: Int) -> Int { return a; }", "fn f(s: S) -> Int { return s.x; }":
            r = self.compiler("check-v1", self.program({"root": source}))
            check(r.returncode == 1 and r.stderr.count("\n") == 1, f"a state in v0.1: {r.stderr}")

    def valid(self):
        for source, signature in cases.VALID:
            path = self.program({"valid": source})
            r = self.compiler("check", path)
            check((r.returncode, r.stdout, r.stderr) == (0, signature + "\n", ""), f"check: {source!r}\n  {r.stdout}{r.stderr}")
            if r.returncode == 0:
                self.generate(path)
                self.compile_module("valid", ["-O2"], *buffers.floats.WARNINGS)
        path = self.program({"root": "use a;\nuse b;\nstate Q { s: S[2], p: P }\nfn f(q: mut Q, s: S) -> Int { q.s[1] = s; clear(q.p); return get(q.s[1]); }",
                             "a": "state S { x: U8 }\nfn get(s: S) -> Int { return s.x; }", "b": "state P { x: F64 }"})
        r = self.compiler("check", path)
        check(r.returncode == 0, f"states of modules\n{r.stderr}")
        self.generate(path)
        self.compile_module("root", ["-O2"])

    def not_plain(self):
        """Condition K3a-1. No state has a handle yet, so a build of the compiler takes some by their names for one that has. Buffer fields and views
        need no such build: see not_plain in buffer_fields.py, and protected in views.py."""
        opaque = self.tmp / f"{self.name()}-opaque"
        build(*C_FLAGS, *SANITIZE, *BUILDS[self.name()][0], '-DOKLANG_NOT_PLAIN="Opaque"', "-o", opaque, v8.ROOT / "src" / "ok.c")
        now, self.ok = self.ok, opaque
        for statement, at, message in cases.NOT_PLAIN:
            self.refused(self.program({"root": cases.NOT_PLAIN_HEAD + statement + "\n}"}), f"4:{at}", message, statement)
        self.ok = now
        for compiler, statements in (opaque, [cases.STILL_FINE]), (self.ok, [cases.STILL_FINE, *(s for s, _, _ in cases.NOT_PLAIN)]):
            for statement in statements:
                r = run(compiler, "check", self.program({"root": cases.NOT_PLAIN_HEAD + statement + "\n}"}), leaks=False)
                check(r.returncode == 0, f"allowed: {statement}\n{r.stderr}")

    # ---------------------------------------------------------------- layout

    def layout(self):
        """Size, alignment, offsets and types of all fields: those of a struct that somebody writes by hand, and those of the model."""
        states = declared(cases.TWIN_STATES)
        states.fields.update({
            "Odd": [("a", ("U8", ())), ("b", ("I64", ())), ("c", ("U8", ()))], "Tail": [("a", ("F64", ())), ("b", ("Bool", ()))], "Bytes3": [("a", ("U8", (3,)))], "Pair": [("a", ("Bytes3", (2,))), ("b", ("U16", ())), ("c", ("Bytes3", ()))],
            "Mixed": [("a", ("Tail", (2,))), ("b", ("U8", ())), ("c", ("Odd", (2, 3))), ("d", ("I8", ())), ("e", ("F32", (1, 1, 5))), ("f", ("Bool", (3,)))], "One": [("a", ("Bool", ()))], "Ones": [("a", ("One", (7,))), ("b", ("F32", ()))]})
        rnd = random.Random(self.options.seed)
        for i in range(25):
            states.fields.update(random_states.random_types(rnd, f"r{i}").fields)
        path = self.program({"layout": states.source() + "fn f(x: Int) -> Int { return x; }\n"})
        self.generate(path)
        for text in "layout.gen.c", "layout.h":
            text = (self.tmp / text).read_text()
            check(text.count("OK_LAYOUT(sizeof(") == len(states.fields) and text.count(" && offsetof(") == sum(map(len, states.fields.values())), "the C compiler compares every size and offset")
        out = ['#include "layout.h"', "#include <string.h>"]
        for name, fields in states.fields.items():
            offsets, _ = states.offsets(name)
            out.append(f"struct {name} {{ {' '.join(model.c_field(f, t) for f, t in fields)} }};")
            out.append(f"_Static_assert(sizeof(struct {name}) == {states.size((name, ()))} && sizeof(ok_st_{name}) == {states.size((name, ()))} && _Alignof(struct {name}) == {states.align(name)} && _Alignof(ok_st_{name}) == {states.align(name)}, \"{name}\");")
            for f, (t, sizes) in fields:
                dims = "".join(f"[{n}]" for n in sizes)
                c = model.C_TYPES.get(t) or f"ok_st_{t}"
                out.append(f"_Static_assert(offsetof(struct {name}, {f}) == {offsets[f]} && offsetof(ok_st_{name}, f_{f}) == {offsets[f]} && _Generic(&((ok_st_{name} *)0)->f_{f}, {c} (*){dims}: 1, default: 0), \"{name}.{f}\");")
        out.append("int main(void) { return 0; }")
        (self.tmp / "layout.c").write_text("\n".join(out) + "\n")
        for flags in [], ["-O2"]:
            build(*C_FLAGS, *flags, "-I", self.tmp, "-o", self.tmp / "layout", self.tmp / "layout.c", self.compile_module("layout", flags))
        if shutil.which("c++"):
            (self.tmp / "layout.cc").write_text('#include "layout.h"\nstatic_assert(sizeof(ok_st_S) == sizeof(ok_st_S), "");\n')
            r = run("c++", "-std=c++11", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-c", "-o", self.tmp / "layout.cc.o", self.tmp / "layout.cc")
            check(r.returncode == 0, f"the header in C++\n{r.stderr[:2000]}")
        # A C compiler that lays them out in another way stops, for the C and for the header.
        for source in "layout.gen.c", "layout.c":
            r = run(*CC, "-std=c11", "-fpack-struct=1", "-I", self.tmp, "-fsyntax-only", self.tmp / source)
            check(r.returncode != 0 and "OkLang needs another layout of state" in r.stderr, f"packed structs in {source}: {r.stderr[:300]}")
        print(f"{self.name()}: the layout of {len(states.fields)} states, {sum(map(len, states.fields.values()))} fields")

    # ---------------------------------------------------------------- calls with states

    def call_all(self, name, source, states, functions, calls, about, fast=None):
        """Makes these calls in all modes and with every copy of the loops. functions: (name, parameters, whether it has a result), and a parameter
        is (kind, type, whether it can be changed). calls: the arguments of Calls.add. With 'fast', these calls are made once more in a program
        where every copy of a loop with all checks returns 77 instead."""
        count, numbers = max(sum(p[0] != "number" for p in ps) for _, ps, _ in functions), max(1, *(sum(p[0] == "number" for p in ps) for _, ps, _ in functions))
        text = self.generate(self.program({name: source})).read_text()
        check(not guarded.raw_arithmetic(text), f"{about}: arithmetic with an int32_t as it is: {guarded.raw_arithmetic(text)[:3]}")
        kinds = [[(k, t and f"{'' if can else 'const '}{model.C_TYPES.get(t) or 'ok_st_' + t}") for k, t, can in ps] for _, ps, _ in functions]
        (self.tmp / f"{name}.calls.c").write_text(f'#include "{name}.h"\n' + model.call_type(count, numbers) + "".join(model.wrapper(i, f, kinds[i], result) for i, (f, _, result) in enumerate(functions)) + model.driver(len(functions), count))
        sets = [("", calls, text)]
        if guarded.LOOP in text:
            sets += [("without fast copies", calls, guarded.without_fast(text)), ("without narrow copies", calls, guarded.not_narrow(text))]
        if fast is not None:
            changed, n = re.subn(r"^( *)\} else \{\n(?= *for \()", r"\g<0>\1    if (n77) return 77;\n", text, flags=re.M)
            check(n == text.count(guarded.LOOP), f"{about}: {n} loops with an additional copy, of {text.count(guarded.LOOP)}")
            sets.append(("where only fast copies may run", fast, "extern int n77;\nint n77 = 1;\n" + changed))
        ran = ""
        for what, some, changed in sets:
            file = model.Calls(self.tmp / f"{name}.bin", count, numbers)
            for call in some:
                file.add(*call)
            file.close()
            for mode in self.modes:
                (self.tmp / f"{name}.gen.c").write_text(guarded.counting(changed) if any("sanitize" in flag for flag in mode) else changed)
                build(*C_FLAGS, *mode, "-I", self.tmp, "-o", self.tmp / name, self.tmp / f"{name}.calls.c", self.compile_module(name, mode))
                r = run(self.tmp / name, self.tmp / f"{name}.bin")
                check(r.returncode == 0 and not r.stderr and r.stdout.startswith(f"{len(some)} calls"), f"{about} {what} {mode}: {r.returncode}\n{r.stdout[:1000]}{r.stderr[:3000]}")
                ran = ran or r.stdout.split(";")[0]
        return ran

    def twins(self):
        rnd = random.Random(self.options.seed)
        states = declared(cases.TWIN_STATES)
        head = "s: mut S, t: mut S, r: S, x: mut F32[], b: mut U8[], i: Int, j: Int, v: Int"
        source = cases.TWIN_STATES + cases.TWIN_HELPERS + "".join(f"fn twin{n}({head}) -> Int {{ {ok} }}\n" for n, (ok, _) in enumerate(cases.TWINS))
        env = dict(model.RULES, STATES=states)
        exec(cases.TWIN_PYTHON + "".join(f"def twin{n}(s, t, r, x, b, i, j, v, loop):\n  {python}\n" for n, (_, python) in enumerate(cases.TWINS)), env)
        size, x_at, b_at = states.size(("S", ())), states.offsets("S")[0]["x"], states.offsets("S")[0]["bytes"]
        params = [("state", "S", True), ("state", "S", True), ("state", "S", False), ("row", "F32", True), ("row", "U8", True)] + [("number", None, False)] * 3
        calls, endings = [], {}
        for n in range(len(cases.TWINS)):
            for turn in range(self.options.rounds * 20):
                if turn >= self.options.rounds and 0 in endings.get(n, ()):  # one of them ends without an error
                    break
                memory = model.random_bytes(rnd, states, "S", 3) + model.random_bytes(rnd, states, "F32", 12) + model.random_bytes(rnd, states, "U8", 12)
                mask = states.mask("S") * 3 + bytes(states.mask("F32") * 12 + states.mask("U8") * 12)
                overlap = rnd.random() < 0.6
                at = [0, size * (not overlap or rnd.random() < 0.4), 2 * size * (not overlap or rnd.random() < 0.5)]
                if overlap and rnd.random() < 0.3:
                    at[2] = at[1]
                x, b = (x_at, b_at) if overlap and rnd.random() < 0.6 else (3 * size, 3 * size + 48)
                places = [(p, size, 1) for p in at] + [(x, 48, 12), (b, 12, 12)]
                numbers = [rnd.choice([0, 1, 1, 2, 2, 3, -1]), rnd.choice([0, 1, 2, 2, 3, 4]), rnd.choice([0, 1, 2, 3, 4, 8, 11, 12, 12, 13, -1, 255, 256, MAX])]
                after = model.Memory(memory)
                args = [model.Ref(states, after, p, ("S", ())) for p in at] + [model.View(after, x, 12, "F32"), model.View(after, b, 12, "U8")]
                try:
                    status, result = 0, env[f"twin{n}"](*args, *numbers, fuzz.Loops(2000))
                except fuzz.Trap as trap:
                    status, result = trap.args[0], fuzz.UNSET
                except fuzz.TooLong:
                    continue
                calls.append((n, memory, mask, places, numbers, overlap, status, result, after))
                endings.setdefault(n, set()).add(status)
        never = [cases.TWINS[n][0] for n in range(len(cases.TWINS)) if 0 not in endings.get(n, ())]
        check(not never, f"no call without an error: {never}")
        ran = self.call_all("twins", source, states, [(f"twin{n}", params, True) for n in range(len(cases.TWINS))], calls, "functions with states")
        print(f"{self.name()}: {len(cases.TWINS)} functions with states, {ran}")

    def edges(self):
        """Numbers at the ends of every type: read from a field and an element, computed with, and stored into every other type. What is known about a
        field decides which operations are in 32 bits and which tests are left out."""
        fit = fuzz.fit
        forms = {"s.v": lambda v: v, "-s.a[1]": lambda v: fit(-v), "s.v - 1": lambda v: fit(v - 1), "s.a[1] + 1": lambda v: fit(v + 1), "s.v * -1": lambda v: fit(-v), "abs(s.v)": lambda v: fit(abs(v)), "s.a[1] - s.v - 1": lambda v: -1,
                 "s.v + s.v": lambda v: fit(2 * v), "max(s.v, 0) - min(s.a[1], 0)": lambda v: fit(abs(v)), "trunc(f64(s.v & 0xFFFFFFFF))": lambda v: v & 0xFFFFFFFF, "(s.v >> 1) + (s.a[1] ^ -1)": lambda v: fit((v >> 1) - v - 1)}
        values = {t: sorted({v for v in (lo, lo + 1, hi - 1, hi, 0, 1, -1, 127, 128, 255, 256, 2**31 - 1, 2**31, -2**31, 2**32 - 1) if lo <= v <= hi}) for t, (lo, hi) in RANGES.items()}
        states, source, functions, calls = model.States(), "", [], []
        for t in RANGES:
            states.fields[f"Of{t}"] = [("p", ("U8", ())), ("v", (t, ())), ("a", (t, (3,)))]
        for t in RANGES:
            source += f"state Of{t} {{ p: U8, v: {t}, a: {t}[3] }}\n"
        for t in RANGES:
            for k, (text, rule) in enumerate(forms.items()):
                source += f"fn f{t}{k}(s: Of{t}) -> Int {{ return {text}; }}\n"
                functions.append((f"f{t}{k}", [("state", f"Of{t}", False)], True))
                for v in values[t]:
                    try:
                        status, value = 0, rule(v)
                    except fuzz.Trap as trap:
                        status, value = trap.args[0], None
                    calls.append((len(functions) - 1, *self.edge(states, t, v, t, None), status, value))
            for to in RANGES:
                source += f"fn from{t}to{to}(d: mut Of{to}, s: Of{t}) {{ d.v = s.v; d.a[2] = s.a[1]; }}\n"
                functions.append((f"from{t}to{to}", [("state", f"Of{to}", True), ("state", f"Of{t}", False)], False))
                for v in values[t]:
                    fits = RANGES[to][0] <= v <= RANGES[to][1]
                    calls.append((len(functions) - 1, *self.edge(states, t, v, to, v if fits else None), 0 if fits else 4, None))
        full = []
        for fn, memory, mask, places, after, status, value in calls:
            full.append((fn, memory, mask, places, [], False, status, fuzz.UNSET if value is None else value, after))
        ran = self.call_all("edges", source, states, functions, full, "numbers at the ends of a type")
        print(f"{self.name()}: {len(functions)} functions with numbers at the ends of {len(RANGES)} types, {ran}")

    @staticmethod
    def edge(states, t, v, to, stored):
        """The memory of a state of another type and one with v, and what it is after both stores."""
        size, other = states.size((f"Of{t}", ())), states.size((f"Of{to}", ()))
        start = other + -other % 8
        memory = bytearray([0xA5]) * (start + size)
        s = model.Ref(states, memory, start, (f"Of{t}", ()))
        model.store((s, "v"), v)
        model.store((s, "a", 1), v)
        after = model.Memory(memory)
        if stored is not None:
            d = model.Ref(states, after, 0, (f"Of{to}", ()))
            model.store((d, "v"), stored)
            model.store((d, "a", 2), stored)
        places = [(start, size, 1)] if to == t and stored is None else [(0, other, 1), (start, size, 1)]
        return memory, bytes(len(memory)), places, after

    # ---------------------------------------------------------------- from a field to a loop

    def fields_to_loops(self):
        """Condition K3a-G0: 'let n = c.len;' and then a loop, for each type that a field with an Int can have, at its ends. The first function is a ramp;
        then the bounds of a loop, and those of a loop in a loop, whose tests go before the one around, with and without a pass of that one."""
        states, source, functions, calls, fast, wide = model.States(), "", [], [], [], 0
        env = dict(model.RULES)
        python = """
def ramp(d, s, m):
    n, k = load(s, 'n'), load(s, 'k')
    for i in range(min(n, 5) if n > 0 else 0): d.put(i, real_F32('+', d.get(i), f32(fit(k + i))))
def span(d, s, m):
    a, b = load(s, 'n'), load(s, 'k')
    for i in range(a, min(b, a + 5)): d.put(fit(i - a), f32(i))
def inner(d, s, m):
    a, b = load(s, 'n'), load(s, 'k')
    for p in range(max(m, 0)):
        for i in range(a, min(b, a + 5)): d.put(fit(i - a), real_F32('+', d.get(fit(i - a)), f32(fit(i + p))))
def last(d, s, m):
    a, b = load(s, 'n'), load(s, 'k')
    for p in range(max(m, 0)):
        for i in range(a, min(b, a + 5)): d.put(fit(i - fit(b - 5)), 3.0)
"""
        exec(python, env)
        for t, (lo, hi) in RANGES.items():
            states.fields[f"Of{t}"] = [("before", ("U8", ())), ("n", (t, ())), ("k", (t, ()))]
            source += f"""state Of{t} {{ before: U8, n: {t}, k: {t} }}
fn ramp{t}(d: mut F32[], s: Of{t}, m: Int) {{ let n = s.n; let k = s.k; for i in 0..n {{ if i == 5 {{ break; }} d[i] = d[i] + f32(k + i); }} }}
fn span{t}(d: mut F32[], s: Of{t}, m: Int) {{ let a = s.n; let b = s.k; for i in a..b {{ if i - a == 5 {{ break; }} d[i - a] = f32(i); }} }}
fn inner{t}(d: mut F32[], s: Of{t}, m: Int) {{ let a = s.n; let b = s.k; for p in 0..clamp(m, 0, 3) {{ for i in a..b {{ if i - a == 5 {{ break; }} d[i - a] = d[i - a] + f32(i + p); }} }} }}
fn last{t}(d: mut F32[], s: Of{t}, m: Int) {{ let a = s.n; let b = s.k; for p in 0..clamp(m, 0, 3) {{ for i in a..b {{ if i - a == 5 {{ break; }} d[i - (b - 5)] = 3.0; }} }} }}
"""
            near = sorted({v for v in (lo, lo + 1, lo + 5, lo + 11, lo + 12, lo + 13, hi, hi - 1, hi - 5, hi - 11, hi - 12, hi - 13, 0, 1, 5, 12, 13, 100, -5, *(e + d for e in (-2**31, 2**31) for d in (-13, -12, -5, -1, 0, 1))) if lo <= v <= hi})
            size = states.size((f"Of{t}", ()))
            for name in "ramp", "span", "inner", "last":
                functions.append((f"{name}{t}", [("row", "F32", True), ("state", f"Of{t}", False), ("number", None, False)], False))
                for n in near:
                    for k in near:
                        for m in (0, 1, 3) if name in ("inner", "last") else (0,):
                            for length in (12, 3) if name == "ramp" or k - n in (4, 5, 12) else (12,):
                                memory = bytearray(48) + bytearray([0xA5]) * size
                                ref = model.Ref(states, memory, 48, (f"Of{t}", ()))
                                for field, v in ("before", 1), ("n", n), ("k", k):
                                    model.store((ref, field), v)
                                after = model.Memory(memory)
                                try:
                                    status = 0
                                    env[name](model.View(after, 0, length, "F32"), model.Ref(states, after, 48, (f"Of{t}", ())), m)
                                except fuzz.Trap as trap:
                                    status = trap.args[0]
                                call = (len(functions) - 1, memory, bytearray(48) + states.mask(f"Of{t}"), [(0, 4 * length, length), (48, size, 1)], [m], False, status, fuzz.UNSET, after)
                                calls.append(call)
                                # The fast copy must run where all passes are valid, and the numbers that are converted fit in 32 bits.
                                if name == "ramp":
                                    good = 0 < n <= length and -2**31 <= k and k + n - 1 < 2**31
                                elif name == "last":
                                    good = b_fits(k) and 0 < k - n <= 5
                                else:
                                    more = 2 if name == "inner" else 1  # f32(i) counts up to the end itself, and has no copy that does not count
                                    good = 0 < k - n <= length and -2**31 <= n and k + more - 1 < 2**31
                                if good and status == 0:
                                    fast.append(call)
                                    wide += name == "ramp" and n == 12 and k in (hi - 11, 2**31 - 12, lo, -2**31)
        text = self.call_all("fields", source, states, functions, calls, "from a field to a loop", fast)
        check(len(fast) > 1800 and wide >= 12, f"{len(fast)} calls must take the fast copy, {wide} of them a full ramp at an end of its type")
        print(f"{self.name()}: {len(functions)} loops with numbers from fields of {len(RANGES)} types, {text}; {len(fast)} calls have to take the fast copy, and do")

    # ---------------------------------------------------------------- C

    def interface(self):
        self.generate(HERE / "states.ok")
        for mode in self.modes:
            contract = [] if any(f.startswith("-ffp-contract") for f in mode) else ["-ffp-contract=off"]
            build(*C_FLAGS, *mode, *contract, "-I", self.tmp, "-o", self.tmp / "mixer", HERE / "states.c", self.compile_module("states", mode, *contract, *buffers.floats.WARNINGS))
            r = run(self.tmp / "mixer")
            check(r.returncode == 0 and not r.stdout and not r.stderr, f"states.c {mode}: {r.returncode}\n{r.stdout[:2000]}{r.stderr[:2000]}")
        # Two files with one state agree, or stop the C compiler; a state inside is compared, too.
        inner, other = "state I { x: U8 }\n", "state I { x: I8 }\n"
        for name, text in ("one", inner + "state S { i: I[2] }\nfn one(s: S) { }"), ("two", inner + "state S { i: I[2] }\nfn two(s: S) { }"), ("three", other + "state S { i: I[2] }\nfn three(s: S) { }"), ("four", inner + "state S { i: I[3] }\nfn four(s: S) { }"):
            self.generate(self.program({name: text}, name))
        for names, bad in (("one", "two"), None), (("two", "one", "one"), None), (("one", "three"), "I"), (("one", "four"), "S"):
            (self.tmp / "both.c").write_text("".join(f'#include "{n}.h"\n' for n in names) + "int main(void) { return 0; }\n")
            r = run(*CC, *C_FLAGS, "-I", self.tmp, "-fsyntax-only", self.tmp / "both.c")
            check(r.returncode == 0 if not bad else f"another OkLang file declares state {bad} with other fields" in r.stderr, f"the headers of {names}: {r.stderr[:500]}")

    def compiled_text(self):
        for source, wanted in cases.TEXTS:
            text = self.emitted(source).split("*/\n", 2)[-1]
            found = {n for n in cases.STATE_TEXT if n in text}
            check(found == set(wanted), f"in the C of {source}\n  want: {sorted(wanted)}\n  got:  {sorted(found)}")
        source = "state S { x: F32[4], n: U8 }\nfn g(s: mut S, t: S, u: mut S[], v: S[]) { }\nfn f(s: mut S) -> Int { return 1; }"
        text, header = self.emitted(source), self.emitted(source, "header")
        line = "int ok_fn_g(ok_st_S *ok_p_s, const ok_st_S *ok_p_t, ok_st_S *ok_v_u, int64_t ok_n_u, const ok_st_S *ok_v_v, int64_t ok_n_v);"
        check(f"\n{line}\n" in text and f"\n{line}\n" in header, f"'{line}' is not in the C and the header\n{header}")
        check("typedef struct ok_st_S {\n    float f_x[4];\n    uint8_t f_n;\n} ok_st_S;" in header and "restrict" not in text, f"the struct\n{header}")
        check("only native code can pass states" in text, "why there is no command-line program")
        # An index that is certainly valid is not tested, and others are compared with a constant.
        text = self.emitted("state T { g: F32[8], k: I64 }\nstate M { trk: T[64], n: U8 }\nfn f(m: mut M, i: Int) { for t in 0..64 { m.trk[t].k = t; for j in 0..8 { m.trk[t].g[j] = m.trk[t].g[7 - j]; } } m.trk[m.n & 63].k = 1; m.trk[i].k = 2; }")
        part = text[text.index("int ok_fn_f(", text.index("int ok_fn_f(") + 5):]
        check(part.count("OK_INDEX") == 1 and "if (ok_v_i < 0 || ok_v_i >= INT64_C(64)) return OK_INDEX;" in part, f"tests of indexes\n{part}")
        # A field can change between two elements next to each other, so they are in no group; those with a name are.
        source = "state S { n: U8, m: U8[4] }\nfn f(s: mut S, x: mut F32[], v: mut S[], n: Int) { let k = s.n; for i in 0..n { x[@ + 1] = 1.0; s.n = i & 7; x[@ + 2] = x[i]; v[i + 1].n = v[i].n; s.m[i & 1] = s.m[(i & 1) + 1]; } }"
        for index, pointers in ("s.n", 0), ("k", 2):
            text = self.emitted(source.replace("@", index))
            text = text[text.index("bool ok_f"):text.index("} else {")]
            check(len(re.findall(r"\*const ok_t\d+ = ", text)) == pointers and "OK_INDEX" not in text and "ok_put" not in text, f"elements next to each other, with {index}\n{text}")
        # What the test before a loop covers in a path, wherever it is: nothing of that is tested in the fast copy.
        for body in "x[i] = s.t[i].g;", "s.t[i].g = x[i];", "s.t[i].c = s.t[i + 1].c;", "x[i] = f32(len(s.t[i].a));", "p(s.t[i].a);", "p(s.t[i].a[1..3]);", "q(s.t[i].c);", "clear(s.t[i].c);", "x[s.n] = 1.0;", "s.t[1].b[i] = s.t[i & 7].b[k];", "v[i].t[k].g = x[i];", "s.t[s.n & 7].a[i & 1] = 1.0;":
            text = self.emitted("state C { u: U8 }\nstate T { g: F32, a: F32[4], b: Bool[9], c: C }\nstate S { n: U8, t: T[8] }\nfn p(x: F32[]) { }\nfn q(c: C) { }\nfn f(s: mut S, v: mut S[], x: mut F32[], n: Int, k: Int) { for i in 0..n { x[i] = 0.0; " + body + " } }")
            text = text[text.index("bool ok_f"):]
            text = text[text.index("if (ok_f", text.index("}\n")):text.index("} else {")]
            check(not re.search("OK_INDEX|ok_get_|ok_put_", text), f"a test in the fast copy of a loop with {body}\n{text}")
        # A clear is a zero for each field.
        text = self.emitted("state C { x: F32, p: Bool, a: U8[2][3], d: F64 }\nstate T { c: C[4], n: I64 }\nstate U { n: U8 }\nfn f(t: mut T, u: mut U) { clear(t); clear(t.c[1]); }")
        check(text.count("static void ok_clear_") == 2 and "ok_clear_U" not in text and "memset" not in text and "p->f_x = 0.0f;" in text and "p->f_p = false;" in text and "p->f_d = 0.0;" in text
              and "for (int64_t i = 0; i < 2; i++) for (int64_t j = 0; j < 3; j++) p->f_a[i][j] = 0;" in text and text.index("ok_clear_C(ok_st_C") < text.index("ok_clear_T(ok_st_T"), f"clear\n{text}")
        # A program whose errors come from its own state has them in the command-line program.
        for source, runs in [("state S { n: U8[3] }\nfn f(i: Int) -> Int { var s: S; s.n[i] = i * 200; return s.n[1]; }", [("1", (0, "200\n", "")), ("3", (3, "", "runtime error: index out of range\n")), ("2", (3, "", "runtime error: value does not fit the element or field\n"))])]:
            (self.tmp / "main.c").write_text(self.emitted(source))
            build(*C_FLAGS, "-O1", "-o", self.tmp / "main", self.tmp / "main.c")
            for a, want in runs:
                r = run(self.tmp / "main", a)
                check((r.returncode, r.stdout, r.stderr) == want, f"the command-line program with {a}: {r}")
        # Comparisons and indexes that a C compiler could warn about: the build has -Werror.
        self.generate(self.program({"warn": """state S { a: U8[4], n: U8, m: I8, w: U32, h: I32, x: F32[4], big: I64, u: U64, t: U8[256], f: Bool[2] }
fn past(s: mut S) -> Int { return s.a[9]; } fn neg(s: mut S) -> Int { return s.a[-1]; } fn store(s: mut S) { s.a[4] = 1; s.x[7 - 11] = 2.0; }
fn field(s: mut S) -> Int { return s.a[s.n] + s.t[s.n] + s.t[s.m] + s.t[s.w] + s.t[s.u] + len(s.t) + len(s.t[0..s.n]); }
fn cmp(s: S) -> Bool { return s.n < 300 or s.n >= 0 or s.m > -500 or s.w < 5000000000 or s.w > -1 or s.big > 5000000000 or s.h < 2147483648 or -2147483649 < s.h or s.n == s.n or s.h == s.w; }
fn put(s: mut S, v: Int) { s.n = v; s.m = s.n; s.w = s.n; s.n = s.w; s.big = s.w; s.w = 4294967296; s.f[1] = s.f[0]; s.w = s.h; s.h = s.w; s.u = v; s.n = 256; }
fn itself(s: mut S, t: mut S) { s.a[0] = s.a[0]; s = s; t = s; s.n = s.n; clear(s); copy(s.a, s.a); }
fn loops(s: mut S, x: mut F32[]) { for i in 0..99 { s.a[i] = 1; } for i in 0..len(s.x) { x[i] = s.x[i] * s.x[0]; } for i in s.n..s.n { x[i] = 1.0; } for i in 0..s.w { x[i] = f32(i + s.n); } for p in 0..2 { for i in s.h..s.h { x[i] = 1.0; } let h = s.h; for i in h..2147483648 { x[i - h] = 1.0; } } }"""}))
        for level in "-O0", "-O1", "-O2", "-O3":
            self.compile_module("warn", [level], *buffers.floats.WARNINGS)

    # A mixer with its numbers in a state; how many copies of the loop there are besides the one with all checks, and how many must be vectorized. The second one does
    # not compute in int32_t. If all numbers come from an I32 or a smaller type it can never run, and C compilers see that and drop it.
    IDIOM = "state Coef { target: F32, start: F32, step: F32, pos: I32, len: I32 }\nstate Mixer { ramp: Coef, mix: F32[256], trk: F32[8][256], count: U16, at: I64 }\n"
    VECTORIZED = {
        "gain and ramp from a state": ("fn f(d: mut F32[], s: F32[], c: Coef) { let start = c.start; let step = c.step; let k = c.pos; let n = c.len; for i in 0..n { d[i] = d[i] + s[i] * (start + step * f32(k + i)); } }", 2, 1),
        "a ramp over arrays in the state": ("fn f(m: mut Mixer, t: Int) { let start = m.ramp.start; let step = m.ramp.step; let k = m.ramp.pos; let n = m.count; for i in 0..n { m.mix[i] = m.mix[i] + m.trk[t][i] * (start + step * f32(k + i)); } }", 2, 1),
        "arrays that are passed on": ("fn g(d: mut F32[], s: F32[], a: F32) { for i in 0..len(d) { d[i] = d[i] + s[i] * a; } }\nfn f(m: mut Mixer, t: Int) { g(m.mix, m.trk[t], m.ramp.target); }", 1, 1),
        "a ramp from an I64": ("fn f(m: mut Mixer, t: Int) { let start = m.ramp.start; let step = m.ramp.step; let k = m.at; let n = m.count; for i in 0..n { m.mix[i] = m.mix[i] + m.trk[t][i] * (start + step * f32(k + i)); } }", 2, 2),
    }

    def vectorized(self):
        clang = "clang" in run(*CC, "--version").stdout
        for name, (text, copies, wanted) in self.VECTORIZED.items():
            self.generate(self.program({"vec": self.IDIOM + text}))
            c = (self.tmp / "vec.gen.c").read_text()
            lines = c.splitlines()
            loops = [n for n, line in enumerate(lines, 1) if "for (int64_t ok_v_i" in line]
            check(len(loops) == copies + 1, f"{name}: {len(loops)} copies")
            for n in loops[:copies]:
                end = next(i for i in range(n, len(lines)) if lines[i].startswith("        }"))
                check(not re.search("ok_e|OK_|ok_p_m->f_ramp|ok_p_c", "\n".join(lines[n:end])), f"{name}: a test, or a number of the state, in a fast copy\n{c}")
            r = run(*CC, *C_FLAGS, "-O3", "-ffp-contract=off", *(["-Rpass=loop-vectorize"] if clang else ["-fopt-info-vec-optimized"]), "-c", "-o", self.tmp / "vec.o", self.tmp / "vec.gen.c")
            found = {int(n) for n in re.findall(r"vec\.gen\.c:(\d+):\d+: (?:remark: vectorized loop|optimized: *loop vectorized)", r.stderr + r.stdout)}
            check(r.returncode == 0 and set(loops[:wanted]) <= found, f"{name}: vectorized are the loops at {sorted(found)}, not all of {loops[:wanted]}\n{r.stderr[:2000]}")

    # ---------------------------------------------------------------- limits

    def limits(self):
        def answer(source, ok, message, about):
            r = self.compiler("check", self.program({"root": source}))
            check((r.returncode == 0) == ok and (ok or message in r.stderr) and r.stderr.count("\n") == (not ok), f"{about}\n{r.stderr[:300]}")
        f = "fn f() { }\n"
        # 16 steps: a state in a state in a state ...
        chain = "state S0 { x: U8, a: U8[2][2][2] }\n" + "".join(f"state S{i} {{ s: S{i - 1} }}\n" for i in range(1, 17))
        for depth, last, ok in (15, ".x", True), (16, ".x", False), (12, ".a[1][1][1]", True), (13, ".a[1][1][1]", False):
            answer(chain + f"fn f(s: mut S{depth}) -> Int {{ return s{'.s' * depth}{last}; }}", ok, "a path has at most 16 steps", f"a path with {depth + 1 + last.count('[')} steps")
            answer(chain + f"fn f(s: mut S{depth}) {{ s{'.s' * depth}{last} = 1; }}", ok, "a path has at most 16 steps", f"a store to a path with {depth + 1 + last.count('[')} steps")
        for n, ok in (256, True), (257, False):
            answer(f"state S {{ {', '.join(f'x{i}: U8' for i in range(n))} }}\nfn f(s: S) -> Int {{ return s.x{n - 1}; }}", ok, "more than 256 fields", f"{n} fields")
            answer("".join(f"{'record' if i % 2 else 'state'} S{i} {{ x: {'Int' if i % 2 else 'U8'} }}\n" for i in range(n)) + f, ok, "more than 256 records", f"{n} records and states")
            answer("".join(f"state S{i} {{ x: U8 }}\n" for i in range(n)) + f, ok, "more than 256 records and states", f"{n} states")
        modules = {f"m{m}": "".join(f"state S{m}_{i} {{ x: U8 }}\n" for i in range(256)) for m in range(4)}
        root = "".join(f"use m{m};\n" for m in range(4))
        for more, ok in ("", True), ("state S { x: U8 }\n", False):
            r = self.compiler("check", self.program({"root": root + more + f, **modules}))
            check((r.returncode == 0) == ok and (ok or "more than 1024 records and states in the program" in r.stderr), f"1024 states in the program\n{r.stderr[:300]}")
        # 64 KiB of new variables, with the padding: a Pair has 9 bytes in it and 16 in memory.
        pair = "state Pair { a: F64, b: U8 }\nstate Big { p: Pair[4095], q: U8[16] }\n"
        for text, ok in ("var x: Pair[4096];", True), ("var x: Pair[4097];", False), ("var x: Big;", True), ("var x: Big; var y: U8[1];", False), ("var x: Pair[4095]; var y: Pair;", True), ("var x: Pair[4095]; var y: Pair; var z: U8[1];", False), \
                ("var x: Pair[4095]; var y: U8[1]; var z: Pair;", False), ("if true { var x: Big; } else { var y: Pair; }", False):
            answer(pair + f"fn f() {{ {text} }}", ok, "of a function can have 65536 bytes, and with this one it would be more", text)
        # Older kinds of variables do not count, and neither does a state that is a parameter.
        answer(pair + "record R { x: Int }\nstate Huge { p: Pair[100000] }\nfn f(r: R, h: Huge) { " + " ".join(f"let r{i} = r;" for i in range(900)) + " var a: Big; }", True, "", "records next to 64 KiB")
        # The size of a state that is made of others cannot overflow, whatever the order.
        answer("state A { x: U8[1048576] }\nstate B { a: A[1024] }\nstate C { b: B[1] }\nfn f(c: C) -> Int { return c.b[0].a[1023].x[1048575]; }", True, "", "2^30 bytes")
        answer("state A { x: U8[1048576] }\nstate B { a: A[1024] }\nstate C { b: B[2] }\n" + f, False, "a state can have at most 2147483647 bytes", "2^31 bytes")
        answer("state A { x: F64[2097152] }\nstate B { a: A[2097152][2097152][2097152] }\n" + f, False, "a state can have at most 2147483647 bytes", "2^87 bytes")
        # Much text does not take long.
        many = "".join(f"state S{k} {{ {', '.join(f'a{i}: U8[{k * 256 + i + 1}]' for i in range(256))} }}\n" for k in range(200))
        answer(many + f, True, "", "51,200 types of arrays")
        for text in "state S { x: U8" + "[1]" * 300000, "state S { " + "x: U8," * 150000, "state S { x: U8 }\nfn f(s: S) { s" + ".x" * 400000, "state S { x: U8 }\nfn f(s: S) { let z = s" + "[0]" * 300000, "state S { x: U8 }\n" * 50000:
            answer(text, False, "", f"{text[:30]}...")
        for n, ok in (98, True), (101, False):  # operations in an index of a path count for those around it
            answer(f"state S {{ x: U8[9], y: S1[2] }}\nfn f(s: S, n: Int) -> Int {{ return s.y[n{' + n' * 50}].x[n]{' + n' * (n - 51)}; }}".replace("state S {", "state S1 { x: U8[9] }\nstate S {"), ok, "expression nests more than 100 operations", f"{n} operations around a path")

    def guide(self):
        """The examples of the guide with states compile."""
        guide = (v8.ROOT / "GUIDE.md").read_text()
        blocks = [b for b in re.findall(r"^```\n(.*?)^```$", guide, re.M | re.S) if re.search(r"^state \w+ \{", b, re.M)]
        check(len(blocks) >= 2, f"{len(blocks)} examples with states in GUIDE.md")
        for i, text in enumerate(blocks):
            path = self.program({f"states{i}": text}, f"states{i}")
            self.generate(path)
            self.compile_module(path.stem, ["-O2"], *buffers.floats.WARNINGS)

    def malformed(self):
        sources = [files["root"] for files, _, _ in cases.ERRORS if len(files) == 1] + [text for text, _ in cases.VALID + cases.TEXTS] + [(HERE / "states.ok").read_text()] * 12
        rnd = random.Random(self.options.seed)
        for i in range(30):
            states, _, programs = random_states.random_file(rnd, f"p{i}")
            sources += [states.source() + "".join(p.ok_source() for p in programs)] * 4
        self.change(sources)


def b_fits(b):
    """Whether b - 5 is an Int."""
    return b - 5 >= MIN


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
            for step in tests.errors, tests.valid, tests.not_plain, tests.layout, tests.twins, tests.edges, tests.fields_to_loops, tests.interface, tests.compiled_text, tests.vectorized, tests.limits, tests.guide:
                step()
        tests.malformed()
        print(f"{len(cases.ERRORS)} programs with states that are refused, and {len(cases.NOT_PLAIN)} for a state that is not plain")
    print(f"{base.failures} failed" if base.failures else "ok")
    return base.failures != 0


if __name__ == "__main__":
    sys.exit(main())
