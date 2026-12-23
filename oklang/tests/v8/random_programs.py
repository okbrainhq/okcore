"""Random OkLang programs with what v0.8 adds, and what they must do.

NewProgram adds to the programs of ../v7/programs.py, with records, host functions, 'while' and modules:

  - constants, among them computed ones; Text values; a 'var' with a Bool or a Text,
  - & | ^ << >> ~, wrap_add, wrap_mul and hexadecimal literals,
  - 'break' and 'continue',
  - functions and host functions without a result, calls as statements, and 'drop'.

The older generators do not change: what they write must stay valid for the older compilers.
"""
import re

import fuzz
import model
import programs

RULES = model.rules(fuzz.Trap, fuzz.OVERFLOW)
TEXTS = ["", "a", "go", "ready", 'q"\\', "x\ty\n", "??="]
Old = programs.HostProgram


def quoted(s, c=False):
    s = s.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n").replace("\t", "\\t")
    return '"' + (s.replace("?", "\\?") if c else s) + '"'


class NewProgram(Old):
    def __init__(self, seed):
        self.consts = {}  # name -> (type, value, text of the value)
        super().__init__(seed)

    # ---------- a random tree ----------

    def constants(self):
        for i in range(self.rnd.randint(0, 5)):
            if self.rnd.random() < 0.3:
                s = self.rnd.choice(TEXTS)
                self.consts[f"T{i}"] = ("Text", s, quoted(s))
                continue
            names, small = self.scope, self.small
            self.scope = self.small = []
            buffer, self.buffer = self.buffer, None
            while True:  # one that stops a function would be a compile error
                e = self.constant(3)
                try:
                    value = self.eval(e, {})
                    break
                except fuzz.Trap:
                    pass
            self.scope, self.small, self.buffer = names, small, buffer
            self.consts[f"K{i}"] = ("Int", value, self.text(e))

    def constant(self, depth):
        r = self.rnd.random()
        if depth == 0 or r < 0.2:
            known = [n for n, (t, _, _) in self.consts.items() if t == "Int"]
            return ("const", self.rnd.choice(known)) if known and r < 0.1 else self.integer()
        a, b = self.constant(depth - 1), self.constant(depth - 1)
        if r < 0.5:
            return ("bits", self.rnd.choice(model.BITS), a, self.count() if self.rnd.random() < 0.5 else b)
        if r < 0.6:
            return ("flip", a)
        if r < 0.65:
            return ("neg", a)
        if r < 0.75:
            return (self.rnd.choice(["wrap_add", "wrap_mul"]), a, b)
        return ("arith", self.rnd.choice("+-*/%"), a, b)

    def integer(self):
        r = self.rnd.random()
        if r < 0.3:
            return ("hex", self.rnd.choice([0, 1, 0xF, 0x3F, 0xFF, 0x100, 0xFFFF, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0x9E3779B1, 2**62, fuzz.MAX]))
        return ("int", self.rnd.choice(fuzz.INTS) if r < 0.45 else self.rnd.randint(-9, 20))

    def count(self):
        """Mostly a valid shift count."""
        return ("int", self.rnd.choice([0, 1, 1, 2, 3, 4, 7, 8, 16, 24, 31, 32, 33, 62, 63] if self.rnd.random() < 0.95 else [-1, 64, 65, fuzz.MAX, fuzz.MIN]))

    def function(self, name):
        if not self.fns and not self.hosts:
            self.buffer, self.scope, self.small = None, [], []
            self.constants()
            for i in range(self.rnd.randint(1, 4)):
                params = [(f"p{k}", self.rnd.choice(self.types + ["Bytes", "Text"])) for k in range(self.rnd.randint(0, 3))]
                if sum(t == "Bytes" for _, t in params) > 1:
                    params = [p for p in params if p[1] != "Bytes"]
                ret = None if self.rnd.random() < 0.3 else self.rnd.choice(self.types)
                self.hosts.append(fuzz.Fn(f"h{i + 1}", [("ctx", "Host")] + params, ret, None))
            self.all = {f.name: f for f in self.hosts}
            self.types = self.types + ["Text"]
        self.none = self.rnd.random() < 0.3  # the function has no result
        f = super().function(name)
        if self.none:
            f = f._replace(ret=None)
            self.all[name] = f
            if self.short and self.short[-1].name == name:
                self.short.pop()
        self.none = False
        return f

    def callable(self, wanted):
        """The functions that can be called here, and are wanted."""
        return [f for f in self.fns if wanted(f) and (self.buffer or all(t != "Bytes" for _, t in f.params))]

    def block(self, depth, must_return):
        """Like the one of fuzz.py, but nothing is after a 'break', and a function without a result can just end."""
        scope, small = len(self.scope), len(self.small)
        out = [self.statement(depth) for _ in range(self.rnd.randint(0 if must_return else 1, 4))]
        r = self.rnd.random()
        if must_return and not self.none:
            if depth > 1 and r < 0.3:
                out.append(("if", self.expr("Bool", 2), self.block(depth - 1, True), self.block(depth - 1, True)))
            else:
                out.append(("return", self.result(3)))
        elif r < 0.1:
            out.append(("return", None if self.none else self.result(2)))
        elif self.loops and r < 0.25:
            out.append((self.rnd.choice(["break", "continue"]),))
        del self.scope[scope:], self.small[small:]
        return out

    def statement(self, depth):
        r = self.rnd.random()
        if self.loops and r < 0.12:
            return ("if", self.expr("Bool", 1), [(self.rnd.choice(["break", "break", "continue"]),)], None)
        if r < 0.22:
            some = self.callable(lambda f: f.ret is None)
            if some:
                return ("do", self.call(self.rnd.choice(some), 1))
        if r < 0.28:
            some = self.callable(lambda f: f.ret is not None)
            return ("drop", self.call(self.rnd.choice(some), 1) if some and self.rnd.random() < 0.8 else ("min", self.expr("Int", 1), self.expr("Int", 1)))
        if r < 0.36:  # these are not of the kind "var", which means an Int in fuzz.py
            others = [(n, t) for n, t, kind in self.scope if kind == "other var"]
            if others and self.rnd.random() < 0.6:
                n, t = self.rnd.choice(others)
                return ("assign", n, self.expr(t, 2))
            t = self.rnd.choice(["Bool", "Text"])
            return self.define(("var", self.name(), self.expr(t, 2)), t, "other var")
        return super().statement(depth)

    def while_loop(self, depth):
        """The count of the loop comes first: a 'continue' must not jump over it."""
        s = super().while_loop(depth)
        if s[0] == "if":
            (_, counter, _), (_, _, body) = s[2]
            if body[-1][0] == "assign" and body[-1][1] == counter:
                body.insert(0, body.pop())
        return s

    def index(self):
        if self.rnd.random() < 0.15:  # always in 0..63 or less
            return ("bits", "&", self.expr("Int", 1), ("hex", self.rnd.choice([0, 1, 7, 31, 63])))
        return super().index()

    def leaf(self, t):
        if t == "Text" or t == "Int" and self.rnd.random() < 0.15:
            nodes = [("const", n) for n, (ct, _, _) in self.consts.items() if ct == t]
            if t == "Int":
                return self.rnd.choice(nodes) if nodes else self.integer()
            nodes += [("name", n) for n, nt, _ in self.scope if nt == t] * 2
            return self.rnd.choice(nodes) if nodes and self.rnd.random() < 0.8 else ("text", self.rnd.choice(TEXTS))
        return super().leaf(t)

    def expr(self, t, depth):
        r = self.rnd.random()
        if depth > 0 and t == "Text":
            some = self.callable(lambda f: f.ret == t)
            if some and r < 0.3:
                return self.call(self.rnd.choice(some), depth - 1)
            return ("cond", self.expr("Bool", depth - 1), self.leaf(t), self.expr(t, depth - 1)) if r < 0.5 else self.leaf(t)
        if depth > 0 and t == "Bool" and r < 0.1:
            return ("compare", self.rnd.choice(["==", "!="]), self.expr("Text", depth - 1), self.expr("Text", depth - 1))
        if depth > 0 and t == "Int" and r < 0.3:
            return self.new_int(depth - 1)
        return super().expr(t, depth)

    def new_int(self, d):
        r = self.rnd.random()
        if r < 0.1:
            return ("flip", self.expr("Int", d))
        if r < 0.25:
            return (self.rnd.choice(["wrap_add", "wrap_mul"]), self.expr("Int", d), self.expr("Int", d))
        op = self.rnd.choice(model.BITS)
        if op in ("<<", ">>"):
            a = self.expr("Int", d)
            if op == "<<" and self.rnd.random() < 0.7:  # small enough for most counts
                a = ("bits", "&", a, ("hex", self.rnd.choice([1, 0xFF, 0xFFFFFFFF])))
            return ("bits", op, a, self.count() if self.rnd.random() < 0.8 else self.expr("Int", d))
        b = self.expr("Int", d)
        if self.rnd.random() < 0.5:
            b = self.integer()
        a = self.expr("Int", d)
        return ("bits", op, a, b) if self.rnd.random() < 0.5 else ("bits", op, b, a)

    # ---------- its text ----------

    def text(self, e):
        k = e[0]
        if k == "const":
            return e[1]
        if k == "hex":
            return f"0x{e[1]:X}" if e[1] % 3 else f"0x{e[1]:04x}"
        if k == "text":
            return quoted(e[1])
        if k == "flip":
            return f"(~({self.text(e[1])}))"
        if k in ("wrap_add", "wrap_mul"):
            return f"{k}({self.text(e[1])}, {self.text(e[2])})"
        if k == "bits":  # a series of one operator needs no parentheses
            a = self.text(e[2])
            if e[2][0] == "bits" and e[2][1] == e[1]:
                a = a[1:-1]
            return f"({a} {e[1]} {self.text(e[3])})"
        return super().text(e)

    def lines(self, block, indent):
        pad = "    " * indent
        for s in block:
            if s[0] in ("break", "continue") or s == ("return", None):
                yield f"{pad}{s[0]};"
            elif s[0] == "do":
                yield f"{pad}{self.text(s[1])};"
            elif s[0] == "drop":
                yield f"{pad}drop {self.text(s[1])};"
            else:
                yield from super().lines([s], indent)

    def write(self):
        text = super().write()
        text = re.sub(r"^((?:host )?fn \w+\(.*\)) -> None", r"\1", text, flags=re.M)
        return "".join(f"const {name} = {value};\n" for name, (_, _, value) in self.consts.items()) + text

    # ---------- its meaning ----------

    def eval(self, e, env):
        k = e[0]
        if k in ("hex", "text"):
            return e[1]
        if k == "const":
            return self.consts[e[1]][1]
        if k == "bits":
            return RULES[k](e[1], self.eval(e[2], env), self.eval(e[3], env))
        if k in RULES:
            return RULES[k](*(self.eval(a, env) for a in e[1:]))
        return super().eval(e, env)

    steps = 0  # of eval, for the constants

    def execute(self, block, env):
        """Gives the statement that left the block early, 'break' or 'continue', if one did."""
        for s in block:
            k = s[0]
            if k in ("break", "continue"):
                return k
            if s == ("return", None):
                raise fuzz.Return(None)
            if k in ("do", "drop"):
                self.eval(s[1], env)
            elif k == "if":
                taken = s[2] if self.eval(s[1], env) else s[3]
                left = self.execute(taken, env) if taken is not None else None
                if left:
                    return left
            elif k == "while":
                while self.eval(s[1], env):
                    if self.execute(s[2], env) == "break":
                        break
            elif k == "for":
                a, b = self.eval(s[2], env), self.eval(s[3], env)
                step = self.eval(s[4], env) if s[4] else 1
                if step <= 0:
                    raise fuzz.Trap(fuzz.STEP)
                for i in range(a, b, step):
                    env[s[1]] = i
                    if self.execute(s[5], env) == "break":
                        break
            else:
                super().execute([s], env)

    def run(self, fn, args):
        if fn.ret is not None:
            return super().run(fn, args)
        try:
            self.execute(fn.body, {n: a for (n, _), a in zip(fn.params, args)})
        except fuzz.Return:
            pass

    def run_host(self, fn, args):
        """A Text counts as its bytes, one after the other."""
        params, plain = [fn.params[0]], [args[0]]
        for (n, t), v in zip(fn.params[1:], args[1:]):
            values = [("Int", c) for c in v.encode()] if t == "Text" else [(t, v)]
            params += [(n, vt) for vt, _ in values]
            plain += [value for _, value in values]
        result = super().run_host(fn._replace(params=params, ret=fn.ret or "Int"), plain)
        return result if fn.ret else None

    def value(self, t):
        return self.rnd.choice(TEXTS) if t == "Text" else super().value(t)

    # ---------- the calls in C ----------

    @staticmethod
    def c_type(t):
        return {"Text": "text", None: "int64_t"}.get(t) or Old.c_type(t)

    def c_value(self, t, v):
        if t is None:
            return "before"  # a variable that nobody gets
        return quoted(v, True) if t == "Text" else super().c_value(t, v)

    def adapters(self):
        """The C of a host function takes the bytes of a Text one by one, and has no ok_out without a result."""
        out = super().adapters()
        for f in self.hosts:
            start = out.index(f"int ok_host_{f.name}(")
            end = out.index("\n}\n", start)
            text = out[start:end]
            for n, t in f.params:
                if t == "Text":
                    text = text.replace(f"    mix(c, (uint64_t){n});", f"    for (const char *s = {n}; *s; s++) mix(c, (unsigned char)*s);")
            text = text.replace("ok_rec_Text ", "text ")
            if f.ret is None:
                text = re.sub(r", \w+ \*ok_out\)", ")", text)
                text = re.sub(r"\n    \*ok_out = .*;", "", text)
            out = out[:start] + text + out[end:]
        return out

    def host(self):
        text = re.sub(r'check\(\*out == ("(?:[^"\\]|\\.)*"), ', r"check(strcmp(*out, \1) == 0, ", super().host())
        for f in self.fns:
            if f.ret is None:
                text = re.sub(rf"\bok_fn_{f.name}\((.*?)(?:, )?out\);", rf"ok_fn_{f.name}(\1);", text)
        return "typedef const char *text;\n" + text
