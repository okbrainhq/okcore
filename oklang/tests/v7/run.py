#!/usr/bin/env python3
"""Tests of v0.7: modules, host functions and 'while', with src/ok.c: python3 tests/v7/run.py

Needs what ../records/run.py needs, and uses its functions, builds and compiler
flags: both builds of the compiler, and their C with sanitizers, -O2 and -O3.
patch(1) is needed to compare with v0.6: ok-v7-to-v6.patch turns src/ok.c into it.

  --rounds N      number of random programs that run; 60 if omitted
  --seed N        seed of the first one
"""
import argparse
import concurrent.futures
import copy
import hashlib
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True  # no __pycache__ in the source tree
HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(HERE.parent / "records"))  # before this directory: both have a run.py
import fuzz
import run as base
from run import BUILDS, CC, C_FLAGS, build, check, run
sys.path.append(str(HERE))
import programs

COMMANDS = "check", "emit", "header"
V6_SHA256 = "01f8e3ff53cc452b4aaa91a4ba347bd1091441601cbf991ea7e2418baae7c4cc"  # of src/ok.c in v0.6
CTX = "fn f(ctx: Host, n: Int, b: Bool, buf: Bytes) -> Int {\n"
OPEN = "host fn open(ctx: Host, n: Int) -> Int;\n"


def body(statements):  # they start at line 2
    return CTX + statements + "\n}\n"


# The files, the position and the message. The first file is the given one, root.ok; the position is in it
# unless another one is named.
ERRORS = [
    # ---------- use
    ({"root": "use a;"}, "1:5", "cannot open module 'a' (DIR/a.ok): No such file or directory"),
    ({"root": "use a\nfn f() -> Int { return 1; }", "a": ""}, "2:1", "expected ';' but found 'fn'"),
    ({"root": "use;", "a": ""}, "1:4", "expected a module name but found ';'"),
    ({"root": "use let;"}, "1:5", "expected a module name, but 'let' is a reserved word"),
    ({"root": "use " + "a" * 64 + ";"}, "1:5", "name is longer than 63 characters"),
    ({"root": "fn f() -> Int { return 1; }\nuse a;", "a": "record R { x: Int }"}, "2:1", "'use' must come first in the file"),
    ({"root": "record Q { x: Int }\nuse a;\nfn f() -> Int { return 1; }", "a": "record R { x: Int }"}, "2:1", "'use' must come first in the file"),
    ({"root": "fn f() -> Int { use a; return 1; }"}, "1:17", "expected 'let', 'var', 'if', 'for', 'return' or an assignment"),
    ({"root": "use a;\nuse a;\nfn f() -> Int { return 1; }", "a": "record R { x: Int }"}, "2:5", "module 'a' is already used in this file"),
    ({"root": "use a;", "a": "record R { x: Int }"}, "1:7", "expected 'fn' but found end of file"),
    ({"root": "use a;\nrecord Q { x: Int }", "a": "fn g() -> Int { return 1; }"}, "2:20", "a file needs at least one function"),
    ({"root": "use a;\nfn f() -> Int { return 1; }", "a": ""}, "a:1:1", "expected 'fn' but found end of file"),
    ({"root": "use a;\nfn f() -> Int { return 1; }", "a": "// nothing\nuse b;\n", "b": "record R { x: Int }"}, "a:3:1", "expected 'fn' but found end of file"),
    # Only a name in the same directory
    *(({"root": f"use {name};\nfn f() -> Int {{ return 1; }}", "a": "record R { x: Int }", "sub/b": "record R { x: Int }"}, at, message)
      for name, at, message in [
          ('"a"', "1:5", "expected a module name but found a Text literal"),
          ("a.ok", "1:6", "a module is only a name, without a path or '.ok'"),
          ("sub/b", "1:8", "a module is only a name, without a path or '.ok'"),
          ("../a", "1:5", "expected a module name but found '..'"),
          ("./a", "1:5", "expected a module name but found '.'"),
          ("/a", "1:5", "expected a module name but found '/'"),
          ("a, b", "1:6", "expected ';' but found ','"),
          ("sub", "1:5", "cannot open module 'sub' (DIR/sub.ok): No such file"),
          ("b", "1:5", "cannot open module 'b' (DIR/b.ok): No such file"),
      ]),
    # Circles
    ({"root": "use root;\nfn f() -> Int { return 1; }"}, "1:5", "module 'root' cannot use itself"),
    ({"root": "use a;", "a": "use a;"}, "a:1:5", "module 'a' cannot use itself"),
    ({"root": "use a;", "a": "// a\nuse root;"}, "a:2:5", "modules cannot use each other in a circle: root -> a -> root"),
    ({"root": "use d;\nuse a;", "d": "record D { x: Int }", "a": "use d;\nuse b;", "b": "use d;\nuse c;", "c": "use a;"}, "c:1:5",
     "modules cannot use each other in a circle: a -> b -> c -> a"),
    # Errors in a module, in the parser and in the checker, name its file
    ({"root": "use a;\nfn f() -> Int { return 1; }", "a": "use b;\nfn g() -> Int { return 1; }", "b": "fn h() -> Int { return 1 }"}, "b:1:26", "expected ';' but found '}'"),
    ({"root": "use a;\nfn f() -> Int { return 1; }", "a": "fn g() -> Int { return true; }"}, "a:1:24", "function 'g' returns Int, but this value is Bool"),
    ({"root": "use a;\nfn f() -> Int { return true; }", "a": "fn g() -> Int { return 1; }"}, "2:24", "function 'f' returns Int, but this value is Bool"),
    ({"root": "use a;\nfn f() -> Int { return 1; }", "a": "fn g() -> Int { }"}, "a:1:17", "can reach its end without a 'return'"),
    ({"root": "use a;\nfn f() -> Int { return 1; }", "a": "fn min(x: Int) -> Int { return x; }"}, "a:1:4",
     "'min' is a built-in function; in a program with several functions, none can have its name"),
    # Visible is only what is in the file, or in a module that it names itself
    ({"root": "use a;\nfn f() -> Int { return h(); }", "a": "use b;\nfn g() -> Int { return h(); }", "b": "fn h() -> Int { return 1; }"}, "2:24",
     "function 'h' is in module 'b'; to name it here, add: use b;"),
    ({"root": "use a;\nuse b;\nfn f() -> Int { return 1; }", "a": "fn g() -> Int { return 1; }", "b": "fn h() -> Int { return g(); }"}, "b:1:24",
     "function 'g' is in module 'a'; to name it here, add: use a;"),
    ({"root": "use a;\nfn f(r: R) -> Int { return 1; }", "a": "use b;\nfn g(r: R) -> Int { return 1; }", "b": "record R { x: Int }"}, "2:9",
     "record 'R' is in module 'b'; to name it here, add: use b;"),
    ({"root": "use a;\nfn f() -> Int { let r = R { x: 1 }; return 1; }", "a": "use b;\nfn g(r: R) -> Int { return 1; }", "b": "record R { x: Int }"}, "2:25",
     "record 'R' is in module 'b'; to name it here, add: use b;"),
    ({"root": "use a;\nfn f() -> Int { return h(); }", "a": "fn g() -> Int { return 1; }"}, "2:25",
     "unknown function 'h'; only len, read_at, write_at, sync, add_fits, min, clamp and functions defined earlier in this file can be called, or in a module that it uses"),
    ({"root": "use a;\nfn f() -> Int { return 1; }", "a": "fn g() -> Int { return f(); }"}, "a:1:25", "unknown function 'f'"),
    # One name, one function or record, in the whole program
    ({"root": "use a;\nfn g() -> Int { return 1; }", "a": "\n fn g() -> Int { return 1; }"}, "2:4",
     "function 'g' is already defined in module 'a' (DIR/a.ok:2:5); the names of functions are unique in a program"),
    ({"root": "use a;\nuse b;\nfn f() -> Int { return 1; }", "a": "fn g() -> Int { return 1; }", "b": "host fn g(c: Host) -> Int;"}, "b:1:9",
     "function 'g' is already defined in module 'a'"),
    ({"root": "use a;\nrecord R { x: Int }", "a": "record R { x: Int }"}, "2:8",
     "record 'R' is already declared in module 'a' (DIR/a.ok:1:8); the names of records are unique in a program"),
    ({"root": "use a;\nrecord R { x: Int }", "a": "use b;\nrecord Q { x: Int }", "b": "record R { x: Int }"}, "2:8", "record 'R' is already declared in module 'b'"),
    ({"root": "use a;\nfn f(R: Int) -> Int { return R; }", "a": "record R { x: Int }"}, "2:6", "'R' is a record; parameters, variables and loop indexes"),
    ({"root": "use a;\nfn f() -> Int { let R = 1; return R; }", "a": "record R { x: Int }"}, "2:21", "'R' is a record"),
    # ---------- host functions
    ({"root": "host fn f() -> Int;"}, "1:11", "the first parameter of a host function must be a Host"),
    ({"root": "host fn f(n: Int, ctx: Host) -> Int;"}, "1:11", "the first parameter of a host function must be a Host"),
    ({"root": "record Host { x: Int }\nhost fn f(ctx: Host) -> Int;"}, "2:11", "the first parameter of a host function must be a Host"),
    ({"root": "host fn f(ctx: Host) -> Text;"}, "1:25", "a host function returns an Int, a Bool or a record, not Text"),
    ({"root": "host fn f(ctx: Host) -> Bytes;"}, "1:25", "only a parameter can have type Bytes"),
    ({"root": "host fn f(ctx: Host) -> File;"}, "1:25", "only a parameter can have type File"),
    ({"root": "host fn f(ctx: Host) -> Host;"}, "1:25", "only a parameter can have type Host"),
    ({"root": "host fn f(ctx: Host);"}, "1:21", "expected '->' and a return type but found ';'"),
    ({"root": "host fn f(ctx: Host) -> Int { return 1; }"}, "1:29", "a host function has no body: the C program defines it; end it with ';'"),
    ({"root": "host fn f(ctx: Host) -> Int"}, "1:28", "expected ';' but found end of file"),
    ({"root": "host f(ctx: Host) -> Int;"}, "1:6", "expected 'fn' after 'host' but found 'f'"),
    ({"root": "host record R { x: Int }"}, "1:6", "expected 'fn' after 'host' but found 'record'"),
    ({"root": "host fn f(ctx: Host, ctx: Int) -> Int;"}, "1:22", "'ctx' is already defined at line 1, column 11"),
    ({"root": "host fn f(ctx: Host, r: R) -> Int;\nrecord R { x: Int }"}, "1:25", "but found 'R'"),
    ({"root": "host fn len(ctx: Host) -> Int;\nfn f() -> Int { return 1; }"}, "1:9", "'len' is a built-in function"),
    ({"root": OPEN + "fn open() -> Int { return 1; }"}, "2:4", "function 'open' is already defined at line 1, column 9"),
    ({"root": "fn g(ctx: Host) -> Int { return open(ctx, 1); }\n" + OPEN}, "1:37", "unknown function 'open'"),
    ({"root": OPEN + body("return open(n, n);")}, "3:13", "argument 1 of open(ctx: Host, n: Int) must be Host but is Int"),
    ({"root": OPEN + body("return open(0, n);")}, "3:13", "must be Host but is Int"),
    ({"root": OPEN + body("return open(buf, n);")}, "3:13", "must be Host but is Bytes"),
    ({"root": OPEN + body("return open(ctx, ctx);")}, "3:18", "argument 2 of open(ctx: Host, n: Int) must be Int but is Host"),
    ({"root": OPEN + body("return open(ctx);")}, "3:16", "too few arguments; the call is open(ctx: Host, n: Int)"),
    ({"root": OPEN + body("return open(if b then ctx else ctx, n);")}, "3:23", "'ctx' is a Host; it can only be passed to a function"),
    ({"root": OPEN + body("open(ctx, n);\nreturn 1;")}, "3:1", "a call is not a statement; use its result"),
    ({"root": OPEN + "fn f(n: Int) -> Int { return open(ctx, n); }"}, "2:35", "unknown name 'ctx'"),
    ({"root": OPEN + "fn f(b: Bytes, n: Int) -> Int { return open(b, n); }"}, "2:45", "must be Host but is Bytes"),
    # ---------- Host
    ({"root": "fn f(ctx: Host) -> Host { return ctx; }"}, "1:20", "only a parameter can have type Host; use Int, Text, Bool or a record here"),
    ({"root": body("return ctx;")}, "2:8", "'ctx' is a Host; it can only be passed to a function"),
    ({"root": body("let c = ctx;\nreturn 1;")}, "2:9", "'ctx' is a Host; it can only be passed to a function"),
    ({"root": body("let c: Host = ctx;\nreturn 1;")}, "2:8", "only a parameter can have type Host"),
    ({"root": body("var c = ctx;\nreturn 1;")}, "2:9", "'ctx' is a Host; it can only be passed to a function"),
    ({"root": body("ctx = 1;\nreturn 1;")}, "2:1", "'ctx' is a parameter and cannot be assigned"),
    ({"root": body("if ctx == ctx { return 1; }\nreturn 2;")}, "2:4", "'ctx' is a Host; it can only be passed to a function"),
    ({"root": body("if ctx == 0 { return 1; }\nreturn 2;")}, "2:4", "'ctx' is a Host; it can only be passed to a function"),
    ({"root": body("return ctx + 1;")}, "2:8", "'ctx' is a Host; it can only be passed to a function"),
    ({"root": body("return ctx[0];")}, "2:8", "'ctx' is Host; only Bytes and Samples have elements"),
    ({"root": body("return ctx.n;")}, "2:8", "'ctx' is Host; only a record has fields"),
    ({"root": body("return len(ctx);")}, "2:12", "must be a Bytes or Samples parameter but is Host"),
    ({"root": body("return sync(ctx);")}, "2:13", "argument 1 of sync(file) must be File but is Host"),
    ({"root": body("return Host(1);")}, "2:12", "unknown function 'Host'"),
    ({"root": body("return Host { x: 1 };")}, "2:8", "unknown record 'Host'"),
    ({"root": body("buf[0] = ctx;\nreturn 1;")}, "2:10", "'ctx' is a Host; it can only be passed to a function"),
    ({"root": "record R { ctx: Host }"}, "1:17", "a field must be Int or Bool, but found 'Host'"),
    ({"root": "record R { x: Int }\n" + body("let r = R { x: ctx };\nreturn 1;")}, "3:16", "'ctx' is a Host; it can only be passed to a function"),
    ({"root": body("return 1;") + "record Host { x: Int }"}, "4:8", "'Host' is a built-in type"),
    ({"root": "fn f(s: String) -> Int { return 1; }"}, "1:9", "but found 'String'; a context of the C program is a Host"),
    # A program has either the type or a record of that name
    ({"root": "use a;\nuse b;\nfn f() -> Int { return 1; }", "a": "record Host { x: Int }", "b": "fn g(ctx: Host) -> Int { return 1; }"}, "b:1:11",
     "record 'Host' is in module 'a'; to name it here, add: use a;"),
    ({"root": "use a;\nuse b;\nfn f() -> Int { return 1; }", "b": "record Host { x: Int }", "a": "fn g(ctx: Host) -> Int { return 1; }"}, "b:1:8", "'Host' is a built-in type"),
    # ---------- while
    ({"root": "fn f(b: Bool) -> Int { while b { } return 1; }"}, "1:24", "there is no 'while'; a loop is: for i in 0..n { ... } (only a function with a Host parameter can use 'while')"),
    ({"root": OPEN + "fn f(b: Bytes) -> Int { while true { } return 1; }"}, "2:25", "only a function with a Host parameter can use 'while'"),
    ({"root": body("while n { }\nreturn 1;")}, "2:7", "'while' condition must be Bool but is Int"),
    ({"root": body("while ctx { }\nreturn 1;")}, "2:7", "'ctx' is a Host; it can only be passed to a function"),
    ({"root": body("while { }\nreturn 1;")}, "2:7", "expected an expression but found '{'"),
    ({"root": body("while b return 1;")}, "2:9", "expected '{' but found 'return'"),
    ({"root": body("while b { };\nreturn 1;")}, "2:12", "unexpected ';'"),
    ({"root": body("while true { return 1; }")}, "3:1", "function 'f' can reach its end without a 'return'"),
    ({"root": body("while b { return 1; let x = 1; }\nreturn 1;")}, "2:21", "unreachable statement"),
    ({"root": body("while b { let x = 1; }\nreturn x;")}, "3:8", "unknown name 'x'"),
    ({"root": body("while x == 0 { var x = 1; }\nreturn 1;")}, "2:7", "unknown name 'x'"),
    ({"root": body("while b { let n = 1; }\nreturn 1;")}, "2:15", "'n' is already defined at line 1"),
    ({"root": body("while b { n = 1; }\nreturn 1;")}, "2:11", "'n' is a parameter and cannot be assigned"),
    ({"root": body("while b { break; }\nreturn 1;")}, "2:11", "expected 'let', 'var', 'if', 'for', 'return' or an assignment"),
    ({"root": body("while b { continue; }\nreturn 1;")}, "2:11", "expected 'let', 'var', 'if', 'for', 'return' or an assignment"),
    ({"root": body("while b { " * 101 + "}" * 101 + "\nreturn 1;")}, "2:1001", "nesting is deeper than 100 levels"),
]

# v0.6 programs that use the new words as names. Same C as with v0.6.
LEGACY = [
    "fn use(use: Int) -> Int { return use + 1; }\nfn host(host: Int, Host: Int) -> Int { return use(host) + Host; }",
    "fn while(while: Int) -> Int { return while; }\nfn f(n: Int) -> Int { return while(n); }",
    "fn f(n: Int) -> Int { var while = n; while = while + 1; var use = 1; use = 2; var host = 3; host = use; return while * use * host; }",
    "fn f(while: Bytes, use: Bytes, host: Bytes) -> Int { while[0] = 1; use[1] = 2; host[2] = 3; return while[0]; }",
    "fn f(n: Int) -> Int { for while in 0..n { for use in 0..while { let host = use; } } return n; }",
    "record Host { use: Int, host: Bool, while: Int, Host: Int }\n"
    "fn f(h: Host, b: Bool) -> Host { let c = if b then h else Host { use: 1, host: b, while: h.while, Host: 2 }; return c; }",
    "record use { x: Int }\nrecord host { x: Int }\nrecord while { x: Int }\n"
    "fn f(a: use, b: host) -> while { let c = use { x: b.x }; let d = host { x: c.x }; return while { x: d.x + a.x }; }",
    "fn use() -> Int { return 1; }", "fn host() -> Bool { return true; }", "fn Host(Host: Text) -> Text { return Host; }",
    "record R { x: Int }\nfn host(r: R) -> Int { return r.x; }\nrecord Host { x: Int }\nfn use(h: Host) -> R { return R { x: h.x }; }",
    "fn min(while: Int) -> Int { return min(while, 3); }",
]


class Tests(base.Tests):
    def program(self, files, folder="files"):
        """Writes the files; returns the path of root.ok, or of the first one."""
        directory = self.tmp / folder
        shutil.rmtree(directory, ignore_errors=True)
        for name, text in files.items():
            path = directory / f"{name}.ok"
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text)
        return directory / f"{next(iter(files))}.ok"

    def refused(self, path, at, message, about, commands=COMMANDS):
        where = at if at.count(":") == 2 or not at else f"{path.stem}:{at}"
        name, _, position = where.partition(":")
        want = f"{path.parent}/{name}.ok:{position}: error: "
        for command in commands:
            r = self.compiler(command, path)
            check(r.returncode == 1 and r.stdout == "" and r.stderr.startswith(want) and r.stderr.count("\n") == 1
                  and message.replace("DIR", str(path.parent)) in r.stderr,
                  f"{command}: {about}\n  want: {where}: {message}\n  got:  {r.returncode} {r.stdout[:80]}{r.stderr}")

    def errors(self):
        for files, at, message in ERRORS:
            self.refused(self.program(files), at, message, files)
        path = self.program({"root": "use a;\nfn f() -> Int { return 1; }", "a": "record R { x: Int }"})
        for command in "check-v1", "emit-v1":
            r = self.compiler(command, path)
            check(r.returncode == 1 and "root.ok:1:1: error: expected 'fn' but found 'use'" in r.stderr, f"{command} with 'use': {r.stderr}")
        for source, want in ("host fn f(c: Host) -> Int;", "1:1: error: expected 'fn' but found 'host'"), \
                            ("fn f(c: Host) -> Int { return 1; }", "1:9: error: expected a type (Int, Text or Bool) but found 'Host'\n"), \
                            ("fn f(b: Bool) -> Int { while b { } return 1; }", "1:24: error: expected 'let', 'if' or 'return'"):
            r = self.compiler("emit-v1", self.program({"root": source}))
            check(r.returncode == 1 and want in r.stderr, f"emit-v1: {source}\n{r.stderr}")

    def files(self):
        """Which files can be a module."""
        root = "use a;\nfn f() -> Int { return 1; }"
        path = self.program({"root": root, "sub/a": "record R { x: Int }"})
        module = path.parent / "a.ok"
        module.symlink_to("sub/a.ok")
        self.refused(path, "1:5", "cannot open module 'a' (DIR/a.ok): a module cannot be a symbolic link", "a link")
        module.unlink()
        module.symlink_to("nowhere")
        self.refused(path, "1:5", "a module cannot be a symbolic link", "a broken link")
        module.unlink()
        module.mkdir()
        self.refused(path, "1:5", "cannot open module 'a' (DIR/a.ok): not a regular file", "a directory")
        module.rmdir()
        os.mkfifo(module)
        self.refused(path, "1:5", "cannot open module 'a' (DIR/a.ok): not a regular file", "a FIFO")
        module.unlink()
        module.write_text("//" + " " * 2**20)
        r = self.compiler("check", path)
        check(r.returncode == 1 and r.stderr == f"{module}: error: source is larger than 1 MiB\n", f"a large module: {r.stderr}")
        module.write_text("record R { x: Int }\0")
        self.refused(path, "a:1:20", "invalid control character (byte 0x00)", "a NUL in a module")

        # The directory is that of the given file, also through a link, and not the current one.
        module.write_text("﻿record R { x: Int }\r\n")
        path.write_text("﻿" + root)
        link = self.tmp / "link"
        link.unlink(missing_ok=True)
        link.symlink_to(path.parent)
        for directory, given in (self.tmp, path), (self.tmp, link / "root.ok"), (path.parent, "root.ok"), (path.parent, "./root.ok"), \
                                (path.parent / "sub", "../root.ok"):
            r = subprocess.run([self.ok, "check", given], cwd=directory, capture_output=True, text=True, env={"ASAN_OPTIONS": "detect_leaks=0"})
            check((r.returncode, r.stdout, r.stderr) == (0, "fn f() -> Int\n", ""), f"check {given} in {directory}: {r.stderr}")
        # A file with another suffix is not the module of that name.
        other = path.with_name("a")
        other.write_text(root)
        check(self.compiler("check", other).returncode == 0, "a file 'a' that uses a.ok")
        other.write_text("use c;\nfn f() -> Int { return 1; }")
        path.with_name("c.ok").write_text("record R { x: Int }")
        check(self.compiler("check", other).returncode == 0, "a file without .ok")

    def graphs(self):
        """What is loaded, in which order, and what the limits are."""
        def fn(name, *calls):
            return f"fn {name}() -> Int {{ return {' + '.join(['1', *(c + '()' for c in calls)])}; }}\n"

        def same(files, order, signature, about):
            """The program gives the C and the header of one file with the definitions in that order."""
            path = self.program(files)
            one = self.program({"one": "".join(re.sub(r"^use \w+;\n", "", files[name], flags=re.M) for name in order)}, "one")
            check(self.compiler("check", path).stdout == signature + "\n", f"signature: {about}")
            for command in "emit", "header":
                a, b = self.compiler(command, path), self.compiler(command, one)
                check(a.returncode == 0 and a.stdout and (a.stdout, a.stderr) == (b.stdout, b.stderr), f"{command}: {about}\n{a.stderr}{b.stderr}")
            return path

        path = same({"root": "use b;\nuse c;\nuse a;\n" + fn("top", "fb", "fc", "fa"), "b": "use a;\n" + fn("fb", "fa"), "c": "use a;\nuse b;\n" + fn("fc", "fa", "fb"),
                     "a": fn("fa")}, "a b c root".split(), "fn top() -> Int", "each module once, before those that use it")
        self.compiled(path)
        r = run(self.tmp / "out")
        check(r.returncode == 0 and r.stdout == "8\n", f"the command-line program of several modules: {r.stdout}{r.stderr}")
        same({"root": "use b;\nuse a;\n" + fn("top"), "b": fn("fb"), "a": fn("fa")}, "b a root".split(), "fn top() -> Int", "the order of 'use'")
        # A value can have a type that cannot be named.
        path = self.program({"root": "use a;\nfn f() -> Int { let r = make(); return take(r) + r.x; }", "a": "use b;\nfn make() -> R { return R { x: 20 }; }\nfn take(r: R) -> Int { return r.x + 2; }",
                             "b": "record R { x: Int }"})
        self.compiled(path)
        check(run(self.tmp / "out").stdout == "42\n", "a value of a type from a module that is not named")
        # Names of parameters and variables are free of what is not visible.
        same({"root": "use a;\nfn f(R: Int) -> Int { return R + g(R); }\n", "a": "use b;\nfn g(b: Int) -> Int { return b; }\n", "b": "record Q { x: Int }\n"}, "b a root".split(),
             "fn f(R: Int) -> Int", "names")
        self.compiled(self.program({"root": "use a;\nfn f(R: Int) -> Int { return R + g(R); }\n", "a": "use b;\nfn g(b: Int) -> Int { return b; }\n", "b": "record R { x: Int }\n"}))
        # Host functions alone are a program, and a module.
        only = "host fn a(ctx: Host) -> Int;\nhost fn b(ctx: Host, n: Int) -> Bool;\n"
        self.compiled(same({"root": only}, ["root"], "host fn b(ctx: Host, n: Int) -> Bool", "only host functions"), "-c")
        self.compiled(same({"root": "use a;\nhost fn c(ctx: Host) -> Int;\n", "a": only}, ["a", "root"], "host fn c(ctx: Host) -> Int", "only host functions, in two files"), "-c")
        self.compiled(same({"root": "fn f(n: Int) -> Int { return n; }\n" + only}, ["root"], "fn f(n: Int) -> Int", "host functions after the last function"), "-c")
        self.compiled(same({"root": "use a;\nfn f(n: Int) -> Int { return n; }\n", "a": only}, ["a", "root"], "fn f(n: Int) -> Int", "a function without a Host"), "-c")
        self.compiled(same({"root": "fn f(ctx: Host, n: Int) -> Int { while n > 0 { return 1; } return 0; }\n"}, ["root"], "fn f(ctx: Host, n: Int) -> Int", "a Host, but no host function"), "-c")
        # 64 files, in one chain, and all used by one.
        def chain(n):
            return {"root": f"use c{n - 2};\n" + fn("top", f"f{n - 2}"), "c0": fn("f0"), **{f"c{i}": f"use c{i - 1};\n" + fn(f"f{i}", f"f{i - 1}") for i in range(1, n - 1)}}
        self.compiled(same(chain(64), [f"c{i}" for i in range(63)] + ["root"], "fn top() -> Int", "a chain of 64 files"))
        check(run(self.tmp / "out").stdout == "64\n", "a chain of 64 files")
        self.refused(self.program(chain(65)), "c1:1:5", "more than 64 files in the program", "a chain of 65 files")
        def star(n):
            return {"root": "".join(f"use c{i};\n" for i in range(n - 1)) + fn("top", "f0", f"f{n - 2}"), **{f"c{i}": fn(f"f{i}") for i in range(n - 1)}}
        same(star(64), [f"c{i}" for i in range(63)] + ["root"], "fn top() -> Int", "63 modules in one file")
        self.refused(self.program(star(65)), "64:5", "more than 64 files in the program", "64 modules in one file")
        # Every path through these 60 modules would be 2^30 of them.
        ladder = {"root": "use a29;\nuse b29;\n" + fn("top", "fa29", "fb29"), "a0": fn("fa0"), "b0": fn("fb0")}
        for i in range(1, 30):
            for side in "ab":
                ladder[f"{side}{i}"] = f"use a{i - 1};\nuse b{i - 1};\n" + fn(f"f{side}{i}", f"fa{i - 1}", f"fb{i - 1}")
        check(self.compiler("check", self.program(ladder)).returncode == 0, "a ladder of modules")
        # The limits of a file hold for each module, and there are others for the program.
        many = {f"m{m}": "".join(fn(f"f{m}_{i}") for i in range(256)) for m in range(4)}
        root = "".join(f"use m{m};\n" for m in range(4))
        self.refused(self.program({"root": root + fn("top"), **many}), "5:1", "more than 1024 functions in the program", "1025 functions")
        many["m3"] = "".join(fn(f"f3_{i}") for i in range(255))
        check(self.compiler("emit", self.program({"root": root + fn("top"), **many})).returncode == 0, "1024 functions")
        many["m3"] += fn("f3_255") + fn("f3_256")
        self.refused(self.program({"root": root + fn("top"), **many}), "m3:257:1", "more than 256 functions", "257 functions in a module")
        many = {f"m{m}": "".join(f"record R{m}_{i} {{ x: Int }}\n" for i in range(256)) for m in range(4)}
        check(self.compiler("header", self.program({"root": root + fn("top"), **many})).returncode == 0, "1024 records")
        self.refused(self.program({"root": root + "record R { x: Int }\n" + fn("top"), **many}), "5:1", "more than 1024 records in the program", "1025 records")

    def compiled(self, path, *flags):
        """Compiles the C of a program with its header to 'out'."""
        self.generate(path)
        name = self.tmp / path.stem
        build(*C_FLAGS, "-O1", *flags, "-include", f"{name}.h", "-o", self.tmp / "out", f"{name}.gen.c")

    def host_errors(self):
        """What the C compiler finds with the generated header."""
        path = self.program({"root": "record Pair { x: Int, y: Bool }\nhost fn get(ctx: Host, b: Bytes, p: Pair) -> Pair;\nfn f(ctx: Host, p: Pair) -> Int { return p.x; }"})
        self.generate(path)
        start = '#include "root.h"\nint ok_host_get(ok_host *ctx, uint8_t *b, int64_t n, const ok_rec_Pair *p, '
        end = "ok_rec_Pair *out) { (void)ctx; (void)b; (void)n; *out = *p; return 0; }\n"
        for text, message in (start + end, None), (start.replace("int64_t n", "int n") + end, "conflicting types"), (start + end.replace("ok_rec_Pair", "int64_t"), "conflicting types"), \
                             (start + end + "int64_t size(ok_host *ctx);\nint64_t size(ok_host *ctx) { return (int64_t)sizeof *ctx; }\n", "incomplete type"):
            (self.tmp / "host.c").write_text(text)
            r = run(*CC, *C_FLAGS, "-c", "-o", self.tmp / "host.o", self.tmp / "host.c")
            check(r.returncode == 0 if message is None else r.returncode != 0 and message in r.stderr, f"{message}: {text}\n{r.stderr}")
        header = (self.tmp / "root.h").read_text()
        check(all(re.match(r"OK_(H|REC)_", m) for m in re.findall(r"#define (\w+)", header)), "macros in the header")
        check("ok_host" not in run(self.ok, "header", HERE.parent / "records" / "records.ok", leaks=False).stdout, "ok_host in a program without a Host")
        if shutil.which("c++"):
            (self.tmp / "host.cc").write_text('#include "root.h"\n#include "root.h"\nextern "C" ' + (start + end).split("\n", 1)[1])
            r = run("c++", "-std=c++11", "-Wall", "-Wextra", "-Wpedantic", "-Werror", "-c", "-o", self.tmp / "host.o", self.tmp / "host.cc")
            check(r.returncode == 0, f"the header in C++\n{r.stderr}")

    def interface(self):
        """host.c with two roots that share a module."""
        for name in "v7app", "v7other":
            self.generate(HERE / f"{name}.ok")
        text = (self.tmp / "v7app.gen.c").read_text()
        def function(name):
            return re.search(rf"^int ok_fn_{name}\(.*?^}}$", text, re.M | re.S)[0].split(";\n\n", 1)[-1]
        # The loops that these tests are about do have a copy without index checks, and one with a host call has not.
        for name, twice in ("v7_runs", True), ("v7_windows", True), ("v7_fill", True), ("v7_moving", False), ("v7_reread", False):
            check(("whether no index" in function(name)) == twice, f"{name}: written {'once' if twice else 'twice'}")
        check(text.count("ok_host_v7_log(ok_v_ctx, INT64_C(1), ") >= 4, "a call with an unused result")
        for mode in self.modes:
            objects = [self.compile_module(name, mode) for name in ("v7app", "v7other")]
            build(*C_FLAGS, "-D_GNU_SOURCE", *mode, "-I", self.tmp, "-o", self.tmp / "host", HERE / "host.c", *objects)
            r = run(self.tmp / "host")
            check(r.returncode == 0 and not r.stdout and not r.stderr, f"host.c {mode}: {r.returncode}\n{r.stdout[:3000]}{r.stderr[:3000]}")
            check(run(self.tmp / "host", "spin").returncode == 7, f"a loop without an end ended {mode}")

    def guide(self):
        """The programs of several files in the guide: `NAME.ok`, a colon and the text of the file."""
        guide = (ROOT / "GUIDE.md").read_text()
        files = dict(re.findall(r"`(\w+)\.ok`[^\n`]*:\n\n```\n(.*?)^```$", guide, re.M | re.S))
        check(len(files) >= 2, f"files in GUIDE.md: {list(files)}")
        # The example of 'use', with the module from the section on records.
        user, module = (re.search(rf"^```\n({start}.*?)^```$", guide, re.M | re.S) for start in ("use edit;", "// edit.ok: "))
        self.compiled(self.program({"star": user[1], "edit": module[1]}), "-c")
        for name in files:
            path = self.program({name: files[name], **files})
            self.generate(path)
            self.compile_module(name, ["-O2"], "-D_GNU_SOURCE")
        # The C for them: the declaration is what the header has, and the host function compiles.
        declared = re.search(r"^```c\n(/\* host fn .*?)^```$", guide, re.M | re.S)[1]
        check(declared in (self.tmp / "op_sync.h").read_text(), "a host function in GUIDE.md and in the header")
        code = re.search(r'^```c\n#include "op_sync.h"\n(.*?)^```$', guide, re.M | re.S)[1]
        start = "struct queue;\nstruct link;\nint queue_next(struct queue *queue, int64_t after, ok_rec_Job *job);\nint sync_start(struct queue *queue, struct link *link, int64_t *sent);\n"
        (self.tmp / "sync.c").write_text('#include "op_sync.h"\n' + start + code)
        build(*C_FLAGS, "-I", self.tmp, "-c", "-o", self.tmp / "sync.o", self.tmp / "sync.c")

    def legacy(self):
        """Programs of v0.6 keep their meaning; with patch(1), also every byte of the output."""
        sources = [self.program({f"legacy{i}": text}, f"legacy{i}") for i, text in enumerate(LEGACY)]
        for path in sources:
            self.compiled(path, "-c")
        if not shutil.which("patch"):
            print("note: no patch(1); skipping the comparison with v0.6")
            return
        old = self.tmp / "ok-v6.c"
        r = run("patch", "-s", "-o", old, ROOT / "src" / "ok.c", HERE / "ok-v7-to-v6.patch")
        check(r.returncode == 0 and hashlib.sha256(old.read_bytes()).hexdigest() == V6_SHA256, f"patch: not the v0.6 source\n{r.stdout}{r.stderr}")
        name = next(n for n in BUILDS if self.ok == self.tmp / n)
        build("-std=c11", "-O1", *BUILDS[name][0], "-o", self.tmp / "v6", old)
        sources += base.sources(True, ("examples", "demo", "bench", "systems"))
        for i in range(self.options.rounds * 2):
            sources.append(self.program({f"old{i}": fuzz.Program(self.options.seed + i, records=i % 3 > 0).source}, f"old{i}"))
        for path in sources:
            for command in COMMANDS + ("check-v1", "emit-v1"):
                a, b = run(self.tmp / "v6", command, path), self.compiler(command, path)
                check((a.returncode, a.stdout, a.stderr) == (b.returncode, b.stdout, b.stderr), f"{name}: {command} differs from v0.6: {path}")
        print(f"{name}: same output as v0.6 for {len(sources)} programs")

    def random(self):
        """Random programs do what programs.py says, as one file and as modules."""
        with concurrent.futures.ThreadPoolExecutor(min(4, os.cpu_count() or 1)) as pool:
            counts = list(pool.map(self.random_program, range(self.options.rounds)))
        calls, traps, hosts, broken = (sum(column) for column in zip(*counts))
        print(f"ran {self.options.rounds} random programs as modules: {calls} calls, {traps} with a runtime error, {hosts} of them from the host; "
              f"{broken} with a missing 'use'")
        check(self.options.rounds < 20 or (hosts > 0 and broken > 0), "random programs without errors")

    def random_program(self, i):
        seed = self.options.seed + i
        program = programs.HostProgram(seed)
        files, single, missing = programs.split(program.source, seed)
        one = copy.copy(self)  # with a directory of its own
        one.tmp = self.tmp / f"random{i}"
        one.tmp.mkdir()
        path = one.program({"random": files.pop("random"), **files}, "modules")
        alone = one.program({"random": single}, "one")
        (one.tmp / "random.c").write_text(program.host())
        for name, (_, modes) in BUILDS.items():
            one.ok = self.tmp / name
            for command in COMMANDS:
                a, b = one.compiler(command, path), one.compiler(command, alone)
                check(a.returncode == 0 and (a.stdout, a.stderr) == (b.stdout, b.stderr), f"{command}: modules, seed {seed}\n{a.stderr}{b.stderr}")
            one.generate(path)
            for mode in modes if i % 4 == 0 else [m for m in modes if "-O3" not in m]:
                build(*C_FLAGS, *mode, "-I", one.tmp, "-o", one.tmp / "random", one.tmp / "random.c",
                      one.compile_module("random", mode, "-Wno-tautological-compare", "-Wno-self-assign"))
                r = run(one.tmp / "random")
                check(r.returncode == 0 and r.stdout == "" and r.stderr == "",
                      f"random program, seed {seed}, {name} {mode}: {r.returncode}\n{r.stdout[:2000]}{r.stderr[:2000]}")
        if missing:
            name, text, module = missing
            (path.parent / f"{name}.ok").write_text(text)
            r = one.compiler("check", path)
            check(r.returncode == 1 and r.stderr.startswith(f"{path.parent}/{name}.ok:"), f"'use {module};' is missing, seed {seed}: {r.stderr}")
        shutil.rmtree(one.tmp)
        statuses = [call.status for call in program.calls]
        return len(statuses), sum(s != 0 for s in statuses), statuses.count(programs.HOST), bool(missing)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--rounds", type=int, default=60)
    parser.add_argument("--seed", type=int, default=1)
    options = parser.parse_args()
    options.old = None
    with tempfile.TemporaryDirectory(prefix="ok-test-") as tmp:
        tests = Tests(pathlib.Path(tmp), options)
        for name in BUILDS:
            tests.use(name)
            for step in tests.errors, tests.files, tests.graphs, tests.host_errors, tests.interface, tests.guide, tests.legacy:
                step()
        tests.random()
    print(f"{base.failures} failed" if base.failures else "ok")
    return base.failures != 0


if __name__ == "__main__":
    sys.exit(main())
