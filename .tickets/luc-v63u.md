---
id: luc-v63u
status: open
deps: [luc-mvt5]
links: []
created: 2026-11-30T06:10:07Z
type: task
priority: 2
parent: luc-dpqt
tags: [jit, aarch64]
---
# jit: aarch64 backend for trace-tree JIT

Implement jit/lu_emit_arm64.c mirroring jit/lu_emit_x64.c (split hot/cold arena, direct guard-to-bridge patching, inline tagged-int ops, mid-trace deoptimization) once the x86-64 trace IR stabilizes.

## Acceptance Criteria

bin/lucifer builds and passes make check-jit-unit (off/on/always/deopt:7) and kernel/difftest suites on Linux aarch64.

