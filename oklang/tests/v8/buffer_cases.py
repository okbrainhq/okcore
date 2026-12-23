"""The tables of buffers.py: programs that are refused, and calls with what they must give."""
from float_model import F32
from cases import DIV_ZERO, INDEX, MAX, MIN, NARROW, NULL, OVERFLOW, Part

# The functions and records are above the function that is tested, whose statements start at line 6.
HEAD = """record R { x: Int, y: Bool }
const T: F32[3] = [0.5, -1e-10, 2.0]; const N = 4;
fn g(d: mut F32[], s: F32[], b: Bytes, w: Samples) { }
fn h(n: Int) -> Int { return n; } fn u(b: U8[], o: mut U8[]) -> Int { return 1; }
"""


def body(statements, end="return 1;"):
    return {"root": f"{HEAD}fn f(d: mut F32[], s: F32[], b: Bytes, w: Samples, c: U8[], t: Text, a: Int, p: Bool, e: R, z: mut F64[]) -> Int {{\n{statements}\n{end}\n}}"}


def param(text):
    return {"root": f"fn f(x: {text}) -> Int {{ return 1; }}"}


def const(text):
    return {"root": f"{text}\nfn f(a: Int) -> Int {{ return a; }}"}


SIZE = "a size is an Int constant, and there is no constant "
SLICE = "a slice can only be passed to a function, for a buffer"

# The files, the position and the message.
ERRORS = [
    # ---------- types of parameters
    (param("mut Int"), "1:9", "'mut' belongs to a buffer type, such as mut F32[]; nothing else that is passed can be changed"),
    (param("mut F32"), "1:9", "'mut' belongs to a buffer type, such as mut F32[]"),
    (param("mut Bytes"), "1:9", "'mut' belongs to a buffer type, such as mut F32[]; Bytes and Samples can be changed without it"),
    (param("mut mut F32[]"), "1:9", "'mut' belongs to a buffer type"),
    (param("mut"), "1:9", "expected a type (Int, Text, Bool, Bytes, Samples, File or a record declared above) but found 'mut'"),
    (param("U8"), "1:9", "U8 is only the type of an element, as in U8[]; a value of it is an Int"),
    (param("U64"), "1:9", "U64 is only the type of an element"),
    (param("Int[]"), "1:12", "expected ',' or ')' but found '['"),
    (param("Bool[]"), "1:13", "expected ',' or ')' but found '['"),
    (param("Text[]"), "1:13", "expected ',' or ')' but found '['"),
    (param("Bytes[]"), "1:14", "expected ',' or ')' but found '['"),
    (param("mut Int[]"), "1:9", "'mut' belongs to a buffer type"),
    (param("U128[]"), "1:9", "expected a type (Int, Text, Bool, Bytes, Samples, File or a record declared above) but found 'U128'; a context of the C program is a Host; "
                             "F32 and F64 are types too, and F32[] or mut U8[] are buffers"),
    (param("F32[4]"), "1:13", "a parameter is a buffer of any length; write F32[]"),
    (param("mut U8[N]"), "1:16", "a parameter is a buffer of any length; write mut U8[]"),
    (param("F32[][]"), "1:14", "expected ',' or ')' but found '['"),
    (param("F32["), "1:13", "a parameter is a buffer of any length; write F32[]"),
    ({"root": "record R { x: Int }\nfn f(x: R[]) -> Int { return 1; }"}, "2:10", "expected ',' or ')' but found '['"),
    ({"root": "record U8 { x: Int }\nfn f(x: U8[]) -> Int { return 1; }"}, "2:11", "expected ',' or ')' but found '['"),
    ({"root": "record R { x: F32[] }\nfn f(x: R) -> Int { return 1; }"}, "1:18", "expected ',' or '}' but found '['"),
    ({"root": "record R { x: U8 }\nfn f(x: R) -> Int { return 1; }"}, "1:15", "a field must be Int, Bool, F32 or F64, but found 'U8'"),
    ({"root": "fn f(x: Int) -> F32[] { return 1; }"}, "1:17", "only a parameter can have type F32[], and only 'var NAME: F32[8];' declares an array"),
    ({"root": "fn f(x: Int) -> mut U8[] { return 1; }"}, "1:17", "expected a type (Int, Text, Bool or a record declared above) but found 'mut'"),
    ({"root": "fn f(x: Int) -> U16 { return 1; }"}, "1:17", "U16 is only the type of an element"),
    (body("let x: F32[] = d;"), "6:8", "only a parameter can have type F32[]"),
    (body("let x: F32[4];"), "6:8", "only a parameter can have type F32[], and only 'var NAME: F32[8];' declares an array"),
    (body("let x: U8 = 1;"), "6:8", "U8 is only the type of an element"),
    (body("var x: I64 = 1;"), "6:8", "I64 is only the type of an element"),
    # ---------- a read-only buffer cannot be changed, also not by a function that it is passed to
    (body("s[0] = 1.0;"), "6:1", "'s' is F32[], which cannot be changed; the type of a buffer that can be is mut F32[]"),
    (body("c[0] = 1;"), "6:1", "'c' is U8[], which cannot be changed; the type of a buffer that can be is mut U8[]"),
    (body("g(s, d, b, w);"), "6:3", "argument 1 of g(d: mut F32[], s: F32[], b: Bytes, w: Samples) must be mut F32[] but is F32[], which cannot be changed"),
    (body("g(s[0..1], d, b, w);"), "6:3", "must be mut F32[] but is F32[], which cannot be changed"),
    (body("g(T, d, b, w);"), "6:3", "must be mut F32[] but is F32[3], which cannot be changed"),
    (body("g(d, s, c, w);"), "6:9", "argument 3 of g(d: mut F32[], s: F32[], b: Bytes, w: Samples) must be Bytes but is U8[], which cannot be changed"),
    (body("g(d, s, bytes(t), w);"), "6:9", "must be Bytes but is U8[], which cannot be changed"),
    (body("drop u(b, c);"), "6:11", "argument 2 of u(b: U8[], o: mut U8[]) must be mut U8[] but is U8[], which cannot be changed"),
    (body("T[0] = 1.0;"), "6:1", "'T' is a constant and cannot be assigned"),
    (body("T = 1.0;"), "6:1", "'T' is a constant and cannot be assigned"),
    ({"root": "fn f(h: File, b: U8[]) -> Int { return write_at(h, b, 0, 1); }"}, "1:52", "argument 2 of write_at(file, bytes, offset, count) must be Bytes but is U8[]"),
    ({"root": "fn f(h: File, b: U8[]) -> Int { return read_at(h, b[0..1], 0, 1); }"}, "1:51", "must be Bytes but is U8[]"),
    # ---------- element types must match
    (body("g(z, s, b, w);"), "6:3", "must be mut F32[] but is mut F64[]"),
    (body("g(b, s, b, w);"), "6:3", "must be mut F32[] but is Bytes"),
    (body("g(d, 1.0, b, w);"), "6:6", "must be F32[] but is F64"),
    (body("g(d, s, w, w);"), "6:9", "must be Bytes but is Samples"),
    (body("g(d, t, b, w);"), "6:6", "must be F32[] but is Text"),
    (body("d[0] = 1;"), "6:8", "an element of 'd' is F32, but this value is Int; f32(...) and f64(...) convert, and a literal needs a point: 2.0"),
    (body("d[0] = z[0];"), "6:8", "an element of 'd' is F32, but this value is F64; f32(...) and f64(...) convert"),
    (body("b[0] = 1.0;"), "6:8", "an element of 'b' is Int, but this value is F64; trunc(...) and round_even(...) give an Int"),
    (body("let x: F64 = d[0];"), "6:14", "'x' is declared F64 but its value is F32"),
    (body("let x = d[0] + z[0];"), "6:14", "'+' needs both sides to have the same type, but the left is F32 and the right is F64"),
    (body("d[0.5] = 1.0;"), "6:3", "an index must be Int but is F64"),
    (body("d[0] = 1e39;"), "6:8", "1e39 is too large for F32"),
    # ---------- a buffer and its parts are only passed
    (body("let x = d;"), "6:9", "'d' is a buffer; use an element of it, its len, or pass it to a function"),
    (body("d = d;"), "6:1", "'d' is a buffer and cannot be assigned as a whole; assign its elements"),
    (body("if d == d { }"), "6:4", "'d' is a buffer"),
    (body("return d[0..1];"), "6:8", SLICE),
    (body("let x = s[0..1];"), "6:9", SLICE),
    (body("let x = h(b[0..1]);"), "6:11", "argument 1 of h(n: Int) must be Int but is Bytes"),
    (body("d[0..1] = 1.0;"), "6:1", "a slice cannot be assigned; copy(...) and fill(...) change several elements"),
    (body("d[0..1] = s[0..1];"), "6:1", "a slice cannot be assigned"),
    (body("let x = d[0..1][0];"), "6:16", "expected ';' but found '['"),
    (body("g(d[0..2][0..1], s, b, w);"), "6:10", "expected ',' or ')' but found '['"),
    (body("g(d[p..1], s, b, w);"), "6:5", "the start of a slice must be Int but is Bool"),
    (body("g(d[0..1.5], s, b, w);"), "6:8", "the end of a slice must be Int but is F64"),
    (body("g(d[..1], s, b, w);"), "6:5", "expected an expression but found '..'"),
    (body("g(d[0..], s, b, w);"), "6:8", "expected an expression but found ']'"),
    (body("g(d[0..1..2], s, b, w);"), "6:9", "expected ']' but found '..'"),
    (body("let x = len(a[0..1]);"), "6:13", "'a' is Int; only Bytes and Samples have elements, and buffers such as F32[]"),
    (body("let x = len(t[0..1]);"), "6:13", "'t' is Text; only Bytes and Samples have elements"),
    (body("let x = len(e[0..1]);"), "6:13", "'e' is R; only Bytes and Samples have elements"),
    (body("let x = len(y[0..1]);"), "6:13", "unknown name 'y'"),
    (body("let x = len(1);"), "6:13", "argument 1 of len(buffer) must be a Bytes or Samples parameter but is Int; other buffers, such as F32[], have a length too"),
    # ---------- bytes, text_len, text_is. There is no way from bytes to a Text.
    (body("let x = bytes(t);"), "6:9", "bytes(...) can only be passed to a function, for a U8[]"),
    (body("drop bytes(t);"), "6:6", "bytes(...) can only be passed to a function, for a U8[]"),
    (body("bytes(t);"), "6:1", "bytes(...) can only be passed to a function"),
    (body("let x = bytes(t)[0];"), "6:17", "expected ';' but found '['"),
    (body("let x = len(bytes(t)[0..1]);"), "6:21", "expected ',' or ')' but found '['"),
    (body("let x = len(bytes(b));"), "6:19", "argument 1 of bytes(text) must be Text but is Bytes"),
    (body("let x = len(bytes(1));"), "6:19", "argument 1 of bytes(text) must be Text but is Int"),
    (body("g(d, bytes(t), b, w);"), "6:6", "must be F32[] but is U8[]"),
    (body("let x = text_len(t);"), "6:18", "argument 1 of text_len(buffer) must be U8[] but is Text"),
    (body("let x = text_len(w);"), "6:18", "argument 1 of text_len(buffer) must be U8[] but is Samples"),
    (body("let x = text_len(s);"), "6:18", "must be U8[] but is F32[]"),
    (body("let x = text_is(t, b);"), "6:17", "argument 1 of text_is(buffer, text) must be U8[] but is Text"),
    (body("let x = text_is(b, b);"), "6:20", "argument 2 of text_is(buffer, text) must be Text but is Bytes"),
    (body('let x: Int = text_is(b, "a");'), "6:14", "'x' is declared Int but its value is Bool"),
    # text(b) of the first version of the proposal, and the program for which it was removed
    ({"root": "fn probe(t: Text, b: Bytes) -> Bool { b[0] = 65; return t == \"\"; }\nfn f(b: Bytes) -> Bool { return probe(text(b), b); }"}, "2:43", "unknown function 'text'"),
    ({"root": "fn probe(t: Text, b: Bytes) -> Bool { b[0] = 65; return t == \"\"; }\nfn f(b: Bytes) -> Bool { return probe(b, b); }"}, "2:39", "argument 1 of probe(t: Text, b: Bytes) must be Text but is Bytes"),
    (body("let x: Text = b;"), "6:15", "'b' is a buffer"),
    (body("if t == b { }"), "6:9", "'b' is a buffer"),
    (body("if t == bytes(t) { }"), "6:9", "bytes(...) can only be passed to a function"),
    # ---------- arrays
    (body("var x: U8[0];"), "6:11", "a size must be 1 or more, but this one is 0"),
    (body("var x: U8[-1];"), "6:11", "a size must be 1 or more, but this one is -1"),
    (body("var x: U8[N - 4];"), "6:11", "a size must be 1 or more, but this one is 0"),
    (body("var x: U8[];"), "6:11", "expected the size, which is an Int constant"),
    (body("var x: U8[a];"), "6:11", SIZE + "'a' above"),
    (body("var x: U8[y];"), "6:11", SIZE + "'y' above"),
    (body("var x: U8[N + a];"), "6:15", "unknown name 'a'"),
    (body("var x: U8[1.5];"), "6:11", "a size must be Int but is F64"),
    (body("var x: U8[p];"), "6:11", SIZE + "'p' above"),
    (body("var x: U8[h(1)];"), "6:11", "an Int constant is made of Int literals"),
    (body("var x: U8[len(T)];"), "6:11", "an Int constant is made of Int literals"),
    (body("var x: U8[T[0]];"), "6:11", "a size must be Int but is F32"),
    (body("var x: U8[1 / 0];"), "6:13", "division by zero in a constant"),
    (body("var x: F32[4][2];"), "6:14", "an array has only one dimension"),
    (body("var x: F32[4] = 0.0;"), "6:15", "an array has no value here: its elements start as 0; copy(...) and fill(...) change them"),
    (body("var x: F32[4]"), "7:1", "expected ';' but found 'return'"),
    (body("var x: Bool[4];"), "6:12", "expected '=' but found '['"),
    (body("var x: Int[4];"), "6:11", "expected '=' but found '['"),
    (body("var x: R[4];"), "6:9", "expected '=' but found '['"),
    (body("var x: Bytes[4];"), "6:8", "only a parameter can have type Bytes"),
    (body("var x: mut F32[4];"), "6:8", "expected a type (Int, Text, Bool or a record declared above) but found 'mut'"),
    (body("var x[4]: F32;"), "6:6", "expected '=' but found '['"),
    (body("var x: F32[4]; x = d;"), "6:16", "'x' is a buffer and cannot be assigned as a whole; assign its elements"),
    (body("var x: F32[4]; let y = x;"), "6:24", "'x' is a buffer"),
    (body("var x: F32[4]; return x;"), "6:23", "'x' is a buffer"),
    (body("var x: F32[4]; x[0] = 1;"), "6:23", "an element of 'x' is F32, but this value is Int"),
    (body("var d: F32[4];"), "6:5", "'d' is already defined at line 5, column 6"),
    (body("if p { var x: F32[4]; } x[0] = 1.0;"), "6:25", "unknown name 'x'"),
    (body("var x: F32[N]; g(x, x, b, x);"), "6:27", "argument 4 of g(d: mut F32[], s: F32[], b: Bytes, w: Samples) must be Samples but is F32[4]"),
    (body("var x: U8[65537];"), "6:11", "the arrays of a function can have 65536 bytes, and with this one it would be more"),
    (body("var x: F64[8193];"), "6:12", "the arrays of a function can have 65536 bytes, and with this one it would be more"),
    (body("var x: U64[9223372036854775807];"), "6:12", "the arrays of a function can have 65536 bytes"),
    (body("if p { var x: F64[4096]; } else { var y: F64[4096]; } var x: U8[1];"), "6:65", "the arrays of a function can have 65536 bytes"),
    # ---------- tables
    (const("const X: U8[2] = [1];"), "1:20", "there are 1 elements, but the type says 2"),
    (const("const X: U8[2] = [1, 2, 3];"), "1:25", "there are more elements than the 2 of the type"),
    (const("const X: U8[2] = [1, 2,];"), "1:24", "there are more elements than the 2 of the type"),
    (const("const X: U8[2] = [1,];"), "1:21", "expected an expression but found ']'"),
    (const("const X: U8[2] = [];"), "1:19", "expected an expression but found ']'"),
    (const("const X: U8[] = [1];"), "1:13", "expected the size, which is an Int constant"),
    (const("const X: U8[0] = [];"), "1:13", "a size must be 1 or more, but this one is 0"),
    (const("const X: U8[4097] = [1];"), "1:13", "a table has at most 4096 elements"),
    (const("const X: U8[2][2] = [1];"), "1:15", "an array has only one dimension"),
    (const("const X: U8 = 1;"), "1:8", "expected '=' but found ':' (only a table has a type: const NAME: F32[2] = [0.5, 1.0];)"),
    (const("const X: F64 = 1.0;"), "1:8", "expected '=' but found ':'"),
    (const("const X: Bool[1] = [true];"), "1:8", "expected '=' but found ':'"),
    (const("const X: Text[1] = [\"a\"];"), "1:8", "expected '=' but found ':'"),
    (const("const X: mut U8[1] = [1];"), "1:8", "expected '=' but found ':'"),
    (const("const X: Bytes = [1];"), "1:8", "expected '=' but found ':'"),
    (const("const X = [1];"), "1:11", "expected an expression but found '['"),
    (const("const X: U8[1] = 1;"), "1:18", "expected '[' and the elements of the table but found '1'"),
    (const("const X: U8[1] = [1]"), "2:1", "expected ';' but found 'fn'"),
    (const("const X: U8[1] = [256];"), "1:19", "256 does not fit U8"),
    (const("const X: U8[3] = [0, 255, -1];"), "1:27", "-1 does not fit U8"),
    (const("const X: I8[2] = [-128, 128];"), "1:25", "128 does not fit I8"),
    (const("const X: I8[1] = [-129];"), "1:19", "-129 does not fit I8"),
    (const("const X: U16[1] = [65536];"), "1:20", "65536 does not fit U16"),
    (const("const X: I16[1] = [0x8000];"), "1:20", "32768 does not fit I16"),
    (const("const X: U32[1] = [1 << 32];"), "1:20", "4294967296 does not fit U32"),
    (const("const X: I32[1] = [1 << 31];"), "1:20", "2147483648 does not fit I32"),
    (const("const X: I32[1] = [-2147483649];"), "1:20", "-2147483649 does not fit I32"),
    (const("const X: I64[1] = [9223372036854775807 + 1];"), "1:40", "Int overflow in a constant"),
    (const("const X: U64[1] = [9223372036854775808];"), "1:20", "Int literal is out of range"),
    (const("const X: U8[1] = [1.0];"), "1:19", "an element of this table must be Int but is F64; trunc(...) and round_even(...) give an Int"),
    (const("const X: F32[2] = [1.0, 2];"), "1:25", "an element of this table must be F32 but is Int; f32(...) and f64(...) convert, and a literal needs a point: 2.0"),
    (const("const X: F32[1] = [1e39];"), "1:20", "1e39 is too large for F32"),
    (const("const X: F32[1] = [1e-50];"), "1:20", "1e-50 is too small for F32"),
    (const("const X: F32[1] = [0.5 + 0.5];"), "1:20", "a float in a table is one literal, such as 0.5 or -1e-10"),
    (const("const H = 0.5;\nconst X: F32[1] = [H];"), "2:20", "a float in a table is one literal"),
    (const("const X: F32[1] = [(0.5)];"), "1:21", "a float in a table is one literal"),
    (const("const X: U8[1] = [\"a\"];"), "1:19", "an element of this table must be Int but is Text"),
    (const("const X: U8[1] = [true];"), "1:19", "an element of this table must be Int but is Bool"),
    (const("const X: U8[1] = [y];"), "1:19", "unknown name 'y'"),
    (const("const X: U8[1] = [X[0]];"), "1:19", "unknown name 'X'"),
    (const("const X: U8[1] = [1];\nconst Y = X[0];"), "2:11", "an Int constant is made of Int literals"),
    (const("const X: U8[1] = [1];\nconst Y: U8[1] = [X[0]];"), "2:19", "an Int constant is made of Int literals"),
    (const("const X: U8[1] = [1];\nconst Y = X;"), "2:11", "'X' is a buffer"),
    (const("const X: U8[1] = [1];\nconst X = 2;"), "2:7", "constant 'X' is already declared at line 1, column 7"),
    (const("const X: U8[1] = [1];\nrecord X { a: Int }"), "2:8", "'X' cannot be the name of a constant and of a record"),
    ({"root": "const X: U8[1] = [1];\nfn f(X: Int) -> Int { return 1; }"}, "2:6", "'X' is a constant; parameters, variables and loop indexes need other names"),
    ({"root": "const X: U8[1] = [1];\nfn f(a: Int) -> Int { var X: U8[1]; return 1; }"}, "2:27", "'X' is a constant"),
    ({"root": "const X: U8[1] = [1];\nfn f(a: Int) -> Int { return X; }"}, "2:30", "'X' is a buffer; use an element of it"),
    ({"root": "const X: U8[1] = [1];\nfn f(a: Int) -> Int { return X.a; }"}, "2:30", "'X' is a table of constants; it has no fields"),
    ({"root": "const X: U8[1] = [1];\nfn f(a: Int) -> Int { X[a..a] = 1; return 1; }"}, "2:23", "'X' is a constant and cannot be assigned"),
    ({"root": "fn f(a: Int) -> Int { return X[0]; }\nconst X: U8[1] = [1];"}, "1:30", "unknown name 'X'"),
    ({"root": "use a;\nfn f(n: Int) -> Int { return X[0]; }", "a": "use b;\nconst Y = 1;", "b": "const X: U8[1] = [1];"}, "2:30", "constant 'X' is in module 'b'; to name it here, add: use b;"),
    ({"root": "use a;\nuse b;", "a": "const X: U8[1] = [1];", "b": "const X = 1;"}, "2:5", "modules 'a' and 'b' both declare the constant 'X'; one file cannot use both"),
    # ---------- copy and fill as calls. What they accept as elements is in NUMBERS_ONLY.
    (body("let x = copy(d, s);"), "6:9", "function 'copy' has no result; its call is a statement: copy(...);"),
    (body("return fill(d, 1.0);"), "6:8", "function 'fill' has no result; its call is a statement: fill(...);"),
    (body("drop copy(d, s);"), "6:6", "function 'copy' has no result to drop; write: copy(...);"),
    (body("copy(d);"), "6:7", "too few arguments; the call is copy(to, from)"),
    (body("fill(d, 1.0, 2);"), "6:14", "too many arguments; the call is fill(buffer, value)"),
    (body("copy(s, d);"), "6:6", "argument 1 of copy(to, from) is F32[], which cannot be changed"),
    (body("copy(T, d);"), "6:6", "argument 1 of copy(to, from) is F32[3], which cannot be changed"),
    (body("copy(bytes(t), b);"), "6:6", "argument 1 of copy(to, from) is U8[], which cannot be changed"),
    (body("fill(s[0..1], 1.0);"), "6:6", "argument 1 of fill(buffer, value) is F32[], which cannot be changed"),
    (body("copy(d, z);"), "6:9", "argument 2 of copy(to, from) must be a buffer of F32, like argument 1, but is mut F64[]"),
    (body("copy(b, w);"), "6:9", "argument 2 of copy(to, from) must be a buffer of U8, like argument 1, but is Samples"),
    (body("fill(d, 1);"), "6:9", "argument 2 of fill(buffer, value) must be F32 for elements of type F32 but is Int; f32(...) and f64(...) convert, and a literal needs a point: 2.0"),
    (body("fill(b, 0.0);"), "6:9", "argument 2 of fill(buffer, value) must be Int for elements of type U8 but is F64; trunc(...) and round_even(...) give an Int"),
    (body("fill(d, d);"), "6:9", "'d' is a buffer"),
    (body("fill(d, 1e39);"), "6:9", "1e39 is too large for F32"),
]

# K2-1: copy and fill are only for buffers of numbers. Nothing else has a buffer yet; what comes later starts as refused.
NUMBERS_ONLY = [
    (f"{call};", at, message) for call, at, message in [
        ("copy(t, t)", 6, "argument 1 of copy(to, from) must be a buffer of numbers but is Text"),
        ("copy(e, e)", 6, "argument 1 of copy(to, from) must be a buffer of numbers but is R"),
        ("copy(a, a)", 6, "argument 1 of copy(to, from) must be a buffer of numbers but is Int"),
        ("copy(p, p)", 6, "argument 1 of copy(to, from) must be a buffer of numbers but is Bool"),
        ("copy(1.0, 2.0)", 6, "argument 1 of copy(to, from) must be a buffer of numbers but is F64"),
        ("copy(d[0], s[0])", 6, "argument 1 of copy(to, from) must be a buffer of numbers but is F32"),
        ("copy(ctx, ctx)", 6, "argument 1 of copy(to, from) must be a buffer of numbers but is Host"),
        ("copy(h, h)", 6, "argument 1 of copy(to, from) must be a buffer of numbers but is File"),
        ("copy(b, t)", 9, "argument 2 of copy(to, from) must be a buffer of U8, like argument 1, but is Text"),
        ("copy(d, e)", 9, "argument 2 of copy(to, from) must be a buffer of F32, like argument 1, but is R"),
        ("copy(d, s[0])", 9, "argument 2 of copy(to, from) must be a buffer of F32, like argument 1, but is F32"),
        ("copy(d, 1.0)", 9, "argument 2 of copy(to, from) must be a buffer of F32, like argument 1, but is F64"),
        ("fill(t, 0)", 6, "argument 1 of fill(buffer, value) must be a buffer of numbers but is Text"),
        ("fill(e, 0)", 6, "argument 1 of fill(buffer, value) must be a buffer of numbers but is R"),
        ("fill(a, 0)", 6, "argument 1 of fill(buffer, value) must be a buffer of numbers but is Int"),
        ("fill(ctx, 0)", 6, "argument 1 of fill(buffer, value) must be a buffer of numbers but is Host"),
        ("fill(h, 0)", 6, "argument 1 of fill(buffer, value) must be a buffer of numbers but is File"),
        ("fill(b, p)", 9, "argument 2 of fill(buffer, value) must be Int for elements of type U8 but is Bool"),
        ("fill(b, t)", 9, "argument 2 of fill(buffer, value) must be Int for elements of type U8 but is Text"),
        ("fill(d, e)", 9, "argument 2 of fill(buffer, value) must be F32 for elements of type F32 but is R"),
    ]
]
NUMBERS_ONLY_HEAD = "record R { x: Int }\nfn f(d: mut F32[], s: F32[], b: Bytes, t: Text, a: Int, p: Bool, e: R, h: File, ctx: Host) {\n"

# Valid programs with a surprising form, and what check prints.
VALID = [
    ("fn f(x: mut F32[], y: F32[], b: mut U8[], c: Bytes) { }", "fn f(x: mut F32[], y: F32[], b: mut U8[], c: Bytes)"),
    ("fn f(x: mut // mut\n U8 // [\n [ ], y: I64[\n]) { }", "fn f(x: mut U8[], y: I64[])"),
    ("fn g(b: Bytes, w: Samples) { }\nfn f(b: mut U8[], w: mut I16[]) { g(b, w); g(b[0..1], w[0..1]); }", "fn f(b: mut U8[], w: mut I16[])"),
    ("fn g(b: mut U8[], w: mut I16[], c: U8[]) { }\nfn f(b: Bytes, w: Samples) { g(b, w, b); }", "fn f(b: Bytes, w: Samples)"),
    # The new words are names, next to their new meaning.
    ("record mut { x: Int }\nfn f(m: mut, x: mut U8[]) -> Int { x[0] = m.x; return x[m.x]; }", "fn f(m: mut, x: mut U8[]) -> Int"),
    ("fn mut(mut: mut U8[]) -> Int { mut[0] = 1; let x = mut[0]; return x; }\nfn f(x: mut U8[]) -> Int { return mut(x); }", "fn f(x: mut U8[]) -> Int"),
    ("record U8 { x: Int }\nfn f(U16: U8, U32: U16[]) -> Int { return U32[U16.x]; }", "fn f(U16: U8, U32: U16[]) -> Int"),
    ("fn copy(a: Int) -> Int { return a; }\nfn fill(b: Bytes) { }\nfn f(b: Bytes) -> Int { fill(b); return copy(1); }", "fn f(b: Bytes) -> Int"),
    ("fn bytes(a: Int) -> Int { return a; }\nfn text_len(t: Text) -> Int { return bytes(1); }\nfn text_is(t: Text) -> Int { return text_len(t); }", "fn text_is(t: Text) -> Int"),
    ("fn f(copy: mut U8[], fill: Int, bytes: Text, text_len: U8[]) { copy(copy, text_len); fill(copy, fill); copy(copy, bytes(bytes)); }", "fn f(copy: mut U8[], fill: Int, bytes: Text, text_len: U8[])"),
    ("const N = 2;\nfn f() -> Int { var N8: U8[N * 0x8 - 1]; var a: I32[(1 << N) + 1]; return len(N8) * 10 + len(a); }", "fn f() -> Int"),
    ("fn f() -> Int { for i in 0..3 { var a: U8[65536]; if a[i] == 0 { a[i] = 1; return len(a); } } return 0; }", "fn f() -> Int"),
    ("const A: F64[2]=[-0.0,1e-10];const B:U64[1]=[-1];fn f()->Int{return len(A)+B[0];}", "fn f() -> Int"),
]

def sha_like():
    w = list(range(1, 17))
    for i in range(16, 80):
        w.append((w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16]) << 1 & 0xFFFFFFFF)
    return w[79]


def total(values):
    t = 0.0
    for v in values:
        t = F32.add(t, v)
    return t


SHA_LIKE = sha_like()
Q = ["0.50979558", "0.60134489", "-0.0", "2.56291545"]
QF = [-F32.literal(t[1:]) if t[0] == "-" else F32.literal(t) for t in Q]
QS = F32.sub(total(QF), total(QF[1:]))
F = [0.5, -1.25, 3.0, 0.0, 100.0, -0.0, 1e-20, 65536.0, 7.5, -8.0]
ONES = [1.0] * 10

# What the calls are about, the program, and (function, arguments, result or Status, what the buffers that can be written have after the call if they change).
CALLS = [
    ("kernels", """
fn ramp(d: mut F32[], s: F32[], start: F32, step: F32, k: Int, n: Int) { for i in 0..n { d[i] = d[i] + s[i] * (start + step * f32(k + i)); } }
fn gain(d: mut F32[], s: F32[], g: F32) -> Int { for i in 0..len(s) { d[i] = d[i] + s[i] * g; } return len(d); }
fn sum(s: F64[]) -> F64 { var t = 0.0; for i in 0..len(s) { t = t + s[i]; } return t; }""",
     [("ramp", (ONES, F, 1.0, 0.5, 0, 10), 0, [1 + x * (1 + 0.5 * i) for i, x in enumerate([0.5, -1.25, 3.0, 0.0, 100.0, 0.0, 0.0, 65536.0, 7.5, -8.0])]),
      ("ramp", (ONES[:9], F, 1.0, 0.0, 5, 10), INDEX, [1.5, -0.25, 4.0, 1.0, 101.0, 1.0, 1.0, 65537.0, 8.5]), ("ramp", (ONES, F[:2], 1.0, 0.0, MAX, 10), OVERFLOW, [1.5] + ONES[1:]),
      ("ramp", (ONES, F, 1.0, 0.0, MAX - 20, 10), 0, [1.5, -0.25, 4.0, 1.0, 101.0, 1.0, 1.0, 65537.0, 8.5, -7.0]), ("ramp", (NULL, NULL, 1.0, 1.0, 0, 0), 0), ("ramp", (NULL, F, 1.0, 1.0, 0, 1), INDEX),
      ("gain", (ONES, F, 2.0), 10, [2.0, -1.5, 7.0, 1.0, 201.0, 1.0, 1.0, 131073.0, 16.0, -15.0]), ("gain", (NULL, NULL, 2.0), 0), ("sum", ([0.5, 0.25, 1e300],), 1e300), ("sum", (NULL,), 0.0)]),

    ("one element", """
fn wide(q: mut U64[], i: Int, v: Int) -> Int { q[i] = v; return q[i]; }
fn less(q: U64[]) -> Bool { return q[0] < 0 and q[0] == -1 and q[0] >> 60 == -1 and q[0] / 2 == 0; }
fn to_float(q: U64[]) -> F64 { return f64(q[0]); }
fn both(b: Bytes, c: mut U8[], i: Int) -> Int { b[i] = 200; c[i] = c[i] + 55; return b[i]; }""",
     [("wide", ([1, 2], 1, -1), -1, [1, -1]), ("wide", ([1, 2], 0, MIN), MIN, [2**63, 2]), ("wide", ([1, 2], 2, MIN), INDEX), ("wide", ([1, 2], -1, 0), INDEX), ("less", ([2**64 - 1],), True), ("to_float", ([2**64 - 1],), -1.0),
      ("to_float", ([2**63],), -(2.0**63)), ("both", ([1, 2], Part(0, 0, 2), 1), 255, [1, 255]), ("both", ([1, 2], [1, 2], 1), 200, [1, 200], [1, 57])]),

    ("slices", """
fn size(x: F32[], from: Int, to: Int) -> Int { return len(x[from..to]); }
fn whole(x: F32[]) -> Int { return len(x[0..len(x)]); }
fn put(d: mut F32[], v: F32) { d[0] = v; }
fn place(d: mut F32[], from: Int, to: Int, v: F32) { put(d[from..to], v); }
fn total(b: U8[]) -> Int { var t = 0; for i in 0..len(b) { t = t + b[i]; } return t; }
fn parts(b: Bytes, by: Int) -> Int { var t = 0; for at in 0..len(b) step by { t = t * 100 + total(b[at..min(at + by, len(b))]); } return t; }
fn literal(b: Bytes) -> Int { return total(b[0..2]) + total(b[1..2]) + total(b[2..2]); }
fn nested(b: Bytes) -> Int { return total(b[b[0]..b[b[0]]]); }""",
     [("size", (F, 0, 10), 10), ("size", (F, 3, 3), 0), ("size", (F, 10, 10), 0), ("size", (F, 2, 9), 7), ("size", (F, -1, 3), INDEX), ("size", (F, 0, 11), INDEX), ("size", (F, 4, 3), INDEX), ("size", (F, 11, 11), INDEX),
      ("size", (F, MIN, MAX), INDEX), ("size", (F, MAX, MIN), INDEX), ("size", (F, 0, MAX), INDEX), ("size", (F, MIN, 0), INDEX), ("size", (F, 0, -1), INDEX), ("size", (NULL, 0, 0), 0), ("size", (NULL, 0, 1), INDEX), ("size", (NULL, 1, 1), INDEX),
      ("size", (NULL, -1, 0), INDEX), ("whole", (NULL,), 0), ("whole", (F,), 10), ("place", (F, 2, 3, 9.0), 0, F[:2] + [9.0] + F[3:]), ("place", (F, 9, 10, 9.0), 0, F[:9] + [9.0]), ("place", (F, 10, 10, 9.0), INDEX), ("place", (F, 2, 2, 9.0), INDEX),
      ("place", (NULL, 0, 0, 9.0), INDEX), ("place", (F, 3, 2, 9.0), INDEX), ("parts", ([1, 2, 3, 4, 5], 2), 30705), ("parts", ([1, 2, 3], 5), 6), ("parts", (NULL, 5), 0), ("literal", ([1, 2, 3],), 5), ("literal", ([1],), INDEX), ("nested", ([1, 3, 4],), 7),
      ("nested", ([2, 9, 1],), INDEX), ("nested", ([9, 9, 1],), INDEX)]),

    ("the order of evaluation: each argument is complete, with its checks, before the next", """
fn note(log: Bytes, id: Int, give: Int) -> Int { log[0] = log[0] + 1; log[log[0]] = id; return give; }
fn take(a: U8[], x: Int, b: U8[]) -> Int { return len(a) * 100 + x * 10 + len(b); }
fn order(log: Bytes, b: Bytes, op: Int, d: Int) -> Int {
    if op == 0 { return take(b[note(log, 1, 1)..note(log, 2, 3)], note(log, 3, 5), b[note(log, 4, 0)..note(log, 5, 4)]); }
    if op == 1 { return take(b[note(log, 1, 3)..note(log, 2, 1)], note(log, 3, 5), b[note(log, 4, 0)..note(log, 5, 4)]); }     // the first slice stops
    if op == 2 { return take(b[note(log, 1, 1)..note(log, 2, 3)], note(log, 3, 5), b[note(log, 4, 0)..note(log, 5, 99)]); }    // the second one does
    if op == 3 { return take(b[note(log, 1, 1)..note(log, 2, 3)], note(log, 3, 5) / d, b[note(log, 4, 0)..note(log, 5, 4)]); }
    if op == 4 { copy(b[note(log, 1, 0)..note(log, 2, 9)], b[note(log, 3, 0)..note(log, 4, 1)]); }
    if op == 5 { copy(b[note(log, 1, 0)..note(log, 2, 2)], b[note(log, 3, 0)..note(log, 4, 1)]); }
    if op == 6 { fill(b[note(log, 1, 0)..note(log, 2, 9)], note(log, 3, 0)); }
    if op == 7 { fill(b[note(log, 1, 0)..note(log, 2, 2)], note(log, 3, 256)); }
    if op == 8 { b[note(log, 1, 99)] = note(log, 2, 256); }        // both, then the index, then the value
    if op == 9 { b[note(log, 1, 1)] = note(log, 2, 256); }
    if op == 10 { return len(b[note(log, 1, 1)..note(log, 2, 2)]) + b[note(log, 3, 0)]; }
    return 7;
}
fn seen(b: Bytes) -> Text { b[2] = 65; return "ab"; }
fn seen_zero(b: Bytes) -> Text { b[1] = 0; return "a"; }
fn compare(b: Bytes) -> Bool { return text_is(b, seen(b)); }              // the text is read after both
fn compare_zero(b: Bytes) -> Bool { return text_is(b, seen_zero(b)); }
fn change(w: mut I32[]) -> Int { w[0] = w[0] * 2; return w[0]; }
fn snapshot(w: mut I32[]) -> Int { return w[0] + change(w) * 100 + w[0] * 10000; }
fn snapshot_array() -> Int { var w: I32[2]; w[0] = 3; return w[0] + change(w) * 100 + w[0] * 10000; }
fn ends(w: mut I32[]) -> Int { return len(w[w[0]..change(w)]) * 100 + len(w[w[0]..change(w)]); }""",
     [("order", (bytes(9), b"abcde", 0, 1), 254, bytes([5, 1, 2, 3, 4, 5, 0, 0, 0])), ("order", (bytes(9), b"abcde", 1, 1), INDEX, bytes([2, 1, 2] + [0] * 6)), ("order", (bytes(9), b"abcde", 2, 1), INDEX, bytes([5, 1, 2, 3, 4, 5, 0, 0, 0])),
      ("order", (bytes(9), b"abcde", 3, 0), DIV_ZERO, bytes([3, 1, 2, 3] + [0] * 5)), ("order", (bytes(9), b"abcde", 4, 0), INDEX, bytes([2, 1, 2] + [0] * 6)), ("order", (bytes(9), b"abcde", 5, 0), INDEX, bytes([4, 1, 2, 3, 4] + [0] * 4)),
      ("order", (bytes(9), b"abcde", 6, 0), INDEX, bytes([2, 1, 2] + [0] * 6)), ("order", (bytes(9), b"abcde", 7, 0), NARROW, bytes([3, 1, 2, 3] + [0] * 5)), ("order", (bytes(9), b"abcde", 8, 0), INDEX, bytes([2, 1, 2] + [0] * 6)),
      ("order", (bytes(9), b"abcde", 9, 0), NARROW, bytes([2, 1, 2] + [0] * 6)), ("order", (bytes(9), b"\5bcde", 10, 0), 6, bytes([3, 1, 2, 3] + [0] * 5)),
      ("compare", (b"ab\0",), INDEX, b"abA"), ("compare", (b"ab\0\0",), False, b"abA\0"), ("compare_zero", (b"abc",), True, b"a\0c"),
      ("snapshot", ([3],), 3 + 600 + 60000, [6]), ("snapshot_array", (), 60603), ("ends", ([1, 0, 0, 0],), 1 * 100 + 2, [4, 0, 0, 0])]),

    ("bytes, text_len and text_is", """
fn count(t: Text) -> Int { return len(bytes(t)); }
fn sum(b: U8[]) -> Int { var t = 0; for i in 0..len(b) { t = t + b[i]; } return t; }
fn of(t: Text, p: Bool) -> Int { return sum(bytes(if p then t else "AB")); }
fn store(b: Bytes, t: Text) { copy(b[0..len(bytes(t))], bytes(t)); fill(b[len(bytes(t))..len(b)], 0); }
fn length(b: U8[]) -> Int { return text_len(b); }
fn is(b: U8[], t: Text) -> Bool { return text_is(b, t); }
fn part(b: Bytes, from: Int, to: Int) -> Bool { return text_is(b[from..to], "bc"); }
fn literal() -> Bool { return text_is(bytes("a"), "a"); }
fn last(b: U8[]) -> Int { return b[text_len(b)]; }
fn equal(a: U8[], b: U8[]) -> Bool {
    for i in 0..min(len(a), len(b)) { if a[i] != b[i] { return false; } if a[i] == 0 { return true; } }
    return false;
}""",
     [("count", ("",), 0), ("count", ("é" * 3 + "abc",), 9), ("of", ("AC", True), 132), ("of", ("AC", False), 131), ("of", ("", True), 0), ("store", (b"xxxxx", "abc"), 0, b"abc\0\0"), ("store", (b"xxx", "abc"), 0, b"abc"),
      ("store", (b"xx", "abc"), INDEX), ("store", (NULL, ""), 0), ("store", (NULL, "a"), INDEX), ("length", (b"\0",), 0), ("length", (b"ab\0c\0",), 2), ("length", (b"ab",), INDEX), ("length", (NULL,), INDEX), ("length", (b"",), INDEX), ("length", (b"\xff" * 99 + b"\0",), 99),
      ("is", (b"go\0x", "go"), True), ("is", (b"go\0x", "g"), False), ("is", (b"go\0x", "gox"), False), ("is", (b"\0go", ""), True), ("is", (b"g\0", ""), False), ("is", (b"\0", "a"), False), ("is", (b"xy", "a"), INDEX), ("is", (b"go", "go"), INDEX), ("is", (NULL, ""), INDEX),
      ("is", (b"gp\0", "go"), False), ("is", (b"\xc3\xa9\0", "é"), True), ("part", (b"abc\0", 1, 4), True), ("part", (b"abc\0", 1, 3), INDEX), ("part", (b"abc\0", 0, 4), False), ("part", (b"abc\0", 4, 4), INDEX), ("part", (b"abc\0", 1, 5), INDEX), ("literal", (), INDEX),
      ("last", (b"ab\0",), 0), ("equal", (b"ab\0x", b"ab\0"), True), ("equal", (b"ab", b"ab\0"), False), ("equal", (b"ab\0", b"ac\0"), False), ("equal", (NULL, NULL), False)]),

    ("copy", """
fn bytes_(b: Bytes, to: Int, from: Int, n: Int) { copy(b[to..to + n], b[from..from + n]); }
fn shift(x: mut F32[], by: Int) { copy(x[0..len(x) - by], x[by..len(x)]); }
fn all(d: mut F64[], s: F64[]) { copy(d, s); }
fn wide(d: mut U64[], s: U64[]) { copy(d, s); }
fn part(d: mut I32[], s: I32[], n: Int) -> Int { copy(d[0..n], s[0..n]); return n; }""",
     [("bytes_", (b"abcdef", 0, 2, 4), 0, b"cdefef"), ("bytes_", (b"abcdef", 2, 0, 4), 0, b"ababcd"), ("bytes_", (b"abcdef", 1, 1, 5), 0), ("bytes_", (b"abcdef", 6, 0, 0), 0), ("bytes_", (b"abcdef", 0, 3, 4), INDEX), ("bytes_", (b"abcdef", 3, 0, 4), INDEX),
      ("bytes_", (NULL, 0, 0, 0), 0), ("shift", (F, 3), 0, F[3:] + F[7:]), ("shift", (F, 0), 0), ("shift", (F, 10), 0), ("shift", (F, 11), INDEX), ("shift", (F, -1), INDEX), ("shift", (NULL, 0), 0),
      ("all", ([1.0, 2.0], [3.0, -0.0]), 0, [3.0, -0.0]), ("all", ([1.0, 2.0], [3.0]), INDEX), ("all", ([1.0], [3.0, 4.0]), INDEX), ("all", (NULL, [3.0]), INDEX), ("all", ([3.0], NULL), INDEX), ("all", (NULL, NULL), 0), ("all", ([1.0, 2.0, 3.0], Part(0, 0, 3)), 0),
      ("wide", ([1, 2], [2**64 - 1, 2**63]), 0, [2**64 - 1, 2**63]), ("part", ([1, 2, 3], [-1, -2, -3], 2), 2, [-1, -2, 3]), ("part", ([1, 2, 3], [-1], 2), INDEX), ("part", ([1, 2, 3], [-1], -1), INDEX)]),

    ("fill", """
fn b8(x: mut U8[], v: Int) { fill(x, v); }
fn i8(x: mut I8[], v: Int) { fill(x, v); }
fn u16(x: mut U16[], v: Int) { fill(x, v); }
fn i32(x: mut I32[], v: Int) { fill(x, v); }
fn u32(x: mut U32[], v: Int) { fill(x, v); }
fn u64(x: mut U64[], v: Int) { fill(x, v); }
fn f32_(x: mut F32[], v: F32) { fill(x, v); }
fn zero(x: mut F32[], y: mut I64[]) { fill(x, 0.0); fill(y, 1 - 1); }
fn minus(x: mut F32[], y: mut F64[]) { fill(x, -0.0); fill(y, -0.0); }
fn minus_var(x: mut F32[]) { let z = -0.0; let y: F32 = -0.0; fill(x, if z == 0.0 then y else 1.0); }
fn constant(x: mut F32[], b: Bytes) { fill(x[1..3], 0.1); fill(b[1..2], 300 - 100); }
fn wrong(b: Bytes) { fill(b, 256); }
const Z = 0.0; const M = -0.0; const K = 0;
fn named(x: mut F64[], y: mut F64[], b: Bytes) { fill(x, Z); fill(y, M); fill(b, K); }""",
     [("b8", (bytes(3), 7), 0, b"\7\7\7"), ("b8", (bytes(3), 256), NARROW), ("b8", (bytes(3), -1), NARROW), ("b8", (b"", 256), NARROW), ("b8", (NULL, 256), NARROW), ("b8", (NULL, 255), 0), ("b8", (b"abc", 0), 0, bytes(3)), ("i8", ([1, 2], -128), 0, [-128] * 2), ("i8", ([1], 128), NARROW),
      ("u16", ([1, 2], 65535), 0, [65535] * 2), ("u16", ([1, 2], 65536), NARROW), ("i32", ([1, 2], -2**31), 0, [-2**31] * 2), ("i32", ([1, 2], 2**31), NARROW), ("i32", (NULL, 2**31), NARROW), ("u32", ([1, 2], 2**32 - 1), 0, [2**32 - 1] * 2), ("u32", ([1, 2], 2**32), NARROW),
      ("u64", ([1, 2], -1), 0, [2**64 - 1] * 2), ("u64", ([1, 2], MIN), 0, [2**63] * 2), ("f32_", (F, 0.5), 0, [0.5] * 10), ("f32_", (NULL, 0.5), 0), ("f32_", (F, -0.0), 0, [-0.0] * 10), ("zero", (F, [1, 2]), 0, [0.0] * 10, [0, 0]), ("zero", (NULL, NULL), 0),
      ("minus", (F, [1.0, 2.0]), 0, [-0.0] * 10, [-0.0] * 2), ("minus_var", (F,), 0, [-0.0] * 10), ("constant", ([1.0] * 4, b"abc"), 0, [1.0, 0.10000000149011612, 0.10000000149011612, 1.0], b"a\xc8c"),
      ("constant", ([1.0] * 2, b"abc"), INDEX), ("wrong", (b"a",), NARROW), ("named", ([1.0], [1.0], b"a"), 0, [0.0], [-0.0], b"\0")]),

    ("arrays", """
const LANES = 4;
fn sum(x: I32[]) -> Int { var t = 0; for i in 0..len(x) { t = t + x[i]; } return t; }
fn sha_like(b: U8[]) -> Int {
    var w: U32[80];
    for i in 0..16 { w[i] = b[i]; }
    for i in 16..80 { w[i] = ((w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16]) << 1) & 0xFFFFFFFF; }
    return w[79];
}
fn at(i: Int, v: Int) -> Int { var a: I16[LANES * 2]; a[i] = v; return a[i] * 100 + a[0] + len(a); }
fn fresh(n: Int) -> Int { var t = 0; for i in 0..n { var a: I32[3]; t = t * 10 + a[1] + sum(a); a[1] = 7; a[2] = i; t = t + a[1]; } return t; }
fn pass(n: Int) -> Int { var a: I32[10]; for i in 0..n { a[i] = i; } return sum(a) * 1000 + sum(a[2..4]) * 10 + sum(a[10..10]); }
fn branch(p: Bool) -> Int { if p { var x: U8[2]; x[0] = 3; return x[0]; } else { var x: F64[2]; x[1] = 4.5; return trunc(x[1] + x[0]); } }
fn histogram(b: U8[], out: mut U32[]) { var h: U32[256]; for i in 0..len(b) { h[b[i]] = h[b[i]] + 1; } copy(out, h[97..97 + len(out)]); }
fn small(b: U8[], n: Int) -> Int { var h: U8[10]; for i in 0..n { h[b[i]] = h[b[i]] + 1; } return h[9]; }
fn swap(x: mut F32[]) { var t: F32[4]; copy(t, x[0..4]); copy(x[0..4], x[4..8]); copy(x[4..8], t); }
fn zeros() -> Bool { var a: F32[3]; var b: F64[3]; var c: U64[2]; return a[0] == 0.0 and 1.0 / a[1] > 0.0 and b[2] == 0.0 and c[1] == 0; }
fn large(i: Int) -> Int { var a: U8[65536]; a[i & 65535] = 9; return a[65535] + a[0]; }""",
     [("sha_like", (list(range(1, 17)),), SHA_LIKE), ("at", (7, 5), 508), ("at", (0, -3), -295), ("at", (8, 5), INDEX), ("at", (-1, 5), INDEX), ("at", (3, 32768), NARROW), ("at", (3, -32768), -3276792), ("fresh", (3,), 777), ("fresh", (0,), 0), ("pass", (10,), 45050),
      ("pass", (4,), 6050), ("pass", (11,), INDEX), ("pass", (0,), 0), ("branch", (True,), 3), ("branch", (False,), 4), ("histogram", (b"abcab", [9, 9, 9, 9]), 0, [2, 2, 1, 0]), ("histogram", (b"", [9]), 0, [0]), ("histogram", (NULL, NULL), 0), ("small", (b"\x09" * 12, 12), 12),
      ("small", (b"\x09" * 12 + b"\x0a", 13), INDEX), ("small", (b"\x09" * 299, 299), NARROW), ("swap", ([1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0],), 0, [5.0, 6.0, 7.0, 8.0, 1.0, 2.0, 3.0, 4.0]), ("zeros", (), True), ("large", (65535,), 9), ("large", (1,), 0)]),

    ("the ranges of lengths", """
fn past() -> Int { var w: U8[4]; return w[len(w)]; }
fn first() -> Int { var w: U8[4]; w[0] = 9; return w[len(w) - 4] + w[4 - len(w)]; }
fn before() -> Int { var w: U8[4]; return w[len(w) - 5]; }
fn slice(n: Int) -> Int { var w: U8[80]; w[1] = 7; return w[len(w[0..n]) - 79]; }
fn nothing(b: U8[], n: Int) -> Int { var w: U8[4]; return w[min(len(b[0..n]), 3) - 1]; }
fn no_text(t: Text) -> Int { var w: U8[4]; return w[min(len(bytes(t)), 3) - 1]; }
fn empty_text(b: U8[]) -> Int { var w: U8[4]; return w[min(text_len(b), 3) - 1]; }
fn every(n: Int) -> Int { var w: U8[80]; var t = 0; for i in 0..len(w[n..80]) { t = t + 1; w[i] = 1; } return t; }""",
     [("past", (), INDEX), ("first", (), 18), ("before", (), INDEX), ("slice", (80,), 7), ("slice", (3,), INDEX), ("slice", (81,), INDEX), ("nothing", ([1, 2], 0), INDEX), ("nothing", ([1, 2], 1), 0), ("no_text", ("",), INDEX), ("no_text", ("abcd",), 0),
      ("empty_text", (b"\0",), INDEX), ("empty_text", (b"a\0",), 0), ("every", (78,), 2), ("every", (0,), 80)]),

    ("tables", {"table": """use wave;
const PRIMES: U8[4] = [2, 3, 5, 7];
const ALPHABET: U8[64] = [""" + ", ".join(str(ord(c)) for c in "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/") + """];
const MASK: U64[3] = [-1, 0x7FFFFFFFFFFFFFFF, wrap_mul(0x80000000, 0x100000000)];
const EDGES: I64[3] = [-9223372036854775808, 9223372036854775807, 0];
const SMALL: I8[3] = [-128, 127, 1 - 2];
const WORDS: U32[2] = [0xFFFFFFFF, 1 << 31];
const HALVES: I32[2] = [-2147483648, 2147483647];
const Q: F32[4] = [0.50979558, 0.60134489, -0.0, 2.56291545];
const D: F64[2] = [0.1, 1e-300];
fn prime(i: Int) -> Int { return PRIMES[i]; }
fn encode(b: U8[], out: Bytes) { for i in 0..len(out) { out[i] = ALPHABET[(b[i / 4 * 3 + max(i % 4 - 1, 0)] >> 2) & 63]; } }
fn mask(i: Int) -> Int { return MASK[i]; }
fn edge(i: Int) -> Int { return EDGES[i]; }
fn small(i: Int) -> Int { return SMALL[i] + WORDS[i & 1] + HALVES[i & 1]; }
fn q(i: Int) -> F32 { return Q[i]; }
fn d(i: Int) -> F64 { return D[i]; }
fn total(x: F32[]) -> F32 { var t: F32 = 0.0; for i in 0..len(x) { t = t + x[i]; } return t; }
fn all() -> F32 { return total(Q) - total(Q[1..4]); }
fn sizes() -> Int { return len(Q) * 100 + len(ALPHABET); }
fn taken(d: mut F32[]) { copy(d, Q); }
fn other(i: Int) -> Int { return wave(i) * 1000 + STEPS; }
fn sum(n: Int) -> Int { var t = 0; for i in 0..n { t = t * 10 + PRIMES[i]; } return t; }""",
                "wave": "const WAVE: I16[2] = [-5, 11]; const STEPS = 9;\nfn wave(i: Int) -> Int { return WAVE[i]; }"},
     [("prime", (0,), 2), ("prime", (3,), 7), ("prime", (4,), INDEX), ("prime", (-1,), INDEX), ("prime", (MAX,), INDEX), ("mask", (0,), -1), ("mask", (1,), MAX), ("mask", (2,), MIN), ("edge", (0,), MIN), ("edge", (1,), MAX), ("small", (0,), -128 + 2**32 - 1 - 2**31),
      ("small", (1,), 127 + 2**31 + 2**31 - 1), ("q", (0,), QF[0]), ("q", (2,), -0.0), ("q", (4,), INDEX), ("d", (0,), 0.1), ("d", (1,), 1e-300), ("all", (), QS), ("sizes", (), 464), ("taken", ([1.0] * 4,), 0, QF),
      ("taken", ([1.0] * 3,), INDEX), ("other", (1,), 11009), ("other", (2,), INDEX), ("sum", (4,), 2357), ("sum", (0,), 0), ("sum", (5,), INDEX), ("encode", (bytes([0, 255, 8, 4, 0, 0]), b"xxxx"), 0, b"AA/C")]),

    ("the same memory twice", """
fn add(d: mut F32[], a: F32[], b: F32[], n: Int) { for i in 0..n { d[i] = a[i] + b[i]; } }
fn next(d: mut I32[], s: I32[], n: Int) { for i in 0..n { d[i] = s[i] + 1; } }
fn itself(d: mut I32[], n: Int, by: Int) { next(d[by..n + by], d[0..n], n); }
fn back(d: mut I32[], n: Int, by: Int) { next(d[0..n], d[by..n + by], n); }
fn both(d: mut I32[]) -> Int { swap(d, d); return d[0]; }""".replace("fn both", "fn swap(a: mut I32[], b: mut I32[]) { let t = a[0]; a[0] = b[1]; b[1] = t; }\nfn both"),
     [("add", ([1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0], Part(0, 0, 8), Part(0, 1, 8), 8), 0, [3.0, 5.0, 7.0, 9.0, 11.0, 13.0, 15.0, 17.0, 9.0]), ("itself", ([0] * 12, 11, 1), 0, list(range(12))), ("itself", ([5, 0, 0] + [0] * 12, 12, 3), 0, [5, 0, 0, 6, 1, 1, 7, 2, 2, 8, 3, 3, 9, 4, 4]),
      ("itself", ([0] * 12, 12, 0), 0, [1] * 12), ("itself", ([0] * 12, 12, 1), INDEX), ("back", (list(range(12)), 9, 3), 0, [4, 5, 6, 7, 8, 9, 10, 11, 12, 9, 10, 11]), ("both", ([1, 2],), 2, [2, 1])]),

    ("a preflight with max, abs, elements and arrays", """
fn before(d: mut I32[], n: Int, k: Int) { for i in 0..n { d[i] = d[max(i - k, 0)] + 1; } }
fn mirror(d: mut I32[], s: I32[], n: Int, k: Int) { for i in 0..n { d[i] = s[abs(i - k)]; } }
fn largest(d: mut I32[], n: Int, k: Int) { for i in 0..n { d[i] = max(d[i], abs(k)) ; d[max(i, k)] = 5; } }
fn through(d: mut I32[], s: U32[], n: Int) { for i in 0..n { d[i] = 1; d[s[i]] = 2; } }
fn through_wide(d: mut I32[], s: U64[], n: Int, k: Int) { for i in 0..n { d[i] = 1; d[s[i] + k] = 2; } }
fn lookup(d: mut I32[], n: Int) { var t: I32[8]; for i in 0..8 { t[i] = i * i; } for i in 0..n { d[i] = t[i & 7] + t[i / 2]; } }
fn negative(d: mut I32[], n: Int, k: Int) { for i in 0..n { d[abs(k + i)] = i; } }""",
     [("before", ([0] * 12, 12, 1), 0, [1] + [2 + i for i in range(11)]), ("before", ([0] * 12, 12, MIN), OVERFLOW), ("before", ([0] * 12, 12, -1), INDEX, [1] * 11 + [0]), ("before", ([0] * 12, 12, 20), 0, [1, 2] + [2] * 10), ("before", ([0] * 12, 13, 1), INDEX, [1] + [2 + i for i in range(11)]),
      ("mirror", ([0] * 12, list(range(12)), 12, 4), 0, [4, 3, 2, 1, 0, 1, 2, 3, 4, 5, 6, 7]), ("mirror", ([0] * 12, list(range(4)), 12, 4), INDEX), ("mirror", ([0] * 12, list(range(5)), 12, 4), INDEX, [4, 3, 2, 1, 0, 1, 2, 3, 4, 0, 0, 0]),
      ("mirror", ([0] * 12, [1], 12, MIN), OVERFLOW), ("mirror", ([0] * 12, [1], 12, MIN + 1), INDEX), ("largest", ([0] * 12, 12, 4), 0, [4, 4, 4, 4, 5, 5, 5, 5, 5, 5, 5, 5]), ("largest", ([0] * 12, 12, MIN), OVERFLOW), ("largest", ([9] * 12, 12, -3), 0, [5] * 12),
      ("through", ([0] * 9, [8, 7, 6, 0, 0, 0, 0, 0, 0], 9), 0, [2, 1, 1, 1, 1, 1, 1, 1, 1]), ("through", ([0] * 9, [8] * 8 + [9], 9), INDEX, [1] * 9), ("through_wide", ([0] * 9, [2**64 - 1] * 9, 9, 3), 0, [1, 1, 2, 1, 1, 1, 1, 1, 1]), ("through_wide", ([0] * 9, [2**63] * 9, 9, -1), OVERFLOW, [1] + [0] * 8),
      ("lookup", ([0] * 16, 16), 0, [(i & 7) ** 2 + (i // 2) ** 2 for i in range(16)]), ("lookup", ([0] * 18, 18), INDEX, [(i & 7) ** 2 + (i // 2) ** 2 for i in range(16)] + [0, 0]),
      ("negative", ([99] * 12, 12, -11), 0, [11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0]), ("negative", ([99] * 12, 12, MIN), OVERFLOW), ("negative", ([99] * 12, 12, MIN + 1), INDEX), ("negative", ([99] * 9, 12, -4), 0, [4, 5, 6, 7, 8, 9, 10, 11, 99])]),
]

# A program, and the names that its C has among those that K2 can add.
NEW_TEXT = ["ok_slice", "ok_copy", "ok_text_len", "ok_text_is", "memmove", "memset", "static const ", "float.h", "ok_get_u32", "ok_put_u32", "ok_get_u64", "ok_signed", "ok_w", "strlen"]
TEXTS = [
    ("fn f(x: F32[], y: mut U32[]) -> Int { return len(x); }", ["float.h"]),
    ("fn f(y: mut U32[]) -> Int { return len(y); }", []),
    ("fn f(y: mut U32[], i: Int) -> Int { y[i] = 1; return y[i]; }", ["ok_get_u32", "ok_put_u32"]),
    ("fn f(y: U64[], i: Int) -> Int { return y[i]; }", ["ok_get_u64", "ok_signed"]),
    ("fn f(y: Bytes) -> Int { return len(y[1..2]); }", ["ok_slice"]),
    ("fn f(y: Bytes, z: U8[]) { copy(y, z); }", ["ok_copy", "memmove"]),
    ("fn f(y: Bytes) { fill(y, 0); }", ["memset"]),
    ("fn f(y: Bytes) { fill(y, 1); }", []),
    ("fn f(y: Bytes) -> Int { return text_len(y); }", ["ok_text_len"]),
    ("fn f(y: Bytes) -> Bool { return text_is(y, \"\"); }", ["ok_text_len", "ok_text_is", "strlen"]),
    ("fn f(t: Text) -> Int { return len(bytes(t)); }", ["strlen"]),
    ("const T: F32[1] = [1.0];\nfn f(i: Int) -> Int { return i; }", []),
    ("const T: F32[1] = [1.0];\nfn f(i: Int) -> Int { return len(T); }", []),
    ("const T: F32[3] = [1.0, 2.0, 3.0];\nfn f(i: Int) -> Int { return len(T[0..i]) + len(T[1..i]) + len(T[i..2]); }", ["ok_slice"]),
    ("const T: F32[1] = [1.0];\nfn f(i: Int) -> Int { return trunc(T[0]); }", ["static const ", "float.h"]),
    ("const T: U8[1] = [1];\nfn f(i: Int) -> Int { return T[0]; }", ["static const "]),
    ("fn f(i: Int) -> Int { var a: F64[3]; return i; }", ["float.h"]),
    ("fn f(i: Int) -> Int { var a: U32[3]; return i; }", []),
    ("fn f(x: mut F32[], k: Int, n: Int) { for i in 0..n { x[i] = f32(k + i); } }", ["float.h", "ok_w"]),
    ("fn f(x: mut F32[], k: Int, n: Int) { for i in 0..n { x[i] = f32(i); } }", ["float.h"]),
    ("fn f(x: mut F32[], k: Int, n: Int) { for i in 0..n { x[i] = f32(k); } }", ["float.h"]),
    ("fn f(x: mut F32[]) { for i in 0..99 { x[i] = f32(i * 3 + 1); } }", ["float.h"]),
    ("fn copy(a: Int) -> Int { return a; }\nfn fill(a: Int) -> Int { return copy(a); }", []),
]
