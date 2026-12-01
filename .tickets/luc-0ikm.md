---
id: luc-0ikm
status: open
deps: []
links: []
created: 2026-12-01T06:37:35Z
type: task
priority: 0
parent: luc-dpqt
tags: [jit, recorder]
---
# jit: replace recorder shortcuts shaped to the kill-test programs with general mechanisms

jit/lu_record.c special-cases shapes taken from the two kill-test programs: any/all matched by C function name (wrong for any other C function with that name), IR_MARK_SAFE_STR for a str-subclass constructor, single-element chain and generator shapes, a one-extra-positional *args case. Program-targeted work is not allowed: a program may reveal a mechanism, the mechanism must be general.

## Acceptance Criteria

No recorder path keys on a function name string or on a shape that only one program produces. Builtins are recognised by identity. Each removed shortcut is either replaced by a general mechanism with tests on programs unrelated to the kill-tests, or removed outright.

