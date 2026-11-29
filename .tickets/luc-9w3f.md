---
id: luc-9w3f
status: open
deps: []
links: []
created: 2026-11-29T22:17:39Z
type: task
priority: 0
parent: luc-dpqt
tags: [jit, spike, kill-test]
---
# Kill-test 1: in-process trace-tree JIT on CPython 3.15t (Richards and django_template)

Validate that an in-process free-threaded trace-tree JIT hooked directly into CPython 3.15.2t can reach PyPy-class speed on polymorphic OO code and break through CPython's 59% C-runtime wall on real template rendering, without regressing cold CLI/startup.

## Design

Prototype directly on unmodified upstream CPython 3.15.2t (in an isolated scratch build):
- Hook trace recording into CPython Tier-1 bytecode execution (backedge loops and hot call-chain entries) with no external compiler subprocess.
- Linear SSA trace IR with guard snapshots, mid-trace deoptimization back to CPython Tier-1 interpreter frames, and side-exit trace bridges for polymorphic branches.
- Allocation sinking for short-lived temporaries (tuples, dicts, bound methods, frames, instances) materialized only on cold exits or real heap escapes.
- IR-transparent lowering for hot core operations (inline attribute loads/stores, dict lookup, list indexing/append, str operations, int/float unboxed ops) alongside stock native C for cold execution.
- Unboxed inline instance fields (opaque PyDictValues) and in-place unboxed list storage strategies where exercised.

## Acceptance Criteria

Measured on pinned single core with 95% intervals (hyperfine/pyperf) against stock CPython 3.15.2t and PyPy:
1. Unmodified awfy.Richards <= 1.0x PyPy time (matching/beating PyPy on polymorphic OO + call chains).
2. Unmodified django_template >= 3.0x faster than stock CPython 3.15.2t (breaking the 59% C-runtime wall).
3. Cold startup and CLI checks <= 1.0x stock CPython 3.15.2t.
4. Exact differential output parity on all exercised benchmarks plus forced-deopt / mutation tests.

