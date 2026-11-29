# Object-heavy regions on stock CPython 3.14t

## Summary

- **The prototype missed PyPy speed on all three programs.** All five runtimes passed the unchanged benchmark checks.
- **Richards** took **5,432.8 ms**, **25.02× PyPy** and **64.02× Go**. Stock took 5,169.9 ms.
- **DeltaBlue** took **831.6 ms**, **8.63× PyPy** and **21.45× Go**. Stock took 782.2 ms.
- **Held-out List** took **1,007.2 ms**, **3.04× PyPy** and **39.02× Go**. It used **19.3% less time than stock**.
- Native regions covered **2.66%**, **3.48%** and **86.38%** of executed Python bytecodes, respectively. The held-out traversal transferred. The scheduler and constraint solver still need longer regions across calls and heap updates.

## What ran

The prototype runs on the supplied, unmodified CPython 3.14.10t executable with the GIL disabled. List was selected as the held-out program before implementation. Richards and DeltaBlue were the development programs.

A PEP 669 function-start callback waits for 32 entries to a code object. It takes a sample of the actual positional arguments and lowers connected paths of the original bytecode, recursively entering eligible callees and closing supported backward edges. The frontend propagates values through locals and the evaluation stack and emits C. The system C compiler optimizes it at run time. The running interpreter invokes the C toolchain, loads the resulting shared object and installs a native vectorcall entry on the hot Python function. Compilation, loading and warm-up are charged to each fresh invocation. There is no training run or persistent native cache. [Frontend](region.py) · [Entry and guards](_region.c) · [Generated-code ABI](fast.h)

I chose C emission because it gave the experiment machine code, register allocation and inspectable source while leaving the stock evaluator available at every entry. A preliminary load of the pinned CinderX binary kept the GIL disabled and installed its evaluator. Its compiled-function query returned false for the small caller in that probe. That probe gives no CinderX speed estimate. [Donor probe](donor_probe.py) · [Probe output](build/region-spike/logs/donor.txt)

The default admission rule installs a region containing a lowered call or backedge. After 64 consecutive failed native probes it restores stock vectorcall for that function. A development control also installs eligible leaf functions. A second control runs just the entry monitor. The frontend knows Python operations, ordinary object layout and the exact builtins it supports. The harness driver alone selects benchmark names and sizes.

## Five-runtime comparison

| Program | Runtime | Median best-of-three, ms | Best observed, ms | Median total user instructions, billions |
|---|---|---:|---:|---:|
| Richards | CPython 3.14.10t | 5,169.852 | 5,107.023 | 143.697 |
| Richards | Regional prototype | 5,432.796 | 5,388.597 | 151.178 |
| Richards | PyPy 7.3.23 | 217.172 | 204.056 | 7.002 |
| Richards | Lucifer JIT | 1,093.974 | 1,073.582 | 32.099 |
| Richards | Go 1.27.3 | 84.865 | 78.791 | 2.039 |
| DeltaBlue | CPython 3.14.10t | 782.237 | 763.921 | 21.185 |
| DeltaBlue | Regional prototype | 831.598 | 802.158 | 26.227 |
| DeltaBlue | PyPy 7.3.23 | 96.371 | 93.722 | 4.005 |
| DeltaBlue | Lucifer JIT | 592.379 | 557.308 | 14.831 |
| DeltaBlue | Go 1.27.3 | 38.762 | 37.944 | 1.012 |
| List | CPython 3.14.10t | 1,248.335 | 1,232.512 | 40.981 |
| List | Regional prototype | 1,007.243 | 992.872 | 30.186 |
| List | PyPy 7.3.23 | 331.458 | 323.666 | 7.450 |
| List | Lucifer JIT | 276.422 | 273.146 | 11.249 |
| List | Go 1.27.3 | 25.816 | 25.222 | 0.786 |

All 75 primary processes passed verification, as did both controls on the development comparisons. Across the five paired process minima the prototype/stock time ranges were 1.038–1.064 on Richards, 1.009–1.089 on DeltaBlue and 0.790–0.832 on List. Total instructions changed by +5.2%, +23.8% and −26.3%, respectively. [Richards rounds](build/region-spike/time-Richards-20261126T193607.865470Z/summary.json) · [DeltaBlue rounds](build/region-spike/time-DeltaBlue-20261126T193920.576169Z/summary.json) · [List rounds](build/region-spike/time-List-20261126T194502.269709Z/summary.json)

The Go column uses fresh best-of-three measurements. PLAN2 recorded 72.635 ms for Richards, 32.351 ms for DeltaBlue and 24.264 ms for List with a different steady-window statistic. The supplied Lucifer tree was at `5d463915bdb9`. [Earlier series](../rethink-plan/PLAN2.md) · [Measured binary and harness hashes](build/region-spike/measured-inputs.sha256)

## How much ran natively

| Program | Credited native bytecodes / executed stock bytecodes | Coverage | Successful native entries / stock function starts | Inlined Python calls | Installed / retired functions | Frontend and C compilation, ms |
|---|---:|---:|---:|---:|---:|---:|
| [Richards](build/region-spike/coverage-Richards-3-100.json) | 90,671,488 / 3,410,597,147 | 2.66% | 4.44% | 6,974,592 | 9 / 8 | 527 |
| [DeltaBlue](build/region-spike/coverage-DeltaBlue-3-12000.json) | 12,191,181 / 350,497,109 | 3.48% | 2.90% | 684,576 | 17 / 10 | 1,063 |
| [List](build/region-spike/coverage-List-3-1500.json) | 1,088,456,996 / 1,260,099,347 | 86.38% | 49.32% | 0 | 1 / 0 | 51 |

The numerator comes from one normal three-iteration process per program. All code credited to the native numerator came from the AWFY Python directory. On DeltaBlue, functions that completed *at least one* native entry accounted for 30.68% of stock bytecodes. Counting their entire bodies as compiled would substantially overstate coverage.

On List the generic compiler discovered `is_shorter_than`. Its pointer-walking loop completed all **12,640,468** native entries, with real list nodes, zero inlined Python calls and zero virtual aggregate allocations. In every paired round the frozen compiler used less time than stock. DeltaBlue eliminated real short-lived objects but reached much less of the program. The integer counter recorded 224 non-returned word results on Richards and 456,409 on DeltaBlue, including operations for which CPython can reuse a cached integer. [Held-out counters](build/region-spike/time-List-20261126T194502.269709Z/prototype-stats.json) · [Freeze check](build/region-spike/logs/holdout-freeze-check.txt)

## Where the warm cycles went

| Program | Samples | Dispatch | Attribute/method lookup and stores | Calls | Allocation/free | Refcount | Guards | Other evaluator | Other bridge/generated | Other |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| [Richards](build/region-spike/profile-Richards-20261126T194114.745018Z/categories.json) | 11,088 | 12.63% | 13.88% | 10.28% | 0.01% | 6.81% | 17.40% | 24.96% | 1.07% | 12.96% |
| [DeltaBlue](build/region-spike/profile-DeltaBlue-20261126T194042.501760Z/categories.json) | 1,689 | 8.68% | 14.45% | 9.92% | 2.42% | 13.17% | 11.36% | 19.15% | 0.42% | 20.43% |
| [List](build/region-spike/profile-List-20261126T194548.530461Z/categories.json) | 2,140 | 2.90% | 24.58% | 8.48% | 0.09% | 2.48% | 31.39% | 5.34% | 15.71% | 9.02% |

These are shares of sampled user cycles. Guards include stock specialization checks. Frame clearing and some allocator helpers fall in the residual categories. Richards spent 96.09% of sampled cycles at PCs in the stock executable, 3.62% in the bridge and 0.23% in the generated shared objects. DeltaBlue was 97.28%, 1.96% and 0.06%. The generated-PC share excludes helpers called by generated code.

List shows what changed when a whole hot loop stayed native. Stock executable PCs fell to 41.00%. The bridge accounted for 51.60% and generated code for 7.03%. Its loop calls guarded field-load helpers twice and polls at each backedge. This is a measured reason to expand the field fast path and hoist checks where ownership permits. [Generated held-out loop](build/region-spike/tmp/jit-2wug629o/r0.c)

## Representation and exits

- Field reads check exact type and version, inline values and absence of a materialized instance dictionary. Method guards also check instance shadowing, the resolved function and its code. A function-valued field can supply a different closure of the same code. Global lookups and captured cells use the actual callee.
- Exact compact integers enter machine-word arithmetic with checked overflow. A small tuple can remain a list of compiler values. A private function and its captured cells can remain code plus values across an inlined higher-order call. A unit-step range loop can use a counter and bound. An escaping closure or tuple re-enters stock before allocation. An escaping computed integer takes the stock result representation.
- The bridge borrows real heap references only while it holds CPython's thread-list mutex and has established that a single interpreter thread exists. A call with another thread, a competing observer, an unsupported argument shape, a dead weak dependency or a failed guard takes stock vectorcall. Installation performs the version clear and vectorcall update of the pinned free-threaded implementation under the same exclusion. Native execution takes no Python callbacks while holding that mutex.
- Up to 16 existing inline slots can receive staged writes if both the previous and replacement objects are immortal and stock generic assignment applies. Reads forward a staged value by slot address. Stores publish only at a successful return with a materializable result. A miss discards the journal and replays the original function on its original arguments. This permits a miss after a speculative store without running an application effect twice.
- The compiler caps expansion at 450 visited instructions, four levels of calls and 64 native backedges per invocation. It has one enrollment opportunity per code object. Heap instances, packets, constraint nodes, lists and shared mutable fields use canonical CPython storage. It has no mid-function interpreter continuation, on-stack replacement, shared-heap native execution or general instance allocation elimination.

## Measurement contract

The timed Python command is the unchanged `harness.py NAME 3 INNER` in the vendored AWFY Python directory, as used by Lucifer's `tools/status`. The inner sizes are 100 for Richards, 12,000 for DeltaBlue and 1,500 for List. Every outer iteration runs the port's verification. The driver compares complete stdout to the oracle after replacing microseconds, accepting the Go driver's blank-line difference. Go runs the read-only port compiled into scratch. [Driver](measure.py) · [Go build](build-go.sh)

Each program has five interleaved fresh processes per arm on one assigned CPU. A process contributes the minimum of its three outer iterations. The primary time statistic is the median of those five minima. User-mode retired instructions cover a complete fresh invocation, including all three iterations, startup and compiler subprocesses. In the first prototype process the exit handler also writes counters. Instructions and best-iteration time have different denominators.

The independent stock census counts executed original instruction offsets in optimized AWFY functions, including the Python support classes. The native numerator counts original bytecodes on successful returns, including inlined callees. Failed attempts receive zero credit. The count excludes caches and unobserved prologue/cleanup instructions. The four paths of a closed higher-order loop independently counted 44, 63, 82 and 84 bytecodes in each of the Python event counter, C event counter and successful native region. [Census](coverage.py) · [Calibration](build/region-spike/logs/countcheck.txt)

Cycle attribution uses separate runs with 997 Hz user-cycle sampling during outer iterations two and three. The reducer weights each leaf PC by its event period, resolves DWARF inline frames and uses CPython's generated opcode lines for dispatch and operations. It assigns exclusive categories and retains unresolved cycles. A PC on a dispatch source line is weaker evidence than an isolated measurement of dispatch overhead. [Profile window](profile_window.py) · [Classification rules](profile_reduce.py)

## What the native paths did

Richards exposed the cost of installing an unusable specialization. Before retirement, a single fresh process tried the compiled `run_task` 19,736,968 times and completed it zero times. The median best iteration was **7,542.280 ms** with regional admission, **9,186.986 ms** when eligible leaves also installed and **5,174.671 ms** with the monitor alone. Installing leaves covered 975 million bytecode equivalents, or 28.59% of stock bytecodes, while raising elapsed time. [Original comparison](build/region-spike/time-Richards-20261126T192800.965761Z/summary.json) · [Original counters](build/region-spike/time-Richards-20261126T192800.965761Z/all-stats.json)

The 64-miss rule reduced Richards from **197.342 to 151.178 billion** instructions per process. Eight of nine installed roots retired. Almost all successful work was `mark_waiting`. Its 13 source bytecodes became two guarded field reads, a method guard, a buffered store and result-reference acquisition. Even the second read of the same field survives in the generated C. The scheduler, packets and queue links stayed on the stock heap. Richards recorded zero virtual tuples, closures, cells or range iterators. An inlined call bypasses an interpreter frame, which stock CPython usually creates without allocating a Python frame object. [Generated region](build/region-spike/tmp/jit-_sujlf15/r2.c) · [Disassembly](build/region-spike/Richards-example.asm)

DeltaBlue exercised a different optimization with the same frontend. In `inputs_known` the predicate's code and captured mark pass into an inlined callee, allowing its closure, cell and capture tuple to disappear **11,969 times each**. `Vector.for_each` also kept **35,969 range objects and their iterators** virtual. The plan executor failed all 64 native probes and went back to stock. The constraint graph remained materialized. With the final bridge, installing all eligible leaves took 959.058 ms on DeltaBlue. The monitor-only control took 785.890 ms. [Generated predicate region](build/region-spike/tmp/jit-ml4_eg06/r9.c) · [Disassembly](build/region-spike/DeltaBlue-example.asm)

Six focused programs compare enabled and stock stdout. They cover identity, instance shadowing, class and code replacement, unboxed arithmetic overflow, a changed closure environment, an escaping closure, a write followed by a guard miss, and a reflected Python operator that must run exactly once. They also exercise profiling, a second thread, collection of a temporary class/function/code object, and retirement followed by another receiver change. The mechanism checks require actual native successes. [Fixtures and differential driver](verify.py) · [Final results](build/region-spike/logs/final-check.txt) · [Repeat-miss regression before the fix](build/region-spike/logs/retirement-red.txt)

## What a full compiler would need

| Missing capability | Evidence and next implementation | Estimated additional lines including focused tests |
|---|---|---:|
| Keep the expensive loop and its changing callees in native code | One function-entry sample represents one call shape. Eight of nine Richards roots retired. Add backedge entry, short polymorphic paths, separate fallbacks for uncommon operations and a way to rejoin the hot loop. Base the admission decision on saved work per entry. | 1,500–3,000 |
| Commit effects and recover frames at the right instruction | The 16-slot journal covers existing immortal-to-immortal fields. A queue-link publication, a list resize, a callback or a possible finalizer can end the whole invocation. Add ownership and alias analysis, virtual-object recipes, verified frame snapshots and exits after committed effects. Exercise callbacks and exceptions that must run exactly once. | 3,000–7,000 |
| Make field and method access cheap on the real free-threaded heap | The successful 13-op Richards region still crosses five helper boundaries. Add direct guarded loads and store forwarding, shared-object acquisition with recheck, invalidation on mutation/observation, and safepoints for concurrent callers. | 2,000–5,000 |

These are engineering estimates for the **next object-heavy performance experiment**. The working slice is 604 lines of Python lowering and admission, 698 lines of C entry/guards/replay, 44 lines of ABI and activation, and 264 lines of regression programs and driver. The first estimate allows roughly two to five more frontends of this size. The last allows three to seven bridges. Recovery is the largest new subsystem because the current bridge has just one replay address. The combined **6.5–15k** excludes an unchanged backend and general Python compatibility.

For a production compiler I would budget **20–55k locally changed lines including tests**, with substantially lower confidence. That includes exception and generator paths, invalidation and reclamation across threads/interpreters, observer semantics and code-cache policy beyond these two programs. The prior inventory counted 25,923 C/header/assembly lines in Lucifer's JIT and 99,505 in the CinderX donor. Those codebases set the scale. A decision to migrate would still need measured PyPy parity on both the queue and constraint workloads with correct exits across real heap updates. [Compiler inventories and original estimates](../rethink-plan/PLAN2.md)

This prototype pins private layout assumptions to the oracle patch release. Generated libraries, weak handles, metadata and immutable literals live until process exit. Weak references can be enumerated, compiling can affect GC timing, and the scratch tool reserves a monitoring slot. The fixture results cover the indicated fallbacks. Production observability and shared-heap native execution remain open.

## Reproduction

From the scratch directory, `paths.sh` locates the neighboring source trees and supplied interpreters. `ORACLE`, `PYPY`, `LUCIFER`, `GO_SRC` and `AWFY` can override those defaults. Set `LOCK` to the test host's lock executable and run the commands serially. The combined commands use separate fresh processes for timing, sampling and counting the same input.

```sh
. ./paths.sh
O="ORACLE_T=$ORACLE HOST_PYTHON=<stock python3.14>"
"$LOCK" build -- make -j6 $O go
"$LOCK" build -- make -j6 $O native census
"$LOCK" test --max 15m -- "$ORACLE" verify.py
"$LOCK" core --max 15m -- timeout 14m bash measure.sh time Richards
"$LOCK" core --max 15m -- timeout 14m bash program-diagnostics.sh Richards 100
"$LOCK" core --max 15m -- timeout 14m bash program-comparison.sh DeltaBlue 12000 --ablate
"$LOCK" core --max 15m -- timeout 14m bash program-comparison.sh List 1500
"$LOCK" test --max 15m -- "$ORACLE" countcheck.py
```

The timing driver keeps each invocation's stdout, stderr and perf counters in its printed output directory. Join a census to its matching first prototype process with `bash coverage.sh report NAME 3 INNER TIMING_DIRECTORY/prototype-stats.json`, using an absolute timing-directory path. Generated C and ELF files are retained below the scratch build directory. Their embedded process addresses make them specific to the originating invocation.


The run used **20 serial host jobs** and finished within an hour. The initial Python-only Richards census continued past its requested 15-minute limit and was stopped at about 16 minutes. Its data were discarded. The C callback then counted all three canonical iterations in about 201 seconds of harness time. The tables use the completed censuses. For the original Richards admission experiment, rebuild a separate scratch copy with the archived bridge as `_region.c` and run `measure.sh time Richards --ablate` under the core lease. [Job record](build/region-spike/jobs.tsv) · [Archived bridge](build/region-spike/bridge-before-retirement.c) · [Final compiler hashes](build/region-spike/compiler-freeze.sha256)
