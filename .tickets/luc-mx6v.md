---
id: luc-mx6v
status: open
deps: [luc-r7hb, luc-wdta]
links: []
created: 2026-11-30T06:10:07Z
type: task
priority: 1
parent: luc-dpqt
tags: [bench, scorecard]
---
# scorecard: refresh 5-card daily scorecard on CPython 3.15.2t and publish new README baseline

Update tools/scorecard and results/corpus-reference.json for CPython 3.15.2t, land Card 5 churn-vs-lazy fix (luc-wdta), execute the full 5-card scorecard against stock CPython 3.15.2t and PyPy, and refresh the README stats table.

## Acceptance Criteria

Full 5-card scorecard completes with zero harness failures and updated README stats published on master.

