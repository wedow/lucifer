---
id: luc-b7is
status: in_progress
deps: []
links: []
created: 2026-12-01T06:37:35Z
type: bug
priority: 0
parent: luc-dpqt
tags: [jit, threads, soundness]
---
# jit: use-after-free when another thread replaces a field a trace is reading

Compiled field, list-item and dict-slot loads (IR_LOAD_INLINE_OBJ, IR_LIST_GET, IR_LOAD_DICT_SLOT) borrow the pointer without taking a reference. With the GIL disabled another thread can store to the same location and free the object while the trace still uses it. Reproduced in the default mode: four threads loop reading holder.child.val while three threads assign holder.child = Child(i); the process dumps core with the JIT on and passes with it off.

## Acceptance Criteria

The reader/writer race above is a test in tests/ that fails before the fix and passes in on, always and deopt modes, repeated enough to be reliable. Every load from a location another thread can write holds the value safely for as long as the trace uses it. Richards and the template render are re-measured afterwards by the coordinator; the earlier numbers do not carry over.


## Notes

**2026-12-01T10:15:44Z**

2026-12-01: tests/kernel/threads_iter_exhaust (default mode, every run) and tests/diff/corpus/threads_patch_mid_loop (always mode, some runs) also die with signal 11; they are listed on luc-8tit and may be this bug.

**2026-12-02T17:46:34Z**

2026-12-02: in work (coordinator's lane); another session should not start it.
