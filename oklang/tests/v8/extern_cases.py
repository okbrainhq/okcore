"""The tables of externs.py: programs that are refused and those that are not, functions of C with an 'extern fn' that fits or does not, and calls
with what C must get."""

F = "\nfn f() { }"
AFTER = "expected 'const', 'state', 'handle' or 'fn' after 'extern' but found "
OWN = "names that start with ok_ or OK_ belong to the C that ok writes"
TYPES = "U8, I8, U16, I16, U32, I32, U64, I64, F32, F64, Size or Char, a Bool, a Text"
PARAMETER = f"a parameter of a function of C is a number of type {TYPES}, a handle, a state, or a buffer with its length, but found "
RESULT = f"the result of a function of C is a number of type {TYPES} or a handle, but found "
GIVES = "a function of C gives a number, a Bool, a Text or a handle; for more it needs an adapter in C, which stores it in a buffer or a state of the caller"
NO_INT = "C has no Int; write I64 for an int64_t, or the type that the function has, such as I32 or Size"
NO_ARRAY = "there are no buffers and no arrays of handles"
NULLABLE = "'nullable' belongs to a handle, which 'extern handle' declares; nothing else has it"
BORROWED = "only an 'extern fn' gives a handle; it is borrowed from C, and no function here returns one"
MUT = "'mut' belongs to a buffer or a state; a number is passed by value"
MUT_HANDLE = "'mut' belongs to a buffer or a state; 'extern handle' says whether a handle is a pointer to const"
SAME = "handles cannot be compared; is_null(...) says whether a nullable one is NULL"
NO_IF = "a conditional expression gives no handle; use an 'if' statement with a call in each block"
TYPE = "expected a type (Int, Text, Bool, Bytes, Samples, File or a record declared above) but found '{}'; a context of the C program is a Host; F32 and F64 are types too, and F32[] or mut U8[] are buffers"
ONE = "{} of C is the {} '{}' already; a program has one declaration of a type of C"


def word(w):
    return f"'{w}' is a word of C, so nothing has this name there"


def length(t):
    return f"a buffer does not go to C without its length: {t}[] len n, where the parameter n is the number of elements, or {t}[16] if the function needs 16"


def kind(n, t):
    return f"'{n}' is {t}; the length of a buffer is a number of type U8, I8, U16, I16, U32, I32, U64, I64 or Size"


# In the first line; behind it comes F. (declaration, column, message)
DECLARATIONS = [
    ("extern handle;", 14, "expected the name of a type in C but found ';'"), ("extern handle const;", 20, "expected the name of a type in C but found ';'"), ("extern handle h", "2:1", "expected ';' but found 'fn'"),
    ("extern handle h, g;", 16, "expected ';' but found ','"), ("extern handle h { };", 17, "expected ';' but found '{'"), ("extern handle const const h;", 21, word("const")), ("extern handle h const;", 17, "expected ';' but found 'const'"),
    ("extern const handle h;", 21, "expected '=' but found 'h'"), ("extern handle nullable h;", 24, "expected ';' but found 'h'"), ("extern handle mut h;", 19, "expected ';' but found 'h'"), ("extern handle h*;", 16, "expected ';' but found '*'"),
    ("extern handle struct;", 15, word("struct")), ("extern handle struct h;", 15, word("struct")), ("extern handle ok_host;", 15, OWN), ("extern handle OK_x;", 15, OWN), ("extern handle Int;", 15, "expected the name of a type in C, but 'Int' is a reserved word"),
    ("extern handle Host;", 15, "'Host' is a built-in type"), ("extern handle File;", 15, "'File' is a built-in type"), ("extern handle h: Int;", 16, "expected ';' but found ':'"), ("handle h;", 1, "expected 'fn' but found 'handle'"), ("extern handles h;", 8, AFTER + "'handles'"),
    # one declaration for each name, and for each type of C
    ("extern handle h; extern handle h;", 32, "handle 'h' is already declared at line 1, column 15"), ("extern handle h; extern handle const h;", 38, "handle 'h' is already declared at line 1, column 15"), ("extern handle const h; extern handle h;", 38, "handle 'h' is already declared at line 1, column 21"),
    ("extern handle h; record h { x: Int }", 25, "record 'h' is already declared at line 1, column 15"), ("extern handle h; state h { x: U8 }", 24, "state 'h' is already declared at line 1, column 15"), ("extern handle h; extern state h { x: U8 }", 31, "state 'h' is already declared at line 1, column 15"),
    ("record h { x: Int } extern handle h;", 35, "handle 'h' is already declared at line 1, column 8"), ("extern state h { x: U8 } extern handle h;", 40, "handle 'h' is already declared at line 1, column 14"),
    ("extern handle h; state S as h { x: U8 }", 29, ONE.format("'h'", "handle", "h")), ("state S as h { x: U8 } extern handle h;", 38, ONE.format("'h'", "state", "S")), ("state S as h { x: U8 } extern handle const h;", 44, ONE.format("'h'", "state", "S")),
    ("const h = 1; extern handle h;", 28, "'h' cannot be the name of a constant and of a handle"), ("extern handle h; const h = 1;", 24, "'h' cannot be the name of a constant and of a handle"),
    # where a handle can be: a parameter, a 'let', a field; and 'nullable'
    ("extern handle h; record R { x: h }", 32, "a field must be Int, Bool, F32 or F64, but found 'h'"), ("extern handle h; const T: h[2] = [1, 2];", 25, "expected '=' but found ':' (only a table has a type: const NAME: F32[2] = [0.5, 1.0];)"),
    ("extern handle h; fn g(x: h) -> h { return x; }", 32, BORROWED), ("extern handle h; fn g(x: h) -> nullable h { return x; }", 32, BORROWED), ("extern handle h; host fn g(c: Host) -> h;", 40, BORROWED), ("extern handle const h; fn g(x: h) -> h { return x; }", 38, BORROWED),
    ("extern handle h; fn g(x: h[]) { }", 26, NO_ARRAY), ("extern handle h; fn g(x: nullable h[]) { }", 26, NO_ARRAY), ("extern handle h; state S { x: h[4] }", 31, NO_ARRAY), ("extern handle h; state S { x: h[] len 4 }", 31, NO_ARRAY), ("extern handle h; extern state S { x: nullable h[2] }", 38, NO_ARRAY),
    ("extern handle h; fn g(x: mut h) { }", 26, "'mut' belongs to a buffer type, such as mut F32[]; nothing else that is passed can be changed"), ("extern handle h; state S { x: mut h }", 31, "'mut' belongs to a buffer field; a handle in a state is set by the C program only"),
    ("extern handle h; state S { x: const h }", 31, "'const' is for a field of an 'extern state', where the member of the struct in C is const"), ("extern handle h; fn g(x: const h) { }", 26, TYPE.format("const")),
    ("extern handle h; extern state S { x: nullable const h }", 38, NULLABLE), ("extern handle h; fn g(x: nullable Int) { }", 26, NULLABLE), ("extern handle h; fn g(x: nullable Text) { }", 26, NULLABLE), ("extern handle h; fn g(x: nullable nullable h) { }", 26, NULLABLE), ("extern handle h; fn g(x: nullable q) { }", 26, NULLABLE),
    ("extern handle h; state S { x: U8 } fn g(x: nullable S) { }", 44, NULLABLE), ("extern handle h; state S { x: nullable F32 }", 31, NULLABLE), ("extern handle h; fn g(x: nullable) { }", 26, TYPE.format("nullable")),
    ("extern handle h; state S { x: q }", 31, "a field of a state must be Bool, F32, F64, U8, I8, U16, I16, U32, I32, U64, I64, Size, Char, a state declared above, or an array of one of these, or a handle, but found 'q'"),
    ("extern handle h; state S { p: F32[] len x, x: h }", 41, "'x' is h; the length of a buffer field is a number of type U8, I8, U16, I16, U32, I32, I64 or Size"),
    ("extern handle h; fn g(h: Int) { }", 23, "'h' is a handle; parameters, variables and loop indexes need other names"),
    # the signature of a function of C
    ("extern fn g()", "2:1", "expected '->' and a return type but found 'fn'"), ("extern fn g() { }", 15, "expected '->' and a return type but found '{'"), ("extern fn g() -> I32 { return 1; }", 22, "an 'extern fn' has no body: C defines it; end it with ';'"), ("extern fn g;", 12, "expected '(' but found ';'"),
    ("extern rt fn g();", 8, AFTER + "'rt'"), ("rt extern fn g();", 1, "expected 'fn' but found 'rt'"), ("extern host fn g();", 8, AFTER + "'host'"), ("host extern fn g();", 6, "expected 'fn' after 'host' but found 'extern'"),
    ("extern fn int();", 11, word("int")), ("extern fn sizeof();", 11, word("sizeof")), ("extern fn ok_fn_f();", 11, OWN), ("extern fn OK_IS();", 11, OWN), ("extern fn let();", 11, "expected a function name, but 'let' is a reserved word"),
    ("extern fn g(); extern fn g();", 26, "function 'g' is already defined at line 1, column 11"), ("extern fn g(); fn g() { }", 19, "function 'g' is already defined at line 1, column 11"), ("extern fn g(); host fn g(h: Host);", 24, "function 'g' is already defined at line 1, column 11"),
    ("extern fn sync();", 11, "'sync' is a built-in function; in a file with several functions, none can have its name"), ("extern fn len(x: Text) -> Size;", 11, "'len' is a built-in function; in a file with several functions, none can have its name"),
    ("extern fn g(x: Int);", 16, NO_INT), ("extern fn g() -> Int;", 18, NO_INT), ("extern fn g(x: U8, x: I8);", 20, "'x' is already defined at line 1, column 13; names cannot be redefined or shadowed"), ("extern fn g(x);", 14, "expected ':' and a type after the parameter name but found ')'"),
    ("extern fn g(x: Bytes);", 16, PARAMETER + "'Bytes'; a buffer is like mut U8[] len n"), ("extern fn g(x: Samples);", 16, PARAMETER + "'Samples'; a buffer is like mut U8[] len n"), ("extern fn g(x: Host);", 16, PARAMETER + "'Host'"), ("extern fn g(x: File);", 16, PARAMETER + "'File'"),
    ("extern fn g(x: q);", 16, PARAMETER + "'q'"), ("extern fn g(x: ...);", 16, PARAMETER + "'..'"), ("extern fn g(...);", 13, "expected a parameter name but found '..'"), ("extern fn g(x: fn());", 16, PARAMETER + "'fn'"), ("extern fn g(x: const Text);", 16, PARAMETER + "'const'"), ("extern fn g(x: );", 16, PARAMETER + "')'"),
    ("extern fn g() -> q;", 18, RESULT + "'q'"), ("extern fn g() -> ;", 18, RESULT + "';'"), ("extern fn g() -> Void;", 18, "a function without a result has no '->'"), ("extern fn g(x: Void);", 16, "Void is only the type of what is behind a pointer: Void[] len n"),
    ("record R { x: Int } extern fn g(r: R);", 36, "a function of C does not know the record 'R'; pass its fields, or a state"), ("record R { x: Int } extern fn g() -> R;", 38, "a function of C does not know the record 'R'; pass its fields, or a state"),
    ("state S { x: U8 } extern fn g() -> S;", 36, GIVES), ("state S { x: U8 } extern fn g() -> mut S;", 36, GIVES), ("extern fn g() -> U8[] len 4;", 18, GIVES), ("extern fn g() -> mut F32[4];", 18, GIVES), ("extern fn g() -> mut U8;", 18, GIVES),
    ("extern fn g(x: mut U8);", 16, MUT), ("extern fn g(x: mut Size, n: Size);", 16, MUT), ("extern fn g(x: mut Text);", 16, PARAMETER + "'Text'"), ("extern handle h; extern fn g(x: mut h);", 33, MUT_HANDLE), ("extern handle h; extern fn g(x: const h);", 33, PARAMETER + "'const'"), ("extern handle h; extern fn g(x: h[] len n, n: Size);", 33, NO_ARRAY),
    # a buffer never travels without a length
    ("extern fn g(x: F32[]);", 20, length("F32")), ("extern fn g(x: mut U8[], n: Size);", 23, length("U8")), ("extern fn g(x: Void[] len);", 21, length("Void")), ("extern fn g(x: Void[] len, n: Size);", 21, length("Void")), ("extern fn g(x: F32[] length n, n: Size);", 20, length("F32")),
    ("extern fn g(x: F32[] len 4);", 26, "expected the parameter with the number of elements but found '4'"), ("extern fn g(x: F32[] len n);", 26, "there is no parameter 'n'; the length of a buffer is a parameter of the same function"), ("extern fn g(x: F32[] len n * 2, n: Size);", 28, "expected ',' or ')' but found '*'"),
    ("const N = 4; extern fn g(x: F32[] len N);", 39, "there is no parameter 'N'; the length of a buffer is a parameter of the same function"), ("extern fn g(x: F32[4] len n, n: Size);", 23, "expected ',' or ')' but found 'len'"), ("extern fn g(x: F32[0]);", 20, "a size must be 1 or more, but this one is 0"),
    ("extern fn g(x: F32[-1]);", 20, "a size must be 1 or more, but this one is -1"), ("extern fn g(x: F32[n], n: Size);", 20, "a size is an Int constant, and there is no constant 'n' above"), ("extern fn g(x: F32[2305843009213693952]);", 20, "a buffer cannot have so many elements"), ("extern fn g(x: F32[4][2]);", 22, "a buffer has only one dimension; a row of an array can be one"),
    ("extern fn g(x: F32[] len n, n: F32);", 26, kind("n", "F32")), ("extern fn g(x: F32[] len n, n: Bool);", 26, kind("n", "Bool")), ("extern fn g(x: Char[] len n, n: Char);", 27, kind("n", "Char")), ("extern fn g(x: Char[] len n, n: Text);", 27, kind("n", "Text")), ("extern fn g(x: F32[] len x);", 26, kind("x", "F32[]")),
    ("extern fn g(x: F32[] len n, n: mut Size[1]);", 26, kind("n", "mut Size[]")), ("extern handle h; extern fn g(x: F32[] len n, n: h);", 43, kind("n", "h")), ("extern fn g(x: Bool[] len n, n: Size);", 20, "expected ',' or ')' but found '['"), ("extern fn g(x: F32, len n);", 25, "expected ':' and a type after the parameter name but found 'n'"),
    ("extern fn g(" + ", ".join(f"x{i}: U8" for i in range(33)) + ");", 12 + sum(len(f"x{i}: U8, ") for i in range(32)) + 1, "more than 32 parameters"),
]

# Statements in the function of a program that starts with HEAD: (statement, column in it, message).
HEAD = """include "a.h";
extern handle h; extern handle const c; extern handle other;
extern state V { p: h, q: nullable h, k: c, n: Size, d: const h, e: const nullable c, f: F32[8], sizes: Size[2] }
extern fn give() -> h; extern fn find(x: h) -> nullable h; extern fn see(x: c) -> nullable c; extern fn maybe(x: nullable h); extern fn both(x: h, y: c);
extern fn sum(x: F32[] len n, y: F32[] len n, n: U32) -> F32; extern fn put(x: mut F32[] len n, n: U16, by: F32); extern fn digest(out: mut U8[20], in: Void[] len n, n: Size);
extern fn wide(a: U8, b: I64) -> U64; extern fn text(e: I32) -> Text; extern fn go(); extern fn change(v: mut V); extern fn look(v: V) -> Bool; extern fn bound() -> U8;
fn plain(x: h) { } fn any(x: nullable h) { } fn read(x: c) { }
fn f(v: mut V, r: V, a: h, z: nullable h, k: c, o: other, x: mut F32[], y: F32[], b: mut U8[], i: Int, t: Text) {
"""
FUNCTION_LINE = HEAD.count("\n") + 1


def argument(n, usage, want, got, more=""):
    return f"argument {n} of {usage} must be {want} but is {got}{more}"


NEVER = "argument 1 of is_null(field) is {0}, which is never NULL; one that can be is declared nullable {0}"
SET = "'{}' is a handle, and only the C program sets the handles in a state"
SUM = "sum(x: F32[], y: F32[], by: F32)"
STATEMENTS = [
    # no way to store, return, compare or look into a handle
    ("v.p = a;", 1, SET.format("v.p")), ("v.q = v.p;", 1, SET.format("v.q")), ("v.k = k;", 1, SET.format("v.k")), ("v.d = a;", 1, SET.format("v.d")), ("r.p = a;", 1, SET.format("r.p")), ("v.p = 0;", 1, SET.format("v.p")), ("ref w = v.p;", 9, "a 'ref' names a state inside another one, such as m.trk[i], but this is h"),
    ("a = v.p;", 1, "'a' is a parameter and cannot be assigned; only a 'var' can"), ("let w = a; w = v.p;", 12, "'w' is a 'let' and cannot be assigned; only a 'var' can"), ("var w = a;", 9, "a 'var' cannot hold a handle, but this value is h; use 'let'"), ("var w: h = a;", 12, "a 'var' cannot hold a handle, but this value is h; use 'let'"),
    ("var w: nullable h = z;", 21, "a 'var' cannot hold a handle, but this value is nullable h; use 'let'"), ("var w: h;", 9, "expected '=' but found ';'"), ("var w: h[2];", 8, NO_ARRAY), ("return a;", 8, "function 'f' has no result, so its 'return' has no value; write: return;"),
    ("let w = a == a;", 11, SAME), ("let w = z != z;", 11, SAME), ("let w = a == z;", 11, SAME), ("let w = a == 0;", 11, SAME), ("let w = v.p == r.p;", 13, SAME), ("let w = k != k;", 11, SAME), ("let w = a < a;", 11, "'<' needs Int operands, but the left side is h"), ("let w = a + 1;", 11, "'+' needs Int operands, but the left side is h"),
    ("if a { }", 4, "'if' condition must be Bool but is h"), ("if not z { }", 4, "'not' needs a Bool operand but got nullable h"), ("let w = a.x;", 9, "'a' is h; only a record or a state has fields"), ("let w = v.p.x;", 9, "'v.p' is h; only a record or a state has fields"), ("let w = a[0];", 9, "'a' is h; only Bytes and Samples have elements, and buffers such as F32[]"),
    ("let w = if i == 0 then a else a;", 9, NO_IF), ("let w = if i == 0 then z else v.q;", 9, NO_IF), ("plain(if i == 0 then a else a);", 7, NO_IF), ("let w = h { };", 9, "'h' is a handle, and only C makes one"), ("let w = h { x: 1 };", 9, "'h' is a handle, and only C makes one"),
    ("clear(v.p);", 7, "argument 1 of clear(state) must be a state but is h"), ("copy(v.p, v.p);", 6, "argument 1 of copy(to, from) must be a buffer of numbers but is h"), ("fill(v.p, 0);", 6, "argument 1 of fill(buffer, value) must be a buffer of numbers but is h"), ("let w = len(a);", 13, "argument 1 of len(buffer) must be a Bytes or Samples parameter but is h; other buffers, such as F32[], have a length too"),
    ("let w: Int = a;", 14, "'w' is declared Int but its value is h"), ("let w: h = 1;", 12, "'w' is declared h but its value is Int"), ("let w: h = o;", 12, "'w' is declared h but its value is other"), ("let w: Text = give();", 15, "'w' is declared Text but its value is h"),
    ("clear(v);", 7, "a state V cannot be cleared: it is a view, and its struct in C can have more in it"), ("v = r;", 1, "a state V cannot be copied: it is a view, and its struct in C can have more in it"),
    # no conversion between handles, and none to a const one
    ("let w: c = a;", 12, "'w' is declared c but its value is h"), ("let w: h = k;", 12, "'w' is declared h but its value is c"), ("drop see(a);", 10, argument(1, "see(x: c)", "c", "h")), ("plain(k);", 7, argument(1, "plain(x: h)", "h", "c")), ("read(v.p);", 6, argument(1, "read(x: c)", "c", "h")),
    ("read(z);", 6, argument(1, "read(x: c)", "c", "nullable h")), ("maybe(v.k);", 7, argument(1, "maybe(x: nullable h)", "nullable h", "c")), ("both(a, a);", 9, argument(2, "both(x: h, y: c)", "c", "h")), ("both(k, k);", 6, argument(1, "both(x: h, y: c)", "h", "c")), ("plain(o);", 7, argument(1, "plain(x: h)", "h", "other")),
    ("digest(b, a);", 11, argument(2, "digest(out: mut U8[20], in: Void[])", "Void[]", "h")), ("plain(b);", 7, argument(1, "plain(x: h)", "h", "mut U8[]")), ("plain(v);", 7, argument(1, "plain(x: h)", "h", "mut V")), ("plain(0);", 7, argument(1, "plain(x: h)", "h", "Int")), ("change(a);", 8, argument(1, "change(v: mut V)", "mut V", "h")),
    # is_null
    ("let w = is_null(a);", 17, NEVER.format("h")), ("let w = is_null(v.p);", 17, NEVER.format("h")), ("let w = is_null(give());", 17, NEVER.format("h")), ("let w = is_null(k);", 17, NEVER.format("c")), ("let u: h = z; let w = is_null(u);", 31, NEVER.format("h")),
    ("let w = is_null(i);", 17, "argument 1 of is_null(field) must be a buffer field of a state or a nullable handle, but is Int"), ("let w = is_null(x);", 17, "argument 1 of is_null(field) must be a buffer field of a state or a nullable handle, but is mut F32[], a parameter"), ("let w = is_null(t);", 17, "argument 1 of is_null(field) must be a buffer field of a state or a nullable handle, but is Text"),
    # calls: the length is not written, and nothing is converted
    ("let w = sum(x, y, 4);", 19, "too many arguments; the call is sum(x: F32[], y: F32[])"), ("let w = sum(x);", 14, "too few arguments; the call is sum(x: F32[], y: F32[])"), ("put(x, 4, 0.5);", 11, "too many arguments; the call is put(x: mut F32[], by: F32)"), ("put(x);", 6, "too few arguments; the call is put(x: mut F32[], by: F32)"),
    ("put(x, 4);", 8, argument(2, "put(x: mut F32[], by: F32)", "F32", "Int", "; f32(...) and f64(...) convert, and a literal needs a point: 2.0")), ("put(y, 0.5);", 5, argument(1, "put(x: mut F32[], by: F32)", "mut F32[]", "F32[]", ", which cannot be changed")), ("put(b, 0.5);", 5, argument(1, "put(x: mut F32[], by: F32)", "mut F32[]", "mut U8[]")),
    ("put(r.f, 0.5);", 5, argument(1, "put(x: mut F32[], by: F32)", "mut F32[]", "F32[8]", ", which cannot be changed")), ("digest(bytes(t), b);", 8, argument(1, "digest(out: mut U8[20], in: Void[])", "mut U8[]", "U8[]", ", which cannot be changed")), ("digest(b, v);", 11, argument(2, "digest(out: mut U8[20], in: Void[])", "Void[]", "mut V")),
    ("change(r);", 8, argument(1, "change(v: mut V)", "mut V", "V", ", which cannot be changed")), ("drop look(a);", 11, argument(1, "look(v: V)", "V", "h")), ("drop wide(0.5, 1);", 11, argument(1, "wide(a: U8, b: I64)", "Int", "F64", "; trunc(...) and round_even(...) give an Int")), ("drop wide(true, 1);", 11, argument(1, "wide(a: U8, b: I64)", "Int", "Bool")),
    ("drop text(t);", 11, argument(1, "text(e: I32)", "Int", "Text")), ("let w = go();", 9, "function 'go' has no result; its call is a statement: go(...);"), ("drop go();", 6, "function 'go' has no result to drop; write: go(...);"), ("bound();", 1, "function 'bound' returns U8, and such a call is not a statement; use its result, for example: let result = bound(...); or write: drop bound(...);"),
    ("give();", 1, "function 'give' returns h, and such a call is not a statement; use its result, for example: let result = give(...); or write: drop give(...);"), ("var w: U8[bound()];", 11, "an Int constant is made of Int literals, constants declared above, - + * / % ~ & | ^ << >>, wrap_add and wrap_mul"),
    ("let w: U8 = bound();", 8, "U8 is only the type of an element, as in U8[]; a value of it is an Int"), ("let w: F64 = sum(x, y);", 14, "'w' is declared F64 but its value is F32; f32(...) and f64(...) convert"),
]

# The same with the fields and names of a state that has a handle, or a state with one, in it: K3a-1. No switch of the compiler.
NOT_PLAIN_HEAD = """extern handle h; extern handle const c;
state S { k: U8, p: h } state T { q: nullable c, k: I32 } state P { k: U8 } state A { one: S, two: T[2], ps: P[4], xs: S[3] }
"""
NOT_PLAIN_FUNCTION = "fn f(a: mut A, s: mut S, u: S, t: mut T, ss: mut S[], ts: T[], i: Int) {\n"


def plain(s, what):
    return f"a state {s} cannot be {what}: only one of numbers, Bools, and arrays and states of these can"


NOT_PLAIN = [
    ("s = u;", 1, plain("S", "copied")), ("s = s;", 1, plain("S", "copied")), ("a.one = s;", 1, plain("S", "copied")), ("a.two[i] = t;", 1, plain("T", "copied")), ("ss[0] = ss[1];", 1, plain("S", "copied")), ("a = a;", 1, plain("A", "copied")),
    ("clear(s);", 7, plain("S", "cleared")), ("clear(t);", 7, plain("T", "cleared")), ("clear(a);", 7, plain("A", "cleared")), ("clear(a.two[0]);", 7, plain("T", "cleared")), ("clear(ss[i]);", 7, plain("S", "cleared")),
    ("copy(ss, ss);", 6, plain("S", "copied")), ("copy(a.xs, ss[0..3]);", 6, plain("S", "copied")), ("copy(a.two, ts);", 6, plain("T", "copied")), ("ref w = a.one; copy(a.xs[0..1], ss[0..1]);", 21, plain("S", "copied")),
    ("var w: S;", 8, plain("S", "a 'var'")), ("var w: T;", 8, plain("T", "a 'var'")), ("var w: A;", 8, plain("A", "a 'var'")), ("var w: S[2];", 8, plain("S", "a 'var'")), ("var w: T[1];", 8, plain("T", "a 'var'")),
]
STILL_FINE = "a.ps[0] = a.ps[1]; clear(a.ps[i]); copy(a.ps, a.ps); var p: P; var q: P[2]; s.k = u.k; t.k = 1; a.xs[i].k = 2;"

# (program, what 'ok check' prints)
VALID = [
    ("extern fn g(); fn f() { g(); }", "fn f()"), ("fn f() { } extern fn g(); extern handle h;", "fn f()"), ("fn f() -> Int { return 1; }\nextern fn g(); host fn a(x: Host);", "fn f() -> Int"), ("host fn a(x: Host); extern fn g();", "host fn a(x: Host)"),
    # all new words as names
    ("extern handle handle; extern fn nullable(nullable: nullable handle) -> nullable handle; fn f(extern: handle) { let nullable = nullable(extern); let handle2 = is_null(nullable); }", "fn f(extern: handle)"),
    ("record nullable { x: Int } fn f(x: nullable) -> Int { let handle = x.x; return handle; }", "fn f(x: nullable) -> Int"), ("record handle { len: Int } fn f(x: handle) -> Int { return x.len; }", "fn f(x: handle) -> Int"),
    ("state S as h2 { x: U8 } extern handle h; extern state h22 { x: U8 } fn f(x: h) { }", "fn f(x: h)"),
    ("extern handle h; fn is_null(x: nullable h) -> Int { return 3; } fn f(x: nullable h) -> Int { return is_null(x); }", "fn f(x: nullable h) -> Int"), ("extern fn sin(x: F64) -> F64; fn f(x: F64) -> F64 { return sin(x) + cos(x); }", "fn f(x: F64) -> F64"),
    ("extern fn g(len: Size, x: U8[] len len) -> U8; fn f(x: U8[]) -> Int { return g(x); }", "fn f(x: U8[]) -> Int"), ("extern handle U8; extern fn g(x: U8); fn f(x: U8) { g(x); }", "fn f(x: U8)"),
    ("const N = 4; extern fn g(x: mut F32[N * 2], y: Char[N]); fn f(x: mut F32[], y: U8[]) { g(x, y); }", "fn f(x: mut F32[], y: U8[])"),
    ("extern handle h; state S { p: h, q: nullable h, k: U8 } fn f(s: mut S) -> Bool { let x = s.p; let y: nullable h = s.p; let z: h = s.q; s.k = 1; return is_null(s.q) or is_null(y); }", "fn f(s: mut S) -> Bool"),
]

# ---------------------------------------------------------------- signatures: what the C compiler compares

# Before every function below, in the header that the program includes.
IN_HEADER = """#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct h h;
typedef struct other other;
typedef struct h ro;            /* the same struct once more, for a const handle */
typedef struct V { float a; } V;
typedef struct W { float a; } W;
enum pos { P_NONE, P_ONE }; enum neg { N_BAD = -1, N_FINE };
"""
END_HEADER = "\n#ifdef __cplusplus\n}\n#endif\n"
IN_PROGRAM = 'include "t.h";\nextern handle h; extern handle other; extern handle const ro; extern state V { a: F32 }\n'

# What each type of an 'extern fn' is in C, and all the types that a function in C can have instead. Two are the same if the compiler says that they are
# compatible: SAME has the names that stand for another type, for the kinds of targets in views.py.
VALUES = {"U8": "uint8_t", "I8": "int8_t", "U16": "uint16_t", "I16": "int16_t", "U32": "uint32_t", "I32": "int32_t", "U64": "uint64_t", "I64": "int64_t", "F32": "float", "F64": "double", "Size": "size_t", "Char": "char", "Bool": "bool", "Text": "const char *",
          "h": "h *", "nullable h": "h *", "ro": "const h *", "nullable ro": "const h *", "other": "other *"}
POINTERS = {"V": "const V *", "mut V": "V *"}
for t in "U8", "I8", "U16", "I16", "U32", "I32", "U64", "I64", "F32", "F64", "Size", "Char", "Void", "V":
    c = "void" if t == "Void" else VALUES.get(t, t)
    POINTERS |= {f"{t}[] len n": f"const {c} *", f"mut {t}[] len n": f"{c} *", f"{t}[7]": f"const {c} *", f"mut {t}[7]": f"{c} *"}
OTHER_TYPES = ["signed char", "long", "unsigned long", "long long", "unsigned long long", "long double", "enum pos", "enum neg", "V", "h **", "const h **", "h *const *", "volatile h *", "const char **", "char *const *", "void **", "volatile float *", "const volatile float *", "W *", "const W *",
               "float (*)[7]", "int (*)(void)"]
SAME = {"64": {"uint64_t": "ulong", "int64_t": "long", "size_t": "ulong", "long": "long", "unsigned long": "ulong", "long long": "llong", "unsigned long long": "ullong"},
        "macos": {"uint64_t": "ullong", "int64_t": "llong", "size_t": "ulong", "long": "long", "unsigned long": "ulong", "long long": "llong", "unsigned long long": "ullong"}}
ALSO = {"signed char": "int8_t", "enum pos": "uint32_t", "enum neg": "int32_t"}

# (what is in the header, the 'extern fn', the error of the C compiler or None, whether C++ refuses the header)
DIFFERENT = "another type in C: extern fn "
UNKNOWN = "undeclared|use of undeclared"
FUNCTIONS = [
    ("void f(void);", "f()", None, False), ("static inline void f(void) { }", "f()", None, False), ("int32_t f(int32_t a, float b);", "f(a: I32, b: F32) -> I32", None, False), ("static inline int32_t f(const h *a) { return a != NULL; }", "f(a: ro) -> I32", None, False),
    # the number and the order of the parameters, and the result
    ("void f(void);", "f(a: U8)", DIFFERENT, False), ("void f(uint8_t a);", "f()", DIFFERENT, False), ("void f(uint8_t a, uint8_t b);", "f(a: U8)", DIFFERENT, False), ("void f(uint8_t a);", "f(a: U8, b: U8)", DIFFERENT, False), ("void f(uint8_t a, float b);", "f(a: F32, b: U8)", DIFFERENT, False),
    ("void f(const float *a, size_t n);", "f(n: Size, a: F32[] len n)", DIFFERENT, False), ("void f(size_t n, const float *a);", "f(n: Size, a: F32[] len n)", None, False), ("int32_t f(void);", "f()", DIFFERENT, False), ("void f(void);", "f() -> I32", DIFFERENT, False), ("V f(void);", "f() -> F32", DIFFERENT, False),
    # what cannot be bound at all
    ("int32_t f(const char *a, ...);", "f(a: Text) -> I32", DIFFERENT, False), ("int32_t f();", "f() -> I32", DIFFERENT, False), ("int32_t f();", "f(a: I32) -> I32", DIFFERENT, False), ("extern int32_t (*f)(int32_t);", "f(a: I32) -> I32", DIFFERENT, False), ("extern int32_t f;", "f() -> I32", DIFFERENT, False),
    ("void f(V a);", "f(a: V)", DIFFERENT, False), ("void f(void (*a)(void));", "f(a: h)", DIFFERENT, False), ("void f(h **a);", "f(a: h)", DIFFERENT, False), ("#define f 7", "f() -> I32", "lvalue|address|constant", False), ("#define f(x) (x)", "f(a: I32) -> I32", UNKNOWN, False), ("", "f()", UNKNOWN, False), ("typedef int f;", "f() -> I32", "expected|unexpected type", False),
    # const, in both directions, also of a handle and of a state
    ("void f(const h *a);", "f(a: h)", DIFFERENT, False), ("void f(h *a);", "f(a: ro)", DIFFERENT, False), ("const h *f(void);", "f() -> h", DIFFERENT, False), ("h *f(void);", "f() -> ro", DIFFERENT, False), ("h *f(void);", "f() -> nullable ro", DIFFERENT, False), ("void f(const V *a);", "f(a: mut V)", DIFFERENT, False), ("void f(V *a);", "f(a: V)", DIFFERENT, False),
    ("const h *f(const h *a, const char *b);", "f(a: ro, b: Text) -> nullable ro", None, False), ("h *f(const h *a, const char *b);", "f(a: ro, b: Text) -> nullable ro", DIFFERENT, False), ("const h *f(h *a, const char *b);", "f(a: ro, b: Text) -> nullable ro", DIFFERENT, False),
    # what does not matter: const of a parameter itself, an array as a parameter, restrict, a macro with the same name, a typedef
    ("void f(const uint8_t a, float *const b);", "f(a: U8, b: mut F32[4])", None, False), ("void f(uint8_t a[20], const float b[]);", "f(a: mut U8[20], b: F32[1])", None, False), ("void f(float *restrict a);", "f(a: mut F32[1])", None, None), ("int32_t f(int32_t x);\n#define f(x) (999)", "f(a: I32) -> I32", None, False),
    ("typedef float sample; void f(const sample *a, uint32_t n);", "f(a: F32[] len n, n: U32)", None, False), ("int32_t g(int32_t x);\n#define f g", "f(a: I32) -> I32", None, False), ("int64_t g(int32_t x);\n#define f g", "f(a: I32) -> I32", DIFFERENT, False),
]

# Handles in a view, by the address of the member: (member in C, field of the view, whether it fits)
MEMBERS = [(f"{c}*{q}p;", f"p: {word}{null}{name}", c == ("const h " if name == "ro" else "h ") and q == word)
           for c in ("h ", "const h ", "volatile h ", "other ") for q in ("", "const ", "volatile ") for word in ("", "const ") for null in ("", "nullable ") for name in ("h", "ro")]
MEMBERS += [("h **p;", "p: h", False), ("h *p[2];", "p: h", False), ("h *p[1];", "p: nullable h", False), ("void *p;", "p: h", False), ("uintptr_t p;", "p: h", False), ("struct h *p;", "p: h", True), ("ro *p;", "p: h", True), ("const ro *p;", "p: ro", True), ("ro *p;", "p: ro", False), ("float *p;", "p: h", False)]

# ---------------------------------------------------------------- C

# The whole of what these say, and what is behind it.
HANDLE_C = """/* extern handle h */
#ifndef OK_HANDLE_h
#define OK_HANDLE_h 0
OK_LAYOUT(sizeof(h *) == sizeof(void *), "h is not a type in C");
#elif OK_HANDLE_h != 0
#error "another OkLang file says of the handle h that it is a pointer to const"
#endif

/* extern handle const c */
#ifndef OK_HANDLE_c
#define OK_HANDLE_c 1
OK_LAYOUT(sizeof(const c *) == sizeof(void *), "c is not a type in C");
#elif OK_HANDLE_c != 1
#error "another OkLang file says of the handle c that it is not a pointer to const"
#endif
"""
BINDING_C = """#ifndef OK_IS_FUNCTION /* the types only in C, which has _Generic */
#ifdef __cplusplus
#define OK_IS_FUNCTION(name, type, other) true
#else
struct ok_nothing;
#define OK_IS_FUNCTION(name, type, other) (_Generic(&name, type: 1, default: 0) && !_Generic(&name, other: 1, default: 0))
#endif
#endif
OK_LAYOUT(OK_IS_FUNCTION(find, const c * (*)(const c *, const char *), const c * (*)(struct ok_nothing *)), "another type in C: extern fn find(x: c, key: Text) -> nullable c");
OK_LAYOUT(OK_IS_FUNCTION(go, void (*)(void), void (*)(struct ok_nothing *)), "another type in C: extern fn go()");
"""
TEXT_HEAD = """include "t.h";
extern handle h; extern handle const c;
extern fn find(x: c, key: Text) -> nullable c; extern fn go(); extern fn use(x: h); extern fn maybe(x: nullable h) -> U8; extern fn sum(x: F32[] len n, y: mut F32[] len n, n: U32); extern fn digest(out: mut U8[20], in: Void[] len n, n: Size);
extern fn gain(db: F32) -> F32; extern fn wide(a: U8, b: I64, k: Char) -> U64; extern fn size() -> Size; extern fn text(e: I32) -> Text;
state S { p: h, q: nullable h, x: F32[8] }
host fn there(k: Host, x: h) -> Int; fn own(x: h) { }
extern state Z { z: Size[2], y: U8[70000] } extern fn raw(x: Void[16]); extern fn sized(x: Void[] len n, n: Size);
"""
# (parameters, statements, the lines of the C for them; T1, T2 ... are temporaries in the order in which they come)
TEXTS = [
    ("", "go();", ["(go)();"]), ("x: h", "use(x);", ["(use)(ok_v_x);"]), ("x: nullable h", "use(x);", ["if (ok_v_x == NULL) return OK_HOST;", "(use)(ok_v_x);"]), ("x: h", "drop maybe(x);", ["const int32_t T1 = (maybe)(ok_v_x);", "(void)T1;"]),
    ("s: S", "use(s.p);", ["h *const T1 = ok_p_s->f_p;", "if (T1 == NULL) return OK_HOST;", "(use)(T1);"]), ("s: S", "use(s.q);", ["h *const T1 = ok_p_s->f_q;", "if (T1 == NULL) return OK_HOST;", "(use)(T1);"]), ("s: S", "drop maybe(s.q);", ["h *const T1 = ok_p_s->f_q;", "const int32_t T2 = (maybe)(T1);", "(void)T2;"]),
    ("x: c, t: Text", "let y = find(x, t);", ["const c *const T1 = (find)(ok_v_x, ok_v_t);", "const c *const ok_v_y = T1;", "(void)ok_v_y;"]), ("x: c", "let y: c = find(x, \"a\");", ['const char *const T1 = "a";', "const c *const T2 = (find)(ok_v_x, T1);", "if (T2 == NULL) return OK_HOST;", "const c *const ok_v_y = T2;", "(void)ok_v_y;"]),
    ("x: F32[], y: mut F32[]", "sum(x, y);", ["if (ok_n_y != ok_n_x) return OK_INDEX;", "if (ok_n_x < 0 || ok_n_x > 4294967295) return OK_NARROW;", "(sum)(ok_v_x, ok_v_y, (uint32_t)ok_n_x);"]),
    ("y: mut F32[]", "sum(y, y);", ["if (ok_n_y < 0 || ok_n_y > 4294967295) return OK_NARROW;", "(sum)(ok_v_y, ok_v_y, (uint32_t)ok_n_y);"]), ("s: mut S", "sum(s.x, s.x);", ["(sum)(ok_p_s->f_x, ok_p_s->f_x, (uint32_t)INT64_C(8));"]),
    ("s: S", "var out: U8[20]; digest(out, s.x);", ["uint8_t ok_v_out[20] = { 0 };", "(void)ok_v_out;", "int64_t T1;", "if ((ok_e = ok_mul(INT64_C(8), INT64_C(4), &T1)) != OK_OK) return ok_e;", "(digest)(ok_v_out, ok_p_s->f_x, (size_t)T1);"]), ("i: Int", "drop wide(i, i, i);", ["if (ok_v_i < 0 || ok_v_i > 255) return OK_NARROW;", "if (ok_v_i < 0 || ok_v_i > 255) return OK_NARROW;", "char T1;", "*(uint8_t *)&T1 = (uint8_t)ok_v_i;", "const int64_t T2 = ok_signed((wide)((uint8_t)ok_v_i, (int64_t)ok_v_i, T1));", "(void)T2;"]),
    ("i: Int", "drop wide(i & 255, 1, 65);", ["const int32_t T1 = (int32_t)((uint64_t)ok_v_i & (uint64_t)INT64_C(255));", "char T2;", "*(uint8_t *)&T2 = (uint8_t)INT64_C(65);", "const int64_t T3 = ok_signed((wide)((uint8_t)T1, (int64_t)INT64_C(1), T2));", "(void)T3;"]),
    ("", "drop size();", ["const uint64_t T2 = (size)();", "if (T2 > INT64_MAX) return OK_NARROW;", "const int64_t T1 = (int64_t)T2;", "(void)T1;"]), ("", "drop text(3);", ["const char *const T1 = (text)((int32_t)INT64_C(3));", "if (T1 == NULL) return OK_HOST;", "(void)T1;"]),
    # the number of bytes in a size_t is only known to the C compiler, and a size_t surely has 16 bits and no more
    ("z: Z", "raw(z.z);", ["int64_t T1;", "if ((ok_e = ok_mul(INT64_C(2), (int64_t)sizeof(size_t), &T1)) != OK_OK) return ok_e;", "if (T1 < INT64_C(16)) return OK_INDEX;", "(raw)(ok_p_z->z);"]),
    ("z: Z", "sized(z.y);", ["if (!ok_fits_size(INT64_C(70000))) return OK_NARROW;", "(sized)(ok_p_z->y, (size_t)INT64_C(70000));"]),
    # a result is known to fit its type: no test of the index or of the store
    ("x: nullable h", "var t: U8[256]; t[maybe(x)] = maybe(x);", ["uint8_t ok_v_t[256] = { 0 };", "(void)ok_v_t;", "const int32_t T1 = (maybe)(ok_v_x);", "const int32_t T2 = (maybe)(ok_v_x);", "ok_v_t[T1] = (uint8_t)T2;"]),
    ("x: nullable h", "own(x);", ["if (ok_v_x == NULL) return OK_HOST;", "if ((ok_e = ok_fn_own(ok_v_x)) != OK_OK) return ok_e;"]), ("k: Host, x: nullable h", "drop there(k, x);", ["if (ok_v_x == NULL) return OK_HOST;", "int64_t T1 = 0;", "if (ok_host_there(ok_v_k, ok_v_x, &T1) != 0) return OK_HOST;", "(void)T1;"]),
    ("x: nullable h", "let y = is_null(x);", ["const bool T1 = ok_v_x == NULL;", "bool const ok_v_y = T1;", "(void)ok_v_y;"]),
]
