"""Trace-tree JIT correctness, deoptimization, watcher, and free-threading tests."""
import gc
import hashlib
from pathlib import Path
import sys
import threading

ROOT = Path(__file__).resolve().parents[2]

assert not sys._is_gil_enabled(), "Expected free-threaded build (GIL disabled)"

# A forced exit from a passing loop guard must preserve its condition.
def factorial_loop(n):
    r = 1
    i = 2
    while i <= n:
        r *= i
        i += 1
    return r

product = factorial_loop(34)
assert product == 295232799039604140847618609643520000000, product

# 1. Basic unboxed integer loop + overflow + negative ints
def sum_loop(n):
    s = 0
    for i in range(n):
        s += i * 3 - 1
    return s

assert sum_loop(1000) == sum(i * 3 - 1 for i in range(1000))

def overflow_test():
    x = 1 << 60
    for i in range(800):
        if i == 600:
            x = x * 1000
        else:
            x = x + 1
    return x

expected_ov = ((1 << 60) + 600) * 1000 + 199
assert overflow_test() == expected_ov, (overflow_test(), expected_ov)

# 2. Inline tagged-int attributes + __dict__ materialization + GC
class Counter:
    def __init__(self, v):
        self.v = v
        self.other = None

def bump_attrs(c, n):
    for i in range(n):
        c.v = c.v + 1
        c.other = i
    return c.v

c = Counter(0)
assert bump_attrs(c, 500) == 500
assert c.v == 500 and c.other == 499
d = c.__dict__
assert d["v"] == 500 and d["other"] == 499
c.extra = "hello"
assert bump_attrs(c, 200) == 700
assert c.v == 700 and c.extra == "hello"
gc.collect()

# 3. Polymorphic dispatch & direct guard-to-bridge transitions
class A:
    def __init__(self, x): self.x = x
    def step(self): self.x += 1; return self.x

class B:
    def __init__(self, x): self.x = x
    def step(self): self.x += 2; return self.x

class C:
    def __init__(self, x): self.x = x
    def step(self): self.x += 3; return self.x

def run_poly(objs, n):
    total = 0
    for i in range(n):
        total += objs[i & 3].step()
    return total

objs = [A(0), B(0), C(0), A(10)]
assert run_poly(objs, 1000) == (31375 + 62750 + 94125 + 33875)

# 4. Mid-trace class monkeypatch & type-watcher deopt
class Mut:
    def __init__(self, x): self.x = x
    def f(self): return self.x + 1

def run_mut():
    m = Mut(0)
    s = 0
    for i in range(800):
        if i == 600:
            Mut.f = lambda self: self.x + 10
        s += m.f()
        m.x = i
    return s

exp_mut, mx = 0, 0
for i in range(800):
    exp_mut += (mx + 10) if i >= 600 else (mx + 1)
    mx = i
assert run_mut() == exp_mut

# 5. Mid-trace exception inside inlined call
def may_raise(x):
    if x == 620:
        raise ValueError("boom")
    return x + 1

def run_exc():
    s = 0
    try:
        for i in range(800):
            s += may_raise(i)
    except ValueError as e:
        return (s, str(e))
    return (s, "none")

assert run_exc() == (sum(range(1, 621)), "boom")

# 6. Multi-threaded free-threaded execution of hot JIT loops
errors = []
def worker(tid):
    try:
        for _ in range(5):
            assert sum_loop(2000) == sum(i * 3 - 1 for i in range(2000))
            lc = Counter(tid)
            assert bump_attrs(lc, 1000) == tid + 1000
            lo = [A(0), B(0), C(0), A(10)]
            assert run_poly(lo, 400) == (
                sum(range(1, 101)) + sum(range(2, 202, 2)) +
                sum(range(3, 303, 3)) + sum(range(11, 111))
            )
    except BaseException as e:
        errors.append(e)

threads = [threading.Thread(target=worker, args=(t,)) for t in range(4)]
for t in threads:
    t.start()
for t in threads:
    t.join()
assert not errors, errors

# 7. Mid-trace global mutation deopt (PyDict_Watch + IR_GUARD_GLOBAL_EPOCH)
_G_SCALE = 3
def run_global_mut():
    global _G_SCALE
    s = 0
    for i in range(800):
        if i == 600:
            _G_SCALE = 7
        s += i * _G_SCALE
    return s

assert run_global_mut() == sum(i * (7 if i >= 600 else 3) for i in range(800))

# 8. Mid-trace function __defaults__ mutation deopt (PyFunction_AddWatcher)
def add_def(x, k=2):
    return x + k

def run_def_mut():
    s = 0
    for i in range(800):
        if i == 600:
            add_def.__defaults__ = (11,)
        s += add_def(i)
    return s

assert run_def_mut() == sum(i + (11 if i >= 600 else 2) for i in range(800))

# 9. Class attribute fallback on unpopulated inline slot (LOAD_ATTR abort safety)
class BaseNode:
    parent = None
    def __init__(self):
        self.val = 1

def check_class_attr(nodes):
    for n in nodes:
        assert n.parent is None
        n.parent = 42

nodes = [BaseNode() for _ in range(700)]
check_class_attr(nodes)
assert all(n.parent == 42 for n in nodes)

# 10. AWFY Richards exact verification
sys.path.insert(0, str(ROOT / "third_party" / "awfy" / "Python"))
import richards
sys.path.pop(0)
r_bench = richards.Richards()
for _ in range(3):
    assert r_bench.benchmark() is True, "Richards verification failed"

# 11. Optional Django template + lazy Promise virtual-generator deopt
django_info = "skipped (django not on PYTHONPATH)"
try:
    import django.conf
    import django
except ImportError:
    pass
else:
    django.conf.settings.configure(TEMPLATES=[{
        "BACKEND": "django.template.backends.django.DjangoTemplates",
    }])
    django.setup()
    from django.template import Context, Template
    from django.utils.functional import lazy
    tmpl = Template(
        "<table>\n{% for row in table %}\n"
        "<tr>{% for col in row %}<td>{{ col|escape }}</td>{% endfor %}</tr>\n"
        "{% endfor %}\n</table>\n    "
    )
    table = [range(100) for _ in range(100)]
    ctx = Context({"table": table})
    out1 = tmpl.render(ctx)
    out2 = tmpl.render(ctx)
    assert out1 == out2
    h = hashlib.sha256(out1.encode()).hexdigest()
    assert h == "d6e44ec011cfe967e0563fbdadfd0325ef6e7d813c8efa9f4f314381ed110c63", h
    lazy_str = lazy(lambda s: s, str)
    mixed_row = list(range(600)) + [lazy_str("<script>&'\"")] + list(range(20))
    out_lazy = tmpl.render(Context({"table": [mixed_row]}))
    assert "&lt;script&gt;&amp;&#x27;&quot;" in out_lazy
    django_info = f"sha256={h[:16]} len={len(out1)}"

print(f"PASS test_jit ({django_info})")
