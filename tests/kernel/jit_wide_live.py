# Loops that keep more than 64 values live across every guard: each of
# many locals changes on every iteration and is read after the loop, so
# leaving compiled code at any guard must rebuild all of them. Plain ints,
# an inlined call that adds a frame of its own, and a branch that a side
# exit compiles on its own. Each result must be the interpreter's.

N_LOCALS = 72


def make(name, init, step, call=""):
    names = [f"v{i}" for i in range(N_LOCALS)]
    lines = [f"def {name}(n):"]
    lines += [f"    {v} = {init.format(i=i)}" for i, v in enumerate(names)]
    lines += ["    i = 0", "    while i < n:"]
    lines += [f"        {v} = {step.format(v=v, i=i)}" for i, v in enumerate(names)]
    if call:
        lines.append(f"        {call}")
    lines += ["        i += 1", f"    return [{', '.join(names)}]"]
    ns = {"helper": helper}
    exec("\n".join(lines), ns)
    return ns[name]


def helper(a, b):
    c = a * 3 + b
    return c & 0xFFFF


wide_int = make("wide_int", "{i}", "{v} + {i}")
wide_call = make("wide_call", "{i}", "{v} + 1", "v0 = helper(v0, i)")
wide_branch = make("wide_branch", "{i}", "{v} + 1", "if (i & 3) == 0: v0 = i * 7")

for f in (wide_int, wide_call, wide_branch):
    for n in (10, 1000, 5000):
        print(f.__name__, n, f(n))
