---
id: luc-r7hb
status: open
deps: [luc-dllt, luc-dw5e]
links: []
created: 2026-11-30T06:10:07Z
type: task
priority: 0
parent: luc-dpqt
tags: [conformance, floor, testing]
---
# conformance: establish CPython 3.15.2t floor baseline and Lib/test + numpy gates

Re-record results/floor/off on CPython 3.15.2t (-X lucifer_jit=off), verify Lib/test and unmodified cp315t numpy test suites against bin/lucifer in off/jit/deopt modes, and refresh results/floor/quick.tsv for the 3.15.2t trace-tree JIT.

## Acceptance Criteria

results/floor/off recorded on CPython 3.15.2t; tools/floor quick passes; Lib/test and numpy pass rates match stock CPython 3.15.2t across off, jit, and deopt.

