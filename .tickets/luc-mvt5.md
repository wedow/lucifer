---
id: luc-mvt5
status: open
deps: [luc-b7is, luc-0ikm]
links: []
created: 2026-11-30T06:10:07Z
type: task
priority: 0
parent: luc-dpqt
tags: [jit, perf, backend]
---
# jit: beat PyPy on AWFY compute (<= 0.9x PyPy on Richards and numeric loops)

Close the remaining 11.6% Richards gap (218.8 ms vs PyPy 195.9 ms) and accelerate numeric AWFY benchmarks past PyPy: add loop-invariant preamble hoisting (hoist invariant root slots like self, type/inline-valid guards, and constants out of IR_LOOP_HEADER), upgrade register allocation (live-range splitting and fewer bridge spills across more registers), eliminate redundant NULL+tag checks on inline loads, and add unboxed float64 IR + SSE2/AVX2 x86-64 codegen.

## Acceptance Criteria

Paired pinned-core runs with 95% CIs show awfy.Richards <= 0.95x PyPy and pure-Python AWFY compute geomean <= 1.0x PyPy with exact differential output parity.


## Notes

**2026-12-02T23:00:33Z**

2026-12-02: measured, see luc-dpqt: 10.3 times PyPy on the 14 AWFY programs (12.2 without Richards), against a target of 0.9.
