---
id: luc-xt58
status: in_progress
deps: []
links: []
created: 2026-12-01T10:15:44Z
type: bug
priority: 0
parent: luc-dllt
tags: [jit, calls]
---
# jit: calling a method descriptor through its type passes the wrong argument count

Once warm under -X lucifer_jit=always, int.__repr__(value) in Lib/json/encoder.py raises TypeError 'expected 0 arguments, got 1'. This is the single cause of all 34 non-passing programs in the differential suite's always mode (tests/diff/generated/seed_31410_0000 to _0031, corpus/container_state_types, corpus/dict_alias_graph): the saved-state file is cut off mid-write. Lib/test test_descr.test_builtin_bases fails the same way ('expected 1 argument, got 2') with the JIT forced on and passes with it off.

## Acceptance Criteria

make check-jit reports 193 PASS in always mode; test_descr passes under -X lucifer_jit=always; a test in tests/jit covers an unbound method-descriptor call with explicit self, for both a no-argument and a one-argument method.


## Notes

**2026-12-02T13:21:20Z**

2026-12-02: in work on branch luc-xt58 (coordinator's lane); another session should not start it.
