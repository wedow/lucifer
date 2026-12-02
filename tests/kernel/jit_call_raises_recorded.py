# A one-argument call of a callable that is not a Python function (a builtin,
# a class, an instance with __call__) raises while the JIT records the loop
# around it, or later in the compiled loop. The call runs once, as in the
# interpreter: its side effects are not repeated, its exception reaches the
# handler (or the caller, with the same traceback), and the loop goes on.
# A __setitem__ that raises is the same case for a subscript store.
# The import system's bytecode writer has this shape when it walks up the
# parents of a cache directory that does not exist yet (os.stat under
# try/except OSError).
import os
import traceback


def is_dir(path):
    try:
        st = os.stat(path)
    except OSError:
        return False
    return (st.st_mode & 0o170000) == 0o040000


def as_int(text):
    try:
        return int(text)
    except ValueError:
        return -1


class Check:
    def __init__(self):
        self.calls = 0

    def __call__(self, x):
        self.calls += 1
        if x % 3 == 0:
            raise KeyError(x)
        return x


class Bump:
    def __init__(self, every):
        self.calls = 0
        self.every = every

    def __call__(self, x):
        self.calls += 1
        if x % self.every == 0:
            raise KeyError(x)
        return x


check = Check()


def checked(x):
    try:
        return check(x)
    except KeyError:
        return 0


def count_dirs(paths):
    dirs = 0
    for path in paths:
        if is_dir(path):
            dirs += 1
    return dirs


def sum_ints(texts):
    total = 0
    for text in texts:
        total += as_int(text)
    return total


def sum_checked(n):
    total = 0
    for i in range(n):
        total += checked(i)
    return total


def bumped(bump, xs):
    total = 0
    for x in xs:
        try:
            total += bump(x)
        except KeyError:
            total -= 1
    return total, bump.calls


class Store:
    def __init__(self, every):
        self.calls = 0
        self.every = every

    def __setitem__(self, key, value):
        self.calls += 1
        if key % self.every == 0:
            raise IndexError(key)


def stored(store, xs):
    total = 0
    for x in xs:
        try:
            store[x] = x
            total += 1
        except IndexError:
            total -= 1
    return total, store.calls


def stats(paths):
    n = 0
    for path in paths:
        try:
            os.stat(path)
            n += 1
        except OSError:
            n -= 1
    return n


def inner(bump, x):
    return bump(x)


def outer(bump, xs):
    total = 0
    for x in xs:
        total += inner(bump, x)
    return total


def escaped(bump, xs):
    try:
        outer(bump, xs)
    except KeyError as e:
        frames = traceback.extract_tb(e.__traceback__)
        return e.args, bump.calls, [(fr.name, fr.lineno) for fr in frames]


def converted(texts, rounds):
    it = iter(texts)
    got = []
    for _ in rounds:
        try:
            got.append(int(next(it)))
        except ValueError:
            got.append(None)
    return got, next(it, "end")


# A directory and its parents that do not exist, walked up as the bytecode
# writer does: every call raises, so the recorded iteration raises too.
missing = os.path.join(os.getcwd(), "no-such-directory")
print(count_dirs([missing] * 2000))
print(count_dirs([missing if i % 2 else os.curdir for i in range(2000)]))
print(sum_ints(["x"] * 2000))
print(sum_ints(["x" if i % 2 else str(i) for i in range(2000)]))
print(sum_checked(2000), check.calls)
xs = list(range(1, 2001))
print(bumped(Bump(1), xs))
print(bumped(Bump(2), xs))
print(bumped(Bump(1000), list(range(1, 20001))))
print(stored(Store(1), xs), stored(Store(2), xs), stored(Store(700), xs))
print(stats([os.curdir] * 999 + [missing]))
print(escaped(Bump(1500), xs))
texts = [str(i) if i % 3 else "x" for i in range(3000)]
got, rest = converted(texts, texts[:2500])
print(got.count(None), sum(v for v in got if v is not None), got[:7], rest)
