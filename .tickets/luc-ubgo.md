---
id: luc-ubgo
status: closed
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

**2026-12-02T18:18:37Z**

Cause: the optimizer kept at most 64 live values per guard and silently ignored the rest, so an exit rebuilt the dropped locals as unbound. Reproduced with 64 or more int locals live across a loop's guards (UnboundLocalError on the 64th local in the jit lane, wrong values under forced deopt). Fix: a guard's live list grows on demand (one entry per IR ref, so never more than the trace's IR); the exit buffer is per thread and sized by the IR limit; bridge-side tables (parallel moves, exit-value lookup, recorder live map) are sized to match, and the bridge parallel move no longer drops moves past 64. Deopt now releases the root frame's old values after reading every exit value, since a release can run Python code that enters compiled code on the same thread. Test: tests/kernel/jit_wide_live.py.

**2026-12-02T18:46:00Z**

Review follow-up: the per-thread exit buffer is no longer static TLS (it took 33 KB from every thread's stack). It is a heap block made the first time a thread enters compiled code, reached through one accessor (kt_thread_exit_vals) over one pthread key whose destructor frees it when the thread exits; if it cannot be made, compiled code is not entered. Static TLS is unchanged from master. Materialising a virtual list iterator now calls the list's own tp_iter, so undoing an exit runs no Python code before its last read of the buffer; the root frame's old values are released after that read. The test gained a loop whose released object has a __del__ that runs compiled code of its own.
