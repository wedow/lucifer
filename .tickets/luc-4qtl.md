---
id: luc-4qtl
status: open
deps: []
links: []
created: 2026-12-02T17:57:03Z
type: bug
priority: 0
parent: luc-b7is
tags: [jit, threads, memory]
---
# jit: hold borrowed values across runtime calls; drain only the trace's own deferred references

Stage 3 of the design on luc-b7is. Compiled code keeps object pointers in registers with no reference. A runtime call from the trace (a call of a function that is not inlined, a user __setitem__ or __bool__, any helper that drops a reference and so can run a finalizer) can free such an object on the same thread: c = h.child; f(); c.val with f replacing h.child reads freed memory when f is not inlined. A nested trace entered inside such a call drains the one per-thread deferred buffer and releases the outer trace's values. The root-slot write-back closes the old value at once, so a swap of two locals can release a value before it is stored.

## Acceptance Criteria

Single-threaded tests for each of the three cases match stock in every lane and are red first where the defect is reachable. Before every runtime call that can run arbitrary code, every borrowed value live after it is owned; a trace drains only what it deferred; the write-back defers.

