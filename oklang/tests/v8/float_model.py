"""The rules of F32 and F64, computed without the floats of the machine.

A value is a Python float, which holds every F32 and F64 exactly. F32 and F64 below round exact
fractions to a format in one step, so nothing here is rounded twice. fast32 and fast64 do the same
with the arithmetic of Python and `struct`, for programs that compute a lot; floats.py compares the two.

A NaN is only "a NaN": which one an operation gives is not specified, so a rule that would show it
raises Unspecified. The functions of the C library are not here; floats.py compares them with C.
"""
import math
import operator
import struct
import sys
from fractions import Fraction

if hasattr(sys, "set_int_max_str_digits"):
    sys.set_int_max_str_digits(0)  # literals can be long
CONVERT, NARROW = 9, 4
NAN, INF = math.nan, math.inf


class Unspecified(Exception):
    pass


def bits32(v):
    return struct.unpack("<I", struct.pack("<f", v))[0]


def bits64(v):
    return struct.unpack("<Q", struct.pack("<d", v))[0]


def of32(bits):
    return struct.unpack("<f", struct.pack("<I", bits))[0]


def of64(bits):
    return struct.unpack("<d", struct.pack("<Q", bits))[0]


def number(text):
    """The Fraction that a literal says. That of 0e999999999999 has no large numbers in it."""
    return Fraction(0) if not text.partition("e")[0].strip("0.") else Fraction(text)


def negative(v):  # also -0.0
    return math.copysign(1.0, v) < 0


class Format:
    """precision: bits of the numbers; lowest: 2^lowest is the smallest one; highest: that of the largest is below 2^(highest + 1)."""
    def __init__(self, name, precision, lowest, highest, bits, of):
        self.name, self.precision, self.lowest, self.highest, self.bits, self.of = name, precision, lowest, highest, bits, of
        self.largest = float(Fraction(2) ** (highest + 1) - Fraction(2) ** (highest + 1 - precision))

    def round(self, x, minus=False):
        """The nearest value to a Fraction, ties to even; minus is the sign of a result that is exactly 0."""
        if x == 0:
            return -0.0 if minus else 0.0
        a = abs(x)
        top = a.numerator.bit_length() - a.denominator.bit_length()  # 2^top <= a < 2^(top + 1), after the next line
        if a < Fraction(2) ** top:
            top -= 1
        last = max(top - self.precision + 1, self.lowest)
        n, rest = divmod(a / Fraction(2) ** last, 1)
        if rest > Fraction(1, 2) or rest == Fraction(1, 2) and n % 2:
            n += 1
        if n * Fraction(2) ** last >= Fraction(2) ** (self.highest + 1):
            v = INF
        else:  # the pattern: numbers of one sign are in the order of their patterns
            width, k = self.precision - 1, last - self.lowest
            pattern = n if n < 2 ** width else (k << width) + n  # n = 2^precision is the start of the next power of 2
            v = self.of(pattern)
        return -v if x < 0 else v

    def add(self, a, b):
        if a != a or b != b or (math.isinf(a) and b == -a):
            return NAN
        if math.isinf(a) or math.isinf(b):
            return a if math.isinf(a) else b
        return self.round(Fraction(a) + Fraction(b), a == 0 == b and negative(a) and negative(b))

    def sub(self, a, b):
        return self.add(a, -b)

    def mul(self, a, b):
        minus = negative(a) != negative(b)
        if a != a or b != b or (math.isinf(a) and b == 0) or (math.isinf(b) and a == 0):
            return NAN
        if math.isinf(a) or math.isinf(b):
            return -INF if minus else INF
        return self.round(Fraction(a) * Fraction(b), minus)

    def div(self, a, b):
        minus = negative(a) != negative(b)
        if a != a or b != b or (math.isinf(a) and math.isinf(b)) or a == 0 == b:
            return NAN
        if math.isinf(a) or b == 0:
            return -INF if minus else INF
        return (-0.0 if minus else 0.0) if math.isinf(b) else self.round(Fraction(a) / Fraction(b), minus)

    def sqrt(self, a):
        if a == 0 or a == INF or a != a:
            return a
        if a < 0:
            return NAN
        x = Fraction(a)  # n / 2^(2k), with so many bits that the root has more than enough; what is left makes it odd
        k = 64 + max(0, x.denominator.bit_length())
        n = x.numerator * 4 ** k // x.denominator
        root = math.isqrt(n)
        return self.round(Fraction(2 * root + (root * root != n), 2 ** (k + 1)))

    def integer(self, a, how):
        """floor, ceil, trunc, round (half away from 0) or even (half to even), as a float with the sign of a."""
        if a != a or math.isinf(a) or a == 0:
            return a
        x = Fraction(a)
        low = math.floor(x)
        n = {"floor": low, "ceil": math.ceil(x), "trunc": math.trunc(x), "round": -math.floor(-x + Fraction(1, 2)) if x < 0 else math.floor(x + Fraction(1, 2)),
             "even": round(x)}[how]
        return self.round(Fraction(n), negative(a))

    def convert(self, v):
        """f32 or f64 of an Int or a float."""
        if isinstance(v, float):
            return v if v != v or math.isinf(v) else self.round(Fraction(v), negative(v))
        return self.round(Fraction(v))

    def arith(self, op, a, b):
        return {"+": self.add, "-": self.sub, "*": self.mul, "/": self.div}[op](a, b)

    def literal(self, text):
        """The value of a literal without '-', or None if it is too large, or becomes 0 and is not."""
        x = number(text)
        v = self.round(x)
        return None if v == INF or (v == 0) != (x == 0) else v


F32 = Format("F32", 24, -149, 127, bits32, of32)
F64 = Format("F64", 53, -1074, 1023, bits64, of64)


class Fast32(Format):
    def round(self, x, minus=False):
        return self.narrow(super().round(x, minus))

    @staticmethod
    def narrow(v):
        try:
            return struct.unpack("<f", struct.pack("<f", v))[0]
        except OverflowError:
            return math.copysign(INF, v)

    def arith(self, op, a, b):  # 53 bits are more than 2 * 24 + 1, so the second rounding does not change the result
        return self.narrow(fast64.arith(op, a, b))

    def sqrt(self, a):
        return self.narrow(fast64.sqrt(a))

    def convert(self, v):
        return self.narrow(v) if isinstance(v, float) or abs(v) < 2**53 else super().convert(v)


class Fast64(Format):
    def arith(self, op, a, b):
        if op == "/" and b == 0:
            return self.div(a, b)
        return {"+": operator.add, "-": operator.sub, "*": operator.mul, "/": operator.truediv}[op](a, b)

    def sqrt(self, a):
        return NAN if a < 0 else math.sqrt(a)

    def convert(self, v):
        return float(v)  # rounds an integer to nearest, ties to even


fast32 = Fast32("F32", 24, -149, 127, bits32, of32)
fast64 = Fast64("F64", 53, -1074, 1023, bits64, of64)
COMPARE = {"==": operator.eq, "!=": operator.ne, "<": operator.lt, "<=": operator.le, ">": operator.gt, ">=": operator.ge}


def smaller(a, b):  # min and max of floats, and of Int
    return b if b < a else a


def larger(a, b):
    return b if b > a else a


def copysign(a, b):
    if b != b:
        raise Unspecified  # its sign
    return a if a != a else math.copysign(a, b)


def rules(Trap, overflow):
    """The functions that give an Int, or take one, by their names."""
    def to_int(r):
        if r != r or not -2**63 <= r < 2**63:
            raise Trap(CONVERT)
        return int(r)

    def round_sat(x, lo, hi):
        return lo if x != x or x <= lo else hi if x >= hi else round(Fraction(x))

    def f32_bits(x):
        if x != x:
            raise Unspecified
        b = bits32(x)
        return b - 2**32 if b >> 31 else b

    def f32_from_bits(i):
        if not -2**31 <= i < 2**32:
            raise Trap(NARROW)
        return of32(i % 2**32)

    def absolute(x):
        if isinstance(x, int) and x == -2**63:
            raise Trap(overflow)
        return abs(x)

    return {"trunc": lambda x: to_int(F64.integer(x, "trunc")), "round_even": lambda x: to_int(F64.integer(x, "even")), "round_sat": round_sat,
            "f32_bits": f32_bits, "f32_from_bits": f32_from_bits, "abs": absolute, "min": smaller, "max": larger, "copysign": copysign,
            "is_nan": lambda x: x != x, "is_finite": math.isfinite, "f32": fast32.convert, "f64": fast64.convert}


EDGES_32 = [0, 1, 2, 0x7FFFFF, 0x800000, 0x800001, 0x33800000, 0x33800001, 0x3DCCCCCD, 0x3EAAAAAB, 0x3EFFFFFF, 0x3F000000, 0x3F000001, 0x3F7FFFFF, 0x3F800000, 0x3F800001,
            0x3FC00000, 0x40000000, 0x40200000, 0x40490FDB, 0x42FE0000, 0x46FFFE00, 0x4AFFFFFF, 0x4B000000, 0x4B000001, 0x4B7FFFFF, 0x4B800000, 0x4B800001, 0x4EFFFFFF,
            0x4F000000, 0x4F7FFFFF, 0x4F800000, 0x5EFFFFFF, 0x5F000000, 0x5F000001, 0x5F7FFFFF, 0x7E967699, 0x7F7FFFFF, 0x7F800000]
EDGES_64 = [0, 1, 0xFFFFFFFFFFFFF, 0x10000000000000, 0x36A0000000000000, 0x36A0000000000001, 0x369FFFFFFFFFFFFF, 0x380FFFFFFFFFFFFF, 0x3FB999999999999A, 0x3FD5555555555555,
            0x3FDFFFFFFFFFFFFF, 0x3FE0000000000000, 0x3FE0000000000001, 0x3FEFFFFFFFFFFFFF, 0x3FF0000000000000, 0x3FF0000000000001, 0x3FF0000010000000, 0x3FF0000010000001,
            0x3FF8000000000000, 0x4000000000000000, 0x4004000000000000, 0x400921FB54442D18, 0x415FFFFFC0000000, 0x41DFFFFFFFC00000, 0x41E0000000000000, 0x431FFFFFFFFFFFFF,
            0x4320000000000000, 0x432FFFFFFFFFFFFF, 0x4330000000000000, 0x4330000000000001, 0x433FFFFFFFFFFFFF, 0x4340000000000000, 0x43DFFFFFFFFFFFFF, 0x43E0000000000000,
            0x43E0000000000001, 0x47EFFFFFE0000000, 0x47EFFFFFEFFFFFFF, 0x47EFFFFFF0000000, 0x47F0000000000000, 0x7FE1CCF385EBC8A0, 0x7FEFFFFFFFFFFFFF, 0x7FF0000000000000]


def edges(fmt):
    """Values at the edges of a format and of the conversions, with both signs, and a NaN."""
    patterns, sign = (EDGES_32, 2**31) if fmt.name == "F32" else (EDGES_64, 2**63)
    return [fmt.of(p) for p in patterns] + [fmt.of(p + sign) for p in patterns] + [NAN]
