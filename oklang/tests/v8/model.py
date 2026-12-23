"""The rules of the operators and functions that v0.8 adds, on Python integers.

rules(Trap, overflow) uses the exception of the program that asks: every generator of random
programs has its own.
"""
SHIFT = 10  # the status after a shift count that is not in 0..63
BITS = "&", "|", "^", "<<", ">>"


def signed(v):
    """The Int with the lowest 64 bits of v."""
    v &= 2**64 - 1
    return v - 2**64 if v >> 63 else v


def rules(Trap, overflow):
    def bits(op, a, b):
        if op in ("<<", ">>"):
            if not 0 <= b <= 63:
                raise Trap(SHIFT)
            if op == ">>":
                return a // 2**b  # rounds down
            if not -2**63 <= a * 2**b < 2**63:
                raise Trap(overflow)
            return a * 2**b
        # Python has the two's complement of any length: these need no signed().
        return a & b if op == "&" else a | b if op == "|" else a ^ b

    return {"bits": bits, "flip": lambda a: -a - 1, "wrap_add": lambda a, b: signed(a + b), "wrap_mul": lambda a, b: signed(a * b)}
