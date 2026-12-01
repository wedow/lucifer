---
id: luc-dw5e
status: open
deps: []
links: []
created: 2026-12-01T06:37:35Z
type: task
priority: 0
parent: luc-dpqt
tags: [gates, harness]
---
# conformance: retarget every harness in tools/ from CPython 3.14.10 to 3.15.2t

The rebase left most harnesses pinned to 3.14.10 and to flags of the retired runtime, so the gates named in AGENTS.md cannot run. Order: oracle build, differential suite and kernel harness first; then Lib/test, fuzzdiff and the floor baseline (luc-r7hb); then numpy, free-threading corpus, PyPI corpus and the benchmark and scorecard tools.

## Acceptance Criteria

From a clean checkout every gate in AGENTS.md runs and reports real results against a stock 3.15.2t oracle. No harness names 3.14 or a removed -X option.


## Notes

**2026-12-01T10:15:44Z**

2026-12-01: round 1 landed (5c02c645 oracle tools, 222eb867 differential suite, 24f33dae kernel harness). Round 2 in progress on branch luc-dw5e-floor: tools/floor, tools/libtest, tools/fuzzdiff and the off baseline. Still pinned to 3.14: numpytest, ftcorpus, pypi, bench, scorecard, scorecard-gates, validation/skip-audit, readme/stats.

**2026-12-01T15:48:50Z**

2026-12-01: round 2 landed (cfa81e7d Lib/test harness, 04ddf34e fuzz harness, 87cad93c floor, 6ab0d91c off baseline and quick slice). tools/floor quick runs end to end in off, on, jit and deopt. Round 3: numpytest, ftcorpus, pypi; then bench, scorecard, scorecard-gates, validation/skip-audit, readme/stats and results/corpus-reference.json.

**2026-12-01T20:46:56Z**

2026-12-01: round 3 landed (f4b15e85 numpy, 2fefa9ac PyPI corpus, 354d690b free-threading corpus, cb7e89b8 off baselines). What is left of the package corpora is luc-vhc8. Still pinned to 3.14: tools/bench, tools/scorecard, tools/scorecard-gates and tests/harness/test_scorecard_gates.py, tools/validation/skip-audit, tools/readme/stats, results/corpus-reference.json.
