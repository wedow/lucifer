---
id: luc-x85y
status: open
deps: []
links: []
created: 2026-11-30T06:10:07Z
type: task
priority: 2
parent: luc-dpqt
tags: [jit, cleanup]
---
# jit: rename internal kt_* symbols to lu_* and audit minimal CPython hook surface

Rename remaining prototype kt_*/KT* internal symbols in jit/ and cpython/ hooks to consistent lu_*/LU* naming, mirror generated_cases.c.h hooks in cpython/Python/bytecodes.c so regen-cases stays in sync, and keep the total diff against upstream CPython 3.15.2 minimal and documented.

## Acceptance Criteria

Zero kt_/KT_ symbols remain; make check-jit-unit and make check-harness pass cleanly; CPython hook diff stays under ~100 lines.


## Notes

**2026-12-01T06:37:35Z**

2026-12-01: the hooks were hand-edited into generated_cases.c.h; moving them into bytecodes.c is in progress on branch hooks-bytecodes.

**2026-12-01T10:15:44Z**

2026-12-01: hooks now live in bytecodes.c (febea669) and the docs state the real surface (5f495b4f): eight hand-edited files, about 135 lines, plus six generated. The kt_* rename is what remains.
