---
id: luc-oylv
status: open
deps: []
links: []
created: 2026-12-01T10:15:44Z
type: bug
priority: 1
parent: luc-dllt
tags: [jit, lifetime]
---
# jit: objects die later, or not at all, in compiled code

Programs that observe when an object is finalized differ with the JIT. Default mode: jit_namespace_collect_threads (dead 12 of 13 vs 13 of 13), threads_deferred_returns (6 vs 0 left alive), entry_frame_end ('recursion 2 False True' vs '1 True True'; exits 1 with the JIT forced on). With -X lucifer_jit=always also: gen_adopt_closure_release (states alive [2, 3, 4] vs []), jit_namespace_collect (weakref checks print False False from the method rows on). Reference counting is observable Python behaviour: finalizers and weakref callbacks must run at the same point as in the interpreter.

## Acceptance Criteria

The five programs pass in the plain, jit and jit-deopt lanes.

