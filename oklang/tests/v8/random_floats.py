"""Random OkLang programs with F32 and F64, and what they must do.

FloatProgram adds to the programs of random_programs.py:

  - F32 and F64 as parameters, results, variables, fields, and values from and for the host,
  - literals and constants that get their type from what is around them, as L1 of the proposal says:
    is_open below is a second description of that rule,
  - arithmetic, comparisons, conversions both ways, and the functions of which float_model.py knows every
    bit. Those of the C library are in floats.py.

What a program would show of the bits of a NaN is not specified, so such a call is left out.
"""
import re

import float_model as model
import fuzz
import programs
import random_programs

RULES = model.rules(fuzz.Trap, fuzz.OVERFLOW)
FORMATS = {"F32": model.fast32, "F64": model.fast64}
LITERALS = ["0.0", "1.0", "0.5", "2.0", "0.1", "1e-10", "3.5", "2.5e3", "0.333333333333333333", "1.0000000596046448", "16777217.0", "100.25", "7e-3", "8388608.0", "255.0", "3.4e38", "1e-40"]
WIDE = LITERALS + ["1e300", "9223372036854775808.0", "4503599627370495.5", "2e-320", "1e39"]
MATH1 = ["abs", "sqrt", "floor", "ceil", "round"]
MATH2 = ["min", "max", "min", "max", "copysign"]
LIMITS = [(0, 255), (-32768, 32767), (-8388608, 8388607), (-2**31, 2**31 - 1), (0, 9), (-3, 3), (5, 5), (-2**51, 2**51)]
Old = random_programs.NewProgram


def is_open(e):
    """Whether nothing but literals decides the type of e."""
    k = e[0]
    if k in ("float", "fconst"):
        return True
    if k == "cond":
        return is_open(e[2]) and is_open(e[3])
    if k in ("fneg", "farith", "math"):
        return all(is_open(a) for a in e[1:] if isinstance(a, tuple))
    return False


def typed(e, t):
    """The open expression e with another type, so with other values."""
    k = e[0]
    if k in ("float", "fconst"):
        return (k, e[1], t)
    if k == "cond":
        return ("cond", e[1], typed(e[2], t), typed(e[3], t))
    return tuple(typed(a, t) if isinstance(a, tuple) else t if a in FORMATS else a for a in e)


class FloatProgram(Old):
    def __init__(self, seed):
        self.started = False
        super().__init__(seed)

    # ---------- a random tree ----------

    def function(self, name):
        if not self.started:  # the records are known, and nothing uses them yet
            self.started = True
            for r, fields in self.records.items():
                self.records[r] = [(f, self.rnd.choice(["F32", "F64"]) if self.rnd.random() < 0.4 else t) for f, t in fields]
            self.types = self.types + ["F32", "F64"] * 2
        return super().function(name)

    def constants(self):
        super().constants()
        for i in range(self.rnd.randint(0, 3)):
            text = self.rnd.choice(["", "-"]) + self.rnd.choice(LITERALS)
            self.consts[f"C{i}"] = ("float", text, text)

    def literal(self, t):
        some = [n for n, (ct, _, _) in self.consts.items() if ct == "float"]
        if some and self.rnd.random() < 0.3:
            return ("fconst", self.rnd.choice(some), t)
        return ("float", self.rnd.choice(["", "", "-"]) + self.rnd.choice(LITERALS if t == "F32" else WIDE), t)

    def leaf(self, t):
        if t not in FORMATS:
            return super().leaf(t)
        nodes = [("name", n) for n, nt, _ in self.scope if nt == t]
        for n, nt, _ in self.scope:
            if nt in self.records:
                nodes += [("field", n, i, f) for i, (f, ft) in enumerate(self.records[nt]) if ft == t] * 2
        return self.rnd.choice(nodes) if nodes and self.rnd.random() < 0.7 else self.literal(t)

    def expr(self, t, depth):
        r = self.rnd.random()
        if t in FORMATS:
            return self.leaf(t) if depth <= 0 or r < 0.15 else self.real(t, depth - 1)
        if depth > 0 and t == "Bool" and r < 0.2:
            u = self.rnd.choice(["F32", "F64"])
            if r < 0.05:
                return (self.rnd.choice(["is_nan", "is_finite"]), self.fixed(u, depth - 1))
            a, b = self.expr(u, depth - 1), self.expr(u, depth - 1)
            if is_open(a) and is_open(b):
                a, b = typed(a, "F64"), typed(b, "F64")
            return ("fcompare", self.rnd.choice(list(model.COMPARE)), a, b)
        if depth > 0 and t == "Int" and r < 0.2:
            return self.to_int(depth - 1)
        return super().expr(t, depth)

    def fixed(self, t, depth):
        """An expression where nothing expects a type: if it is open, it is F64."""
        e = self.expr(t, depth)
        return typed(e, "F64") if is_open(e) else e

    def to_int(self, d):
        r = self.rnd.random()
        if r < 0.15:
            return ("abs", self.expr("Int", d))
        if r < 0.3:
            return ("max", self.expr("Int", d), self.expr("Int", d))
        if r < 0.45:
            return ("f32_bits", self.expr("F32", d))
        x = self.fixed(self.rnd.choice(["F32", "F64"]), d)
        if r < 0.7:
            return ("round_sat", x, *self.rnd.choice(LIMITS))
        return (self.rnd.choice(["trunc", "round_even"]), x)

    def real(self, t, d):
        r = self.rnd.random()
        if r < 0.08:
            return ("cond", self.expr("Bool", d), self.expr(t, d), self.expr(t, d))
        if r < 0.18:
            some = self.callable(lambda f: f.ret == t)
            return self.call(self.rnd.choice(some), d) if some else self.leaf(t)
        if r < 0.3:
            return ("to", t, self.expr("Int", d))
        if r < 0.4:
            x = self.expr("F64" if t == "F32" else "F32", d)
            if is_open(x):
                x = typed(x, "F64")  # f64(0.1) is an F64 already, and allowed
            return ("to", t, x)
        if r < 0.44 and t == "F32":
            return ("f32_from_bits", ("bits", "&", self.expr("Int", d), ("hex", 0xFFFFFFFF)) if self.rnd.random() < 0.8 else self.expr("Int", d))
        if r < 0.5:
            return ("fneg", self.expr(t, d))
        if r < 0.6:
            return ("math", self.rnd.choice(MATH1), t, self.expr(t, d))
        if r < 0.72:
            return ("math", self.rnd.choice(MATH2), t, self.expr(t, d), self.expr(t, d))
        return ("farith", self.rnd.choice("+-*/"), t, self.expr(t, d), self.expr(t, d))

    def statement(self, depth):
        if self.rnd.random() < 0.08:
            t = self.rnd.choice(["F32", "F64"])
            some = [n for n, nt, kind in self.scope if kind == "other var" and nt == t]
            if some and self.rnd.random() < 0.6:
                return ("assign", self.rnd.choice(some), self.expr(t, 2))
            e = self.expr(t, 2)
            return self.define(("var", self.name(), ("to", "F32", typed(e, "F64")) if t == "F32" and is_open(e) else e), t, "other var")
        s = super().statement(depth)
        if s[0] == "let" and s[3] is None and is_open(s[2]):  # without the annotation it would be F64
            t = next(t for n, t, _ in self.scope if n == s[1])
            return (*s[:3], t) if t == "F32" else s
        return s

    def bounds(self):
        """The Bool and float fields can be anything."""
        t = self.rnd.choice(list(self.records))
        name, values = self.name(), []
        for _, ft in self.records[t]:
            if ft == "Int":
                lo = self.rnd.choice([0, 0, 0, 1, -2])
                values.append(("clamp", self.expr("Int", 1), ("int", lo), ("int", lo + self.rnd.randint(0, 9))))
            else:
                values.append(self.expr(ft, 1))
        s = self.define(("let", name, ("record", t, values), None), t, "let")
        self.small += [("field", name, i, f) for i, (f, ft) in enumerate(self.records[t]) if ft == "Int"]
        return s

    # ---------- its text ----------

    def text(self, e):
        k = e[0]
        if k in ("float", "fconst"):
            return e[1]
        if k == "fneg":
            return f"(-({self.text(e[1])}))"
        if k == "farith":
            return f"({self.text(e[3])} {e[1]} {self.text(e[4])})"
        if k == "fcompare":
            return f"({self.text(e[2])} {e[1]} {self.text(e[3])})"
        if k == "math":
            return f"{e[1]}(" + ", ".join(self.text(a) for a in e[3:]) + ")"
        if k == "to":
            return f"{e[1].lower()}({self.text(e[2])})"
        if k in RULES and k not in ("min",):
            return f"{k}(" + ", ".join(self.text(a) if isinstance(a, tuple) else str(a) for a in e[1:]) + ")"
        return super().text(e)

    # ---------- its meaning ----------

    def eval(self, e, env):
        k = e[0]
        if k in ("float", "fconst"):
            text = self.consts[e[1]][1] if k == "fconst" else e[1]
            v = model.F32.literal(text.lstrip("-")) if e[2] == "F32" else model.F64.literal(text.lstrip("-"))
            return -v if text[0] == "-" else v
        try:
            if k == "fneg":
                return -self.eval(e[1], env)
            if k == "farith":
                a = self.eval(e[3], env)
                return FORMATS[e[2]].arith(e[1], a, self.eval(e[4], env))
            if k == "fcompare":
                a = self.eval(e[2], env)
                return model.COMPARE[e[1]](a, self.eval(e[3], env))
            if k == "math":
                v = [self.eval(a, env) for a in e[3:]]
                return FORMATS[e[2]].sqrt(*v) if e[1] == "sqrt" else FORMATS[e[2]].integer(*v, e[1]) if e[1] in ("floor", "ceil", "round") else RULES[e[1]](*v)
            if k == "to":
                return FORMATS[e[1]].convert(self.eval(e[2], env))
            if k in RULES and k != "min":
                return RULES[k](*(self.eval(a, env) if isinstance(a, tuple) else a for a in e[1:]))
        except model.Unspecified:
            raise fuzz.TooLong
        return super().eval(e, env)

    def value(self, t):
        if t not in FORMATS:
            return super().value(t)
        fmt = FORMATS[t]
        return self.rnd.choice(model.edges(fmt)) if self.rnd.random() < 0.3 else fmt.convert(self.rnd.randint(-2000, 2000) / self.rnd.choice([1, 2, 8, 10, 300]))

    @staticmethod
    def plain(v):
        """What the host makes of an argument: a number for each float. All NaNs are the same to it."""
        return tuple(map(FloatProgram.plain, v)) if isinstance(v, tuple) else v if not isinstance(v, float) else 1 if v != v else model.bits64(v)

    @staticmethod
    def given(state):
        """An F32 or F64 from a host function."""
        return ((state >> 20 & 255) - 128) / 8

    def run_host(self, fn, args):
        """Like the older one, which does not know floats: it gets numbers, and gives the state for a float."""
        params = [(n, "Int" if t in FORMATS else t) for n, t in fn.params]
        fields = self.records.get(fn.ret, [])
        ctx = args[0]
        plain = [ctx] + [a if t in ("Bytes", "Text") else self.plain(a) for (_, t), a in zip(fn.params[1:], args[1:])]
        result = super().run_host(fn._replace(params=params, ret="Int" if fn.ret in FORMATS else fn.ret), plain)
        state = ctx[0]
        if fn.ret in FORMATS:
            return self.given(state)
        if not any(t in FORMATS for _, t in fields):
            return result
        out = []
        for (_, t), v in zip(fields, result):
            state = programs.mixed(state, 1)
            out.append(self.given(state) if t in FORMATS else v)
        return tuple(out)

    # ---------- the calls in C ----------

    @staticmethod
    def c_type(t):
        return {"F32": "float", "F64": "double"}.get(t) or Old.c_type(t)

    def c_value(self, t, v):
        return f"f32_of(0x{model.bits32(v):08x}u)" if t == "F32" else f"f64_of(0x{model.bits64(v):016x}u)" if t == "F64" else super().c_value(t, v)

    def adapters(self):
        out = super().adapters()
        for f in self.hosts:
            start = out.index(f"int ok_host_{f.name}(")
            end = out.index("\n}\n", start)
            text = out[start:end].replace("ok_rec_F32 ", "float ").replace("ok_rec_F64 ", "double ")
            for n, t in f.params:
                if t in FORMATS:
                    text = text.replace(f"mix(c, (uint64_t){n});", f"mix(c, number({n}));")
                for field, ft in self.records.get(t, []):
                    if ft in FORMATS:
                        text = text.replace(f"mix(c, (uint64_t){n}->f_{field});", f"mix(c, number({n}->f_{field}));")
            for field, ft in self.records.get(f.ret, []):
                if ft in FORMATS:
                    text = text.replace(f"ok_out->f_{field} = r.state >> 12 & 1;", f"ok_out->f_{field} = ({self.c_type(ft)})((int)(r.state >> 20 & 255) - 128) / 8;")
            if f.ret in FORMATS:
                text = text.replace("*ok_out = c->state >> 12 & 1;", f"*ok_out = ({self.c_type(f.ret)})((int)(c->state >> 20 & 255) - 128) / 8;")
            out = out[:start] + text + out[end:]
        return out

    def host(self):
        """A float is compared by its bits, but every NaN is the same."""
        text = super().host()
        text = re.sub(r"check\(([^,;]*?) == f(32|64)_of\((0x\w+)\), ", r"check(same\2(\1, \3), ", text)
        return FLOATS + text


FLOATS = """#include <stdint.h>
#include <string.h>
static float f32_of(uint32_t bits) { float x; memcpy(&x, &bits, sizeof x); return x; }
static double f64_of(uint64_t bits) { double x; memcpy(&x, &bits, sizeof x); return x; }
static int same32(float x, uint32_t bits) { const float y = f32_of(bits); return y != y ? x != x : memcmp(&x, &y, sizeof x) == 0; }
static int same64(double x, uint64_t bits) { const double y = f64_of(bits); return y != y ? x != x : memcmp(&x, &y, sizeof x) == 0; }
static uint64_t number(double x) { uint64_t u; memcpy(&u, &x, sizeof u); return x != x ? 1 : u; }
int use_floats(void);
int use_floats(void) { return same32(f32_of(0), 0) + same64(f64_of(0), 0) + (int)number(0); }
"""
