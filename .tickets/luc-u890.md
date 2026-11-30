---
id: luc-u890
status: open
deps: []
links: []
created: 2026-11-30T06:10:07Z
type: task
priority: 0
parent: luc-dpqt
tags: [jit, recorder]
---
# jit: full CPython 3.15 bytecode coverage in trace recorder

Audit CPython 3.15 bytecodes hit in real workloads (pyperformance, Django, Flask, re, black, pyflakes, Lib/test) and add recording + mid-trace deopt snapshot support for remaining hot bytecodes: floats, slices, keyword/default/star calls, closures/freevars, comprehensions, context managers (with), in-trace exception handling, descriptor protocols (property, classmethod, staticmethod, super), and CALL_ALLOC_AND_ENTER_INIT.

## Acceptance Criteria

Recorder abort rate on pyperformance, Django, Flask, pyflakes, and black drops by >80%; every newly supported bytecode has binary-level tests verified in always and deopt:7 modes.

