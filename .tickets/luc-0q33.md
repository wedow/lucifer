---
id: luc-0q33
status: closed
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

## Results (2026-11-30) — Verdict: NO-GO

Built directly on upstream CPython 3.15.2t (identical `--disable-gil --enable-optimizations=no --without-ensurepip CC=cc CFLAGS="-O2 -g"` configure/flags as stock control; GIL disabled; unit tests and `tools/bench/web/bench check` passed with exact transcript parity).

### Prototype Mechanisms Tested
- QSBR-deferred reclamation of plain mortal objects without custom finalizers (`dict`, `list`, `tuple`, `str`, `int`, `float`, plain instances) when freed from cross-thread shared refcount paths.
- One-way promotion of read-mostly cross-thread shared objects to QSBR-protected deferred-RC reads in specialized interpreter paths (`try_incref_failures = 0`, `EvalFrameDefault` LOCK cycles cut from 0.81% to 0.34%).

### Paired Measurements (`tools/bench/web/app.py` + `mix.lua`, 3 Fresh Interleaved Servers)

| Configuration | Stock 3.15.2t | KT2 (QSBR Deferred-RC) | Delta |
|---|---|---|---|
| 1 CPU | `2,698.5 req/s` | `2,679.4 req/s` | `-0.71%` |
| 8 CPUs (4P+4HT) | `10,125.0 req/s` (`3.75x`) | `9,974.7 req/s` (`3.72x`) | `-1.48%` (ins/req `-1.0%`, LLC-miss/req flat `961`) |
| 8 CPUs + `gc.set_threshold(500000, 10, 10)` | `10,952.9 req/s` (`4.06x`, `+8.2%`, LLC-miss `-13.7%`) | `10,120.3 req/s` | `-7.6%` vs stock |

### Root-Cause Attribution (`perf` on Stock 3.15.2t 8-CPU Flask)
Cross-thread refcounting is **not** the scaling bottleneck in CPython 3.15.2t:
- Total cross-thread RC overhead on 8-CPU Flask is only **1.76%** of CPU cycles (`_Py_DecRefShared` 1.25%, `_Py_TryIncrefCompareStackRef` 0.42%, `_Py_brc_queue_object` 0.09%); `EvalFrameDefault` LOCKs are only 0.81%. CPython 3.15t's biased refcounting, per-thread dict/type refcounting, and immortalization already neutralized shared-object RC contention.
- Deferring reclamation via QSBR enlarges the live heap and degrades cache locality, turning a -1.0% instruction reduction into a -1.48% (default GC) to -7.6% (tuned GC) wall-time regression.
- The true 8-CPU Flask bottlenecks are:
  1. **STW GC pauses**: 10.9% of wall time (1,199 ms across 81 pauses in 11 s; raising GC threshold alone gave +8.2% throughput and -13.7% LLC misses/req).
  2. **Application `Store.lock` contention**: 98.4% contended, 12.4% hold utilization, 6.01 ms mean wait.
  3. **Single-thread interpreter + allocator cost**: `EvalFrameDefault` 23.64%, mimalloc 6.34%, frame push/clear 3.49%, dict/type lookup 4.34% (directly attacked by KT1's trace-tree JIT, which also shortens lock hold times).
  4. **4P+4HT SMT IPC drop**: `0.829 -> 0.570` (-31%), capping realistic hardware scaling near ~5.5x on 4 physical cores.

### Assessment
- **NO-GO.** Drop QSBR deferred-RC / immutable promotion from the architecture. Rely on CPython 3.15.2t's existing biased + per-thread RC, and focus multicore web performance on trace-tree JIT speedup (reducing per-request CPU and lock-hold duration), trace allocation sinking, and GC pause reduction.

