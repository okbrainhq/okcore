#!/usr/bin/env python3
"""Differential fuzzer for functions of C and handles ('extern fn', 'extern handle'). Run from oklang/ (make fuzz).

The programs are those of random_views.py, and also call functions of C with random signatures, which are in the header that is made for each program:
numbers of all types, Bools, Texts, buffers with a length that the call does not write or with a least one, states and handles, plain ones, nullable ones and
pointers to const. The states have handles as fields. What they point to is often a state that the program has as well, so a function that gets a
handle changes numbers behind the back of the program. The reference is extern_model.py: it also says which calls must not take place.

  --programs N --cases N --seed N   how much, and which (default 60, 40, 1)
  --ok PATH    compiler (./ok)      --cc CC    C compiler (cc)
  --dir PATH   work files (build/fuzz-externs); a failing program stays there
"""
import pathlib
import random
import re
import sys

sys.dont_write_bytecode = True  # no __pycache__ in the source tree
HERE = pathlib.Path(__file__).resolve().parent
sys.path[:0] = [str(HERE.parent), str(HERE)]
import extern_model as model  # first: it has more types for the others
import random_fields
import random_views
from extern_model import Handle
from random_buffers import RANGES

NUMBERS = ["U8", "I8", "U16", "I16", "U32", "I32", "U64", "I64", "Size", "Char"]
COUNTS = ["U8", "I8", "U16", "I16", "U32", "I32", "I32", "U64", "I64", "Size", "Size"]
ATTRIBUTES = ["static inline", "static inline", "__attribute__((noinline, unused)) static"]


def random_types(r, name):
    """The states of random_views.py, with handles in some of them."""
    while True:
        old = random_views.random_types(r, name)
        states = model.States()
        states.__dict__.update({k: v for k, v in old.__dict__.items() if k != "handles"})
        first = next(iter(states.fields))
        if not states.numbers(first):
            continue
        states.handles = {f"{name}_h": (False, first), f"{name}_c": (True, first)}
        for s in list(states.fields)[1:]:
            for k in range(r.choice([0, 1, 1, 2, 3]) if s != list(states.fields)[-1] else r.choice([1, 2, 3])):
                f = f"h{k}"
                states.fields[s].insert(r.randint(0, len(states.fields[s])), (f, (Handle(r.choice(list(states.handles)), r.random() < 0.5), ())))
                if s in states.view and r.random() < 0.95:
                    states.view[s].insert(r.randint(0, len(states.view[s])), f)
                    if r.random() < 0.15:
                        states.const[s].add(f)
        return states


def random_external(r, states, name):
    """A function of C. Its parameters are what a call has to have; the lengths can stand anywhere among them."""
    params, (plain, const) = [], states.handles
    for _ in range(r.choice([1, 1, 2, 2, 3, 4, 6])):
        x, p = r.random(), f"a{len(params)}"
        if x < 0.3:
            params.append(f"{p}: {r.choice(NUMBERS)}")
        elif x < 0.4:
            params.append(f"{p}: {r.choice(['F32', 'F64', 'Bool', 'Text'])}")
        elif x < 0.6:
            params.append(f"{p}: {r.choice(['', 'nullable '])}{r.choice([plain, plain, const])}")
        elif x < 0.7:
            params.append(f"{p}: {r.choice(['', 'mut '])}{r.choice([s for s in states.fields if states.numbers(s)])}")
        elif x < 0.8:
            params.append(f"{p}: {r.choice(['', 'mut '])}{r.choice(['F32', 'I32', 'U8', 'I64', 'Void', 'Char'])}[{r.choice([1, 2, 5, 8, 12])}]")
        else:
            n = f"n{len(params)}"
            some = [f"{p}_{k}: {r.choice(['', 'mut '])}{r.choice(['F32', 'F32', 'I32', 'U8', 'I64', 'F64', 'Void', 'Char', 'Size'])}[] len {n}" for k in range(r.choice([1, 1, 2, 3]))]
            params += some
            params.insert(r.randint(0, len(params)), f"{n}: {r.choice(COUNTS)}")
    x = r.random()
    handles = [t for t in states.handles if any(re.search(rf": (nullable )?{t}$", p) for p in params)]
    result = "" if x < 0.25 else f" -> {r.choice(['', 'nullable '])}{r.choice(handles)}" if handles and x < 0.65 else f" -> {r.choice([*NUMBERS, 'Bool', 'F32', 'F64'])}"
    return model.External(f"extern fn {name}({', '.join(params)}){result};", states, r.randint(1, 1000), r.choice(ATTRIBUTES))


class Program(random_views.Program):
    externals = []  # set for each file

    def __init__(self, *args, **more):
        self.handles, self.depth = {}, 0  # name -> its type
        super().__init__(*args, **more)

    def handle(self, name):
        """A value for a parameter that is this handle, nullable or not."""
        some = [n for n, t in self.handles.items() if t.name == name]
        if some and self.r.random() < 0.5:
            n = self.r.choice(some)
            return n, n
        if self.r.random() < 0.35:
            v = self.external(lambda f: f.handle_result() and f.back().handle == name)
            if v:
                return v
        p = self.path(lambda t: isinstance(t[0], Handle) and t[0].name == name)
        return p and (p[0], f"load({p[1]})")

    def argument(self, p, bytes_only=False):
        r = self.r
        if p.handle:
            return self.handle(p.handle)
        if p.state:
            return self.state(p.t, p.can)
        if p.elem in ("Void", "Char") and not bytes_only:
            v = self.numbers(p.can)
            return v and (v[0], f"bytes_of({v[1]})")
        if p.elem == "Size":
            v = self.path(lambda x: x[0] == "Size" and len(x[1]) == 1, p.can)
            return v and (v[0], f"view({v[1]})")
        if p.elem:
            return self.view("U8" if bytes_only and p.elem in ("Void", "Char") else p.elem, p.can)
        if p.t == "Text":
            s = r.choice(["", "a", "name", "0123456789"])
            return f'"{s}"', repr(s)
        if p.t == "Bool":
            return self.test(0)
        if p.t in ("F32", "F64"):
            return self.real(p.t, 1)
        return self.fitting(p.t) if r.random() < 0.97 else self.value(1)

    def external(self, wanted):
        """A call of a function of C."""
        some = [f for f in self.externals if wanted(f)]
        if not some or self.depth > 1:
            return None
        self.depth += 1
        f = self.r.choice(some)
        args = [self.argument(p) for p in f.written]
        self.depth -= 1
        if None in args:
            return None
        for n in sorted({p.length for p in f.written if p.length}):  # mostly the same length
            same = [i for i, p in enumerate(f.written) if p.length == n]
            if len(same) == 1 or self.r.random() < 0.04:
                continue
            size = None
            for i in same:
                whole = next((v for v in (self.argument(f.written[i], True) for _ in range(12)) if v and re.fullmatch(r"[\w.]+(?:\[\w+\][\w.]*)*", v[0])), None)
                if not whole:
                    return None
                args[i] = whole
                part = f"len({whole[0]})", f"{whole[1]}.length"
                size = (f"min({size[0]}, {part[0]})", f"min({size[1]}, {part[1]})") if size else part
            for i in same:
                args[i] = f"{args[i][0]}[0..{size[0]}]", f"{args[i][1]}.slice(0, {size[1]})"
        return f"{f.name}({', '.join(a[0] for a in args)})", f"{f.name}({', '.join(a[1] for a in args)})"

    # ---------- where they are in a program

    def value(self, depth):
        if depth > 0 and self.r.random() < 0.07:
            v = self.external(lambda f: f.result in RANGES)
            if v:
                return v
        return super().value(depth)

    def real(self, t, depth):
        v = self.external(lambda f: f.result == t) if self.r.random() < 0.08 else None
        return v or super().real(t, depth)

    def test(self, depth):
        if self.r.random() < 0.08:
            some = [n for n, t in self.handles.items() if t.nullable]
            if some and self.r.random() < 0.4:
                n = self.r.choice(some)
                return f"is_null({n})", f"is_none({n})"
            p = self.path(lambda t: isinstance(t[0], Handle) and t[0].nullable)
            if p:
                return f"is_null({p[0]})", f"is_none(load({p[1]}))"
        v = self.external(lambda f: f.result == "Bool") if self.r.random() < 0.08 else None
        return v or super().test(depth)

    def store(self, depth):
        x = self.r.random()
        if x < 0.2:
            v = self.external(lambda f: not f.result)
            if v:
                self.line(depth, f"{v[0]};", v[1])
                return
        elif x < 0.25:
            v = self.external(lambda f: f.result)
            if v:
                self.line(depth, f"drop {v[0]};", v[1])
                return
        super().store(depth)

    def declare(self, depth):
        if self.r.random() < 0.4:
            self.name_handle(depth)
        return super().declare(depth)

    def name_handle(self, depth):
        name = self.r.choice(list(self.states.handles))
        v, h = self.handle(name), self.new("h")
        if not v:
            return
        x = self.r.random()
        root = re.fullmatch(r"(\w+)", v[0])
        old = self.handles[v[0]].nullable if root else None
        if x < 0.3:
            self.line(depth, f"let {h}: {name} = {v[0]};", f"{h} = not_null({v[1]})")
            self.handles[h] = Handle(name, False)
        elif x < 0.6:
            self.line(depth, f"let {h}: nullable {name} = {v[0]};", f"{h} = {v[1]}")
            self.handles[h] = Handle(name, True)
        elif root:
            self.line(depth, f"let {h} = {v[0]};", f"{h} = {v[1]}")
            self.handles[h] = Handle(name, old)

    def block(self, depth, count, loops):
        handles = dict(self.handles)
        if not self.extra and self.r.random() < 0.5:
            self.name_handle(depth)
        super().block(depth, count, loops)
        self.handles = handles


# In OkLang, for each file, and in Python: handles as parameters of functions that are no C.
HELPERS = """fn @_look(x: nullable @_h, y: @_c, by: Int) -> Int { if is_null(x) { return by; } return @_x0(y, by & 7); }
"""


class Externs(random_views.Views):
    name, what = "externs", "functions of C and handles"

    def random_file(self, r, name):
        Program.externals = []

        def types(r, name):
            states = random_types(r, name)
            first = model.External(f"extern fn {name}_x0(h: {name}_c, by: U8) -> I32;", states, 3, ATTRIBUTES[0])
            look = model.External(f"extern fn {name}_look(x: nullable {name}_h, y: {name}_c, by: I64) -> I64;", states)
            look.definition = None
            Program.externals = [first] + [random_external(r, states, f"{name}_x{k}") for k in range(1, r.randint(6, 9))]
            env = {f.name: f for f in Program.externals}

            def call(x, y, by):
                model.not_null(y)
                return by if x is None else first(y, by & 7)
            env[f"{name}_look"] = call
            random_fields.field_model.RULES.update(model.RULES, **env)
            self.externals = list(Program.externals)
            Program.externals.append(look)
            return states
        return random_fields.random_file(r, name, types, Program)

    def source(self, directory, name, states):
        text = super().source(directory, name, states)
        path = pathlib.Path(directory) / f"{name}.h"
        path.write_text(path.read_text().replace("#include <stdint.h>\n", "#include <stdint.h>\n#include <string.h>\n", 1).replace("#endif\n", "\n".join(f.definition() for f in self.externals) + "#endif\n"))
        return text + "".join(f.declaration + "\n" for f in self.externals) + HELPERS.replace("@", name)

    def seen(self, text):
        call = r"\(p\d+_x\d+\)\("
        return {
            "a function of C": len(re.findall(rf"^OK_LAYOUT\(OK_IS_FUNCTION\(", text, re.M)),
            "a call of one": len(re.findall(call, text)),
            "one in a loop with a fast copy": len(re.findall(r"^ *if \(ok_f\d+(?: && ok_w\d+)?\) \{\n *for .*\n(?:(?! *\}).*\n)*?.*" + call, text, re.M)),
            "a handle that is read": len(re.findall(r"^ *(?:const )?p\d+_[hc] \*const ok_t\d+ = (?!\()", text, re.M)),
            "a const handle": len(re.findall(r"^ *const p\d+_c \*const ok_[tv]", text, re.M)),
            "a handle that C gives": len(re.findall(r"^ *(?:const )?p\d+_[hc] \*const ok_t\d+ = " + call, text, re.M)),
            "a handle with a name": len(re.findall(r"^ *(?:const )?p\d+_[hc] \*const ok_v_h\d+", text, re.M)),
            "a test of a handle": text.count(" == NULL) return OK_HOST;"),
            "is_null": len(re.findall(r"const bool ok_t\d+ = ok_[tv]\w+ == NULL;", text)),
            "a const member that is a handle": len(re.findall(r"^OK_LAYOUT\(OK_IS\(&\(\(struct \w+ \*\)0\)->\w+, (?:const )?p\d+_[hc] \*const \*\)", text, re.M)),
            "a length for C": len(re.findall(r"^ *if \((?:\w+ < 0 \|\| )?ok_[tn]\w* > \d+\) return OK_NARROW;\n", text, re.M)),
            "two lengths that must be one": len(re.findall(r" != ok_\w+\) return OK_INDEX;", text)),
            "a least length": len(re.findall(r"^ *if \(ok_\w+ < INT64_C\(\d+\)\) return OK_INDEX;", text, re.M)),
            "a char": len(re.findall(r"^ *char ok_t\d+;", text, re.M)),
        }


if __name__ == "__main__":
    random_fields.main(Externs())
