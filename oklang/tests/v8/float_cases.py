"""The tables of floats.py: programs with F32 and F64 that are refused, and calls with what they must give."""
from fractions import Fraction

from cases import DIV_ZERO, INDEX, MAX, MIN, NARROW, OVERFLOW, Status
from float_model import F32, INF, NAN

CONVERT = Status(9)

# Records and functions above the function that is tested, whose statements start at line 5.
HEAD = """record R { x: F32, y: F64, n: Int }
fn g32(x: F32) -> F32 { return x; } fn g64(y: F64) -> F64 { return y; }
fn g(n: Int) -> Int { return n; } fn v(x: F32) { }
"""


def body(statements, end="return 1;", ret=" -> Int"):
    return {"root": f"{HEAD}fn f(a: Int, x: F32, y: F64, p: Bool, s: Text, b: Bytes, e: R){ret} {{\n{statements}\n{end}\n}}"}


def value(expression):  # as an operand of 'let'; the expression starts at 5:9
    return body(f"let z = {expression};")


def const(text):
    return {"root": f"{text}\nfn f(a: Int) -> Int {{ return a; }}"}


def s32(text):
    """The F32 nearest to a number."""
    return F32.round(Fraction(text), text.startswith("-"))


CONVERTS = "; f32(...) and f64(...) convert"
POINT = "; f32(...) and f64(...) convert, and a literal needs a point: 2.0"
GIVES_INT = "; trunc(...) and round_even(...) give an Int"
ONE_LITERAL = "a float constant is one literal, such as 0.5 or -1e-10"


def sides(op, left, right, hint):
    return f"'{op}' needs both sides to have the same type, but the left is {left} and the right is {right}{hint}\n"


ERRORS = [
    # ---------- the form of a literal
    (value("1.5f"), "5:12", "unexpected 'f' in float literal (it is like 0.5, 1e-10 or 2.5e3, and what it is used with decides its type)"),
    (value("1.5e"), "5:12", "unexpected 'e' in float literal"),
    (value("1.5e+3"), "5:12", "unexpected 'e' in float literal"),
    (value("1.5e-"), "5:12", "unexpected 'e' in float literal"),
    (value("1.5E3"), "5:12", "unexpected 'E' in float literal"),
    (value("1e5e5"), "5:12", "unexpected 'e' in float literal"),
    (value("1.5_0"), "5:12", "unexpected '_' in float literal"),
    (value("1e"), "5:10", "unexpected 'e' in Int literal (decimal digits only)"),
    (value("1e+5"), "5:10", "unexpected 'e' in Int literal (decimal digits only)"),
    (value("1E5"), "5:10", "unexpected 'E' in Int literal (decimal digits only)"),
    (value("0x1.8"), "5:12", "hexadecimal literals have no decimal point"),
    (value("0x1p5"), "5:12", "unexpected 'p' in Int literal (hexadecimal digits only)"),
    (value("5."), "5:10", "a field can only be read from a name"),
    (value(".5"), "5:9", "expected an expression but found '.'"),
    (value("-.5"), "5:10", "expected an expression but found '.'"),
    (value("+0.5"), "5:9", "expected an expression but found '+'"),
    (value("1.5.5"), "5:12", "a field can only be read from a name"),
    (value("0.5 0.5"), "5:13", "expected ';' but found '0.5'"),
    (value("inf"), "5:9", "unknown name 'inf'"),
    # ---------- its size
    (body("let z: F32 = 3.4028235677973367e38;"), "5:14", "3.4028235677973367e38 is too large for F32\n"),
    (body("let z: F32 = -1e39;"), "5:14", "1e39 is too large for F32\n"),
    (value("1.7976931348623159e308"), "5:9", "1.7976931348623159e308 is too large for F64\n"),
    (value("1e99999999999999999999"), "5:9", "1e99999999999999999999 is too large for F64\n"),
    (value("0.1e" + "9" * 100), "5:9", "0.1e" + "9" * 36 + "... is too large for F64\n"),
    (value("x * 1e39"), "5:13", "1e39 is too large for F32\n"),
    (value("1e-46 < x"), "5:9", "1e-46 is too small for F32: it would become 0\n"),
    (value("2.4703282292062327e-324"), "5:9", "2.4703282292062327e-324 is too small for F64: it would become 0\n"),
    (value("1e-99999999999999999999"), "5:9", "is too small for F64: it would become 0\n"),
    (value("0." + "0" * 199999 + "1e2000000"), "5:9", "is too large for F64\n"),         # not 1e200000, which would be 1
    (value("1" + "0" * 200000 + "e-2000000"), "5:9", "is too small for F64: it would become 0\n"),
    (value("0." + "0" * 400 + "1"), "5:9", "is too small for F64: it would become 0\n"),
    # ---------- a literal gets the type of what it is used with, or F64
    (body("let z: Int = 0.5;"), "5:14", "'z' is declared Int but its value is F64" + GIVES_INT),
    (body("let z: Int = x;"), "5:14", "'z' is declared Int but its value is F32" + GIVES_INT),
    (body("let z: F32 = 1;"), "5:14", "'z' is declared F32 but its value is Int" + POINT),
    (body("let z: F32 = y;"), "5:14", "'z' is declared F32 but its value is F64" + CONVERTS),
    (body("let z: F64 = x;"), "5:14", "'z' is declared F64 but its value is F32" + CONVERTS),
    (body("let z: F64 = 0.5 * x;"), "5:14", "'z' is declared F64 but its value is F32" + CONVERTS),
    (body("let z: F32 = s;"), "5:14", "'z' is declared F32 but its value is Text\n"),
    (body("let z = 0.5; let w: F32 = z;"), "5:27", "'w' is declared F32 but its value is F64" + CONVERTS),        # fixed by 'let'
    (body("var z = 0.5; z = x;"), "5:18", "'z' is F64, but this value is F32" + CONVERTS),
    (body("var z = x; z = 1;"), "5:16", "'z' is F32, but this value is Int" + POINT),
    (body("var z = 1; z = 0.5;"), "5:16", "'z' is Int, but this value is F64" + GIVES_INT),
    (body("var z: Int = 0.5;"), "5:14", "'z' is declared Int but its value is F64" + GIVES_INT),
    (body("b[0] = 0.5;"), "5:8", "an element of 'b' is Int, but this value is F64" + GIVES_INT),
    (body("return 0.5;", ""), "5:8", "function 'f' returns Int, but this value is F64" + GIVES_INT),
    (body("return x;", "", " -> F64"), "5:8", "function 'f' returns F64, but this value is F32" + CONVERTS),
    (body("return a;", "", " -> F32"), "5:8", "function 'f' returns F32, but this value is Int" + POINT),
    (value("R { x: 1, y: 0.5, n: 1 }"), "5:16", "field 'x' of R is F32, but this value is Int" + POINT),
    (value("R { x: y, y: 0.5, n: 1 }"), "5:16", "field 'x' of R is F32, but this value is F64" + CONVERTS),
    (value("R { x: 0.5, y: 0.5, n: 0.5 }"), "5:32", "field 'n' of R is Int, but this value is F64" + GIVES_INT),
    (value("g32(y)"), "5:13", "argument 1 of g32(x: F32) must be F32 but is F64" + CONVERTS),
    (value("g32(1)"), "5:13", "argument 1 of g32(x: F32) must be F32 but is Int" + POINT),
    (value("g(0.5)"), "5:11", "argument 1 of g(n: Int) must be Int but is F64" + GIVES_INT),
    (value("g32(1e39)"), "5:13", "1e39 is too large for F32\n"),
    # ---------- operators
    (value("x + y"), "5:11", sides("+", "F32", "F64", CONVERTS)),
    (value("y / x"), "5:11", sides("/", "F64", "F32", CONVERTS)),
    (value("x * 2"), "5:11", sides("*", "F32", "Int", POINT)),
    (value("a - x"), "5:11", sides("-", "Int", "F32", POINT)),
    (value("a * 0.5"), "5:11", sides("*", "Int", "F64", POINT)),
    (value("1 / 2.0"), "5:11", sides("/", "Int", "F64", POINT)),
    (value("x + p"), "5:11", sides("+", "F32", "Bool", "")),
    (value("s + 0.5"), "5:11", sides("+", "Text", "F64", "")),
    (value("e + x"), "5:11", sides("+", "R", "F32", "")),
    (value("x == y"), "5:11", sides("==", "F32", "F64", CONVERTS)),
    (value("x != 0"), "5:11", sides("!=", "F32", "Int", POINT)),
    (value("0 < x"), "5:11", sides("<", "Int", "F32", POINT)),
    (value("x >= p"), "5:11", sides(">=", "F32", "Bool", "")),
    (value("x < 0.5 < 1.0"), "5:17", "comparisons cannot be chained"),
    (value("x % x"), "5:11", "'%' needs Int operands, but the left side is F32\n"),
    (value("a % 0.5"), "5:11", "'%' needs Int operands, but the right side is F64\n"),
    (value("0.5 % 0.5"), "5:13", "'%' needs Int operands, but the left side is F64\n"),
    (value("x & 1"), "5:11", "'&' needs Int operands, but the left side is F32\n"),
    (value("1 << 2.0"), "5:11", "'<<' needs Int operands, but the right side is F64\n"),
    (value("~x"), "5:9", "'~' needs an Int operand but got F32\n"),
    (value("~0.5"), "5:9", "'~' needs an Int operand but got F64\n"),
    (value("not x"), "5:9", "'not' needs a Bool operand but got F32\n"),
    (value("p and x"), "5:11", "'and' needs Bool operands, but the right side is F32\n"),
    (value("0.5 or p"), "5:13", "'or' needs Bool operands, but the left side is F64\n"),
    (value("-x + 1"), "5:12", sides("+", "F32", "Int", POINT)),
    (value("(0.5 + 0.5) * x + y"), "5:25", sides("+", "F32", "F64", CONVERTS)),
    (value("if p then x else y"), "5:26", "but 'then' gives F32 and 'else' gives F64" + CONVERTS),
    (value("if p then 1 else 0.5"), "5:26", "but 'then' gives Int and 'else' gives F64" + POINT),
    (value("if p then 0.5 else s"), "5:28", "but 'then' gives F64 and 'else' gives Text\n"),
    (value("if x then 1 else 2"), "5:12", "'if' condition must be Bool but is F32"),
    (body("if 0.5 { }"), "5:4", "'if' condition must be Bool but is F64"),
    (body("for i in 0..1.5 { }"), "5:13", "a loop bound must be Int but is F64"),
    (body("for i in 0.5..2 { }"), "5:10", "a loop bound must be Int but is F64"),
    (body("for i in 0..a step 0.5 { }"), "5:20", "a loop step must be Int but is F64"),
    (body("for i in 0..trunc(x) step x { }"), "5:27", "a loop step must be Int but is F32"),
    (value("b[0.0]"), "5:11", "an index must be Int but is F64"),
    (value("b[x]"), "5:11", "an index must be Int but is F32"),
    (value("x[0]"), "5:9", "'x' is F32; only Bytes and Samples have elements"),
    (value("x.y"), "5:9", "'x' is F32; only a record has fields"),
    (value("e.x.y"), "5:12", "a field is a number or a Bool; it has no fields of its own"),
    (value("e == e"), "5:11", "records cannot be compared"),
    # ---------- conversions
    (value("f32(p)"), "5:13", "argument 1 of f32(x) must be Int, F32 or F64 but is Bool\n"),
    (value("f64(s)"), "5:13", "argument 1 of f64(x) must be Int, F32 or F64 but is Text\n"),
    (value("f64(b)"), "5:13", "argument 1 of f64(x) must be Int, F32 or F64 but is Bytes\n"),
    (value("f32(x)"), "5:13", "argument 1 of f32(x) is F32 already\n"),
    (value("f64(y * 0.5)"), "5:13", "argument 1 of f64(x) is F64 already\n"),
    (value("f32(f32(y))"), "5:13", "argument 1 of f32(x) is F32 already\n"),
    (value("f32()"), "5:13", "too few arguments; the call is f32(x)"),
    (value("f32(a, a)"), "5:16", "too many arguments; the call is f32(x)"),
    (body("let z: F64 = f32(y);"), "5:14", "'z' is declared F64 but its value is F32" + CONVERTS),
    (body("let z: F32 = f32(1e39 * 1e300);", "return 0.5;"), "6:8", "function 'f' returns Int"),                # 1e39 is F64 here
    (value("trunc(a)"), "5:15", "argument 1 of trunc(x) must be F32 or F64 but is Int" + POINT),
    (value("round_even(p)"), "5:20", "argument 1 of round_even(x) must be F32 or F64 but is Bool\n"),
    (body("let z: F32 = trunc(x);"), "5:14", "'z' is declared F32 but its value is Int" + POINT),
    (value("f32_bits(y)"), "5:18", "argument 1 of f32_bits(x) must be F32 but is F64" + CONVERTS),
    (value("f32_bits(1)"), "5:18", "argument 1 of f32_bits(x) must be F32 but is Int" + POINT),
    (value("f32_bits(1e39)"), "5:18", "1e39 is too large for F32\n"),
    (value("f32_from_bits(x)"), "5:23", "argument 1 of f32_from_bits(i) must be Int but is F32" + GIVES_INT),
    (value("round_sat(a, 0, 1)"), "5:19", "argument 1 of round_sat(x, lo, hi) must be F32 or F64 but is Int" + POINT),
    (value("round_sat(x, 0.0, 1)"), "5:22", "argument 2 of round_sat(x, lo, hi) must be Int but is F64" + GIVES_INT),
    (value("round_sat(x, 0, a)"), "5:25", "an Int constant is made of Int literals, constants declared above"),
    (value("round_sat(x, min(0, 1), 1)"), "5:22", "an Int constant is made of Int literals, constants declared above"),
    (body("let lo = 0; let z = round_sat(x, lo, 9);"), "5:34", "an Int constant is made of"),
    (value("round_sat(x, 1, 0)"), "5:22", "round_sat with lo above hi"),
    (value("round_sat(x, 0, 2251799813685249)"), "5:25", "a limit of round_sat must be -2^51 to 2^51, but this one is 2251799813685249"),
    (value("round_sat(x, -(1 << 51) - 1, 0)"), "5:22", "a limit of round_sat must be -2^51 to 2^51, but this one is -2251799813685249"),
    (value("round_sat(x, 0, 1 << 63)"), "5:27", "Int overflow in a constant"),
    (value("round_sat(x, 0)"), "5:23", "too few arguments; the call is round_sat(x, lo, hi)"),
    # ---------- the other built-in functions
    (value("min(x, y)"), "5:16", "argument 2 of min(a, b) must be F32 but is F64" + CONVERTS),
    (value("min(x, 1)"), "5:16", "argument 2 of min(a, b) must be F32 but is Int" + POINT),
    (value("min(1, x)"), "5:16", "argument 2 of min(a, b) must be Int but is F32" + GIVES_INT),
    (value("min(0.5, 1)"), "5:18", "argument 2 of min(a, b) must be F64 but is Int" + POINT),
    (value("min(1, 0.5)"), "5:16", "argument 2 of min(a, b) must be Int but is F64" + GIVES_INT),
    (value("min(x, p)"), "5:16", "argument 2 of min(a, b) must be F32 but is Bool\n"),
    (value("max(p, x)"), "5:13", "argument 1 of max(a, b) must be Int, F32 or F64 but is Bool\n"),
    (value("max(b, x)"), "5:13", "argument 1 of max(a, b) must be Int, F32 or F64 but is Bytes\n"),
    (value("max(y, x)"), "5:16", "argument 2 of max(a, b) must be F64 but is F32" + CONVERTS),
    (value("max(x)"), "5:14", "too few arguments; the call is max(a, b)"),
    (value("clamp(x, 0.0, 1.0)"), "5:15", "argument 1 of clamp(x, lo, hi) must be Int but is F32" + GIVES_INT),
    (value("add_fits(x, x)"), "5:18", "argument 1 of add_fits(x, y) must be Int but is F32" + GIVES_INT),
    (value("abs(e)"), "5:13", "argument 1 of abs(x) must be Int, F32 or F64 but is R\n"),
    (value("sqrt(a)"), "5:14", "argument 1 of sqrt(x) must be F32 or F64 but is Int" + POINT),
    (value("sqrt(2)"), "5:14", "argument 1 of sqrt(x) must be F32 or F64 but is Int" + POINT),
    (value("sin(p)"), "5:13", "argument 1 of sin(x) must be F32 or F64 but is Bool\n"),
    (value("pow(x, y)"), "5:16", "argument 2 of pow(x, y) must be F32 but is F64" + CONVERTS),
    (value("pow(x, 2)"), "5:16", "argument 2 of pow(x, y) must be F32 but is Int" + POINT),
    (value("copysign(1.0, a)"), "5:23", "argument 2 of copysign(x, y) must be F64 but is Int" + POINT),
    (value("x + sqrt(y)"), "5:11", sides("+", "F32", "F64", CONVERTS)),
    (value("x * sqrt(1e39)"), "5:18", "1e39 is too large for F32\n"),
    (value("sqrt(sqrt(1e39)) * x"), "5:19", "1e39 is too large for F32\n"),
    (value("if p then x else -abs(1e39)"), "5:31", "1e39 is too large for F32\n"),
    (value("is_nan(a)"), "5:16", "argument 1 of is_nan(x) must be F32 or F64 but is Int" + POINT),
    (value("is_finite(s)"), "5:19", "argument 1 of is_finite(x) must be F32 or F64 but is Text\n"),
    (body("let z: F32 = is_nan(x);"), "5:14", "'z' is declared F32 but its value is Bool\n"),
    (value("fabs(x)"), "5:13", "unknown function 'fabs'; only len, read_at, write_at, sync, add_fits, min, clamp and functions defined earlier in this file can be called "
                               "(and wrap_add, wrap_mul, abs, max, f32, f64, trunc, round_even, round_sat, f32_bits, f32_from_bits, is_nan, is_finite, sqrt, floor, ceil, round, "
                               "sin, cos, tan, exp, exp2, expm1, log, log1p, log2, log10, tanh, pow, copysign, bytes, text_len, text_is, copy, fill)\n"),
    (body("sin(x);"), "5:1", "function 'sin' returns F32, and such a call is not a statement; use its result"),
    (body("sin(0.5);"), "5:1", "function 'sin' returns F64, and such a call is not a statement"),
    (body("trunc(x);"), "5:1", "function 'trunc' returns Int, and such a call is not a statement"),
    (body("max(1, 2);"), "5:1", "function 'max' returns Int, and such a call is not a statement"),
    (body("g32(x);"), "5:1", "function 'g32' returns F32, and such a call is not a statement"),
    (body("v(y);"), "5:3", "argument 1 of v(x: F32) must be F32 but is F64" + CONVERTS),
    (body("drop min(0.5, x) + y;"), "5:18", "expected ';' but found '+'"),
    # ---------- a function of the program wins, and nothing else is tried
    ({"root": "fn max(a: Int) -> Int { return a; }\nfn f(x: F32) -> F32 { return max(x, x); }"}, "2:37", "too many arguments; the call is max(a: Int)"),
    ({"root": "fn sqrt(a: Int) -> Int { return a; }\nfn f(x: F32) -> F32 { return sqrt(x); }"}, "2:35", "argument 1 of sqrt(a: Int) must be Int but is F32" + GIVES_INT),
    ({"root": "fn max(a: Int, b: Int) -> Int { return max(a, b); }"}, "1:43", "function 'max' cannot call itself; there is no recursion"),
    ({"root": "use a;\nfn f(x: F32) -> F32 { return abs(x); }", "a": "fn abs(a: Int) -> Int { return a; }"}, "2:34", "argument 1 of abs(a: Int) must be Int but is F32" + GIVES_INT),
    # ---------- so does a record
    ({"root": "record F32 { x: Int }\nfn f(a: F32) -> Int { return a; }"}, "2:30", "function 'f' returns Int, but this value is F32\n"),
    ({"root": "record F32 { x: Int }\nfn f(a: F32) -> F32 { return 0.5; }"}, "2:30", "function 'f' returns F32, but this value is F64\n"),
    ({"root": "record F32 { x: Int }\nrecord R { a: F32 }"}, "2:15", "a field must be Int, Bool, F32 or F64, but found 'F32'"),
    ({"root": "use a;\nfn f(a: F64) -> Int { return a + 0.5; }", "a": "record F64 { x: Int }"}, "2:32", sides("+", "F64", "F64", "")),
    ({"root": "use a;\nfn f() -> Int { let r = F32 { x: 1 }; return 1; }", "a": "use b;\nfn g() { }", "b": "record F32 { x: Int }"}, "2:25", "record 'F32' is in module 'b'; to name it here, add: use b;"),
    ({"root": "fn f(F32: Int) -> Int { return F32.x; }"}, "1:32", "'F32' is Int; only a record has fields"),
    ({"root": "record R { x: Int }\nfn f() -> Int { let F32 = R { x: 1 }; let z = F32 { x: 1 }; return 1; }"}, "2:47", "unknown record 'F32'"),
    # ---------- types
    ({"root": "fn f(a: Float) -> Int { return 1; }"}, "1:9", "expected a type (Int, Text, Bool, Bytes, Samples, File or a record declared above) but found 'Float'; a context of the C program is a Host; "
                                                             "F32 and F64 are types too, and F32[] or mut U8[] are buffers\n"),
    ({"root": "fn f() -> f32 { return 1; }"}, "1:11", "expected a type (Int, Text, Bool or a record declared above) but found 'f32'; F32 and F64 are types too\n"),
    ({"root": "record R { x: Text }"}, "1:15", "a field must be Int, Bool, F32 or F64, but found 'Text'"),
    ({"root": "record R { x: F16 }"}, "1:15", "a field must be Int, Bool, F32 or F64, but found 'F16'"),
    (body("var z = e;"), "5:9", "a 'var' cannot hold a record, but this value is R; use 'let'"),
    # ---------- constants
    (const("const K = 0.5 * 2.0;"), "1:11", ONE_LITERAL),
    (const("const K = (0.5);"), "1:12", ONE_LITERAL),
    (const("const K = -(0.5);"), "1:11", ONE_LITERAL),
    (const("const K = - -0.5;"), "1:11", ONE_LITERAL),
    (const("const K = 0.5;\nconst L = K;"), "2:11", ONE_LITERAL),
    (const("const K = 0.5;\nconst L = -K;"), "2:11", ONE_LITERAL),
    (const("const K = f32(1);"), "1:11", ONE_LITERAL),
    (const("const K = sqrt(2.0);"), "1:11", ONE_LITERAL),
    (const("const K = if true then 0.5 else 1.5;"), "1:11", ONE_LITERAL),
    (const("const K = 1 + trunc(0.5);"), "1:15", "an Int constant is made of Int literals"),
    (const("const K = max(1, 2);"), "1:11", "an Int constant is made of Int literals"),
    (const("const K = abs(-1);"), "1:11", "an Int constant is made of Int literals"),
    (const("const K = 1 + 0.5;"), "1:13", sides("+", "Int", "F64", POINT)),
    (const("const K = 0.5 < 1.0;"), "1:11", "a constant is an Int, a Text or a float literal, but this value is Bool"),
    (const("const K: F32 = 0.5;"), "1:8", "expected '=' but found ':'"),
    (const("const K = 1e309;"), "1:11", "1e309 is too large for F64\n"),
    (const("const K = -1e-400;"), "1:11", "1e-400 is too small for F64: it would become 0\n"),
    ({"root": "const K = 1e39;\nfn f(x: F32) -> F32 { return x * K; }"}, "2:34", "1e39 is too large for F32\n"),
    ({"root": "const K = 1e39;\nfn f(x: F32) -> F32 { return x * -K; }"}, "2:35", "1e39 is too large for F32\n"),
    ({"root": "const K = 0.5;\nfn f(a: Int) -> Int { return a * K; }"}, "2:32", sides("*", "Int", "F64", POINT)),
    ({"root": "const K = 0.5;\nfn f(a: Int) -> Int { return K[0]; }"}, "2:30", "'K' is a constant with one value; it has no elements"),
    ({"root": "const K = 0.5;\nfn f(K: Int) -> Int { return K; }"}, "2:6", "'K' is a constant"),
]

VALID = [
    ("fn f(x: F32) -> F64 { return 0.5; }", "fn f(x: F32) -> F64"),
    ("fn f(F32: F32, F64: F64) -> F32 { let f32 = F32; return f32 + f32(F64); }", "fn f(F32: F32, F64: F64) -> F32"),
    ("host fn h(ctx: Host, x: F32) -> F64;\nhost fn n(ctx: Host, y: F64);\nfn f(ctx: Host) { n(ctx, h(ctx, 0.5)); }", "fn f(ctx: Host)"),
    ("fn f() { for i in 0..3 { let x = 1.5; } let r = 0; let a = 1.5e3; let b=-1e-3; let c=00.50; let d=0e0; }", "fn f()"),
    ("record R { a: F32, b: F64 }\nconst A = -0.1; const B = 1e300;\nfn f(p: Bool) -> R { let r = R { a: A, b: A }; return if p then r else R { a: r.a * A, b: r.b - B }; }", "fn f(p: Bool) -> R"),
    # Declarations further down, and in a module that the file does not name, change nothing.
    ("fn f(x: F32) -> F32 { return max(sqrt(x), 0.5); }\nrecord F32 { x: Int }\nfn max(a: F32) -> F32 { return a; }\nfn sqrt(a: F32) -> Int { let r = max(a); return r.x; }", "fn sqrt(a: F32) -> Int"),
    ("record F32 { F32: F32, F64: F64 }\nfn f(a: F32) -> F64 { return f64(a.F32) + a.F64; }", "fn f(a: F32) -> F64"),
    ("fn f(x: F32) { drop sqrt(0.5); drop max(x, 1.0); drop f32(1); drop is_nan(0.5); drop trunc(0.5); }", "fn f(x: F32)"),
    ("fn f() -> Bool { return 0.1 + 0.2 == 0.3 or -(0.5) < -0.5 or (if 1.0 < 2.0 then 0.5 else 1.5) >= abs(-0.5); }", "fn f() -> Bool"),
    ("fn f() -> F32 { return if is_finite(1e300) then -min(0.5, 1.5) * (0.5 + floor(1.5)) else 0.1; }", "fn f() -> F32"),
    ("fn round(round: F32) -> F32 { return round; }\nfn f(x: F32) -> F32 { let round = round(x); return round; }", "fn f(x: F32) -> F32"),
]

V1_ERRORS = [
    ("fn f(a: Int) -> Int { return 1.5; }", "1:31", "Int literals have no decimal point; there are no fractional numbers\n"),
    ("fn f(a: Int) -> Int { return 1e5; }", "1:31", "unexpected 'e' in Int literal (decimal digits only)\n"),
    ("fn f(a: F32) -> Int { return 1; }", "1:9", "expected a type (Int, Text or Bool) but found 'F32'\n"),
]

tenth = s32("0.1")
CALLS = [
    ("the type of a literal", """
const TENTH = 0.1;
const LONG = 1.0000000596046448;                 // just above the middle of two F32, and the middle itself as an F64
fn as32() -> F32 { return 0.1; }
fn as64() -> F64 { return 0.1; }
fn twice() -> F32 { return f32(0.1); }
fn direct() -> F32 { return 1.0000000596046448; }
fn rounded_twice() -> F32 { return f32(1.0000000596046448); }
fn constant() -> F32 { return LONG; }
fn constant_twice() -> F32 { return f32(LONG); }
fn constants() -> F64 { let a: F32 = TENTH; let b: F64 = TENTH; return f64(a) - b; }     // one constant, two types
fn left(x: F32) -> F32 { return 0.1 * x; }
fn right(x: F32) -> F32 { return x * TENTH; }
fn wide(y: F64) -> F64 { return TENTH * y; }
fn nested(x: F32) -> F32 { return (0.1 + 0.2 * (0.3 - TENTH)) * x; }
fn arms(p: Bool, q: Bool, x: F32) -> F32 { return if p then 0.1 else if q then x else -TENTH; }
fn all_open(p: Bool) -> F32 { return -(if p then 0.1 + 0.2 else sqrt(0.1)); }
fn inside(x: F32) -> F32 { return x + max(0.1, 0.2) * sqrt(0.1); }
fn compared(x: F32) -> Bool { return x == 0.1; }
fn compared_left(x: F32) -> Bool { return TENTH == x; }
fn free() -> Bool { return 0.1 + 0.2 == 0.3; }                    // F64
fn free32() -> Bool { let a: F32 = 0.1; return a + 0.2 == 0.3; }  // the last one is F32, because a + 0.2 is
fn inner(x: F32) -> Bool { return (x < 0.1) == (0.1 + 0.2 > 0.3); }   // the Bool says nothing about the numbers
fn by_let() -> F64 { let a = 0.1; var b = 0.0; b = a + 0.2; return b; }
fn as_is(x: F32) -> F32 { return x; }
fn argument(x: F32) -> F32 { return as_is(0.1) + x; }""",
     [("as32", (), s32("0.1")), ("as64", (), 0.1), ("twice", (), s32("0.1")), ("direct", (), s32("1.00000011920928955078125")), ("rounded_twice", (), 1.0),
      ("constant", (), s32("1.00000011920928955078125")), ("constant_twice", (), 1.0), ("constants", (), tenth - 0.1),
      ("left", (1.0,), tenth), ("right", (1.0,), tenth), ("wide", (3.0,), 0.1 * 3.0),
      ("nested", (1.0,), F32.add(tenth, F32.mul(s32("0.2"), F32.sub(s32("0.3"), tenth)))), ("arms", (True, False, 5.0), tenth), ("arms", (False, True, 5.0), 5.0), ("arms", (False, False, 5.0), -tenth),
      ("all_open", (True,), -F32.add(tenth, s32("0.2"))), ("all_open", (False,), -F32.sqrt(tenth)), ("inside", (0.0,), F32.mul(s32("0.2"), F32.sqrt(tenth))),
      ("compared", (tenth,), True), ("compared", (0.125,), False), ("compared_left", (tenth,), True), ("free", (), False), ("free32", (), True), ("inner", (0.0,), True), ("inner", (1.0,), False),
      ("by_let", (), 0.1 + 0.2), ("argument", (0.0,), tenth)]),

    ("every place that a float can be in", """
record Pair { one: F32, two: F64, on: Bool }
fn pair(a: F32, b: F64) -> Pair { return Pair { one: a, two: b, on: a < f32(b) }; }
fn fields(a: F32, b: F64) -> F64 { let p = pair(a, b); let q = if p.on then p else Pair { one: 0.1, two: -p.two, on: false }; return f64(q.one) + q.two; }
fn vars(n: Int) -> F32 {
    var t = f32(0); var u: F32 = 1.0; var w = 0.5;
    for i in 0..n { t = t + u; u = u * 0.5; w = w - 1.0; if w < -3.0 { break; } }
    return t + f32(w);
}
fn nothing(x: F32, b: Bytes) { if x > 0.5 { b[0] = trunc(x); } }
fn called(x: F32, b: Bytes) -> Bool { nothing(x, b); nothing(0.25, b); return is_nan(x); }
fn negated(x: F32) -> F32 { return -x; }
fn zero_minus(x: F32) -> F32 { return 0.0 - x; }
fn minus_zero() -> F64 { return -0.0; }
fn half(b: Bytes, k: F32) -> Int { for i in 0..len(b) { b[i] = round_sat(f32(b[i]) * k, 0, 255); } return len(b); }""",
     [("fields", (1.0, 2.0), 3.0), ("fields", (2.0, 1.0), tenth - 1.0), ("fields", (NAN, 1.0), tenth - 1.0), ("vars", (0,), 0.5), ("vars", (3,), 1.75 - 2.5), ("vars", (9,), 1.875 - 3.5), ("called", (300.0, b"\1"), NARROW),
      ("called", (7.5, b"\1"), False, b"\7"), ("called", (NAN, b"\1"), True), ("called", (INF, b"\1"), CONVERT), ("called", (9.0, b""), INDEX), ("negated", (0.0,), -0.0), ("negated", (-0.0,), 0.0), ("negated", (NAN,), NAN),
      ("zero_minus", (0.0,), 0.0), ("minus_zero", (), -0.0), ("half", (bytes([0, 1, 3, 5, 255]), 0.5), 5, bytes([0, 0, 2, 2, 128])), ("half", (bytes([0, 1, 255]), NAN), 3, bytes(3)),
      ("half", (bytes([0, 1, 255]), s32("1e30")), 3, b"\0\xff\xff"), ("half", (bytes([1, 255] * 9), -1.0), 18, bytes(18))]),

    ("nothing traps in float arithmetic", """
fn over(a: F32, b: F32) -> F32 { return a / b; }
fn over64(a: F64, b: F64) -> F64 { return a / b; }
fn literals(op: Int) -> F64 {
    if op == 0 { return 0.0 / 0.0; }
    if op == 1 { return 1.0 / 0.0; }
    if op == 2 { return 1.0 / -0.0; }
    if op == 3 { return -1.0 / 0.0; }
    if op == 4 { return 1e308 * 10.0; }
    if op == 5 { return f64(f32(1e308)); }
    if op == 6 { return f64(f32(-1e-60)); }
    if op == 7 { return sqrt(-1.0); }
    if op == 8 { return 5e-324 / 2.0; }
    if op == 9 { return 5e-324 / 1.5; }
    return 0.0 * -1.0;
}
fn unordered(op: Int, a: F64, b: F64) -> Bool {
    if op == 0 { return a == b; }
    if op == 1 { return a != b; }
    if op == 2 { return a < b; }
    if op == 3 { return a <= b; }
    if op == 4 { return a > b; }
    if op == 5 { return a >= b; }
    return not (a < b) and not (a >= b);
}
fn left_first(b: Bytes, d: Int) -> F64 { return f64(1 / d) / f64(b[0]); }""",
     [("over", (0.0, 0.0), NAN), ("over", (1.0, 0.0), INF), ("over", (1.0, -0.0), -INF), ("over", (-1.0, 0.0), -INF), ("over", (INF, INF), NAN), ("over", (1.0, 3.0), F32.div(1.0, 3.0)),
      ("over64", (1.0, 3.0), 1 / 3), ("over64", (0.0, 0.0), NAN), ("over64", (-0.0, 5.0), -0.0)]
     + [("literals", (i,), v) for i, v in enumerate([NAN, INF, -INF, -INF, INF, INF, -0.0, NAN, 0.0, 5e-324, -0.0])]
     + [("unordered", (op, a, b), v) for a, b in ((NAN, 1.0), (1.0, NAN), (NAN, NAN)) for op, v in enumerate([False, True, False, False, False, False, True])]
     + [("unordered", (op, 0.0, -0.0), v) for op, v in enumerate([True, False, False, True, False, True, False])] + [("left_first", (b"", 0), DIV_ZERO), ("left_first", (b"", 1), INDEX), ("left_first", (b"\4", 1), 0.25)]),

    ("min and max give the first operand on a tie and with a NaN", """
fn low(a: F32, b: F32) -> F32 { return min(a, b); }
fn high(a: F32, b: F32) -> F32 { return max(a, b); }
fn low64(a: F64, b: F64) -> F64 { return min(a, b); }
fn high64(a: F64, b: F64) -> F64 { return max(a, b); }
fn largest(a: Int, b: Int) -> Int { return max(a, b); }
fn small(a: Int, b: Int) -> Int { return max(clamp(a, -9, 9), clamp(b, -5, 100)) * 2147483647; }
fn at(b: Bytes, i: Int) -> Int { return b[max(i, 0)] + b[max(-1, min(i, 1))]; }
fn table(b: Bytes, i: Int) -> Int { for k in 0..9 { b[max(clamp(i, -3, 3), clamp(k, 0, 2)) - 0] = 1; } return len(b); }
fn near(b: Bytes, i: Int) -> Int { var t = 0; for k in 0..9 { t = t + b[abs(clamp(i, -3, 3)) - 1]; } return t; }
fn far(b: Bytes, i: Int) -> Int { var t = 0; for k in 0..9 { t = t + b[abs(clamp(i, -5, 3))]; } return t; }
fn absolute(a: Int) -> Int { return abs(a); }
fn absolute_small(a: Int) -> Int { return abs(clamp(a, -2147483648, 5)) + abs(clamp(a, -7, -3)); }
fn absolute_literal() -> Int { return abs(-9223372036854775808); }""",
     [(name, (a, b), a if a != a or b != b or a == b else choose(a, b)) for name, choose in (("low", min), ("high", max), ("low64", min), ("high64", max))
      for a, b in ((1.0, 2.0), (2.0, 1.0), (0.0, -0.0), (-0.0, 0.0), (NAN, 1.0), (1.0, NAN), (NAN, NAN), (INF, -INF), (-INF, 5.0), (-3.0, -3.0))]
     + [("largest", (a, b), max(a, b)) for a in (MIN, -1, 0, MAX) for b in (MIN, 0, 5, MAX)] + [("small", (99, 99), 99 * (2**31 - 1)), ("small", (-99, -99), -5 * (2**31 - 1)), ("small", (3, -4), 3 * (2**31 - 1))]
     + [("at", (b"\1\2", 1), 4), ("at", (b"\1\2", -1), INDEX), ("at", (b"\1\2", 2), INDEX), ("table", (bytes(4), 3), 4, bytes([0, 0, 0, 1])), ("table", (bytes(4), -9), 4, bytes([1, 1, 1, 0])), ("table", (bytes(3), 9), INDEX),
        ("near", (b"\5\6\7", 0), INDEX), ("near", (b"\5\6\7", -3), 63), ("near", (b"\5\6\7", 1), 45), ("near", (b"\5\6", 3), INDEX), ("far", (b"\1\2\3\4\5", -5), INDEX), ("far", (b"\1\2\3\4\5\6", -5), 54), ("far", (b"\1\2\3\4\5\6", 9), 36),
        ("absolute", (MIN,), OVERFLOW), ("absolute", (MIN + 1,), MAX), ("absolute", (MAX,), MAX), ("absolute", (0,), 0), ("absolute", (-7,), 7), ("absolute_small", (MIN,), 2**31 + 7),
        ("absolute_small", (9,), 8), ("absolute_literal", (), OVERFLOW)]),

    ("a float to an Int", """
fn cut(x: F64) -> Int { return trunc(x); }
fn even(x: F64) -> Int { return round_even(x); }
fn cut32(x: F32) -> Int { return trunc(x); }
fn even32(x: F32) -> Int { return round_even(x); }
fn literals() -> Int { return trunc(-1.9) + round_even(2.5) * 10 + round_even(-3.5) * 100; }
fn too_large() -> Int { return trunc(9223372036854775808.0); }
fn smallest() -> Int { return round_even(-9223372036854775808.0); }
fn order(b: Bytes, x: F64) -> Int { b[0] = 1; b[trunc(x)] = 1 / (b[0] - 1); return 0; }
fn index(b: Bytes, k: F32) -> Int { for i in 0..len(b) { b[i] = trunc(f32(i) * k); } return b[round_even(k)]; }""",
     [(name, (x,), CONVERT) for name in ("cut", "even", "cut32", "even32") for x in (NAN, INF, -INF, 2.0**63, 2.0**64, -(2.0**64), 2.0**100, -(2.0**63) * (1 + 2.0**-23))]
     + [(name, (-(2.0**63),), MIN) for name in ("cut", "even", "cut32", "even32")] + [("cut32", (2.0**63 - 2.0**39,), 2**63 - 2**39), ("even32", (2.0**63 - 2.0**39,), 2**63 - 2**39), ("cut", (2.0**63 - 1024,), 2**63 - 1024)]
     + [("even", (v,), w) for v, w in ((0.5, 0), (-0.5, 0), (1.5, 2), (2.5, 2), (-2.5, -2), (0.49999999999999994, 0), (0.5000000000000001, 1), (4503599627370495.5, 4503599627370496), (4503599627370494.5, 4503599627370494),
                                       (-4503599627370495.5, -4503599627370496), (4503599627370497.0, 4503599627370497), (9007199254740993.0, 9007199254740992), (2.0**62 + 1024, 2**62 + 1024))]
     + [("cut", (v,), w) for v, w in ((0.9, 0), (-0.9, 0), (-1.0, -1), (-1.9, -1), (4503599627370495.5, 4503599627370495), (5e-324, 0))] + [("literals", (), -1 + 20 - 400), ("too_large", (), CONVERT), ("smallest", (), MIN)]
     + [("order", (bytes(2), 1.0), DIV_ZERO, b"\1\0"), ("order", (bytes(2), NAN), CONVERT, b"\1\0"), ("index", (bytes(20), 0.5), 0, bytes(i // 2 for i in range(20))), ("index", (bytes(20), 40.0), NARROW, bytes([0, 40, 80, 120, 160, 200, 240]) + bytes(13)),
        ("index", (bytes(20), NAN), CONVERT), ("index", (bytes(20), 3.5), 14, bytes(int(i * 3.5) for i in range(20)))]),

    ("round_sat", """
const LOW = -8388608;
fn s24(x: F32) -> Int { return round_sat(x * 8388608.0, LOW, -LOW - 1); }
fn s32(x: F32) -> Int { return round_sat(f64(x) * 2147483648.0, -2147483648, 2147483647); }
fn most(x: F64) -> Int { return round_sat(x, -2251799813685248, 1 << 51); }
fn one(x: F64) -> Int { return round_sat(x, 7, 7); }
fn odd(x: F64) -> Int { return round_sat(x, -3, 5); }
fn below(b: Bytes, x: F32) -> Int { var t = 0; for i in 0..9 { t = t + b[round_sat(x, -3, 3)]; } return t; }
fn index(b: Bytes, x: F32) -> Int { for i in 0..20 { b[round_sat(x, 0, 3)] = round_sat(f32(i) * 20.0, 0, 255); } return b[round_sat(x, 0, 3)]; }""",
     [("s24", (v,), w) for v, w in ((0.0, 0), (1.0, 8388607), (-1.0, -8388608), (NAN, -8388608), (INF, 8388607), (-INF, -8388608), (2.0**-24, 0), (3 * 2.0**-24, 2), (-(3 * 2.0**-24), -2), (0.5, 4194304))]
     + [("s32", (v,), w) for v, w in ((1.0, 2**31 - 1), (-1.0, -2**31), (NAN, -2**31), (1 - 2.0**-24, 2**31 - 128), (2.0**-32, 0), (3 * 2.0**-32, 2))]
     + [("most", (v,), w) for v, w in ((2.0**51, 2**51), (2.0**51 - 0.5, 2**51), (2.0**51 - 1.5, 2**51 - 2), (-(2.0**51) + 0.5, -2**51), (-(2.0**51) + 1.5, -2**51 + 2), (1e300, 2**51), (-1e300, -2**51), (NAN, -2**51), (-0.5, 0), (2251799813685246.75, 2251799813685247))]
     + [("one", (v,), 7) for v in (NAN, INF, -INF, 7.4, 0.0)] + [("odd", (v,), w) for v, w in ((4.5, 4), (4.75, 5), (5.5, 5), (-2.5, -2), (-3.5, -3), (NAN, -3))]
     + [("below", (b"\1\2\3\4", 2.0), 27), ("below", (b"\1\2\3\4", -1.0), INDEX), ("below", (b"\1\2\3", 3.0), INDEX), ("index", (bytes(4), 2.5), 255, b"\0\0\xff\0"), ("index", (bytes(4), NAN), 255, b"\xff\0\0\0"), ("index", (bytes(3), 9.0), INDEX)]),

    ("the bits of an F32", """
fn bits(x: F32) -> Int { return f32_bits(x); }
fn from(i: Int) -> F32 { return f32_from_bits(i); }
fn sign(x: F32) -> Int { return (f32_bits(x) >> 31) & 1; }
fn fabs(x: F32) -> F32 { return f32_from_bits(f32_bits(x) & 0x7FFFFFFF); }
fn unsigned(x: F32) -> Int { return f32_bits(x) & 0xFFFFFFFF; }
fn both(x: F32) -> Bool { return f32_bits(f32_from_bits(f32_bits(x) & 0xFFFFFFFF)) == f32_bits(x); }
fn literals(op: Int) -> F32 { if op == 0 { return f32_from_bits(0x3F800000); } if op == 1 { return f32_from_bits(-1082130432); } if op == 2 { return f32_from_bits(0x100000000); } return f32_from_bits(-2147483649); }
fn of_literal() -> Int { return f32_bits(0.1); }
fn index(b: Bytes, x: F32) -> Int { var t = 0; for i in 0..9 { t = t + b[min(f32_bits(x), 3)]; } return t; }
fn index_above(b: Bytes, x: F32) -> Int { var t = 0; for i in 0..9 { t = t + b[max(f32_bits(x), 0)]; } return t; }""",
     [("bits", (v,), w) for v, w in ((1.0, 0x3F800000), (-1.0, 0x3F800000 - 2**31), (0.0, 0), (-0.0, -2**31), (INF, 0x7F800000), (2.0**-149, 1))]
     + [("from", (i,), w) for i, w in ((2**32 - 1, NAN), (2**32, NARROW), (-2**31, -0.0), (-2**31 - 1, NARROW), (0x7F800000, INF), (0xBF800000, -1.0), (0xBF800000 - 2**32, -1.0), (MAX, NARROW), (MIN, NARROW), (1, 2.0**-149))]
     + [("sign", (-0.0,), 1), ("sign", (5.0,), 0), ("fabs", (-0.0,), 0.0), ("fabs", (-7.0,), 7.0), ("unsigned", (-0.0,), 2**31), ("both", (NAN,), True), ("both", (-3.0,), True), ("literals", (0,), 1.0), ("literals", (1,), -1.0),
        ("literals", (2,), NARROW), ("literals", (3,), NARROW), ("of_literal", (), 0x3DCCCCCD),
        ("index", (b"\1\2\3\4", 1.0), 36), ("index", (b"\1\2\3\4", 0.0), 9), ("index", (b"\1\2\3\4", -1.0), INDEX), ("index", (b"\1\2\3", 1.0), INDEX), ("index_above", (b"\1\2\3\4", 1.0), INDEX), ("index_above", (b"\1\2\3\4", -1.0), 9),
        ("index_above", (b"\1\2\3\4", 2.0**-148), 27)]),

    ("the words of floats are names, next to their new meaning", """
fn before(x: F32) -> F32 { return abs(x); }
record F64 { abs: F32, sqrt: Int }
fn abs(F32: F32, sqrt: F64) -> F32 { let f32 = F32; return f32 + sqrt.abs * f32(sqrt.sqrt); }
fn is_nan(sin: Int) -> Int { return sin + 1; }
fn use(max: F32, round: Int) -> F32 { let min = is_nan(round); return max(abs(max, F64 { abs: 0.5, sqrt: min }), sqrt(max)); }""",
     [("before", (-2.0,), 2.0), ("use", (4.0, 1), 5.0), ("use", (4.0, -9), 2.0)]),

    ("a declared name wins only where it is visible", {
        "table": "use one;\nfn root(x: F64) -> F64 { return sqrt(x); }\nfn both(x: F64) -> F64 { return root(x) + half(x); }",
        "one": "use two;\nfn half(x: F64) -> F64 { return sqrt(x); }",
        "two": "fn sqrt(x: F64) -> F64 { return x * 0.5; }\nrecord F32 { x: Int }"},
     [("root", (16.0,), 4.0), ("half", (16.0,), 8.0), ("both", (16.0,), 12.0)]),
]

# What a program with floats adds to the C, and only if the program needs it.
NEW_TEXT = ["<float.h>", "<math.h>", "FP_CONTRACT", "__FAST_MATH__", "OK_CONVERT", "OK_NARROW", "ok_to_int", "ok_round_even", "ok_round_sat", "ok_f32_bits", "ok_f32_from_bits",
            "ok_abs", "ok_max(", "ok_max32", "ok_max_f32", "ok_min_f32", "ok_max_f64", "ok_min_f64", "float", "double"]
GUARDS = ["<float.h>", "FP_CONTRACT", "__FAST_MATH__", "float", "double"]  # the texts of the guards have both words
TEXTS = [
    ("fn f(a: Int) -> Int { return min(a, 3); }", []),
    ("const K = 0.5; const L = -1e300;\nfn f(a: Int) -> Int { return a; }", []),
    ("record F32 { x: Int }\nfn max(a: Int, b: Int) -> Int { return a; }\nfn f(a: F32) -> Int { return max(a.x, 2); }", []),
    ("fn f(a: Int) -> Int { return max(a, 3); }", ["ok_max("]),
    ("fn f(a: Int) -> Int { return max(clamp(a, 0, 5), 3); }", ["ok_max32"]),
    ("fn f(a: Int) -> Int { return abs(a); }", ["ok_abs"]),
    ("fn f(a: Int) -> Int { return abs(clamp(a, -5, 5)); }", []),
    ("fn f(x: F32) { }", GUARDS),
    ("record R { x: F64 }\nfn f(a: Int) -> Int { return a; }", GUARDS),
    ("fn f(a: Int) -> F32 { return f32(a); }", GUARDS),
    ("fn f(a: Int) -> Bool { return f64(a) < 0.5; }", GUARDS),
    ("fn f(x: F32) -> F32 { return x * 0.5 + 1.0; }", GUARDS),
    ("fn f(x: F32) -> F32 { return sqrt(x); }", GUARDS + ["<math.h>"]),
    ("fn f(x: F32) -> Bool { return is_nan(x); }", GUARDS + ["<math.h>"]),
    ("fn f(x: F32) -> F32 { return min(x, 0.5); }", GUARDS + ["ok_min_f32"]),
    ("fn f(x: F64) -> F64 { return max(min(x, 0.5), 1.0); }", GUARDS + ["ok_min_f64", "ok_max_f64"]),
    ("fn f(x: F32) -> Int { return trunc(x); }", GUARDS + ["ok_to_int", "OK_CONVERT"]),
    ("fn f(x: F32) -> Int { return round_even(x); }", GUARDS + ["ok_to_int", "OK_CONVERT", "ok_round_even"]),
    ("fn f(x: F32) -> Int { return round_sat(x, 0, 1); }", GUARDS + ["ok_round_sat"]),
    ("fn f(x: F32) -> Int { return f32_bits(x); }", GUARDS + ["ok_f32_bits"]),
    ("fn f(a: Int) -> F32 { return f32_from_bits(a); }", GUARDS + ["ok_f32_from_bits", "OK_NARROW"]),
    ("fn f(a: Int) -> F32 { return f32_from_bits(a & 0xFFFFFFFF); }", GUARDS + ["ok_f32_from_bits"]),
]
