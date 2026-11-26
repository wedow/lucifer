"""Second blind transfer caller and result-bit comparisons."""

import struct

import _other


def calculate(a, b):
    x = a + 1.0
    y = b * 2.0
    return _other.consume((x, y)) * 0.5


def check(candidate):
    smallest = float.fromhex("0x0.0000000000001p-1022")
    largest = float.fromhex("0x1.fffffffffffffp+1023")
    nan1, nan2 = struct.unpack(">dd", bytes.fromhex("fff8000000003456 7ff8000000009876"))
    for a, b in (
        (3.125, 1.75), (-5.0, 2.0), (1.0, 1.0),
        (-1.0, 0.0), (-1.0, -0.0), (-1.0, smallest),
        (largest, largest), (float("inf"), float("-inf")),
        (nan1, 2.0), (1.0, nan2), (nan1, nan2),
    ):
        ordinary = struct.pack(">d", calculate(a, b))
        actual = struct.pack(">d", candidate(a, b))
        assert actual == ordinary, (a, b, actual.hex(), ordinary.hex())
