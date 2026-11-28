# One fused pandas Series expression

- **Pass on CPython 3.14t.** The public expression `s * 2.0 + 1.0` ran both upstream Series operators and produced its result in one native loop.
- For 8,388,608 doubles, the median fell from **225.91 to 98.03 ms** with fusion, a **56.6%** reduction against the 20% target.
- Fusion beat unmodified stock pandas/NumPy by **58.1%** in that run and **52.9%** in a fresh-process repeat. It won all 20 paired large-array rounds.
- The complete call created **one ndarray and 67,108,864 data bytes**. Stock created four ndarrays and allocated 134,217,744 data bytes.
- Strided, nullable and escaping cases retained eager semantics. The held-out standardization expression matched stock and triggered zero fused loops.

## Where the hook sits

I chose stock CPython 3.14.10t because it runs the upstream pandas and NumPy binaries. That isolates the public API payoff from Lucifer's extension compatibility. The GIL was disabled after imports. This is a hand-written lowering for a scalar multiply followed by a scalar add. Porting it into Lucifer's JIT remains unverified. [Prior native-call experiment](../native-poc/REPORT.md) · [Lucifer representation and materialization](docs/DESIGN.md#45-jit-representation-freedom)

The registered caller contains the ordinary Python expression. Its bytecode must load the sole argument, multiply by a finite float constant, add another and return directly. The hook declines callers containing a store, call or extra use. Entry guards check an exact Series and RangeIndex, a native aligned contiguous float64 ndarray, simple names, empty attrs, stock Series methods and inactive Python tracing, profiling and monitoring. [Caller](experiment/cases.py) · [Guards and hook](experiment/fusion.py)

Both operators call pandas' alignment, name resolution and result constructor. The hook replaces only the internal `ops.arithmetic_op` binding during the experiment. At multiply it returns a private pandas ExtensionArray holding the source reference and factor. Pandas wraps that record in its ordinary temporary Series. At add the hook recognizes the record, allocates the output ndarray and calls the compiled loop. Pandas wraps the output and finalizes metadata. In the off arm the installed hook delegates both operations. In stock the binding is restored. [Upstream Series](https://github.com/pandas-dev/pandas/blob/v3.1.0/pandas/core/series.py) · [Upstream call site](https://github.com/pandas-dev/pandas/blob/v3.1.0/pandas/core/base.py)

## Public call timings

Median elapsed time per call. One input was 256 KiB, the other 64 MiB. The shared last-level cache was 12 MiB.

| Runtime and path | pandas / NumPy | 32,768 values, µs | 8,388,608 values, ms | Large repeat, ms |
|---|---|---:|---:|---:|
| CPython 3.14.10t, fusion on | 3.1.0 / 2.5.4 | 124.72 | 98.03 | 81.79 |
| CPython 3.14.10t, fusion off | same | 278.58 | 225.91 | 178.27 |
| CPython 3.14.10t, stock | same | 280.18 | 233.85 | 173.78 |
| PyPy 7.3.16 (Python 3.9.19), stock | 2.2.2 / 1.26.4 | 561.39 | 315.54 | 262.61 |
| CPython 3.9.25, stock | 2.2.2 / 1.26.4 | 134.88 | 227.24 | 182.12 |

Each comparison used one leased core, ten warm rounds with rotating and reversing order, and one numerical-library thread. Each arm first ran an untimed batch. The timer covered 160 whole Series calls per small batch or four per large batch, with prior outputs released between calls. Input creation, plan installation, explicit pre-batch collection and the final buffer digest were outside the timer. All arms matched the digest in every round. The three modern arms shared the same input object in one process. The two older interpreters used identical input values and matched library versions. All arms disabled numexpr. The large repeat restarted every process and shifted the order. Across both runs the paired fused/stock time ratio ranged from 0.350 to 0.557. [Measurements in execution order](experiment/rounds.csv) · [Driver](experiment/measure.py) · [Timed region](experiment/worker.py)

**Cold costs.** GCC 16.2.1 took 0.04 s to compile and link the standalone kernel from source. After library import, the first bytecode plan took 0.124 ms on the small run and 0.248 / 0.133 ms on the large runs. The first full fused calls took 0.438 ms and 64.52 / 129.64 ms respectively. The shared library is compiled ahead of time and accepts the constants as arguments. Each caller pays plan recognition at installation. [Build flags](experiment/Makefile)

## What disappeared

| Complete call | Data allocation requests | Full-length buffers | Exact ndarray creations | Small data bytes | Large data bytes |
|---|---:|---:|---:|---:|---:|
| 3.14t, fusion on | 1 | 1 | 1 | 262,144 | 67,108,864 |
| 3.14t, fusion off or stock | 4 | 2 | 4 | 524,304 | 134,217,744 |
| PyPy or CPython 3.9, stock | 4 | 2 | unmeasured | 524,304 | 134,217,744 |

A forwarding NumPy data allocator counted every allocation request during one complete call in a separate, untimed process. On 3.14t a CPython reference tracer counted exact ndarray creations, including headers that had already died when the expression returned. Stock's two full buffers accounted for all but 16 bytes. Fusion removed the product ndarray, the two small ndarray creations and the second traversal. Python still allocated the expression record, Series, managers and other metadata. [Allocator probe](experiment/meter.c) · [Counter assertions](experiment/count.py)

The generated vector loop reads four doubles, rounds the multiply and add separately, and writes four results. The two-lane and scalar tails handle the remaining elements. The final output store is the only array store in each path. [Kernel source](experiment/loop.c)

```asm
.Lbody:
    vmulpd  ymm0, ymm3, [rdi+rax]
    vaddpd  ymm0, ymm0, ymm2
    vmovupd [rsi+rax], ymm0
    add     rax, 0x20
    cmp     rcx, rax
    jne     .Lbody
```

## Correctness and transfer

The stock-only red control passed four behavior tests and failed the required fusion count (zero, expected one). All nine final tests passed. An unsupported object-dtype operation raised the same exception type and text as stock. [Focused tests](experiment/test_fusion.py)

| Case | Observed behavior |
|---|---|
| Ordinary float64 | Bitwise equality on 10,003 random binary64 inputs and vector-tail sizes 0–129, including signed zero, subnormals, overflow, infinities and signed NaNs with payloads. Output dtype, Series name and named non-unit RangeIndex matched. The output had independent storage. |
| Strided, nullable, integer, non-RangeIndex | All four used upstream arithmetic. The strided input kept its values, and nullable Float64 kept its dtype and missing-value mask. |
| Escaped multiplication | Returning both Series produced the eager product and sum. Mutating the returned product left both the input and sum intact. |
| Observers and attrs | A Python trace and a replacement result constructor each saw the real product. Nonempty attrs used pandas' deep-copy behavior. |

**Held-out result.** After freezing the lowering I tried `(s - s.mean()) / s.std()`. It contains reduction calls, so the caller guard declined it. All ten large-array rounds produced the same digest as stock. Warm medians were **427.71 ms on, 427.19 ms off and 417.03 ms stock**, with zero fused calls. A separate positive control, `s * -1.25 + 4.5`, fused with the existing kernel and matched stock bitwise. The kernel therefore handles new constants in the same operator sequence. [Held-out caller](experiment/held_out.py)

The measured guarantee covers a single thread with stable library bindings and input storage. A debugger installed mid-call, a GC callback or another thread inspecting pandas frames could see the private carrier. Concurrent input mutation, arbitrary rebinding below the checked methods and allocation-failure equivalence at elided sites are unverified. A production runtime needs materialization before an observer can run, dependency invalidation and an ownership rule for borrowed buffers.

## What owning the stack would take

The measured lowering and its guards use **118 physical lines** of Python and C, excluding test and measurement code. Reusable elementwise fusion needs an array expression representation, dtype and shape inference, alias and escape analysis, deoptimization and a loop backend. Nullable masks and index alignment add independent semantics. Standardization also needs reduction ordering, skip-NaN behavior and sample variance.

The prior source survey counted 393,189 interface-exposed native lines. Its planning assumption of adapting 25–75% gives **56k–168k lines for NumPy, 17k–52k for pandas and 25k–75k for SciPy**, or **98k–295k** together. That estimate assumes reuse of upstream kernels and excludes additional JIT and conformance work. This experiment measures one public workload within that scope. [Survey Q5 and sizing assumptions](../abi-survey/REPORT.md#q5-owning-the-performance-stack)

## Reproduce

From this worktree on Linux x86-64 with AVX2, GCC, GNU time/binutils, uv, curl, unzip and zstd, set `PYTHON` to a CPython 3.14.10t environment containing pandas 3.1.0 and NumPy 2.5.4. Set `ORACLE_T` and `HOST_PYTHON` to the free-threaded and standard oracle executables. On the test host, `RUNNER` is the shared job launcher and `CPU_VAR` names its leased-core environment variable. The comparator setup installs both older environments under the build directory. [Package sources and checksums](experiment/comparators.sh)

```bash
export PYTHON ORACLE_T HOST_PYTHON RUNNER CPU_VAR PYTHONDONTWRITEBYTECODE=1
export OPENBLAS_NUM_THREADS=1 OMP_NUM_THREADS=1 NUMEXPR_NUM_THREADS=1
d=$PWD/build/pandas-fusion
mkdir -p "$d/tmp"
export TMPDIR="$d/tmp"
"$RUNNER" build -- bash experiment/comparators.sh
"$RUNNER" build -- make -j6 -f experiment/Makefile all meters cold
"$RUNNER" test --units -- bash experiment/verify.sh
while read -r label n expr phase; do
    "$RUNNER" core -- bash -c \
      'exec taskset -c "${!CPU_VAR}" "$PYTHON" experiment/measure.py "$@"' \
      _ "$n" "$expr" "$phase" > "$d/$label.json"
done <<'RUNS'
small 32768 affine 0
large 8388608 affine 0
repeat 8388608 affine 3
held 8388608 standardize 0
RUNS
```

The experiment used 19 of the 20 allowed launcher calls, counting setup retries and individual verification steps. The build writes the full disassembly to `build/pandas-fusion/loop.asm`. Each timing JSON records call counts, round order, elapsed times, fusion counts and result digests.
