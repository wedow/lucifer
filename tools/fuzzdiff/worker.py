"""Run one upstream generator inside an interpreter.

worker.py DIFFTEST SPEC SEED START STOP OUT

Generates cases [0, STOP) from SEED, as upstream does in one process (some generators keep the
objects behind a case in module state), then runs cases [START, STOP). OUT gets the tally of
dropped generator draws, then a [case, result] JSON line per case, flushed as each finishes.

SPEC is a script with its arguments ("pygrammar_diff --part lexer"), whose `common.main(gen, run)`
call names the generator, or MODULE:GEN:RUN for a script with a main of its own.
"""
import json
import random
import sys
import types


class Captured(Exception):
    pass


class StableNaN(float):
    def __new__(cls, key_hash):
        value = super().__new__(cls, 'nan')
        value._hash = key_hash
        return value

    def __hash__(self):
        return self._hash


def load(difftest, spec):
    sys.path.insert(0, difftest)
    import common
    if ':' in spec:
        module, gen, run = spec.split(':')
        module = __import__(module)
        return getattr(module, gen), getattr(module, run)
    script, *args = spec.split()

    def capture(gen, run, **_):
        raise Captured(gen, run)
    common.main = capture
    path = f'{difftest}/{script}.py'
    sys.argv = [path] + args
    module = sys.modules['__main__'] = types.ModuleType('__main__')  # the script looks itself up
    module.__file__ = path
    try:
        with open(path) as source:
            exec(compile(source.read(), path, 'exec'), module.__dict__)
    except Captured as captured:
        if hasattr(module, 'NANS'):
            # A NaN hashes by address, so set order and pop results over NaN keys follow heap layout.
            # Give a generator's NaNs fixed hashes so the same case compares across interpreters.
            module.NANS[:] = [StableNaN(0x1234 + 0x4444 * i) for i in range(len(module.NANS))]
        return captured.args
    raise SystemExit(f'{script} never called common.main')


def generate(gen, seed, count):
    """`count` cases, and how many draws were dropped: None, or a generator exception.
    Each case draws from its own generator, so a case the target generates differently (some
    generators run the code under test while generating) leaves the cases after it aligned."""
    cases, dropped = [], {'none': 0, 'error': 0}
    for index in range(count):
        rng = random.Random(f'{seed}/{index}')
        case = None
        while case is None:
            try:
                case = gen(rng)
            except Exception:
                dropped['error'] += 1
                if dropped['error'] > count:
                    raise
                continue
            dropped['none'] += case is None
        cases.append(case)
    return cases, dropped


def dumps(value, **options):
    """JSON with no limit on int digits, which some generators set for their own cases."""
    limit = sys.get_int_max_str_digits()
    sys.set_int_max_str_digits(0)
    try:
        return json.dumps(value, **options)
    finally:
        sys.set_int_max_str_digits(limit)


def result(run, case):
    try:
        value = run(case)
    except Exception as error:
        value = {'worker_error': [type(error).__name__, str(error)]}
    try:
        return dumps(value)
    except Exception:
        return json.dumps({'worker_error': ['unencodable', repr(value)[:2000]]})


def encode(case):
    try:
        return dumps(case, default=repr)
    except TypeError:  # a key JSON has no form for
        return json.dumps(repr(case))


def main():
    difftest, spec, seed, start, stop, path = sys.argv[1:]
    gen, run = load(difftest, spec)
    cases, dropped = generate(gen, int(seed), int(stop))
    with open(path, 'w', buffering=1) as out:  # a line at a time, for the runner to read after a crash
        out.write(json.dumps(dropped) + '\n')
        for case in cases[int(start):]:
            out.write(f'[{encode(case)}, {result(run, case)}]\n')


if __name__ == '__main__':
    main()
