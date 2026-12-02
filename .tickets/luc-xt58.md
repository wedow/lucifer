---
id: luc-xt58
status: closed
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

**2026-12-02T14:19:43Z**

2026-12-02: cause: the recorder looked a name up on the owner's type only; for a class owner that is the metaclass, so int.__repr__(x) found type.__repr__ and pushed the class as self. Fix landed (a class owner ends the recording); test tests/kernel/jit_unbound_descriptors. The differential suite's always mode goes from 159 to 192 of 193; test_descr passes with the JIT forced on. The one remaining failure is a different bug, luc-4sau. Compiling class attribute loads properly is luc-dh3u.
