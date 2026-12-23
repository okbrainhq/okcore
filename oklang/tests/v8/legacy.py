"""Programs that v0.7 refuses for something that a later version has, and what v0.7 says.

These tests were in ../run.sh, ../records/run.py and ../v7/run.py. Each says that a feature does
not exist, so it cannot be true for the compiler of today. run.py runs them with the compiler of
v0.7, and compare.py gives them to both.

A program is {file: text}; the given file is the first. After the position and the message of v0.7
comes what this version says: VALID, or the position and the message of another error.
"""
VALID = None


def body(statements):  # as in ../run.sh: they start at line 2, column 5
    return {"bad": f"fn f(a: Int, s: Text, b: Bool) -> Int {{\n    {statements}\n    return 0;\n}}\n"}


def edit(statements):  # as in ../records/run.py: they start at line 3
    return {"bad": f"record Edit {{ rating: Int, pick: Bool }}\nfn f(e: Edit, n: Int, b: Bool) -> Int {{\n{statements}\n}}\n"}


def host(statements):  # as in ../v7/run.py: they start at line 2
    return {"root": f"fn f(ctx: Host, n: Int, b: Bool, buf: Bytes) -> Int {{\n{statements}\n}}\n"}


ERRORS = [
    # ../run.sh; the first one is still an error of check-v1, and is still there for it
    ({"noarrow": "fn f(a: Int) { return 1; }\n"}, "1:14", "expected '->' and a return type",
     ("1:23", "function 'f' has no result, so its 'return' has no value; write: return;")),
    (body("var x = a == 1;"), "2:13", "a 'var' holds an Int, but this value is Bool; use 'let'", VALID),
    (body("var x = s;"), "2:13", "a 'var' holds an Int, but this value is Text; use 'let'", VALID),
    (body("var x: Bool = b;"), "2:19", "a 'var' holds an Int, but this value is Bool", VALID),
    (body("var x = add_fits(a, a);"), "2:13", "a 'var' holds an Int, but this value is Bool", VALID),
    (body("break;"), "2:5", "expected 'let', 'var', 'if', 'for', 'return' or an assignment", ("2:5", "'break' is not in a loop")),
    (body("return 1.5;"), "2:13", "Int literals have no decimal point", ("2:12", "function 'f' returns Int, but this value is F64")),
    (body("let x = 1.5;"), "2:14", "Int literals have no decimal point", VALID),
    (body("let x = max(a, 1);"), "2:16", "unknown function 'max'; only len, read_at, write_at, sync, add_fits, min, clamp and functions defined earlier in this file can be called", VALID),
    ({"bad": "fn f(a: Int, s: Text, b: Bytes, h: File, w: Samples) -> Int {\nreturn b[0..2];\n}\n"}, "2:11", "expected ']' but found '..'",
     ("2:8", "a slice can only be passed to a function, for a buffer")),
    # ../records/run.py
    (edit("var x = e; return 1;"), "3:9", "a 'var' holds an Int, but this value is Edit; use 'let'",
     ("3:9", "a 'var' cannot hold a record, but this value is Edit; use 'let'")),
    (edit("var x: Edit = e; return 1;"), "3:15", "a 'var' holds an Int, but this value is Edit",
     ("3:15", "a 'var' cannot hold a record, but this value is Edit; use 'let'")),
    ({"bad": "record Edit { a: Text }"}, "1:18", "a field must be Int or Bool, but found 'Text'", ("1:18", "a field must be Int, Bool, F32 or F64, but found 'Text'")),
    ({"bad": "record Edit { a: Bytes }"}, "1:18", "a field must be Int or Bool, but found 'Bytes'", ("1:18", "a field must be Int, Bool, F32 or F64, but found 'Bytes'")),
    ({"bad": "record Edit { rating: Int, pick: Bool }\nrecord Two { e: Edit }"}, "2:17", "a field must be Int or Bool, but found 'Edit'",
     ("2:17", "a field must be Int, Bool, F32 or F64, but found 'Edit'")),
    (edit("return e.rating.x;"), "3:16", "a field is an Int or a Bool; it has no fields of its own", ("3:16", "a field is a number or a Bool; it has no fields of its own")),
    # ../v7/run.py
    ({"root": "host fn f(ctx: Host);"}, "1:21", "expected '->' and a return type but found ';'", VALID),
    (host("while b { break; }\nreturn 1;"), "2:11", "expected 'let', 'var', 'if', 'for', 'return' or an assignment", VALID),
    (host("while b { continue; }\nreturn 1;"), "2:11", "expected 'let', 'var', 'if', 'for', 'return' or an assignment", VALID),
    ({"root": "record R { ctx: Host }"}, "1:17", "a field must be Int or Bool, but found 'Host'", ("1:17", "a field must be Int, Bool, F32 or F64, but found 'Host'")),
]
