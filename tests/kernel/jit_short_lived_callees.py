# Calls of functions that live shorter than the compiled code that calls
# them: each new function can take the address of a freed one, so compiled
# code must read defaults, keyword defaults, closures, the bound self and the
# code from the function it is given, not from the one it was compiled with.
# Also functions whose __defaults__, __kwdefaults__ or __code__ change under
# a loop, and finalization of objects such functions capture, which must
# happen when the interpreter's does. Last, two other folds keyed on an
# address: a dict store keyed by a short-lived string, and getattr on a
# short-lived function. Each output line must be the interpreter's.
import types


def check(name, run, expected, rounds=300):
    first_wrong = None
    for _ in range(rounds):
        result = run()
        if first_wrong is None and result != expected:
            first_wrong = result
    print(name, result, first_wrong)


def defaults_from_cells():
    fs = [lambda: i for i in range(5)]  # i is a cell of this frame
    gs = [lambda i=i: i for i in range(5)]
    return [g() for g in gs]


def defaults_from_locals():
    gs = [lambda i=i: i for i in range(5)]
    return [g() for g in gs]


def closure_and_default():
    gs = [lambda d=i: d + i for i in range(5)]  # i is a cell: each sees the last i
    return [g() for g in gs]


def keyword_only_defaults():
    gs = [lambda *, d=i: d for i in range(5)]
    return [g() for g in gs]


def star_call_defaults():
    gs = [lambda i=i: i for i in range(5)]
    return [g(*()) for g in gs]


class Box:
    def __init__(self, v):
        self.v = v


def method_for(i):
    def m(self, d=i):
        return self.v + d
    return m


def bound_methods():
    ms = [types.MethodType(method_for(i), Box(i * 100)) for i in range(5)]
    return [m() for m in ms]


def scale(x, *, factor=2):
    return x * factor


def kwdefaults_in_place():
    kw = scale.__kwdefaults__
    total = 0
    for i in range(2000):
        if i == 1000:
            kw["factor"] = 3
        total += scale(i)
    kw["factor"] = 2
    return total


def pair(a=1, b=2):
    return (a, b)


def reassigned_defaults(fn, through_global):
    fn.__defaults__ = (1, 2)
    out = []
    for j in range(3000):
        if j == 1000:
            fn.__defaults__ = (5, 6)
        if j == 2000:
            fn.__defaults__ = (7,)
        if through_global:
            out.append(pair(0) if j >= 2000 else pair())
        else:
            out.append(fn(0) if j >= 2000 else fn())
    return [out[0], out[999], out[1000], out[1999], out[2000], out[2999]]


def code_a(x=1):
    return x + 1


def code_b(x=1):
    return x * 100


def replaced_code():
    fn = types.FunctionType(code_a.__code__, globals(), "fn", (3,))
    holder = [fn]
    out = []
    for j in range(3000):
        if j == 1500:
            fn.__code__ = code_b.__code__
        out.append(holder[0]())
    return [out[0], out[1499], out[1500], out[2999]]


log = []


class Noisy:
    def __init__(self, n):
        self.n = n

    def __del__(self):
        log.append(-self.n)


def finalization():
    del log[:]
    gs = [lambda o=Noisy(i): o.n for i in range(5)]
    out = [g() for g in gs]
    del gs
    return out, list(log)


D = {"ab": 0, "cd": 0, "ef": 0}


def stored_keys():
    for k in D:
        D[k] = 0
    keys = ["".join(["a", "b"]), "".join(["c", "d"]), "".join(["e", "f"])]
    for i, key in enumerate(keys):
        D[key] = i + 1
    return sorted(D.items())


def tagged(i):
    def g():
        pass
    if i % 2:
        g.flag = i
    return g


def function_attributes():
    gs = [tagged(i) for i in range(5)]
    return [getattr(g, "flag", None) for g in gs]


check("defaults_from_cells", defaults_from_cells, [0, 1, 2, 3, 4])
check("defaults_from_locals", defaults_from_locals, [0, 1, 2, 3, 4])
check("closure_and_default", closure_and_default, [4, 5, 6, 7, 8])
check("keyword_only_defaults", keyword_only_defaults, [0, 1, 2, 3, 4])
check("star_call_defaults", star_call_defaults, [0, 1, 2, 3, 4])
check("bound_methods", bound_methods, [0, 101, 202, 303, 404])
print("kwdefaults_in_place", kwdefaults_in_place(), kwdefaults_in_place())
print("reassigned_defaults global", reassigned_defaults(pair, True))
print("reassigned_defaults local", reassigned_defaults(types.FunctionType(pair.__code__, globals()), False))
print("replaced_code", replaced_code())
check("finalization", finalization, ([0, 1, 2, 3, 4], [-4, -3, -2, -1, 0]))
check("stored_keys", stored_keys, [("ab", 1), ("cd", 2), ("ef", 3)])
check("function_attributes", function_attributes, [None, 1, None, 3, None])
