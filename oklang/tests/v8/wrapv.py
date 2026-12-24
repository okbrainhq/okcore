"""The block against GCC PR 126313 in the C of ok (print_gcc_wrapv in ok.c), for the tests that need it: its text, taking it out
of the C before a comparison with a compiler that did not write it, the C headers that stand between its two copies, the options that do the same, and the plain C that shows the error."""
import re
import shlex
import subprocess
import tempfile

BLOCK = """#if defined(__GNUC__) && !defined(__clang__) && !defined(__INTEL_COMPILER) && __GNUC__ >= 14 && __GNUC__ <= 16 && !defined(OK_NO_GCC_WRAPV)
#pragma GCC optimize ("wrapv", "wrapv-pointer") /* GCC PR 126313: these versions can drop a bounds test otherwise */
#endif

"""
FLAGS = ["-fwrapv", "-fwrapv-pointer"]  # what the block does, for all C of a build
OFF = "-DOK_NO_GCC_WRAPV"
MARKS = "OK_NO_GCC_WRAPV", "#pragma GCC", "wrapv"  # none of them is in the C without the block, but in the path of a C header
# A line in front of the first block: a comment, a directive, or an #include of ok's own.
HEAD = re.compile(r"/\*.*\*/|#(?! *include).*|#include <(?:errno|float|inttypes|math|stdbool|stddef|stdint|stdio|string|sys/types|unistd)\.h>")
PROGRAM = re.compile(r'(?:#include "[A-Za-z0-9_-][A-Za-z0-9_.-]*(?:/[A-Za-z0-9_-][A-Za-z0-9_.-]*)*"\n)+\n')  # as in parse_include
INCLUDE = re.compile(r"^[ \t]*#[ \t]*include", re.M)

# f(0) is 3: the first test is there for that. GCC 14 to 16 drop it with -O2, -O3 and -Os. No OkLang.
PLAIN = """#include <stdint.h>
int plain(int64_t n);
int plain(int64_t n) {
    if (1 > n) return 3;
    int64_t hi = n - 1;
    int64_t i = 1 > hi ? hi : 1;
    if (i < 0 || i >= n) return 3;
    return 0;
}
"""


def without_block(text):
    """The C, as str or bytes, without the block, and what is wrong with the block, or None. It must be there once, right behind the includes of ok;
    if the program has C headers ('include'), these come next, then an empty line and the block once more. Before the first one are only comments
    and directives, and between the two only the #include lines; behind the last one is no #include. The copies are taken out and nothing else."""
    raw = isinstance(text, bytes)
    c = text.decode("latin-1") if raw else text
    before, *rest = c.split(BLOCK)
    if len(rest) not in (1, 2):
        return text, f"the block of GCC PR 126313 is there {len(rest)} times"
    if not before.endswith("\n#include <string.h>\n\n") or any(not HEAD.fullmatch(line) for line in before[:-2].split("\n")):
        return text, "the block of GCC PR 126313 is not right behind the includes of ok"
    if len(rest) == 2 and not PROGRAM.fullmatch(rest[0]):
        return text, "between the two blocks of GCC PR 126313 are not just the C headers of the program"
    if INCLUDE.search(rest[-1]):
        return text, "there is an #include behind the last block of GCC PR 126313"
    if any(mark in before + rest[-1] for mark in MARKS):  # not between the two: a header can have the name wrapv.h
        return text, "there is more of the block of GCC PR 126313 than the block"
    c = before + "".join(rest)
    return c.encode("latin-1") if raw else c, None


def program_headers(text):
    """The paths of the C headers of the program, in their order, in C that without_block accepts."""
    between = text.split(BLOCK)[1:-1]
    return re.findall(r'"(.*)"', between[0]) if between else []


def bare(cc):
    """A command for the C compiler, a list, without the options that do what the block does."""
    return [a for a in cc if a not in (*FLAGS, "-fno-strict-overflow", OFF)]


def takes_flags(cc):
    """Whether the C compiler knows both options without a word."""
    with tempfile.TemporaryDirectory(prefix="ok-test-") as folder:
        r = subprocess.run([*cc, *FLAGS, "-Werror", "-x", "c", "-c", "-o", f"{folder}/x.o", "-"], input="int x;\n", capture_output=True, text=True)
    return r.returncode == 0 and not r.stderr


def one_line(argv):
    return shlex.join(map(str, argv))
