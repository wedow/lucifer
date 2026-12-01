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


## Notes

**2026-12-01T10:15:44Z**

2026-12-01, first real numbers (master 24f33dae, harness now runs programs; the earlier 964/972 compared two 'Bad magic number' errors). Kernel, 965 checks: jit-off 958, plain 952, jit 945, jit-deopt 907. Differential, 193 programs: always 158 PASS, 34 ERROR, 1 CRASH; deopt 0 run. Causes are split into luc-8tit (segfaults), luc-xt58 (method-descriptor calls), luc-pyda (forced deopt), luc-gi5r (signals), luc-oagh (tracing), luc-oylv (object lifetime), luc-lr41 (unattributed), luc-z8mw (flag validation). The 7 jit-off failures are harness work: luc-bwto.
