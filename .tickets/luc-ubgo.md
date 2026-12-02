---
id: luc-ubgo
status: in_progress
deps: []
links: []
created: 2026-12-02T17:26:55Z
type: bug
priority: 1
parent: luc-dllt
tags: [jit, wrong-value]
---
# jit: a guard keeps at most 64 live values and drops the rest silently

add_live in the optimizer's liveness pass stores up to 64 references per guard and ignores any further one. Deoptimization then cannot find the dropped values and rebuilds the frame with zero in their place. Found by reading the code; no repro has been built. Idea: a loop in a function with more than 64 live integer locals (or several inlined frames that add up to it), run with -X lucifer_jit=always -X lucifer_stress=deopt:7 and compared with stock.

## Acceptance Criteria

A test with more than 64 values live across a guard matches stock under forced deopt. No fixed limit remains: the list grows, or the trace is not compiled when its bookkeeping cannot hold the state.


## Notes

**2026-12-02T17:46:34Z**

2026-12-02: in work (coordinator's lane); another session should not start it.
