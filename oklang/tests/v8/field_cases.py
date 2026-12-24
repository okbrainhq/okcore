"""The tables of buffer_fields.py: programs that are refused, those that are not, and functions with the same in Python."""

# The states and functions are above the function that is tested, whose statements start at line 7.
HEAD = """state Sub { frames: I32, y: F32 } state C { x: F32, n: U8, sub: Sub, a: F32[4], u: U64, l: Sub[2] }
state Item { x: I32, buf: mut U8[] len n, n: I16 }
state M { cfg: C, mem: mut F32[] len size, size: I64, in: F32[2][3][] len cfg.sub.frames, items: mut Item[] len 4, seen: Item[] len 4, other: C, cs: mut C[] len 2, free: I64, trk: Item[3], ro: C[] len size }
fn g(c: C) { } fn h(c: mut C) -> Int { return 1; } fn hs(s: mut Sub) { } fn q(x: mut F32[]) { } fn p(x: F32[]) { } fn it(x: mut Item) { } fn its(x: mut Item[]) { } fn cs(x: mut C[]) { } fn subs(x: mut Sub[]) { }
host fn away(ctx: Host, c: mut C, x: mut F32[]) -> Int;
"""


def body(statements, end="return 1;"):
    return {"root": f"{HEAD}fn f(ctx: Host, m: mut M, r: M, o: mut C, ms: mut M[], i: Int, x: mut F32[], b: F32[]) -> Int {{\n{statements}\n{end}\n}}"}


def state(fields, before=""):
    return {"root": f"state A {{ y: U8, k: I32, z: F32, a: I32[2] }} {before}\nstate S {{ {fields} }}\nfn f(s: S) {{ }}"}


def fixed(name):
    return f": '{name}' is the length of a buffer field, or has it in it, and only the C program changes that"


NO_LENGTH = " in a state has a size, as in F32[8]; and a buffer field, which comes from the C program, has [] at the end and then says its length: F32[] len 64, or len and the name of a field"
KIND = "; the length of a buffer field is a number of type U8, I8, U16, I16, U32, I32 or I64"
LENGTH = [  # every way to change the length of a buffer field, or what it is in: (statement, column, message)
    ("m.size = 5;", 1, "'m.size' cannot be changed" + fixed("m.size")),
    ("m.cfg.sub.frames = 5;", 1, "'m.cfg.sub.frames' cannot be changed" + fixed("m.cfg")),
    ("m.cfg.sub = o.sub;", 1, "'m.cfg.sub' cannot be changed" + fixed("m.cfg")),
    ("m.cfg = o;", 1, "'m.cfg' cannot be changed" + fixed("m.cfg")),
    ("m.cfg = m.cfg;", 1, "'m.cfg' cannot be changed" + fixed("m.cfg")),
    ("m.cfg.x = 1.0;", 1, "'m.cfg.x' cannot be changed" + fixed("m.cfg")),
    ("m.cfg.a[1] = 1.0;", 1, "'m.cfg.a[]' cannot be changed" + fixed("m.cfg")),
    ("m.trk[i].n = 5;", 1, "'m.trk[].n' cannot be changed" + fixed("m.trk[].n")),
    ("m.items[i].n = 5;", 1, "'m.items[].n' cannot be changed" + fixed("m.items[].n")),
    ("ms[i].size = 5;", 1, "'ms[].size' cannot be changed" + fixed("ms[].size")),
    ("ms[0].cfg.sub.y = 5.0;", 1, "'ms[].cfg.sub.y' cannot be changed" + fixed("ms[].cfg")),
    ("clear(m.cfg);", 7, "argument 1 of clear(state) is C, which cannot be changed" + fixed("m.cfg")),
    ("clear(m.cfg.sub);", 7, "argument 1 of clear(state) is Sub, which cannot be changed" + fixed("m.cfg")),
    ("copy(m.cfg.a, o.a);", 6, "argument 1 of copy(to, from) is F32[4], which cannot be changed" + fixed("m.cfg")),
    ("copy(m.cfg.a[0..1], o.a[0..1]);", 6, "argument 1 of copy(to, from) is F32[], which cannot be changed" + fixed("m.cfg")),
    ("fill(m.cfg.a, 0.0);", 6, "argument 1 of fill(buffer, value) is F32[4], which cannot be changed" + fixed("m.cfg")),
    ("drop h(m.cfg);", 8, "argument 1 of h(c: mut C) must be mut C but is C, which cannot be changed" + fixed("m.cfg")),
    ("hs(m.cfg.sub);", 4, "argument 1 of hs(s: mut Sub) must be mut Sub but is Sub, which cannot be changed" + fixed("m.cfg")),
    ("q(m.cfg.a);", 3, "argument 1 of q(x: mut F32[]) must be mut F32[] but is F32[4], which cannot be changed" + fixed("m.cfg")),
    ("m.cfg.l[1] = o.sub;", 1, "'m.cfg.l[]' cannot be changed" + fixed("m.cfg")),
    ("m.cfg.l[i].y = 1.0;", 1, "'m.cfg.l[].y' cannot be changed" + fixed("m.cfg")),
    ("subs(m.cfg.l);", 6, "argument 1 of subs(x: mut Sub[]) must be mut Sub[] but is Sub[2], which cannot be changed" + fixed("m.cfg")),
    ("subs(m.cfg.l[0..1]);", 6, "argument 1 of subs(x: mut Sub[]) must be mut Sub[] but is Sub[], which cannot be changed" + fixed("m.cfg")),
    ("copy(m.cfg.l, o.l);", 6, "argument 1 of copy(to, from) is Sub[2], which cannot be changed" + fixed("m.cfg")),
    ("ref t = m.cfg.l[i]; t.frames = 1;", 21, "'t.frames' cannot be changed" + fixed("m.cfg")),
    ("drop away(ctx, m.cfg, x);", 16, "argument 2 of away(ctx: Host, c: mut C, x: mut F32[]) must be mut C but is C, which cannot be changed" + fixed("m.cfg")),
    ("ref t = m.cfg; t.sub.frames = 5;", 16, "'t.sub.frames' cannot be changed" + fixed("m.cfg")),
    ("ref t = m.cfg; t = o;", 16, "'t' cannot be changed" + fixed("m.cfg")),
    ("ref t = m.cfg; clear(t);", 22, "argument 1 of clear(state) is C, which cannot be changed" + fixed("m.cfg")),
    ("ref t = m.cfg.sub; ref u = m.cfg; hs(u.sub);", 38, "argument 1 of hs(s: mut Sub) must be mut Sub but is Sub, which cannot be changed" + fixed("m.cfg")),
    ("ref t = m.cfg; ref u = t.sub; u.y = 1.0;", 31, "'u.y' cannot be changed" + fixed("m.cfg")),
    ("ref t = m.trk[i]; t.n = 5;", 19, "'t.n' cannot be changed" + fixed("t.n")),
    # as a whole, by what is around it: such a state is not plain
    ("m = r;", 1, "a state M cannot be copied"), ("m = m;", 1, "a state M cannot be copied"), ("ms[0] = m;", 1, "a state M cannot be copied"), ("clear(m);", 7, "a state M cannot be cleared"),
    ("copy(ms, ms);", 6, "a state M cannot be copied"), ("m.trk[0] = r.trk[1];", 1, "a state Item cannot be copied"), ("clear(m.trk[i]);", 7, "a state Item cannot be cleared"), ("copy(m.trk[0..1], m.trk[1..2]);", 6, "a state Item cannot be copied"),
    ("copy(m.items, r.seen);", 6, "a state Item cannot be copied"), ("m.items[0] = m.items[1];", 1, "a state Item cannot be copied"), ("ref t = m.trk[0]; t = m.trk[1];", 19, "a state Item cannot be copied"),
]

ERRORS = [(body(s), f"7:{at}", message) for s, at, message in LENGTH] + [
    # ---------- the declaration
    (state("x: F32[]"), "2:18", "an array" + NO_LENGTH),
    (state("x: mut F32[], n: I32"), "2:22", "an array" + NO_LENGTH),
    (state("x: A[2][]"), "2:19", "an array in a state has a size, as in A[8]; and a buffer field"),
    (state("x: F32[] n, n: I32"), "2:18", "an array" + NO_LENGTH),
    (state("x: F32[] len"), "2:24", "expected the length of the buffer field, which is an Int constant or a field of this state, but found '}'"),
    (state("x: F32[] len, n: I32"), "2:23", "expected the length of the buffer field, which is an Int constant or a field of this state, but found ','"),
    (state("x: mut A"), "2:14", "'mut' belongs to a buffer field, such as mut F32[] len 64; everything else in a state can be changed where the state can"),
    (state("x: mut F32[4]"), "2:14", "'mut' belongs to a buffer field"),
    (state("x: mut U8"), "2:14", "'mut' belongs to a buffer field"),
    (state("x: mut Text[] len 4"), "2:18", "a field of a state must be Bool, F32"),
    (state("x: Bool[] len 4"), "2:14", "a buffer has numbers or states as elements, and no Bool"),
    (state("x: Int[] len 4"), "2:14", "a field of a state has the type of a number in memory"),
    (state("x: S[] len 4"), "2:14", "a state cannot contain itself"),
    (state("x: F32[][4] len 4"), "2:18", "an array" + NO_LENGTH),
    (state("x: F32[][4]"), "2:18", "an array" + NO_LENGTH),
    (state("x: F32[2][2][2][2][] len 4"), "2:26", "an array has at most 3 dimensions"),
    (state("x: F32[] len 0"), "2:24", "the length of a buffer field must be 1 or more, but this one is 0"),
    (state("x: F32[] len -4"), "2:24", "the length of a buffer field must be 1 or more, but this one is -4"),
    (state("x: F32[] len 2305843009213693952"), "2:24", "a buffer cannot have 2305843009213693952 elements of type F32"),
    (state("x: F32[] len 1.5"), "2:24", "a size must be Int but is F64"),
    (state("x: F32[] len true"), "2:24", "a size must be Int but is Bool"),
    (state("x: F32[] len n"), "2:24", "there is no field 'n' in state S, and no such constant above; the length of a buffer field is one of these"),
    (state("x: F32[] len a.q, a: A"), "2:26", "there is no field 'q' in state A, and no such constant above"),
    (state("x: F32[] len b, b: Bool"), "2:24", "'b' is Bool" + KIND),
    (state("x: F32[] len b, b: F32"), "2:24", "'b' is F32" + KIND),
    (state("x: F32[] len b, b: U64"), "2:24", "'b' is U64" + KIND),
    (state("x: F32[] len b, b: I32[2]"), "2:24", "'b' is I32[2]" + KIND),
    (state("x: F32[] len b, b: A"), "2:24", "'b' is A" + KIND),
    (state("x: F32[] len a.z, a: A"), "2:26", "'a.z' is F32" + KIND),
    (state("x: F32[] len a.a, a: A"), "2:26", "'a.a' is I32[2]" + KIND),
    (state("x: F32[] len x"), "2:24", "'x' is F32[]" + KIND),
    (state("x: F32[] len a.k, a: A[2]"), "2:24", "'a' is A[2]; the length of a buffer field is a field of this state, or of a state in it"),
    (state("x: F32[] len b.k, b: A[] len 2"), "2:24", "'b' is A[]; the length of a buffer field is a field of this state, or of a state in it"),
    (state("x: F32[] len n.k, n: I32"), "2:24", "'n' is I32; the length of a buffer field is a field of this state, or of a state in it"),
    (state("x: F32[] len a[0].k, a: A[2]"), "2:25", "expected ',' or '}' but found '['"),
    (state("x: F32[] len n + 1, n: I32"), "2:26", "expected ',' or '}' but found '+'"),
    (state("x: F32[] len N, N: I32", "const N = 4;"), "2:24", "'N' is a constant and a field of this state; the length of a buffer field cannot be both"),
    (state("x: F32[] len .k"), "2:24", "expected an expression but found '.'"),
    (state("n: I32, n: F32[] len n"), "2:19", "field 'n' is already declared"),
    (state("x: U8[2147483640], y: F32[] len 4, z: U8"), "2:33", "a state can have at most 2147483647 bytes"),
    (state("x: U8[16384][16384][] len 4"), "2:14", "a state can have at most 2147483647 bytes"),
    (state("x: F32[] len " + "a." * 16 + "k"), "2:56", "a path has at most 16 steps"),
    ({"root": "fn f(x: F32[] len n, n: Int) { }"}, "1:15", "expected ',' or ')' but found 'len'"),
    ({"root": "record R { x: F32[] len 4 }\nfn f() { }"}, "1:18", "expected ',' or '}' but found '['"),
    (body("var z: F32[] len 4;"), "7:12", "expected the size, which is an Int constant"),
    # ---------- authority: the pointer nobody has, the elements say it themselves
    (body("m.mem = r.mem;"), "7:1", "'m.mem' is a buffer field: only the C program sets the pointer and the length; copy(...) and fill(...) change elements"),
    (body("m.mem = 0;"), "7:1", "'m.mem' is a buffer field: only the C program"),
    (body("m.in[0][1] = b;"), "7:1", "'m.in[][]' is a buffer field: only the C program"),
    (body("m.in[0] = r.in[0];"), "7:1", "'m.in[]' is an array of buffer fields: only the C program"),
    (body("m.in = r.in;"), "7:1", "'m.in' is an array of buffer fields: only the C program"),
    (body("m.in[0][1][i] = 1.0;"), "7:1", "'m.in[][]' is F32[], which cannot be changed; the type of a buffer that can be is mut F32[]"),
    (body("m.seen[i].x = 1;"), "7:1", "'m.seen' is Item[], which cannot be changed; the type of a buffer that can be is mut Item[]"),
    (body("m.ro[i].sub.y = 1.0;"), "7:1", "'m.ro' is C[], which cannot be changed; the type of a buffer that can be is mut C[]"),
    (body("m.ro[i] = o;"), "7:1", "'m.ro' is C[], which cannot be changed"),
    (body("clear(m.ro[i]);"), "7:7", "argument 1 of clear(state) is C, which cannot be changed"),
    (body("drop h(m.ro[i]);"), "7:8", "argument 1 of h(c: mut C) must be mut C but is C, which cannot be changed"),
    (body("q(m.in[0][0]);"), "7:3", "argument 1 of q(x: mut F32[]) must be mut F32[] but is F32[], which cannot be changed"),
    (body("q(m.in[0][0][1..2]);"), "7:3", "argument 1 of q(x: mut F32[]) must be mut F32[] but is F32[], which cannot be changed"),
    (body("fill(m.in[0][0], 0.0);"), "7:6", "argument 1 of fill(buffer, value) is F32[], which cannot be changed"),
    (body("copy(m.in[0][0], b);"), "7:6", "argument 1 of copy(to, from) is F32[], which cannot be changed"),
    (body("copy(m.ro, m.cs);"), "7:6", "argument 1 of copy(to, from) is C[], which cannot be changed"),
    (body("its(m.seen);"), "7:5", "argument 1 of its(x: mut Item[]) must be mut Item[] but is Item[], which cannot be changed"),
    ({"root": "state I { b: F32[] len n, n: I32 }\nstate Q { it: I, z: F32[] len it.n }\nfn f(q: mut Q) { fill(q.it.b, 0.0); }"}, "3:23", "argument 1 of fill(buffer, value) is F32[], which cannot be changed\n"),
    ({"root": "state S { x: U8 }\nfn g(b: Bytes) { }\nfn f(s: S, t: Text) { g(bytes(t)); }"}, "3:25", "argument 1 of g(b: Bytes) must be Bytes but is U8[], which cannot be changed\n"),
    (body("it(r.trk[0]);"), "7:4", "argument 1 of it(x: mut Item) must be mut Item but is Item, which cannot be changed"),
    (body("r.trk[0].x = 1;"), "7:1", "'r' is M, which cannot be changed; the type of a state that can be is mut M"),
    (body("r.free = 1;"), "7:1", "'r' is M, which cannot be changed; the type of a state that can be is mut M"),
    (body("r.size = 1;"), "7:1", "'r.size' cannot be changed" + fixed("r.size")),
    (body("m.items[0].buf = m.items[1].buf;"), "7:1", "'m.items[].buf' is a buffer field"),
    # ---------- a buffer is no value, and an array of buffers no argument
    (body("let z = m.mem;"), "7:9", "'m.mem' is a buffer; use an element of it, its len, or pass it to a function"),
    (body("let z = m.in[0];"), "7:9", "'m.in[]' is an array; use an element of it, its len, or pass it to a function"),
    (body("if m.mem == r.mem { }"), "7:4", "'m.mem' is a buffer; use an element of it"),
    (body("return m.mem[0..1];"), "7:8", "a slice can only be passed to a function, for a buffer"),
    (body("return m.mem.x;"), "7:8", "'m.mem' is mut F32[]; only a record or a state has fields"),
    (body("return m.items.x;"), "7:8", "'m.items' is mut Item[]; only a record or a state has fields"),
    (body("p(m.in);"), "7:3", "argument 1 of p(x: F32[]) must be F32[] but is F32[2][3][]"),
    (body("p(m.in[1]);"), "7:3", "argument 1 of p(x: F32[]) must be F32[] but is F32[3][]"),
    (body("p(m.in[1][0..2]);"), "7:3", "'m.in[]' has buffers as elements, and there is no slice of those; a view stays in one of them"),
    (body("p(m.in[0..1]);"), "7:3", "'m.in' has arrays as elements, and there is no slice of those"),
    (body("p(m.items);"), "7:3", "argument 1 of p(x: F32[]) must be F32[] but is mut Item[]"),
    (body("clear(m.mem);"), "7:7", "argument 1 of clear(state) must be a state but is mut F32[]; fill(...) stores a number in all elements"),
    (body("clear(m.in);"), "7:7", "argument 1 of clear(state) must be a state but is F32[2][3][]"),
    (body("fill(m.in, 0.0);"), "7:6", "argument 1 of fill(buffer, value) must be a buffer of numbers but is F32[2][3][]"),
    (body("copy(m.in[0], r.in[0]);"), "7:6", "argument 1 of copy(to, from) must be a buffer of numbers but is F32[3][]"),
    (body("m.mem[0] = 1;"), "7:12", "an element of 'm.mem' is F32, but this value is Int"),
    # ---------- is_null
    (body("if is_null(b) { }"), "7:12", "argument 1 of is_null(field) must be a buffer field of a state but is F32[], a parameter"),
    (body("if is_null(m.mem[0..1]) { }"), "7:12", "argument 1 of is_null(field) must be a buffer field of a state but is mut F32[], a slice"),
    (body("if is_null(m.in) { }"), "7:12", "argument 1 of is_null(field) must be a buffer field of a state but is F32[2][3][]"),
    (body("if is_null(m) { }"), "7:12", "argument 1 of is_null(field) must be a buffer field of a state but is mut M"),
    (body("if is_null(m.size) { }"), "7:12", "argument 1 of is_null(field) must be a buffer field of a state but is Int"),
    (body("if is_null(m.cfg.a) { }"), "7:12", "argument 1 of is_null(field) must be a buffer field of a state but is F32[4]"),
    (body("if is_null(m.mem[0]) { }"), "7:12", "argument 1 of is_null(field) must be a buffer field of a state but is F32"),
    (body("is_null(m.mem);"), "7:1", "function 'is_null' returns Bool, and such a call is not a statement"),
    (body("if is_null() { }"), "7:12", "too few arguments; the call is is_null(field)"),
    ({"root": "state S { x: F32[4] }\nfn f(s: S) -> Bool { return is_null(s.x); }"}, "2:36", "unknown function 'is_null'; only len"),
    # ---------- ref
    (body("ref t = m;"), "7:9", "'m' has a name already; a 'ref' names a state inside another one, such as m.trk[i]"),
    (body("ref t = ms;"), "7:9", "a 'ref' names a state inside another one, such as m.trk[i], but this is mut M[]"),
    (body("ref t = m.trk;"), "7:9", "a 'ref' names a state inside another one, such as m.trk[i], but this is Item[3]"),
    (body("ref t = m.size;"), "7:9", "a 'ref' names a state inside another one, such as m.trk[i], but this is Int"),
    (body("ref t = m.mem;"), "7:9", "a 'ref' names a state inside another one, such as m.trk[i], but this is mut F32[]"),
    (body("ref t = m.trk[0..2];"), "7:9", "a 'ref' names a state inside another one, such as m.trk[i], but this is mut Item[]"),
    (body("ref t = 5;"), "7:9", "a 'ref' names a state inside another one, such as m.trk[i], but this is Int"),
    (body("ref t = m.cfg.x;"), "7:9", "a 'ref' names a state inside another one, such as m.trk[i], but this is F32"),
    (body("ref t = h(o);"), "7:9", "a 'ref' names a state inside another one, such as m.trk[i], but this is Int"),
    (body("ref t = if i == 1 then m.cfg else o;"), "7:24", "'m.cfg' is a state; use a field of it"),
    (body("ref t = ms[i];"), "7:9", "a 'ref' goes through the fields and arrays of a state, but 'ms' is a buffer"),
    (body("ref t = ms[i].cfg.sub;"), "7:9", "a 'ref' goes through the fields and arrays of a state, but 'ms' is a buffer"),
    (body("ref t = m.items[i];"), "7:9", "a 'ref' goes through the fields and arrays of a state, but 'm.items' is a buffer"),
    (body("ref t = m.cs[i].sub;"), "7:9", "a 'ref' goes through the fields and arrays of a state, but 'm.cs' is a buffer"),
    (body("ref t = m.trk[0]; ref t = m.trk[1];"), "7:23", "'t' is already defined at line 7, column 5; names cannot be redefined or shadowed"),
    (body("ref i = m.trk[0];"), "7:5", "'i' is already defined at line 6"),
    (body("ref C = m.trk[0];"), "7:5", "'C' is a state; parameters, variables and loop indexes need other names"),
    (body("ref let = m.trk[0];"), "7:1", "expected 'let', 'var', 'if', 'for', 'return' or an assignment"),
    (body("if i == 1 { ref t = m.trk[0]; t.x = 1; } t.x = 2;"), "7:42", "unknown name 't'"),
    (body("ref t = t.trk[0];"), "7:9", "unknown name 't'"),
    (body("ref t = m.trk[0]; return t;"), "7:26", "'t' is a state; use a field of it"),
    (body("ref t = m.trk[0]; let u = t;"), "7:27", "'t' is a state; use a field of it"),
    (body("ref t = m.trk[0]; m.trk[1] = t;"), "7:19", "a state Item cannot be copied"),
    (body("ref t = r.trk[0]; t.x = 1;"), "7:19", "'t' names a Item that cannot be changed: the 'ref' goes through something that can only be read"),
    (body("ref t = r.other; t = o;"), "7:18", "'t' names a C that cannot be changed"),
    (body("ref t = r.other; drop h(t);"), "7:25", "argument 1 of h(c: mut C) must be mut C but is C, which cannot be changed"),
    (body("ref t = r.other; ref u = t.sub; u.y = 1.0;"), "7:33", "'u' names a Sub that cannot be changed"),
    (body("ref t = m.trk[0.5];"), "7:15", "an index must be Int but is F64"),
    (body("ref t == m.trk[0];"), "7:1", "expected 'let', 'var', 'if', 'for', 'return' or an assignment"),
    (body("ref t: C = m.cfg;"), "7:1", "expected 'let', 'var', 'if', 'for', 'return' or an assignment"),
    (body("ref t = m.trk[0]"), "8:1", "expected ';'"),
    ({"root": "fn f(a: Int) -> Int { ref t = a; return 1; }"}, "1:23", "expected 'let', 'var', 'if', 'for', 'return' or an assignment"),
]

# Condition K3a-1 with real programs: a state with a buffer field is not plain, and nor is what is around it.
NOT_PLAIN_HEAD = """state Buf { n: I32, b: mut F32[] len n } state One { b: U8[] len 4 }
state Outer { a: U8, o: Buf } state Row { o: Buf[2][2], n: I32 } state Deep { q: Row[2] } state Many { m: mut F32[2][2][] len n, n: I32 } state Fine { n: I32 } state Has { f: mut Fine[] len 2, p: Fine }
fn f(o: mut Buf, p: Buf, x: mut Outer, y: Outer, r: mut Row, d: mut Deep, bs: mut Buf[], bo: mut Outer[], bd: mut Deep[], one: mut One, many: mut Many, h: mut Has, k: Has) {
"""
NOT_PLAIN = [(statement, at, f"a state {name} cannot be {what}: only one of numbers, Bools, and arrays and states of these can") for statement, at, name, what in [
    ("o = p;", 1, "Buf", "copied"), ("o = o;", 1, "Buf", "copied"), ("x = y;", 1, "Outer", "copied"), ("x.o = y.o;", 1, "Buf", "copied"), ("r.o[1][0] = o;", 1, "Buf", "copied"), ("d.q[0] = d.q[1];", 1, "Row", "copied"),
    ("bs[0] = bs[1];", 1, "Buf", "copied"), ("bd[0] = d;", 1, "Deep", "copied"), ("one = one;", 1, "One", "copied"), ("many = many;", 1, "Many", "copied"), ("h = k;", 1, "Has", "copied"), ("ref t = r.o[0][1]; t = p;", 20, "Buf", "copied"),
    ("clear(o);", 7, "Buf", "cleared"), ("clear(x);", 7, "Outer", "cleared"), ("clear(d.q[1]);", 7, "Row", "cleared"), ("clear(bo[0].o);", 7, "Buf", "cleared"), ("clear(one);", 7, "One", "cleared"), ("clear(many);", 7, "Many", "cleared"),
    ("copy(bs[0..1], bs[1..2]);", 6, "Buf", "copied"), ("copy(bo, bo);", 6, "Outer", "copied"), ("copy(bd, bd);", 6, "Deep", "copied"), ("copy(r.o[0], r.o[1]);", 6, "Buf", "copied"), ("copy(d.q, d.q);", 6, "Row", "copied"),
    ("var z: Buf;", 8, "Buf", "a 'var'"), ("var z: Outer;", 8, "Outer", "a 'var'"), ("var z: Deep;", 8, "Deep", "a 'var'"), ("var z: One;", 8, "One", "a 'var'"), ("var z: Many;", 8, "Many", "a 'var'"),
    ("var z: Outer[2];", 8, "Outer", "a 'var'"), ("var z: Buf[1];", 8, "Buf", "a 'var'"),
]]
STILL_FINE = "o.b[0] = p.b[1] + r.o[1][1].b[2]; x.a = y.a; r.n = len(r.o[1]); h.p = k.p; h.f[0] = k.f[1]; copy(h.f, k.f); clear(h.f[0]); clear(h.p); var z: Fine; z.n = one.b[0]; ref w = h.p; w = z; many.m[1][0][3] = 1.0; p.b[0] = 1.0; k.f[1].n = 2;"

# A program and what `check` says.
VALID = [
    ("state S { b: F32[] len 4 }\nfn f(s: S) -> F32 { return s.b[3]; }", "fn f(s: S) -> F32"),
    ("state len { len: I32, ref: mut F32[] len len, mut: I8, is_null: U8 }\nfn f(ref: mut len, is_null: len) -> Int { var mut = 1; ref.mut = 1; mut = ref.len; ref.ref[0] = 1.0; return mut + is_null.is_null + len(ref.ref); }", "fn f(ref: mut len, is_null: len) -> Int"),
    ("state S { b: F32[] len 2, i: I32 }\nfn f(s: S) -> Int { var ref = 5; ref = ref + 1; let t = ref; return t; }", "fn f(s: S) -> Int"),
    ("state S { b: F32[] len 2, i: I32 }\nfn ref(s: S) { }\nfn is_null(s: S) -> Int { return 2; }\nfn f(s: S) -> Int { ref(s); return is_null(s); }", "fn f(s: S) -> Int"),
    ("state mut { x: I8 }\nstate S { a: mut, b: mut[2], c: mut mut[] len 2, d: mut[] len 3 }\nfn f(s: mut S) -> Int { s.c[0].x = s.d[0].x; return s.b[1].x; }", "fn f(s: mut S) -> Int"),
    ("const N = 3;\nstate S { a: F32[N][] len N * 2, b: U8[] len (N), c: U8[] len wrap_mul(N, 5), n: I8 }\nfn f(s: S) -> Int { return len(s.a) * 100 + len(s.a[1]) + len(s.b) + len(s.c); }", "fn f(s: S) -> Int"),
    ("const N = 3;\nstate A { k: U8 }\nstate S { x: I32[] len N.k, N: A }\nfn f(s: S) -> Int { return s.x[N]; }", "fn f(s: S) -> Int"),
    ("state A { n: U8 }\nstate B { a: A }\nstate S { x: Item[] len b.a.n, b: B }\nfn f(s: S) -> Int { return s.x[0].k; }".replace("state A", "state Item { k: I32 }\nstate A"), "fn f(s: S) -> Int"),
    ("state S { x: F32[] len 2305843009213693951, y: U8[] len 9223372036854775807 }\nfn f(s: S) -> Int { return len(s.y); }", "fn f(s: S) -> Int"),
    ("state S { b: mut U8[] len 8, c: U8[2][] len 8 }\nfn get(b: Bytes) -> Int { return b[0]; }\nfn f(s: S, h: File) -> Int { fill(s.b, 1); let n = text_len(s.c[1]); if text_is(s.c[0], \"ab\") { return read_at(h, s.b, 0, 8); } return get(s.b) + write_at(h, s.b, 0, n); }", "fn f(s: S, h: File) -> Int"),
    ("state P { x: I32 }\nstate Q { p: P, a: P[3][2] }\nfn f(q: mut Q) -> Int { var c: Q[2]; ref a = c[1]; ref b = a.a[2][1]; ref d = q.p; b.x = 4; d = b; clear(b); return d.x; }", "fn f(q: mut Q) -> Int"),
    ("state S { b: mut F32[] len n, n: U16 }\nhost fn h(c: Host, s: mut S, b: mut F32[]) -> Int;\nfn f(c: Host, s: mut S) -> Int { return h(c, s, s.b[0..len(s.b)]); }", "fn f(c: Host, s: mut S) -> Int"),
]

# ---------- what functions do, each written twice. m is a "mut M", k an "M" that is often the same one, or shares memory with it; x is a "mut F32[]" and
# b a "mut U8[]"; i, j and v are Ints. slot() writes the order of evaluation to m.log.
def twin_states(Buffer):
    B = lambda elem, can, *length: Buffer(elem, can, length[0] if isinstance(length[0], int) else length)
    return {
        "Cfg": [("rate", ("U32", ())), ("frames", ("I32", ())), ("gain", ("F32", (3,))), ("mark", ("U8", ()))],
        "Item": [("x", ("I32", ())), ("buf", (B("U8", True, "n"), ())), ("n", ("I16", ()))],
        "Track": [("on", ("Bool", ())), ("gain", ("F32", ())), ("in", (B("F32", False, "frames"), (2,))), ("frames", ("U16", ())), ("cfg", ("Cfg", (2,)))],
        "M": [("cfg", ("Cfg", ())), ("trk", ("Track", (3,))), ("mem", (B("F32", True, "size"), ())), ("size", ("I64", ())), ("out", (B("F32", True, "cfg", "frames"), (2, 2))), ("same", (B("F32", False, "cfg", "frames"), ())),
              ("items", (B("Item", True, "count"), ())), ("count", ("I8", ())), ("seen", (B("Item", False, "count"), ())), ("tab", (B("I32", True, 4), ())), ("log", ("I64", ())), ("own", ("Cfg", (2,))), ("cfgs", (B("Cfg", True, 3), ())), ("at", ("I32", ()))],
    }


TWIN_HELPERS = """fn slot(m: mut M, k: Int) -> Int { m.log = wrap_add(m.log * 10, k); return k; }
fn three(a: Int, b: Int, c: Int) -> Int { return wrap_add(wrap_mul(a, 1000000), wrap_add(wrap_mul(b, 1000), c)); }
fn poke(d: mut F32[], v: F32) -> F32 { if len(d) > 0 { d[0] = v; } return v; }
fn sum(a: F32[], b: F32[]) -> Int { return wrap_add(len(a) * 100, len(b)); }
fn blend(d: mut F32[], s: F32[], g: F32) { for i in 0..min(len(d), len(s)) { d[i] = d[i] * 0.5 + s[i] * g; } }
fn touch(c: mut Cfg) -> Int { c.rate = 7; c.gain[1] = 9.0; return c.frames & 1023; }
fn item(t: mut Item, u: Item) -> Int { t.x = 5; t.buf[0] = 6; return u.x + u.buf[0]; }
fn mix_add_ramp(d: mut F32[], s: F32[], start: F32, step: F32, k: Int, n: Int) { for i in 0..n { d[i] = d[i] + s[i] * (start + step * f32(k + i)); } }
"""
TWIN_PYTHON = """
def slot(m, k): store((m, 'log'), wrap_add(fit(load(m, 'log') * 10), k)); return k
def three(a, b, c): return wrap_add(wrap_mul(a, 1000000), wrap_add(wrap_mul(b, 1000), c))
def poke(d, v):
    if d.length > 0: d.put(0, v)
    return v
def sum(a, b): return wrap_add(fit(a.length * 100), b.length)
def blend(d, s, g):
    for i in range(min(d.length, s.length)): d.put(i, real_F32('+', real_F32('*', d.get(i), 0.5), real_F32('*', s.get(i), g)))
def touch(c): store((c, 'rate'), 7); store((c, 'gain', 1), 9.0); return load(c, 'frames') & 1023
def item(t, u): store((t, 'x'), 5); store((t, 'buf', 0), 6); return fit(load(u, 'x') + load(u, 'buf', 0))
def mix_add_ramp(d, s, start, step, k, n):
    for i in range(max(n, 0)): d.put(i, real_F32('+', d.get(i), real_F32('*', s.get(i), real_F32('+', start, real_F32('*', step, f32(fit(k + i)))))))
"""
TWINS = [
    # L22.1: a value is read when evaluation comes to it, an element and a length too
    ("let a = m.mem[0] - poke(m.mem, 3.0) + m.mem[0]; x[0] = a; return 1;", "a = real_F32('+', real_F32('-', load(m, 'mem', 0), poke(view(m, 'mem'), 3.0)), load(m, 'mem', 0)); x.put(0, a); return 1"),
    ("return three(len(m.mem), slot(m, len(k.out[i][j])), len(m.items));", "return three(length_of(m, 'mem'), slot(m, length_of(k, 'out', i, j)), length_of(m, 'items'))"),
    ("return three(m.tab[i], m.log, slot(m, m.tab[j]));", "return three(load(m, 'tab', i), load(m, 'log'), slot(m, load(m, 'tab', j)))"),
    # L22.2: the indexes from left to right, once each; then every link from the root on, and only then a pointer or an element
    ("x[0] = m.out[slot(m, i)][slot(m, j)][slot(m, v)]; return 1;", "x.put(0, load(m, 'out', slot(m, i), slot(m, j), slot(m, v))); return 1"),
    ("return m.items[slot(m, i)].buf[slot(m, j)];", "return load(m, 'items', slot(m, i), 'buf', slot(m, j))"),
    ("let z = m.trk[slot(m, i)].in[slot(m, j)][slot(m, v)] < 0.5 and k.seen[i].buf[j] > 1 and slot(m, 9) == 9 and m.items[v].x < 3; return if z then 1 else 0;",
     "return int(load(m, 'trk', slot(m, i), 'in', slot(m, j), slot(m, v)) < 0.5 and load(k, 'seen', i, 'buf', j) > 1 and slot(m, 9) == 9 and load(m, 'items', v, 'x') < 3)"),
    ("return sum(m.mem[slot(m, i)..slot(m, v)], m.out[slot(m, 1)][slot(m, j)]);", "return sum(cut((m, 'mem'), slot(m, i), slot(m, v)), view(m, 'out', slot(m, 1), slot(m, j)))"),
    ("return sum(k.trk[i].in[slot(m, j)][slot(m, 0)..slot(m, v)], m.same[slot(m, 1)..len(m.same)]) + len(m.mem[i..v]);", "return fit(sum(cut((k, 'trk', i, 'in', slot(m, j)), slot(m, 0), slot(m, v)), cut((m, 'same'), slot(m, 1), length_of(m, 'same'))) + cut((m, 'mem'), i, v).length)"),
    ("return item(m.items[slot(m, i)], k.seen[slot(m, j)]);", "return item(resolve(m, 'items', slot(m, i)), resolve(k, 'seen', slot(m, j)))"),
    # L22.3: indexes, the value, every link, whether it fits, the store
    ("m.mem[slot(m, i)] = f32(slot(m, v)); return 1;", "store((m, 'mem', slot(m, i)), f32(slot(m, v))); return 1"),
    ("m.items[slot(m, i)].buf[slot(m, j)] = slot(m, v); return 1;", "store((m, 'items', slot(m, i), 'buf', slot(m, j)), slot(m, v)); return 1"),
    ("m.tab[slot(m, i)] = v * v; m.tab[m.tab[1] & 3] = slot(m, m.tab[j]); return 1;", "store((m, 'tab', slot(m, i)), fit(v * v)); store((m, 'tab', load(m, 'tab', 1) & 3), slot(m, load(m, 'tab', j))); return 1"),
    ("m.out[i][j][v] = poke(m.out[i][j], 2.5) + m.out[i][j][0]; return 1;", "store((m, 'out', i, j, v), real_F32('+', poke(view(m, 'out', i, j), 2.5), load(m, 'out', i, j, 0))); return 1"),
    ("m.cfgs[slot(m, i)] = k.cfgs[slot(m, j)]; m.own[slot(m, 1)] = m.cfgs[slot(m, v)]; return 1;", "assign((m, 'cfgs', slot(m, i)), (k, 'cfgs', slot(m, j))); assign((m, 'own', slot(m, 1)), (m, 'cfgs', slot(m, v))); return 1"),
    # NULL, and lengths below 0
    ("return three(if is_null(m.mem) then 1 else 0, if is_null(k.out[slot(m, i)][slot(m, j)]) then 1 else 0, if is_null(m.items) or is_null(m.items[i].buf) then 1 else 0) + m.size;",
     "return fit(three(1 if is_null(m, 'mem') else 0, 1 if is_null(k, 'out', slot(m, i), slot(m, j)) else 0, 1 if is_null(m, 'items') or is_null(m, 'items', i, 'buf') else 0) + load(m, 'size'))"),
    ("return if is_null(m.mem) == (len(m.mem) == 0) then m.cfg.frames else len(m.same) - len(m.out[1][1]);", "return load(m, 'cfg', 'frames') if is_null(m, 'mem') == (length_of(m, 'mem') == 0) else fit(length_of(m, 'same') - length_of(m, 'out', 1, 1))"),
    ("copy(m.mem[0..0], x[0..0]); fill(m.out[i][j], 0.0); fill(k.tab, v); return sum(m.mem, x[2..2]);", "copy(cut((m, 'mem'), 0, 0), x.slice(0, 0)); fill(view(m, 'out', i, j), 0.0); fill(view(k, 'tab'), v); return sum(view(m, 'mem'), x.slice(2, 2))"),
    # authority: elements behind a state that can only be read, and never its other fields
    ("k.mem[i] = 7.0; k.items[j].x = 8; k.items[j].buf[i] = v; k.cfgs[1].gain[2] = 0.5; k.cfgs[i] = m.cfg; return touch(k.cfgs[j]);",
     "store((k, 'mem', i), 7.0); store((k, 'items', j, 'x'), 8); store((k, 'items', j, 'buf', i), v); store((k, 'cfgs', 1, 'gain', 2), 0.5); assign((k, 'cfgs', i), (m, 'cfg')); return touch(resolve(k, 'cfgs', j))"),
    ("blend(k.out[i][j], m.same, 0.25); blend(k.out[j][i], k.out[i][j], 0.5); clear(k.cfgs[i]); copy(m.own, k.cfgs[1..3]); return m.own[1].frames;",
     "blend(view(k, 'out', i, j), view(m, 'same'), 0.25); blend(view(k, 'out', j, i), view(k, 'out', i, j), 0.5); clear(k, 'cfgs', i); copy(view(m, 'own'), cut((k, 'cfgs'), 1, 3)); return load(m, 'own', 1, 'frames')"),
    ("k.seen[i].buf[j] = v & 255; return m.items[i].buf[j];", "store((k, 'seen', i, 'buf', j), v & 255); return load(m, 'items', i, 'buf', j)"),
    # copies between buffers that overlap
    ("copy(m.mem[1..v], m.mem[0..v - 1]); copy(m.out[0][0], m.out[i][j]); copy(m.cfgs[0..2], m.cfgs[1..3]); return 1;", "copy(cut((m, 'mem'), 1, v), cut((m, 'mem'), 0, fit(v - 1))); copy(view(m, 'out', 0, 0), view(m, 'out', i, j)); copy(cut((m, 'cfgs'), 0, 2), cut((m, 'cfgs'), 1, 3)); return 1"),
    # ref: bound once, and its place does not follow the names in the path
    ("var q = i; ref t = m.trk[q]; q = 0; t.gain = 1.5; m.at = q; return q + t.frames;", "t = resolve(m, 'trk', i); store((t, 'gain'), 1.5); store((m, 'at'), 0); return load(t, 'frames')"),
    ("ref t = m.trk[slot(m, i)].cfg[slot(m, j)]; t.rate = 3; t.frames = slot(m, 4); return three(t.rate, m.trk[i].cfg[j].frames, k.trk[i].cfg[j].rate & 255);",
     "t = resolve(m, 'trk', slot(m, i), 'cfg', slot(m, j)); store((t, 'rate'), 3); store((t, 'frames'), slot(m, 4)); return three(load(t, 'rate'), load(m, 'trk', i, 'cfg', j, 'frames'), load(k, 'trk', i, 'cfg', j, 'rate') & 255)"),
    ("m.at = i; ref t = m.trk[m.at]; m.at = 0; ref c = t.cfg[1]; ref o = m.own[j]; let old = c.gain[2]; c = o; o.gain[2] = old; x[0] = c.gain[2]; clear(o); return touch(c) + t.frames;",
     "store((m, 'at'), i); t = resolve(m, 'trk', i); store((m, 'at'), 0); c = resolve(t, 'cfg', 1); o = resolve(m, 'own', j); old = load(c, 'gain', 2); assign((c,), (o,)); store((o, 'gain', 2), old); x.put(0, load(c, 'gain', 2)); clear(o); return fit(touch(c) + load(t, 'frames'))"),
    ("ref t = k.trk[i]; ref c = k.cfg; x[1] = t.in[j][v] + c.gain[j]; return sum(t.in[0], t.in[j][0..v]) + c.frames;", "t = resolve(k, 'trk', i); c = resolve(k, 'cfg'); x.put(1, real_F32('+', load(t, 'in', j, v), load(c, 'gain', j))); return fit(sum(view(t, 'in', 0), cut((t, 'in', j), 0, v)) + load(c, 'frames'))"),
    ("var n = 0; for q in 0..v { ref t = m.trk[q]; if t.on { continue; } ref c = t.cfg[q & 1]; c.rate = q; t.on = true; n = n + m.trk[q].cfg[q & 1].rate; } return n;",
     "n = 0\n  for q in loop(0, v):\n    t = resolve(m, 'trk', q)\n    if load(t, 'on'): continue\n    c = resolve(t, 'cfg', q & 1); store((c, 'rate'), q); store((t, 'on'), True); n = fit(n + load(m, 'trk', q, 'cfg', q & 1, 'rate'))\n  return n"),
    ("var c: Cfg[3]; ref a = c[i]; a.rate = 5; ref b2 = c[j]; b2 = a; b2.frames = 6; a = m.cfg; return three(c[0].rate & 255, c[1].rate & 255, c[2].frames & 255);",
     "c = local(STATES, 'Cfg', 3); a = resolve(c, i); store((a, 'rate'), 5); b2 = resolve(c, j); assign((b2,), (a,)); store((b2, 'frames'), 6); assign((a,), (m, 'cfg')); return three(load(c, 0, 'rate') & 255, load(c, 1, 'rate') & 255, load(c, 2, 'frames') & 255)"),
    # loops: nothing is known about a buffer field in advance, whoever writes to what it shares memory with
    ("for q in 0..len(m.mem) { m.mem[q] = m.mem[q] + k.same[q]; } return 1;", "for q in loop(0, length_of(m, 'mem')): store((m, 'mem', q), real_F32('+', load(m, 'mem', q), load(k, 'same', q)))\n  return 1"),
    ("let n = m.cfg.frames; for q in 0..n { x[q] = x[q] * 0.5 + k.out[i][j][q]; m.out[j][i][q] = x[q]; } return 1;",
     "n = load(m, 'cfg', 'frames')\n  for q in loop(0, n): x.put(q, real_F32('+', real_F32('*', x.get(q), 0.5), load(k, 'out', i, j, q))); store((m, 'out', j, i, q), x.get(q))\n  return 1"),
    ("for q in 0..v { b[q] = 1; m.items[q / 4].buf[q & 3] = q; m.tab[q & 3] = len(m.items[q / 4].buf); } return m.tab[1];", "for q in loop(0, v): b.put(q, 1); store((m, 'items', q // 4, 'buf', q & 3), q); store((m, 'tab', q & 3), length_of(m, 'items', q // 4, 'buf'))\n  return load(m, 'tab', 1)"),
    ("for q in 0..v { for w in 0..len(m.trk[q].in[j]) { x[w] = m.trk[q].in[j][w]; m.mem[w] = x[w] + f32(w + q); } } return 1;",
     "for q in loop(0, v):\n    for w in loop(0, length_of(m, 'trk', q, 'in', j)): x.put(w, load(m, 'trk', q, 'in', j, w)); store((m, 'mem', w), real_F32('+', x.get(w), f32(fit(w + q))))\n  return 1"),
    ("for q in 0..v { x[m.tab[q & 3]] = 1.0; m.tab[q & 3] = q; x[m.tab[q & 3] + 1] = f32(m.tab[1] + q); } return 1;", "for q in loop(0, v): x.put(load(m, 'tab', q & 3), 1.0); store((m, 'tab', q & 3), q); x.put(fit(load(m, 'tab', q & 3) + 1), f32(fit(load(m, 'tab', 1) + q)))\n  return 1"),
    ("for q in 0..2 { for w in len(m.tab)..v { x[w + i - 2] = f32(w); } } return 1;", "for q in range(2):\n    for w in loop(length_of(m, 'tab'), v): x.put(fit(fit(w + i) - 2), f32(w))\n  return 1"),
    ("for q in 0..v { b[q] = 1; x[len(m.mem)] = 2.0; } return 1;", "for q in loop(0, v): b.put(q, 1); x.put(length_of(m, 'mem'), 2.0)\n  return 1"),
    ("for q in 0..v { x[q] = 0.5; x[len(m.items) + len(m.tab) - q] = f32(len(k.mem) + q); } return 1;", "for q in loop(0, v): x.put(q, 0.5); x.put(fit(fit(length_of(m, 'items') + length_of(m, 'tab')) - q), f32(fit(length_of(k, 'mem') + q)))\n  return 1"),
    ("mix_add_ramp(k.out[i][j], m.trk[j].in[i], 0.5, 0.25, v, len(k.out[i][j])); mix_add_ramp(m.mem, m.out[j][i], k.trk[i].gain, 0.125, 1, m.cfg.frames); return 1;",
     "mix_add_ramp(view(k, 'out', i, j), view(m, 'trk', j, 'in', i), 0.5, 0.25, v, length_of(k, 'out', i, j)); mix_add_ramp(view(m, 'mem'), view(m, 'out', j, i), load(k, 'trk', i, 'gain'), 0.125, 1, load(m, 'cfg', 'frames')); return 1"),
]

# ---------- the outputs of BreadMix's mixer, bm_mix_io in include/breadmix/bm_mixer.h: all of them can be the same memory, or a part of it, and any can be NULL.
def io_states(Buffer):
    n = ("nframes",)
    return {
        "Coef": [("target", ("F32", ())), ("start", ("F32", ())), ("step", ("F32", ())), ("pos", ("I32", ())), ("len", ("I32", ()))],
        "Strip": [("on", ("Bool", ())), ("gain", ("Coef", (2,))), ("send", ("F32", (2,)))],
        "Io": [("frame", ("U64", ())), ("nframes", ("U32", ())), ("track_in", (Buffer("F32", False, n), (3, 2))), ("out_left", (Buffer("F32", True, n), ())), ("out_right", (Buffer("F32", True, n), ())),
               ("bus_out", (Buffer("F32", True, n), (2, 2, 2))), ("master_out", (Buffer("F32", True, n), (2, 2)))],
        "Mixer": [("trk", ("Strip", (3,))), ("block", ("U32", ())), ("msum", (Buffer("F32", True, ("block",)), (2,))), ("bsum", (Buffer("F32", True, ("block",)), (2, 2))), ("live", ("U32", ())), ("frame", ("U64", ()))],
    }


IO = """fn mix_add(d: mut F32[], s: F32[], gain: F32, n: Int) { for i in 0..n { d[i] = d[i] + s[i] * gain; } }
fn mix_add_ramp(d: mut F32[], s: F32[], start: F32, step: F32, k: Int, n: Int) { for i in 0..n { d[i] = d[i] + s[i] * (start + step * f32(k + i)); } }
fn path_add(d: mut F32[], s: F32[], c: Coef, n: Int) {
    let ramp = if c.pos >= c.len then 0 else min(n, c.len - c.pos - 1);
    if ramp > 0 { mix_add_ramp(d, s, c.start, c.step, c.pos + 1, ramp); }
    if ramp < n and c.target != 0.0 { mix_add(d[ramp..n], s[ramp..n], c.target, n - ramp); }
}
fn mix(m: mut Mixer, io: Io, n: Int) -> Int {
    for s in 0..2 { fill(m.msum[s], 0.0); for b in 0..2 { fill(m.bsum[b][s], 0.0); } }
    m.live = 0;
    for t in 0..len(m.trk) {
        ref strip = m.trk[t];
        if not strip.on { continue; }
        for s in 0..2 {
            if is_null(io.track_in[t][s]) { continue; }
            m.live = m.live * 3 + s;
            path_add(m.msum[s], io.track_in[t][s], strip.gain[s], n);
            for b in 0..2 { if strip.send[b] != 0.0 { mix_add(m.bsum[b][s], io.track_in[t][s], strip.send[b], n); } }
        }
    }
    if not is_null(io.out_left) { copy(io.out_left[0..n], m.msum[0][0..n]); }
    if not is_null(io.out_right) { copy(io.out_right[0..n], m.msum[1][0..n]); }
    for j in 0..2 { for s in 0..2 {
        if not is_null(io.master_out[j][s]) { path_add(io.master_out[j][s], m.msum[s], m.trk[j].gain[s], n); }
        for b in 0..2 { if not is_null(io.bus_out[b][j][s]) { mix_add(io.bus_out[b][j][s], m.bsum[b][s], 0.5, n); } }
    } }
    m.frame = io.frame + n;
    return m.live;
}
fn direct(m: mut Mixer, io: Io, n: Int) -> Int {
    for i in 0..n {
        io.out_left[i] = io.track_in[0][0][i] * 0.5;
        io.out_right[i] = io.out_left[i] + io.bus_out[1][0][1][i];
        m.msum[0][i] = io.out_right[i] - io.out_left[i];
    }
    return len(io.out_left) - len(m.msum[1]);
}
"""
IO_PYTHON = """
def mix_add(d, s, gain, n):
    for i in range(max(n, 0)): d.put(i, real_F32('+', d.get(i), real_F32('*', s.get(i), gain)))
def mix_add_ramp(d, s, start, step, k, n):
    for i in range(max(n, 0)): d.put(i, real_F32('+', d.get(i), real_F32('*', s.get(i), real_F32('+', start, real_F32('*', step, f32(fit(k + i)))))))
def path_add(d, s, c, n):
    ramp = 0 if load(c, 'pos') >= load(c, 'len') else min(n, fit(load(c, 'len') - load(c, 'pos') - 1))
    if ramp > 0: mix_add_ramp(d, s, load(c, 'start'), load(c, 'step'), load(c, 'pos') + 1, ramp)
    if ramp < n and load(c, 'target') != 0.0: mix_add(d.slice(ramp, n), s.slice(ramp, n), load(c, 'target'), n - ramp)
def mix(m, io, n):
    for s in range(2):
        fill(view(m, 'msum', s), 0.0)
        for b in range(2): fill(view(m, 'bsum', b, s), 0.0)
    store((m, 'live'), 0)
    for t in range(3):
        strip = resolve(m, 'trk', t)
        if not load(strip, 'on'): continue
        for s in range(2):
            if is_null(io, 'track_in', t, s): continue
            store((m, 'live'), load(m, 'live') * 3 + s)
            path_add(view(m, 'msum', s), view(io, 'track_in', t, s), resolve(strip, 'gain', s), n)
            for b in range(2):
                if load(strip, 'send', b) != 0.0: mix_add(view(m, 'bsum', b, s), view(io, 'track_in', t, s), load(strip, 'send', b), n)
    if not is_null(io, 'out_left'): copy(cut((io, 'out_left'), 0, n), cut((m, 'msum', 0), 0, n))
    if not is_null(io, 'out_right'): copy(cut((io, 'out_right'), 0, n), cut((m, 'msum', 1), 0, n))
    for j in range(2):
        for s in range(2):
            if not is_null(io, 'master_out', j, s): path_add(view(io, 'master_out', j, s), view(m, 'msum', s), resolve(m, 'trk', j, 'gain', s), n)
            for b in range(2):
                if not is_null(io, 'bus_out', b, j, s): mix_add(view(io, 'bus_out', b, j, s), view(m, 'bsum', b, s), 0.5, n)
    store((m, 'frame'), fit(load(io, 'frame') + n))
    return load(m, 'live')
def direct(m, io, n):
    for i in range(max(n, 0)):
        store((io, 'out_left', i), real_F32('*', load(io, 'track_in', 0, 0, i), 0.5))
        store((io, 'out_right', i), real_F32('+', load(io, 'out_left', i), load(io, 'bus_out', 1, 0, 1, i)))
        store((m, 'msum', 0, i), real_F32('-', load(io, 'out_right', i), load(io, 'out_left', i)))
    return length_of(io, 'out_left') - length_of(m, 'msum', 1)
"""

# In the C of a program: what must be there, and what must not.
FIELD_TEXT = ["ok_extent", "sizeof(void *)", "restrict", " == NULL;"]
TEXTS = [
    ("state S { x: F32[4] }\nfn f(s: S) -> F32 { return s.x[0]; }", []),
    ("state S { x: F32[4], c: C }\nfn f(s: mut S) -> F32 { ref t = s.c; t.y = 1; return s.x[0]; }".replace("state S", "state C { y: I32 }\nstate S"), []),
    ("state S { x: F32[] len 4 }\nfn f(s: S) -> Int { return 1; }", ["sizeof(void *)"]),
    ("state S { x: F32[] len 4 }\nfn f(s: S) -> F32 { return s.x[0]; }", ["ok_extent", "sizeof(void *)"]),
    ("state S { x: F32[] len 4 }\nfn f(s: S) -> Bool { return is_null(s.x); }", ["sizeof(void *)", " == NULL;"]),
]
