---
id: luc-wdta
status: open
deps: []
links: []
created: 2026-11-29T22:17:39Z
type: task
priority: 1
parent: luc-dpqt
tags: [bench, scorecard]
---
# Scorecard Card 5: measure pathological retirement thrashing instead of banning lazy compilation

Card 5 currently fails any program with >= 1 build/compile event after 3 pyperf warmup values, causing even PyPy to fail 76/107 programs. This conflates healthy lazy discovery of cold paths with pathological deopt-retire-rebuild thrashing of the same code unit. Also expand multicore scalability coverage beyond single-lock Flask.

## Acceptance Criteria

Card 5 distinguishes repeated retire/rebuild churn on the same code/trace from first-time lazy compilation, passes on PyPy's healthy programs, and catches real thrashing bugs like the original Flask foreign-field loop.


## Notes

**2026-12-01T22:36:05Z**

2026-12-01: the trace JIT keeps no event log (KT_DEBUG only prints to stderr), so the scorecard can no longer count Lucifer's compiles and retirements after warm-up. Card 5 now reports 'Lucifer not measured' and still collects PyPy's counters. Measuring Lucifer here needs counters exposed by the JIT itself (traces compiled, bridges attached, traces invalidated, compile time), readable from Python without an environment switch.
