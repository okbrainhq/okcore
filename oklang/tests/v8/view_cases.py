"""The tables of views.py: programs that are refused and those that are not, structs of C with views that are right or wrong, and functions with
the same in Python."""

F = "\nfn f() { }"
PATH = "the path of a C header is relative, with letters, digits, '_', '-', '.' and '/', and no part of it is empty or starts with '.'"
NO_HEADER = 'expected the path of a C header, such as "lib/mixer.h", but found '
WHAT = "expected 'const' or 'state' after 'extern' but found "
OWN = "names that start with ok_ or OK_ belong to the C that ok writes"
FIELD = "a field of a state must be Bool, F32, F64, U8, I8, U16, I16, U32, I32, U64, I64, Size, Char, a state declared above, or an array of one of these, but found "
OLD_FIELD = FIELD.replace("Size, Char, ", "")
BEHIND = "Void is only the type of what is behind a pointer: Void[] len 64, or len and the name of a field"
CONST = "'const' is for a field of an 'extern state', where the member of the struct in C is const"
KIND = "; the length of a buffer field is a number of type U8, I8, U16, I16, U32, I32, I64 or Size"
EXTERN = "an 'extern const' is an Int; the C compiler compares it with the constant in C"
TYPE = "expected a type (Int, Text, Bool, Bytes, Samples, File or a record declared above) but found "


def word(w):
    return f"'{w}' is a word of C, so nothing has this name there"


def taken(tag, state):
    return f"'struct {tag}' of C belongs to state '{state}' already; there is one state for it in a program"


def own(t, other):
    return f"{t} is only for parameters and for fields of states, which C declares too; use {other} here"


DECLARATIONS = [  # in the first line: (declaration, column, message)
    # include: nothing can be in the path that is no path
    ("include breadmix;", 9, NO_HEADER + "'breadmix'"), ("include;", 8, NO_HEADER + "';'"), ("include <stdio.h>;", 9, NO_HEADER + "'<'"), ('include "a.h"', "2:1", "expected ';' but found 'fn'"), ('include "a.h", "b.h";', 14, "expected ';' but found ','"),
    *((f'include "{path}";', 9, PATH) for path in ("", "/usr/include/stdio.h", "../x.h", "a/../x.h", "a//x.h", "a/", "a/.h", ".x.h", "./x.h", "a b.h", " a.h", "a.h ", r"a\\b.h", r'a.h\"\n#error x', r"a.h\n", r"a\t.h", "<stdio.h>", "a.h>", "é.h", "a%d.h", "a??/b.h", "a'b.h", "a*/b.h", "C:x.h", "a.h;", "a#b.h", "$a.h", "~/a.h")),
    # extern: what it is for, and what it is not (yet)
    ("extern fn f(a: Int) -> Int;", 8, WHAT + "'fn'"), ("extern handle h;", 8, WHAT + "'handle'"), ("extern record R { x: Int }", 8, WHAT + "'record'"), ("extern host fn f(c: Host);", 8, WHAT + "'host'"), ("extern;", 7, WHAT + "';'"), ('extern include "x.h";', 8, WHAT + "'include'"),
    ("extern const X;", 15, "expected '=' but found ';'"), ("extern const X = 0.5;", 18, EXTERN), ("extern const X = -1e3;", 18, EXTERN), ('extern const X = "a";', 18, EXTERN), ("const Y = 0.5; extern const X = Y;", 33, "a float constant is one literal"),
    ("extern const X: U8[2] = [1, 2];", 15, "expected '=' but found ':'"), ("extern const X = 1 / 0;", 20, "division by zero in a constant"), ("extern const X = Y;", 18, "unknown name 'Y'"), ("extern const X = true;", 18, "a constant is an Int, a Text or a float literal, but this value is Bool"),
    ("extern const X = 1; const X = 2;", 27, "constant 'X' is already declared at line 1, column 14"), ("extern const X = 1; extern const X = 1;", 34, "constant 'X' is already declared at line 1, column 14"), ("extern const X = 1; extern state X { a: U8 }", 34, "'X' cannot be the name of a constant and of a state"),
    ("extern const ok_x = 1;", 14, OWN), ("extern const OK_OK = 0;", 14, OWN), ("extern const int = 1;", 14, word("int")), ("extern const sizeof = 1;", 14, word("sizeof")),
    # extern state
    ("extern state S { }", 18, "expected a field name but found '}'"), ("extern state S { a: Int }", 21, "a field of a state has the type of a number in memory: I64 for every Int, or a smaller one such as U8 or I32"),
    ("extern state S { a: Void }", 21, BEHIND), ("extern state S { a: Void[4] }", 21, BEHIND), ("extern state S { a: mut Void }", 21, BEHIND), ("extern state S { a: Text }", 21, FIELD + "'Text'"), ("extern state S { a: Bytes }", 21, FIELD + "'Bytes'"), ("extern state S { a: T }", 21, FIELD + "'T'"),
    ("extern state S { a: S }", 21, "a state cannot contain itself"), ("extern state S { a: S[] len 4 }", 21, "a state cannot contain itself"), ("extern state S { a: U8, a: U8 }", 25, "field 'a' is already declared"), ("extern state S { a.b: U8 }", 19, "expected ':'"), ("extern state S { a at b: U8 }", 20, "expected ':'"),
    ("extern state S { int: U8 }", 18, word("int")), ("extern state S { then: U8 }", 18, "expected a field name, but 'then' is a reserved word"), ("extern state struct { a: U8 }", 14, word("struct")), ("extern state S as T { a: U8 }", 16, "expected '{' but found 'as'"),
    ("extern state ok_st_T { a: U8 }", 14, OWN), ("extern state ok_host { a: U8 }", 14, OWN), ("extern state OK_T { a: U8 }", 14, OWN), ("extern state Host { a: U8 }", 14, "'Host' is a built-in type"),
    ("extern state S { a: U8 } extern state S { a: U8 }", 39, "state 'S' is already declared at line 1, column 14"), ("state S { a: U8 } extern state S { a: U8 }", 32, "state 'S' is already declared at line 1, column 7"),
    # state NAME as TAG
    ("state S as { a: U8 }", 12, "expected the name of a struct in C but found '{'"), ('state S as "T" { a: U8 }', 12, "expected the name of a struct in C but found a Text literal"), ("state S as T a: U8 }", 14, "expected '{' but found 'a'"), ("state S as struct T { a: U8 }", 12, word("struct")),
    ("state S as int { a: U8 }", 12, word("int")), ("state S as ok_host { a: U8 }", 12, OWN), ("state S as ok_st_R { a: U8 }", 12, OWN), ("state S as T { a: U8, while: U8 }", 23, word("while")), ("state S as T { bool: U8 }", 16, word("bool")),
    ("extern state T { a: U8 } state S as T { a: U8 }", 37, taken("T", "T")), ("state S as T { a: U8 } state R as T { a: U8 }", 35, taken("T", "S")), ("state S as T { a: U8 } extern state T { a: U8 }", 37, taken("T", "S")),
    # const is for a member that C has
    ("state S as T { a: const U8 }", 19, CONST), ("extern const N = 1; state S { a: const U8 }", 34, CONST), ("state S { a: const U8 }", 14, OLD_FIELD + "'const'"), ("extern state S { a: const mut U8 }", 27, "'mut' belongs to a buffer field"), ("extern state S { a: mut const U8[] len 4 }", 25, FIELD + "'const'"),
    ("extern state S { a: const const U8 }", 27, FIELD + "'const'"), ("extern state S { a: const }", 21, FIELD + "'const'"), ("extern state S { a: const Int }", 27, "a field of a state has the type of a number in memory"),
    # once, after the ':' and before 'mut', which only a buffer field has
    ("extern state S { a: mut const F32 }", 25, FIELD + "'const'"), ("extern state S { a: const mut const U8[] len 4 }", 31, FIELD + "'const'"), ("extern state S { a: mut mut U8[] len 4 }", 25, FIELD + "'mut'"), ("extern state S { a: const const mut U8[] len 4 }", 27, FIELD + "'const'"),
    *((f"extern state V {{ x: U8 }} extern state S {{ a: {c}mut {t} }}", 46 + len(c), "'mut' belongs to a buffer field") for c in ("", "const ") for t in ("U8", "F32[4]", "Size", "Char[4]", "Bool", "V", "V[2][3]")),
    ("extern state S { const a: U8 }", 18, word("const")), ("extern state S { a: U8 const }", 24, "expected ',' or '}' but found 'const'"), ("extern state S { a: U8 const[4] }", 24, "expected ',' or '}' but found 'const'"), ("extern state S { a: U8[const 4] }", 24, "a size is an Int constant, and there is no constant 'const' above"),
    ("extern state S { a: U8[] const len 4 }", 24, "says its length: U8[] len 64"), ("extern state S { a: U8[const] len 4 }", 24, "a size is an Int constant, and there is no constant 'const' above"), ("extern state S { a: U8[] len const 4 }", 36, "expected ',' or '}' but found '4'"), ("extern state S { a: U8[] len const n, n: U8 }", 36, "expected ',' or '}' but found 'n'"),
    # and nowhere else
    *((f"extern state V {{ x: U8 }} state S{tag} {{ a: const {t} }}", 39 + len(tag), CONST) for tag in ("", " as T") for t in ("V", "F32[4]", "F32[] len 4", "mut F32[] len 4", "Size")),
    ("extern state const S { a: U8 }", 14, word("const")), ("extern const state S { a: U8 }", 20, "expected '=' but found 'S'"), ("extern state V { x: U8 } state S as const T { a: U8 }", 37, word("const")), ("extern const const N = 1;", 14, word("const")), ("extern const N: const I32 = 1;", 15, "expected '=' but found ':'"),
    ("extern state V { x: U8 } record R { a: const Int }", 40, "a field must be Int, Bool, F32 or F64, but found 'const'"), ("extern state V { x: U8 } const T: const F32[2] = [1.0, 2.0];", 33, "expected '=' but found ':'"), ("extern state V { x: U8 } const T: F32[2] const = [1.0, 2.0];", 42, "expected '=' but found 'const'"),
    ("extern state V { x: U8 } host fn g(h: Host, v: const V);", 48, TYPE + "'const'"), ("extern state V { x: U8 } host fn g(h: Host, v: mut const V);", 48, "'mut' belongs to a buffer type"), ("extern state V { x: U8 } host fn g(h: Host) -> const Int;", 48, "but found 'const'"),
    # lengths
    *((f"extern state S {{ a: F32[] len n, n: {t} }}", 31, f"'n' is {t}{KIND}") for t in ("U64", "Char", "Bool", "F64", "Size[2]")), ("extern state S { a: F32[] len m, n: Size }", 31, "there is no field 'm' in state S, and no such constant above"),
    ("extern state S { a: Void[] }", 26, "says its length: Void[] len 64, or len and the name of a field"), ("extern state S { b: Bool[] len 4 }", 21, "a buffer has numbers or states as elements, and no Bool"), ("extern state S { a: Char[] len 0 }", 32, "the length of a buffer field must be 1 or more"),
    # the types of C are for C
    *((f'include "a.h"; const T: {t}[2] = [1, 2];', 25, own(t, o)) for t, o in (("Char", "U8"), ("Size", "I64"), ("Void", "U8"))), ('include "a.h"; record R { a: Size }', 30, "a field must be Int, Bool, F32 or F64, but found 'Size'"),
    # and without an include, an extern or an 'as' above nobody knows them: the messages are those of older versions
    ("state S { a: Size }", 14, OLD_FIELD + "'Size'"), ("state S { a: Char[4] }", 14, OLD_FIELD + "'Char'"), ('state S { a: Void[] len 4 } include "a.h";', 14, OLD_FIELD + "'Void'"), ("state S { a: F32[] len n, n: U64 }", 24, KIND.replace(", I64 or Size", " or I64")),
    ("fn g(a: Char[]) { }", 9, TYPE + "'Char'"), ('fn g(a: Size[]) { } include "a.h";', 9, TYPE + "'Size'"),
    ('include "a.h"; use b;', 16, "'use' must come first in the file"),
]
FUNCTIONS = [  # below an include: (function, column, message)
    *((f"fn f(a: const {t}) {{ }}", 9, TYPE + "'const'") for t in ("Int", "F32[]", "mut F32[]", "Void[]", "Char[]", "Host", "Text")), ("fn f(a: mut const F32[]) { }", 9, "'mut' belongs to a buffer type"), ("fn f(const a: Int) { }", 12, "expected ':'"), ("fn f() -> const Int { return 1; }", 11, "but found 'const'"),
    ("fn f() { let x: const Int = 1; }", 17, "but found 'const'"), ("fn f() { var x: const F32 = 1.0; }", 17, "but found 'const'"), ("fn f() { var x: const F32[4]; }", 17, "but found 'const'"), ("fn f() { const x = 1; }", 10, "expected 'let', 'var', 'if', 'for', 'return' or an assignment"),
    ("fn f(a: Size) { }", 9, "Size is only the type of an element, as in Size[]; a value of it is an Int"), ("fn f(a: Char) { }", 9, "Char is only the type of an element"), ("fn f(a: Void) { }", 9, "Void is only the type of what is behind a pointer, as in Void[]"), ("fn f(a: mut Size) { }", 9, "'mut' belongs to a buffer type"),
    ("fn f() -> Size { return 1; }", 11, "Size is only the type of an element"), ("fn f() -> Char[] { return 1; }", 11, "only a parameter can have type Char[]"), ("fn f(a: Char[4]) { }", 14, "a parameter is a buffer of any length; write Char[]"),
    ("fn f(a: Void[]) -> Int { return a[0]; }", 33, "'a' is Void[], which has no elements here; pass it to a function as a U8[]"), ("fn f(a: mut Void[]) { a[0] = 1; }", 23, "'a' is mut Void[], which has no elements here"),
    ("fn f(a: mut Void[], b: Void[]) { copy(a, b); }", 39, "must be a buffer of numbers but is mut Void[]"), ("fn f(a: mut Void[]) { fill(a, 0); }", 28, "must be a buffer of numbers but is mut Void[]"), ("fn f(a: mut Char[], b: U8[]) { copy(a, b); }", 40, "must be a buffer of Char, like argument 1, but is U8[]"), ("fn f(a: mut U8[], b: Char[]) { copy(a, b); }", 40, "must be a buffer of U8, like argument 1, but is Char[]"),
    ("fn f() { var x: Char[4]; }", 17, own("Char", "U8")), ("fn f() { var x: Size[4]; }", 17, own("Size", "I64")), ("fn f() { var x: Void[4]; }", 17, own("Void", "U8")), ("fn f() { let x: Char = 1; }", 17, "Char is only the type of an element"),
    ("fn f(a: Char[]) { a[0] = 1; }", 19, "'a' is Char[], which cannot be changed; the type of a buffer that can be is mut Char[]"),
]

# Which arguments a Void[] or a Char[] takes, and who takes these: condition K3c-2. Below BYTES_HEAD, in a function with one of each.
BYTES_HEAD = """include "a.h"; state P { x: F32, a: U8[4] } extern state X { a: U8 } state H { p: mut F32[2][] len 4, n: U8 }
fn void(x: Void[]) { } fn voidm(x: mut Void[]) { } fn char(x: Char[]) { } fn charm(x: mut Char[]) { } fn u8(x: U8[]) { } fn u8m(x: mut U8[]) { } fn bytesm(x: Bytes) { } fn i8(x: I8[]) { } fn f32(x: F32[]) { } fn size(x: Size[]) { } fn u64(x: U64[]) { }
extern state V { name: Char[4], ro: const Char[4], v: mut Void[] len n, vr: Void[] len n, n: Size, f: F32[2][3], on: Bool[4], in: X, xs: X[2], ps: mut P[] len 2, sz: Size[2], q: P }
"""
BYTES_FUNCTION = "fn t(m: mut V, r: V, h: mut H, ps: mut P[], xs: mut X[], a: U8[], am: mut U8[], i: I8[], w: mut I16[], d: mut F64[], z: mut Size[], u: U64[], v: Void[], vm: mut Void[], c: Char[], cm: mut Char[], s: Text) { "
TAKEN = [f"{g}({x});" for g in ("void", "char") for x in ("a", "am", "a[1..2]", "i", "w", "d", "z", "u", "v", "vm", "v[1..2]", "c", "cm", "bytes(s)", "m.name", "m.ro", "m.v", "m.v[0..1]", "m.vr", "m.f[1]", "m.f[1][0..2]", "m.sz", "h.p[1]", "r.name")] \
    + [f"{g}({x});" for g in ("voidm", "charm") for x in ("am", "w", "d", "z", "vm", "cm", "m.name", "m.v", "r.v", "m.f[0]", "m.sz", "h.p[1]", "am[1..2]")] \
    + [f"{g}({x});" for g in ("u8",) for x in ("v", "vm", "c", "cm", "m.name", "r.ro", "m.v", "m.vr", "m.v[1..2]")] + [f"{g}({x});" for g in ("u8m", "bytesm") for x in ("vm", "cm", "m.name", "r.v", "m.v[0..1]")] \
    + ['drop text_is(m.name, "a");', "drop text_len(m.vr);", "copy(cm, c);", "copy(m.name, r.ro);", "fill(m.name, 200);", "fill(cm, 1);", "copy(z, m.sz);", "fill(z, 7);", "drop len(v);", "drop is_null(m.v);"]
NOT_TAKEN = [(f"{g}({x});", len(g) + 2, f"argument 1 of {g}(x: {t}[]) must be {t}[] but is {got}") for g, t in (("void", "Void"), ("char", "Char"))
             for x, got in (("ps", "mut P[]"), ("xs", "mut X[]"), ("m.xs", "X[2]"), ("m.ps", "mut P[]"), ("m.in", "mut X"), ("m.q", "mut P"), ("m.on", "Bool[4]"), ("h.p", "mut F32[2][]"), ("m.f", "F32[2][3]"), ("s", "Text"), ("m.n", "Int"), ("1", "Int"))] \
    + [(f"{g}({x});", len(g) + 2, f"must be mut {t}[] but is {got}, which cannot be changed") for g, t in (("voidm", "Void"), ("charm", "Char")) for x, got in (("a", "U8[]"), ("i", "I8[]"), ("v", "Void[]"), ("c", "Char[]"), ("m.ro", "Char[4]"), ("m.vr", "Void[]"), ("r.name", "Char[4]"), ("bytes(s)", "U8[]"))] \
    + [("u8m(v);", 5, "must be mut U8[] but is Void[], which cannot be changed"), ("bytesm(c);", 8, "must be Bytes but is Char[], which cannot be changed"), ("u8m(m.ro);", 5, "must be mut U8[] but is Char[4], which cannot be changed: 'm.ro' is const in C"),
       ("i8(c);", 4, "must be I8[] but is Char[]"), ("i8(v);", 4, "must be I8[] but is Void[]"), ("f32(m.v);", 5, "must be F32[] but is mut Void[]"), ("size(u);", 6, "must be Size[] but is U64[]"), ("u64(z);", 5, "must be U64[] but is mut Size[]"), ("u8(i);", 4, "must be U8[] but is I8[]"), ("u8(w);", 4, "must be U8[] but is mut I16[]"),
       ("copy(m.v, m.vr);", 6, "must be a buffer of numbers but is mut Void[]"), ("copy(am, m.name);", 10, "must be a buffer of U8, like argument 1, but is Char[4]"), ("copy(ps, xs);", 10, "must be a buffer of P, like argument 1, but is mut X[]")]

# ---------- every way to change what only C changes: a length, a const member, what is around them; and what is no plain state

PROTECTED_HEAD = """include "a.h"; state P { k: I32, z: F32[4] } extern state In { frames: I32, k: I32 } extern state V { cfg: In, mem: mut F32[] len size, size: Size, out: F32[2][] len cfg.frames, rate: const U32, row: const F32[4], deep: const F32[2][3], ci: const In, cis: const In[2], cp: const P, cps: const P[2], ptr: const mut F32[] len 4, k: I32, p: P, c: const Char[4], flag: const Bool }
state N { i: In, k: I32 } state M as t_m { n: N, ns: N[2], v: V, vs: V[2], sub: In, mem: mut Void[] len sub.frames, items: mut V[] len 3 } fn setf(x: mut F32[]) { } fn seti(x: mut In) { } fn setp(x: mut P) { } fn setv(x: mut Void[]) { } fn setps(x: mut P[]) { } fn setis(x: mut In[]) { }
host fn away(h: Host, x: mut F32[], p: mut P, i: mut In);
"""
PROTECTED_FUNCTION = "fn f(h: Host, m: mut M, v: mut V, r: V, o: In, x: F32[], pr: P, i: Int) {\n"


def length(name):
    return f": '{name}' is the length of a buffer field, or has it in it, and only the C program changes that"


def const(name):
    return f": '{name}' is const in C"


PROTECTED = [  # (statement, column, message)
    ("v.size = 1;", 1, "'v.size' cannot be changed" + length("v.size")), ("v.cfg.frames = 1;", 1, "'v.cfg.frames' cannot be changed" + length("v.cfg")), ("v.cfg.k = 1;", 1, "'v.cfg.k' cannot be changed" + length("v.cfg")), ("m.sub.k = 1;", 1, "'m.sub.k' cannot be changed" + length("m.sub")),
    ("seti(v.cfg);", 6, "must be mut In but is In, which cannot be changed" + length("v.cfg")), ("seti(m.sub);", 6, "must be mut In but is In, which cannot be changed" + length("m.sub")), ("m.v.size = 1;", 1, "'m.v.size' cannot be changed" + length("m.v.size")), ("m.vs[i].cfg.k = 1;", 1, "'m.vs[].cfg.k' cannot be changed" + length("m.vs[].cfg")), ("m.items[i].size = 1;", 1, "'m.items[].size' cannot be changed" + length("m.items[].size")),
    ("ref c = v.cfg; c.k = 1;", 16, "'c.k' cannot be changed" + length("v.cfg")), ("ref w = m.vs[1]; w.size = 1;", 18, "'w.size' cannot be changed" + length("w.size")), ("away(h, v.mem, v.p, v.cfg);", 21, "must be mut In but is In, which cannot be changed" + length("v.cfg")),
    ("v.rate = 1;", 1, "'v.rate' cannot be changed" + const("v.rate")), ("v.flag = true;", 1, "'v.flag' cannot be changed" + const("v.flag")), ("v.row[1] = 1.0;", 1, "'v.row[]' cannot be changed" + const("v.row")), ("v.deep[1][2] = 1.0;", 1, "'v.deep[][]' cannot be changed" + const("v.deep")), ("v.c[0] = 1;", 1, "'v.c[]' cannot be changed" + const("v.c")),
    ("v.ci.k = 1;", 1, "'v.ci.k' cannot be changed" + const("v.ci")), ("v.cis[1].k = 1;", 1, "'v.cis[].k' cannot be changed" + const("v.cis")), ("v.cp.k = 1;", 1, "'v.cp.k' cannot be changed" + const("v.cp")), ("v.cp.z[1] = 1.0;", 1, "'v.cp.z[]' cannot be changed" + const("v.cp")), ("v.cps[1].k = 1;", 1, "'v.cps[].k' cannot be changed" + const("v.cps")),
    ("v.cp = pr;", 1, "'v.cp' cannot be changed" + const("v.cp")), ("v.cps[0] = v.p;", 1, "'v.cps[]' cannot be changed" + const("v.cps")), ("clear(v.cp);", 7, "which cannot be changed" + const("v.cp")), ("clear(v.cps[1]);", 7, "which cannot be changed" + const("v.cps")), ("setp(v.cp);", 6, "which cannot be changed" + const("v.cp")), ("setps(v.cps);", 7, "which cannot be changed" + const("v.cps")),
    ("setf(v.row);", 6, "which cannot be changed" + const("v.row")), ("setf(v.row[0..2]);", 6, "which cannot be changed" + const("v.row")), ("setf(v.deep[1]);", 6, "which cannot be changed" + const("v.deep")), ("setf(v.cp.z);", 6, "which cannot be changed" + const("v.cp")), ("setv(v.row);", 6, "which cannot be changed" + const("v.row")), ("setv(v.c);", 6, "which cannot be changed" + const("v.c")),
    ("seti(v.ci);", 6, "which cannot be changed" + const("v.ci")), ("setis(v.cis);", 7, "which cannot be changed" + const("v.cis")), ("copy(v.row, x);", 6, "which cannot be changed" + const("v.row")), ("copy(v.cps, v.cps);", 6, "which cannot be changed" + const("v.cps")), ("fill(v.row, 0.0);", 6, "which cannot be changed" + const("v.row")), ("fill(v.deep[0][1..2], 0.0);", 6, "which cannot be changed" + const("v.deep")),
    ("ref q = v.cp; q.k = 1;", 15, "'q.k' cannot be changed" + const("v.cp")), ("ref q = v.cps[i]; clear(q);", 25, "which cannot be changed" + const("v.cps")), ("ref q = m.vs[i].ci; seti(q);", 26, "which cannot be changed" + const("m.vs[].ci")), ("away(h, v.row, v.p, m.sub);", 9, "which cannot be changed" + const("v.row")), ("away(h, v.mem, v.cp, m.sub);", 16, "which cannot be changed" + const("v.cp")),
    ("v.ptr = x;", 1, "'v.ptr' is a buffer field: only the C program sets the pointer and the length"), ("v.mem = x;", 1, "only the C program sets the pointer and the length"), ("m.mem = x;", 1, "only the C program sets the pointer and the length"),
    # a view of which nothing can be changed: through a read-only parameter
    ("r.k = 1;", 1, "'r' is V, which cannot be changed"), ("setp(r.p);", 6, "must be mut P but is P, which cannot be changed"), ("r.p.z[0] = 1.0;", 1, "'r' is V, which cannot be changed"),
]
# Every way to a const member, and all that would change what is in it. The word is the only reason: without it all this is fine.
MEMBERS = [("n", "U32"), ("big", "U64"), ("s", "Size"), ("c", "Char"), ("b", "Bool"), ("g", "F64"), ("row", "F32[4]"), ("deep", "F32[2][3]"), ("cube", "F32[2][3][4]"), ("name", "Char[4]"), ("sizes", "Size[2]"), ("flags", "Bool[3]"), ("in", "In"), ("ins", "In[2]"), ("p", "P"), ("ps", "P[2]")]


def routes_head(inner, around):
    """The two arguments are 'const ' or empty: for each member of V, and for a whole V0, in which nothing is const, in a K."""
    fields = lambda word: ", ".join(f"{name}: {word}{t}" for name, t in MEMBERS)
    return f"""state Q {{ u: U8[3], w: F64 }} state P {{ k: I32, z: F32[4], q: Q, qs: Q[2] }} extern state In {{ k: I32, u: U8[3], q: Q }}
extern state V {{ {fields(inner)} }} extern state V0 {{ {fields("")} }} extern state O {{ v: V, vs: V[2] }} extern state K {{ v: {around}V0, vs: {around}V0[2] }}
state M {{ v: V, vs: V[2], o: O, items: mut V[] len 3, k: K, ks: K[2] }}
fn f32s(x: mut F32[]) {{ }} fn u8s(x: mut U8[]) {{ }} fn chars(x: mut Char[]) {{ }} fn voids(x: mut Void[]) {{ }} fn sizes(x: mut Size[]) {{ }} fn in(x: mut In) {{ }} fn ins(x: mut In[]) {{ }} fn p(x: mut P) {{ }} fn ps(x: mut P[]) {{ }} fn q(x: mut Q) {{ }} fn qs(x: mut Q[]) {{ }} fn v0(x: mut V0) {{ }} fn v0s(x: mut V0[]) {{ }}
host fn c_f32s(h: Host, x: mut F32[]); host fn c_voids(h: Host, x: mut Void[]); host fn c_chars(h: Host, x: mut Char[]); host fn c_sizes(h: Host, x: mut Size[]); host fn c_in(h: Host, x: mut In); host fn c_ps(h: Host, x: mut P[]); host fn c_q(h: Host, x: mut Q); host fn c_v0(h: Host, x: mut V0);
fn f(h: Host, m: mut M, v: mut V, vs: mut V[], r: M, k: mut K, x: F32[], y: U8[], z: Size[], t: Char[], pr: P, prs: P[], i: Int) {{
"""


ROOTS = [("", "v"), ("", "vs[i]"), ("", "m.v"), ("", "m.vs[i]"), ("", "m.o.v"), ("", "m.o.vs[1]"), ("", "m.items[i]"), ("", "r.items[i]"), ("ref a = m.vs[i]; ", "a"), ("ref a = m.o; ", "a.vs[i]")]
ROOTS_AROUND = [("", "k.v"), ("", "k.vs[i]"), ("", "m.k.v"), ("", "m.ks[i].vs[1]"), ("ref a = k.v; ", "a"), ("ref a = m.ks[1]; ", "a.vs[i]"), ("ref a = m.ks[i]; ref e = a.vs[1]; ", "e")]
ROUTES = [  # @ is a V
    "@.n = 1;", "@.big = i;", "@.s = 1;", "@.c = 1;", "@.b = true;", "@.g = 1.0;", "@.row[i] = 1.0;", "@.deep[1][i] = 1.0;", "@.cube[1][i][2] = 1.0;", "@.name[0] = 1;", "@.sizes[i] = 1;", "@.flags[i] = false;",
    "fill(@.row, 0.0);", "fill(@.row[1..i], 0.0);", "fill(@.deep[i], 0.0);", "fill(@.cube[1][i][0..2], 0.0);", "fill(@.name, 0);", "fill(@.sizes[0..1], 0);", "copy(@.row, x);", "copy(@.row[0..2], @.row[2..4]);", "copy(@.cube[i][0], x);", "copy(@.name, t);", "copy(@.sizes, z);",
    "f32s(@.row);", "f32s(@.row[0..i]);", "f32s(@.deep[1]);", "f32s(@.cube[i][1][1..2]);", "chars(@.name);", "chars(@.name[1..2]);", "chars(@.row);", "u8s(@.name);", "voids(@.row);", "voids(@.name);", "voids(@.sizes);", "voids(@.deep[0][0..1]);", "sizes(@.sizes);",
    "c_f32s(h, @.row);", "c_f32s(h, @.cube[0][i]);", "c_voids(h, @.deep[i]);", "c_chars(h, @.name[0..2]);", "c_sizes(h, @.sizes);", "c_in(h, @.in);", "c_ps(h, @.ps);", "c_ps(h, @.ps[0..1]);", "c_q(h, @.p.q);", "c_q(h, @.ins[i].q);",
    "@.in.k = 1;", "@.in.u[i] = 1;", "@.in.q.w = 1.0;", "@.ins[i].k = 1;", "@.ins[1].q.u[2] = 1;", "in(@.in);", "in(@.ins[i]);", "ins(@.ins);", "ins(@.ins[1..2]);", "q(@.in.q);", "fill(@.in.u, 0);", "u8s(@.ins[i].q.u);", "voids(@.in.q.u[0..1]);",
    "@.p = pr;", "@.p = @.ps[1];", "@.p.k = 1;", "@.p.z[i] = 1.0;", "@.p.q = pr.q;", "@.p.q.w = 1.0;", "@.p.qs[i] = pr.q;", "@.p.qs[i].u[2] = 1;", "@.ps[i] = pr;", "@.ps[1].qs[0].w = 1.0;", "clear(@.p);", "clear(@.p.q);", "clear(@.p.qs[1]);", "clear(@.ps[i]);", "clear(@.in.q);",
    "p(@.p);", "p(@.ps[i]);", "ps(@.ps);", "ps(@.ps[0..1]);", "q(@.p.q);", "qs(@.ps[1].qs);", "copy(@.ps, prs);", "copy(@.ps[0..1], @.ps[1..2]);", "copy(@.p.qs, pr.qs);", "fill(@.p.z, 0.0);", "fill(@.p.qs[1].u[0..2], 0);", "f32s(@.ps[1].z);", "u8s(@.p.q.u);", "copy(@.p.z, x);",
    "ref e1 = @.p; e1.k = 1;", "ref e1 = @.p; e1 = pr;", "ref e1 = @.ps[i]; clear(e1);", "ref e1 = @.p; p(e1);", "ref e1 = @.p; fill(e1.z, 0.0);", "ref e1 = @.p; copy(e1.qs, pr.qs);", "ref e1 = @.p; f32s(e1.z[1..2]);", "ref e1 = @.p; ref e2 = e1.qs[i]; e2.u[0] = 1;", "ref e1 = @.ps[1]; ref e2 = e1.q; c_q(h, e2);", "ref e1 = @.in; e1.k = 1;", "ref e1 = @.ins[i]; in(e1);", "ref e1 = @.ins[i]; ref e2 = e1.q; clear(e2);",
]
ROUTES_AROUND = ["v0(@);", "c_v0(h, @);"]  # these are for a const V0 only: a V can be passed as 'mut', and its members stay const there
VIEW = "it is a view, and its struct in C can have more in it"
PLAIN = ": only one of numbers, Bools, and arrays and states of these can"
NOT_PLAIN = [  # condition K3a-1, with a C struct
    ("v = r;", 1, f"a state V cannot be copied: {VIEW}"), ("v = v;", 1, f"a state V cannot be copied: {VIEW}"), ("m.v = r;", 1, f"a state V cannot be copied: {VIEW}"), ("m.vs[1] = r;", 1, f"a state V cannot be copied: {VIEW}"), ("clear(v);", 7, f"a state V cannot be cleared: {VIEW}"), ("clear(m.v);", 7, f"a state V cannot be cleared: {VIEW}"), ("clear(m.vs[0]);", 7, f"a state V cannot be cleared: {VIEW}"),
    ("copy(m.vs, m.vs);", 6, f"a state V cannot be copied: {VIEW}"), ("copy(m.items, m.vs);", 6, f"a state V cannot be copied: {VIEW}"), ("copy(m.items[0..1], m.items[1..2]);", 6, f"a state V cannot be copied: {VIEW}"), ("var q: V;", 8, f"a state V cannot be a 'var': {VIEW}"), ("var q: V[2];", 8, f"a state V cannot be a 'var': {VIEW}"), ("var q: In;", 8, f"a state In cannot be a 'var': {VIEW}"),
    ("m.n = m.ns[0];", 1, f"a state N cannot be copied{PLAIN}"), ("clear(m.n);", 7, f"a state N cannot be cleared{PLAIN}"), ("copy(m.ns, m.ns);", 6, f"a state N cannot be copied{PLAIN}"), ("var q: N;", 8, f"a state N cannot be a 'var'{PLAIN}"), ("var q: N[2];", 8, f"a state N cannot be a 'var'{PLAIN}"),  # there is nothing but a view in it
    ("m = m;", 1, f"a state M cannot be copied{PLAIN}"), ("clear(m);", 7, f"a state M cannot be cleared{PLAIN}"), ("var q: M;", 8, f"a state M cannot be a 'var'{PLAIN}"), ("var q: M[2];", 8, f"a state M cannot be a 'var'{PLAIN}"),
]
STILL_FINE = "v.k = 1; v.p.k = 2; v.p = pr; v.p = v.cp; clear(v.p); setp(v.p); copy(v.p.z, x); copy(v.p.z, v.row); fill(v.p.z, 1.0); v.mem[0] = 1.0; v.ptr[1] = 2.0; r.mem[0] = 1.0; r.ptr[i] = 3.0; m.vs[i].p.k = 3; m.items[i].k = 4; setv(m.mem); setf(v.ptr); var q: P; q = v.cp; q = v.cps[1]; ref w = m.vs[1].p; w.k = 1; ref u = v.ci; drop is_null(v.ptr);"

VALID = [  # and what 'check' prints
    ("fn include(extern: Int, as: Int) -> Int { let include = extern + as; var Size = include; Size = 1; return Size; }", "fn include(extern: Int, as: Int) -> Int"),
    ("record Size { Char: Int } record Void { x: Bool }\nextern const E = 3;\nfn f(Char: Size, v: Void) -> Size { return Char; }", "fn f(Char: Size, v: Void) -> Size"),
    ("state include { extern: U8, as: I32, const: F32 }\nfn as(state: mut include) { state.as = 1; state.const = 2.0; }", "fn as(state: mut include)"),
    ("state Char { x: U8 }\nextern const X = 0 - 1;\nfn f(c: Char, d: Char[]) -> Int { return c.x + d[X + 1].x; }", "fn f(c: Char, d: Char[]) -> Int"),
    ("extern const A = 0x10; extern const B = A * 2; extern const C = -9223372036854775808; extern const D = 0x7FFFFFFFFFFFFFFF;\nstate S { x: U8[A][B] }\nfn f(s: S) -> Int { return s.x[A - 1][B - 1] + (if C < D then A else B); }", "fn f(s: S) -> Int"),
    ("state S as S_c { a: Size[2], b: Char, c: Bool }\nfn f(s: mut S) { var t: S; t.a[1] = s.a[0]; t.b = s.b; s = t; clear(t); }", "fn f(s: mut S)"),
    ("state S as other { x: U8, y: S2[2] }\nfn f(s: S) { }".replace("state S", "state S2 { x: U8 }\nstate S"), "fn f(s: S)"),
    ('include "stddef.h"; include "stddef.h";\ninclude "stdint.h";\nfn f(x: mut Size[], c: Char[]) -> Int { x[0] = len(c); return x[0]; }', "fn f(x: mut Size[], c: Char[]) -> Int"),
    ('include "stdint.h";\nextern const INT8_MAX = 127; extern const INT64_MIN = -9223372036854775808; extern const UINT64_MAX = -1; extern const UINT32_MAX = 4294967295;\nfn f() -> Int { return INT8_MAX; }', "fn f() -> Int"),
]

# ---------- structs of C, and views of them. (the header, the view, None if the view is right and else what a C compiler says, whether C++ sees it, too)
T = "struct t { "
OTHER, UNALIGNED, SHARED = "has another type than in OkLang", "is not aligned", "shares memory with another field of the view"
TYPEDEFS = "typedef const uint32_t cu32; typedef const float crow[4]; typedef float row[4]; typedef const struct in cin; typedef float *const fixed; typedef const char *name; "  # a const that the struct does not show
VIEWS = [
    (T + "uint8_t a; int8_t b; uint16_t c; int16_t d; uint32_t e; int32_t f; uint64_t g; int64_t h; float i; double j; bool k; size_t l; char m; };", "m: Char, l: Size, a: U8, b: I8, c: U16, d: I16, e: U32, f: I32, g: U64, h: I64, i: F32, j: F64, k: Bool", None, 0),
    (T + "char pad; double x; char more[3]; int32_t y; volatile int v; _Atomic int w; unsigned b : 3; struct { int q; } u; void (*f)(void); };", "y: I32, x: F64", None, None),
    ("typedef float smp; typedef struct in in; " + T + "in one; in many[3][2]; smp row[4][8]; };", "row: F32[4][8], many: in[3][2], one: in", None, 0),
    ("enum e { E0, E1 = 7 }; enum n { N0 = -1, N1 }; " + T + "enum e a; enum n b; };", "a: U32, b: I32", None, 0),
    (T + "const uint32_t a; const float b[4]; const struct in c; const struct in d[2]; float *const e; const char *const f; const float *const g[2]; };", "a: const U32, b: const F32[4], c: const in, d: const in[2], e: const mut F32[] len 4, f: const Char[] len 4, g: const F32[2][] len 4", None, 0),
    (T + "float *a; const float *b; void *c; const void *d; char *e; const char *f; struct in *g; const struct in *h; float *i[2][3]; const float *j[64][2]; size_t *k; size_t n; };", "a: mut F32[] len n, b: F32[] len n, c: mut Void[] len n, d: Void[] len n, e: mut Char[] len n, f: Char[] len n, g: mut in[] len n, h: in[] len n, i: mut F32[2][3][] len n, j: F32[64][2][] len n, k: mut Size[] len n, n: Size", None, 0),
    (T + "float *a; void *c; char *e; struct in *g; float *i[2][3]; };", "a: F32[] len 4, c: Void[] len 4, e: Char[] len 4, g: in[] len 4, i: F32[2][3][] len 4", None, 0),  # read-only in the view alone
    (T + "_Alignas(32) uint8_t a[3]; _Alignas(16) float x; };", "a: U8[3], x: F32", None, None),
    (T + "uint8_t a; struct { uint16_t b; }; };", "a: U8, b: U16", None, 0),  # what the compilers accept today, and a view must not do: condition K3c-1
    (T + "uint32_t a; union { float f; uint32_t u; }; };", "a: U32, u: U32", None, 0),  # the same: one member of a union without a name
    (T + "uint32_t a; union { float f; uint32_t u; } v; };", "a: U32", None, 0),
    (T + "uint32_t a; float flex[]; };", "a: U32", None, 0),
    ("#pragma pack(push, 1)\nstruct t { uint8_t a; uint8_t b[3]; };\n#pragma pack(pop)\n", "a: U8, b: U8[3]", None, 0),  # nothing in it is not aligned
    # numbers of another type
    *((T + f"{c} a; }};", f"a: {t}", OTHER, cpp) for c, t, cpp in (("uint32_t", "I32", 0), ("int32_t", "U32", 0), ("uint32_t", "U64", 1), ("uint64_t", "U32", 1), ("uint16_t", "U8", 1), ("uint8_t", "Char", 0), ("char", "U8", 0), ("char", "I8", 0), ("signed char", "Char", 0), ("bool", "U8", 0), ("uint8_t", "Bool", 0),
                                                                   ("float", "F64", 1), ("double", "F32", 1), ("float", "U32", 0), ("uint32_t", "F32", 0), ("size_t", "I64", 0), ("int64_t", "Size", 0), ("ptrdiff_t", "Size", 0), ("uint32_t", "Size", 1), ("long double", "F64", 1), ("void *", "Size", 0), ("void *", "U64", 0), ("struct in", "U32", 1), ("uint32_t", "in", 1))),
    (("enum e { E0, E1 = 7 }; ") + T + "enum e a; };", "a: I32", OTHER, 0), ("enum n { N0 = -1, N1 }; " + T + "enum n a; };", "a: U32", OTHER, 0), ("enum e { E0, E1 = 7 }; " + T + "enum e a; };", "a: U8", OTHER, 1),
    # arrays
    (T + "float a[8]; };", "a: F32[7]", OTHER, 1), (T + "float a[8]; };", "a: F32[9]", OTHER, 1), (T + "float a[8]; };", "a: F32", OTHER, 1), (T + "float a; };", "a: F32[1]", OTHER, 0), (T + "float a[8][2]; };", "a: F32[2][8]", OTHER, 0), (T + "float a[8][2]; };", "a: F32[16]", OTHER, 0), (T + "float a[16]; };", "a: F32[8][2]", OTHER, 0), (T + "float a[2][2][2]; };", "a: F32[2][4]", OTHER, 0),
    (T + "uint32_t n; float a[]; };", "a: F32[8]", "incomplete type", 1), (T + "uint32_t n; float a[][2]; };", "a: F32[8][2]", "incomplete type", 1), (T + "uint32_t n; float a[]; };", "n: U32, a: F32[1]", "incomplete type", 1), (T + "uint32_t n; float a[0]; };", "a: F32[1]", OTHER, 1), (T + "uint32_t n; float *a; };", "a: F32[2]", OTHER, 0),
    # qualifiers
    (T + "const uint32_t a; };", "a: U32", OTHER, 0), (T + "uint32_t a; };", "a: const U32", OTHER, 0), (T + "const float a[4]; };", "a: F32[4]", OTHER, 0), (T + "float a[4]; };", "a: const F32[4]", OTHER, 0), (T + "const struct in a; };", "a: in", OTHER, 0), (T + "const struct in a[2]; };", "a: in[2]", OTHER, 0), (T + "float *const a; };", "a: mut F32[] len 4", OTHER, 0), (T + "float *a; };", "a: const mut F32[] len 4", OTHER, 0), (T + "const float *a; };", "a: const F32[] len 4", OTHER, 0),
    (T + "volatile uint32_t a; };", "a: U32", OTHER, 0), (T + "const volatile uint32_t a; };", "a: const U32", OTHER, 0), (T + "volatile float a[4]; };", "a: F32[4]", OTHER, 0), (T + "_Atomic uint32_t a; };", "a: U32", OTHER, None), (T + "_Atomic uint32_t a[4]; };", "a: U32[4]", OTHER, None), (T + "_Atomic(float *) a; };", "a: mut F32[] len 4", OTHER, None), (T + "float *restrict a; };", "a: mut F32[] len 4", OTHER, None),
    (T + "const _Atomic uint32_t a; };", "a: const U32", OTHER, None), (T + "const _Atomic uint32_t a; };", "a: U32", OTHER, None), (T + "const volatile float a[2][3]; };", "a: const F32[2][3]", OTHER, 0), (T + "float *const volatile a; };", "a: const mut F32[] len 4", OTHER, 0), (T + "float *const restrict a; };", "a: const mut F32[] len 4", OTHER, None),
    (T + "const unsigned a : 32; };", "a: const U32", "bit-field", 1), (T + "const unsigned a : 3, b : 5; };", "a: const U8", "bit-field", 1), (T + "const bool a : 1; };", "a: const Bool", "bit-field", 1), (T + "const uint32_t n; const float a[]; };", "a: const F32[8]", "incomplete type", 1), (T + "union { const float f; const uint32_t u; }; };", "f: const F32, u: const U32", SHARED, 1),
    (TYPEDEFS + T + "cu32 a; crow b; const row c; crow d[2]; cin e; cin f[2]; fixed g; fixed h[2]; const name i; name j; };", "a: const U32, b: const F32[4], c: const F32[4], d: const F32[2][4], e: const in, f: const in[2], g: const mut F32[] len 4, h: const mut F32[2][] len 4, i: const Char[] len 4, j: Char[] len 4", None, 0),
    *((TYPEDEFS + T + f"{c} a; }};", f"a: {t}", OTHER, 0) for c, t in (("cu32", "U32"), ("crow", "F32[4]"), ("const row", "F32[4]"), ("cin", "in"), ("fixed", "mut F32[] len 4"), ("const name", "Char[] len 4"), ("name", "const Char[] len 4"), ("row", "const F32[4]"))),
    # pointers
    (T + "const float *a; };", "a: mut F32[] len 4", OTHER, 0), (T + "const void *a; };", "a: mut Void[] len 4", OTHER, 0), (T + "double *a; };", "a: F32[] len 4", OTHER, 0), (T + "volatile float *a; };", "a: F32[] len 4", OTHER, 0), (T + "float **a; };", "a: F32[] len 4", OTHER, 0), (T + "float (*a)[4]; };", "a: F32[] len 4", OTHER, 0), (T + "void (*a)(void); };", "a: mut Void[] len 4", OTHER, 0), (T + "void *a; };", "a: mut U8[] len 4", OTHER, 0), (T + "void *a; };", "a: Char[] len 4", OTHER, 0), (T + "uint8_t *a; };", "a: mut Void[] len 4", OTHER, 0),
    (T + "char *a; };", "a: U8[] len 4", OTHER, 0), (T + "float *a[2]; };", "a: F32[] len 4", OTHER, 1), (T + "float *a; };", "a: F32[2][] len 4", OTHER, 1), (T + "float *a[2][3]; };", "a: F32[3][2][] len 4", OTHER, 0), (T + "float *a[2]; const float *b[2]; };", "a: F32[2][] len 4, b: mut F32[2][] len 4", OTHER, 0), (T + "struct in *a; };", "a: mut F32[] len 4", OTHER, 0), (T + "_Atomic float *a; };", "a: F32[] len 4", OTHER, None), (T + "uint64_t *a; };", "a: mut I64[] len 4", OTHER, 0),
    # what has no address, or no place of its own
    (T + "unsigned a : 32; };", "a: U32", "bit-field", 1), (T + "unsigned a : 3, b : 5; };", "b: U8", "bit-field", 1), (T + "union { float f; uint32_t u; } v; };", "v: U32", OTHER, 0), (T + "union { float f; uint32_t u; } v; };", "f: F32", "no member named", 1),
    (T + "union { float f; uint32_t u; }; };", "f: F32, u: U32", SHARED, 1), (T + "uint8_t x; union { uint16_t a[4]; struct { uint16_t b, c; }; }; };", "x: U8, a: U16[4], c: U16", SHARED, 1), (T + "union { void *p; size_t n; }; };", "p: Void[] len n, n: Size", SHARED, 1), (T + "union { uint8_t a[9]; struct { uint32_t b; uint32_t c; }; }; };", "c: U32, b: U32, a: U8[9]", SHARED, 1),
    # packed structs
    ("struct __attribute__((packed)) t { uint32_t a; };", "a: U32", UNALIGNED, 1), ("struct __attribute__((packed)) t { uint8_t a; uint32_t b; };", "a: U8, b: U32", UNALIGNED, 1), ("struct __attribute__((packed)) t { uint8_t p[8]; float *b; };", "b: F32[] len 4", UNALIGNED, 1), ("struct __attribute__((packed, aligned(4))) t { uint8_t a; uint32_t b; };", "b: U32", UNALIGNED, 1), ("struct __attribute__((packed, aligned(2))) t { uint32_t a; uint16_t b; };", "a: U32", UNALIGNED, 1),
    ("#pragma pack(push, 2)\nstruct t { uint16_t a; uint32_t b; };\n#pragma pack(pop)\n", "b: U32", UNALIGNED, 1), ("#pragma pack(push, 1)\nstruct t { struct in b; };\n#pragma pack(pop)\n", "b: in", UNALIGNED, 1), ("struct t { uint8_t a; __attribute__((packed)) uint32_t b; };", "b: U32", UNALIGNED, 1),
    # no such struct
    (T + "uint32_t a; };", "b: U32", "no member named", 1), ("struct t;", "a: U32", "incomplete type", 1), ("union t { uint32_t a; };", "a: U32", "defined as wrong kind of tag|use of 't' with tag type", 1), ("typedef struct { uint32_t a; } t;", "a: U32", "incomplete type", 1), ("struct s { uint32_t a; };", "a: U32", "incomplete type", 1),
]
CONSTANTS = [  # the same for constants
    ("#define X 64", "64", None, 0), ("#define X 64u", "64", None, 0), ("#define X (1 << 6)", "0x40", None, 0), ("#define X UINT64_MAX", "-1", None, 0), ("#define X UINT64_C(0x8000000000000001)", "-9223372036854775807", None, 0), ("#define X INT64_MIN", "-9223372036854775808", None, 0), ("enum { X = -13 };", "-13", None, 0), ("#define X 'a'", "97", None, 0), ("#define X sizeof(int32_t)", "4", None, 0), ("#define X 0xFFFFFFFFu", "4294967295", None, 0),
    ("#define X 64", "63", "X is not 63 in C", 1), ("#define X 0xFFFFFFFFu", "-1", "X is not -1 in C", 1), ("#define X 4294967360", "64", "X is not 64 in C", 1), ("#define X -1", "4294967295", "X is not 4294967295 in C", 1), ("#define X UINT64_MAX", "9223372036854775807", "X is not 9223372036854775807 in C", 1), ("enum { X = -13 };", "13", "X is not 13 in C", 1),
    ("#define X 0.5", "0", "X is not 0 in C", 0), ("#define X 2.0f", "2", "X is not 2 in C", 0), ("#define X 1e3L", "1000", "X is not 1000 in C", 0), ("", "1", "undeclared|not declared", 1), ("int X(void);", "1", "error", 1), ('#define X "a"', "1", "error", 1), ("static int X;", "0", "constant", 1), ("#define X ((void *)0)", "0", "error", None),
]
# What depends on the target: (header, view, the targets of views.py that refuse it)
TARGETS = [
    (T + "size_t n; };", "n: U64", {"32", "macos", "short"}), (T + "size_t n; };", "n: U32", {"64", "macos"}), (T + "size_t n; };", "n: Size", set()), (T + "uint64_t n; };", "n: U64", set()), (T + "unsigned long long n; };", "n: U64", {"64"}), (T + "unsigned long n; };", "n: U64", {"macos", "32", "short"}),
    (T + "void *p; size_t n; double d; int64_t i; float *q[3]; };", "q: F32[3][] len n, i: I64, d: F64, n: Size, p: mut Void[] len n", set()), ("enum e { E0, E1 = 7 }; " + T + "enum e a; };", "a: U32", {"short"}), ("enum e { E0, E1 = 7 }; " + T + "enum e a; };", "a: U8", {"64", "macos", "32"}), (T + "char c; const char *s; };", "c: Char, s: Char[] len 4", set()),
    ("struct __attribute__((packed)) t { uint8_t p[8]; void *a; };", "a: Void[] len 4", {"64", "macos", "32", "short"}),
]
IN_HEADER = "#include <stdbool.h>\n#include <stddef.h>\n#include <stdint.h>\nstruct in { float v[2]; uint8_t k; };\n"
IN_VIEW = "extern state in { k: U8 }\n"

# ---------- functions that are written twice. The struct V has more members than its view, in another order; W is one that the program defines.


def twin_states(States, Buffer):
    s = States()
    s.fields.update({
        "Plain": [("a", ("Size", ())), ("t", ("Char", (3,))), ("x", ("F32", ()))],
        "In": [("skip", ("I16", ())), ("k", ("I32", ())), ("gap", ("U8", (3,))), ("c", ("Char", ())), ("z", ("Size", ())), ("b", ("Bool", ())), ("end", ("U8", ()))],
        "V": [("h0", ("U8", ())), ("name", ("Char", (8,))), ("h1", ("F64", ())), ("n", ("Size", ())), ("mem", (Buffer("F32", True, ("n",)), ())), ("h2", ("Size", (2,))), ("in", ("In", (2,))), ("rate", ("U32", ())), ("row", ("F32", (2, 3))), ("frames", ("U64", ())),
              ("txt", (Buffer("Char", True, ("tn",)), ())), ("tn", ("I32", ())), ("h3", ("Char", ())), ("raw", (Buffer("Void", True, ("rn",)), (2,))), ("rn", ("Size", ())), ("sizes", ("Size", (3,))), ("ptrs", (Buffer("Size", True, 3), ())), ("nodes", (Buffer("In", True, 2), ())), ("cin", ("In", ())), ("ro", (Buffer("U8", False, ("cin", "z")), ())), ("h4", ("I64", ()))],
        "W": [("cfg", ("In", ())), ("p", ("Plain", ())), ("m", ("V", (2,))), ("own", (Buffer("Void", True, ("cfg", "z")), ())), ("log", ("I64", ())), ("used", ("Bool", (2,))), ("ps", ("Plain", (2,)))]})
    s.view.update({"In": ["z", "k", "c", "b"], "V": ["frames", "name", "mem", "n", "in", "row", "rate", "tn", "txt", "rn", "raw", "sizes", "ptrs", "nodes", "ro", "cin"]})
    s.const["V"] = {"rate", "row", "cin"}
    s.loose = {("V", "ro")}
    s.tag["W"] = "t_w"
    return s


TWIN_HELPERS = """fn slot(m: mut W, k: Int) -> Int { m.log = wrap_add(m.log * 10, k); return k; }
fn total(x: U8[]) -> Int { var n = 0; for i in 0..len(x) { n = wrap_add(wrap_mul(n, 3), x[i]); } return n; }
fn bytes_total(x: Void[]) -> Int { return total(x); }
fn chars_total(x: Char[]) -> Int { return wrap_add(total(x), len(x)); }
fn turn(x: mut U8[], i: Int) { x[i] = x[i] ^ 129; }
fn turn_bytes(x: mut Void[], i: Int) { turn(x, i); }
fn turn_chars(x: mut Char[], i: Int) { x[i] = x[i] ^ 129; }
fn grow(v: mut V) -> Int { v.in[0].z = v.in[0].z + 1; v.in[0].c = 200; return 1; }
fn name_is(v: V, t: Text) -> Bool { return text_is(v.name, t); }
fn most(s: Size[]) -> Int { var n = 0; for i in 0..len(s) { n = max(n, s[i]); } return n; }
fn put_sizes(s: mut Size[], v: Int) { for i in 0..len(s) { s[i] = v - i; } }
fn upper(c: mut Char[]) { for i in 0..len(c) { if c[i] >= 97 and c[i] <= 122 { c[i] = c[i] - 32; } } }
fn shift(c: mut Char[], s: mut Size[], n: Int) { for i in 0..n { c[i] = c[i + 1]; } for i in 0..n { s[i] = s[i + 1] + s[i]; } }
fn blend(d: mut F32[], s: F32[], g: F32) { for i in 0..min(len(d), len(s)) { d[i] = d[i] * 0.5 + s[i] * g; } }
"""
TWIN_PYTHON = """
def slot(m, k): store((m, 'log'), wrap_add(fit(load(m, 'log') * 10), k)); return k
def total(x):
    n = 0
    for i in range(x.length): n = wrap_add(wrap_mul(n, 3), x.get(i))
    return n
def bytes_total(x): return total(bytes_of(x))
def chars_total(x): return wrap_add(total(bytes_of(x)), bytes_of(x).length)
def turn(x, i): x.put(i, x.get(i) ^ 129)
def turn_bytes(x, i): turn(bytes_of(x), i)
def grow(v): store((v, 'in', 0, 'z'), fit(load(v, 'in', 0, 'z') + 1)); store((v, 'in', 0, 'c'), 200); return 1
def is_text(x, t):
    n = x.text_len()
    return bytes(x.get(i) for i in range(n)) == t.encode()
def most(s):
    n = 0
    for i in range(s.length): n = max(n, s.get(i))
    return n
def put_sizes(s, v):
    for i in range(s.length): s.put(i, fit(v - i))
def upper(c):
    for i in range(c.length):
        if 97 <= c.get(i) <= 122: c.put(i, c.get(i) - 32)
def shift(c, s, n):
    for i in range(n): c.put(i, c.get(i + 1))
    for i in range(n): s.put(i, fit(s.get(i + 1) + s.get(i)))
def blend(d, s, g):
    for i in range(min(d.length, s.length)): d.put(i, real_F32('+', real_F32('*', d.get(i), 0.5), real_F32('*', s.get(i), g)))
"""
TWINS = [  # (w: mut W, m: mut V, k: V, x: mut F32[], b: mut U8[], i, j, v)
    # reads of every type; a Size that is no Int stops the function where it is read
    ("return wrap_add(m.frames, m.rate) ^ m.in[i].k;", "return wrap_add(load(m, 'frames'), load(m, 'rate')) ^ load(m, 'in', i, 'k')"),
    ("return m.in[i].z;", "return load(m, 'in', i, 'z')"),
    ("return m.n - m.rn;", "return fit(load(m, 'n') - load(m, 'rn'))"),
    ("return m.sizes[i] + slot(w, 3) + m.sizes[j];", "a = load(m, 'sizes', i); s = fit(a + slot(w, 3)); return fit(s + load(m, 'sizes', j))"),
    ("m.name[i] = v; return m.sizes[j];", "store((m, 'name', i), v); return load(m, 'sizes', j)"),
    ("return m.name[i] * 256 + m.in[j].c;", "a = load(m, 'name', i) * 256; return a + load(m, 'in', j, 'c')"),
    ("return (if m.in[i].b then 1 else 2) + (if m.row[i][j] > 0.5 then 10 else 20);", "a = 1 if load(m, 'in', i, 'b') else 2; return a + (10 if load(m, 'row', i, j) > 0.5 else 20)"),
    ("return m.cin.k + m.cin.c;", "return fit(load(m, 'cin', 'k') + load(m, 'cin', 'c'))"),
    # stores
    ("m.in[i].z = v; m.sizes[j] = v - 1; return 0;", "store((m, 'in', i, 'z'), v); store((m, 'sizes', j), fit(v - 1)); return 0"),
    ("m.in[i].c = v; m.name[j] = m.in[i].c + 1; return m.name[j];", "store((m, 'in', i, 'c'), v); store((m, 'name', j), load(m, 'in', i, 'c') + 1); return load(m, 'name', j)"),
    ("m.frames = v; m.in[i].k = v; m.in[j].b = v > 3; return m.frames;", "store((m, 'frames'), v); store((m, 'in', i, 'k'), v); store((m, 'in', j, 'b'), v > 3); return load(m, 'frames')"),
    ("m.sizes[slot(w, i)] = slot(w, v); return 1;", "a = slot(w, i); b = slot(w, v); store((m, 'sizes', a), b); return 1"),
    ("m.sizes[0] = -1; return 1;", "store((m, 'sizes', 0), -1); return 1"),
    ("m.sizes[i] = v & 0xFFFFFFFF; m.sizes[j] = v & 0xFFFF; return m.sizes[i] + m.sizes[j];", "store((m, 'sizes', i), v & 0xFFFFFFFF); store((m, 'sizes', j), v & 0xFFFF); return load(m, 'sizes', i) + load(m, 'sizes', j)"),
    # the order: a value that has been read stays
    ("return m.in[0].z + grow(m) + m.in[0].c;", "a = load(m, 'in', 0, 'z'); s = fit(a + grow(m)); return fit(s + load(m, 'in', 0, 'c'))"),
    ("return k.in[0].c + grow(m) + k.in[0].c;", "a = load(k, 'in', 0, 'c'); s = a + grow(m); return s + load(k, 'in', 0, 'c')"),
    # buffer fields: a Size as their length, also one in a state inside, with and without a pointer
    ("m.mem[i] = m.mem[j] + 1.0; return len(m.mem);", "a = real_F32('+', load(m, 'mem', j), 1.0); store((m, 'mem', i), a); return length_of(m, 'mem')"),
    ("k.mem[i] = 2.5; return if is_null(k.mem) then 7 else len(k.mem);", "store((k, 'mem', i), 2.5); return 7 if is_null(k, 'mem') else length_of(k, 'mem')"),
    ("if is_null(m.mem) { return len(m.mem) - 1; } return len(m.mem) + m.n;", "return -1 if is_null(m, 'mem') else fit(length_of(m, 'mem') + load(m, 'n'))"),
    ("return m.ro[i] + len(m.ro) * 1000;", "a = load(m, 'ro', i); return fit(a + fit(length_of(m, 'ro') * 1000))"),
    ("m.txt[i] = v; return m.txt[j] + len(m.txt) * 1000;", "store((m, 'txt', i), v); return load(m, 'txt', j) + length_of(m, 'txt') * 1000"),
    ("m.ptrs[i] = v; return m.ptrs[j];", "store((m, 'ptrs', i), v); return load(m, 'ptrs', j)"),
    ("m.nodes[i].z = m.nodes[j].k; return m.nodes[i].c;", "a = load(m, 'nodes', j, 'k'); store((m, 'nodes', i, 'z'), a); return load(m, 'nodes', i, 'c')"),
    ("return len(m.raw[i]) + len(m.raw) * 1000 + (if is_null(m.raw[j]) then 100000 else 0);", "a = fit(length_of(m, 'raw', i) + 2000); return fit(a + (100000 if is_null(m, 'raw', j) else 0))"),
    ("return len(m.raw[1][i..j]);", "return cut((m, 'raw', 1), i, j).length"),
    ("fill(m.mem[i..j], 0.5); copy(x[0..len(m.mem[i..j])], m.mem[i..j]); return 1;", "a = cut((m, 'mem'), i, j)\n  for q in range(a.length): a.put(q, 0.5)\n  n = cut((m, 'mem'), i, j).length; copy(x.slice(0, n), cut((m, 'mem'), i, j)); return 1"),
    # chars and bytes as a U8[], a Char[] and a Void[]
    ("turn(m.name, i); return total(m.name) + total(m.name[2..5]);", "turn(view(m, 'name'), i); return fit(total(view(m, 'name')) + total(cut((m, 'name'), 2, 5)))"),
    ("turn(m.txt, i); turn(k.txt[1..len(k.txt)], j); return total(m.txt);", "turn(view(m, 'txt'), i); n = length_of(k, 'txt'); turn(cut((k, 'txt'), 1, n), j); return total(view(m, 'txt'))"),
    ("turn(m.raw[i], j); return total(k.raw[1]);", "turn(view(m, 'raw', i), j); return total(view(k, 'raw', 1))"),
    ("turn_bytes(w.own, i); return bytes_total(w.own) ^ chars_total(w.own[0..j]);", "turn_bytes(view(w, 'own'), i); a = bytes_total(view(w, 'own')); return a ^ chars_total(cut((w, 'own'), 0, j))"),
    ("turn_bytes(m.sizes, v); return chars_total(m.sizes[1..3]);", "turn_bytes(view(m, 'sizes'), v); return chars_total(cut((m, 'sizes'), 1, 3))"),
    ("turn_chars(m.ptrs, v); return m.ptrs[0];", "turn_bytes(view(m, 'ptrs'), v); return load(m, 'ptrs', 0)"),
    ("turn_bytes(x[i..j], v); turn_bytes(b, v); return bytes_total(m.name) ^ bytes_total(b[i..j]);", "turn_bytes(x.slice(i, j), v); turn_bytes(b, v); a = bytes_total(view(m, 'name')); return a ^ bytes_total(b.slice(i, j))"),
    ("return bytes_total(m.row[i]) ^ chars_total(m.row[1][0..j]);", "a = bytes_total(view(m, 'row', i)); return a ^ chars_total(cut((m, 'row', 1), 0, j))"),
    ("return chars_total(m.mem) ^ bytes_total(m.txt);", "a = chars_total(view(m, 'mem')); return a ^ bytes_total(view(m, 'txt'))"),
    ("m.name[0] = 72; m.name[1] = 105; m.name[2] = v; return (if name_is(m, \"Hi\") then 1 else 2) + text_len(m.name);", "store((m, 'name', 0), 72); store((m, 'name', 1), 105); store((m, 'name', 2), v); a = 1 if is_text(view(m, 'name'), 'Hi') else 2; return a + view(m, 'name').text_len()"),
    ("fill(m.name, v); copy(m.name[0..3], w.ps[i].t); return total(m.name);", "a = view(m, 'name'); a.stored(v)\n  for q in range(8): a.put(q, v)\n  c = cut((m, 'name'), 0, 3); copy(c, view(w, 'ps', i, 't')); return total(view(m, 'name'))"),
    ("fill(m.txt, 0); fill(m.sizes[i..3], v); return 1;", "a = view(m, 'txt')\n  for q in range(a.length): a.put(q, 0)\n  a = cut((m, 'sizes'), i, 3); a.stored(v)\n  for q in range(a.length): a.put(q, v)\n  return 1"),
    ("upper(m.name); upper(m.txt); return total(m.name) ^ total(m.txt);", "upper(view(m, 'name')); upper(view(m, 'txt')); a = total(view(m, 'name')); return a ^ total(view(m, 'txt'))"),
    # a buffer of Size, and loops over one
    ("put_sizes(m.sizes, v); return most(m.sizes);", "put_sizes(view(m, 'sizes'), v); return most(view(m, 'sizes'))"),
    ("put_sizes(m.ptrs[i..j], v); return most(m.ptrs) + most(m.sizes[0..1]);", "put_sizes(cut((m, 'ptrs'), i, j), v); a = most(view(m, 'ptrs')); return fit(a + most(cut((m, 'sizes'), 0, 1)))"),
    ("shift(m.txt, m.sizes, v); return total(m.txt) ^ m.sizes[0];", "shift(view(m, 'txt'), view(m, 'sizes'), v); a = total(view(m, 'txt')); return a ^ load(m, 'sizes', 0)"),
    ("shift(m.name, m.ptrs, v); return total(m.name) ^ m.ptrs[i];", "shift(view(m, 'name'), view(m, 'ptrs'), v); a = total(view(m, 'name')); return a ^ load(m, 'ptrs', i)"),
    ("for q in 0..12 { b[q] = m.name[q & 7]; m.name[q & 7] = q + v; } return 1;", "for q in range(12):\n    b.put(q, load(m, 'name', q & 7)); store((m, 'name', q & 7), fit(q + v))\n  return 1"),
    ("for q in 0..len(x) { x[q] = f32(m.in[i].z + q) + f32(m.in[j].c); } return 1;", "for q in range(x.length): x.put(q, real_F32('+', f32(fit(load(m, 'in', i, 'z') + q)), f32(load(m, 'in', j, 'c'))))\n  return 1"),
    ("for q in 0..m.n { if q == 9 { break; } m.mem[q] = f32(q); m.in[0].z = q; } return m.in[0].z;", "for q in range(load(m, 'n')):\n    if q == 9: break\n    store((m, 'mem', q), f32(q)); store((m, 'in', 0, 'z'), q)\n  return load(m, 'in', 0, 'z')"),
    ("blend(m.mem, m.row[i], 0.25); blend(x, m.mem, 0.5); return 1;", "a = view(m, 'mem'); blend(a, view(m, 'row', i), 0.25); blend(x, view(m, 'mem'), 0.5); return 1"),
    # a view in a state of the program, and plain states in it
    ("w.m[i].name[j] = v; w.m[1].in[i].z = w.cfg.z; return w.m[i].n;", "store((w, 'm', i, 'name', j), v); a = load(w, 'cfg', 'z'); store((w, 'm', 1, 'in', i, 'z'), a); return load(w, 'm', i, 'n')"),
    ("w.ps[i] = w.p; w.p.a = v; w.p.t[j] = v; return w.ps[i].a;", "assign((w, 'ps', i), (w, 'p')); store((w, 'p', 'a'), v); store((w, 'p', 't', j), v); return load(w, 'ps', i, 'a')"),
    ("clear(w.ps[i]); w.used[i] = w.ps[0].a == w.ps[1].a; return w.ps[0].a + w.ps[1].t[j];", "clear(w, 'ps', i); a = load(w, 'ps', 0, 'a'); store((w, 'used', i), a == load(w, 'ps', 1, 'a')); a = load(w, 'ps', 0, 'a'); return fit(a + load(w, 'ps', 1, 't', j))"),
    ("var p: Plain; p.a = v; p.t[i] = 255; w.p = p; copy(w.ps, w.ps); return total(w.p.t) + p.a;", "p = local(STATES, 'Plain'); store((p, 'a'), v); store((p, 't', i), 255); assign((w, 'p'), (p,)); copy(view(w, 'ps'), view(w, 'ps')); return fit(total(view(w, 'p', 't')) + load(p, 'a'))"),
    ("ref q = w.m[i].in[j]; q.z = v; ref e = w.m[1]; e.in[0].k = 5; return q.z + q.k;", "q = resolve(w, 'm', i, 'in', j); store((q, 'z'), v); e = resolve(w, 'm', 1); store((e, 'in', 0, 'k'), 5); return fit(load(q, 'z') + load(q, 'k'))"),
    ("ref q = m.cin; return q.z + grow(m) + q.c;", "q = resolve(m, 'cin'); a = load(q, 'z'); s = fit(a + grow(m)); return s + load(q, 'c') if s + load(q, 'c') <= MAX else fit(s + load(q, 'c'))"),
    ("return grow(w.m[i]) + w.m[i].in[0].c + w.m[0].in[0].z;", "a = grow(resolve(w, 'm', i)); a += load(w, 'm', i, 'in', 0, 'c'); return fit(a + load(w, 'm', 0, 'in', 0, 'z'))"),
]

# ---------- what is in the C

VIEW_C = """/* extern state t { b: const F32[2], a: U32, p: F32[] len a } */
#ifndef OK_VIEW_t
#define OK_VIEW_t 0x@u
OK_LAYOUT(OK_IS(&((struct t *)0)->b, const float (*)[2]) && OK_SIZE(struct t, b) == sizeof(const float [2]), "member 'b' of struct t has another type than in OkLang: const F32[2]");
OK_LAYOUT(offsetof(struct t, b) % OK_ALIGNOF(float) == 0 && OK_ALIGNOF(struct t) % OK_ALIGNOF(float) == 0, "member 'b' of struct t is not aligned");
OK_LAYOUT(OK_IS(&((struct t *)0)->a, uint32_t *) && OK_SIZE(struct t, a) == sizeof(uint32_t), "member 'a' of struct t has another type than in OkLang: U32");
OK_LAYOUT(offsetof(struct t, a) % OK_ALIGNOF(uint32_t) == 0 && OK_ALIGNOF(struct t) % OK_ALIGNOF(uint32_t) == 0, "member 'a' of struct t is not aligned");
OK_LAYOUT(OK_APART(struct t, a, b), "member 'a' of struct t shares memory with another field of the view");
OK_LAYOUT((OK_IS(&((struct t *)0)->p, const float **) || OK_IS(&((struct t *)0)->p, float **)) && OK_SIZE(struct t, p) == sizeof(const float *), "member 'p' of struct t has another type than in OkLang: F32[]");
OK_LAYOUT(offsetof(struct t, p) % OK_ALIGNOF(void *) == 0 && OK_ALIGNOF(struct t) % OK_ALIGNOF(void *) == 0, "member 'p' of struct t is not aligned");
OK_LAYOUT(OK_APART(struct t, p, b)
    && OK_APART(struct t, p, a), "member 'p' of struct t shares memory with another field of the view");
#elif OK_VIEW_t != 0x@u
#error "another OkLang file has another view of struct t"
#endif
"""
AS_C = """/* state S as t_s { v: t, k: I64, vs: t[2], c: Char } */
#ifndef OK_ST_S
#define OK_ST_S 0x@u
struct t_s {
    struct t v;
    int64_t k;
    struct t vs[2];
    char c;
};
OK_LAYOUT(sizeof(struct t_s) <= INT32_MAX
    && offsetof(struct t_s, v) == 0
    && offsetof(struct t_s, k) == OK_AFTER(struct t_s, v, 8) && OK_SIZE(struct t_s, k) == 8
    && offsetof(struct t_s, vs) == OK_AFTER(struct t_s, k, OK_ALIGNOF(struct t))
    && offsetof(struct t_s, c) == OK_AFTER(struct t_s, vs, 1) && OK_SIZE(struct t_s, c) == 1
    && sizeof(struct t_s) == OK_AFTER(struct t_s, c, OK_ALIGNOF(struct t_s)), "OkLang needs another layout of state S");
#elif OK_ST_S != 0x@u
#error "another OkLang file declares state S with other fields"
#endif
"""
PARTS = [  # (function, what is in its C in this order). Below the view above and "state S as t_s", in functions of (q: Q, s: mut S, r: S, i: Int, n: Int, v: Int, z: mut Size[], c: mut Char[])
    ("return s.v.a;", ["const int64_t ok_t1 = ok_p_s->v.a;"]),
    ("s.c = v; return s.c;", ["if (ok_v_v < 0 || ok_v_v > 255) return OK_NARROW;", "*(uint8_t *)&ok_p_s->c = (uint8_t)ok_v_v;", "const int32_t ok_t1 = (uint8_t)ok_p_s->c;"]),
    ("return trunc(r.vs[i].p[n]);", ["ok_v_i >= INT64_C(2)) return OK_INDEX;", "const float *const ok_t1 = ok_p_r->vs[ok_v_i].p;", "const int64_t ok_t2 = ok_extent(ok_t1, ok_p_r->vs[ok_v_i].a);", "ok_v_n >= ok_t2) return OK_INDEX;", "= ok_t1[ok_v_n];"]),
    ("return trunc(q.p[i]) + trunc(q.w[i]);", ["= ok_p_q->f_p;", ", ok_p_q->f_v.a);", "= ok_p_q->f_w;", ", ok_p_q->f_s.k);"]),
    ("for i2 in 0..len(z) { z[i2] = 7; } return 1;", ["if (ok_f", "ok_v_z[ok_v_i2] = (size_t)INT64_C(7);", "} else {", "ok_put_size(ok_v_z, ok_n_z, ok_v_i2, INT64_C(7))"]),
    ("for i2 in 0..len(z) { z[i2] = v; } return 1;", ["if (ok_f", "if (!ok_fits_size(ok_v_v)) return OK_NARROW;", "ok_v_z[ok_v_i2] = (size_t)ok_v_v;", "} else {"]),
    ("var h = 0; for i2 in 0..len(z) { h = h ^ z[i2]; } return h;", ["if (ok_f", "const uint64_t ok_t", "= ok_v_z[ok_v_i2];", "> INT64_MAX) return OK_NARROW;", "} else {", "ok_get_size(ok_v_z"]),
    ("for i2 in 0..len(c) { c[i2] = c[i2] & 127; } return 1;", ["uint8_t *const ok_v_c = (uint8_t *)ok_p_c;", "if (ok_f", "= (uint8_t)ok_v_c[ok_v_i2];", "ok_v_c[ok_v_i2] = (uint8_t)", "} else {"]),
]

# ---------- view_host.ok
HOST_SIGNATURES = [
    "int ok_host_vh_tick(ok_host *ok_v_h, int64_t *ok_out);", "int ok_host_vh_touch(ok_host *ok_v_h, struct vh_desk *ok_p_d);",
    "int ok_host_vh_work(ok_host *ok_v_h, struct vh_desk *ok_p_d, const struct vh_desk *ok_p_see, const char *ok_p_name, int64_t ok_n_name, char *ok_p_label, int64_t ok_n_label, const void *ok_p_bytes, int64_t ok_n_bytes, void *ok_p_raw, int64_t ok_n_raw, const size_t *ok_v_seen, int64_t ok_n_seen, size_t *ok_v_counts, int64_t ok_n_counts, int64_t *ok_out);",
]
TWO_READS = """int ok_fn_vh_two(ok_host *ok_v_h, const struct vh_desk *ok_p_d, int64_t *ok_out) {
    int ok_e = OK_OK; /* status of the last checked operation */
    (void)ok_e;
    (void)ok_v_h;
    (void)ok_p_d;
    const int64_t ok_t1 = ok_p_d->rate;
    int64_t const ok_v_a = ok_t1;
    (void)ok_v_a;
    int64_t ok_t2 = 0;
    if (ok_host_vh_tick(ok_v_h, &ok_t2) != 0) return OK_HOST;
    (void)ok_t2;
"""
