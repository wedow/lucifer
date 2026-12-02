---
id: luc-4sau
status: in_progress
deps: []
links: []
created: 2026-12-02T14:19:43Z
type: bug
priority: 0
parent: luc-dllt
tags: [jit, wrong-value]
---
# jit: a default argument read from a cell variable gets another iteration's value

In the default mode and with -X lucifer_jit=always, this prints a wrong list once warm (for example [0, 1, 1, 2, 3], different from run to run) where stock and -X lucifer_jit=off print [0, 1, 2, 3, 4]:

    def f():
        fs = [lambda: i for i in range(5)]
        gs = [lambda i=i: i for i in range(5)]
        return [g() for g in gs]
    for _ in range(300):
        r = f()
    print(r)

The first comprehension makes i a cell of f. Without it (i an ordinary local) the result is right, and calling each lambda at once instead of storing it is right too. So the default of each stored lambda, read from the cell while the second comprehension's loop is compiled, is stale or belongs to another iteration. tests/diff/corpus/closure_late_binding.py is this program: it passes in the differential suite only at the loop count the suite happens to use on some builds, and is the one failure left in its always mode (192 of 193).

## Acceptance Criteria

The program above matches stock in every mode on 20 runs and is a case in tests/jit or tests/kernel. make check-jit reports 193 PASS in always mode.


## Notes

**2026-12-02T14:20:49Z**

2026-12-02: in work on branch luc-4sau (coordinator's lane); another session should not start it.

**2026-12-02T14:41:54Z**

2026-12-02, cause found (the title's guess about the cell is wrong): the cell only makes each lambda short-lived. The call site [g() for g in gs] is recorded with a guard that the callee is the same object as the first lambda, by address, plus its function version, and that lambda's defaults (and closure, keyword defaults, globals) are compiled in as constants. The trace does not keep the lambda alive. On a later call of f the lambda is freed, a new lambda with another default is allocated at the same address, passes the guard (functions made from one code object share a version), and returns the old default. With a version of 0 the address alone decides, so even a function with different code would pass. What should exist: a callee that is not a constant of the trace is guarded by its type, code object (kept alive by the trace) and globals, and its defaults, keyword defaults and closure are loaded from the function object at run time, as the closure-only path already does; nothing read from the object is compiled in unless the trace holds a reference to it. That also lets one trace serve every function made from the same code. A narrower patch (stop folding defaults for such callees) was tried and is not enough: closure and code have the same hole.
