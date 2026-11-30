---
id: luc-s6m7
status: open
deps: []
links: []
created: 2026-11-30T06:10:07Z
type: task
priority: 0
parent: luc-dpqt
tags: [jit, threads, memory]
---
# jit: free-threaded concurrency, safe trace reclamation, and ft-corpus stress

Harden jit/ for heavy multi-threaded workloads on free-threaded CPython 3.15.2t: replace fixed 16 MB arena and coarse global mutex bottlenecks with scalable multi-slab allocation, QSBR-safe trace/bridge reclamation on code-object dealloc (preventing leaks in dynamic codegen/exec workloads), and race-free concurrent recording and bridge patching.

## Acceptance Criteria

ft-cpython and ft-packages stress suites plus multi-threaded compile/deopt/code-GC stress tests pass in always and deopt:7 modes with zero crashes, data races, or unbounded arena growth.

