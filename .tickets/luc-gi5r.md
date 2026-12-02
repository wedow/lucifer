---
id: luc-gi5r
status: closed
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

**2026-12-02T17:46:04Z**

Cause: the hang in threads_entry_pending was its last case, an exception sent with PyThreadState_SetAsyncExc to a thread looping over a recursive call. While the recorder made that call for real, the exception was raised inside it and the recorder cleared it and aborted, so the interpreter re-ran the call and the exception was lost; the thread spun forever. That was fixed by 447986b3 (luc-pg9b: a raising call's exception goes to the interpreter). A binary built before it hung twice in the jit lane; on master the test passes 10 of 10 in jit and jit-deopt. Compiled loops already polled: every recorded JUMP_BACKWARD emits IR_GUARD_EVAL_BREAKER (load tstate, compare eval_breaker with 0, branch), and its exit resumes at the JUMP_BACKWARD, whose _CHECK_PERIODIC services the request with upstream's semantics. Every root trace and bridge closes through a back-edge, so every path reaches the check within one iteration; an inner loop called out of line runs its own trace with its own check. Measured: a thread in a call-free compiled loop does not delay gc.collect() or sys._current_frames(). What was wrong: a poll exit counted like a failed guard, so every 16 requests recorded a bridge at the back-edge (400 collections grew a 24-deep chain of 2-guard bridges), each recorded while the request waited. Built: a poll exit returns to the interpreter without counting or recording a bridge. New kernel programs jit_loop_signal, jit_loop_pending_call, jit_loop_async_exc and jit_loop_stop_the_world (all four lanes) guard signals, pending calls, async exceptions and stop-the-world against a call-free compiled loop; they passed before the change too. Poll cost (instructions:u, median of 3, default mode): 3.0 per iteration on an integer while loop (+0.56%), 3.6 per iteration on a range loop with list.append (+0.79%); unchanged by this change.

**2026-12-02T17:47:15Z**

2026-12-02: landed and closed. Follow-ups split out: luc-z2yp (one global epoch for every watched dict) and luc-fxkg (slowdown after settrace, unverified).
