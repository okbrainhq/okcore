"""The tables of run.py: programs that are refused, and calls with what they must give."""
import collections

Status = collections.namedtuple("Status", "status")
OVERFLOW, DIV_ZERO, INDEX, NARROW, STEP, CLAMP, SHIFT = (Status(n) for n in (1, 2, 3, 4, 6, 7, 10))
MIN, MAX = -2**63, 2**63 - 1
# Two arguments for a buffer. All others are the values of its elements, or its bytes.
NULL = "NULL"  # an empty buffer without memory
Part = collections.namedtuple("Part", "of start length")  # a view of the memory of argument 'of', from an element on

# The functions g, v and r are above the function that is tested, whose statements start at line 5.
HEAD = """record R { x: Int, y: Bool }
fn g(n: Int) -> Int { return n; }
fn v(n: Int) { } fn r(n: Int) -> R { return R { x: n, y: true }; }
"""


def body(statements, end="return 1;"):
    return {"root": f"{HEAD}fn f(a: Int, s: Text, p: Bool, b: Bytes, e: R) -> Int {{\n{statements}\n{end}\n}}"}


def none(statements):  # in a function without a result
    return {"root": f"{HEAD}fn f(a: Int, s: Text, p: Bool, b: Bytes, e: R) {{\n{statements}\n}}"}


def const(text):
    return {"root": f"{text}\nfn f(a: Int) -> Int {{ return a; }}"}


def mixed(first, second):
    return f"'{first}' and '{second}' next to each other need parentheses, which say what comes first"


NO_RESULT = "function 'v' has no result; its call is a statement: v(...);"
NOT_CONSTANT = "an Int constant is made of Int literals, constants declared above, - + * / % ~ & | ^ << >>, wrap_add and wrap_mul"

# The files, the position and the message; the position is in the first file unless another one is named.
ERRORS = [
    # ---------- bit operators
    (body("let x = p & a;"), "5:11", "'&' needs Int operands, but the left side is Bool (for Bool, use 'and')"),
    (body("let x = p | p;"), "5:11", "'|' needs Int operands, but the left side is Bool (for Bool, use 'or')"),
    (body("let x = a ^ p;"), "5:11", "'^' needs Int operands, but the right side is Bool"),
    (body("let x = s << 1;"), "5:11", "'<<' needs Int operands, but the left side is Text"),
    (body("let x = a >> s;"), "5:11", "'>>' needs Int operands, but the right side is Text"),
    (body("let x = a & e;"), "5:11", "'&' needs Int operands, but the right side is R"),
    (body("let x = ~p;"), "5:9", "'~' needs an Int operand but got Bool"),
    (body("let x = ~s;"), "5:9", "'~' needs an Int operand but got Text"),
    (body("let x = b & 1;"), "5:9", "'b' is a buffer"),
    (body("let x = not a & 1;"), "5:9", "'not' needs a Bool operand but got Int"),
    (body("let x: Bool = a & 1;"), "5:15", "'x' is declared Bool but its value is Int"),
    (body("if a & 1 { }"), "5:4", "'if' condition must be Bool but is Int"),
    (body("let x = a & ;"), "5:13", "expected an expression but found ';'"),
    (body("let x = & a;"), "5:9", "expected an expression but found '&'"),
    (body("let x = a ~ 1;"), "5:11", "expected ';' but found '~'"),
    (body("let x = a < < 1;"), "5:13", "expected an expression but found '<'"),
    (body("let x = a <<< 1;"), "5:13", "expected an expression but found '<'"),
    (body("let x = a & 1 == 0 == p;"), "5:20", "comparisons cannot be chained"),
    (body("let x = p && p;"), "5:11", "unexpected '&'; use 'and'"),
    (body("let x = p || p;"), "5:11", "unexpected '|'; use 'or'"),
    (body("var x = a; x &= 1;"), "5:14", "there is no '&='; write: x = x & ...;"),
    (body("var x = a; x <<= 1;"), "5:14", "there is no '<<='; write: x = x << ...;"),
    # Two different operators need parentheses if one of them is a bit operator, on both sides and also with a prefix.
    *((body(f"let x = {text};"), f"5:{at}", mixed(first, second)) for text, at, first, second in [
        ("a | a & 1", 15, "|", "&"), ("a & a | 1", 15, "&", "|"), ("a << 1 | 2", 16, "<<", "|"), ("a ^ 1 << 2", 15, "^", "<<"), ("a << 1 >> 1", 16, "<<", ">>"),
        ("a + 1 & 3", 15, "+", "&"), ("a & 1 + 3", 15, "&", "+"), ("a - 1 ^ 3", 15, "-", "^"), ("a | 1 * 3", 15, "|", "*"), ("a % 8 >> 1", 15, "%", ">>"),
        ("a << 8 - 1", 16, "<<", "-"), ("a / 2 | 1", 15, "/", "|"), ("a | a - a * 2 + 1", 15, "|", "-"), ("a | 1 | a + 1", 19, "|", "+"), ("a + a * 2 | 1", 19, "+", "|"),
        ("~a & 1", 12, "~", "&"), ("a & ~a", 13, "&", "~"), ("~a + 1", 12, "~", "+"), ("a - ~a", 13, "-", "~"), ("a * ~a", 13, "*", "~"), ("-a & 1", 12, "-", "&"),
        ("a & -a", 13, "&", "-"), ("a >> -a", 14, ">>", "-"), ("-~a", 10, "-", "~"), ("~-a", 10, "~", "-"), ("a | -a + 1", 13, "|", "-"), ("(a & 1) + a & 1", 21, "+", "&"),
        ("a &\n 1 + 2", None, "&", "+"), ("1 + 2\n | a", None, "+", "|")] if at),
    (body("let x = a &\n 1 + 2;"), "6:4", mixed("&", "+")),
    (body("let x = 1 + 2\n | a;"), "6:2", mixed("+", "|")),
    # ---------- hexadecimal literals
    (body("let x = 0x;"), "5:11", "expected a hexadecimal digit after '0x'"),
    (body("let x = 0xg;"), "5:11", "expected a hexadecimal digit after '0x'"),
    (body("let x = 0x1g;"), "5:12", "unexpected 'g' in Int literal (hexadecimal digits only)"),
    (body("let x = 0x1_0;"), "5:12", "unexpected '_' in Int literal (hexadecimal digits only)"),
    (body("let x = 0X1;"), "5:10", "unexpected 'X' in Int literal (decimal digits only)"),
    (body("let x = 00x1;"), "5:11", "unexpected 'x' in Int literal (decimal digits only)"),
    (body("let x = 0x1.8;"), "5:12", "hexadecimal literals have no decimal point"),
    (body("let x = 0x8000000000000000;"), "5:9", "Int literal is out of range"),
    (body("let x = -0x8000000000000000;"), "5:10", "Int literal is out of range"),
    (body("let x = 0x10000000000000000;"), "5:9", "Int literal is out of range"),
    (body("let x = 0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF;"), "5:9", "Int literal is out of range"),
    # ---------- wrap_add, wrap_mul
    (body("let x = wrap_add(a);"), "5:19", "too few arguments; the call is wrap_add(a, b)"),
    (body("let x = wrap_mul(a, 1, 2);"), "5:24", "too many arguments; the call is wrap_mul(a, b)"),
    (body("let x = wrap_add(a, p);"), "5:21", "argument 2 of wrap_add(a, b) must be Int but is Bool"),
    (body("let x: Bool = wrap_mul(a, 1);"), "5:15", "'x' is declared Bool but its value is Int"),
    (body("let x = wrap_sub(a, 1);"), "5:17", "unknown function 'wrap_sub'; only len, read_at, write_at, sync, add_fits, min, clamp and functions defined earlier "
                                             "in this file can be called (and wrap_add, wrap_mul, abs, max, f32, f64, "),
    # A function of the program wins, before the arguments are looked at. It cannot call itself, nor the built-in one.
    ({"root": "fn wrap_add(a: Int) -> Int { return a; }\nfn f(a: Int) -> Int { return wrap_add(a, 1); }"}, "2:42", "too many arguments; the call is wrap_add(a: Int)"),
    ({"root": "fn wrap_add(a: Bool) -> Int { return 1; }\nfn f(a: Int) -> Int { return wrap_add(a); }"}, "2:39", "argument 1 of wrap_add(a: Bool) must be Bool but is Int"),
    ({"root": "fn wrap_mul(a: Int, b: Int) -> Int { return wrap_mul(a, b); }"}, "1:53", "function 'wrap_mul' cannot call itself; there is no recursion"),
    ({"root": "use a;\nfn f(a: Int) -> Int { return wrap_add(a, 1); }", "a": "fn wrap_add(a: Int) -> Int { return a; }"}, "2:42", "too many arguments; the call is wrap_add(a: Int)"),
    # ---------- break and continue
    (body("break;"), "5:1", "'break' is not in a loop"),
    (body("continue;"), "5:1", "'continue' is not in a loop"),
    (body("if p { break; }"), "5:8", "'break' is not in a loop"),
    (body("for i in 0..a { }\nbreak;"), "6:1", "'break' is not in a loop"),
    (none("for i in 0..a { if p { break; } } if p { continue; }"), "5:42", "'continue' is not in a loop"),
    (body("for i in 0..a { break }"), "5:17", "expected 'let', 'var', 'if', 'for', 'return' or an assignment"),
    (body("for i in 0..a { break 1; }"), "5:17", "expected 'let', 'var', 'if', 'for', 'return' or an assignment"),
    (body("for i in 0..a { continue i; }"), "5:17", "expected 'let', 'var', 'if', 'for', 'return' or an assignment"),
    (body("for i in 0..a { break; v(1); }"), "5:24", "unreachable statement: every path before it ends in 'break', 'continue' or 'return'"),
    (body("for i in 0..a { continue; continue; }"), "5:27", "unreachable statement: every path before it ends in"),
    (body("for i in 0..a { if p { break; } else { continue; } let x = 1; }"), "5:52", "unreachable statement: every path before it ends in"),
    (body("for i in 0..a { if p { return 1; } else { break; } let x = 1; }"), "5:52", "unreachable statement: every path before it ends in"),
    (body("for i in 0..a { if p { return 1; } else { return 2; } break; }"), "5:55", "unreachable statement: every path before it has already returned"),
    (body("for i in 0..a { return 1; break; }"), "5:27", "unreachable statement: every path before it has already returned"),
    (body("for i in 0..a { return 1; }", ""), "7:1", "function 'f' can reach its end without a 'return'"),
    (body("for i in 0..a { if p { break; } else { return 1; } }", ""), "7:1", "function 'f' can reach its end without a 'return'"),
    ({"root": "fn f(ctx: Host) -> Int { while true { break; } }"}, "1:48", "function 'f' can reach its end without a 'return'"),
    # ---------- functions without a result
    (none("return 1;"), "5:8", "function 'f' has no result, so its 'return' has no value; write: return;"),
    (none("return v(1);"), "5:8", "function 'f' has no result, so its 'return' has no value; write: return;"),
    (body("return;"), "5:7", "'return' needs a value"),
    (none("return; v(1);"), "5:9", "unreachable statement: every path before it has already returned"),
    (none("if p { return; } else { return; } v(1);"), "5:35", "unreachable statement: every path before it has already returned"),
    (body("let x = v(1);"), "5:9", NO_RESULT),
    (body("var x = v(1);"), "5:9", NO_RESULT),
    (body("return v(1);"), "5:8", NO_RESULT),
    (body("let x = v(1) + 1;"), "5:9", NO_RESULT),
    (body("let x = ~v(1);"), "5:10", NO_RESULT),
    (body("if v(1) { }"), "5:4", NO_RESULT),
    (body("for i in 0..v(1) { }"), "5:13", NO_RESULT),
    (body("b[v(1)] = 1;"), "5:3", NO_RESULT),
    (body("b[0] = v(1);"), "5:8", NO_RESULT),
    (body("v(v(1));"), "5:3", NO_RESULT),
    (body("let x = R { x: v(1), y: p };"), "5:16", NO_RESULT),
    (body("let x = if p then v(1) else v(2);"), "5:19", NO_RESULT),
    (body("v(1).x;"), "5:5", "expected ';' but found '.'"),
    (body("v(1) + 1;"), "5:6", "expected ';' but found '+'"),
    (body("v(1)"), "6:1", "expected ';' but found 'return'"),
    (body("v(1;"), "5:4", "expected ',' or ')' but found ';'"),
    (body("v 1;"), "5:1", "expected 'let', 'var', 'if', 'for', 'return' or an assignment"),
    (body("v;"), "5:1", "expected 'let', 'var', 'if', 'for', 'return' or an assignment"),
    (body("v();"), "5:3", "too few arguments; the call is v(n: Int)"),
    (body("v(1, 2);"), "5:6", "too many arguments; the call is v(n: Int)"),
    (body("v(p);"), "5:3", "argument 1 of v(n: Int) must be Int but is Bool"),
    (body("w(1);"), "5:2", "unknown function 'w'"),
    (body("while(1);"), "5:6", "unknown function 'while'"),
    (none("f(1);"), "5:2", "function 'f' cannot call itself; there is no recursion"),
    ({"root": "fn f() { v(); }\nfn v() { }"}, "1:11", "unknown function 'v'"),
    ({"root": "use a;\nfn f() { v(); }", "a": "use b;\nfn w() { v(); }", "b": "fn v() { }"}, "2:10", "function 'v' is in module 'b'; to name it here, add: use b;"),
    ({"root": "fn f();"}, "1:7", "expected '->' and a return type but found ';'"),
    ({"root": "fn f() -> { }"}, "1:11", "expected a type (Int, Text, Bool or a record declared above) but found '{'"),
    ({"root": "fn f() return 1;"}, "1:8", "expected '->' and a return type but found 'return'"),
    ({"root": "host fn f(ctx: Host) { }"}, "1:22", "expected '->' and a return type but found '{'"),
    ({"root": "host fn f();"}, "1:11", "the first parameter of a host function must be a Host"),
    ({"root": "host fn h(ctx: Host);\nfn f(ctx: Host) -> Int { return h(ctx); }"}, "2:33", "function 'h' has no result; its call is a statement: h(...);"),
    ({"root": "host fn h(ctx: Host);\nfn f() { h(1); }"}, "2:12", "argument 1 of h(ctx: Host) must be Host but is Int"),
    # ---------- calls as statements, and drop
    (body("g(1);"), "5:1", "function 'g' returns Int, and such a call is not a statement; use its result, for example: let result = g(...); or write: drop g(...);"),
    (body("r(1);"), "5:1", "function 'r' returns R, and such a call is not a statement; use its result"),
    (body("min(1, 2);"), "5:1", "function 'min' returns Int, and such a call is not a statement; use its result, for example: let result = min(...); or write: drop min(...);"),
    (body("add_fits(1, 2);"), "5:1", "function 'add_fits' returns Bool, and such a call is not a statement"),
    (body("g(1) + 1;"), "5:1", "a call is not a statement; use its result, for example: let result = g(...);"),
    (body("drop v(1);"), "5:6", "function 'v' has no result to drop; write: v(...);"),
    (body("drop w(1);"), "5:7", "unknown function 'w'"),
    (body("drop g(p);"), "5:8", "argument 1 of g(n: Int) must be Int but is Bool"),
    (body("drop g(1) + 1;"), "5:11", "expected ';' but found '+'"),
    (body("drop g(1)"), "6:1", "expected ';' but found 'return'"),
    (body("drop r(1).x;"), "5:10", "expected ';' but found '.'"),
    (body("drop a;"), "5:1", "expected 'let', 'var', 'if', 'for', 'return' or an assignment"),
    (body("drop 1;"), "5:1", "expected 'let', 'var', 'if', 'for', 'return' or an assignment"),
    (body("drop b[0];"), "5:1", "expected 'let', 'var', 'if', 'for', 'return' or an assignment"),
    (body("drop if p then g(1) else g(2);"), "5:1", "expected 'let', 'var', 'if', 'for', 'return' or an assignment"),
    (body("drop (g(1));"), "5:6", "unknown function 'drop'"),
    # ---------- var
    (body("var x = e;"), "5:9", "a 'var' cannot hold a record, but this value is R; use 'let'"),
    (body("var x: R = e;"), "5:12", "a 'var' cannot hold a record, but this value is R; use 'let'"),
    (body("var x = b;"), "5:9", "'b' is a buffer"),
    (body("var x: Bytes = b;"), "5:8", "only a parameter can have type Bytes"),
    (body("var x: Text = p;"), "5:15", "'x' is declared Text but its value is Bool"),
    (body("var x = p; x = 1;"), "5:16", "'x' is Bool, but this value is Int"),
    (body("var x = s; x = a;"), "5:16", "'x' is Text, but this value is Int"),
    (body("var x = 1; x = p;"), "5:16", "'x' is Int, but this value is Bool"),
    (body("var x = p; x[0] = 1;"), "5:12", "'x' is Bool; only Bytes and Samples have elements"),
    # ---------- constants
    (const("const K = 1"), "2:1", "expected ';' but found 'fn'"),
    (const("const K;"), "1:8", "expected '=' but found ';'"),
    (const("const K: Int = 1;"), "1:8", "expected '=' but found ':'"),
    (const("const = 1;"), "1:7", "expected a constant name but found '='"),
    (const("const let = 1;"), "1:7", "expected a constant name, but 'let' is a reserved word"),
    (const("const K = ;"), "1:11", "expected an expression but found ';'"),
    (const("const K = true;"), "1:11", "a constant is an Int, a Text or a float literal, but this value is Bool"),
    (const("const K = 1 < 2;"), "1:11", "a constant is an Int, a Text or a float literal, but this value is Bool"),
    (const("const K = 1 + true;"), "1:13", "'+' needs Int operands, but the right side is Bool"),
    (const('const K = "a" + "b";'), "1:15", "expected ';' but found '+'"),
    (const('const K = ("a");'), "1:12", "a Text constant is one literal"),
    (const('const K = "a";\nconst L = K;'), "2:11", "a Text constant is one literal"),
    (const("const K = if true then 1 else 2;"), "1:11", NOT_CONSTANT),
    (const("const K = 1 + min(1, 2);"), "1:15", NOT_CONSTANT),
    (const("const K = clamp(1, 2, 3);"), "1:11", NOT_CONSTANT),
    (const("fn g() -> Int { return 1; }\nconst K = g();"), "2:11", NOT_CONSTANT),
    (const("fn wrap_add(a: Int, b: Int) -> Int { return 1; }\nconst K = wrap_add(1, 2);"), "2:11", NOT_CONSTANT),
    (const("fn v() { }\nconst K = v();"), "2:11", "function 'v' has no result"),
    (const("const K = len(1);"), "1:15", "must be a Bytes or Samples parameter but is Int"),
    (const("const K = f(1);"), "1:12", "unknown function 'f'"),
    (const("const K = K;"), "1:11", "unknown name 'K'"),
    (const("const K = L;\nconst L = 1;"), "1:11", "unknown name 'L'"),
    (const("const K = 9223372036854775807 + 1;"), "1:31", "Int overflow in a constant"),
    (const("const K = -9223372036854775808 - 1;"), "1:32", "Int overflow in a constant"),
    (const("const K = 1 + 0x7FFFFFFFFFFFFFFF * 2;"), "1:34", "Int overflow in a constant"),
    (const("const K = -9223372036854775808;\nconst L = -K;"), "2:11", "Int overflow in a constant"),
    (const("const K = -9223372036854775808 / -1;"), "1:32", "Int overflow in a constant"),
    (const("const K = 1 / 0;"), "1:13", "division by zero in a constant"),
    (const("const K = 1 % (2 - 2);"), "1:13", "division by zero in a constant"),
    (const("const K = 1 << 63;"), "1:13", "Int overflow in a constant"),
    (const("const K = -3 << 62;"), "1:14", "Int overflow in a constant"),
    (const("const K = 1 << 64;"), "1:13", "the shift count in a constant is 64; it must be 0 to 63"),
    (const("const K = 1 >> -1;"), "1:13", "the shift count in a constant is -1; it must be 0 to 63"),
    (const("const K = 0 * (1 >> 99);"), "1:18", "the shift count in a constant is 99"),
    (const("const K = 1 | 2 & 3;"), "1:17", mixed("|", "&")),
    # They are unique among what is visible, and nothing hides them.
    (const("const K = 1;\nconst K = 1;"), "2:7", "constant 'K' is already declared at line 1, column 7"),
    (const("record R { x: Int }\nconst R = 1;"), "2:7", "'R' cannot be the name of a constant and of a record"),
    (const("const R = 1;\nrecord R { x: Int }"), "2:8", "'R' cannot be the name of a constant and of a record"),
    ({"root": "const K = 1;\nfn f(K: Int) -> Int { return K; }"}, "2:6", "'K' is a constant; parameters, variables and loop indexes need other names"),
    ({"root": "const K = 1;\nhost fn f(c: Host, K: Int) -> Int;"}, "2:20", "'K' is a constant"),
    ({"root": "const K = 1;\nfn f() -> Int { let K = 1; return K; }"}, "2:21", "'K' is a constant"),
    ({"root": "const K = 1;\nfn f() -> Int { var K = 1; return K; }"}, "2:21", "'K' is a constant"),
    ({"root": "const K = 1;\nfn f() -> Int { for K in 0..1 { } return 1; }"}, "2:21", "'K' is a constant"),
    ({"root": "const K = 1;\nfn f() -> Int { K = 2; return K; }"}, "2:17", "'K' is a constant and cannot be assigned"),
    ({"root": "const K = 1;\nfn f() -> Int { K[0] = 2; return K; }"}, "2:17", "'K' is a constant and cannot be assigned"),
    ({"root": "const K = 1;\nfn f() -> Int { return K[0]; }"}, "2:24", "'K' is a constant with one value; it has no elements"),
    ({"root": "const K = 1;\nfn f() -> Int { return K.x; }"}, "2:24", "'K' is a constant with one value; it has no fields"),
    ({"root": "const K = 1;\nfn f() -> Int { return K(); }"}, "2:25", "unknown function 'K'"),
    ({"root": "const K = 1;\nfn f(k: K) -> Int { return 1; }"}, "2:9", "expected a type"),
    ({"root": 'const K = "a";\nfn f() -> Int { return K; }'}, "2:24", "function 'f' returns Int, but this value is Text"),
    ({"root": "fn f() -> Int { return K; }\nconst K = 1;"}, "1:24", "unknown name 'K'"),
    ({"root": "fn f() -> Int { const K = 1; return K; }"}, "1:17", "expected 'let', 'var', 'if', 'for', 'return' or an assignment"),
    ({"root": "const K = 1;"}, "1:13", "a file needs at least one function"),
    ({"root": "const K = 1;\nuse a;\nfn f() -> Int { return 1; }", "a": "const L = 1;"}, "2:1", "'use' must come first in the file"),
    # Of modules, only those that the file names itself count.
    ({"root": "use a;\nfn f() -> Int { return K; }", "a": "use b;\nconst L = K;", "b": "const K = 1;"}, "2:24", "constant 'K' is in module 'b'; to name it here, add: use b;"),
    ({"root": "use a;\nuse b;\nfn f() -> Int { return 1; }", "a": "const K = 1;", "b": "fn g() -> Int { return K; }"}, "b:1:24", "constant 'K' is in module 'a'; to name it here, add: use a;"),
    ({"root": "use a;\nuse b;\nfn f() -> Int { return 1; }", "a": "const K = 1;", "b": "const L = K;"}, "b:1:11", "constant 'K' is in module 'a'; to name it here, add: use a;"),
    ({"root": "use a;\nconst K = 1;", "a": "const K = 1;"}, "2:7", "constant 'K' is already declared in module 'a' (DIR/a.ok:1:7), which this file uses"),
    ({"root": "use a;\nuse b;", "a": "const K = 1;", "b": "const J = 1;\nconst K = 1;"}, "2:5", "modules 'a' and 'b' both declare the constant 'K'; one file cannot use both"),
    ({"root": "use c;\nuse a;\nuse b;", "a": "const K = 1;", "b": "const K = 2;", "c": "use b;\nconst L = K;"}, "3:5", "modules 'a' and 'b' both declare the constant 'K'"),
    ({"root": "use a;\nuse b;", "a": "record K { x: Int }", "b": "const K = 1;"}, "2:5", "'K' is a record in module 'a' and a constant in module 'b'; one file cannot use both"),
    ({"root": "use a;\nuse b;", "a": "const K = 1;", "b": "record K { x: Int }"}, "2:5", "'K' is a constant in module 'a' and a record in module 'b'; one file cannot use both"),
    ({"root": "use a;\nconst K = 1;", "a": "record K { x: Int }"}, "2:7", "'K' cannot be the name of a constant and of a record"),
    ({"root": "use a;\nrecord K { x: Int }", "a": "const K = 1;"}, "2:8", "'K' cannot be the name of a constant and of a record"),
    ({"root": "use a;\nfn f(K: Int) -> Int { return K; }", "a": "const K = 1;"}, "2:6", "'K' is a constant"),
]

# Valid programs with a surprising form, and what check prints.
VALID = [
    ('fn f(ctx: Host, t: Text, p: Bool) { while (t != ");") and p { return; } while (p // );\n ) { return; } while (t == "\\");") { } }', "fn f(ctx: Host, t: Text, p: Bool)"),
    ("fn while(a: Int) { }\nfn f(ctx: Host, a: Int) { while (a) ; while // (\n (a // {\n ) // {\n ; while (a < 1) { while(a); } }", "fn f(ctx: Host, a: Int)"),
    ("fn for(a: Int) { }\nfn var() { }\nfn return_() { for(1); var(); for var in 0..2 { for (var); } var var = 1; var = 2; }", "fn return_()"),
    ("fn break() { }\nfn continue(n: Int) { }\nfn f() { break(); continue(1); for i in 0..9 { if i == 1 { continue(i); continue; } break(); break; } }", "fn f()"),
    ("fn f(drop: Int) -> Int { var x = drop; drop min(drop, x); return drop; }", "fn f(drop: Int) -> Int"),
    ("const const = 1;\nconst drop=0x0a|(~-1);const x = (~const) & drop;fn f()->Int{return (const<<drop)>>x;}", "fn f() -> Int"),
    ("record R { x: Int }\nconst r = 1; // of another name\nfn R(R_: R) { }\nfn f(x: R) { R(x); R(R { x: r }); }", "fn f(x: R)"),
    ("host fn a(ctx: Host);\nhost fn b(ctx: Host, n: Int);", "host fn b(ctx: Host, n: Int)"),
    ("fn f() { return; }", "fn f()"),
    ("fn f(p: Bool) { if p { } else { return; } }", "fn f(p: Bool)"),
    ("fn f(p: Bool) { if p { return; } else { return; } }", "fn f(p: Bool)"),
    ("fn f(b: Bytes) { for i in 0x0..0xA step 0x2 { b[i] = 0xfF; } }", "fn f(b: Bytes)"),
]

# check-v1 and emit-v1 have nothing of this, and still say what they said.
V1_ERRORS = [
    ("fn f(a: Int) -> Int { return a & 1; }", "1:32", "unexpected '&'; use 'and'"),
    ("fn f(a: Int) -> Int { return a | 1; }", "1:32", "unexpected '|'; use 'or'"),
    ("fn f(a: Int) -> Int { return a ^ 1; }", "1:32", "unexpected character '^'"),
    ("fn f(a: Int) -> Int { return ~a; }", "1:30", "unexpected character '~'"),
    ("fn f(a: Int) -> Int { return a << 1; }", "1:33", "expected an expression but found '<'"),
    ("fn f(a: Int) -> Int { return a >> 1; }", "1:33", "expected an expression but found '>'"),
    ("fn f(a: Int) -> Int { return 0x10; }", "1:31", "unexpected 'x' in Int literal (decimal digits only)"),
    ("fn f(a: Int) { }", "1:14", "expected '->' and a return type but found '{'"),
    ("fn f(a: Int) -> Int { return; }", "1:29", "'return' needs a value"),
    ("fn f(a: Int) -> Int { break; }", "1:23", "expected 'let', 'if' or 'return'; there is no assignment and no expression statement"),
    ("fn f(a: Int) -> Int { f(1); }", "1:23", "expected 'let', 'if' or 'return'; there is no assignment and no expression statement"),
    ("const K = 1;", "1:1", "expected 'fn' but found 'const'"),
    ("fn f(a: Int) -> Int { return wrap_add(a, 1); }", "1:38", "function calls are not supported"),
]

B64 = bytes(range(64))

# What the calls are about, the program, and (function, arguments, result or Status, buffers after the call if they change).
CALLS = [
    ("precedence of bit operators", """
fn level(op: Int, a: Int, b: Int) -> Bool {
    if op == 0 { return a & 1 == 1; }               // (a & 1) == 1
    if op == 1 { return 7 == a | b; }
    if op == 2 { return a & b < 3 and not a ^ b != 0; }
    if op == 3 { return a ^ b ^ 1 == 0; }
    if op == 4 { return a >> 1 >> 1 == 2; }          // left to right
    if op == 5 { return (~a) & 0xF == 0xA and ~~a == a and ~(-a) == a - 1; }
    if op == 6 { return a & -1 == a and -1 ^ a == ~a; }    // -1 is a literal, not an operation
    return (if a > 0 then a else b & 1) == a;        // else (b & 1)
}""", [("level", (0, 3, 0), True), ("level", (0, 2, 0), False), ("level", (1, 3, 4), True), ("level", (2, 3, 3), False), ("level", (2, 2, 2), True), ("level", (3, 5, 4), True),
       ("level", (4, 11, 0), True), ("level", (4, 12, 0), False), ("level", (5, 5, 0), True), ("level", (6, -9, 0), True), ("level", (7, 6, 1), True), ("level", (7, -1, 3), False)]),

    ("shifts", """
fn shl(a: Int, n: Int) -> Int { return a << n; }
fn shr(a: Int, n: Int) -> Int { return a >> n; }
fn shl63(a: Int) -> Int { return a << 63; }
fn shl64(a: Int) -> Int { return a << 64; }
fn late(a: Int, n: Int) -> Int { return (1 / a) << n; }
fn order(a: Int, n: Int, d: Int) -> Int { return a << (n / d); }
fn high() -> Int { return 1 << 63; }""",
     [("shl", (1, 62), 2**62), ("shl", (1, 63), OVERFLOW), ("shl", (-1, 63), MIN), ("shl", (-1, 62), -2**62), ("shl", (-2, 62), MIN), ("shl", (-3, 62), OVERFLOW), ("shl", (0, 63), 0),
      ("shl", (MAX, 0), MAX), ("shl", (MIN, 0), MIN), ("shl", (MAX, 1), OVERFLOW), ("shl", (MIN, 1), OVERFLOW), ("shl", (3, -1), SHIFT), ("shl", (3, 64), SHIFT), ("shl", (0, 64), SHIFT),
      ("shl", (MAX, 64), SHIFT), ("shl", (MAX, MIN), SHIFT), ("shl", (MIN, MAX), SHIFT), ("shr", (-1, 63), -1), ("shr", (-8, 1), -4), ("shr", (-7, 1), -4), ("shr", (-1, 1), -1), ("shr", (7, 1), 3),
      ("shr", (MIN, 63), -1), ("shr", (MAX, 63), 0), ("shr", (MIN, 0), MIN), ("shr", (5, 64), SHIFT), ("shr", (5, -1), SHIFT), ("shr", (MIN, MIN), SHIFT), ("shl63", (-1,), MIN), ("shl63", (0,), 0),
      ("shl63", (1,), OVERFLOW), ("shl63", (-2,), OVERFLOW), ("shl64", (0,), SHIFT), ("late", (0, 64), DIV_ZERO), ("late", (2, 64), SHIFT), ("order", (MAX, 99, 0), DIV_ZERO), ("high", (), OVERFLOW)]),

    ("an ordinary expression of literals stops when it runs, a constant when it is compiled", """
const BIG = 0x7FFFFFFFFFFFFFFF;
const SMALL = -BIG - 1;
const ZERO = BIG - BIG;
fn stops(op: Int) -> Int {
    if op == 0 { return BIG + 1; }
    if op == 1 { return -SMALL; }
    if op == 2 { return 1 / ZERO; }
    if op == 3 { return 1 << 64; }
    if op == 4 { return BIG << 1; }
    if op == 5 { return SMALL / -1; }
    return SMALL + BIG;
}""", [("stops", (0,), OVERFLOW), ("stops", (1,), OVERFLOW), ("stops", (2,), DIV_ZERO), ("stops", (3,), SHIFT), ("stops", (4,), OVERFLOW), ("stops", (5,), OVERFLOW), ("stops", (6,), -1)]),

    ("constants", """
const LANES = 8;
const MASK = (1 << LANES) - 1;
const TOP = LANES * 2 - 1;
const STOP = -1;
const GO = "go\\t\\"?\\"";
const wrap_add = 3;                     // values and functions have separate names
record P { LANES: Int }                 // fields too
fn TOP(n: Int) -> Int { return n + TOP; }
fn use_them(op: Int, b: Bytes, t: Text) -> Int {
    if op == 0 { return MASK; }
    if op == 1 { return TOP(TOP); }
    if op == 2 { let p = P { LANES: LANES }; return p.LANES + LANES; }
    if op == 3 { return if t == GO then 1 else STOP; }
    if op == 4 { for i in 0..LANES step LANES / 4 { b[i] = MASK; } return len(b); }
    if op == 5 { b[TOP] = 1; return 0; }
    if op == 6 { return wrap_add(wrap_add, wrap_add) * -LANES; }
    if op == 7 { if op == TOP { return 1; } return 2; }
    return clamp(op, STOP, TOP);
}
fn early(LATER: Int) -> Int { let T = LATER; return T; }
const LATER = 5;                        // the names in the functions above are not affected
fn text(p: Bool) -> Text { return if p then GO else ""; }""",
     [("use_them", (0, b"", ""), 255), ("use_them", (1, b"", ""), 30), ("use_them", (2, b"", ""), 16), ("use_them", (3, b"", 'go\t"?"'), 1), ("use_them", (3, b"", "go"), -1),
      ("use_them", (4, bytes(8), ""), 8, b"\xff\0\xff\0\xff\0\xff\0"), ("use_them", (4, bytes(5), ""), INDEX, b"\xff\0\xff\0\xff"), ("use_them", (5, bytes(16), ""), 0, bytes(15) + b"\1"),
      ("use_them", (5, bytes(15), ""), INDEX), ("use_them", (6, b"", ""), -48), ("use_them", (7, b"", ""), 2), ("use_them", (99, b"", ""), 15), ("early", (7,), 7), ("text", (True,), 'go\t"?"'), ("text", (False,), "")]),

    ("a declared name wins over a new built-in, but only where it is visible", {
        "table": "use one;\nfn before(a: Int, b: Int) -> Int { return wrap_mul(a, b); }\n"        # hidden in 'two': the built-in one
                 "fn first(a: Int, b: Int) -> Int { return wrap_add(a, b); }\n"
                 "fn both(a: Int, b: Int) -> Int { return through(a, b) + before(a, b); }",
        "one": "use two;\nfn through(a: Int, b: Int) -> Int { return wrap_mul(a, b); }",
        "two": "fn wrap_mul(a: Int, b: Int) -> Int { return 1000 + a - b; }"},
     [("before", (MAX, 2), -2), ("first", (MAX, 1), MIN), ("through", (MAX, 2), OVERFLOW), ("through", (5, 2), 1003), ("both", (5, 2), 1013)]),

    ("functions with the names of the built-in ones, also below the first use", """
fn first(a: Int, b: Int) -> Int { return wrap_add(a, b); }
fn wrap_add(a: Int, b: Int) -> Int { return a * 10 + b; }
fn second(a: Int, b: Int) -> Int { return wrap_add(a, b); }
fn min2(a: Int, b: Int) -> Int { return min(wrap_mul(a, b), 0x7F); }""", [("first", (MAX, 1), MIN), ("second", (4, 2), 42), ("min2", (MAX, 2), -2), ("min2", (99, 2), 127)]),

    ("the words of v0.8 are names, next to their new meaning", """
record F32 { mut: Int, state: Bool }
fn drop(n: Int) -> Int { return n + 1; }
fn while(n: Int, b: Bytes) { b[0] = n; }
fn break(continue: Int, drop: Int) -> Int { return continue * 10 + drop; }
fn const(mut: F32, ref: Bytes, max: Int) -> Int {
    var break = mut.mut; var continue = max; var drop = 0; var const = 1;
    for state in 0..max {
        if state == 3 { break; }
        if state == 1 { continue; }
        break = break + state; continue = break; ref[state] = 7; drop = drop + 1; const = const << 1;
    }
    while(continue, ref);
    drop drop(1);
    drop break(break(1, 2), drop(3));
    return break(break, drop) + const + drop(drop);
}
fn call(b: Bytes, n: Int) -> Int { return const(F32 { mut: 1, state: n < 5 }, b, n); }""",
     [("call", (bytes(4), 9), 3 * 10 + 2 + 4 + 3, b"\3\0\7\0"), ("call", (bytes(4), 0), 10 + 0 + 1 + 1, b"\0\0\0\0"), ("call", (b"", 0), INDEX)]),

    ("var with every type", """
fn vars(n: Int, t: Text, p: Bool) -> Text {
    var found = false;
    var name: Text = "none";
    var last = t;
    var ok: Bool = p;
    for i in 0..n {
        ok = not ok;
        if i == 2 { found = true; name = t; }
        if ok and found { last = name; name = "changed"; found = i < 5; }
    }
    return if found then name else last;
}
fn fresh(n: Int) -> Int {
    var t = 0;
    for i in 0..n { var seen = false; var s = ""; if seen or s != "" { return -1; } seen = true; s = "x"; if seen and s == "x" { t = t + 1; } }
    return t;
}
fn swap(p: Bool) -> Bool { var a = p; var b = not p; let t = a; a = b; b = t; return a and not b; }""",
     [("vars", (0, "a", True), "a"), ("vars", (3, "a", True), "a"), ("vars", (4, "a", True), "changed"), ("vars", (9, "b", True), "changed"), ("vars", (4, "b", False), "changed"), ("vars", (1, "b", True), "b"), ("vars", (3, "b", False), "changed"), ("fresh", (4,), 4),
      ("swap", (True,), False), ("swap", (False,), True)]),

    ("break and continue leave the innermost loop", """
fn nested(b: Bytes, n: Int, stop: Int, skip: Int) -> Int {
    var passes = 0;
    for i in 0..n {
        for j in 0..n {
            if j == skip { continue; }
            if j == stop { break; }
            b[i * n + j] = i + j;
            passes = passes + 1;
        }
        if i == stop { break; }
        passes = passes + 100;
    }
    return passes;
}
fn stepped(n: Int, by: Int) -> Int {
    var t = 0;
    for i in 0..n step by { if i % 2 == 1 { continue; } if i > 20 { break; } t = t + i; }
    return t;
}
fn search(ctx: Int, b: Bytes, wanted: Int) -> Int {
    for i in 0..len(b) { if b[i] == wanted { if i % 2 == 0 { continue; } else { return i; } } }
    return -1;
}
fn at_most(n: Int, limit: Int) -> Int {              // a 'while' with a limit
    var left = n;
    for pass in 0..limit { if not left > 1 { break; } left = if left % 2 == 0 then left / 2 else 3 * left + 1; }
    return left;
}
fn last_pass() -> Int { var last = 0; for i in 9223372036854775800..9223372036854775807 { last = i; if i % 2 == 0 { continue; } } return last; }""",
     [("nested", (bytes(9), 3, 9, 9), 309, bytes([0, 1, 2, 1, 2, 3, 2, 3, 4])), ("nested", (b"\x09" * 9, 3, 1, 9), 102, b"\0\x09\x09\1\x09\x09\x09\x09\x09"),
      ("nested", (bytes(9), 3, 9, 0), 306, bytes([0, 1, 2, 0, 2, 3, 0, 3, 4])), ("nested", (bytes(8), 3, 9, 9), INDEX, bytes([0, 1, 2, 1, 2, 3, 2, 3])),
      ("nested", (bytes(4), 9, 2, 9), INDEX, bytes([0, 1, 0, 0])), ("stepped", (100, 1), 110), ("stepped", (100, 3), 36), ("stepped", (100, 0), STEP), ("stepped", (MAX, 2**61), 0),
      ("search", (0, b"\5\5", 5), 1), ("search", (0, b"\5\4\5", 5), -1), ("at_most", (6, 100), 1), ("at_most", (6, 3), 5), ("at_most", (6, 0), 6), ("last_pass", (), MAX - 1)]),

    ("a preflight is about all passes, also those that do not run", """
fn fill(b: Bytes, n: Int, stop: Int) -> Int {
    for i in 0..n { if i == stop { break; } b[i] = 1; }
    return 0;
}
fn skip(b: Bytes, n: Int) -> Int {
    for i in 0..n { if i >= len(b) { continue; } b[i] = b[i] + 1; }
    return 0;
}
fn after(b: Bytes, n: Int) -> Int {
    var t = 0;
    for i in 0..n { b[i] = i; if b[i] == 9 { continue; } t = t + b[i + 1]; }
    return t;
}""", [("fill", (bytes(10), 10, 99), 0, b"\1" * 10), ("fill", (bytes(10), 11, 10), 0, b"\1" * 10), ("fill", (bytes(10), 11, 11), INDEX, b"\1" * 10), ("fill", (bytes(10), MAX, 3), 0, b"\1\1\1" + bytes(7)),
           ("fill", (b"", 20, 0), 0), ("skip", (bytes(10), 10), 0, b"\1" * 10), ("skip", (bytes(10), 1000), 0, b"\1" * 10), ("skip", (b"\1\xff", 1000), NARROW, b"\2\xff"),
           ("after", (bytes(11), 10), 0, bytes(range(10)) + b"\0"), ("after", (bytes(10), 10), 0, bytes(range(10))), ("after", (bytes(9), 10), INDEX, bytes(range(9)))]),

    ("masks and operands that stop, in both copies of a loop", """
fn table(b: Bytes, n: Int, d: Int) -> Int {          // the index is known to be 0..63, but 10 / (d - i) can stop
    var t = 0;
    for i in 0..n { b[i & 7] = i & 255; t = t + b[(10 / (d - i)) & 63]; }
    return t;
}
fn product(b: Bytes, n: Int, k: Int) -> Int {        // the same with an overflow
    for i in 0..n { b[(i * k) & 63] = 1; b[63 & ((i << 1) + k)] = 2; }
    return 0;
}
fn shifted(b: Bytes, n: Int, by: Int) -> Int {       // an unknown index and an unknown count
    var t = 0;
    for i in 0..n { b[i] = b[i >> by] ^ 1; t = t + ((b[i] << 55) >> 55); }
    return t;
}
fn either(b: Bytes, n: Int, m: Int) -> Int {
    for i in 0..n { b[(i & 3) | 4] = i; b[(i & 3) ^ 7] = m & i; }
    return 0;
}
fn wrap(b: Bytes, n: Int, k: Int) -> Int {           // a wrapped index can be anything
    for i in 0..n { b[wrap_add(i, k)] = 1; }
    return 0;
}
fn negative(b: Bytes, n: Int, m: Int) -> Int {       // so can one with a mask that can be negative, and ~i is below 0
    for i in 0..n { b[i & m] = 1; }
    for i in 0..n { b[~(~i)] = 2; }
    for i in 0..n { b[~i] = 3; }
    return 0;
}""", [("table", (bytes(64), 5, 3), DIV_ZERO, bytes([0, 1, 2, 3]) + bytes(60)), ("table", (B64, 3, 20), 0, bytes([0, 1, 2]) + B64[3:]), ("table", (bytes(8), 9, 3), INDEX, bytes([0, 1, 2]) + bytes(5)),
           ("table", (bytes(64), 20, -1), 112, bytes([16, 17, 18, 19, 12, 13, 14, 15]) + bytes(56)), ("table", (b"", 9, 1), INDEX),
           ("product", (bytes(64), 9, 2**62 - 1), OVERFLOW, b"\1\2\0\2" + bytes(58) + b"\1\1"), ("product", (bytes(64), 9, MAX), OVERFLOW, b"\1" + bytes(62) + b"\1"),
           ("product", (bytes(64), 9, MIN), OVERFLOW, b"\1\0\2" + bytes(61)),
           ("shifted", (bytes(10), 10, 1), 5, bytes([1, 0, 1, 1, 0, 0, 0, 0, 1, 1])), ("shifted", (bytes(10), 10, 64), SHIFT), ("shifted", (bytes(10), 10, -1), SHIFT),
           ("shifted", (b"\0\xff", 3, 0), INDEX, b"\1\xfe"), ("either", (bytes(8), 4, 1), 0, bytes([0, 0, 0, 0, 1, 0, 2, 3])), ("either", (bytes(7), 4, 1), INDEX, bytes(7)),
           ("wrap", (bytes(9), 9, 0), 0, b"\1" * 9), ("wrap", (bytes(9), 9, MIN), INDEX), ("wrap", (bytes(9), 9, 1), INDEX, b"\0" + b"\1" * 8),
           ("negative", (bytes(9), 9, 3), INDEX, b"\2" * 9), ("negative", (bytes(9), 9, -1), INDEX, b"\2" * 9), ("negative", (bytes(8), 9, 3), INDEX, b"\2" * 8), ("negative", (bytes(1), 0, 0), 0)]),

    ("the ranges of | and ^", """
fn index(b: Bytes, n: Int, x: Int, y: Int) -> Int {  // 5 | 2 is 7, more than both ranges have
    for i in 0..n { b[i] = 1; b[clamp(x, 0, 5) | clamp(y, 0, 6)] = 2; b[clamp(x, 0, 5) ^ clamp(y, 0, 6)] = 3; }
    return 0;
}
fn below(b: Bytes, n: Int, x: Int, y: Int) -> Int {  // one operand can be negative, so the result can be too
    for i in 0..n { b[i] = clamp(x, 0, 7) | clamp(y, -3, 3); b[clamp(x, 0, 7) ^ clamp(y, -3, 3)] = 4; }
    return 0;
}
fn times(x: Int, y: Int) -> Int { return (clamp(x, 0, 4) | clamp(y, 0, 3)) * 0x1FFFFFFFFFFFFFFF; }""",
     [("index", (bytes(8), 8, 5, 2), 0, b"\1\1\1\1\1\1\1\3"), ("index", (bytes(7), 7, 5, 2), INDEX, b"\1" + bytes(6)), ("index", (bytes(7), 7, 5, 4), 0, b"\1\3\1\1\1\2\1"),
      ("below", (bytes(8), 8, 4, 3), 0, b"\7\7\7\7\7\7\7\4"), ("below", (bytes(8), 8, 4, -3), NARROW), ("below", (bytes(8), 8, 0, -1), NARROW), ("times", (4, 0), 4 * (2**61 - 1)), ("times", (4, 3), OVERFLOW),
      ("times", (4, 1), OVERFLOW)]),

    ("where a call as a statement ends", """
fn say(b: Bytes, t: Text, u: Text) { b[0] = b[0] + 1; if t == u { b[1] = b[1] + 1; } }
fn calls(b: Bytes) -> Int {
    say(b, ")", ")");
    say(b, "(;", "(;") ;
    say(b, "\\\")", "\\\")"
    ) // the end is on the next line );
    ;
    say(b, // this ) is not the end; and this ( is not a start
        "//", "//");
    say(b, (("a")), "b");
    drop // f(
      min // 1, 2);
      ( 1, 2 ) ;
    return 0;
}""", [("calls", (bytes(2),), 0, b"\5\4")]),

    ("functions without a result", """
fn put(b: Bytes, i: Int, v: Int) { if i < 0 { return; } b[i] = v; }
fn nothing() { }
fn quiet(n: Int) { let half = n / 2; var t = half; for i in 0..n { if i == 3 { return; } t = 100 / (n - i); } }
fn fill(b: Bytes, v: Int) { for i in 0..len(b) { put(b, i, v + i); } }
fn run(b: Bytes, op: Int, v: Int) -> Int {
    nothing();
    if op == 0 { fill(b, v); return b[0]; }
    if op == 1 { put(b, -1, 999); put(b, 1, v); return 1; }
    if op == 2 { b[0] = 5; put(b, 1 / v, 1); return 2; }
    if op == 3 { quiet(v); return 3; }
    if op == 4 { for i in 0..20 { if i > len(b) { break; } put(b, i, i & 1); } return 4; }
    drop put_and_count(b, 0, 1); drop min(1, 2); drop len(b); drop add_fits(1, 2); drop clamp(1, 2, v);
    return 5;
}""".replace("fn run", "fn put_and_count(b: Bytes, i: Int, v: Int) -> Int { put(b, i, v); return len(b); }\nfn run"),
     [("put", (bytes(2), 1, 7), 0, b"\0\7"), ("put", (bytes(2), -1, 7), 0), ("put", (bytes(2), 2, 7), INDEX), ("put", (bytes(2), 0, 256), NARROW), ("nothing", (), 0), ("quiet", (9,), 0), ("quiet", (0,), 0),
      ("run", (bytes(3), 0, 7), 7, b"\7\x08\x09"), ("run", (bytes(3), 0, 254), NARROW, b"\xfe\xff\0"), ("run", (bytes(3), 1, 7), 1, b"\0\7\0"), ("run", (bytes(3), 1, -7), NARROW),
      ("run", (bytes(3), 2, 0), DIV_ZERO, b"\5\0\0"), ("run", (bytes(3), 2, 1), 2, b"\5\1\0"), ("run", (b"", 2, 0), INDEX), ("run", (b"", 3, 2), 3), ("run", (bytes(20), 4, 0), 4, b"\0\1" * 10),
      ("run", (bytes(3), 4, 0), INDEX, b"\0\1\0"), ("run", (bytes(3), 5, 3), 5, b"\1\0\0"), ("run", (bytes(3), 5, 1), CLAMP, b"\1\0\0")]),

    ("the order of evaluation", """
fn note(log: Bytes, id: Int) -> Int { log[0] = log[0] + 1; log[log[0]] = id; return id; }
fn mark(log: Bytes, a: Int, b: Int) { log[0] = log[0] + 1; log[log[0]] = a * 10 + b; }
fn order(op: Int, log: Bytes, d: Int) -> Int {
    if op == 0 { return note(log, 4) << note(log, 2); }
    if op == 1 { return wrap_add(note(log, 1), note(log, 2)) & note(log, 3); }
    if op == 2 { mark(log, note(log, 1), note(log, 2)); return log[0]; }
    if op == 3 { mark(log, 1 / d, note(log, 2)); return log[0]; }
    if op == 4 { drop note(log, 3); drop wrap_mul(note(log, 4), 1 / d); return 0; }
    if op == 5 { return log[0] | note(log, 1) | log[0]; }     // what has been read stays
    return note(log, 1) >> (note(log, 2) * 40);
}""", [("order", (0, bytes(9), 0), 16, b"\2\4\2" + bytes(6)), ("order", (1, bytes(9), 0), 3, b"\3\1\2\3" + bytes(5)), ("order", (2, bytes(9), 0), 3, b"\3\1\2\x0c" + bytes(5)),
           ("order", (3, bytes(9), 0), DIV_ZERO), ("order", (4, bytes(9), 0), DIV_ZERO, b"\2\3\4" + bytes(6)), ("order", (5, b"\4" + bytes(9), 0), 5, b"\5\0\0\0\0\1" + bytes(4)),
           ("order", (6, bytes(9), 0), SHIFT, b"\2\1\2" + bytes(6))]),
]

# A program, and the names that its C has among those that v0.8 can add.
TEXTS = [
    ("fn f(a: Int) -> Int { return a; }", []),
    ("fn f(a: Int) -> Int { return a & 255; }", []),
    ("fn f(b: Bytes) -> Int { return (b[0] << 8) | b[1]; }", ["ok_signed"]),
    ("fn f(b: Bytes) -> Int { return b[0] | b[1]; }", []),
    ("fn f(b: Bytes) -> Int { return b[0] >> 4; }", []),
    ("fn f(a: Int) -> Int { return a | 1; }", ["ok_signed"]),
    ("fn f(a: Int) -> Int { return a >> 4; }", ["ok_shift_down"]),
    ("fn f(a: Int) -> Int { return 1 >> a; }", ["ok_shr", "ok_shift_down", "OK_SHIFT"]),
    ("fn f(a: Int) -> Int { return a << 1; }", ["ok_shl", "ok_signed", "OK_SHIFT"]),
    ("fn f(a: Int) -> Int { return ~a; }", ["ok_signed"]),
    ("fn f(a: Int) -> Int { return wrap_mul(a, a); }", ["ok_signed"]),
    ("fn wrap_mul(a: Int) -> Int { return a; }\nfn f(a: Int) -> Int { return wrap_mul(a); }", []),
    ("fn f(a: Int) -> Int { for i in 0..a { if i == 3 { break; } } var p = true; p = false; return 0x10; }", []),
    ("const K = 1 << 5;\nfn f(a: Int) -> Int { return K; }", []),
    ("fn g() { }\nfn f(a: Int) -> Int { g(); drop min(1, 2); return 1; }", ["without a result"]),
    ("fn f() { }", ["without a result", "no result"]),
]
