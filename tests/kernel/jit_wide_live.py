# Loops that keep more than 64 values live across every guard: each of
# many locals changes on every iteration and is read after the loop, so
# leaving compiled code at any guard must rebuild all of them. Plain ints,
# an inlined call that adds a frame of its own, and a branch that a side
# exit compiles on its own. In the last loop, leaving compiled code releases
# an object whose __del__ runs a loop with even more locals, which leaves
# compiled code too, on the same thread, while the first exit is still
# being undone.
# Each result must be the interpreter's.

N_LOCALS = 72


def make(name, init, step, call="", n_locals=N_LOCALS):
    names = [f"v{i}" for i in range(n_locals)]
    lines = [f"def {name}(n):"]
    lines += [f"    {v} = {init.format(i=i)}" for i, v in enumerate(names)]
    lines += ["    i = 0", "    while i < n:"]
    lines += [f"        {v} = {step.format(v=v, i=i)}" for i, v in enumerate(names)]
    if call:
        lines.append(f"        {call}")
    lines += ["        i += 1", f"    return [{', '.join(names)}]"]
    ns = {"helper": helper, "Fin": Fin, "use": use}
    exec("\n".join(lines), ns)
    return ns[name]


def helper(a, b):
    c = a * 3 + b
    return c & 0xFFFF


def use(o, a):
    return (o.k * 3 + a) & 0xFFFF


finalized = [0, 0]


class Fin:
    def __init__(self, k):
        self.k = k

    def __del__(self):
        finalized[0] += 1
        finalized[1] += sum(wider(self.k % 50))


wide_int = make("wide_int", "{i}", "{v} + {i}")
wide_call = make("wide_call", "{i}", "{v} + 1", "v0 = helper(v0, i)")
wide_branch = make("wide_branch", "{i}", "{v} + 1", "if (i & 3) == 0: v0 = i * 7")
wider = make("wider", "{i}", "{v} + {i}", n_locals=100)
wide_fin = make("wide_fin", "{i}", "{v} + 1", "d = Fin(i); v0 = use(d, v0)")

for f in (wide_int, wide_call, wide_branch, wide_fin):
    for n in (10, 1000, 5000):
        print(f.__name__, n, f(n))
print("finalized", finalized)
