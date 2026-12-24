#!/usr/bin/env python3
"""Differential fuzzer for loops over buffers with what v0.8 adds. Run from oklang/ (make fuzz).

This is ../fuzz.py, with the same arguments, checks and C program, and more in its programs:
& | ^ << >> ~, wrap_add, wrap_mul, hexadecimal literals and constants, also in indexes; 'break' and
'continue'; helpers without a result, calls of them as statements, and 'drop'; max and abs; F32 and F64
that come from elements and indexes, are added up in a 'var', and go back into elements, indexes and
conditions. So the loops that get a preflight have them, in the copy without index checks and in the
one with all.
"""
import pathlib
import re
import sys

sys.dont_write_bytecode = True  # no __pycache__ in the source tree
HERE = pathlib.Path(__file__).resolve().parent
sys.path[:0] = [str(HERE.parent), str(HERE)]
import float_model
import fuzz
import model

RULES = model.rules(fuzz.Trap, fuzz.OVERFLOW)
REAL = float_model.rules(fuzz.Trap, fuzz.OVERFLOW)


def bits_of(x):
    if x != x:
        raise fuzz.TooLong  # which NaN it is, is not specified: this call is left out
    return REAL["f32_bits"](x)


FLOATS = {**{name: REAL[name] for name in ("trunc", "round_even", "round_sat", "abs", "max", "is_nan", "f32", "f64")}, "f32_bits": bits_of, "real_min": REAL["min"],
          "real_F32": float_model.fast32.arith, "real_F64": float_model.fast64.arith, "root_F32": float_model.fast32.sqrt, "root_F64": float_model.fast64.sqrt,
          "lit_F32": float_model.F32.literal, "lit_F64": float_model.F64.literal}
Old = fuzz.Program


class NewProgram(Old):
    def __init__(self, rng, v3, name, helpers=(), helper=False):
        self.consts = {f"{name}_K{i}": rng.choice([0, 1, 3, 7, 15, 63, 255, 0xFFFF, 0xFFFFFFFF, -1, -256, rng.randint(-9, 99)]) for i in range(rng.randint(0, 2))}
        self.reals = []  # visible (name, type)
        super().__init__(rng, v3, name, helpers, helper)
        if helper and rng.random() < 0.3:  # without a result
            self.ret = None
            self.ok = [re.sub(r"\breturn .*?;", "return;", line) for line in self.ok]
            self.py = [re.sub(r"\breturn .*", "return", line) for line in self.py]

    # An expression is a pair (OkLang, Python).
    def bits(self, op, a, b):
        return (f"({a[0]} {op} {b[0]})", f"bits('{op}', {a[1]}, {b[1]})")

    def constant(self):
        r = self.r
        if self.consts and r.random() < 0.4:
            name = r.choice(list(self.consts))
            return (name, f"({self.consts[name]})")
        x = r.choice([1, 3, 7, 15, 31, 63, 127, 255, 0xFFFF, 0xFFFFFFFF, r.randint(0, 300)])
        return (f"0x{x:X}", str(x)) if r.random() < 0.5 else self.number(x if r.random() < 0.9 else -x)

    def count(self):
        r = self.r
        return self.number(r.choice([0, 1, 2, 3, 4, 8, 16, 31, 32, 62, 63])) if r.random() < (0.97 if self.tame else 0.7) else r.choice([self.number(-1), self.number(64), self.name()])

    # ---------- floats

    def literal(self, t):
        text = self.r.choice(["0.5", "0.1", "2.0", "1.5", "255.0", "0.333333333333", "1e-3", "3.0000001", "0.0", "1e9"])
        return (text, f"lit_{t}('{text}')")

    def real(self, t, depth):
        """An expression whose type does not depend on what is around it."""
        r = self.r
        names = [n for n, nt in self.reals if nt == t]
        if depth <= 0 or r.random() < 0.2:
            if names and r.random() < 0.6:
                return (r.choice(names),) * 2
            a = self.value(min(depth, 1))
            return (f"{t.lower()}({a[0]})", f"{t.lower()}({a[1]})")
        x = r.random()
        a = self.real(t, depth - 1)
        if x < 0.08:
            other = self.real("F64" if t == "F32" else "F32", depth - 1)
            return (f"{t.lower()}({other[0]})", f"{t.lower()}({other[1]})")
        if x < 0.14:
            return (f"(-{a[0]})", f"(-{a[1]})")
        if x < 0.2:
            return (f"sqrt({a[0]})", f"root_{t}({a[1]})")
        b = self.literal(t) if r.random() < 0.6 else self.real(t, depth - 1)
        if r.random() < 0.3:
            a, b = b, a
        if x < 0.35:
            name = r.choice(["min", "max"])
            return (f"{name}({a[0]}, {b[0]})", f"{'real_min' if name == 'min' else 'max'}({a[1]}, {b[1]})")
        op = r.choice("++-**/")
        return (f"({a[0]} {op} {b[0]})", f"real_{t}('{op}', {a[1]}, {b[1]})")

    def cut(self, lo, hi, depth=2):
        """An Int from lo to hi from a float."""
        a = self.real(self.r.choice(["F32", "F64"]), depth)
        return (f"round_sat({a[0]}, {lo}, {hi})", f"round_sat({a[1]}, {lo}, {hi})")

    def from_float(self, depth):
        x = self.r.random()
        a = self.real("F32" if x < 0.2 else self.r.choice(["F32", "F64"]), depth)
        if x < 0.2:
            return (f"f32_bits({a[0]})", f"f32_bits({a[1]})")
        if x < 0.6:
            return self.cut(*self.r.choice([(0, 255), (-32768, 32767), (-9, 9)]), depth)
        name = self.r.choice(["trunc", "round_even"])
        return (f"{name}({a[0]})", f"{name}({a[1]})")

    def compare_floats(self):
        t, op = self.r.choice(["F32", "F64"]), self.r.choice(["<", "<=", ">", ">=", "==", "!="])
        a, b = self.real(t, 1), self.literal(t) if self.r.random() < 0.5 else self.real(t, 1)
        if self.r.random() < 0.1:
            return (f"is_nan({a[0]})", f"is_nan({a[1]})")
        return (f"{a[0]} {op} {b[0]}", f"({a[1]} {op} {b[1]})")

    def test(self, depth):
        return self.compare_floats() if self.r.random() < 0.1 else super().test(depth)

    def real_statement(self, depth):
        r = self.r
        if self.reals and r.random() < 0.7:
            n, t = r.choice(self.reals)
            a = self.real(t, 2)
            a = (f"{n} + {a[0]}", f"real_{t}('+', {n}, {a[1]})") if r.random() < 0.6 else a
            self.line(depth, f"{n} = {a[0]};", f"{n} = {a[1]}")
        else:
            n, t = self.new("y"), r.choice(["F32", "F64"])
            a, kind = self.real(t, 2), r.choice(["var", "var", "let"])
            self.line(depth, f"{kind} {n} = {a[0]};", f"{n} = {a[1]}")
            if kind == "var":
                self.reals.append((n, t))

    # ----------

    def index(self, depth):
        if depth > 0 and self.r.random() < 0.06:
            x = self.r.random()
            a = super().index(depth - 1)
            if x < 0.4:
                b = self.number(self.r.randint(0, 3))
                return (f"max({a[0]}, {b[0]})", f"max({a[1]}, {b[1]})")
            if x < 0.6:
                return (f"abs({a[0]})", f"abs({a[1]})")
            return self.cut(0, self.r.choice([0, 7, 63]), 1) if x < 0.8 else (f"trunc(f64({a[0]}) * 0.5)", f"trunc(real_F64('*', f64({a[1]}), 0.5))")
        x = self.r.random()
        if depth <= 0 or x > 0.2:
            return super().index(depth)
        a = super().index(depth - 1)
        if x < 0.1:
            return self.bits("&", a, self.constant()) if x < 0.05 else self.bits("&", self.constant(), a)
        if x < 0.15:
            return self.bits(self.r.choice("|^"), a, self.number(self.r.randint(0, 3)))
        return self.bits(">>", a, self.count())

    def value(self, depth):
        if depth > 0 and self.r.random() < 0.12:
            return self.from_float(depth - 1)
        x = self.r.random()
        if depth <= 0 or x > 0.25:
            return super().value(depth)
        a = super().value(depth - 1)
        if x < 0.12:
            return self.bits(self.r.choice("&|^"), a, self.constant() if self.r.random() < 0.6 else self.value(depth - 1))
        if x < 0.16:
            return self.bits(">>", a, self.count())
        if x < 0.19:
            return self.bits("<<", self.bits("&", a, self.number(255)) if self.tame else a, self.count())
        if x < 0.21:
            return (f"(~{a[0]})" if a[0][0] == "(" else f"(~({a[0]}))", f"flip({a[1]})")
        b = self.value(depth - 1) if x < 0.23 else self.number(1099511628211)
        name = self.r.choice(["wrap_add", "wrap_mul"])
        return (f"{name}({a[0]}, {b[0]})", f"{name}({a[1]}, {b[1]})")

    def stored(self, buffer):
        if self.r.random() < 0.15:
            return self.bits("&", self.value(2), self.number(self.r.choice([255, 127, 15]) if buffer in "bc" else 32767))
        if self.r.random() < 0.15:
            return self.cut(*((0, 255) if buffer in "bc" else (-32768, 32767)))
        return super().stored(buffer)

    def block(self, depth, count, loops):
        reals = len(self.reals)
        # What comes after an `if` whose two branches end in a jump is an error: "unreachable statement".
        ended = [line.strip() for line in self.ok[-2:]] in (["continue;", "} else {"], ["break;", "} else {"])
        for _ in range(self.r.choice([0, 0, 1])):
            self.real_statement(depth)
        for _ in range(self.r.choice([0, 0, 1])):
            x = self.r.random()
            if loops and x < 0.5:
                c, word = self.test(1), self.r.choice(["break", "continue"])
                self.line(depth, f"if {c[0]} {{ {word}; }}", f"if {c[1]}: {word}")
            elif x < 0.8:
                call = self.call(None)
                if call:
                    self.line(depth, f"{call[0]};", call[1])
            else:
                call = self.call(self.r.choice(["Int", "Bool"])) or self.lower(self.value(1), self.value(1))
                self.line(depth, f"drop {call[0]};", call[1])
        super().block(depth, count, loops)
        del self.reals[reals:]
        if loops and self.r.random() < 0.05:
            jump = self.r.choice(["continue", "break"])
            if not ended:
                self.line(depth, f"{jump};", "pass")
                self.py[-1] = "    " * depth + jump

    def ok_source(self):
        return "".join(f"const {n} = {v};\n" for n, v in self.consts.items()) + super().ok_source().replace(") -> None {", ") {", 1)


if __name__ == "__main__":
    fuzz.Program = NewProgram
    fuzz.RULES.update(RULES, **FLOATS)
    fuzz.main()
