"""Held-out caller and differential cases for an installed callable."""

import struct

import native


def calculate(a, b):
    x = a + 1.0
    y = b * 2.0
    return native.transfer_probe((x, y)) * 0.5


def check(candidate):
    """Compare result bits, including signs and quiet NaN payloads."""
    smallest = float.fromhex("0x0.0000000000001p-1022")
    largest = float.fromhex("0x1.fffffffffffffp+1023")
    nan1, nan2 = struct.unpack(">dd", bytes.fromhex("7ff8000000000111 fff8000000000222"))
    pairs = (
        (3.25, -1.75),
        (-1.0, -0.0),
        (-1.0, 0.0),
        (-1.0, smallest),
        (largest, largest),
        (float("inf"), float("inf")),
        (float("-inf"), 2.0),
        (nan1, nan2),
        (nan1, 4.0),
        (-3.0, nan2),
    )
    for a, b in pairs:
        expected = struct.pack(">d", calculate(a, b))
        actual = struct.pack(">d", candidate(a, b))
        assert actual == expected, (a, b, actual.hex(), expected.hex())

    events = []

    class Input(float):
        def __add__(self, other):
            events.append("add")
            return Scalar()

    class Scalar:
        def __float__(self):
            events.append("float")
            raise ValueError("conversion rejected")

    def outcome(fn):
        events.clear()
        try:
            fn(Input(7.0), 2.0)
        except Exception as exc:
            return type(exc), str(exc), tuple(events)
        raise AssertionError("expected the conversion to fail")

    assert outcome(candidate) == outcome(calculate)
