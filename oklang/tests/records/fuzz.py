"""Random OkLang programs with records, and what they must do.

Program(seed).source is a valid program and Program(seed).calls has calls of its
functions with the status, the result and the buffer that the rules in GUIDE.md
give. They are computed here, on the tree, without the compiler. host() is a C
program that makes the calls and prints every difference. run.py uses both.
"""
import collections
import random

MIN, MAX = -2**63, 2**63 - 1
OVERFLOW, DIV_ZERO, INDEX, NARROW, STEP, CLAMP = 1, 2, 3, 4, 6, 7
BUDGET = 20000  # statements and expressions in one call; longer calls are left out
INTS = [0, 1, 2, 3, 5, 7, 10, 60, 100, 255, 256, -1, -2, -3, -7, -100, 2**31 - 1, 2**31, -2**31, -2**31 - 1, 2**32, 3037000500,
        MAX, MAX - 1, MIN, MIN + 1]
# Half of the functions with an Int result give only numbers from lo to hi, for compilers that use it.
LIMITS = [(0, 9), (0, 9), (0, 3), (1, 3), (1, 1), (0, 0), (-1, 1), (0, 255), (-300, 300), (-2**31, 2**31 - 1), (2**31 - 2, 2**31 + 1),
          (-2**31 - 2, -2**31 + 1), (MAX - 3, MAX), (MIN, MIN + 3)]
FIELDS = ["a", "b", "x", "len", "int", "step", "record", "min", "Edit", "f_a"]
NAMES = ["a", "b", "x", "len", "int", "step", "record", "min", "f_a", "for", "var", "out"]
RECORDS = ["Edit", "Box", "Step"]

Call = collections.namedtuple("Call", "fn args buffer status result after alias")
Fn = collections.namedtuple("Fn", "name params ret body")


class Trap(Exception):
    pass


class Return(Exception):
    pass


class TooLong(Exception):
    pass


def checked(v):
    if not MIN <= v <= MAX:
        raise Trap(OVERFLOW)
    return v


def arith(op, a, b):
    if op == "+":
        return checked(a + b)
    if op == "-":
        return checked(a - b)
    if op == "*":
        return checked(a * b)
    if b == 0:
        raise Trap(DIV_ZERO)
    q = abs(a) // abs(b) * (1 if (a < 0) == (b < 0) else -1)
    return checked(q) if op == "/" else a - q * b


COMPARE = {"==": lambda a, b: a == b, "!=": lambda a, b: a != b, "<": lambda a, b: a < b, "<=": lambda a, b: a <= b,
           ">": lambda a, b: a > b, ">=": lambda a, b: a >= b}


class Program:
    def __init__(self, seed, records=True):
        self.rnd = random.Random(seed)
        self.records = {}  # name -> [(field, type)]
        if records:
            for name in RECORDS[:self.rnd.randint(1, 3)]:
                fields = self.rnd.sample(FIELDS, self.rnd.randint(1, 6))
                self.records[name] = [(f, self.rnd.choice(["Int", "Int", "Bool"])) for f in fields]
        self.types = ["Int", "Int", "Bool"] + list(self.records) * 2
        self.fns = []
        self.short = []  # the functions with results that fit loops and indexes
        for i in range(self.rnd.randint(1, 5)):
            self.fns.append(self.function(f"f{i + 1}"))
        self.source = self.write()
        self.calls = []
        for fn in self.fns:
            for _ in range(8):
                self.add_call(fn)

    # ---------- a random tree ----------

    def function(self, name):
        self.used = set()
        self.scope = []   # (name, type, kind)
        self.small = []   # trees of small Ints: loop indexes and fields made for loops
        self.loops = 0
        params = [(self.name(), self.rnd.choice(self.types)) for _ in range(self.rnd.randint(0, 4))]
        self.buffer = self.name() if self.rnd.random() < 0.6 else None
        if self.buffer:
            params.insert(self.rnd.randint(0, len(params)), (self.buffer, "Bytes"))
        self.scope = [(n, t, "param") for n, t in params if t != "Bytes"]
        self.ret = self.rnd.choice(self.types)
        self.limit = self.rnd.choice(LIMITS) if self.ret == "Int" and self.rnd.random() < 0.5 else None
        fn = Fn(name, params, self.ret, self.block(3, True))
        if self.limit and -2 < self.limit[0] and self.limit[1] < 10:
            self.short.append(fn)
        return fn

    def result(self, depth):
        e = self.expr(self.ret, depth)
        if not self.limit:
            return e
        lo, hi = self.limit
        r = self.rnd.random()
        if r < 0.2:
            return ("int", self.rnd.choice([lo, hi, self.rnd.randint(lo, hi)]))
        if r < 0.4 and lo <= 0 <= hi:
            e = ("arith", "%", e, ("int", hi + 1))
            return e if lo == -hi else ("cond", ("compare", "<", e, ("int", 0)), ("int", 0), ("min", e, ("int", hi)))
        return ("clamp", e, ("int", lo), ("int", hi))

    def short_call(self):
        fns = [f for f in self.short if self.buffer or all(t != "Bytes" for _, t in f.params)]
        return self.call(self.rnd.choice(fns), 1) if fns else None

    def call(self, f, depth):
        return ("call", f.name, [("name", self.buffer) if t == "Bytes" else self.expr(t, depth) for _, t in f.params])

    def name(self):
        free = [n for n in NAMES if n not in self.used]
        n = self.rnd.choice(free) if free and self.rnd.random() < 0.6 else f"v{len(self.used)}"
        self.used.add(n)
        return n

    def block(self, depth, must_return):
        scope, small = len(self.scope), len(self.small)
        out = [self.statement(depth) for _ in range(self.rnd.randint(0 if must_return else 1, 4))]
        if must_return:
            if depth > 1 and self.rnd.random() < 0.3:
                out.append(("if", self.expr("Bool", 2), self.block(depth - 1, True), self.block(depth - 1, True)))
            else:
                out.append(("return", self.result(3)))
        elif self.rnd.random() < 0.1:
            out.append(("return", self.result(2)))
        del self.scope[scope:], self.small[small:]
        return out

    def statement(self, depth):
        r = self.rnd.random()
        variables = [n for n, t, kind in self.scope if kind == "var"]
        if depth > 0 and r < 0.12:
            return ("if", self.expr("Bool", 2), self.block(depth - 1, False), None)
        if depth > 0 and r < 0.35 and self.loops < 2:
            return self.loop(depth)
        if self.buffer and r < 0.5:
            value = self.expr("Int", 2)
            if self.rnd.random() < 0.8:
                value = ("clamp", value, ("int", 0), ("int", 255))
            return ("store", self.buffer, self.index(), value)
        if variables and r < 0.65:
            return ("assign", self.rnd.choice(variables), self.expr("Int", 2))
        if r < 0.72:
            s = ("var", self.name(), self.expr("Int", 2))
            return self.define(s, "Int", "var")
        if r < 0.76:
            call = self.short_call()
            if call:
                s = self.define(("let", self.name(), call, None), "Int", "let")
                self.small.append(("name", s[1]))
                return s
        if self.records and r < 0.85:
            return self.bounds()
        t = self.rnd.choice(self.types)
        return self.define(("let", self.name(), self.expr(t, 3), t if self.rnd.random() < 0.3 else None), t, "let")

    def define(self, s, t, kind):
        self.scope.append((s[1], t, kind))
        return s

    def bounds(self):
        """A record whose Int fields are small enough for loops and indexes."""
        t = self.rnd.choice(list(self.records))
        name = self.name()
        values = []
        for _, ft in self.records[t]:
            if ft == "Int":
                lo = self.rnd.choice([0, 0, 0, 1, -2])
                values.append(("clamp", self.expr("Int", 1), ("int", lo), ("int", lo + self.rnd.randint(0, 9))))
            else:
                values.append(self.expr("Bool", 1))
        s = self.define(("let", name, ("record", t, values), None), t, "let")
        self.small += [("field", name, i, f) for i, (f, ft) in enumerate(self.records[t]) if ft == "Int"]
        return s

    def loop(self, depth):
        def bound():
            if self.rnd.random() < 0.15:
                call = self.short_call()
                if call:
                    return call
            if self.small and self.rnd.random() < 0.7:
                return self.rnd.choice(self.small)
            return ("int", self.rnd.randint(-2, 12))
        a, b = bound(), bound()
        step = None
        if self.rnd.random() < 0.3:
            step = bound() if self.rnd.random() < 0.4 else ("int", self.rnd.choice([1, 2, 3, MAX]))
        name = self.name()
        scope, small = len(self.scope), len(self.small)
        self.scope.append((name, "Int", "index"))
        self.small.append(("name", name))
        self.loops += 1
        body = self.block(depth - 1, False)
        self.loops -= 1
        del self.scope[scope:], self.small[small:]
        return ("for", name, a, b, step, body)

    def index(self):
        """Mostly inside the buffer."""
        r = self.rnd.random()
        call = self.short_call() if self.rnd.random() < 0.2 else None
        if not call and (r < 0.1 or not self.small):
            return self.expr("Int", 1) if r < 0.05 else ("int", self.rnd.randint(0, 20))
        e = call or self.rnd.choice(self.small)
        for _ in range(self.rnd.randint(0, 3)):
            other = self.rnd.choice(self.small + [("int", self.rnd.randint(0, 4))])
            e = ("arith", self.rnd.choice("++*-"), e, other)
        return e

    def leaf(self, t):
        nodes = [("name", n) for n, nt, _ in self.scope if nt == t]
        if t in ("Int", "Bool"):
            for n, nt, _ in self.scope:
                if nt in self.records:
                    nodes += [("field", n, i, f) for i, (f, ft) in enumerate(self.records[nt]) if ft == t] * 2
        if nodes and self.rnd.random() < 0.75:
            return self.rnd.choice(nodes)
        if t == "Int":
            return ("int", self.rnd.choice(INTS) if self.rnd.random() < 0.25 else self.rnd.randint(-9, 20))
        if t == "Bool":
            return ("bool", self.rnd.random() < 0.5)
        return ("record", t, [self.leaf(ft) for _, ft in self.records[t]])

    def expr(self, t, depth):
        rnd = self.rnd
        if depth <= 0 or rnd.random() < 0.15:
            return self.leaf(t)
        d = depth - 1
        r = rnd.random()
        if r < 0.12:
            return ("cond", self.expr("Bool", d), self.expr(t, d), self.expr(t, d))
        callable_ = [f for f in self.fns if f.ret == t and (self.buffer or all(p != "Bytes" for _, p in f.params))]
        if callable_ and r < 0.35:
            return self.call(rnd.choice(callable_), d)
        if t == "Int":
            if r < 0.42:
                return ("neg", self.expr("Int", d))
            if self.buffer and r < 0.55:
                return ("get", self.buffer, self.index()) if rnd.random() < 0.8 else ("len", self.buffer)
            if r < 0.65:
                return ("min", self.expr("Int", d), self.expr("Int", d))
            if r < 0.72:
                lo, hi = sorted(rnd.randint(-9, 300) for _ in range(2))
                if rnd.random() < 0.2:
                    return ("clamp", self.expr("Int", d), self.leaf("Int"), self.leaf("Int"))
                return ("clamp", self.expr("Int", d), ("int", lo), ("int", hi))
            return ("arith", rnd.choice("+++---**/%"), self.expr("Int", d), self.expr("Int", d))
        if t == "Bool":
            if r < 0.45:
                return ("not", self.expr("Bool", d))
            if r < 0.6:
                return (rnd.choice(["and", "or"]), self.expr("Bool", d), self.expr("Bool", d))
            if r < 0.65:
                return ("add_fits", self.expr("Int", d), self.expr("Int", d))
            if r < 0.7:
                return ("compare", rnd.choice(["==", "!="]), self.expr("Bool", d), self.expr("Bool", d))
            return ("compare", rnd.choice(list(COMPARE)), self.expr("Int", d), self.expr("Int", d))
        return ("record", t, [self.expr(ft, d) for _, ft in self.records[t]])

    # ---------- its text ----------

    def text(self, e):
        k = e[0]
        if k == "int":
            return str(e[1])
        if k == "bool":
            return "true" if e[1] else "false"
        if k == "name":
            return e[1]
        if k == "field":
            return f"{e[1]}.{e[3]}"
        if k == "record":
            return f"{e[1]} {{ " + ", ".join(f"{f}: {self.text(v)}" for (f, _), v in zip(self.records[e[1]], e[2])) + " }"
        if k == "call":
            return f"{e[1]}(" + ", ".join(self.text(a) for a in e[2]) + ")"
        if k in ("min", "clamp", "add_fits"):
            return f"{k}(" + ", ".join(self.text(a) for a in e[1:]) + ")"
        if k == "len":
            return f"len({e[1]})"
        if k == "get":
            return f"{e[1]}[{self.text(e[2])}]"
        if k == "cond":
            return f"(if {self.text(e[1])} then {self.text(e[2])} else {self.text(e[3])})"
        if k == "neg":
            return f"(-({self.text(e[1])}))"
        if k == "not":
            return f"(not {self.text(e[1])})"
        if k in ("and", "or"):
            return f"({self.text(e[1])} {k} {self.text(e[2])})"
        return f"({self.text(e[2])} {e[1]} {self.text(e[3])})"  # arith, compare

    def lines(self, block, indent):
        pad = "    " * indent
        for s in block:
            k = s[0]
            if k == "if":
                yield f"{pad}if {self.text(s[1])} {{"
                yield from self.lines(s[2], indent + 1)
                if s[3] is not None:
                    yield pad + "} else {"
                    yield from self.lines(s[3], indent + 1)
                yield pad + "}"
            elif k == "for":
                step = f" step {self.text(s[4])}" if s[4] else ""
                yield f"{pad}for {s[1]} in {self.text(s[2])}..{self.text(s[3])}{step} {{"
                yield from self.lines(s[5], indent + 1)
                yield pad + "}"
            elif k == "let":
                yield f"{pad}let {s[1]}{': ' + s[3] if s[3] else ''} = {self.text(s[2])};"
            elif k == "var":
                yield f"{pad}var {s[1]} = {self.text(s[2])};"
            elif k == "assign":
                yield f"{pad}{s[1]} = {self.text(s[2])};"
            elif k == "store":
                yield f"{pad}{s[1]}[{self.text(s[2])}] = {self.text(s[3])};"
            else:
                yield f"{pad}return {self.text(s[1])};"

    def write(self):
        out = [f"record {name} {{ " + ", ".join(f"{f}: {t}" for f, t in fields) + " }" for name, fields in self.records.items()]
        for fn in self.fns:
            out.append(f"\nfn {fn.name}(" + ", ".join(f"{n}: {t}" for n, t in fn.params) + f") -> {fn.ret} {{")
            out += self.lines(fn.body, 1)
            out.append("}")
        return "\n".join(out) + "\n"

    # ---------- its meaning ----------

    def eval(self, e, env):
        self.steps += 1
        if self.steps > BUDGET:
            raise TooLong
        k = e[0]
        if k in ("int", "bool"):
            return e[1]
        if k == "name":
            return env[e[1]]
        if k == "field":
            return env[e[1]][e[2]]
        if k == "record":
            return tuple(self.eval(v, env) for v in e[2])
        if k == "call":
            fn = next(f for f in self.fns if f.name == e[1])
            return self.run(fn, [self.eval(a, env) for a in e[2]])
        if k == "len":
            return len(env[e[1]])
        if k == "cond":
            return self.eval(e[2] if self.eval(e[1], env) else e[3], env)
        if k == "and":
            return self.eval(e[1], env) and self.eval(e[2], env)
        if k == "or":
            return self.eval(e[1], env) or self.eval(e[2], env)
        if k == "get":
            i = self.eval(e[2], env)
            if not 0 <= i < len(env[e[1]]):
                raise Trap(INDEX)
            return env[e[1]][i]
        v = [self.eval(a, env) for a in e[1:] if isinstance(a, tuple)]
        if k == "neg":
            return checked(-v[0])
        if k == "not":
            return not v[0]
        if k == "min":
            return min(v)
        if k == "add_fits":
            return MIN <= v[0] + v[1] <= MAX
        if k == "clamp":
            if v[1] > v[2]:
                raise Trap(CLAMP)
            return max(v[1], min(v[0], v[2]))
        return COMPARE[e[1]](*v) if k == "compare" else arith(e[1], *v)

    def execute(self, block, env):
        for s in block:
            k = s[0]
            if k == "if":
                taken = s[2] if self.eval(s[1], env) else s[3]
                if taken is not None:
                    self.execute(taken, env)
            elif k == "for":
                a, b = self.eval(s[2], env), self.eval(s[3], env)
                step = self.eval(s[4], env) if s[4] else 1
                if step <= 0:
                    raise Trap(STEP)
                for i in range(a, b, step):
                    env[s[1]] = i
                    self.execute(s[5], env)
            elif k == "store":
                i, v = self.eval(s[2], env), self.eval(s[3], env)
                if not 0 <= i < len(env[s[1]]):
                    raise Trap(INDEX)
                if not 0 <= v <= 255:
                    raise Trap(NARROW)
                env[s[1]][i] = v
            elif k == "return":
                raise Return(self.eval(s[1], env))
            else:  # let, var, assign: names are unique in a function
                env[s[1]] = self.eval(s[2], env)

    def run(self, fn, args):
        try:
            self.execute(fn.body, {n: a for (n, _), a in zip(fn.params, args)})
        except Return as r:
            return r.args[0]
        raise AssertionError("no return")

    def value(self, t):
        if t == "Int":
            return self.rnd.choice(INTS) if self.rnd.random() < 0.2 else self.rnd.randint(-5, 12)
        if t == "Bool":
            return self.rnd.random() < 0.5
        return tuple(self.value(ft) for _, ft in self.records[t])

    def add_call(self, fn):
        before = [self.rnd.randint(0, 255) for _ in range(self.rnd.choice([0, 1, 10, 30, 100, 400]))]
        buffer = list(before)
        args = [buffer if t == "Bytes" else self.value(t) for _, t in fn.params]
        self.steps = 0
        status, result = 0, None
        try:
            result = self.run(fn, args)
        except Trap as t:
            status = t.args[0]
        except TooLong:
            return
        same = [i for i, (_, t) in enumerate(fn.params) if t == fn.ret and t in self.records]
        alias = self.rnd.choice(same) if same and self.rnd.random() < 0.5 else None
        self.calls.append(Call(fn, args, before, status, result, buffer, alias))

    # ---------- the calls in C ----------

    def c_value(self, t, v):
        if t == "Int":
            return "INT64_MIN" if v == MIN else f"INT64_C({v})"
        if t == "Bool":
            return "true" if v else "false"
        return "{ " + ", ".join(f".f_{f} = {self.c_value(ft, x)}" for (f, ft), x in zip(self.records[t], v)) + " }"

    @staticmethod
    def c_type(t):
        return {"Int": "int64_t", "Bool": "bool"}.get(t, f"ok_rec_{t}")

    def host(self):
        out = ['#include "random.h"', "#include <stdio.h>", "#include <string.h>", "static int bad;",
               "static void check(int ok, int call, const char *what) {",
               '    if (!ok) { printf("call %d: wrong %s\\n", call, what); bad = 1; }', "}"]
        for n, call in enumerate(self.calls):
            fn = call.fn
            size = len(call.buffer)
            out.append(f"\nstatic void call{n}(void) {{ /* {fn.name} */")
            for name, data in ("buffer", call.buffer), ("after", call.after):
                out.append(f"    {'static const ' if name == 'after' else ''}uint8_t {name}[] = {{ "
                           + ", ".join(map(str, data or [0])) + " };")
            passed = []
            for i, ((_, t), v) in enumerate(zip(fn.params, call.args)):
                if t == "Bytes":
                    passed += [f"{'buffer' if size else 'NULL'}", str(size)]
                    continue
                out.append(f"    {self.c_type(t)} a{i} = {self.c_value(t, v)};")
                passed.append(f"&a{i}" if t in self.records else f"a{i}")
            t = self.c_type(fn.ret)
            if call.alias is None:
                out.append(f"    {t} separate, *out = &separate, before;\n    memset(out, 0x5a, sizeof *out);")
            else:
                out.append(f"    {t} *out = &a{call.alias}, before;")
            out.append("    memcpy(&before, out, sizeof before);")
            out.append(f"    const int status = ok_fn_{fn.name}({', '.join(passed + ['out'])});")
            out.append(f"    check(status == {call.status}, {n}, \"status\");")
            if call.status != 0:
                out.append(f'    check(memcmp(&before, out, sizeof before) == 0, {n}, "result after an error");')
            else:
                out.append("    if (status != 0) return;")
                if fn.ret in self.records:
                    for (f, ft), v in zip(self.records[fn.ret], call.result):
                        out.append(f'    check(out->f_{f} == {self.c_value(ft, v)}, {n}, "field {f}");')
                else:
                    out.append(f'    check(*out == {self.c_value(fn.ret, call.result)}, {n}, "result");')
            out.append(f'    check(memcmp(buffer, after, sizeof after) == 0, {n}, "buffer");')
            for i, ((_, t), v) in enumerate(zip(fn.params, call.args)):
                if t in self.records and i != call.alias:
                    for (f, ft), x in zip(self.records[t], v):
                        out.append(f'    check(a{i}.f_{f} == {self.c_value(ft, x)}, {n}, "argument {i}");')
            out.append("}")
        out.append("\nint main(void) {")
        out += [f"    call{n}();" for n in range(len(self.calls))]
        out.append("    return bad;\n}")
        return "\n".join(out) + "\n"
