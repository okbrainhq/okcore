"""A C program that calls every function of an OkLang file in two builds, a_NAME and b_NAME, with the
same random arguments, and stops at the first difference: status, result, elements or file data.

host(source, header, seed) returns its text; header is the output of 'ok header'. It prints
how many calls gave each status, and how many were given up: some random loops are too long."""
import re

# Statements that turn the random arguments of a function into ones that get further than its tests of
# them, for most of the calls. r(n) is a random number from 0 to n - 1; p0, p1, ... are the arguments
# and n0, n1, ... the lengths of buffers.
IMAGE = "p2 = 1 + r(9); p3 = 1 + r(9); n0 = n1 = p2 * p3 * 3 - (r(16) == 0);"
SHAPES = {
    "develop": IMAGE + " p4 = r(203) - 101; p5 = r(203) - 101; p6 = r(203) - 101; p7 = r(4);",
    "resize": IMAGE + " p4 = 1 + r((uint32_t)p2 + (r(16) == 0)); p5 = 1 + r((uint32_t)p3); n1 = p4 * p5 * 3;",
    "raw_unpack": "p1 = r(20); p3 = 1 + r(15); n2 = r(60); n0 = ((p1 + n2) * p3 + 7) / 8 + r(3); n0 -= n0 > 0 && r(16) == 0; n4 = r(3) ? 0 : 256;",
    "backup_retain": "n1 = r(40); n0 = 8 * n1; p2 = r(9); p3 = r(6); p4 = r(14);",
}

START = r"""#include <inttypes.h>
#include <setjmp.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

static uint64_t state = UINT64_C(%d);
static uint64_t rnd(void) { state ^= state << 13; state ^= state >> 7; state ^= state << 17; return state * UINT64_C(0x2545f4914f6cdd1d); }
static int64_t r(uint32_t n) { return (int64_t)(rnd() >> 33) %% (int64_t)n; }

static const int64_t numbers[] = { INT64_MIN, INT64_MIN + 1, INT64_MIN + 2, INT64_MIN / 2, INT64_MIN / 3, -INT64_C(3037000500), -INT64_C(4294967296),
    INT32_MIN - INT64_C(1), INT32_MIN, INT32_MIN + 1, -65536, -32769, -32768, -257, -256, -255, -7, -3, -2, -1, 0, 1, 2, 3, 7, 127, 128, 255,
    256, 257, 32767, 32768, 65535, INT32_MAX - 1, INT32_MAX, INT32_MAX + INT64_C(1), INT64_C(4294967296), INT64_C(3037000499),
    INT64_C(3037000500), INT64_MAX / 256, INT64_MAX / 256 + 1, INT64_MAX / 3, INT64_MAX / 2, INT64_MAX / 2 + 1, INT64_MAX - 1, INT64_MAX,
    %s };
enum { NN = sizeof numbers / sizeof *numbers };
static const char *const texts[] = { "", "x", %s };
enum { NT = sizeof texts / sizeof *texts };

/* call counts the calls of one function: the first NN * NN of them give two Ints all pairs of numbers. */
static int64_t integer(int64_t call, int which, int64_t some_length) {
    if (call < (int64_t)NN * NN) return numbers[which %% 2 ? call %% NN : call / NN];
    const int64_t any = (int64_t)rnd();
    switch (r(8)) {
    case 0: return numbers[(uint64_t)any %% NN];
    case 1: return numbers[(uint64_t)any %% NN] / (1 + r(4));
    case 2: return some_length + r(3) - 1;
    case 3: return any >> r(64);
    default: return r(14) - 2;
    }
}

/* The elements for both builds. Half of the time, each buffer is a block of its own, for the address
 * sanitizer. Otherwise they are parts of one, which can overlap or be the same. */
enum { ARENA = 4096 };
static uint8_t *arena[2];
static void *own[2][32];
static size_t own_size[32];
static bool shared;
static int64_t length(void) { return r(4) ? r(24) : r(300); }
static void *elements(int build, int i, int64_t count, size_t size, uint32_t place) {
    const size_t n = (size_t)count * size;
    if (shared) return arena[build] + (r(2) ? place %% 8 : place %% (ARENA - 700)) / size * size;
    own_size[i] = n;
    return own[build][i] = n ? malloc(n) : NULL;
}
static void release(void) {
    for (int b = 0; b < 2; b++)
        for (int i = 0; i < 32; i++) {
            free(own[b][i]);
            own[b][i] = NULL;
        }
}
static int files[2];

/* Random bytes, some of them only 0 and 1; the same ones for both builds. */
static void fill(void) {
    for (int k = 0; k < ARENA; k += 8) {
        const uint64_t bytes = rnd() & (k / 64 %% 3 ? UINT64_MAX : UINT64_C(0x0101010101010101));
        memcpy(arena[0] + k, &bytes, 8);
    }
    memcpy(arena[1], arena[0], ARENA);
}

/* A call that needs too much time is given up. */
static sigjmp_buf give_up;
static void on_timer(int number) { (void)number; siglongjmp(give_up, 1); }
static void timer(int microseconds) {
    const struct itimerval t = { { 0, 0 }, { 0, microseconds } };
    setitimer(ITIMER_VIRTUAL, &t, NULL);
}

static const char *function;
static long long calls, statuses[8], given_up;
static void same(bool ok, const char *what) {
    if (ok) return;
    printf("%%s, call %%lld: %%s differs\n", function, calls, what);
    exit(1);
}
"""


def c_string(s):
    return '"' + "".join(c if c.isalnum() or c in " _-.:" else f"\\{ord(c):03o}" for c in s) + '"'


def host(source, header, seed):
    code = re.sub(r"//.*", "", source)
    found = sorted({int(n) for n in re.findall(r"(?<!\w)\d+(?!\w)", code) if 3 < int(n) < 2**63 - 1})
    numbers = [str(v) for n in found[:30] for v in (n, n + 1)] or ["0"]
    texts = sorted(set(re.findall(r'"([^"\\\n]*)"', code)))[:200] or ["y"]
    records = {name: [f.split(": ") for f in fields.split(", ")]
               for name, fields in re.findall(r"^/\* record (\w+) \{ (.*) \} \*/$", header, re.M)}
    out = [START % (seed, ", ".join(f"INT64_C({n})" for n in numbers), ", ".join(map(c_string, texts)))]
    for name in records:
        guard = re.search(rf"^#ifndef OK_REC_{name}\n.*?^#endif\n", header, re.M | re.S)
        out.append(guard[0])
    names = []
    for name, params, ret in re.findall(r"^/\* fn (\w+)\((.*)\) -> (\w+) \*/$", header, re.M):
        types = [p.split(": ")[1] for p in params.split(", ")] if params else []
        names.append((name, 20000 if set(types) <= {"Int"} and len(types) < 4 else 1000 if "File" in types else 5000))
        prototype = re.search(rf"^int ok_fn_{name}\((.*)\);$", header, re.M)[1]
        out += [f"int {b}_{name}({prototype});" for b in "ab"]
        out.append(function(name, types, ret, records))
    out.append("int main(void) {\n    signal(SIGVTALRM, on_timer);\n    for (int b = 0; b < 2; b++) {\n        FILE *f = tmpfile();\n        if (!f) return 2;\n"
               "        files[b] = fileno(f);\n        arena[b] = malloc(ARENA);\n        if (!arena[b]) return 2;\n    }")
    for name, count in names:
        out.append(f'    function = "{name}";\n    for (calls = 0; calls < {count}; calls++) try_{name}(calls);')
    out.append("    for (int i = 0; i < 8; i++) printf(\"%lld \", statuses[i]);\n    printf(\"%lld\\n\", given_up);\n    return 0;\n}")
    return "\n".join(out) + "\n"


def function(name, types, ret, records):
    c = {"Int": "int64_t", "Bool": "bool", "Text": "const char *"}
    size = {"Bytes": ("uint8_t", 1), "Samples": ("int16_t", 2)}
    out = [f"static void try_{name}(int64_t call) {{", "    (void)call;", "    shared = r(2);"]
    lengths = [f"n{i}" for i, t in enumerate(types) if t in size]
    out += [f"    int64_t {n} = length();" for n in lengths]
    some = lengths[0] if lengths else "0"
    ints = 0
    for i, t in enumerate(types):
        if t == "Int":
            out.append(f"    int64_t p{i} = integer(call, {ints}, {some});")
            ints += 1
        elif t == "Bool":
            out.append(f"    bool p{i} = r(2);")
        elif t == "Text":
            out.append(f"    const char *p{i} = texts[r(NT)];")
        elif t in records:
            values = (f"integer(NN * NN, 0, {some})" if ft == "Int" else "r(2)" for _, ft in records[t])
            out.append(f"    ok_rec_{t} p{i};\n    memset(&p{i}, 0, sizeof p{i});\n    "
                       + " ".join(f"p{i}.f_{f} = {v};" for (f, _), v in zip(records[t], values)))
    if name in SHAPES:
        out.append(f"    if (r(8)) {{ {SHAPES[name]} }}")
    file = "File" in types
    if lengths or file:
        out.append("    fill();")
    for i, t in enumerate(types):
        if t in size:
            ct, n = size[t]
            out.append(f"    const uint32_t at{i} = (uint32_t)r(ARENA);\n    const uint64_t save{i} = state;\n    {ct} *a{i} = elements(0, {i}, n{i}, {n}, at{i});\n"
                       f"    state = save{i};\n    {ct} *b{i} = elements(1, {i}, n{i}, {n}, at{i});\n"
                       f"    if (!shared && n{i}) {{ memcpy(a{i}, arena[0] + at{i} % 64, (size_t)n{i} * {n}); memcpy(b{i}, a{i}, (size_t)n{i} * {n}); }}")
    if file:
        out.append("    for (int b = 0; b < 2; b++) if (ftruncate(files[b], 0) != 0 || pwrite(files[b], arena[0], 512, 0) != 512) exit(2);")
    result = f"ok_rec_{ret}" if ret in records else c[ret]
    out.append("    if (sigsetjmp(give_up, 1)) {\n        given_up++;\n        release();\n        return;\n    }")
    out.append(f"    union {{ {result} v; unsigned char raw[sizeof({result})]; }} ra, rb, untouched;\n"
               "    memset(&ra, 0x5a, sizeof ra); rb = ra; untouched = ra;")
    for b, build in enumerate("ab"):
        args = []
        for i, t in enumerate(types):
            args += [f"{build}{i}", f"n{i}"] if t in size else [f"files[{b}]"] if t == "File" else [f"{'&' if t in records else ''}p{i}"]
        out.append(f"    timer({(5000, 100000)[b]});\n    const int s{build} = {build}_{name}({', '.join(args + [f'&r{build}.v'])});\n    timer(0);")
    out.append("    same(sa == sb, \"status\");\n    statuses[sa & 7]++;")
    if ret in records:
        equal = " && ".join(f"ra.v.f_{f} == rb.v.f_{f}" for f, _ in records[ret])
    elif ret == "Text":
        equal = "strcmp(ra.v, rb.v) == 0"
    else:
        equal = "ra.v == rb.v"
    out.append(f"    if (sa == 0) same({equal}, \"result\");\n"
               "    else same(memcmp(&ra, &untouched, sizeof ra) == 0 && memcmp(&rb, &untouched, sizeof rb) == 0, \"result after an error\");")
    out.append("    if (shared) same(memcmp(arena[0], arena[1], ARENA) == 0, \"arena\");")
    for i, t in enumerate(types):
        if t in size:
            out.append(f"    if (!shared) same(!n{i} || memcmp(a{i}, b{i}, own_size[{i}]) == 0, \"buffer {i}\");")
    if file:
        out.append("    static uint8_t data[2][8192];\n    struct stat st[2];\n    ssize_t got[2];\n    for (int b = 0; b < 2; b++) {\n"
                   "        got[b] = pread(files[b], data[b], sizeof data[b], 0);\n        if (got[b] < 0 || fstat(files[b], &st[b]) != 0) exit(2);\n    }\n"
                   "    same(st[0].st_size == st[1].st_size && got[0] == got[1] && memcmp(data[0], data[1], (size_t)got[0]) == 0, \"file\");")
    out.append("    release();\n}")
    return "\n".join(out)
