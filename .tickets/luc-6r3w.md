---
id: luc-6r3w
status: open
deps: []
links: []
created: 2026-12-02T14:28:04Z
type: bug
priority: 1
parent: luc-dllt
tags: [jit, wrong-value]
---
# jit: a raise inside a generator being recorded re-runs the step

When an instruction's own operation raises while a loop is being recorded, the exception is now handed to the interpreter so the operation runs once (luc-pg9b). Two recorder sites cannot do that because the frame is the recorder's own: FOR_ITER over a generator whose body is being recorded, and any()/all() over such a generator when truth-testing a yielded value raises. There the error is still cleared and the interpreter runs the step again, so side effects before the raise can happen twice. No repro has been built.

## Acceptance Criteria

A test with a generator whose body has a counted side effect and then raises, consumed by a for loop and by any(), matches stock's count in every lane.

