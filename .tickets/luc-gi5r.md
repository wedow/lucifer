---
id: luc-gi5r
status: in_progress
deps: []
links: []
created: 2026-12-01T10:15:44Z
type: bug
priority: 0
parent: luc-dllt
tags: [jit, signals]
---
# jit: a compiled loop never services pending signals

tests/kernel/threads_entry_pending times out under -X lucifer_jit=always: KeyboardInterrupt raised from a signal while a compiled loop runs is never delivered, so the loop cannot be interrupted. The oracle prints 'KeyboardInterrupt [<module>, caller, trip]' seven times and exits 0.

## Acceptance Criteria

threads_entry_pending passes in the jit and jit-deopt lanes; a compiled loop observes every request the interpreter's eval breaker carries (signals, pending calls, stop-the-world, async exceptions) within a bounded number of iterations.


## Notes

**2026-12-02T16:29:42Z**

2026-12-02: in work on branch luc-gi5r (coordinator's lane); another session should not start it.
