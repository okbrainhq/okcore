"""States as L4 of the v0.8 proposal lays them out: the reference model of random_states.py and states.py, and the C program
that makes their calls. It knows nothing of the compiler.

A type is (NAME, sizes): ("F32", (8, 2)) is F32[8][2], and NAME can be a state. All memory is bytes, also the padding.
A place is a root and its steps, such as (m, "track", 3, "gain"); the root is a Ref (a state) or a Row (several in a row).
Python computes the steps from left to right, and only then does resolve() test the indexes from left to right: that is L22.2.
"""
import struct

import float_model
import fuzz
import random_buffers

View = random_buffers.View
CODES = dict(random_buffers.CODES, Bool="?")
C_TYPES = dict(random_buffers.C_TYPES, Bool="bool")
RANGES = random_buffers.RANGES
PADDING, FLOAT, DOUBLE = 1, 4, 8  # marks of bytes in a mask; a float has its mark at the first one, and 2 at the others


class Memory(bytearray):
    """Bytes, and which of them are padding that a C compiler may have changed, since a state was copied to there."""
    def __init__(self, *args):
        super().__init__(*args)
        self.loose = set()


class States:
    """The states of a program."""
    def __init__(self):
        self.fields = {}  # name -> [(field, type)]

    def size(self, t):
        name, sizes = t
        n = sum(self.span(name)) if name in self.fields else struct.calcsize(CODES[name])
        for size in sizes:
            n *= size
        return n

    def align(self, name):
        return max(self.align(t[0]) for _, t in self.fields[name]) if name in self.fields else struct.calcsize(CODES[name])

    def offsets(self, name):
        at, found = 0, {}
        for field, t in self.fields[name]:
            at += -at % self.align(t[0])
            found[field] = at
            at += self.size(t)
        return found, at

    def span(self, name):
        """The bytes of a state up to the end of its last field, and the padding after that."""
        _, end = self.offsets(name)
        return end, -end % self.align(name)

    def leaves(self, name, at=0):
        """(offset, type) of every number and Bool in a state, or in one number."""
        if name not in self.fields:
            yield at, name
            return
        offsets, _ = self.offsets(name)
        for field, (inner, sizes) in self.fields[name]:
            count, size = 1, self.size((inner, ()))
            for n in sizes:
                count *= n
            for i in range(count):
                yield from self.leaves(inner, at + offsets[field] + i * size)

    def mask(self, name):
        """What each byte is."""
        found = bytearray([PADDING]) * self.size((name, ()))
        for at, t in self.leaves(name):
            size = struct.calcsize(CODES[t])
            found[at:at + size] = bytes([size] + [2] * (size - 1)) if t in ("F32", "F64") else bytes(size)
        return found

    def paths(self, name, steps=()):
        """All (steps, type) in a state, with a size in the place of each index. The state itself is the first."""
        yield steps, (name, ())
        for field, (inner, sizes) in self.fields.get(name, ()):
            for k in range(len(sizes)):
                yield steps + (field,) + sizes[:k], (inner, sizes[k:])
            yield from self.paths(inner, steps + (field,) + sizes)

    def source(self):
        return "".join(f"state {name} {{ {', '.join(f'{f}: {type_text(t)}' for f, t in fields)} }}\n" for name, fields in self.fields.items())


def type_text(t):
    return t[0] + "".join(f"[{n}]" for n in t[1])


def c_field(field, t):
    """The declaration of a field in C, as somebody would write it by hand."""
    return f"{C_TYPES.get(t[0]) or 'struct ' + t[0]} {field}" + "".join(f"[{n}]" for n in t[1]) + ";"


class Ref:
    """Something with one of these types, at a place in some memory."""
    def __init__(self, states, memory, offset, t):
        self.states, self.memory, self.offset, self.t = states, memory, offset, t

    def step(self, s):
        name, sizes = self.t
        if isinstance(s, str):
            return Ref(self.states, self.memory, self.offset + self.states.offsets(name)[0][s], dict(self.states.fields[name])[s])
        if not 0 <= s < sizes[0]:
            raise fuzz.Trap(fuzz.INDEX)
        inner = name, sizes[1:]
        return Ref(self.states, self.memory, self.offset + s * self.states.size(inner), inner)


class Row:
    """A buffer of states."""
    def __init__(self, states, memory, offset, length, name):
        self.states, self.memory, self.offset, self.length, self.name = states, memory, offset, length, name
        self.size = states.size((name, ()))

    def step(self, i):
        if not 0 <= i < self.length:
            raise fuzz.Trap(fuzz.INDEX)
        return Ref(self.states, self.memory, self.offset + i * self.size, (self.name, ()))

    def slice(self, start, end):
        if not 0 <= start <= end <= self.length:
            raise fuzz.Trap(fuzz.INDEX)
        return Row(self.states, self.memory, self.offset + start * self.size, end - start, self.name)


def resolve(root, *steps):
    for s in steps:
        root = root.step(s)
    return root


def load(*place):
    p = resolve(*place)
    return View(p.memory, p.offset, 1, p.t[0]).get(0) if p.t[0] != "Bool" else p.memory[p.offset] != 0


def store(place, v):
    p = resolve(*place)
    if p.t[0] == "Bool":
        p.memory[p.offset] = v
    else:
        View(p.memory, p.offset, 1, p.t[0]).put(0, v)


def view(*place):
    """An array as an argument."""
    p = resolve(*place)
    if isinstance(p, Row):
        return p
    name, (length,) = p.t
    return Row(p.states, p.memory, p.offset, length, name) if name in p.states.fields else View(p.memory, p.offset, length, name)


def cut(place, start, end):
    return view(*place).slice(start, end)


def length_of(*place):
    return resolve(*place).t[1][0]


def move_states(to, start, count):
    size = to.states.size((to.name, ()))
    data = bytes(start.memory[start.offset:start.offset + count * size])
    to.memory[to.offset:to.offset + count * size] = data
    mask = to.states.mask(to.name)
    to.memory.loose |= {to.offset + k * size + i for k in range(count) for i, m in enumerate(mask) if m == PADDING}


def row_of(p):
    return Row(p.states, p.memory, p.offset, 1, p.t[0])


def assign(to, start):
    """to = start; for states. Both are resolved before anything is copied, and 'start' first, as the value of an assignment."""
    source = resolve(*start)
    move_states(row_of(resolve(*to)), row_of(source), 1)


def copy(to, start):
    if not isinstance(to, Row):
        random_buffers.copy(to, start)
        return
    if to.length != start.length:
        raise fuzz.Trap(fuzz.INDEX)
    move_states(to, start, max(to.length, 0))


def clear(*place):
    """0 in every field. The padding stays."""
    p = resolve(*place)
    for at, t in p.states.leaves(p.t[0], p.offset):
        size = struct.calcsize(CODES[t])
        p.memory[at:at + size] = bytes(size)


def local(states, name, count=None):
    """A 'var' that is a state, or an array of them."""
    if count is None:
        return Ref(states, Memory(states.size((name, ()))), 0, (name, ()))
    return Row(states, Memory(states.size((name, (count,)))), 0, count, name)


RULES = dict(random_buffers.RULES, load=load, store=store, view=view, cut=cut, resolve=resolve, assign=assign, copy=copy, clear=clear, local=local, length_of=length_of)

EDGES = {t: [lo, hi, 0, 1, max(lo, -1), min(hi, 2**31 - 1), max(lo, -2**31), min(hi, 2**31)] for t, (lo, hi) in RANGES.items()}


def random_value(r, t, small):
    if t == "Bool":
        return r.random() < 0.5
    if t in ("F32", "F64"):
        f = float_model.fast32 if t == "F32" else float_model.fast64
        return f.convert(r.choice(random_buffers.FLOATS) if r.random() < 0.3 else r.uniform(-9, 9))
    return r.choice([v for v in EDGES[t] if RANGES[t][0] <= v <= RANGES[t][1]]) if not small or r.random() < 0.08 else r.randint(max(RANGES[t][0], -2), 12)


def random_bytes(r, states, name, count, small=True):
    """count things of this type with random contents. The padding is 0xA5."""
    size = states.size((name, ()))
    data = bytearray([0xA5]) * (size * count)
    for k in range(count):
        for at, t in states.leaves(name, k * size):
            v = random_value(r, t, small)
            struct.pack_into("<" + CODES[t], data, at, v % 2**64 if t == "U64" else v)
    return data


# ---------------------------------------------------------------- the calls, in C

class Calls:
    """Writes calls for the C program. Each one has the memory before and after, and how to compare it."""
    def __init__(self, path, params, numbers):
        self.file, self.params, self.numbers, self.count = open(path, "wb"), params, numbers, 0

    def add(self, fn, memory, mask, places, numbers, overlap, status, result, after):
        """places: (offset, bytes, length) of what is behind each pointer."""
        places = places + [(0, 0, 0)] * (self.params - len(places))
        numbers = numbers + [0] * (self.numbers - len(numbers))
        mask = bytearray(mask)
        for i in after.loose:
            mask[i] = PADDING
        head = [fn, self.count, len(memory), overlap, status, result, 0, *(p[0] for p in places), *(p[1] for p in places), *(p[2] for p in places), *numbers]
        self.file.write(struct.pack(f"={len(head)}q", *head) + memory + after + mask)
        self.count += 1

    def close(self):
        self.file.close()


def wrapper(number, name, params, result=True):
    """A C function that calls ok_fn_NAME with what is in a call. params: (kind, C type or None) with the kinds "state",
    "row" and "number"; in C a buffer is a pointer and a length."""
    args, k, n = [], 0, 0
    for kind, c in params:
        if kind == "number":
            args.append(f"c->number[{n}]")
            n += 1
            continue
        args.append(f"({c} *)(void *)p[{k}]" + f", c->length[{k}]" * (kind == "row"))
        k += 1
    return f"int run_{number}(uint8_t *const *p, const Call *c, int64_t *out);\nint run_{number}(uint8_t *const *p, const Call *c, int64_t *out) {{\n" \
           f"    (void)p; (void)c; (void)out;\n    return ok_fn_{name}({', '.join(args + ['out'] * result)});\n}}\n"


def call_type(params, numbers):
    return f"#include <stdint.h>\ntypedef struct {{ int64_t fn, count, size, overlap, status, result, unused, offset[{params}], bytes[{params}], length[{params}], number[{numbers}]; }} Call;\n"


def driver(functions, params):
    """The main program; its own allocation for each parameter unless some of them share memory."""
    return DRIVER.replace("@DECLARE@", "\n".join(f"int run_{i}(uint8_t *const *p, const Call *c, int64_t *out);" for i in range(functions))) \
        .replace("@TABLE@", ", ".join(f"run_{i}" for i in range(functions))).replace("@P@", str(params))


DRIVER = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
long fuzz_loops, fuzz_fast, fuzz_wide;
@DECLARE@
static int (*const fns[])(uint8_t *const *, const Call *, int64_t *) = { @TABLE@ };
enum { P = @P@ };
/* Where a and b differ; -1 for nowhere. A NaN can be any NaN. */
static long differ(const uint8_t *a, const uint8_t *b, const uint8_t *mask, size_t size) {
    for (size_t i = 0; i < size; i++) {
        float x[2]; double y[2];
        if (mask[i] == 1 || mask[i] == 2) continue;
        if (mask[i] == 0) { if (a[i] != b[i]) return (long)i; continue; }
        if (memcmp(a + i, b + i, mask[i]) == 0) continue;
        if (mask[i] == 4) { memcpy(&x[0], a + i, 4); memcpy(&x[1], b + i, 4); if (x[0] == x[0] || x[1] == x[1]) return (long)i; }
        else { memcpy(&y[0], a + i, 8); memcpy(&y[1], b + i, 8); if (y[0] == y[0] || y[1] == y[1]) return (long)i; }
    }
    return -1;
}
int main(int argc, char **argv) {
    FILE *in = argc == 2 ? fopen(argv[1], "rb") : NULL;
    static Call c;
    long calls = 0, traps = 0, partial = 0;
    int bad = 0;
    if (!in) return 2;
    while (fread(&c, sizeof c, 1, in) == 1) {
        const size_t size = (size_t)c.size;
        uint8_t *mem = malloc(size + 1), *want = malloc(size + 1), *mask = malloc(size + 1), *old = malloc(size + 1), *p[P];
        int64_t out = 0x5A5A5A5A;
        if (!mem || !want || !mask || !old || fread(mem, 1, size, in) != size || fread(want, 1, size, in) != size || fread(mask, 1, size, in) != size) return 2;
        memcpy(old, mem, size);
        for (int i = 0; i < P; i++) { /* of the exact size, or nothing */
            if (c.overlap) { p[i] = mem + c.offset[i]; continue; }
            p[i] = c.bytes[i] ? malloc((size_t)c.bytes[i]) : NULL;
            if (c.bytes[i]) memcpy(p[i], mem + c.offset[i], (size_t)c.bytes[i]);
        }
        const int status = fns[c.fn](p, &c, &out);
        for (int i = 0; i < P && !c.overlap; i++) {
            if (c.bytes[i]) memcpy(mem + c.offset[i], p[i], (size_t)c.bytes[i]);
            free(p[i]);
        }
        const long at = differ(mem, want, mask, size);
        if (status != c.status || out != c.result || at >= 0) {
            fprintf(stderr, "f%lld call %lld: status %d, want %lld; result %lld, want %lld; first wrong byte %ld\n", (long long)c.fn, (long long)c.count, status,
                    (long long)c.status, (long long)out, (long long)c.result, at);
            if (++bad == 10) return 1;
        }
        calls++;
        traps += status != 0;
        partial += status != 0 && memcmp(old, mem, size) != 0;
        free(mem); free(want); free(mask); free(old);
    }
    printf("%ld calls, %ld with an error, %ld of them after a store; of %ld preflighted loops %ld took the fast copy and %ld the one that is not narrow\n", calls, traps, partial, fuzz_loops, fuzz_fast, fuzz_wide);
    return bad != 0;
}
"""
