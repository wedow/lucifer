"""Persistent benchmark worker, also runs on Python 3.9."""
import gc
import hashlib
import json
import platform
import sys
import time
from contextlib import nullcontext
from pathlib import Path

import numpy as np
import pandas as pd

from cases import affine
from held_out import standardize


def reply(data):
    print(json.dumps(data), flush=True)


def main():
    n = int(sys.argv[1])
    func = {"affine": affine, "standardize": standardize}[sys.argv[2]]
    pd.set_option("compute.use_numexpr", False)
    s = pd.Series(np.arange(n, dtype="f8"), copy=False, name="v")
    modern = sys.version_info[:2] == (3, 14)
    if modern:
        from fusion import specialize
        before = time.perf_counter_ns()
        plan = specialize(func)
        setup_ns = time.perf_counter_ns() - before
        with plan:
            before = time.perf_counter_ns()
            first = plan.run(s)
            first_ns = time.perf_counter_ns() - before
        del first
        assert sys._is_gil_enabled() is False
    else:
        setup_ns = first_ns = None
    # Give tracing runtimes hot Python dispatch sites even on the large dataset.
    warm = pd.Series(np.arange(32, dtype="f8"), copy=False, name="v")
    for i in range(2400):
        func(warm)
    cpu = next(line.split()[1] for line in Path("/proc/self/status").read_text().splitlines()
               if line.startswith("Cpus_allowed_list:"))
    assert cpu.isdigit(), cpu
    reply(dict(python=platform.python_version(), engine=platform.python_implementation(),
               numpy=np.__version__, pandas=pd.__version__, cpu=cpu,
               plan_ns=setup_ns, first_ns=first_ns))
    for line in sys.stdin:
        arm, reps = json.loads(line)
        ctx = specialize(func, enabled=arm == "on") if arm in ("on", "off") else nullcontext()
        with ctx as plan:
            run = func if plan is None else plan.run
            gc.collect()
            start = time.perf_counter_ns()
            for i in range(reps):
                result = run(s)
                if i + 1 < reps:
                    del result
            elapsed = time.perf_counter_ns() - start
        fused = plan.fused if plan is not None else 0
        assert fused == (reps if arm == "on" and func is affine else 0)
        digest = hashlib.blake2b(memoryview(result._values), digest_size=16).hexdigest()
        assert result.name == s.name and result.dtype == s.dtype and result.index.equals(s.index)
        del result
        reply(dict(ns=elapsed/reps, digest=digest, fused=fused))


if __name__ == "__main__":
    main()
