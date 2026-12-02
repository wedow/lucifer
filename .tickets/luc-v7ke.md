---
id: luc-v7ke
status: open
deps: []
links: []
created: 2026-12-02T14:28:04Z
type: bug
priority: 1
parent: luc-dllt
tags: [jit, wrong-value]
---
# jit: getattr with a default swallows every exception while recording

The recorder's fast path for getattr(obj, name, default) substitutes the default whenever the attribute lookup raises, whatever the exception. Stock substitutes it only for AttributeError: a ValueError from a property or from __getattr__ propagates. Found by reading the recorder during luc-pg9b; the repro has not been run: getattr(obj, 'x', 0) in a hot loop over a list, where x is a property that raises ValueError.

## Acceptance Criteria

A test in tests/kernel or tests/jit shows the ValueError propagating in every lane as on stock, for a property and for __getattr__, on the recorded iteration and on compiled ones.


## Notes

**2026-12-02T17:46:34Z**

2026-12-02: in work (coordinator's lane); another session should not start it.

**2026-12-02T18:00:23Z**

2026-12-02: reproduced on master in the default, forced and forced-deopt modes, narrower than first written: the fast path only covers getattr on a Python function object. Properties and __getattr__ on ordinary objects match stock. A function's lazily evaluated annotations do not: getattr(f, '__annotations__', default) where evaluating the annotations raises ValueError returns the default and skips the evaluation's side effects, where stock propagates the ValueError. No fix yet.

**2026-12-02T23:00:33Z**

2026-12-02: parked; reproduced, no fix started.
