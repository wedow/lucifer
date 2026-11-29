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
# Architecture rethink: CPython 3.15t base + free-threaded trace-tree JIT + zero-RC QSBR/unboxed heap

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

