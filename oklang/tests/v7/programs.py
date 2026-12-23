"""Random OkLang programs with host functions, 'while' loops and modules, and what they must do.

HostProgram adds host functions and loops to the programs of ../records/fuzz.py. Its host
functions mix everything that they get, in the order of the calls, into the state of their
context. So the state after a call shows which host functions ran, in which order, with which
arguments and elements. They also change elements, and now and then they fail. The same is
written twice: in Python here, and in C by adapters().

split() divides any program into modules, and says which single file must give the same C.
"""
import random
import re

import fuzz

WORD = 2**64 - 1
HOST = 8  # the status after a failed host function


def mixed(state, value):
    state = ((state ^ (value & WORD)) * 0x100000001B3 + 0x9E3779B97F4A7C15) & WORD
    return state ^ (state >> 29)


C_START = """struct context { uint64_t state; };
static void mix(struct context *c, uint64_t value) {
    c->state = (c->state ^ value) * UINT64_C(0x100000001b3) + UINT64_C(0x9e3779b97f4a7c15);
    c->state ^= c->state >> 29;
}
static int64_t integer(uint64_t s) { return s >> 60 == 0 ? (int64_t)s : (int64_t)(s >> 20 & 15) - 3; }
"""


def integer(state):
    if state >> 60 == 0:
        return state
    return (state >> 20 & 15) - 3


class HostProgram(fuzz.Program):
    def __init__(self, seed):
        self.ctx = None
        self.all = {}
        self.hosts = []
        self.after = []  # the state of the context after each call, or None
        super().__init__(seed)

    # ---------- a random tree ----------

    def function(self, name):
        if not self.hosts:  # the first function: the records are known by now
            for i in range(self.rnd.randint(1, 4)):
                params = [(f"p{k}", self.rnd.choice(self.types + ["Bytes"])) for k in range(self.rnd.randint(0, 3))]
                if sum(t == "Bytes" for _, t in params) > 1:
                    params = [p for p in params if p[1] != "Bytes"]
                self.hosts.append(fuzz.Fn(f"h{i + 1}", [("ctx", "Host")] + params, self.rnd.choice(self.types), None))
            self.all = {f.name: f for f in self.hosts}
        self.used, self.scope, self.small, self.loops = set(), [], [], 0
        params = [(self.name(), self.rnd.choice(self.types)) for _ in range(self.rnd.randint(0, 3))]
        self.buffer = self.name() if self.rnd.random() < 0.6 else None
        if self.buffer:
            params.insert(self.rnd.randint(0, len(params)), (self.buffer, "Bytes"))
        self.ctx = self.name() if self.rnd.random() < 0.8 else None
        if self.ctx:
            params.insert(self.rnd.randint(0, len(params)), (self.ctx, "Host"))
        self.scope = [(n, t, "param") for n, t in params if t not in ("Bytes", "Host")]
        self.ret = self.rnd.choice(self.types)
        self.limit = self.rnd.choice(fuzz.LIMITS) if self.ret == "Int" and self.rnd.random() < 0.5 else None
        # Only what this function can call.
        fns, short = self.fns, self.short
        if self.ctx:
            self.fns = fns + self.hosts * 2
        else:
            self.fns, self.short = ([f for f in some if all(t != "Host" for _, t in f.params)] for some in (fns, short))
        fn = fuzz.Fn(name, params, self.ret, self.block(3, True))
        self.fns, self.short = fns, short
        if self.limit and -2 < self.limit[0] and self.limit[1] < 10:
            self.short.append(fn)
        self.all[name] = fn
        return fn

    def call(self, f, depth):
        borrowed = {"Bytes": self.buffer, "Host": self.ctx}
        return ("call", f.name, [("name", borrowed[t]) if t in borrowed else self.expr(t, depth) for _, t in f.params])

    def statement(self, depth):
        if self.ctx and depth > 0 and self.loops < 2 and self.rnd.random() < 0.2:
            return self.while_loop(depth)
        return super().statement(depth)

    def while_loop(self, depth):
        """Mostly one that ends: it counts a variable of its own, or asks the host each time."""
        flags = [f for f in self.hosts if f.ret == "Bool" and (self.buffer or all(t != "Bytes" for _, t in f.params))]
        scope, small = len(self.scope), len(self.small)
        r = self.rnd.random()
        counter = None
        if r < 0.7:
            counter = self.name()
            self.scope.append((counter, "Int", "var"))
            more = ("compare", "<", ("name", counter), self.rnd.choice(self.small + [("int", self.rnd.randint(1, 6))] * 2))
            if self.rnd.random() < 0.3:
                more = ("and", more, self.expr("Bool", 1))
        elif flags and r < 0.9:
            more = self.call(self.rnd.choice(flags), 1)
        else:
            more = self.expr("Bool", 2)
        self.loops += 1
        body = self.block(depth - 1, False)
        self.loops -= 1
        del self.scope[scope:], self.small[small:]
        if not counter:
            return ("while", more, body)
        if body[-1][0] != "return":
            body.append(("assign", counter, ("arith", "+", ("name", counter), ("int", self.rnd.randint(1, 2)))))
        return ("if", ("bool", True), [("var", counter, ("int", self.rnd.randint(-1, 1))), ("while", more, body)], None)

    # ---------- its text ----------

    def lines(self, block, indent):
        pad = "    " * indent
        for s in block:
            if s[0] == "while":
                yield f"{pad}while {self.text(s[1])} {{"
                yield from self.lines(s[2], indent + 1)
                yield pad + "}"
            else:
                yield from super().lines([s], indent)

    def write(self):
        text = super().write()
        hosts = "".join(f"\nhost fn {f.name}(" + ", ".join(f"{n}: {t}" for n, t in f.params) + f") -> {f.ret};\n" for f in self.hosts)
        at = text.index("\nfn ")
        return text[:at] + hosts + text[at:]

    # ---------- its meaning ----------

    def eval(self, e, env):
        if e[0] != "call":
            return super().eval(e, env)
        self.steps += 1
        if self.steps > fuzz.BUDGET:
            raise fuzz.TooLong
        fn = self.all[e[1]]
        args = [self.eval(a, env) for a in e[2]]
        return self.run(fn, args) if fn.body is not None else self.run_host(fn, args)

    def execute(self, block, env):
        for s in block:
            if s[0] == "while":
                while self.eval(s[1], env):
                    self.execute(s[2], env)
            else:
                super().execute([s], env)

    def run_host(self, fn, args):
        ctx = args[0]
        self.steps += 20  # some loops only end when the host says so
        state = mixed(ctx[0], int(fn.name[1:]))
        buffer = None
        for (_, t), v in zip(fn.params[1:], args[1:]):
            if t == "Bytes":
                buffer = v
                state = mixed(state, len(v))
                if v:
                    state = mixed(state, v[state % len(v)])
            else:
                for x in v if t in self.records else [v]:
                    state = mixed(state, int(x))
        if buffer:
            buffer[state % len(buffer)] = state >> 8 & 255
        ctx[0] = state
        if state >> 40 & 63 < 2:
            raise fuzz.Trap(HOST)
        if fn.ret not in self.records:
            return integer(state) if fn.ret == "Int" else bool(state >> 12 & 1)
        out = []
        for _, t in self.records[fn.ret]:
            state = mixed(state, 1)
            out.append(integer(state) if t == "Int" else bool(state >> 12 & 1))
        return tuple(out)

    def value(self, t):
        return [self.rnd.getrandbits(64)] if t == "Host" else super().value(t)

    def add_call(self, fn):
        contexts = []
        value = self.value
        self.value = lambda t: contexts.append((v := value(t), v[0])) or v if t == "Host" else value(t)
        before = len(self.calls)
        super().add_call(fn)
        del self.value
        if len(self.calls) > before:
            self.after.append(contexts[0] if contexts else None)

    # ---------- the calls in C ----------

    @staticmethod
    def c_type(t):
        return "ok_host *" if t == "Host" else fuzz.Program.c_type(t)

    def c_value(self, t, v):
        return "(ok_host *)(void *)&context" if t == "Host" else super().c_value(t, v)

    def adapters(self):
        out = [C_START]
        for f in self.hosts:
            params, body = ["ok_host *ctx"], []
            for n, t in f.params[1:]:
                if t == "Bytes":
                    params += [f"uint8_t *{n}", f"int64_t n_{n}"]
                    body.append(f"    mix(c, (uint64_t)n_{n});\n    if (n_{n} > 0) mix(c, {n}[c->state % (uint64_t)n_{n}]);")
                elif t in self.records:
                    params.append(f"const ok_rec_{t} *{n}")
                    body += [f"    mix(c, (uint64_t){n}->f_{field});" for field, _ in self.records[t]]
                else:
                    params.append(f"{fuzz.Program.c_type(t)} {n}")
                    body.append(f"    mix(c, (uint64_t){n});")
            body += [f"    if (n_{n} > 0) {n}[c->state % (uint64_t)n_{n}] = (uint8_t)(c->state >> 8);" for n, t in f.params if t == "Bytes"]
            # Something is in *ok_out also after a failure, and the status can be any.
            body.append("    struct context r = *c;\n    (void)r;")
            fail = "    if ((c->state >> 40 & 63) < 2) return (int)(c->state >> 46 & 511) - 255 ? (int)(c->state >> 46 & 511) - 255 : 1;"
            if f.ret in self.records:
                for field, t in self.records[f.ret]:
                    body.append(f"    mix(&r, 1);\n    ok_out->f_{field} = {'integer(r.state)' if t == 'Int' else 'r.state >> 12 & 1'};")
            else:
                body.append(f"    *ok_out = {'integer(c->state)' if f.ret == 'Int' else 'c->state >> 12 & 1'};")
            out.append(f"int ok_host_{f.name}({', '.join(params)}, {fuzz.Program.c_type(f.ret)} *ok_out) {{\n"
                       f"    struct context *c = (struct context *)(void *)ctx;\n    (void)integer;\n    mix(c, {f.name[1:]});\n"
                       + "\n".join(body) + f"\n{fail}\n    return 0;\n}}\n")
        return "\n".join(out)

    def host(self):
        text = super().host()
        text = text.replace("static int bad;", self.adapters() + "\nstatic int bad;", 1)
        text = text.replace("int main(void) {", "int main(void) {\n    (void)check; /* every call can have been too long */")
        for n, (call, context) in enumerate(zip(self.calls, self.after)):
            if not context:
                continue
            (state,), start = context
            head = f"\nstatic void call{n}(void) {{ /* {call.fn.name} */"
            status = f"    check(status == {call.status}, {n}, \"status\");"
            for old, new in (head, f"{head}\n    struct context context = {{ UINT64_C({start}) }};"), \
                            (status, f"{status}\n    check(context.state == UINT64_C({state}), {n}, \"host calls\");"):
                assert text.count(old) == 1
                text = text.replace(old, new)
        return text


# ---------- modules ----------

def definitions(source):
    """(name, text, names of other definitions that it mentions), in the order of the source."""
    parts = [p for p in re.split(r"^(?=record |host fn |fn |const )", source, flags=re.M) if p.strip()]
    out, known = [], {}
    for text in parts:
        kind, name = re.match(r"(record|host fn|fn|const) (\w+)", text).groups()
        # A record is named by a type or a literal, and a function by a call.
        words = {("record", w) for w in re.findall(r"(?:: |-> )(\w+)", text) + re.findall(r"(\w+) \{", text)}
        words |= {("fn", w) for w in re.findall(r"(\w+)\(", text)}
        words |= {("const", w) for w in re.findall(r"\w+", text)}  # their names are used for nothing else (../v8/random_programs.py)
        key = (kind.replace("host fn", "fn"), name)
        out.append((name, text.rstrip("\n") + "\n", {known[w] for w in words if w in known}))
        known[key] = len(out) - 1
    return out


def split(source, seed):
    """Modules {name: text}, the text of one file that is the same program, and a pair (module, text)
    without one of the 'use' lines that it needs, or None."""
    rnd = random.Random(seed)
    parts = definitions(source)
    last = len(parts) - 1
    count = rnd.randint(1, 6)
    home, latest = {}, 0
    for i, (_, _, needs) in enumerate(parts):
        # Not before the modules of what it needs. The last definition is in the root, which is the last file.
        low = max((home[j] for j in needs), default=0)
        home[i] = count if i == last else rnd.randint(low, count)
    names = [f"m{i}" for i in range(count)] + ["random"]
    uses = {m: {home[j] for i in home if home[i] == m for j in parts[i][2]} - {m} for m in range(count + 1)}
    needed = [(m, u) for m in uses for u in uses[m]]
    for m in range(count + 1):
        uses[m] = list(uses[m] | {u for u in range(m) if rnd.random() < 0.3 and any(home[i] == u for i in home)})
        rnd.shuffle(uses[m])

    def text(m, skip=None):
        return "".join(f"use {names[u]};\n" for u in uses[m] if u != skip) + "".join(parts[i][1] for i in home if home[i] == m)

    def visit(m, order):  # a module comes after those that it uses, and once
        for u in uses[m]:
            if u not in order:
                visit(u, order)
        order.append(m)
        return order
    for m in range(count):
        if any(home[i] == m for i in home) and m not in visit(count, []):
            uses[count].insert(rnd.randint(0, len(uses[count])), m)
    order = visit(count, [])
    single = "".join(parts[i][1] for m in order for i in home if home[i] == m)
    files = {names[m]: text(m) for m in order}
    broken = None
    if needed:
        m, u = rnd.choice(needed)
        broken = names[m], text(m, u), names[u]
    return files, single, broken
