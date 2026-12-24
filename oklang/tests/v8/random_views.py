#!/usr/bin/env python3
"""Differential fuzzer for views of C structs. Run from oklang/ (make fuzz).

The programs are those of random_fields.py, but C defines most of their states, in a header that is made for each program: structs with more
members than the view shows, in another order, with const members, and with the types that only C has: size_t, char, void *. Other states
define a struct that the header only declares ('as'). Arrays of char and pointers to char or void are passed on as a U8[], and
buffers of all types as a Char[] or a Void[]. The reference is view_model.py. It has all members, so a byte of one that the program does not
see must be what it was. The C compiler, for its part, has to accept every view.

  --programs N --cases N --seed N   how much, and which (default 60, 40, 1)
  --ok PATH    compiler (./ok)      --cc CC    C compiler (cc)
  --dir PATH   work files (build/fuzz-views); a failing program stays there
"""
import pathlib
import re
import sys

sys.dont_write_bytecode = True  # no __pycache__ in the source tree
HERE = pathlib.Path(__file__).resolve().parent
sys.path[:0] = [str(HERE.parent), str(HERE)]
import view_model  # first: it has more types for the others
import random_fields
from field_model import Buffer

INTS = ["U8", "Char", "I16", "U32", "I32", "I64", "Size"]  # whose bytes are what they are: which NaN an operation gives is not known


def random_types(r, name):
    """The states of random_fields.py, some of them as views."""
    while True:
        states = change(r, random_fields.random_types(r, name))
        last = list(states.fields)[-1]
        if last in states.view and any(isinstance(t[0], Buffer) for _, t in states.shown(last)):
            return states


def change(r, old):
    states = view_model.States()
    roots, ends = set(), set()  # (state, field) of what a length starts with, and of the length itself
    for name, fields in old.fields.items():
        for _, t in fields:
            if isinstance(t[0], Buffer) and not isinstance(t[0].length, int):
                roots.add((name, t[0].length[0]))
                ends.add((name, t[0].length[0]) if len(t[0].length) == 1 else (dict(fields)[t[0].length[0]][0], t[0].length[1]))
    for i, (name, fields) in enumerate(old.fields.items()):
        new = []
        for f, (t, sizes) in fields:
            if isinstance(t, Buffer):
                more = {"U8": ["Char", "Void"], "I64": ["Size"]}.get(t.elem)
                if more and r.random() < 0.6:
                    t = Buffer(r.choice(more), t.can, t.length)
            elif t == "I64" and r.random() < 0.5:
                t = "Size"
            elif t == "U8" and (name, f) not in ends and r.random() < 0.5:
                t = "Char"
            elif t in old.fields and t not in states.view and (name, f) not in roots and i and r.random() < 0.8:  # C cannot have it in a struct
                t = r.choice([*states.view] or ["F32"])
            new.append((f, (t, sizes)))
        inner = [t[0] for _, t in new if t[0] in old.fields]
        if i and all(t in states.view for t in inner):
            shown = [f for f, _ in new if (name, f) in roots | ends or r.random() < 0.9] or [new[0][0]]
            states.const[name] = {f for f in shown if r.random() < 0.12}
            states.loose |= {(name, f) for f, t in new if isinstance(t[0], Buffer) and r.random() < 0.3}
            r.shuffle(shown)
            states.view[name] = shown
            for k in range(r.randint(0, 4)):
                sizes = r.choice([(), (), (3,), (2, 2)])
                new.insert(r.randint(0, len(new)), (f"hidden{k}", (r.choice([*view_model.state_model.C_TYPES, *states.view][:-1]), sizes)))
        elif r.random() < 0.5:
            states.tag[name] = f"{name}_c"
        states.fields[name] = new
    return states


class Program(random_fields.Program):
    def view(self, t, writable):
        """Also the chars and the bytes of C for a U8[]."""
        r = self.r
        if t == "U8" and not self.whole and r.random() < 0.6:
            sizes = []
            p = self.path(lambda x: x[0] == "Char" and len(x[1]) == 1 and (sizes.append(x[1][0]) or True), writable)
            if p and r.random() < 0.5:
                return self.part(p, min(sizes))
            p = self.path(lambda x: isinstance(x[0], Buffer) and x[0].elem in ("Char", "Void") and not x[1] and (x[0].can or not writable))
            if p:
                return p[0], f"view({p[1]})"
        return super().view(t, writable)

    def numbers(self, writable):
        """A buffer of numbers of some type, for a Void[]."""
        t = self.r.choice(INTS)
        if t in ("I16", "Char", "Size"):  # no parameter has them
            p = self.path(lambda x: isinstance(x[0], Buffer) and x[0].elem == t and not x[1] and (x[0].can or not writable)) if self.r.random() < 0.5 else self.path(lambda x: x[0] == t and len(x[1]) == 1, writable)
            return p and (p[0], f"view({p[1]})")
        return self.view(t, writable)

    def value(self, depth):
        if depth > 0 and self.r.random() < 0.04:
            v = self.numbers(False)
            if v:
                return f"{self.file}_sum({v[0]})", f"byte_sum(bytes_of({v[1]}))"
        return super().value(depth)

    def store(self, depth):
        t = self.r.choice(["Size", "Char", None, None])
        p, v = t and self.path(lambda x: x == (t, ()), True), t and self.fitting(t)
        if p and v:
            self.line(depth, f"{p[0]} = {v[0]};", f"store(({p[1]},), {v[1]})")
        else:
            super().store(depth)

    def move(self, depth):
        if self.r.random() < 0.3:
            v, i = self.numbers(True), self.index(1)
            if v and i:
                self.line(depth, f"{self.file}_flip({v[0]}, {i[0]});", f"byte_flip(bytes_of({v[1]}), {i[1]})")
                return
        if self.r.random() < 0.3:  # chars and sizes, which the others do not know
            t = self.r.choice(["Char", "Size"])
            some = []
            for writable in True, False:
                p = self.path(lambda x: x[0] == t and len(x[1]) == 1, writable) if self.r.random() < 0.6 else self.path(lambda x: isinstance(x[0], Buffer) and x[0].elem == t and not x[1] and (x[0].can or not writable))
                some.append(p and (p[0], f"view({p[1]})"))
            to, start, v = *some, self.fitting(t)
            if to and v and (not start or self.r.random() < 0.5):
                self.line(depth, f"fill({to[0]}, {v[0]});", f"fill({to[1]}, {v[1]})")
            elif to and start:
                n = f"min(len({to[0]}), len({start[0]}))", f"min({to[1]}.length, {start[1]}.length)"
                self.line(depth, f"copy({to[0]}[0..{n[0]}], {start[0]}[0..{n[0]}]);", f"copy({to[1]}.slice(0, {n[1]}), {start[1]}.slice(0, {n[1]}))")
            return
        super().move(depth)


# In OkLang, for each file, and in Python.
BYTES = """fn @_count(x: U8[]) -> Int { var n = 0; for i in 0..len(x) { n = n + x[i] * (i + 1); } return n; }
fn @_sum(x: Void[]) -> Int { return @_count(x); }
fn @_turn(x: mut U8[], i: Int) { x[i] = x[i] ^ 129; }
fn @_flip(x: mut Char[], i: Int) { @_turn(x, i); }
"""


def byte_flip(x, i):
    x.put(i, x.get(i) ^ 129)


view_model.field_model.RULES.update(view_model.RULES, byte_sum=lambda x: sum(x.get(i) * (i + 1) for i in range(x.length)), byte_flip=byte_flip)


class Views(random_fields.Fields):
    name, what = "views", "views of C structs"

    def random_file(self, r, name):
        return random_fields.random_file(r, name, random_types, Program)

    def source(self, directory, name, states):
        (pathlib.Path(directory) / f"{name}.h").write_text(f"#ifndef {name}_H\n#define {name}_H\n{states.header()}#endif\n")
        return f'include "{name}.h";\n' + states.source() + BYTES.replace("@", name)

    def c_type(self, states, name):
        return states.c_type(name)

    def seen(self, text):
        return {
            "a view": text.count("/* extern state "),
            "a struct of C that the program defines": len(re.findall(r"/\* state \w+ as ", text)),
            "a const member": len(re.findall(r"\bOK_IS\(&\(\(struct \w+ \*\)0\)->\w+, (?:const (?!\w+ \*[*(])|\w[\w ]*\*const )", text)),
            "a buffer field of a view": len(re.findall(r"= (?:\([\w *]+\))?\(?\*?ok_p_\w+(?:->|\)\.)(?!f_)\w+(?:\[.*\])*;\n.*extent\(", text)),
            "a Size that is read": text.count(" > INT64_MAX) return OK_NARROW;"),
            "a Size that is stored": text.count("ok_fits_size("),
            "a Size as a length": text.count("= ok_size_extent("),
            "a Char that is read": text.count("= (uint8_t)"),
            "a Char that is stored": text.count("*(uint8_t *)&"),
            "bytes of C as a U8[]": text.count("(uint8_t *)ok_p_") + text.count("(const uint8_t *)ok_p_"),
            "numbers as bytes": len(re.findall(r"ok_fn_p\d+_(?:sum|flip)\((?!ok_[pv]_x)", text)),
            "a fill or a copy of chars or sizes": len(re.findall(r"sizeof\((?:char|size_t)\)\)|\[ok_k\d+\] = \((?:uint8_t|size_t)\)", text)),
            "a ref": len(re.findall(r"struct \w+ \*const ok_v_e\d+ = &", text)),
        }


if __name__ == "__main__":
    random_fields.main(Views())
