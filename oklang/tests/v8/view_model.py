"""Views of C structs (L10), as the v0.8 proposal has them: field_model.py for structs that C defines. It knows nothing of the compiler.

A state is an ordinary one, "as" (the program defines a struct of C), or a "view": then States.fields has all members of the struct in
the order of C, also those that the view does not show; States.view has the names of the others, in the order of the view. Nothing may change a hidden
member, so all bytes of a struct are compared like those of every other state.

Three types are only there: Size, where a value of 2^63 or more stops the function when it is read; Char, which is 0..255; and Void as the elements of a buffer.
"""
import field_model
import fuzz
import random_buffers
import state_model
from field_model import ANY, Buffer
from state_model import View



class Codes(dict):
    """Those of random_buffers.py and more. A program can declare arrays and tables of the ones that a loop over this finds, and of no others."""
    def __iter__(self):
        return (t for t in super().__iter__() if t not in ("Size", "Char"))


random_buffers.CODES = Codes(random_buffers.CODES)
for table, more in (random_buffers.CODES, {"Size": "Q", "Char": "B"}), (random_buffers.C_TYPES, {"Size": "size_t", "Char": "char"}), (random_buffers.RANGES, {"Size": (0, fuzz.MAX), "Char": (0, 255)}):
    table.update(more)
state_model.CODES.update(Size="Q", Char="B")
state_model.C_TYPES.update(Size="size_t", Char="char")
state_model.EDGES.update(Size=[0, 1, 2**31 - 1, 2**31, 2**32 - 1, 2**32, fuzz.MAX - 1, fuzz.MAX], Char=[0, 1, 10, 65, 127, 128, 200, 255])

get, random_value, elements = View.get, state_model.random_value, field_model.elements


def get_checked(self, i):
    v = get(self, i)
    if self.t == "Size" and v > fuzz.MAX:
        raise fuzz.Trap(fuzz.NARROW)
    return v


def elements_or_bytes(field):
    """What a function gets for a Void[] is a U8[]."""
    b = field.t[0]
    if b.elem != "Void":
        return elements(field)
    as_u8 = field_model.Place(field.states, field.memory, field.offset, (Buffer("U8", b.can, b.length), ()))
    as_u8.owner = field.owner
    return elements(as_u8)


View.get = get_checked
field_model.elements = elements_or_bytes
state_model.random_value = lambda r, t, small: r.choice([2**63, 2**64 - 1]) if t == "Size" and r.random() < 0.02 else random_value(r, t, small)


def bytes_of(v):
    """A buffer of numbers as an argument for a Char[] or a Void[]: L10, and condition K3c-2."""
    assert isinstance(v, View)
    return View(v.memory, v.offset, v.length * v.size, "U8")


RULES = dict(field_model.RULES, bytes_of=bytes_of)


class States(field_model.States):
    def __init__(self):
        super().__init__()
        self.view = {}   # name -> what it shows, in the order of the view
        self.tag = {}    # name -> the name of its struct, for an 'as'
        self.const = {}  # name -> members of a view that are const in C
        self.loose = set()  # (name, member): a read-only buffer field whose elements are not const in C

    def shown(self, name):
        types = dict(self.fields[name])
        return [(f, types[f]) for f in self.view[name]] if name in self.view else self.fields[name]

    def fixed(self, name):
        return super().fixed(name) | self.const.get(name, set())

    def plain(self, name):
        return name not in self.view and super().plain(name)

    def c_type(self, t):
        return state_model.C_TYPES.get(t) or f"struct {self.tag.get(t) or t if t in self.view or t in self.tag else 'ok_st_' + t}"

    def source(self):
        def text(t):
            sizes = "".join(f"[{n}]" for n in t[1])
            return t[0].replace("@", sizes) if isinstance(t[0], Buffer) else t[0] + sizes
        out = ""
        for name in self.fields:
            head = f"extern state {name}" if name in self.view else f"state {name} as {self.tag[name]}" if name in self.tag else f"state {name}"
            out += f"{head} {{ {', '.join(f'{f}: ' + 'const ' * (f in self.const.get(name, ())) + text(t) for f, t in self.shown(name))} }}\n"
        return out

    def member(self, name, field, t):
        """The declaration of a member in C."""
        b, const = t[0], "const " * (field in self.const.get(name, ()))
        dims = "".join(f"[{n}]" for n in t[1])
        if not isinstance(b, Buffer):
            return f"{const}{self.c_type(b)} {field}{dims};"
        elem = "void" if b.elem == "Void" else self.c_type(b.elem)
        return f"{'' if b.can or (name, field) in self.loose else 'const '}{elem} *{const}{field}{dims};"

    def header(self):
        """The structs that C defines, as somebody would write them by hand; what the program defines is only declared."""
        out = "#include <stdbool.h>\n#include <stddef.h>\n#include <stdint.h>\n" + "".join(f"{self.c_type(name)};\n" for name in self.fields)
        for name in self.view:
            out += f"struct {name} {{\n{''.join(f'    {self.member(name, f, t)}' + chr(10) for f, t in self.fields[name])}}};\n"
        return out


buffer = field_model.World.buffer
field_model.World.buffer = lambda self, r, t, *more: buffer(self, r, "U8" if t == "Void" else t, *more)
