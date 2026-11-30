---
id: luc-m6tn
status: open
deps: [luc-u890]
links: []
created: 2026-11-30T06:10:07Z
type: task
priority: 1
parent: luc-dpqt
tags: [jit, perf, apps]
---
# jit: IR-transparent core ops and allocation sinking for real web/app workloads

Generalize allocation sinking (virtual instances, dicts, lists, tuples, bound methods, slices, generators, in-trace caught exceptions) so short-lived temporaries avoid mimalloc unless they escape or deopt, and expand IR-transparent lowering for the hottest core ops (dict, list, str, tuple, set, struct, _json, re, itertools, descriptors) while leaving cold paths in stock CPython C.

## Acceptance Criteria

Paired pinned-core benchmarks show >= 4x over stock 3.15.2t on Django/Jinja2/Mako templates and >= 2x geomean speedup on pyperformance application workloads with exact output parity.

