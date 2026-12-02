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
