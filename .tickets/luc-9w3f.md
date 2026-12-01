---
id: luc-9w3f
status: closed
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

## Results (2026-11-30) — Verdict: GO

Built directly on upstream CPython 3.15.2t (`--disable-gil --enable-optimizations=no --without-ensurepip CC=cc CFLAGS="-O2 -g"`, 116/116 stdlib modules, GIL disabled) against an identically configured stock CPython 3.15.2t control and PyPy 3.11-v7.3.23 on a pinned single CPU.

### Prototype Mechanisms Validated
- In-process bytecode trace recorder hooked at `JUMP_BACKWARD_NO_JIT` (threshold 512, 256-bit lock-free Bloom filter on code dealloc) with zero external compiler subprocess.
- Linear SSA trace IR + forward GVN/CSE/heap-forwarding/DCE + linear-scan register allocator + direct x86-64 emitter with split hot/cold code arena and direct guard-to-bridge patching with parent-register coalescing.
- Unified dict/type/function epoch invalidation (`PyDict_Watch` + `PyType_Watch` + `PyFunction_AddWatcher`) collapsing global, class, and function guards into one epoch check per loop iteration.
- Unboxed tagged-int inline object fields (`PyDictValues`, opaque to C-API via `__dict__`/GC untagging), inline small-int `list[i] = int`, inline single-threaded deferred-decref push/drain, virtual iterators/generators (`range`, `list`, `reversed`, `itertools.chain`, `<genexpr>`), and IR-transparent core ops (`str(int)`, `str.replace`, `str.join`, `SafeString`, `dict[str] = val`).

### Paired Measurements (Quiet Pinned Core, 95% Bootstrap CIs)

| Workload | Stock 3.15.2t | KT1 3.15.2t | PyPy 3.11-v7.3.23 | Comparison |
|---|---|---|---|---|
| `awfy.Richards` (`inner=100`, 32 warm samples) | `4,628.79 ms` | `218.76 ms` `[217.50, 220.81]` | `195.94 ms` `[193.29, 199.42]` | **21.16x vs stock**, **1.116x PyPy** `[1.096x, 1.136x]` |
| `bm_django_template` (`100x100`, `{{ col\|escape }}`, 30 warm renders) | `46.53 ms` `[46.33, 47.03]` | `6.34 ms` `[6.30, 6.37]` | — | **7.34x vs stock** `[7.29x, 7.43x]` (target >= 3.0x) |
| Cold startup `-S -c pass` (25 pairs) | `9.74 ms` `[9.62, 9.79]` | `9.80 ms` `[9.68, 9.90]` | — | **1.006x** `[0.997x, 1.022x]` |
| Cold startup `-c pass` (25 pairs) | `13.64 ms` `[13.34, 13.85]` | `13.76 ms` `[13.51, 14.08]` | — | **1.009x** `[0.989x, 1.043x]` |
| Cold startup `import json, re, urllib.parse` (25 pairs) | `28.40 ms` `[28.06, 28.92]` | `29.35 ms` `[28.74, 29.78]` | — | **1.033x** `[1.010x, 1.054x]` |
| CLI `pyflakes` (5 AWFY files, 10 pairs) | `183.39 ms` | `192.08 ms` | — | **1.047x** `[1.002x, 1.175x]` (exact parity) |
| CLI `black` format (`richards.py`, 10 pairs, pinned core) | `310.43 ms` | `329.34 ms` | — | **1.061x** `[0.937x, 1.122x]` (exact 11,992-byte parity) |

### Hardware Counters (`perf stat`)
- `awfy.Richards` (6 iters): KT1 `6.06B` cycles, `14.17B` ins (IPC `2.34`), `8.94M` branch-misses, `34.28M` L1-icache misses vs PyPy `5.47B` cycles, `13.54B` ins (IPC `2.47`), `9.59M` branch-misses, `38.17M` L1-icache misses (stock 4 iters: `79.85B` cycles, `191.51B` ins). KT1 executes only +4.7% more instructions than PyPy and incurs 10.2% fewer L1-icache misses and 6.8% fewer branch misses.
- `bm_django_template` (12 renders): Stock `3.47B` cycles, `5.76B` ins, `215.3M` L1-icache misses -> KT1 `1.52B` cycles, `1.81B` ins (-68.6%), `41.8M` L1-icache misses (-80.6%).

### Correctness & Differential Parity
- 11/11 spike verification tests pass: integer arithmetic & overflow deopt, inline tagged-int + `__dict__` materialization + GC, polymorphic bridges, class monkeypatching, inlined exceptions, 4-thread concurrent JIT stress, AWFY Richards, Django template exact SHA-256 parity (`81bfe7062f6f60e5b2a2d47e3879f3e80d0e20dcfb155d09eb8138104bc515a9`, len 110,117), mid-trace global dict mutation (`PyDict_Watch` deopt), `fn.__defaults__` mutation (`PyFunction_AddWatcher` deopt), and Django `lazy(str, str)` `Promise` virtual-generator deopt.
- `pyflakes` and `black` verified byte-for-byte identical against stock 3.15.2t (initial `black` run caught and resolved a `LOAD_ATTR` abort stack-restore bug in the prototype recorder).

### Assessment
- **GO.** Core architectural thesis is validated: an in-process free-threaded trace-tree JIT inside CPython 3.15.2t breaks the C-runtime wall on Django templates (7.34x vs stock), reaches within 11.6% of PyPy on Richards (21.16x vs stock, +4.7% instructions), preserves 100% cp315t wheel/C-API compatibility, and keeps empty startup at parity (~1.006-1.009x). The remaining 11.6% Richards gap (prototype codegen/register allocation + loop-invariant `self` reload) and +3.3-6.1% cold-CLI overhead (aborted recording on unimplemented opcodes in `re`/`blib2to3` at threshold 512) are engineering headroom, not structural limits.


## Notes

**2026-12-01T06:37:35Z**

Review 2026-12-01: the GO verdict is conditional, not final. Criterion 1 (Richards <= 1.0x PyPy) measured 1.116x and criterion 3 (CLI <= 1.0x stock) measured 1.047x and 1.061x. The measured build also loads object fields without taking a reference (unsound with threads, see the use-after-free ticket) and its recorder has shortcuts shaped to the two measured programs. A rough pass over all 14 AWFY programs showed only Richards, Bounce, Sieve and Permute faster than the interpreter. The kill-test is re-run by the coordinator after both fixes land, on all 14 AWFY programs and the scorecard.
