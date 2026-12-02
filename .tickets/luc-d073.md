---
id: luc-d073
status: open
deps: []
links: []
created: 2026-12-02T17:26:55Z
type: bug
priority: 1
parent: luc-dllt
tags: [jit, wrong-value]
---
# jit: remaining guards keyed on the address of an object the trace does not hold

luc-4sau fixed calls, a dict store key and getattr on a function. The same pattern (a guard compares an address, values read from the object are compiled in, nothing keeps the object alive, so a later object at that address passes) is left in: the two module-identity guards (the module is not held); FOR_ITER over a tuple inside an inlined callee (the tuple is not held, its items are compiled in; holding the tuple fixes it without changing finalization); isinstance / issubclass / hasattr with a class argument (the class is not held, the result is folded); the LOAD_GLOBAL fallback for a non-small int when the dict watcher is unavailable. Also: an inlined callee takes its builtins from the recorded frame, so two functions with the same globals and different __builtins__ share a trace. None has a repro yet; probes with per-call types.ModuleType objects and classes made by type() per call were not red.

## Acceptance Criteria

Each site either holds the object, guards what it read, or stops folding; each has a test or a stated reason why it cannot be reached.

