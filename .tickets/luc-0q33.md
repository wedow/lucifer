---
id: luc-0q33
status: open
deps: []
links: []
created: 2026-11-29T22:17:39Z
type: task
priority: 0
parent: luc-dpqt
tags: [threads, qsbr, flask, spike, kill-test]
---
# Kill-test 2: zero-refcount QSBR reads and immutable promotion on 8-CPU Flask

Validate that QSBR-protected zero-refcount borrowed trace reads and one-way immutable/deferred-RC promotion eliminate cross-thread refcount contention and unlock linear multicore scaling on threaded Flask without breaking cp315t extension compatibility.

## Design

Prototype directly on CPython 3.15.2t (in an isolated scratch build):
- Extend CPython 3.15t's existing QSBR reclamation to defer deallocation of plain mortal objects without custom finalizers (dict, list, tuple, str, int, float, plain instances) while traces hold a QSBR read section.
- Promote read-mostly objects accessed across threads (or surviving N cross-thread reads without mutation) to lock-free / zero-atomic borrowed reads (one-way immutable or deferred-RC state, with safe fallback on mutation).
- Combine with trace-tree compiled request paths where available; measure both standalone (on stock 3.15t interpreter/specialized paths) and with compiled trace reads.

## Acceptance Criteria

Measured on Flask Todo app (tools/bench/web/app.py) at 1 CPU and 8 CPUs with wrk and hardware counters:
1. Zero cross-thread try-incref guard exits in compiled traces.
2. >= 6x throughput scaling from 1 CPU to 8 CPUs (or clearly attributed ceiling if app Store lock dominates, with per-request instructions/cycles and cache-miss breakdown).
3. Exact response transcript parity and concurrent state consistency under tools/bench/web/bench check, with GIL verified disabled.

