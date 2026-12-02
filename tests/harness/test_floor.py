"""Exercise the floor queue with synthetic kernel programs."""
import contextlib
import io
from pathlib import Path
import runpy
import tempfile
import threading
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]


class FloorTest(unittest.TestCase):
    def test_threaded_kernel_units_do_not_overlap(self):
        run_targets = runpy.run_path(str(ROOT / "tools/floor"))["run_targets"]
        names = ["alpha", "beta", "threads_alpha", "threads_beta"]
        ordinary = threading.Barrier(2)
        threaded = threading.Barrier(2)
        overlap = threading.Event()

        def kernelcheck(mode, selection, log):
            if selection == ["--checks"]:
                return {"startup": "PASS"}
            option, name = selection
            self.assertEqual(option, "--programs")
            if name.startswith("threads_"):
                try:
                    threaded.wait(timeout=1)
                except threading.BrokenBarrierError:
                    pass
                else:
                    overlap.set()
            else:
                ordinary.wait(timeout=5)
            return {name: "PASS"}

        with tempfile.TemporaryDirectory() as directory, contextlib.redirect_stdout(io.StringIO()):
            scratch = Path(directory)
            with patch.dict(run_targets.__globals__, kernel_programs=lambda: names, kernelcheck=kernelcheck,
                            KERNEL_SHARD=1, HISTORY=scratch / "history.json"):
                target = ("on", scratch / "out", scratch / "work", ["kernel"], lambda *_: True)
                self.assertFalse(run_targets([target], runs=1, jobs=4))
            self.assertEqual((scratch / "out/kernel.tsv").read_text().splitlines(),
                             [f"{name}\tPASS" for name in sorted([*names, "startup"])])
        self.assertFalse(overlap.is_set(), "two threads_ kernel units ran at once")
