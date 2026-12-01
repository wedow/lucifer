---
id: luc-oagh
status: open
deps: []
links: []
created: 2026-12-01T10:15:44Z
type: bug
priority: 1
parent: luc-dllt
tags: [jit, tools]
---
# jit: tracing or monitoring turned on while a trace runs is not observed

Kernel programs that enable sys.settrace or sys.monitoring part-way through a loop see different events with the JIT. Default mode: trace_midloop_inlined_loop ([2, 3] vs [3]), entry_tools_midcall (generator rows lack ('line','t_gen',1)). With -X lucifer_jit=always also: trace_midloop (lines 602 vs 502), tools_toggle_points (('line', 2), 3001 vs 3000), branch_not_taken_midloop (100 147 vs 100 144). All pass with the JIT off.

## Acceptance Criteria

The five programs pass in the plain, jit and jit-deopt lanes.


## Notes

**2026-12-01T12:23:29Z**

2026-12-01: Lib/test test_sys_settrace has 19 failures under -X lucifer_jit=always ('events did not match', e.g. test_11_tightloop).
