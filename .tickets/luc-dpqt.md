---
id: luc-dpqt
status: open
deps: []
links: []
created: 2026-11-29T22:17:39Z
type: epic
priority: 0
tags: [design, jit, architecture, rethink]
---
# Architecture rethink: CPython 3.15t base + free-threaded trace-tree JIT

First-principles rethink replacing the parked November 2026 handoff recommendation.

Diagnosis from the 2026-11-28 scorecard:
- PyPy on 1 CPU (8,490 req/s, 0.39M ins/req) already matches stock CPython 3.14t on 8 CPUs (8,502 req/s, 1.52M ins/req) and beats stock 4-7x on Django/held-out Python. PyPy fails only because of its GIL, slow CLI/startup, and broken 3.14/3.15 wheel compatibility.
- Stock CPython 3.14t/3.15t already wins CLI/startup (1.0x), ecosystem/wheel compatibility (100%), and multicore scaling (3.9x on 8-CPU Flask).
- Lucifer v1 loses on CLI (3.87x), startup (2.47x), Flask (0.27x 1-CPU, 0.40x 8-CPU), web apps (2.21x), and Card 4 stdlib C modules (2.17x) due to four structural issues: (1) Python-written builtins/stdlib causing 82-90% of cold bytecodes, (2) maintaining a clean-room CPython clone (~240k lines, 475 stubs, 76.9% Lib/test) with no heap freedom, (3) a method/CFG JIT that blows up code size on deep dynamic call chains and thrashes on deopt/retire, and (4) refcount/ownership traffic on cross-thread reads.

Flaws in the parked handoff recommendation (docs/research/2026-11-rethink/HANDOFF.md):
1. Retargeting Lucifer's custom runtime to 3.15t + owning NumPy/pandas/SciPy (98k-295k lines) does not address Cards 1, 2, 3, or stdlib-dominated Card 4.
2. Only 6/200 top PyPI packages ship abi3t; one non-abi3t wheel disables an abi3t-only heap model, and abi3t still mandates non-moving PyObject* addresses and refcounting.
3. region-spike dismissed region compilation based on a 600-line GCC-shellout prototype lacking OSR, mid-function deopt, and polymorphism.
4. native-poc binary lifting addresses ~2.8% of pyperformance cycles (valuable later, not the primary engine).

Proposed direction (gated on two falsifiable kill-tests):
1. Rebase directly onto upstream CPython 3.15.2t (deleting ~240k lines of custom C-API, interpreter, compiler glue, and Python-written kernel/stdlib clones; keeping all kernel/difftest/fuzzdiff/floor/scorecard harnesses).
2. Build a free-threaded trace-tree JIT (linear hot paths across calls/descriptors/generators, allocation sinking, side-exit bridges to Tier 1) as the sole optimizing tier.
3. Make the ~40 hottest core operations (dict, list, str, getattr, int/float, struct, _json) dual-compiled / IR-transparent to traces while running native AOT C when cold.
4. Break the free-threaded refcount and heap-boxing ceilings without breaking cp315t ABI:
   - QSBR-protected zero-refcount borrowed trace reads + one-way immutable promotion for read-mostly shared objects.
   - Unboxed inline instance fields (PyDictValues is already opaque) + adaptive unboxed list storage strategies with 1-bit in-place lazy materialization when crossing into third-party .so extensions.
   - Phase 2: persistent cross-process trace cache (to beat stock on CLI) and thread-local slab arena for allocation-heavy workloads.

## Acceptance Criteria

Both kill-tests executed with paired 95% confidence intervals and instruction/cycle attribution; clear go/no-go decision recorded before any teardown of the existing runtime.

## Kill-Test Verdicts & Revised Direction (2026-11-30)

- **Kill-Test 1 (`luc-9w3f`, trace-tree JIT on CPython 3.15.2t): GO.**
  - Unmodified `awfy.Richards`: `218.76 ms` vs `4,628.79 ms` stock (**21.16x** faster) and `195.94 ms` PyPy (**1.116x** PyPy; +4.7% instructions, -10.2% L1-icache misses, -6.8% branch misses).
  - Unmodified `bm_django_template` (`100x100`, `{{ col|escape }}`): `6.34 ms` vs `46.53 ms` stock (**7.34x** faster, breaking the C-runtime wall by 2.4x past the 3.0x gate; exact SHA-256 parity).
  - Cold startup parity: `-S -c pass` `1.006x`, `-c pass` `1.009x`; `import json, re, urllib.parse` `1.033x`, `pyflakes` `1.047x`, `black` `1.061x` (all exact output parity; remaining +3-6% CLI overhead is aborted recording on unimplemented opcodes at threshold 512).
  - 11/11 correctness, deopt, watcher-invalidation, and 4-thread stress tests pass; 116/116 stdlib modules pass with GIL disabled.
- **Kill-Test 2 (`luc-0q33`, zero-RC QSBR reads / deferred-RC promotion on 8-CPU Flask): NO-GO.**
  - Cross-thread RC is only **1.76%** of 8-CPU Flask cycles on stock CPython 3.15.2t; QSBR deferred reclamation regressed throughput by `-1.48%` (default GC) and `-7.6%` (tuned GC) by enlarging the live working set.
  - Real 8-CPU Flask bottlenecks are STW GC pauses (10.9% wall time; raising threshold alone gave +8.2% throughput), `Store.lock` contention (98.4% contended), single-thread interpreter/allocator overhead (37.8% combined), and 4P+4HT SMT IPC drop (`0.829 -> 0.570`).
- **Revised Architecture (Simpler):**
  - Proceed with rebasing onto upstream CPython 3.15.2t + in-process free-threaded trace-tree JIT + IR-transparent core ops + unified dict/type/function epoch watchers + unboxed inline fields (`luc-tnmx`), pending owner approval before tearing down the clean-room runtime.
  - Drop QSBR deferred-RC / immutable promotion completely; address multicore web scaling via trace-tree JIT speedup (reducing per-request CPU and lock-hold time), trace allocation sinking, and GC pause/threshold optimization.


## Notes

**2026-12-02T23:00:33Z**

2026-12-02, first speed measurement of this runtime, master c3665916, the 14 AWFY programs, one fresh process per program, each runtime alone on the test host. Stock is 3.15.2t built with the same configure flags as bin/lucifer; PyPy is 3.11 v7.3.23; Go times are the 2026-11-28 scorecard's from the same host.

Geometric mean of time: lucifer 0.82 of stock; lucifer with the JIT off 1.10 of stock; PyPy 0.079 of stock. Lucifer is 10.3 times PyPy and 29.9 times Go. The retired runtime on 2026-11-28 was 3.21 times PyPy and 9.92 times Go, so this one is about three times further away.

Median ms per iteration (stock / lucifer / JIT off / PyPy): Bounce 1433 / 757 / 1698 / 40; CD 2825 / 3335 / 3161 / 257; DeltaBlue 685 / 780 / 768 / 77; Havlak 4372 / 4828 / 4857 / 543; Json 1031 / 1227 / 1144 / 112; List 1170 / 1254 / 1414 / 306; Mandelbrot 1369 / 1446 / 1392 / 52; NBody 2150 / 2178 / 2112 / 76; Permute 2173 / 2665 / 2337 / 179; Queens 1097 / 1228 / 1193 / 95; Richards 4714 / 227 / 5264 / 185; Sieve 2240 / 1615 / 2486 / 127; Storage 2425 / 2549 / 2500 / 286; Towers 1506 / 1752 / 1818 / 237.

Reading: 11 of the 14 programs are slower than stock. Only Bounce, Sieve and Richards are faster, and Richards (21 times faster than stock, 1.2 times PyPy) is one of the two programs the recorder's shortcuts were shaped to (luc-0ikm). Without Richards the mean is 1.02 of stock and 12.2 times PyPy. On CD, Json, Mandelbrot, NBody, Permute and Queens the JIT makes the program slower than the same binary with the JIT off. With the JIT off the hooks alone cost 10 percent against stock. Float loops are not compiled at all (luc-1duu), which is Mandelbrot and NBody.

The project is parked by the owner on this result until after the next usage reset; whether to resume is to be decided from these numbers.
