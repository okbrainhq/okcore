"""The tables of states.py: programs that are refused, those that are not, and functions with the same in Python."""

# The states and functions are above the function that is tested, whose statements start at line 5.
HEAD = """state C { x: F32, n: U8, a: F32[4], b: Bool[2] }
state T { c: C, d: C[2][3], k: I64, t: F32[2][8] } record R { x: Int }
fn g(c: C) { } fn h(c: mut C) -> Int { return 1; } fn v(c: C[]) { } fn w(c: mut C[]) { } fn q(x: mut F32[]) { } fn p(x: F32[]) { }
"""


def body(statements, end="return 1;"):
    return {"root": f"{HEAD}fn f(t: mut T, r: T, bs: mut T[], br: T[], i: Int, x: mut F32[], e: R) -> Int {{\n{statements}\n{end}\n}}"}


def state(fields):
    return {"root": f"record R {{ x: Int }} state A {{ y: U8 }}\nstate S {{ {fields} }}\nfn f(s: S) {{ }}"}


VALUE = "is a state; use a field of it, assign it to another state, or pass it to a function"
ARRAY = "is an array; use an element of it, its len, or pass it to a function"
READ_T = "'r' is T, which cannot be changed; the type of a state that can be is mut T"
FIELD = "a field of a state must be Bool, F32, F64, U8, I8, U16, I16, U32, I32, U64, I64, a state declared above, or an array of one of these, but found "
TOO_LARGE = "a state can have at most 2147483647 bytes, and with this field it would be more"

# The files, the position and the message.
ERRORS = [
    # ---------- 1. fields
    (state("x: Int"), "2:14", "a field of a state has the type of a number in memory: I64 for every Int, or a smaller one such as U8 or I32"),
    (state("x: Text"), "2:14", FIELD + "'Text'"),
    (state("x: Bytes"), "2:14", FIELD + "'Bytes'"),
    (state("x: Host"), "2:14", FIELD + "'Host'"),
    (state("x: File"), "2:14", FIELD + "'File'"),
    (state("x: R"), "2:14", FIELD + "'R'"),
    (state("x: Later"), "2:14", FIELD + "'Later'"),
    (state("x: S"), "2:14", "a state cannot contain itself"),
    (state("x: S[2]"), "2:14", "a state cannot contain itself"),
    (state("x: mut F32[]"), "2:22", "an array in a state has a size, as in F32[8]; and a buffer field"),  # these two are in field_cases.py, too
    (state("x: mut A"), "2:14", "'mut' belongs to a buffer field, such as mut F32[] len 64"),
    (state("x: F32[]"), "2:18", "an array in a state has a size, as in F32[8]"),
    (state("x: A[2][]"), "2:19", "an array in a state has a size, as in A[8]"),
    (state("n: U8, x: F32[n]"), "2:25", "a size is an Int constant, and there is no constant 'n' above"),
    (state("x: F32[0]"), "2:18", "a size must be 1 or more, but this one is 0"),
    (state("x: F32[2 - 3]"), "2:18", "a size must be 1 or more, but this one is -1"),
    (state("x: F32[1.5]"), "2:18", "a size must be Int but is F64"),
    (state("x: F32[2][2][2][2]"), "2:26", "an array has at most 3 dimensions"),
    (state("x: F32[4"), "2:20", "expected ']' but found '}'"),
    (state("x: U8, x: U8"), "2:18", "field 'x' is already declared"),
    (state("x: U8,"), "2:18", "expected a field name but found '}'"),
    (state("x: U8 y: U8"), "2:17", "expected ',' or '}' but found 'y'"),
    (state(""), "2:12", "expected a field name but found '}'"),
    (state("x U8"), "2:13", "expected ':' and a type after the field name but found 'U8'"),
    (state("let: U8"), "2:11", "expected a field name, but 'let' is a reserved word"),
    (state("x: U8[2147483648]"), "2:17", TOO_LARGE),
    (state("x: U8[65536][32768]"), "2:14", TOO_LARGE),
    (state("x: F64[2097152][2097152][2097152]"), "2:14", TOO_LARGE),
    (state("x: F64[268435455], y: U8[8]"), "2:33", TOO_LARGE),
    (state("x: U8[2147483647], y: U8"), "2:33", TOO_LARGE),
    (state("x: U8[2147483645], y: U16"), "2:33", TOO_LARGE),
    (state("y: U16, x: U8[2147483645]"), "2:22", TOO_LARGE),
    # ---------- the names of states
    ({"root": "state S { x: U8 }\nstate S { x: U8 }\nfn f() { }"}, "2:7", "state 'S' is already declared at line 1, column 7"),
    ({"root": "record S { x: Int }\nstate S { x: U8 }\nfn f() { }"}, "2:7", "state 'S' is already declared at line 1, column 8"),
    ({"root": "state S { x: U8 }\nrecord S { x: Int }\nfn f() { }"}, "2:8", "record 'S' is already declared at line 1, column 7"),
    ({"root": "const S = 1;\nstate S { x: U8 }\nfn f() { }"}, "2:7", "'S' cannot be the name of a constant and of a state"),
    ({"root": "state S { x: U8 }\nconst S = 1;\nfn f() { }"}, "2:7", "'S' cannot be the name of a constant and of a state"),
    ({"root": "state Bytes { x: U8 }\nfn f() { }"}, "1:7", "'Bytes' is a built-in type"),
    ({"root": "state Host { x: U8 }\nfn f() { }"}, "1:7", "'Host' is a built-in type"),
    ({"root": "state Bool { x: U8 }\nfn f() { }"}, "1:7", "expected a state name, but 'Bool' is a reserved word"),
    ({"root": "state S { x: U8 }"}, "1:18", "a file needs at least one function"),
    ({"root": "state S { x: U8 };\nfn f() { }"}, "1:18", "expected 'fn', 'record' or end of file but found ';'"),
    ({"root": "fn f() { }\nstate S { x: U8 }\nuse a;"}, "3:1", "'use' must come first in the file"),
    (body("let C = 1;"), "5:5", "'C' is a state; parameters, variables and loop indexes need other names"),
    (body("for T in 0..2 { }"), "5:5", "'T' is a state; parameters, variables and loop indexes need other names"),
    ({"root": "state S { x: U8 }\nfn f(S: S) { }"}, "2:6", "'S' is a state; parameters, variables and loop indexes need other names"),
    # ---------- modules
    ({"root": "use a;\nfn f(s: S) { }", "a": "use b;\nfn g(s: S) { }", "b": "state S { x: U8 }"}, "2:9", "state 'S' is in module 'b'; to name it here, add: use b;"),
    ({"root": "use a;\nfn f(s: mut S) { }", "a": "use b;\nfn g(s: S) { }", "b": "state S { x: U8 }"}, "2:13", "state 'S' is in module 'b'; to name it here, add: use b;"),
    ({"root": "use a;\nstate Q { s: S }\nfn f() { }", "a": "use b;\nfn g(s: S) { }", "b": "state S { x: U8 }"}, "2:14", "state 'S' is in module 'b'; to name it here, add: use b;"),
    ({"root": "use a;\nfn f() { var s: S; }", "a": "use b;\nfn g(s: S) { }", "b": "state S { x: U8 }"}, "2:17", "state 'S' is in module 'b'; to name it here, add: use b;"),
    ({"root": "use a;\nstate S { x: U8 }\nfn f() { }", "a": "state S { x: U8 }"}, "2:7", "state 'S' is already declared in module 'a' (DIR/a.ok:1:7); the names of states are unique in a program"),
    ({"root": "use a;\nuse b;\nfn f() { }", "a": "const S = 1;", "b": "state S { x: U8 }"}, "2:5", "'S' is a constant in module 'a' and a state in module 'b'; one file cannot use both"),
    ({"root": "use b;\nuse a;\nfn f() { }", "a": "const S = 1;", "b": "state S { x: U8 }"}, "2:5", "'S' is a state in module 'b' and a constant in module 'a'; one file cannot use both"),
    # ---------- 3. a state is no value: parameters, and nothing else
    ({"root": HEAD + "fn f(c: C) -> C { return c; }"}, "4:15", "C is a state, and a state is no value: it can be a parameter, a field of a state, or 'var NAME: C;'"),
    ({"root": HEAD + "fn f(c: C) -> mut C { return c; }"}, "4:15", "expected a type (Int, Text, Bool or a record declared above) but found 'mut'"),
    ({"root": HEAD + "record Q { c: C }\nfn f() { }"}, "4:15", "a field must be Int, Bool, F32 or F64, but found 'C'"),
    ({"root": HEAD + "const Q: C[1] = [1];\nfn f() { }"}, "4:8", "expected '=' but found ':' (only a table has a type: const NAME: F32[2] = [0.5, 1.0];)"),
    ({"root": HEAD + "host fn f(h: Host, c: C) -> C;"}, "4:29", "C is a state, and a state is no value"),
    ({"root": HEAD + "fn f(c: C[4]) { }"}, "4:11", "a parameter is a buffer of any length; write C[]"),
    ({"root": HEAD + "fn f(c: mut C[4]) { }"}, "4:15", "a parameter is a buffer of any length; write mut C[]"),
    ({"root": HEAD + "fn f(c: mut R) { }"}, "4:9", "'mut' belongs to a buffer type, such as mut F32[], or to a state"),
    ({"root": HEAD + "fn f(c: mut mut C) { }"}, "4:9", "'mut' belongs to a buffer type, such as mut F32[], or to a state"),
    ({"root": HEAD + "fn f(c: Bool[]) { }"}, "4:13", "expected ',' or ')' but found '['"),
    (body("return t.c;"), "5:8", f"'t.c' {VALUE}"),
    (body("return t.d;"), "5:8", f"'t.d' {ARRAY}"),
    (body("let z = t;"), "5:9", f"'t' {VALUE}"),
    (body("let z = t.d[1][0];"), "5:9", f"'t.d[][]' {VALUE}"),
    (body("let z = bs[0];"), "5:9", f"'bs[]' {VALUE}"),
    (body("let z = bs;"), "5:9", "'bs' is a buffer; use an element of it, its len, or pass it to a function"),
    (body("let z = t.c.a;"), "5:9", f"'t.c.a' {ARRAY}"),
    (body("let z: C = t.c;"), "5:8", "C is a state, and a state is no value"),
    (body("var z = t.c;"), "5:9", f"'t.c' {VALUE}"),
    (body("var z: C = t.c;"), "5:10", "a state has no value here: all its fields start as 0 or false; an assignment copies another one"),
    (body("let z = C { x: 1.0, n: 1 };"), "5:9", "'C' is a state, and there are no literals of states; declare one with 'var' and assign its fields"),
    (body("let z = if i == 1 then t.c else r.c;"), "5:24", f"'t.c' {VALUE}"),
    (body("let z = -t.c;"), "5:10", f"'t.c' {VALUE}"),
    (body("if t.c == r.c { }"), "5:4", f"'t.c' {VALUE}"),
    (body("if t == r { }"), "5:4", f"'t' {VALUE}"),
    (body("x[0] = t.c;"), "5:8", f"'t.c' {VALUE}"),
    (body("x[t.c] = 0.0;"), "5:3", f"'t.c' {VALUE}"),
    (body("for z in 0..t.d { }"), "5:13", f"'t.d' {ARRAY}"),
    (body("let z = R { x: t.c };"), "5:16", f"'t.c' {VALUE}"),
    # ---------- 5. paths
    (body("return t.c.q;"), "5:12", "there is no field 'q' in C { x: F32, n: U8, a: F32[4], b: Bool[2] }"),
    (body("return t.d.x;"), "5:8", "'t.d' is C[2][3]; only a record or a state has fields"),
    (body("return t.k.x;"), "5:8", "'t.k' is Int; only a record or a state has fields"),
    (body("return t.d[0].x;"), "5:8", "'t.d[]' is C[3]; only a record or a state has fields"),
    (body("return i.x;"), "5:8", "'i' is Int; only a record or a state has fields"),
    (body("return bs.k;"), "5:8", "'bs' is mut T[]; only a record or a state has fields"),
    (body("return e.x.y;"), "5:8", "'e.x' is Int; only a record or a state has fields"),
    (body("return t[0];"), "5:8", "'t' is mut T; only Bytes and Samples have elements, and buffers such as F32[]"),
    (body("return t.c[0];"), "5:8", "'t.c' is mut C; only Bytes and Samples have elements"),
    (body("return t.k[0];"), "5:8", "'t.k' is Int; only Bytes and Samples have elements"),
    (body("return t.c.a[0][1];"), "5:8", "'t.c.a[]' is F32; only Bytes and Samples have elements"),
    (body("return t.d[0.5][1].n;"), "5:12", "an index must be Int but is F64"),
    (body("return t.d[i][true].n;"), "5:15", "an index must be Int but is Bool"),
    (body("return t.c.;"), "5:12", "expected a field name after '.' but found ';'"),
    (body("return (t).k;"), "5:11", "a field can only be read from a name; give the value one with 'let' first"),
    (body("return t.k + ;"), "5:14", "expected an expression but found ';'"),
    (body("return z.k;"), "5:8", "unknown name 'z'"),
    (body("return t.c.a[0..2];"), "5:8", "a slice can only be passed to a function, for a buffer"),
    (body("p(t.t[0..2]);"), "5:3", "'t.t' has arrays as elements, and there is no slice of those; a view stays in one of them"),
    (body("p(t.t);"), "5:3", "argument 1 of p(x: F32[]) must be F32[] but is F32[2][8]"),
    (body("v(t.d);"), "5:3", "argument 1 of v(c: C[]) must be C[] but is C[2][3]"),
    # ---------- 4. what can be changed: the root says so, by every way
    (body("r.k = 1;"), "5:1", READ_T),
    (body("r.c.x = 1.0;"), "5:1", READ_T),
    (body("r.c.a[1] = 1.0;"), "5:1", READ_T),
    (body("r.d[i][2].b[0] = true;"), "5:1", READ_T),
    (body("r.c = t.c;"), "5:1", READ_T),
    (body("r = t;"), "5:1", READ_T),
    (body("br[0].k = 1;"), "5:1", "'br' is T[], which cannot be changed; the type of a buffer that can be is mut T[]"),
    (body("br[0] = t;"), "5:1", "'br' is T[], which cannot be changed; the type of a buffer that can be is mut T[]"),
    (body("drop h(r.c);"), "5:8", "argument 1 of h(c: mut C) must be mut C but is C, which cannot be changed"),
    (body("drop h(r.d[1][i]);"), "5:8", "argument 1 of h(c: mut C) must be mut C but is C, which cannot be changed"),
    (body("drop h(br[1].c);"), "5:8", "argument 1 of h(c: mut C) must be mut C but is C, which cannot be changed"),
    (body("w(r.d[1]);"), "5:3", "argument 1 of w(c: mut C[]) must be mut C[] but is C[3], which cannot be changed"),
    (body("w(r.d[1][0..2]);"), "5:3", "argument 1 of w(c: mut C[]) must be mut C[] but is C[], which cannot be changed"),
    (body("q(r.c.a);"), "5:3", "argument 1 of q(x: mut F32[]) must be mut F32[] but is F32[4], which cannot be changed"),
    (body("q(r.t[1][2..4]);"), "5:3", "argument 1 of q(x: mut F32[]) must be mut F32[] but is F32[], which cannot be changed"),
    (body("copy(r.c.a, t.c.a);"), "5:6", "argument 1 of copy(to, from) is F32[4], which cannot be changed"),
    (body("copy(r.d[1], t.d[0]);"), "5:6", "argument 1 of copy(to, from) is C[3], which cannot be changed"),
    (body("fill(r.c.a, 0.0);"), "5:6", "argument 1 of fill(buffer, value) is F32[4], which cannot be changed"),
    (body("clear(r);"), "5:7", "argument 1 of clear(state) is T, which cannot be changed"),
    (body("clear(r.d[1][1]);"), "5:7", "argument 1 of clear(state) is C, which cannot be changed"),
    (body("e.x = 1;"), "5:1", "a record never changes, so its fields cannot be assigned; make a new one with 'let'"),
    # ---------- arguments
    (body("g(t);"), "5:3", "argument 1 of g(c: C) must be C but is mut T"),
    (body("g(t.d[1]);"), "5:3", "argument 1 of g(c: C) must be C but is C[3]"),
    (body("g(i);"), "5:3", "argument 1 of g(c: C) must be C but is Int"),
    (body("g(e);"), "5:3", "argument 1 of g(c: C) must be C but is R"),
    (body("v(t.c);"), "5:3", "argument 1 of v(c: C[]) must be C[] but is mut C"),
    (body("v(bs);"), "5:3", "argument 1 of v(c: C[]) must be C[] but is mut T[]"),
    (body("q(t.c.b);"), "5:3", "argument 1 of q(x: mut F32[]) must be mut F32[] but is Bool[2]"),
    (body("return len(t);"), "5:12", "argument 1 of len(buffer) must be a Bytes or Samples parameter but is mut T"),
    (body("return min(t.c, 1);"), "5:12", "argument 1 of min(a, b) must be Int but is mut C"),
    # ---------- 9. copies, clears, assignments, and local states
    (body("t.c = r;"), "5:7", "'t.c' is a state C, but this is T"),
    (body("t.c = 5;"), "5:7", "'t.c' is a state C, but this value is Int"),
    (body("t.c = t.c.a;"), "5:7", "'t.c' is a state C, but this value is F32[4]"),
    (body("t.c = h(t.c);"), "5:7", "'t.c' is a state C, but this value is Int"),
    (body("t.c = if i == 1 then t.c else r.c;"), "5:22", f"'t.c' {VALUE}"),
    (body("t.k = r.c;"), "5:7", f"'r.c' {VALUE}"),
    (body("t.c.a = r.c.a;"), "5:1", "'t.c.a' is an array and cannot be assigned as a whole; copy(...) and fill(...) change its elements"),
    (body("t.d[1] = r.d[1];"), "5:1", "'t.d[]' is an array and cannot be assigned as a whole"),
    (body("bs = br;"), "5:1", "'bs' is a buffer and cannot be assigned as a whole; assign its elements"),
    (body("bs[0] = t.c;"), "5:9", "'bs[]' is a state T, but this is mut C"),
    (body("t.c.n = 1.5;"), "5:9", "'t.c.n' is Int, but this value is F64; trunc(...) and round_even(...) give an Int"),
    (body("t.c.a[0] = 1;"), "5:12", "an element of 't.c.a' is F32, but this value is Int"),
    (body("t.c.b[0] = 1;"), "5:12", "an element of 't.c.b' is Bool, but this value is Int"),
    (body("t.k = t.c.b[0];"), "5:7", "'t.k' is Int, but this value is Bool"),
    (body("t.d[0..1] = 1;"), "5:1", "a slice cannot be assigned; copy(...) and fill(...) change several elements"),
    (body("t.k + 1;"), "5:5", "expected '=' but found '+'"),
    (body("t.k += 1;"), "5:5", "expected '=' but found '+'"),
    (body("t.k;"), "5:4", "expected '=' but found ';'"),
    (body("clear(t.d);"), "5:7", "argument 1 of clear(state) must be a state but is C[2][3]; clear its states one by one"),
    (body("clear(t.d[0]);"), "5:7", "argument 1 of clear(state) must be a state but is C[3]; clear its states one by one"),
    (body("clear(t.c.a);"), "5:7", "argument 1 of clear(state) must be a state but is F32[4]; fill(...) stores a number in all elements"),
    (body("clear(t.k);"), "5:7", "argument 1 of clear(state) must be a state but is Int"),
    (body("clear(e);"), "5:7", "argument 1 of clear(state) must be a state but is R"),
    (body("clear(0.5);"), "5:7", "argument 1 of clear(state) must be a state but is F64"),
    (body("clear();"), "5:7", "too few arguments; the call is clear(state)"),
    (body("clear(t, r);"), "5:10", "too many arguments; the call is clear(state)"),
    (body("let z = clear(t);"), "5:9", "function 'clear' has no result; its call is a statement: clear(...);"),
    (body("drop clear(t);"), "5:6", "function 'clear' has no result to drop; write: clear(...);"),
    (body("fill(t.d[1], 0.0);"), "5:6", "argument 1 of fill(buffer, value) must be a buffer of numbers but is C[3]"),
    (body("fill(t.c.b, true);"), "5:6", "argument 1 of fill(buffer, value) must be a buffer of numbers but is Bool[2]"),
    (body("fill(t.t, 0.0);"), "5:6", "argument 1 of fill(buffer, value) must be a buffer of numbers but is F32[2][8]"),
    (body("copy(t.t, r.t);"), "5:6", "argument 1 of copy(to, from) must be a buffer of numbers but is F32[2][8]"),
    (body("copy(t.c.b, r.c.b);"), "5:6", "argument 1 of copy(to, from) must be a buffer of numbers but is Bool[2]"),
    (body("copy(t.c, r.c);"), "5:6", "argument 1 of copy(to, from) must be a buffer of numbers but is mut C"),
    (body("copy(t.d[1], br);"), "5:14", "argument 2 of copy(to, from) must be a buffer of C, like argument 1, but is T[]"),
    (body("copy(t.d[1], r.c.a);"), "5:14", "argument 2 of copy(to, from) must be a buffer of C, like argument 1, but is F32[4]"),
    (body("var z: C[3][2];"), "5:12", "an array has only one dimension"),
    (body("var z: C[];"), "5:10", "expected the size, which is an Int constant"),
    (body("var z: C[2] = t.d[0];"), "5:13", "an array has no value here"),
    (body("var z: Bool[2];"), "5:12", "expected '=' but found '['"),
    (body("var z: T[1000];"), "5:10", "the arrays of a function can have 65536 bytes, and with this one it would be more"),
    (body("var a: U8[65000]; var z: T[2]; var y: T;"), "5:28", "the arrays of a function can have 65536 bytes, and with this one it would be more"),
    ({"root": "state S { x: F32[16384], y: U8 }\nfn f() { var s: S; }"}, "2:17", "the arrays and states of a function can have 65536 bytes, and with this one it would be more"),
]

# With OKLANG_NOT_PLAIN these states count as having a handle or a C struct, which K3c and K3d add: condition K3a-1. The third kind of field, a
# buffer, exists: field_cases.py has these programs with it.
NOT_PLAIN_HEAD = """state OpaqueHandle { n: I32 }
state Outer { a: U8, o: OpaqueHandle } state Row { o: OpaqueHandle[2][2], n: I32 } state Deep { q: Row[2] } state Fine { n: I32 }
fn f(o: mut OpaqueHandle, p: OpaqueHandle, x: mut Outer, y: Outer, r: mut Row, d: mut Deep, bs: mut OpaqueHandle[], bo: mut Outer[], bd: mut Deep[], fine: mut Fine[], fr: Fine[]) {
"""
NOT_PLAIN = [(statement, at, f"a state {name} cannot be {what}: only one of numbers, Bools, and arrays and states of these can") for statement, at, name, what in [
    ("o = p;", 1, "OpaqueHandle", "copied"), ("x = y;", 1, "Outer", "copied"), ("x.o = y.o;", 1, "OpaqueHandle", "copied"), ("r.o[1][0] = o;", 1, "OpaqueHandle", "copied"), ("d.q[0] = d.q[1];", 1, "Row", "copied"), ("o = o;", 1, "OpaqueHandle", "copied"),
    ("bs[0] = bs[1];", 1, "OpaqueHandle", "copied"), ("bd[0] = d;", 1, "Deep", "copied"),
    ("clear(o);", 7, "OpaqueHandle", "cleared"), ("clear(x);", 7, "Outer", "cleared"), ("clear(d.q[1]);", 7, "Row", "cleared"), ("clear(bo[0].o);", 7, "OpaqueHandle", "cleared"),
    ("copy(bs[0..1], bs[1..2]);", 6, "OpaqueHandle", "copied"), ("copy(bo, bo);", 6, "Outer", "copied"), ("copy(bd, bd);", 6, "Deep", "copied"), ("copy(r.o[0], r.o[1]);", 6, "OpaqueHandle", "copied"), ("copy(d.q, d.q);", 6, "Row", "copied"),
    ("var z: OpaqueHandle;", 8, "OpaqueHandle", "a 'var'"), ("var z: Outer;", 8, "Outer", "a 'var'"), ("var z: Deep;", 8, "Deep", "a 'var'"), ("var z: Outer[2];", 8, "Outer", "a 'var'"),
]]
STILL_FINE = "o.n = p.n + r.o[1][1].n; x.o.n = 5; x.a = y.a; d.q[1].o[0][1].n = 1; r.n = len(r.o[1]); fine[0] = fr[1]; copy(fine, fr); clear(fine[0]); var z: Fine; z.n = 1;"

# A program and what `check` says.
VALID = [
    ("state S { x: F32 }\nfn f(s: S) -> F32 { return s.x; }", "fn f(s: S) -> F32"),
    ("state S { x: F32 }\nfn f(s: mut S, t: S[], u: mut S[]) { s.x = t[0].x; u[0] = s; }", "fn f(s: mut S, t: S[], u: mut S[])"),
    ("state S { a: U8[2], b: I8[2] }\nfn f(h: Host, s: mut S) { while s.a[0] < 5 { s.a[0] = s.a[0] + 1; } }", "fn f(h: Host, s: mut S)"),
    # the names of types: a state goes before a type of v0.8, and before that it is one
    ("state F32 { x: U8 }\nstate U8 { f: F32, g: F32[2] }\nfn f(a: F32, b: mut U8[]) -> Int { b[0].g[1].x = 1; var z: U8; z.f = a; return z.f.x; }", "fn f(a: F32, b: mut U8[]) -> Int"),
    ("state mut { x: I8 }\nfn f(a: mut, b: mut mut) -> Int { b.x = 1; return a.x; }", "fn f(a: mut, b: mut mut) -> Int"),
    ("state U8 { x: U8 }\nfn f(s: U8) -> Int { return s.x; }", "fn f(s: U8) -> Int"),
    # the new words are names everywhere, also of what they are about
    ("state state { state: U8, clear: U8[2], mut: Bool }\nfn copy(state_: mut state) -> Int { state_.state = state_.clear[1]; return state_.state; }", "fn copy(state_: mut state) -> Int"),
    ("state S { x: U8 }\nfn f(var: mut S, for: mut S, while: mut S, drop: mut S, break: mut S, clear: mut S, copy: mut S) { var.x = 1; for.x = 1; while.x = 1; drop.x = 1; break.x = 1; clear.x = 1; copy = clear; clear(clear); }",
     "fn f(var: mut S, for: mut S, while: mut S, drop: mut S, break: mut S, clear: mut S, copy: mut S)"),
    ("state S { x: U8 }\nfn clear(s: mut S) -> Int { return 1; }\nfn f(s: mut S) -> Int { return clear(s); }", "fn f(s: mut S) -> Int"),
    ("state S { x: U8 }\nrecord R { x: Int }\nfn f(s: S, r: R) -> R { return R { x: s.x + r.x }; }", "fn f(s: S, r: R) -> R"),
    ("fn f(state: Int) -> Int { return state; }\nstate S { x: U8 }", "fn f(state: Int) -> Int"),
    ("fn state(clear: Int) -> Int { return clear; }", "fn state(clear: Int) -> Int"),
    ("const N = 2;\nstate S { x: F32[N][N * 2][N + 1], b: Bool[N] }\nfn f(s: S) -> Int { return len(s.x) * 100 + len(s.x[0]) * 10 + len(s.x[1][3]) + len(s.b); }", "fn f(s: S) -> Int"),
    ("state S { x: U8 }\nhost fn h(c: Host, s: mut S, t: S[]) -> Int;\nfn f(c: Host, s: mut S) -> Int { var t: S[3]; return h(c, s, t); }", "fn f(c: Host, s: mut S) -> Int"),
    ("state S { x: U8 }\nfn f(p: Bool) -> Int { if p { var s: S; s.x = 1; return s.x; } var s: S[4]; return s[2].x; }", "fn f(p: Bool) -> Int"),
    ("state S { x: U8[2147483647] }\nfn f(s: S, i: Int) -> Int { return s.x[i]; }", "fn f(s: S, i: Int) -> Int"),
    ("state S { x: F64[1024][1024][255] }\nfn f(s: S, i: Int) -> F64 { return s.x[i][i][i]; }", "fn f(s: S, i: Int) -> F64"),
]

# ---------- what functions do. Each is written twice: in OkLang, and in Python with the rules of state_model.py. All are called with the
# same kinds of parameters: s and t are "mut S", r is "S", x is a "mut F32[]" and b a "mut U8[]"; i, j and v are Ints. In many calls
# t or r is s, and x or b is an array in s.
TWIN_STATES = """state Coef { target: F32, start: F32, step: F32, pos: I32, len: I32 }
state Track { on: Bool, n: U8, big: U64, gain: F32[4], send: Coef[2][3], tag: I8 }
state S { count: I32, a: U8[5], trk: Track[3], one: Coef, wide: I64, x: F32[12], bytes: U8[12], small: I16[4], f: Bool[3], cube: U16[2][2][2] }
"""
TWIN_HELPERS = """fn bump(s: mut S) -> Int { s.count = s.count + 1; return s.count; }
fn slot(s: mut S, k: Int) -> Int { s.wide = wrap_add(s.wide * 10, k); return k; }
fn swap(a: mut Coef, b: mut Coef) -> F32 { let old = a.target; a.target = b.target; b.target = old; a.pos = 1; b.pos = 2; return a.target; }
fn both(a: mut Track, b: Track, k: Int) -> Int { a.n = k; return b.n; }
fn first(a: mut Coef[], b: Coef[]) -> Int { a[0].len = 7; return b[len(b) - 1].len; }
fn three(a: Int, b: Int, c: Int) -> Int { return wrap_add(wrap_mul(a, 1000000), wrap_add(wrap_mul(b, 1000), c)); }
fn zero(b: mut U8[], s: mut S) -> Int { b[0] = 0; return s.a[0]; }
fn halve(c: mut Coef) -> F32 { c.target = c.target * 0.5; return c.target; }
fn turn(t: mut Track) -> Bool { t.on = not t.on; t.big = t.big ^ -1; return t.on; }
"""
TWIN_PYTHON = """
def bump(s): store((s, 'count'), fit(load(s, 'count') + 1)); return load(s, 'count')
def slot(s, k): store((s, 'wide'), wrap_add(fit(load(s, 'wide') * 10), k)); return k
def swap(a, b):
    old = load(a, 'target'); store((a, 'target'), load(b, 'target')); store((b, 'target'), old); store((a, 'pos'), 1); store((b, 'pos'), 2)
    return load(a, 'target')
def both(a, b, k): store((a, 'n'), k); return load(b, 'n')
def first(a, b): store((a, 0, 'len'), 7); return load(b, b.length - 1, 'len')
def three(a, b, c): return wrap_add(wrap_mul(a, 1000000), wrap_add(wrap_mul(b, 1000), c))
def zero(b, s): b.put(0, 0); return load(s, 'a', 0)
def halve(c): store((c, 'target'), real_F32('*', load(c, 'target'), 0.5)); return load(c, 'target')
def turn(t): store((t, 'on'), not load(t, 'on')); store((t, 'big'), -1 - load(t, 'big')); return load(t, 'on')
"""
TWINS = [
    # L22.1: a number is read when evaluation comes to it, and that value is kept
    ("return s.count + bump(s);", "return fit(load(s, 'count') + bump(s))"),
    ("return bump(s) + s.count;", "return fit(bump(s) + load(s, 'count'))"),
    ("return s.count - bump(s) * s.count;", "return fit(load(s, 'count') - fit(bump(s) * load(s, 'count')))"),
    ("return three(s.count, bump(s), s.count);", "return three(load(s, 'count'), bump(s), load(s, 'count'))"),
    ("return if s.count < bump(s) then s.count else 5;", "return load(s, 'count') if load(s, 'count') < bump(s) else 5"),
    ("return s.a[0] + zero(s.a, s);", "return fit(load(s, 'a', 0) + zero(view(s, 'a'), s))"),
    ("return s.a[0] + zero(b, s) + s.a[0];", "return fit(fit(load(s, 'a', 0) + zero(b, s)) + load(s, 'a', 0))"),
    ("return s.count + bump(t) + r.count;", "return fit(fit(load(s, 'count') + bump(t)) + load(r, 'count'))"),
    ("var n = 0; for k in s.count..bump(s) + 2 { n = n + k; s.count = 100; } return n;",
     "n, k0, k1 = 0, load(s, 'count'), None\n  k1 = fit(bump(s) + 2)\n  for k in loop(k0, k1): n = fit(n + k); store((s, 'count'), 100)\n  return n"),
    ("if s.f[1] and bump(s) > 3 and s.f[1] { return s.count; } return 0;", "return load(s, 'count') if load(s, 'f', 1) and bump(s) > 3 and load(s, 'f', 1) else 0"),
    ("s.x[0] = s.one.target - halve(s.one) + s.one.target; x[1] = min(s.x[2], halve(s.one)); return s.one.pos;",
     "store((s, 'x', 0), real_F32('+', real_F32('-', load(s, 'one', 'target'), halve(resolve(s, 'one'))), load(s, 'one', 'target'))); x.put(1, real_min(load(s, 'x', 2), halve(resolve(s, 'one')))); return load(s, 'one', 'pos')"),
    ("let was = s.trk[1].on == turn(s.trk[1]); s.f[0] = s.trk[0].on != turn(t.trk[0]); return if was then 1 else s.trk[1].big + (if turn(s.trk[1]) then 1 else 0);",
     "was = load(s, 'trk', 1, 'on') == turn(resolve(s, 'trk', 1)); store((s, 'f', 0), load(s, 'trk', 0, 'on') != turn(resolve(t, 'trk', 0))); return 1 if was else fit(load(s, 'trk', 1, 'big') + (1 if turn(resolve(s, 'trk', 1)) else 0))"),
    # L22.2: indexes from left to right, each one once, then the tests from the root on
    ("return s.trk[slot(s, i)].send[slot(s, j)][slot(s, v)].len;", "return load(s, 'trk', slot(s, i), 'send', slot(s, j), slot(s, v), 'len')"),
    ("return s.cube[slot(s, i)][slot(s, v & 1)][slot(s, j)] + len(s.trk[slot(s, j)].send[slot(s, i)]);", "return fit(load(s, 'cube', slot(s, i), slot(s, v & 1), slot(s, j)) + length_of(s, 'trk', slot(s, j), 'send', slot(s, i)))"),
    ("return three(slot(s, 1), s.a[i], slot(s, 2));", "return three(slot(s, 1), load(s, 'a', i), slot(s, 2))"),
    ("return both(s.trk[i], s.trk[j], slot(s, v & 255));", "return both(resolve(s, 'trk', i), resolve(s, 'trk', j), slot(s, v & 255))"),
    ("return first(s.trk[i].send[slot(s, 1)][slot(s, j)..slot(s, v)], s.trk[slot(s, 2)].send[0]);", "return first(cut((s, 'trk', i, 'send', slot(s, 1)), slot(s, j), slot(s, v)), view(s, 'trk', slot(s, 2), 'send', 0))"),
    # L22.3: indexes, then the value, then the test of the target, then whether the value fits
    ("s.a[slot(s, i)] = slot(s, v); return 1;", "store((s, 'a', slot(s, i)), slot(s, v)); return 1"),
    ("s.trk[slot(s, i)].send[slot(s, j)][1].pos = bump(s); return 1;", "store((s, 'trk', slot(s, i), 'send', slot(s, j), 1, 'pos'), bump(s)); return 1"),
    ("s.trk[i].n = s.a[j]; s.trk[i].tag = v; return 1;", "store((s, 'trk', i, 'n'), load(s, 'a', j)); store((s, 'trk', i, 'tag'), v); return 1"),
    ("s.count = s.count + bump(s); return s.count;", "store((s, 'count'), fit(load(s, 'count') + bump(s))); return load(s, 'count')"),
    ("s.trk[s.a[i]].n = bump(s); return s.trk[s.a[i]].n;", "store((s, 'trk', load(s, 'a', i), 'n'), bump(s)); return load(s, 'trk', load(s, 'a', i), 'n')"),
    # the same place twice, by a name, by equal indexes, and by an index that changes
    ("t.count = 5; s.count = 7; return t.count * 10 + r.count;", "store((t, 'count'), 5); store((s, 'count'), 7); return fit(fit(load(t, 'count') * 10) + load(r, 'count'))"),
    ("let y = swap(s.trk[i].send[1][j], t.trk[j].send[1][i]); s.x[0] = y; return s.trk[i].send[1][j].pos;", "y = swap(resolve(s, 'trk', i, 'send', 1, j), resolve(t, 'trk', j, 'send', 1, i)); store((s, 'x', 0), y); return load(s, 'trk', i, 'send', 1, j, 'pos')"),
    ("s.x[1] = 2.0; x[1] = 3.0; let k = s.x[1]; x[1] = 4.0; s.x[2] = k; return trunc(min(9.0, s.x[1]));",
     "store((s, 'x', 1), 2.0); x.put(1, 3.0); k = load(s, 'x', 1); x.put(1, 4.0); store((s, 'x', 2), k); return trunc(real_min(9.0, load(s, 'x', 1)))"),
    # L4.9: copies, onto itself too, with everything resolved before; and typed zeros
    ("s.trk[slot(s, i)] = t.trk[slot(s, j)]; return 1;", "assign((s, 'trk', slot(s, i)), (t, 'trk', slot(s, j))); return 1"),
    ("s = t; s = s; t.one = s.trk[i].send[1][j]; return s.count;", "assign((s,), (t,)); assign((s,), (s,)); assign((t, 'one'), (s, 'trk', i, 'send', 1, j)); return load(s, 'count')"),
    ("s.trk[i] = s.trk[i]; return s.trk[i].n;", "assign((s, 'trk', i), (s, 'trk', i)); return load(s, 'trk', i, 'n')"),
    ("clear(s.trk[slot(s, i)]); clear(s.one); return s.trk[0].n;", "clear(s, 'trk', slot(s, i)); clear(s, 'one'); return load(s, 'trk', 0, 'n')"),
    ("clear(t); return s.count;", "clear(t); return load(s, 'count')"),
    ("copy(s.trk[i].send[0], t.trk[j].send[1]); copy(s.trk[1].send[0][0..2], s.trk[1].send[0][1..3]); return 1;",
     "copy(view(s, 'trk', i, 'send', 0), view(t, 'trk', j, 'send', 1)); copy(cut((s, 'trk', 1, 'send', 0), 0, 2), cut((s, 'trk', 1, 'send', 0), 1, 3)); return 1"),
    ("copy(s.x[0..v], x[0..v]); fill(s.small, v); copy(s.bytes, b); return 1;", "copy(cut((s, 'x'), 0, v), x.slice(0, v)); fill(view(s, 'small'), v); copy(view(s, 'bytes'), b); return 1"),
    # local states: zero each time the declaration runs
    ("var n = 0; for k in 0..3 { var c: Track; n = n * 10 + c.send[1][2].pos + c.n; c.send[1][k].pos = 5; c.n = 1; n = n + c.send[1][2].pos; } return n;",
     "n = 0\n  for k in range(3):\n    c = local(STATES, 'Track'); n = fit(n * 10 + load(c, 'send', 1, 2, 'pos') + load(c, 'n')); store((c, 'send', 1, k, 'pos'), 5); store((c, 'n'), 1); n = n + load(c, 'send', 1, 2, 'pos')\n  return n"),
    ("var c: Coef[4]; c[i] = s.one; c[i].len = c[j].len + 1; s.one = c[i]; copy(s.trk[0].send[1], c[1..4]); return c[3].len;",
     "c = local(STATES, 'Coef', 4); assign((c, i), (s, 'one')); store((c, i, 'len'), fit(load(c, j, 'len') + 1)); assign((s, 'one'), (c, i)); copy(view(s, 'trk', 0, 'send', 1), c.slice(1, 4)); return load(c, 3, 'len')"),
    ("var c: S; c = r; c.count = 9; c.trk[1].big = -1; s.trk[2] = c.trk[1]; return r.count + c.count;",
     "c = local(STATES, 'S'); assign((c,), (r,)); store((c, 'count'), 9); store((c, 'trk', 1, 'big'), -1); assign((s, 'trk', 2), (c, 'trk', 1)); return fit(load(r, 'count') + load(c, 'count'))"),
    # ---------- loops: a field says nothing in advance, whoever changes it
    ("for k in 0..12 { x[k] = 1.0; s.x[s.a[1]] = 2.0; b[k] = b[k] / 2; } return 1;", "for k in loop(0, 12): x.put(k, 1.0); store((s, 'x', load(s, 'a', 1)), 2.0); b.put(k, b.get(k) // 2)\n  return 1"),
    ("for k in 0..s.count { b[k] = 1; s.count = 2; } return s.count;", "for k in loop(0, load(s, 'count')): b.put(k, 1); store((s, 'count'), 2)\n  return load(s, 'count')"),
    ("for k in 0..12 { b[k] = 3; if t.a[0] == 3 { s.x[k] = 1.0; } s.bytes[s.a[0] + 1] = k; } return 1;", "for k in loop(0, 12): b.put(k, 3); store((s, 'x', k), 1.0) if load(t, 'a', 0) == 3 else 0; store((s, 'bytes', fit(load(s, 'a', 0) + 1)), k)\n  return 1"),
    ("var n = 0; for k in 0..v { n = n + s.trk[k].n; for m in 0..3 { s.trk[k].send[1][m].len = m; } } return n;", "n = 0\n  for k in loop(0, v):\n    n = fit(n + load(s, 'trk', k, 'n'))\n    for m in range(3): store((s, 'trk', k, 'send', 1, m, 'len'), m)\n  return n"),
    ("for k in 0..v { s.x[k] = t.x[k] * r.one.target + f32(s.one.pos); } return 1;",
     "for k in loop(0, v): store((s, 'x', k), real_F32('+', real_F32('*', load(t, 'x', k), load(r, 'one', 'target')), f32(load(s, 'one', 'pos'))))\n  return 1"),
    ("for k in 0..v { s.bytes[k + 1] = t.bytes[k]; } return s.bytes[2];", "for k in loop(0, v): store((s, 'bytes', fit(k + 1)), load(t, 'bytes', k))\n  return load(s, 'bytes', 2)"),
    ("for k in 0..v { let at = s.count; x[at + 1] = x[at] + 1.0; s.count = s.count + 1; } return 1;", "for k in loop(0, v): at = load(s, 'count'); x.put(fit(at + 1), real_F32('+', x.get(at), 1.0)); store((s, 'count'), fit(load(s, 'count') + 1))\n  return 1"),
    ("for k in 0..v { x[s.count + 1] = 1.0; b[k] = 1; x[s.count + 2] = 2.0; } return 1;", "for k in loop(0, v): x.put(fit(load(s, 'count') + 1), 1.0); b.put(k, 1); x.put(fit(load(s, 'count') + 2), 2.0)\n  return 1"),
    ("for k in 0..v { s.trk[i].send[1][k / 4].pos = k; clear(s.trk[k / 4].send[0][1]); s.trk[k / 4].send[0][0] = r.one; } return 1;",
     "for k in loop(0, v): store((s, 'trk', i, 'send', 1, k // 4, 'pos'), k); clear(s, 'trk', k // 4, 'send', 0, 1); assign((s, 'trk', k // 4, 'send', 0, 0), (r, 'one'))\n  return 1"),
    ("for k in 0..v { for m in 0..s.a[2] { s.x[m] = f32(m + k); if m == 3 { s.a[2] = 0; } } } return 1;",
     "for k in loop(0, v):\n    for m in loop(0, load(s, 'a', 2)):\n      store((s, 'x', m), f32(m + k))\n      if m == 3: store((s, 'a', 2), 0)\n  return 1"),
    ("for k in 0..v { s.trk[0].gain[k & 3] = f32(s.trk[1].big); s.trk[0].big = k; drop bump(s); } return s.count;",
     "for k in loop(0, v): store((s, 'trk', 0, 'gain', k & 3), f32(load(s, 'trk', 1, 'big'))); store((s, 'trk', 0, 'big'), k); bump(s)\n  return load(s, 'count')"),
]

# In the C of a program: what must be there, and what must not.
STATE_TEXT = ["ok_st_", "stddef.h", "OK_LAYOUT", "ok_clear_", "memset", "memmove", "element or field"]
TEXTS = [
    ("fn f(x: F32[]) -> Int { return len(x); }", []),
    ("fn f(state: Int, clear: Int) -> Int { return state / clear; }", []),
    ("state S { x: F32[4] }\nfn f(x: Int) -> Int { return x; }", ["ok_st_", "stddef.h", "OK_LAYOUT"]),
    ("state S { x: F32[4] }\nfn f(s: mut S, t: S) { s = t; }", ["ok_st_", "stddef.h", "OK_LAYOUT"]),
    ("state S { x: F32[4] }\nfn f(s: mut S) { clear(s); }", ["ok_st_", "stddef.h", "OK_LAYOUT", "ok_clear_"]),
    ("state S { x: F32[4] }\nfn f(s: mut S, t: mut S[]) { copy(t[0..1], t[1..2]); }", ["ok_st_", "stddef.h", "OK_LAYOUT", "memmove", "element or field"]),
    ("state S { x: F32[4] }\nfn f(s: mut S) { fill(s.x, 0.0); }", ["ok_st_", "stddef.h", "OK_LAYOUT", "memset"]),
    ("state S { x: U8 }\nfn f(s: mut S, i: Int) { s.x = i; }", ["ok_st_", "stddef.h", "OK_LAYOUT", "element or field"]),
]
