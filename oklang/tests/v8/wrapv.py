"""The block against GCC PR 126313 in the C of ok (print_gcc_wrapv in ok.c), for the tests that need it: its text, taking it out
of the C before a comparison with a compiler that did not write it, the options that do the same, and the plain C that shows the error."""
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
MARKS = "OK_NO_GCC_WRAPV", "#pragma GCC", "wrapv"  # none of them is in the C without the block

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
    """The C, as str or bytes, without the block, and what is wrong with the block, or None. It must be there exactly once, right behind the
    includes: before it are only comments and directives, and behind it no include. These bytes are taken out and nothing else."""
    raw = isinstance(text, bytes)
    c = text.decode("latin-1") if raw else text
    if c.count(BLOCK) != 1:
        return text, f"the block of GCC PR 126313 is there {c.count(BLOCK)} times"
    before, after = c.split(BLOCK)
    if not before.endswith("\n#include <string.h>\n\n") or re.search(r"^(?!/\*.*\*/$|#).", before, re.M) or re.search(r"^ *# *include", after, re.M):
        return text, "the block of GCC PR 126313 is not right behind the includes"
    if any(mark in before + after for mark in MARKS):
        return text, "there is more of the block of GCC PR 126313 than the block"
    return (before + after).encode("latin-1") if raw else before + after, None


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
