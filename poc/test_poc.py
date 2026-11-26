import math
import random
import struct
import sys
import types
from pathlib import Path
import subprocess
from concurrent.futures import ThreadPoolExecutor
import unittest

import native
import primary
from specialize import optimize


def outcome(function, *args, **kwargs):
    try:
        return struct.pack("=d", function(*args, **kwargs))
    except Exception as exc:
        return type(exc), str(exc)


class Boundary(unittest.TestCase):
    def setUp(self):
        self.fast = optimize(primary.calculate)

    def test_installed(self):
        self.assertIsNot(self.fast, primary.calculate)

    def test_differential(self):
        rng = random.Random(321)
        def number():
            return struct.unpack("=d", rng.randbytes(8))[0]
        pairs = [(number(), number()) for _ in range(6000)]
        edges = [0., -0., 1., -1., -2., 2.**1023, -2.**1023, math.inf,
                 -math.inf, 5e-324, *[struct.unpack(">d", x.to_bytes(8, "big"))[0]
                     for x in (0x7ff8000000000012, 0xfff8000000000034,
                               0x7ff0000000000001)]]
        for a, b in pairs + [(a, b) for a in edges for b in edges]:
            self.assertEqual(outcome(primary.calculate, a, b), outcome(self.fast, a, b))

    def test_emitted_kernels(self):
        import other
        import transfer
        from specialize import plan
        out = Path("build/native-poc")
        out.mkdir(parents=True, exist_ok=True)
        for module in (primary, transfer, other):
            _, _, blob, ir, lifter = plan(module.calculate)
            path = out / (module.__name__ + ".bin")
            path.write_bytes(blob)
            listing = subprocess.check_output(
                ["objdump", "-D", "-b", "binary", "-mi386:x86-64", "-Mintel", path],
                text=True)
            hot = listing.split("ret", 1)[0]
            self.assertNotIn("call", hot)
            self.assertRegex(hot, r"movsd\s+QWORD PTR \[rdi\],xmm")
            (out / (module.__name__ + ".asm")).write_text(listing)
            self.assertIn("PyFloat_FromDouble", lifter.calls)

    def test_surviving_box_allocation_failure(self):
        import _testcapi
        fast = self.fast
        install, remove = _testcapi.set_nomemory, _testcapi.remove_mem_hooks
        # Keep more floats live than fit on the thread's float freelist.
        live = [float(i) for i in range(2048)]
        try:
            install(0, 1)
            fast(3., 2.)
        except MemoryError as exc:
            remove()
            self.assertIsNone(exc.__traceback__.tb_next)
        else:
            self.fail("expected allocation of the observable float to fail")
        finally:
            remove()
        self.assertEqual(live[-1], 2047.)
        self.assertEqual(fast(3., 2.), 4.)

    def test_fallbacks(self):
        calls = []
        class Special(float):
            def __add__(self, rhs):
                calls.append(rhs)
                return 37.0
        for args, kwargs in [((Special(5), 3.), {}), ((3, 5), {}), (("no", 2.), {}),
                             ((), {"b": 2., "a": 1.}), ((3.,), {}), ((1., 2., 3.), {})]:
            self.assertEqual(outcome(primary.calculate, *args, **kwargs),
                             outcome(self.fast, *args, **kwargs))
        self.assertEqual(calls, [1.0, 1.0])

    def test_native_error(self):
        self.assertEqual(outcome(self.fast, -1., 3.), (ValueError, "zero first item"))
        self.assertEqual(outcome(self.fast, -1., 3.), outcome(primary.calculate, -1., 3.))

    def test_replacement(self):
        old = native.combine
        seen = []
        def replacement(pair):
            seen.append(pair)
            return -10.
        try:
            native.combine = replacement
            self.assertEqual(self.fast(2., 3.), -5.)
            self.assertEqual(seen, [(3., 6.)])
        finally:
            native.combine = old
        self.assertEqual(self.fast(2., 3.), 4.5)

    def test_alias_and_different_python_operations(self):
        def renamed(a, b):
            x = a * 3.0
            y = b - 1.0
            return native.alias((y, x)) * 0.25
        native.alias = native.combine
        try:
            fast = optimize(renamed)
            self.assertIsNot(fast, renamed)
            self.assertEqual(fast(4., -3.), 2.)
            self.assertEqual(outcome(fast, 4., 1.), outcome(renamed, 4., 1.))
        finally:
            del native.alias

    def test_materialized_controls(self):
        import _engine
        import _meter
        from specialize import materialized
        _engine.allow_counter(_meter.tracer)
        pairs = ((2., 3.),) * 64
        for lifted in (False, True):
            fn = materialized(primary.calculate, lifted=lifted)
            self.assertIsNot(fn, primary.calculate)
            self.assertEqual(fn(2., 3.), 4.5)
            self.assertEqual(_meter.count(fn, pairs, 64)[:2], (4 * 64, 64))
            self.assertEqual(outcome(fn, -1., 3.), outcome(primary.calculate, -1., 3.))

    def test_module_and_code_replacement(self):
        module = primary.native
        try:
            primary.native = types.SimpleNamespace(combine=lambda pair: 28.)
            self.assertEqual(self.fast(2., 3.), 14.)
        finally:
            primary.native = module

        def alternate(a, b):
            return a - b
        fn = types.FunctionType(primary.calculate.__code__, primary.__dict__)
        fast = optimize(fn)
        self.assertIsNot(fast, fn)
        fn.__code__ = alternate.__code__
        self.assertEqual(fast(2., 3.), -1.)

    def test_concurrent_callers(self):
        with ThreadPoolExecutor(max_workers=4) as pool:
            actual = list(pool.map(self.fast, map(float, range(128)), [3.] * 128))
        self.assertEqual(actual, [primary.calculate(float(i), 3.) for i in range(128)])

    def test_transfers(self):
        import other
        import transfer
        for fixture in (transfer, other):
            with self.subTest(fixture=fixture.__name__):
                fast = optimize(fixture.calculate)
                self.assertIsNot(fast, fixture.calculate)
                fixture.check(fast)

    def test_z_trace_observes_original_frame(self):
        calls = []
        def trace(frame, event, arg):
            if frame.f_code is primary.calculate.__code__ and event == "call":
                calls.append(event)
            return trace
        sys.settrace(trace)
        try:
            self.assertEqual(self.fast(2., 3.), 4.5)
        finally:
            sys.settrace(None)
        self.assertEqual(calls, ["call"])

    def test_side_effect_declines(self):
        def caller(a, b):
            x = a + 1.0
            y = b * 2.0
            return native.publish((x, y)) * 0.5
        self.assertIs(optimize(caller), caller)
        self.assertEqual(caller(1., 3.), 4.)
        self.assertEqual(native.saved(), (2., 6.))


if __name__ == "__main__":
    unittest.main()
