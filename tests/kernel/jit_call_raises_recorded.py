# A one-argument call of a callable that is not a Python function (a builtin,
# a class, an instance with __call__) raises while the JIT records the loop
# around it. Recording gives up there, and the interpreter must go on with the
# call's operands still on its stack: the handler runs and the loop goes on.
# The import system's bytecode writer has this shape when it walks up the
# parents of a cache directory that does not exist yet (os.stat under
# try/except OSError).
import os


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
    def __call__(self, x):
        if x % 3 == 0:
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


# A directory and its parents that do not exist, walked up as the bytecode
# writer does: every call raises, so the recorded iteration raises too.
missing = os.path.join(os.getcwd(), "no-such-directory")
print(count_dirs([missing] * 2000))
print(count_dirs([missing if i % 2 else os.curdir for i in range(2000)]))
print(sum_ints(["x"] * 2000))
print(sum_ints(["x" if i % 2 else str(i) for i in range(2000)]))
print(sum_checked(2000))
