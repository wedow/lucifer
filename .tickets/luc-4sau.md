---
id: luc-4sau
status: closed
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

**2026-12-02T17:15:49Z**

2026-12-02, fixed on branch luc-4sau. A callee that is not a constant of the trace is now guarded by type, code object (pinned) and globals, and its defaults (func_defaults non-NULL, length guarded, items loaded), keyword defaults (dict lookup per name), closure and, for a bound method, im_func and im_self are loaded from it at run time. Snapshots no longer pin such a function (deoptimization takes it from the live value, which liveness records first), so captured objects are finalized when stock does. Constant callees keep their folds; their keyword-defaults dict is now watched. Same address keying fixed in two more folds: a dict store keyed by a short-lived string (the key is now held) and getattr(func, name, default) (folded only for a held function, name and default). Test: tests/kernel/jit_short_lived_callees.py, red on the base in plain, jit and jit-deopt, green in all four lanes. The ticket program matched stock 20 of 20 runs in default, always and deopt:7; closure_late_binding passed difftest 8 of 8 in always mode. Instructions (default mode, median of 3): repro inner loop over 1000 stored lambdas x 3000 4.46e9 -> 0.64e9; the ticket program x 300000 6.81e9 -> 6.45e9.

**2026-12-02T17:46:34Z**

2026-12-02: landed. Open point for the next full floor: the getattr fold on a function now applies only when the function, name and default are trace constants, so a template filter function that is not a trace constant loses it; the Django section of the unit gate is skipped on the test host, so its speed has not been checked.
