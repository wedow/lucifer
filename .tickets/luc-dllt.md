---
id: luc-dllt
status: open
deps: []
links: []
created: 2026-11-30T06:10:07Z
type: task
priority: 0
parent: luc-dpqt
tags: [jit, correctness, conformance]
---
# jit: pass tests/kernel and difftest in jit and jit-deopt lanes

Bring tests/kernel (921 binary-level programs) and tests/diff (193 programs) to 100% pass on bin/lucifer across off, on, always (-X lucifer_jit=always), and deopt (-X lucifer_jit=always -X lucifer_stress=deopt:7) against stock CPython 3.15.2t. Fix every recorder abort/stack-restore bug, mid-trace deoptimization mismatch, inline tagged-int boundary bug, and refcount leak uncovered by the corpus.

## Acceptance Criteria

make check-jit-unit, make check-jit (difftest always + deopt), and make check-kernel / make check-kernel-jit pass with zero regressions vs -X lucifer_jit=off.

