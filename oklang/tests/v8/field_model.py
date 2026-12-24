"""Buffer fields, their lengths and 'ref', as L4, L22 and L23 of the v0.8 proposal have them: what state_model.py is for the rest
of a state. It knows nothing of the compiler.

A buffer field has the type (Buffer, sizes) in States.fields; in memory it is 8 bytes. In the memory of the model they hold
0 for NULL, or the number of a target: Memory.targets[k - 1] is the offset that it points to. The C program at the end puts real pointers
there before a call, and after it they must be the same ones. Each block of the memory is an allocation of its own in C, so that
AddressSanitizer sees every access beyond it; what overlaps is in one block.

A pointer and its length are read when a path or an argument comes to them, and not before: L22.2 and L23.
"""
import itertools
import struct

import fuzz
import state_model
from state_model import Memory, Ref, Row, View, load

ANY = "[]"  # in a path: an index of a buffer, whose length nobody knows


class Buffer(str):
    """The type of a buffer field. length: a number, or the names of the fields on the way to the length."""
    def __new__(cls, elem, can, length):
        text = f"{'mut ' * can}{elem}@[] len {length if isinstance(length, int) else '.'.join(length)}"
        b = super().__new__(cls, text)
        b.elem, b.can, b.length = elem, can, length
        return b


class Codes(dict):
    """The codes of struct: a pointer has 8 bytes."""
    def __missing__(self, name):
        if isinstance(name, Buffer):
            return "Q"
        raise KeyError(name)


state_model.CODES = Codes(state_model.CODES)
random_value = state_model.random_value
state_model.random_value = lambda r, t, small: 0 if isinstance(t, Buffer) else random_value(r, t, small)  # a pointer is NULL until somebody sets it


class States(state_model.States):
    def shown(self, name):
        """The fields that a program sees. All of them here; see view_model.py."""
        return self.fields[name]

    def fixed(self, name):
        """The fields that only the C program can change: L4.2."""
        return {t[0].length[0] for _, t in self.shown(name) if isinstance(t[0], Buffer) and not isinstance(t[0].length, int)}

    def plain(self, name):
        return all(self.plain(t[0]) if t[0] in self.fields else not isinstance(t[0], Buffer) for _, t in self.fields[name])

    def lengths(self, name, steps=()):
        """(path, whether a buffer of states has it) of every field in a state that is a length, with a number for each index."""
        for field, (inner, sizes) in self.shown(name):
            if isinstance(inner, Buffer) and not isinstance(inner.length, int):
                yield steps + inner.length, inner.elem in self.fields
            if inner in self.fields:
                for at in every_index(sizes):
                    yield from self.lengths(inner, steps + (field,) + at)

    def places(self, name, steps=(), can=None):
        """All (steps, type, whether it can be changed) in a state; None if that is up to the root of the path."""
        yield steps, (name, ()), can
        fixed = self.fixed(name) if name in self.fields else ()
        for field, (inner, sizes) in self.shown(name) if name in self.fields else ():
            c = False if field in fixed else can
            for k in range(len(sizes)):
                yield steps + (field,) + sizes[:k], (inner, sizes[k:]), c
            yield from self.places(inner, steps + (field,) + sizes, c)
        if isinstance(name, Buffer):
            yield from self.places(name.elem, steps + (ANY,), name.can)

    def paths(self, name, steps=()):
        for found, t, _ in self.places(name, steps):
            yield found, t

    def source(self):
        def text(t):
            sizes = "".join(f"[{n}]" for n in t[1])
            return t[0].replace("@", sizes) if isinstance(t[0], Buffer) else t[0] + sizes
        return "".join(f"state {name} {{ {', '.join(f'{f}: {text(t)}' for f, t in fields)} }}\n" for name, fields in self.fields.items())


def every_index(sizes):
    """All (i, k, ...) for an array with these sizes."""
    return itertools.product(*map(range, sizes))


def every(p, steps):
    """All places that a path with a size in the place of each index can mean."""
    if not steps:
        yield p
    elif isinstance(steps[0], str):
        yield from every(p.step(steps[0]), steps[1:])
    else:
        for i in range(steps[0]):
            yield from every(p.step(i), steps[1:])


class Place(Ref):
    """A Ref that can go through a buffer field. owner: the state with the last field on the way to it."""
    owner = None

    def step(self, s):
        name, sizes = self.t
        if isinstance(s, str) or sizes:
            inner = super().step(s)
            inner = Place(inner.states, inner.memory, inner.offset, inner.t)
            inner.owner = self if isinstance(s, str) else self.owner
            return inner
        return elements(self).step(s) if name.elem in self.states.fields else self.number(s)

    def number(self, i):
        b = elements(self)
        return Ref(self.states, self.memory, b.at(i), (b.t, ()))


class Rows(Row):
    def step(self, i):
        p = super().step(i)
        return Place(p.states, p.memory, p.offset, p.t)

    def slice(self, start, end):
        r = super().slice(start, end)
        return Rows(r.states, r.memory, r.offset, r.length, r.name)


def elements(field):
    """What is behind a buffer field now, as an argument gets it."""
    target, = struct.unpack_from("<Q", field.memory, field.offset)
    b = field.t[0]
    n = 0 if not target else b.length if isinstance(b.length, int) else load(field.owner, *b.length)  # not read without a pointer: a Size can stop the function
    n = max(n, 0)
    at = field.memory.targets[target - 1] if target else 0
    return Rows(field.states, field.memory, at, n, b.elem) if b.elem in field.states.fields else View(field.memory, at, n, b.elem)


def view(*place):
    p = state_model.resolve(*place)
    if isinstance(p, Row) or not isinstance(p.t[0], Buffer):
        v = state_model.view(p)
        return Rows(v.states, v.memory, v.offset, v.length, v.name) if isinstance(v, Row) else v
    assert not p.t[1]
    return elements(p)


def cut(place, start, end):
    return view(*place).slice(start, end)


def length_of(*place):
    p = state_model.resolve(*place)
    return p.t[1][0] if p.t[1] else elements(p).length


def is_null(*place):
    p = state_model.resolve(*place)
    assert isinstance(p.t[0], Buffer) and not p.t[1]
    return not any(p.memory[p.offset:p.offset + 8])


RULES = dict(state_model.RULES, view=view, cut=cut, length_of=length_of, is_null=is_null)


# ---------------------------------------------------------------- the memory of a call

class World:
    """The memory of a call, block by block."""
    def __init__(self, states):
        self.states, self.memory, self.mask, self.blocks, self.targets, self.cells = states, bytearray(), bytearray(), [], [], []
        self.pools = {}  # name -> (offset, count): where other pointers can point to, too

    def block(self, name, data, count):
        """A new allocation with this, which is count things of a type. Its offset."""
        pad = -len(self.memory) % 16
        self.memory += bytes(pad)
        self.mask += bytes(pad)
        at = len(self.memory)
        self.memory += data
        self.mask += self.states.mask(name) * count if name in self.states.fields else bytes(self.states.mask(name) * count)
        self.blocks.append((at, len(data)))
        if name in self.states.fields:
            size = self.states.size((name, ()))
            self.cells += [at + k * size + o for k in range(count) for o, t in self.states.leaves(name) if isinstance(t, Buffer)]
        return at

    def target(self, at):
        """The number of a pointer to this offset. An empty block has one, too."""
        b = max(i for i, (start, size) in enumerate(self.blocks) if start <= at <= start + size)
        self.targets.append((at, b))
        return len(self.targets)

    def fill(self, r, name, at, sizes=(3, 5, 12, 12, 12, 16), alias=0.4, odd=0.03):
        """Gives the state at this offset lengths, and pointers that keep the promises of L23. Often two of them share some memory, or point into
        an array of a state; none does that with a pointer or with a length. odd: how often one is NULL, and a length 0, 1 or negative."""
        states = self.states
        for path, base in states.lengths(name):  # all of them first: a state around another one can use a field of that
            p = Place(states, self.memory, at, (name, ()))
            for s in path:
                p = p.step(s)
            low = (2, 3) if base else sizes
            lo, hi = state_model.RANGES[p.t[0]]
            n = r.choice(low) if r.random() >= odd else r.choice([0, 0, 1, -1, -3, lo])
            View(self.memory, p.offset, 1, p.t[0]).put(0, max(lo, min(n, hi)))
        for steps, t, can in states.places(name):
            if ANY in steps or t[1] and isinstance(t[0], Buffer):
                continue
            for p in every(Place(states, self.memory, at, (name, ())), steps):
                if isinstance(t[0], Buffer):
                    if r.random() >= odd:
                        self.set(p.offset, self.point(r, t[0], p, alias, odd))
        for steps, t, can in states.places(name):  # and then its arrays can be behind other pointers
            if len(t[1]) == 1 and can is None and ANY not in steps and not isinstance(t[0], Buffer) and t[0] != "Bool":
                p = r.choice(list(every(Place(states, self.memory, at, (name, ())), steps)))
                self.pools.setdefault(t[0], []).append((p.offset, t[1][0]))

    def point(self, r, b, field, alias, odd):
        try:
            n = b.length if isinstance(b.length, int) else load(field.owner, *b.length)
        except fuzz.Trap:  # a Size that is no Int; there is nothing behind the pointer then
            n = 0
        return self.buffer(r, b.elem, max(n, 0), alias, odd)

    def buffer(self, r, t, n, alias, odd=0.03):
        """The number of a pointer to n things of this type, or more."""
        size = self.states.size((t, ()))
        some = [(at, count) for at, count in self.pools.get(t, ()) if count >= n]
        if some and r.random() < alias:
            at, count = r.choice(some)
            return self.target(at + r.choice([0, 0, count - n, r.randint(0, count - n)]) * size)
        count = n + r.choice([0, 0, 0, 1, 4])
        at = self.block(t, state_model.random_bytes(r, self.states, t, count, r.random() < 0.8), count)
        if t in self.states.fields:
            for k in range(count):
                self.fill(r, t, at + k * size, (2, 3, 12), alias, odd)
        self.pools.setdefault(t, []).append((at, count))
        return self.target(at)

    def set(self, cell, target):
        struct.pack_into("<Q", self.memory, cell, target)

    def after(self):
        m = Memory(self.memory)
        m.targets = [at for at, _ in self.targets]
        return m


class Calls:
    """Writes calls for the C program below."""
    def __init__(self, path, params, numbers):
        self.file, self.params, self.numbers, self.count = open(path, "wb"), params, numbers, 0

    def add(self, fn, world, places, numbers, status, result, after):
        """places: (target, length) of what is behind each pointer that is a parameter."""
        places = places + [(0, 0)] * (self.params - len(places))
        numbers = numbers + [0] * (self.numbers - len(numbers))
        mask = bytearray(world.mask)
        for i in after.loose:
            mask[i] = state_model.PADDING
        head = [fn, self.count, len(world.memory), status, result, len(world.blocks), len(world.cells), len(world.targets), *(p[0] for p in places), *(p[1] for p in places), *numbers]
        rest = [x for pair in world.blocks for x in pair] + world.cells + [x for pair in world.targets for x in pair]
        self.file.write(struct.pack(f"={len(head) + len(rest)}q", *head, *rest) + world.memory + after + mask)
        self.count += 1

    def close(self):
        self.file.close()


def call_type(params, numbers):
    return f"#include <stdint.h>\ntypedef struct {{ int64_t fn, count, size, status, result, blocks, cells, targets, target[{params}], length[{params}], number[{numbers}]; }} Call;\n"


def driver(functions, params):
    return DRIVER.replace("@DECLARE@", "\n".join(f"int run_{i}(uint8_t *const *p, const Call *c, int64_t *out);" for i in range(functions))) \
        .replace("@TABLE@", ", ".join(f"run_{i}" for i in range(functions))).replace("@P@", str(params)) \
        .replace("@DIFFER@", state_model.DRIVER[state_model.DRIVER.index("/* Where a and b differ"):state_model.DRIVER.index("int main(")])


DRIVER = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
long fuzz_loops, fuzz_fast, fuzz_wide;
@DECLARE@
static int (*const fns[])(uint8_t *const *, const Call *, int64_t *) = { @TABLE@ };
enum { P = @P@ };
@DIFFER@
static void *need(size_t n) { void *p = malloc(n ? n : 1); if (!p) exit(2); return p; }
static void get(void *p, size_t n, FILE *in) { if (n && fread(p, 1, n, in) != n) exit(2); }
int main(int argc, char **argv) {
    FILE *in = argc == 2 ? fopen(argv[1], "rb") : NULL;
    static Call c;
    long calls = 0, traps = 0, partial = 0;
    int bad = 0;
    if (!in) return 2;
    while (fread(&c, sizeof c, 1, in) == 1) {
        const size_t size = (size_t)c.size, nb = (size_t)c.blocks, nc = (size_t)c.cells, nt = (size_t)c.targets;
        int64_t *blocks = need(2 * nb * sizeof *blocks), *cells = need(nc * sizeof *cells), *targets = need(2 * nt * sizeof *targets);
        get(blocks, 2 * nb * sizeof *blocks, in);
        get(cells, nc * sizeof *cells, in);
        get(targets, 2 * nt * sizeof *targets, in);
        uint8_t *mem = need(size), *want = need(size), *mask = need(size), *old = need(size), *p[P], **base = need(nb * sizeof *base), **to = need((nt + 1) * sizeof *to);
        int64_t out = 0x5A5A5A5A;
        int status = 0;
        get(mem, size, in);
        get(want, size, in);
        get(mask, size, in);
        memcpy(old, mem, size);
        for (size_t i = 0; i < nb; i++) { /* of the exact size, also if that is 0 */
            base[i] = malloc((size_t)blocks[2 * i + 1]);
            if (!base[i] && blocks[2 * i + 1]) return 2;
            if (blocks[2 * i + 1]) memcpy(base[i], mem + blocks[2 * i], (size_t)blocks[2 * i + 1]);
        }
        to[0] = NULL;
        for (size_t i = 0; i < nt; i++) to[i + 1] = base[targets[2 * i + 1]] + (targets[2 * i] - blocks[2 * targets[2 * i + 1]]);
        for (int back = 0; back < 2; back++) {
            for (size_t i = 0; i < nc; i++) {
                size_t b = nb;
                uint64_t number;
                while (b-- > 0 && !(blocks[2 * b] <= cells[i] && cells[i] < blocks[2 * b] + blocks[2 * b + 1])) { }
                uint8_t *const cell = base[b] + (cells[i] - blocks[2 * b]);
                memcpy(&number, old + cells[i], 8);
                if (back && memcmp(cell, &to[number], 8) != 0) { fprintf(stderr, "f%lld call %lld: a pointer has changed\n", (long long)c.fn, (long long)c.count); return 1; }
                if (back) memcpy(cell, &number, 8);
                else memcpy(cell, &to[number], 8);
            }
            if (back) break;
            for (int i = 0; i < P; i++) p[i] = to[c.target[i]];
            status = fns[c.fn](p, &c, &out);
        }
        for (size_t i = 0; i < nb; i++) {
            if (blocks[2 * i + 1]) memcpy(mem + blocks[2 * i], base[i], (size_t)blocks[2 * i + 1]);
            free(base[i]);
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
        free(mem); free(want); free(mask); free(old); free(blocks); free(cells); free(targets); free(base); free(to);
    }
    fclose(in);
    printf("%ld calls, %ld with an error, %ld of them after a store; of %ld preflighted loops %ld took the fast copy and %ld the one that is not narrow\n", calls, traps, partial, fuzz_loops, fuzz_fast, fuzz_wide);
    return bad != 0;
}
"""
