"""One pinned comparison per invocation, all children inherit the CPU mask."""
import json
import subprocess
import sys
from contextlib import ExitStack
from pathlib import Path


def ask(worker, arm, reps):
    worker.stdin.write(json.dumps([arm, reps]) + "\n")
    worker.stdin.flush()
    return json.loads(worker.stdout.readline())


def measure(n, fixture, phase):
    root = Path("build/pandas-fusion")
    exes = {"modern": sys.executable}
    arms = {"on": "modern", "off": "modern", "stock": "modern"}
    if fixture == "affine":
        for key in ("pp39", "cp39"):
            exes[key] = str(root / key / "bin/python")
            arms[key] = key
    reps = 160 if n == 32768 else 4
    with ExitStack() as stack:
        workers, versions = {}, {}
        for key, python in exes.items():
            worker = subprocess.Popen([python, "experiment/worker.py", str(n), fixture],
                                      stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
            stack.enter_context(worker)
            stack.callback(worker.stdin.close)
            workers[key] = worker
            versions[key] = json.loads(worker.stdout.readline())
        samples = []
        order = list(arms)
        for arm in order:
            ask(workers[arms[arm]], arm, reps)
        for round_no in range(10):
            shift = (round_no + phase) % len(arms)
            rotated = order[shift:] + order[:shift]
            if (round_no + phase) % 2:
                rotated.reverse()
            row = {}
            for arm in rotated:
                row[arm] = ask(workers[arms[arm]], arm, reps)
            assert len({r["digest"] for r in row.values()}) == 1
            samples.append(row)
        print(json.dumps(dict(n=n, expr=fixture, calls=reps, versions=versions,
                              rounds=samples), indent=2))


if __name__ == "__main__":
    measure(int(sys.argv[1]), sys.argv[2], int(sys.argv[3]))
