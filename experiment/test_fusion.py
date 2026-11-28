import sys
import unittest
from unittest.mock import patch

import numpy as np
import pandas as pd

from cases import affine, escaped
from fusion import specialize


class TestSeries(unittest.TestCase):
    def equal(self, actual, expected):
        pd.testing.assert_series_equal(actual, expected, check_exact=True)
        if expected.dtype == np.float64:
            np.testing.assert_array_equal(actual._values.view("u8"),
                                          expected._values.view("u8"))

    def test_fused(self):
        raw = np.array([0, 1, 0x8000000000000000, 0x7fefffffffffffff,
                        0xfff0000000000000, 0x7ff0000000000000,
                        0x7ff8123412341234, 0xfff0123412341234], dtype="u8")
        for n in (0, 1, 2, 3, 4, 5, 7, 8, 17, 129):
            idx = pd.RangeIndex(9, 9 + 3*n, 3, name="row")
            s = pd.Series(np.resize(raw, n).view("f8"), index=idx, name="v")
            expected = affine(s)
            with specialize(affine) as p:
                result = p.run(s)
            self.equal(result, expected)
            self.assertEqual(p.fused, 1)
            self.assertFalse(np.shares_memory(s._values, result._values))

    def test_fallback(self):
        for s in (pd.Series(np.arange(19.)[::2], copy=False),
                  pd.Series([1, pd.NA, 5], dtype="Float64"),
                  pd.Series([1., 2.], index=["a", "b"]),
                  pd.Series([4, 5], dtype="int64")):
            expected = affine(s)
            with specialize(affine) as p:
                self.equal(p.run(s), expected)
            self.assertEqual(p.fused, 0)

    def test_escaped(self):
        s = pd.Series([2., 3.], name="v")
        expected = escaped(s)
        with specialize(escaped) as p:
            a, b = p.run(s)
        self.equal(a, expected[0])
        self.equal(b, expected[1])
        a.iloc[0] = 17.
        self.assertEqual((s.iloc[0], b.iloc[0]), (2., 5.))
        self.assertEqual(p.fused, 0)

    def test_trace_sees_real_intermediate(self):
        seen = []
        code = pd.Series._construct_result.__code__
        def trace(frame, event, value):
            if frame.f_code is code and event == "return":
                seen.append(value.copy())
            return trace
        s = pd.Series([2., 3.])
        with specialize(affine) as p:
            sys.settrace(trace)
            try:
                result = p.run(s)
            finally:
                sys.settrace(None)
        self.equal(seen[0], s * 2.)
        self.equal(seen[1], result)
        self.assertEqual(p.fused, 0)

    def test_constructor_observer(self):
        s = pd.Series([1., 2.], name="v")
        before = pd.Series._construct_result
        seen = []

        def observe(series, values, **kwargs):
            out = before(series, values, **kwargs)
            seen.append(out)
            return out

        with specialize(affine) as p, patch.object(pd.Series, "_construct_result", observe):
            result = p.run(s)
        self.equal(seen[0], s * 2.)
        self.assertIs(seen[1], result)
        self.assertEqual(p.fused, 0)

    def test_random_binary64(self):
        bits = np.random.default_rng(337).bit_generator.random_raw(10003)
        s = pd.Series(bits.copy().view("f8"), name="random")
        expected = affine(s)
        with specialize(affine) as p:
            actual = p.run(s)
        self.equal(actual, expected)
        np.testing.assert_array_equal(s._values.view("u8"), bits)
        self.assertEqual(p.fused, 1)

    def test_other_affine_constants(self):
        def shifted(s):
            return s * -1.25 + 4.5

        s = pd.Series([0., -0., 3.25, float("nan")])
        expected = shifted(s)
        with specialize(shifted) as p:
            self.equal(p.run(s), expected)
        self.assertEqual(p.fused, 1)

    def test_fallback_exception(self):
        s = pd.Series(["x"], dtype=object)
        with self.assertRaises(TypeError) as stock:
            affine(s)
        with specialize(affine) as p, self.assertRaises(TypeError) as actual:
            p.run(s)
        self.assertEqual(type(actual.exception), type(stock.exception))
        self.assertEqual(str(actual.exception), str(stock.exception))
        self.assertEqual(p.fused, 0)

    def test_metadata(self):
        s = pd.Series([1.], name="v")
        s.attrs["labels"] = ["x"]
        with specialize(affine) as p:
            result = p.run(s)
        self.assertEqual(result.attrs, s.attrs)
        self.assertIsNot(result.attrs["labels"], s.attrs["labels"])
        self.assertEqual(p.fused, 0)


if __name__ == "__main__":
    unittest.main()
