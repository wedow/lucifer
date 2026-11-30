---
id: luc-1ylp
status: open
deps: [luc-mvt5]
links: []
created: 2026-11-30T06:10:07Z
type: task
priority: 1
parent: luc-dpqt
tags: [jit, perf, unboxed]
---
# jit: unboxed inline float fields and adaptive unboxed list storage strategies

Extend opaque inline PyDictValues fields beyond tagged int64 to unboxed float64 (with safe lazy boxing in dictobject.c and GC), and add homogeneous unboxed int64/float64 list storage strategies with 1-bit lazy in-place materialization at the C-API boundary while preserving 100% cp315t extension compatibility.

## Acceptance Criteria

Numeric OO and list-heavy benchmarks (nbody, spectral_norm, fannkuch, deltablue) measurably drop allocations and cycles; C-API / numpy / Lib/test list and __dict__ tests pass 100% in off, jit, and deopt:7 modes.

