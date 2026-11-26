"""Measure one complete caller in a pinned, single-threaded CPython process."""

import importlib
import json
import statistics
import struct
import sys
import time

import _engine
import _meter
from specialize import materialized, optimize


def benchmark(which):
    _engine.allow_counter(_meter.tracer)
    ordinary = importlib.import_module(which).calculate
    setup_ns = []
    for _ in range(5):
        start = time.perf_counter_ns()
        fused = optimize(ordinary)
        setup_ns.append(time.perf_counter_ns() - start)
    arms = {
        "ordinary": ordinary,
        "opaque": materialized(ordinary, lifted=False),
        "lifted_boxed": materialized(ordinary, lifted=True),
        "optimized": fused,
        "upper": (importlib.import_module("_other").upper_other if which == "other"
                  else getattr(_engine, "upper_" + which)),
    }
    # Hold all inputs live across every arm. Keep measured values finite.
    pairs = tuple(((i - 28.25) / 7.0, ((i * 37) % 67 - 25) / 9.0) for i in range(64))
    expected = [struct.pack("=d", ordinary(*p)) for p in pairs]
    for name, fn in arms.items():
        if [struct.pack("=d", fn(*p)) for p in pairs] != expected:
            raise RuntimeError(f"{name} differs from the ordinary caller")
        _meter.sample(fn, pairs, 10_000)

    n = 500_000
    rounds = []
    samples = {name: [] for name in arms}
    checksum = None
    # Rotate each arm through every position, then repeat in reverse order.
    orders = []
    for names in (list(arms), list(reversed(arms))):
        orders.extend(names[i:] + names[:i] for i in range(len(names)))
    for order in orders:
        row = {}
        for name in order:
            elapsed, instructions, perf_error, digest = _meter.sample(arms[name], pairs, n)
            if checksum is not None and digest != checksum:
                raise RuntimeError(f"{name} produced a different result sequence")
            checksum = digest
            sample = {
                "ns": elapsed / n,
                "instructions": instructions / n if instructions is not None else None,
                "perf_error": perf_error,
            }
            samples[name].append(sample)
            row[name] = sample
        rounds.append(row)

    summary = {}
    for name, fn in arms.items():
        counts_n = 4096
        floats, tuples, digest = _meter.count(fn, pairs, counts_n)
        if name == "ordinary":
            count_digest = digest
        if digest != count_digest:
            raise RuntimeError(f"{name} changed its results during allocation counting")
        times = [s["ns"] for s in samples[name]]
        instructions = [s["instructions"] for s in samples[name]]
        summary[name] = {
            "ns": statistics.median(times),
            "paired_time_ratio": statistics.median(
                r[name]["ns"] / r["ordinary"]["ns"] for r in rounds
            ),
            "instructions": statistics.median(instructions) if None not in instructions else None,
            "float_creations": floats / counts_n,
            "tuple_creations": tuples / counts_n,
        }

    print(json.dumps({
        "fixture": which,
        "setup_ns": setup_ns,
        "gil_enabled": sys._is_gil_enabled(),
        "specialized": arms["optimized"] is not ordinary,
        "n": n,
        "checksum": f"{checksum:016x}",
        "rounds": rounds,
        "summary": summary,
    }, indent=2))


if __name__ == "__main__":
    if sys.argv[1:] not in (["primary"], ["transfer"], ["other"]):
        sys.exit("usage: measure.py primary|transfer|other")
    benchmark(sys.argv[1])
