# Four Python temporaries disappear across a stripped native extension

- The complete primary caller took **22.66 ns** on stock CPython 3.14t with specialization, versus **143.96 ns** on its ordinary path. The median paired ratio was **0.160×** against a target of 0.50×.
- The two intermediate floats, their tuple and the native return float went from **four creations to zero**. One observable result float survived.
- The same compiled caller took **81.09 ns** with an opaque call into the original extension. Fusion took **0.276×** that time in paired rounds.
- An independent parser consumer reached **0.136×** stock after adding stack-canary handling. A second, independently written Clang consumer reached **0.166×** stock on its first attempt with the revised classifier.
- All **14 focused tests passed**, including bitwise results, a native exception on exact floats, rebinding, tracing and failure to allocate the surviving box. The experiment used the full 20-job allowance.

## What ran

The Python in [primary.py](poc/primary.py) is the requested caller. The ordinary extension takes one positional object via `METH_O`, checks an exact two-item tuple and two exact floats, reads their payloads, adds them and calls `PyFloat_FromDouble`. I added one native error case, a zero first item, to force a real error after all shape guards succeed. All arms used the same inputs. The ordinary and optimized callers resolved their target in the same installed, stripped binary. [Fixture](poc/native.c)

The test host ran Linux x86-64 and CPython **3.14.10t** (`b703b2c`), with the GIL disabled after imports. The fixtures used the installed headers, `-O2 -DNDEBUG -fPIC -ffp-contract=off`, ordinary shared linking and `strip --strip-unneeded`. These are directly built extension DSOs. No packaging step was required. Each fixture DSO was built once. Inspection found dynamic symbols and relocations, with no static symbol table or debug sections.

| Frozen DSO | Compiler | SHA-256 |
| --- | --- | --- |
| Primary and parser | GCC 16.2.1 | `50374597d327a87472ff941f63a9c7cf46cac3a00e80465c623d8a2f8d9f81ad` |
| Second transfer | Clang 23.1.3 | `4aca8ee7f51c40b3245932cb73eb59abbbe36ab92227aea98297e52218a8aaf8` |

## What the optimizer does

1. Walk CPython bytecode, giving the two incoming floats scalar identities. Build arithmetic from the bytecode operators and constants. Represent the private tuple by its ordered fields. Resolve the global module and its attribute from the running caller. [Caller compiler](poc/specialize.py)
2. Start from the actual `PyCFunction` method pointer and locate its loaded ELF image with `dladdr`. GNU objdump 2.47 provides x86 decoding. Check each visited instruction's bytes against the executable mapping for the same device and inode. Check PLT/GOT relocations and live addresses against the allowed C-API imports. Extension method names, source, debug information and handwritten ceilings supply no optimizer rules. [Decoder](poc/binary.py)
3. Symbolically execute one bounded native path with typed register values and a private stack. A tuple offset has meaning only on a proven tuple, and a float payload offset only on a proven float. Fold type, length, item and successful parser checks. A data-dependent native jump can exit to the original caller before any externally visible effect. Unsupported instructions, imports and memory accesses decline specialization. [Native semantics](poc/lift.py)
4. Substitute the resulting scalar for the native result in the caller. Emit SSE2 directly, preserving the decoded operand order, with no reassociation or contraction. Install a vectorcall object retaining the original function, code, module and target. It owns a mapping written once and then made executable. [Scalar emitter](poc/scalars.py) · [Installer and guards](poc/engine.c)

The manually supplied vocabulary is the SysV calling convention, a small x86 instruction subset, the cp314t header offsets, the glibc x86-64 stack guard, and five API contracts. These are `PyFloat_FromDouble`, exact-float `PyFloat_AsDouble`, in-range `PyTuple_GetItem`, `PyTuple_Size`, and `PyArg_ParseTuple` with double outputs into proven stack slots. Parsing here specializes a read-only format to two exact float arguments. The compiler derives the native arithmetic, argument ordering, branches and field identities. This fit in a small bounded interpreter because binutils already decodes x86 and all hot data in the examples is private or immutable. [CPython argument parsing](https://docs.python.org/3.14/c-api/arg.html)

## Counts and timing

Per complete call, including dispatch, guards, result consumption and release. Ratios are medians of within-round ratios to stock. Times and retired user instructions are independent medians. Float counts **include the final result**.

| Consumer | Arm | ns/call | × stock | Instructions/call | Floats | Tuples |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Primary | Stock Python + native | 143.96 | 1.000 | 1,574 | 4 | 1 |
| | Compiled caller + opaque native | 81.09 | 0.565 | 856 | 4 | 1 |
| | Lifted, boxes retained | 85.59 | 0.561 | 787 | 4 | 1 |
| | **Fused** | **22.66** | **0.160** | **260** | **1** | **0** |
| | Handwritten upper bound | 17.47 | 0.124 | 190 | 1 | 0 |
| Parser | Stock Python + native | 180.97 | 1.000 | 1,894 | 4 | 1 |
| | Compiled caller + opaque native | 114.55 | 0.638 | 1,176 | 4 | 1 |
| | Lifted, boxes retained | 79.93 | 0.448 | 782 | 4 | 1 |
| | **Fused** | **24.62** | **0.136** | **255** | **1** | **0** |
| | Handwritten upper bound | 15.80 | 0.088 | 184 | 1 | 0 |
| Clang | Stock Python + native | 151.52 | 1.000 | 1,606 | 4 | 1 |
| | Compiled caller + opaque native | 91.04 | 0.610 | 888 | 4 | 1 |
| | Lifted, boxes retained | 79.09 | 0.516 | 784 | 4 | 1 |
| | **Fused** | **23.72** | **0.166** | **257** | **1** | **0** |
| | Handwritten upper bound | 15.60 | 0.107 | 187 | 1 | 0 |

The opaque and lifted controls use the same caller compiler, scalar emitter and entry guards. Both materialize a real tuple, both input boxes and the native result. The opaque arm invokes the original native method on that tuple. The lifted arm reads the boxed arguments and runs the derived native scalar kernel. It retains the boundary objects while specializing the supported checks. The handwritten ceilings contain explicit whole-caller formulas and operate on exact floats.

The fused primary kernel executes four scalar arithmetic instructions in the sequence `addsd`, `mulsd`, `addsd`, `mulsd`. Its sole output store writes a double to the adapter. Its successful path has no calls. The adapter calls `PyFloat_FromDouble` once. The generated blobs including guards, cold exits and literals occupied 153, 116 and 125 bytes for primary, parser and Clang respectively. The tests save the disassemblies in `build/native-poc/*.asm`.

Each fixture ran in its own process pinned to one core. Each arm warmed up for 10,000 calls, then ran 500,000 calls per round over 64 varying preboxed input pairs. Ten rounds rotated the five arms forward and backward. A common C loop vectorcalled the complete callable and hashed every returned float's bits. All arms matched the ordinary arm's per-input bits and rolling checksum. Timing used the monotonic raw clock and per-thread, userspace-only retired instructions, with no multiplexed samples. A separate 4,096-call pass counted exact float and tuple `PyRefTracer_CREATE` events, including freelist reuse. The installer explicitly admits the meter's passive callback for that pass. [Measurement loop](poc/measure.c) · [Round order and raw output](poc/measure.py)

Primary fused/stock ranged from **0.142× to 0.213×** across the ten rounds. Fused/opaque ranged from **0.224× to 0.390×**. Each range describes ten rounds within one process. The medians of five installations after import were 11.08 ms, 13.41 ms and 11.12 ms. At the measured primary saving of 121.31 ns/call, paying back one installation takes roughly **91,000 calls**. Imports and process startup are outside that estimate.

## Fallback and transfer evidence

The first test run used the ordinary binary and an identity optimizer. Five behavior tests passed and the installation assertion failed. A later differential failure located a wrong output register in the emitter. The final suite passed all 14 tests. [Tests](poc/test_poc.py)

| Case | Observed result |
| --- | --- |
| Finite and exceptional inputs | Primary matched packed binary64 results or exception type and text for 6,000 random bit-pattern pairs and 169 edge pairs. Inputs covered signed zero, subnormals, infinities and quiet/signaling NaNs. Input NaNs take the original path. |
| Non-float, float subclass, keywords, wrong arity | Original results and error messages matched. An overridden addition ran exactly once per invocation. The parser transfer also preserved an overloaded conversion that raised. |
| Replaced native callable | The replacement saw the real tuple `(3.0, 6.0)` once and the caller returned `-5.0`. Global-module rebinding and original-code replacement also selected the current behavior. |
| Original extension returns an error | With `a = -1.0`, both paths raised `ValueError("zero first item")`. The fused path's scalar branch exits before boxing or calling, so the original binary raises in the original Python caller. |
| Publication and identity | A wrapper that retains its tuple declined specialization, and its saved tuple remained observable. An alias of the primary method specialized with different Python operators, constants and reversed tuple fields. |
| Observation and concurrency | `sys.settrace` saw the original caller frame. Four worker threads agreed with stock over 128 calls. A forced allocation failure at the surviving result propagated `MemoryError`, and a later call succeeded. |

The independently authored parser decodes `"dd"` into stack locals and computes **second minus first**. The first frozen classifier declined at the compiler's stack-canary load. I added a symbolic canary, equality of its intact spill and reload, and ordinary stack save/restore support. The same parser binary then specialized, including its reversed operand order. [Parser fixture](poc/transfer.inc) · [Parser cases](poc/transfer.py)

A second independent consumer was compiled separately with Clang. It calls `PyTuple_GetItem` twice, checks exact floats and computes `x * (x - y)`. The revised classifier and emitter were frozen before the first transfer run on this DSO. It specialized on that run and passed all 11 independently supplied bitwise cases. The matched measurement controls were added after both transfers passed. [Clang fixture](poc/other.c) · [Clang cases](poc/other.py)

## Limits and next experiment

This is a stock-CPython replacement callable for direct positional calls. It expects the supported cp314t ABI, stable loaded code and relocations, ordinary floating-point control settings and simple module namespaces. Dictionary watchers conservatively invalidate installed variants on modifications. The caller's code identity, module type, exact argument types, evaluation-breaker state and reference tracer are checked at entry. The wrapper keeps the original callable and binary available for fallback.

Production integration still needs a frame-inspection handshake, per-site invalidation and an allocator-observability policy. Cross-thread frame inspection, simultaneous rebinding under stress, custom allocator callbacks observing elided objects, and allocation-failure parity at the four elided sites are unverified. The runtime-specific Lucifer lanes were outside this stock-oracle prototype. The fixtures establish transfer within short numeric consumers. Coverage of real wheel functions remains unmeasured.

The next smallest experiment is one previously unexamined scalar-returning Argument Clinic wrapper from a shipped wheel. Freeze the rules before selecting the method, record the first unsupported instruction or effect, then repeat the opaque/fused comparison and target-replacement test. For a wrapper that passes, feed the recovered operations into Lucifer's existing virtual-object representation before reference-count insertion and test frame observation at the call site. [Lucifer design, §§4.5 and 6.2](docs/DESIGN.md)

## Reproduce

Run from the worktree root with GNU binutils, GCC, Clang and the two CPython 3.14.10 installations. Set `ORACLE_T` and `HOST_PYTHON` to their free-threaded and standard interpreter executables. On the test host, set `RUNNER` to the shared job launcher and `CPU_VAR` to the name of the environment variable it supplies for the leased core. These commands run one job at a time.

```bash
export ORACLE_T HOST_PYTHON CPU_VAR PYTHONDONTWRITEBYTECODE=1
export PYTHONPATH=build/native-poc
"$RUNNER" build -- make -j6 -f poc/Makefile all other \
    PYTHON="$ORACLE_T" ORACLE_T="$ORACLE_T" HOST_PYTHON="$HOST_PYTHON"
sha256sum build/native-poc/{native,_other}*.so
"$RUNNER" test --max 15m -- "$ORACLE_T" poc/test_poc.py -v
for fixture in primary transfer other; do
    "$RUNNER" core -- bash -c \
        'exec taskset -c "${!CPU_VAR}" "$ORACLE_T" poc/measure.py "$1"' _ "$fixture" \
        > "build/native-poc/final-$fixture.json"
done
```

Each JSON file contains raw per-round times, hardware counts, paired ratios, allocation counts, installation samples and a result checksum. For an instruction-by-instruction explanation, run `poc/inspect_plan.py primary build/native-poc/primary.bin` with the same interpreter and test launcher.
