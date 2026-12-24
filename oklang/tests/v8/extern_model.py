"""Functions and handles of C (L13), as the v0.8 proposal has them: what view_model.py is for structs. It knows nothing of the compiler.

A handle is a field with the type Handle; in memory it is a pointer like that of a buffer field. As a value it is a place in memory, or None for NULL.

An External is an 'extern fn', read from its declaration. A call of one in Python does what the proposal says of a call: the arguments are there
already, then comes every test, in the order of the parameters, and then the function, or an error and no function. The function itself is written
twice, in C and here, from the same declaration: it mixes all that it gets into one number, looks at what is behind each pointer, and stores something behind
each one that is not const. So a wrong argument, a wrong length and a wrong order of things give another number, and what C changes behind the back of the
program must be seen by it. L23 is kept: C writes numbers, and neither a pointer nor a length.
"""
import re
import struct

import field_model
import fuzz
import random_buffers
import state_model
import view_model  # it has more types for the others
from field_model import Buffer
from state_model import C_TYPES, RANGES, View

INTS = [t for t in dict.keys(random_buffers.CODES) if t in RANGES]
U64 = 2**64


class Handle(str):
    """The type of a field that is a handle."""
    def __new__(cls, name, nullable):
        h = super().__new__(cls, "nullable " * nullable + name)
        h.name, h.nullable = name, nullable
        return h


codes_missing = type(state_model.CODES).__missing__
type(state_model.CODES).__missing__ = lambda self, name: "Q" if isinstance(name, Handle) else codes_missing(self, name)
random_value = state_model.random_value
state_model.random_value = lambda r, t, small: 0 if isinstance(t, Handle) else random_value(r, t, small)


def place_behind(p):
    """What a handle at a place in memory points to, or None."""
    target, = struct.unpack_from("<Q", p.memory, p.offset)
    if not target:
        return None
    return field_model.Place(p.states, p.memory, p.memory.targets[target - 1], (p.states.handles[p.t[0].name][1], ()))


def not_null(h):
    if h is None:
        raise fuzz.Trap(8)
    return h


def load(*place):
    p = state_model.resolve(*place)
    if not isinstance(p.t[0], Handle):
        return state_model.load(*place)
    h = place_behind(p)
    return h if p.t[0].nullable else not_null(h)


RULES = dict(view_model.RULES, load=load, not_null=not_null, is_none=lambda h: h is None)


class States(view_model.States):
    def __init__(self):
        super().__init__()
        self.handles = {}  # name -> (whether it is a pointer to const, the state that it points to)

    def plain(self, name):
        return super().plain(name) and not any(isinstance(t[0], Handle) for _, t in self.fields[name])

    def member(self, name, field, t):
        if not isinstance(t[0], Handle):
            return super().member(name, field, t)
        return f"{'const ' * self.handles[t[0].name][0]}{t[0].name} *{'const ' * (field in self.const.get(name, ()))}{field};"

    def source(self):
        return "".join(f"extern handle {'const ' * const}{name};\n" for name, (const, _) in self.handles.items()) + super().source()

    def header(self):
        first, rest = super().header().split("#include <stdint.h>\n", 1)
        return first + "#include <stdint.h>\n" + "".join(f"{self.c_type(state)};\ntypedef {self.c_type(state)} {name};\n" for name, (_, state) in self.handles.items()) + rest

    def ends(self):
        """(state, field) of every length: C does not change one while a program runs."""
        found = set()
        for name, fields in self.fields.items():
            for _, (t, _) in fields:
                if isinstance(t, Buffer) and not isinstance(t.length, int):
                    found.add((name, t.length[0]))
                    if len(t.length) == 2:
                        found.add((dict(fields)[t.length[0]][0], t.length[1]))
        return found

    def numbers(self, name):
        """[(offset, type)] of the numbers in a state that are no float and that C may change. Only those of the state itself, not of one in it."""
        offsets, _ = self.offsets(name)
        return [(offsets[f], t) for f, (t, sizes) in self.fields[name] if not sizes and t in RANGES and (name, f) not in self.ends()]


block, fill = field_model.World.block, field_model.World.fill


def block_with_handles(self, name, data, count):
    at = block(self, name, data, count)
    if name in self.states.fields:
        size = self.states.size((name, ()))
        self.cells += [at + k * size + o for k in range(count) for o, t in self.states.leaves(name) if isinstance(t, Handle)]
    return at


def fill_with_handles(self, r, name, at, sizes=(3, 5, 12, 12, 12, 16), alias=0.4, odd=0.03):
    """The handles come last: they often point to a state that something else has, too."""
    fill(self, r, name, at, sizes, alias, odd)
    for steps, t, _ in self.states.places(name):
        if isinstance(t[0], Handle) and field_model.ANY not in steps:
            for p in field_model.every(field_model.Place(self.states, self.memory, at, (name, ())), steps):
                if r.random() >= (0.25 if t[0].nullable else odd / 2):
                    self.set(p.offset, self.buffer(r, self.states.handles[t[0].name][1], 1, max(alias, 0.6)))


field_model.World.block, field_model.World.fill = block_with_handles, fill_with_handles


# ---------------------------------------------------------------- functions

class Param:
    def __init__(self, text, states):
        self.name, t = re.fullmatch(r"(\w+): (.*)", text).groups()
        m = re.fullmatch(r"(mut )?(\w+)\[(\d*)\](?: len (\w+))?", t)
        self.elem, self.can, self.least, self.length = (m[2], bool(m[1]), int(m[3] or 0), m[4]) if m else (None, t.startswith("mut "), 0, None)
        self.t = t.replace("mut ", "")
        self.nullable = t.startswith("nullable ")
        self.handle = self.t.replace("nullable ", "") if self.t.replace("nullable ", "") in states.handles else None
        self.state = self.t if self.t in states.fields else None
        self.counted = False  # it is a length

    def c_type(self, states):
        if self.handle:
            return f"{'const ' * states.handles[self.handle][0]}{self.handle} *"
        if self.elem:
            return f"{'' if self.can else 'const '}{'void' if self.elem == 'Void' else C_TYPES[self.elem]} *"
        return f"{'' if self.can else 'const '}{states.c_type(self.t)} *" if self.state else "const char *" if self.t == "Text" else C_TYPES[self.t] + " "


class External:
    def __init__(self, declaration, states, seed=1, attribute="static inline"):
        self.declaration, self.states, self.seed, self.attribute = declaration, states, seed, attribute
        self.name, params, self.result = re.fullmatch(r"extern fn (\w+)\((.*)\)(?: -> (.*))?;", declaration).groups()
        self.params = [Param(p, states) for p in params.split(", ")] if params else []
        by_name = {p.name: p for p in self.params}
        for p in self.params:
            if p.length:
                by_name[p.length].counted = True
        self.written = [p for p in self.params if not p.counted]
        self.entered = 0

    def handle_result(self):
        return (self.result or "").replace("nullable ", "") in self.states.handles

    # ---- in Python

    def __call__(self, *args):
        assert len(args) == len(self.written)
        given = {p.name: a for p, a in zip(self.written, args)}
        first = {}
        for p in reversed(self.params):
            if p.length:
                first[p.length] = p
        for p in self.params:
            if p.counted:
                n = given[first[p.name].name].length
                if not 0 <= n <= min(RANGES[p.t][1], fuzz.MAX):
                    raise fuzz.Trap(4)
                given[p.name] = n
            elif p.length:
                if given[p.name].length != given[first[p.length].name].length:
                    raise fuzz.Trap(3)
            elif p.least:
                if given[p.name].length < p.least:
                    raise fuzz.Trap(3)
            elif p.t in RANGES:
                if not RANGES[p.t][0] <= given[p.name] <= RANGES[p.t][1]:
                    raise fuzz.Trap(4)
            elif p.handle and not p.nullable:
                not_null(given[p.name])
        self.entered += 1
        a = self.seed
        for p in self.params:
            v = given[p.name]
            if p.elem:
                n = p.least or v.length
                for i in range(n):
                    a = self.mix(a, p.elem, self.element(v, p.elem, i))
                    if p.can:
                        View(v.memory, v.offset + i * v.size, 1, v.t).put(0, float(a & 15) if v.t in ("F32", "F64") else a & 15)
            elif p.handle or p.state:
                a = (a * 31 + (7 if v is None else 5)) % U64
                some = self.states.numbers(p.state or self.states.handles[p.handle][1])
                for k, (at, t) in enumerate(some if v is not None else ()):
                    a = (a * 31 + View(v.memory, v.offset + at, 1, "U64" if t == "Size" else t).get(0)) % U64
                    if k == len(some) - 1 and (p.can or p.handle and not self.states.handles[p.handle][0]):
                        View(v.memory, v.offset + at, 1, t).put(0, a & 15)
            elif p.t == "Text":
                a = (a * 31 + len(v) + (v.encode()[0] if v else 0)) % U64
            else:
                a = self.mix(a, p.t, v)
        return self.give(a, given)

    @staticmethod
    def element(v, elem, i):
        if elem == "Size":
            return View(v.memory, v.offset + i * 8, 1, "U64").get(0)  # C sees all of a size_t
        return View(v.memory, v.offset + i * v.size, 1, v.t).get(0)

    @staticmethod
    def mix(a, t, v):
        return (a * 31 + ((1 if v > 0.5 else 2 if v < -0.5 else 3) if t in ("F32", "F64") else int(v))) % U64

    def give(self, a, given):
        t = self.result
        if not t:
            return None
        if self.handle_result():
            h = given[self.back().name] if a % 5 else None
            return h if t.startswith("nullable ") else not_null(h)
        if t == "Bool":
            return a % 2 == 1
        if t in ("F32", "F64"):
            return (a % 64) * 0.25 - 4
        if t == "Text":
            return "" if a % 3 else not_null(None)
        if t == "Size":
            if a % 8 == 0:
                raise fuzz.Trap(4)
            return a % 1000
        bits = 8 * struct.calcsize(random_buffers.CODES[t])
        v = a if a % 16 == 0 else a % 64
        v %= 2**bits
        lo, hi = RANGES[t]
        return v - 2**bits if v > hi else v

    def back(self):
        """The parameter that a function with a handle as its result gives back."""
        return next(p for p in self.params if p.handle == self.result.replace("nullable ", ""))

    # ---- in C

    def prototype(self):
        t = self.result
        if not t:
            c = "void "
        elif self.handle_result():
            c = self.back().c_type(self.states)
        else:
            c = "const char *" if t == "Text" else C_TYPES[t] + " "
        return f"{c}{self.name}({', '.join(p.c_type(self.states) + p.name for p in self.params) or 'void'})"

    def definition(self):
        out = [f"{self.attribute} {self.prototype()} {{".lstrip(), f"    uint64_t a = {self.seed};"]

        def mix(t, v):
            return f"a = a * 31 + ({v} > 0.5 ? 1 : {v} < -0.5 ? 2 : 3);" if t in ("F32", "F64") else f"a = a * 31 + (uint64_t){'(uint8_t)' if t == 'Char' else ''}{v};"
        for p in self.params:
            v = p.name
            if p.elem:
                n = f"{p.least}" if p.least else f"(int64_t){p.length}"
                e = f"((const uint8_t *){v})[i]" if p.elem == "Void" else f"{v}[i]"
                put = "" if not p.can else f" ((uint8_t *){v})[i] = (uint8_t)(a & 15);" if p.elem in ("Void", "Char") else f" {v}[i] = ({C_TYPES[p.elem]})(a & 15);"
                out.append(f"    for (int64_t i = 0; i < {n}; i++) {{ {mix(p.elem, e)}{put} }}")
            elif p.handle or p.state:
                out.append(f"    a = a * 31 + ({v} ? 5 : 7);")
                some = self.states.numbers(p.state or self.states.handles[p.handle][1])
                for k, (at, t) in enumerate(some):
                    put = f" x = ({C_TYPES[t]})(a & 15); memcpy((unsigned char *){v} + {at}, &x, sizeof x);" if k == len(some) - 1 and (p.can or p.handle and not self.states.handles[p.handle][0]) else ""
                    out.append(f"    if ({v}) {{ {C_TYPES[t]} x; memcpy(&x, (const unsigned char *){v} + {at}, sizeof x); {mix(t, 'x')}{put} }}")
            elif p.t == "Text":
                out.append(f"    a = a * 31 + strlen({v}) + (uint8_t){v}[0];")
            else:
                out.append("    " + mix(p.t, v))
        t = self.result
        if not t:
            out.append("    (void)a;")
        elif self.handle_result():
            out.append(f"    return a % 5 ? {self.back().name} : NULL;")
        elif t == "Text":
            out.append('    return a % 3 ? "" : NULL;')
        elif t == "Bool":
            out.append("    return a % 2 == 1;")
        elif t in ("F32", "F64"):
            out.append(f"    return ({C_TYPES[t]})(a % 64) * ({C_TYPES[t]})0.25 - 4;")
        elif t == "Size":
            out.append("    return a % 8 == 0 ? SIZE_MAX : (size_t)(a % 1000);")
        else:
            out.append(f"    return ({C_TYPES[t]})(a % 16 == 0 ? a : a % 64);")
        return "\n".join(out) + "\n}\n"
