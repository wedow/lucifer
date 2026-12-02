# Lucifer Architecture

Lucifer is a free-threaded Python built directly on upstream **CPython 3.15.2t** (`cpython/`, GIL disabled) with an in-process x86-64 **trace-tree JIT** (`cpython/jit/`).

## Why CPython 3.15.2t + Trace-Tree JIT

In November 2026, Lucifer's clean-room Python 3.14t runtime (~240k lines, Python-written builtins/stdlib, method/CFG JIT) was retired after scorecard data and two falsifiable kill-tests (`luc-dpqt`, `luc-9w3f`, `luc-0q33`):

1. **Kill-Test 1 (`luc-9w3f`, GO):** An in-process trace-tree JIT inside unmodified CPython 3.15.2t achieved:
   - `awfy.Richards`: `218.76 ms` vs `4,628.79 ms` stock (**21.16×** faster) and `195.94 ms` PyPy (**1.116×** PyPy, +4.7% instructions, -10.2% L1-icache misses, -6.8% branch misses).
   - `bm_django_template` (`100×100`, `{{ col|escape }}`): `6.34 ms` vs `46.53 ms` stock (**7.34×** faster, -68.6% instructions, exact SHA-256 parity).
   - Cold startup parity: `-S -c pass` `1.006×`, `-c pass` `1.009×` vs stock.
   - 100% CPython 3.15.2t C-API and `cp315t` wheel compatibility (116/116 stdlib modules, GIL disabled).

2. **Kill-Test 2 (`luc-0q33`, NO-GO):** QSBR-deferred refcount reclamation for shared objects on 8-CPU Flask regressed throughput by `-1.48%` (default GC) to `-7.6%` (tuned GC). Hardware profiling showed cross-thread refcounting is only **1.76%** of cycles on CPython 3.15.2t (already neutralized by 3.15t's biased + per-thread dict/type refcounting). The real 8-CPU Flask bottlenecks are STW GC pauses (10.9% wall time), app lock contention, and single-thread interpreter/allocator overhead (37.8%) — all directly attacked by trace-tree JIT execution, allocation sinking, and GC tuning.

## Core Architecture

### 1. Minimal CPython Hook Surface (`cpython/`)
Eight upstream files carry hand-written Lucifer hooks (~135 lines total); six generated files (`generated_cases.c.h`, `executor_cases.c.h`, `test_cases.c.h`, `pycore_opcode_metadata.h`, `pycore_uop_ids.h`, `pycore_uop_metadata.h`) follow from them through `make regen-cases`:
- `Python/bytecodes.c` (`JUMP_BACKWARD_NO_JIT` hot backedge hook + inline tagged-int handling in `LOAD_ATTR_INSTANCE_VALUE` / `STORE_ATTR_INSTANCE_VALUE`).
- `Tools/cases_generator/analyzer.py` (lists the two hook functions as non-escaping).
- `Modules/_testinternalcapi/interpreter.c` (`#include "lu_jit.h"` for the test module's copy of the interpreter).
- `Objects/dictobject.c` (untagging inline tagged-int fields on `__dict__` materialization, `PyObject_GetAttr`, GC traverse/clear, and dealloc).
- `Objects/codeobject.c` (`_kt_jit_code_dealloc` with a 256-bit lock-free Bloom filter for zero-cost cold shutdown).
- `Python/pylifecycle.c` (`_lu_jit_init_config` reading `-X lucifer_jit=...` and `-X lucifer_stress=...`).
- `Python/ceval.c` (`#include "lu_jit.h"`).
- `Makefile.pre.in` (compiles `cpython/jit/lu_*.c` into `Python/lu_*.o` with explicit `lu_jit.h` dependencies).

`cpython/` is the interpreter source directory reported by `sysconfig`. The JIT sources are part of that tree so a copy builds without the rest of the repository.

### 2. Trace-Tree JIT Pipeline (`cpython/jit/`)
- **Recorder (`cpython/jit/lu_record.c`):** Single-steps CPython 3.15 Tier-1 bytecodes along the executed hot path across Python calls, descriptors, generators (`<genexpr>`), and iterators (`range`, `list`, `reversed`, `itertools.chain`), recording linear SSA IR and guard snapshots. Aborts cleanly restore the live Tier-1 frame stack.
- **Optimizer (`cpython/jit/lu_opt.c`):** Forward GVN/CSE, heap load/store forwarding, box/unbox cancellation, redundant guard elimination, constant folding, backward DCE, guard-fact propagation into child bridges, and linear-scan register allocation with parent-register coalescing for bridges.
- **x86-64 Backend & Runtime (`cpython/jit/lu_emit_x64.c`):** Direct machine-code emission into a split hot/cold executable arena (keeping cold slow paths and deopt stubs out of L1 I-cache), direct guard-to-bridge `jcc` patching with parallel register moves, unified epoch invalidation (`PyDict_Watch` + `PyType_Watch` + `PyFunction_AddWatcher`), inline tagged-int object fields, inline small-int list stores, inline per-thread deferred-decref push/drain, and exact mid-trace Tier-1 frame reconstruction on guard failure.
