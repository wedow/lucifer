# Runtime Optimization Across Native Extension Boundaries

## Exploration brief for Lucifer agents

**Purpose:** Investigate, prototype, and evaluate ways to make existing compiled native extensions participate in runtime optimization alongside the Python code that calls them.

**Direction:** Pursue substantial removal of work across Python/native boundaries: temporary objects, conversions, dispatch, redundant checks, intermediate buffers, and computations whose results are never observed. The ambition extends to specializing native implementations for the actual running workload.

**Context:** Lucifer's broader goal combines high Python performance with full ecosystem compatibility. This brief deliberately leaves its current compiler architecture, supported ABI versions, and implementation details to the agents inspecting the current repository. It proposes experiments; it does not report that these capabilities already exist.

### Working mandate

Read the current code, identify the most promising integration points, and build executable experiments. Treat the mechanisms below as a starting space for invention. Choose tools, intermediate representations, and recovery strategies based on the code and evidence in front of you.

Aim to obtain the first useful results within a focused day of parallel prototyping. Use that as a timebox for learning. If the results support a rapid implementation push, pursue it; estimate subsequent work from actual integration experience. A speculative calendar estimate is insufficient grounds to abandon a promising direction.

When an approach encounters a limitation, identify the specific missing capability, test the smallest experiment that could resolve it, and consider alternate routes. Preserve the large objective as the experiments become more concrete. A successful narrow demonstration should open the next experiment.

The immediate objective is **the smallest convincing demonstration of a major optimization opportunity**, followed by evidence that the mechanism generalizes.

## 1. Why this is plausible

A native extension is executable program behavior. Its machine instructions can, in principle, become input to another compiler. Existing binary optimization and translation systems demonstrate important parts of this process [R1–R6]. Cross-language compilers demonstrate that exposing both sides of a language boundary can remove costs that each side preserves independently [R7–R9].

A Python runtime can add information that the extension's original compiler did not have: the actual caller, object types, private allocations, stable call targets, value distributions, buffer layouts, configuration, and what the caller does with the result. It can collect new evidence, create specialized versions, select among them, and retire versions when the workload changes.

Static compilers can also emit runtime checks, use profiles, and specialize code. The opportunity here is the combination of live process knowledge, continued adaptation, and visibility across separately compiled components.

The largest potential gains may come from eliminating the representations and generality surrounding useful native computation. Reoptimizing a few instructions inside an already efficient kernel is only one part of the opportunity. The combined Python/native computation may need much less work than either side's separately compiled interface suggests.

**Working hypothesis:** Selected native regions can be lifted or otherwise understood, enriched with runtime facts, and optimized together with their callers while preserving compatible native execution for other paths. The amount of profitable coverage is an experimental question.

Runtime measurements identify promising assumptions. Analysis, guards, valid contracts, or control over observation points establish when those assumptions may safely support a transformation. Seeing no counterexample so far does not establish universal truth.

## 2. Prior art and what to reuse

The annotated reading list at the end provides primary-source locations. Start with these complementary bodies of work:

| Area | References | What to investigate |
| --- | --- | --- |
| Specializing existing machine code | BinOpt, Rellume, DBrew [R1–R3] | Reuse instruction lifting, native calling-convention support, specialization, and recompilation. |
| Runtime native observation and rewriting | Dynamo, DynamoRIO, Instrew [R4–R6] | Study selective instrumentation, hot regions, code caches, and translation back to application state. |
| Removing language-boundary overhead | TruffleC, Sulong, Dr Wenowdis [R7–R9] | Examine shared optimization, flexible representations, and small semantic descriptions of native functions. |
| Choosing where optimization pays | Hybrid AOT/JIT work, TruffleRuby and GraalPy experience [R10–R12] | Investigate selective execution, warmup, compilation costs, and when existing native execution is already effective. |
| Alternative building blocks | Remill, QBDI, Pin, rev.ng, Unladen Swallow [R13–R17] | Compare useful components and historical approaches without committing to an entire external architecture. |

These systems establish constituent mechanisms under different assumptions. A source-based C interpreter, an embedded-bitcode pipeline, typed-method metadata, and a machine-code lifter provide different deployment capabilities. Evaluate each against the goal of working with already compiled extensions.

Optional metadata, debug information, source, or bitcode may accelerate discovery or provide an informative control experiment. Record those requirements explicitly. The primary exploration should include an ordinary native binary whose optimizer input does not depend on rebuilding the package.

## 3. A motivating example: make the boundary disappear

Consider a Python computation:

```python
def calculate(a, b):
    x = a + 1.0
    y = b * 2.0
    return native.combine((x, y)) * 0.5
```

Suppose the compiled extension checks for a two-element tuple of exact floats, reads their numeric values, adds them, and returns a newly boxed float. The Python caller immediately consumes that value numerically.

With suitable type and target guards, a combined optimizer could potentially keep `x`, `y`, the tuple, and the native result virtual. The native tuple accesses become accesses to known virtual fields. Boxing and unboxing cancel. Checks already established by the caller become redundant. The resulting hot computation could consist largely of the required floating-point operations, with a final object created only where an observer requires it.

This example offers a concrete success criterion: demonstrate that objects and boundary work actually disappear while using the same extension binary. Preserve the required arithmetic behavior, including operation ordering; algebraic reassociation is a separate question.

The mechanism should come from understanding native instructions and runtime semantics. A handwritten replacement for `combine` can establish an upper-bound comparison, but the experimental report must distinguish it from automatic optimization.

Extend a successful fixture to unrelated consumers: a binding wrapper, a small parser, a buffer operation, or a native function that invokes a Python callback. The example is an entry point into the larger problem space.

## 4. Candidate architecture: explore several routes

The following capabilities are useful conceptual pieces. Their placement and implementation remain open.

| Capability | Questions for the current implementation |
| --- | --- |
| Discover opportunities | Which call sites repeatedly materialize objects, convert representations, or cross between Python and native code? Which native regions consume meaningful time? |
| Collect targeted evidence | Can sampling, brief instrumentation, existing profiles, or hardware counters reveal useful targets without tracing every instruction continuously? |
| Understand selected native code | Can an existing lifter, trace translator, decoder plus analysis, or another approach expose the relevant control flow and effects? |
| Recover useful meaning | Can known object layouts, allocation identities, pointer offsets, calling conventions, and runtime API behavior make the native operations understandable to the optimizer? |
| Optimize across boundaries | Can the current compiler combine the regions directly, exchange semantic summaries, or specialize native fragments separately while retaining useful information? |
| Install and adapt | How should guarded call-site variants, code clones, dependency tracking, invalidation, and fallback integrate with existing runtime machinery? |

Recognizing runtime API calls may unlock useful semantics early. Many C API operations also compile into direct loads, stores, or macros; named function interception alone will not expose all opportunities.

A native function can contribute a useful effect summary even when it remains out of line. For example, establishing which input fields it reads, whether it publishes a pointer, and which state it modifies may unlock caller-side optimization without full inlining. Such summaries need justified applicability conditions.

Code cloning and guarded redirection provide one possible way to retain the original function as a fallback. Mutating original executable pages in place is an option to assess, rather than a prerequisite. LLVM-based tools are candidates; the current compiler may offer a better integration route.

## 5. Memory, ownership, and observation

Native instructions expose operations, but they may lose distinctions available in the original source. On some targets, ordinary, volatile, and atomic source accesses can compile to identical instructions. A binary optimizer therefore needs a deliberate memory model; assigning optimistic aliasing, ordering, or undefined-behavior assumptions to lifted code can change its behavior [R18].

Start by exploring useful distinctions:

- **Private virtual state:** Values created and consumed entirely within a controlled region may permit allocation elimination, scalar replacement, and dead-store elimination.
- **Stable or protected state:** Immutability, ownership, locks, versioning, or another valid protocol may justify specialization for part of execution.
- **Externally observable state:** Shared memory, published pointers, unknown calls, and asynchronous observers require preservation of relevant effects or a sound observation protocol.

An entry guard on a mutable field does not establish that another thread cannot change it later. A private container does not automatically make its children private. Reference counts and thread ownership markers need their actual runtime meanings; in CPython free-threaded builds, a count of one alone is insufficient evidence of exclusive access [R19].

The ambitious opportunity is **conditional observability**. A value may cross a conventional boundary yet only become observable at a later event the runtime can control. If all relevant observation points can be understood or intercepted, materialization may be delayed until that event, and computations needed only by that materialization may disappear on other paths.

Investigate that possibility aggressively. For an optimization justified by “this value is never read,” identify who could read it, how that observation would be detected before behavior diverges, and how the required state would be supplied. Unobserved accesses through uncontrolled raw pointers remain a concrete limit until addressed.

## 6. Recovery, materialization, and effects that already happened

Speculative native optimization requires a way to leave a specialization with the correct program state. Depending on the design, that may mean continuing through a baseline lifted representation or reconstructing state for the original native instructions.

The central requirement is to recover the appropriate continuation and observable state. Relevant state may span Python values, native registers and stack locations, virtual object graphs, ownership, and runtime error state.

**Effects must occur exactly once.** After a store, callback, I/O operation, or another committed effect, restarting the native function can repeat work that the outside world already observed. A prototype should deliberately fail an assumption after an effect and demonstrate correct continuation.

Before entering an unmodified native path that can observe a virtual value, supply canonical objects and valid pointers under the supported ABI. A virtual pointer is a compiler representation; unmodified code cannot safely receive a placeholder address merely because the optimizer knows its intended meaning.

Materialization can itself require storage or fail. Determine a recovery policy for the paths that need it. Objects eliminated on every relevant path should not incur automatic allocation reservations solely because they once appeared in the unoptimized program.

Initial experiments may choose regions with simple, controlled exits. Expand toward mid-region exits, callbacks, and failures after visible effects. Recovery is a useful early POC because it tests the foundation of more aggressive speculation.

## 7. The wider optimization space

Explore beyond any particular loop, primitive type, or benchmark:

| Opportunity | Potential transformation | Useful experimental question |
| --- | --- | --- |
| Binding and conversion layers | Remove argument containers, repeated checks, boxing, unboxing, and return conversion. | How much of a small native call exists only to satisfy its interface? |
| Python → native → Python callbacks | Specialize stable callback targets and optimize through the round trip. | Can the combined region retain values virtually across callback entry and return? |
| Native temporary objects | Eliminate native-created intermediates after exposing their consumers. | Can allocation and ownership traffic disappear across multiple native helpers? |
| Buffers and layout | Specialize dimensions, strides, alignment, element types, and justified alias relationships. | Which repeated layout calculations and dispatch choices can become constants? |
| Configuration-driven native code | Partially evaluate parsers, serializers, schemas, dispatch tables, or operation descriptors. | Can repeated interpretation of stable configuration become direct specialized work? |
| Producer–consumer chains | Fuse stages and remove intermediate representations or memory traffic. | Can values move directly from their producer to their ultimate consumer? |
| Conditional observation | Delay materialization and remove work needed only on uncommon observation paths. | Can observation points be controlled and recovery supply the missing state? |
| Useful out-of-line summaries | Preserve more knowledge across calls without copying the whole callee into the caller. | Can justified read/write/escape summaries unlock larger surrounding reductions? |
| Workload-specific native variants | Select and replace implementations as shapes, targets, or configurations change. | Can a small set of profitable variants adapt without excessive recompilation? |

Also consider specialized representation inside controlled regions, with conversion at actual observation points. Extensions compiled from C++, Rust, or binding generators may present related opportunities when their machine behavior and runtime contracts are supported.

Whole-program ambition can be pursued through connected regions. Expanding visibility across several calls may unlock a large reduction without requiring the entire process to become one compilation unit.

## 8. Compatibility as a property of each optimized region

Compatible execution and optimization coverage can progress separately. Unknown instructions, unsupported control transfers, or unprofitable regions can continue through the existing native path. The optimizer must know when and how to leave its supported region before violating an assumption.

Each experiment should identify the behavior it preserves and the cases it routes elsewhere. Relevant areas include:

- Machine arithmetic, floating-point state, faults, and required memory ordering.
- Object identity, pointer identity where observable, lifetimes, ownership, and finalizer timing.
- Python exception state, native error conventions, and thread-local state.
- Callbacks, reentry, thread attachment, synchronization, and free threading.
- Signals, stack walking, native exceptions, `setjmp`/`longjmp`, and other unusual transfers.
- Code identity and lifetime, including module unload and replacement of callable targets.

These are questions to address at the boundary of each prototype's scope. They provide concrete experiments and fallback conditions; they do not require solving every native execution case before testing the core idea. CPython's free-threading and reference-counting documentation provide useful starting contracts, subject to the project's actual supported runtime and ABI [R19].

For any reused lifting or instrumentation framework, inspect its actual supported behavior. The existence of state-translation or exception machinery does not automatically establish that a new transformation uses it correctly.

## 9. Proof-of-concept portfolio

Select small experiments that answer different questions. Run independent POCs in parallel and combine the promising pieces. The following is a portfolio, not a prescribed implementation sequence.

| POC | Question to answer | Convincing evidence |
| --- | --- | --- |
| **A. Faithful native lifting** | Can a selected function from an ordinary compiled extension run through a candidate lifting/recompilation route? | Agreement with original execution across varied inputs and exercised error paths; explicit unsupported cases; generated-code inspection. |
| **B. Guarded native specialization** | Can a runtime value, call target, or configuration produce a useful specialization? | Actual checks, dispatch, or computations disappear; changed assumptions select a correct alternative; guard cost is measured. |
| **C. Cross-boundary virtual objects** | Can Python temporaries remain virtual while an existing native consumer executes through an optimized representation? | The motivating example, or an equivalent case, loses real allocations and conversions across the same native binary; the mechanism extends to another function. |
| **D. Recovery after effects** | Can optimized execution exit after an observable operation? | Forced failures before and after a store or callback produce the correct result and exactly one occurrence of each visible effect. |
| **E. Callbacks and reentry** | Can useful optimization survive Python → native → Python? | A callback case removes meaningful boundary work; callback replacement, exceptions, or unexpected reentry take correct paths. |
| **F. Ownership and concurrency** | Which memory facts permit aggressive transformation in this runtime? | A private or immutable case benefits; a shared-memory case preserves behavior; the relevant synchronization or invalidation path is exercised. |
| **G. Real-package transfer** | Does the mechanism generalize beyond its fixture? | Results on unrelated native functions or packages, multiple compiler outputs where practical, and correct fallback on unsupported cases. |
| **H. Optimization economics** | When should a region be observed, specialized, retained, or retired? | End-to-end results accounting for profiling, compilation, warmup, guards, code size, failed assumptions, and execution time. |

POC C needs some way to understand the native consumer, but that need not require completing a general-purpose lifter first. A narrowly supported instruction subset, justified semantic summary, or reusable frontend may offer a shorter route. Report what is automatic and what is supplied manually.

Use source or bitcode as a comparison where helpful, while retaining an experiment with ordinary native instructions as the input. Use fixtures to isolate mechanisms, then test held-out functions so that symbol-name replacements or one compiler's instruction pattern do not masquerade as generality.

After the first evidence pass, choose an integrated slice: a realistic Python caller, a native region, an observable structural reduction, correct changed-assumption behavior, and an end-to-end measurement. Expand from that slice according to the largest remaining opportunity.

## 10. Evaluation and the requested agent output

Measure four distinct outcomes:

1. **Semantic fidelity:** Does execution preserve the selected region's behavior, including deliberately exercised exits and failures? Differential tests, varied inputs, concurrency tests where relevant, and small symbolic checks can answer complementary questions.
2. **Structural reduction:** Which allocations, conversions, calls, memory operations, branches, or intermediate buffers disappear? Generated code and runtime counters should support the claim.
3. **Generalization:** What changes across functions, packages, compiler versions, calling patterns, and input shapes? Record both optimized coverage and successful fallback coverage.
4. **Total benefit:** Does the full Python/native workload improve after accounting for observation, compilation, guards, warmup, memory, and recompilation? Report steady state and shorter executions separately.

Original native execution is an important oracle for controlled tests. Differential validation involving side effects should use isolated state or an appropriate test harness; executing both implementations against live state can itself change the program.

Compare the ordinary path, any lifted-but-unspecialized path, and the specialized path where those modes exist. Include the project's relevant external baselines when they run the same workload and extension ABI. Avoid substituting a fast native microkernel result for a measurement of the complete calling computation.

Large gains on boundary-heavy workloads are a legitimate objective. Native-heavy workloads with little removable interface work may offer different opportunities. Report observed speedups with their scope, and distinguish established measurements from hypotheses about future reach.

### Deliver back to the project

Produce runnable POCs and a concise evidence report containing:

- The hypothesis, current-code integration point, and alternative routes considered.
- Reproduction commands and the exact runtime, binary, compiler, and relevant settings.
- What disappeared, what got faster, and what remained expensive.
- Forced-assumption-failure, recovery, and compatibility results.
- Specific limitations, supported coverage, and the next experiment that could expand it.
- A recommended integrated implementation path, with estimates grounded in prototype experience.

If a route fails, preserve the useful evidence and test a materially different route where one is plausible. A missing piece in one tool is a finding about that tool. A successful fixture is a reason to test broader coverage. Neither outcome by itself settles the entire problem space.

**Proceed toward the ambitious result:** make native implementation details available to the optimizer wherever doing so allows substantial work to disappear, and expand the supported region from executable evidence.

---

## Annotated prior art and primary-source locations

The linked titles provide targeted searches; the exact primary-source locations are included for retrieval by agents. These references are starting points for evaluation, not mandated dependencies or claims of present-day drop-in compatibility.

### Native binary optimization and instrumentation

**R1. BinOpt — Robust Practical Binary Optimization at Run-time using LLVM (Engelke and Schulz, 2020).** Closest precedent for lifting a native function, specializing with supplied runtime facts, and emitting a callable replacement. Its supplied assumptions need appropriate justification or guards in this project.

🔬 [Paper and project](https://www.google.com/search?q=BinOpt+Engelke+Schulz+Robust+Practical+Binary+Optimization+Run-time+LLVM+2020)
Primary sources: `https://aengelke.net/pubs/2011-llvmhpc.pdf` · `https://github.com/aengelke/binopt`

**R2. Rellume.** Executable machine-code-to-LLVM lifting with attention to optimizable pointer and SIMD representations. Evaluate its instruction coverage and integration fit; Python meaning and speculation remain additional responsibilities.

🧩 [Project](https://www.google.com/search?q=site%3Agithub.com%2Faengelke%2Frellume+machine+code+LLVM)
Primary source: `https://github.com/aengelke/rellume`

**R3. DBrew.** Runtime binary specialization and inlining with same-interface replacements. Useful precedent and a small experimental candidate. Its repository identifies incomplete coverage; historical LLVM work moved into separate projects.

🔧 [Project and research](https://www.google.com/search?q=DBrew+dynamic+binary+rewriting+Engelke+2017+HIPS)
Primary sources: `https://github.com/caps-tum/dbrew` · `https://aengelke.net/pubs/1705-hips.pdf`

**R4. Dynamo — A Transparent Dynamic Optimization System (Bala, Duesterwald, and Banerjia, PLDI 2000).** Demonstrates optimization of an already compiled native instruction stream through runtime hot paths. Its PA-RISC-era results establish precedent, rather than a speedup prediction for this project.

⚙️ [Paper](https://www.google.com/search?q=Dynamo+A+Transparent+Dynamic+Optimization+System+Bala+Duesterwald+Banerjia+2000)
Primary source: `https://www.cs.tufts.edu/comp/150CMP/papers/bala00dynamo.pdf`

**R5. DynamoRIO.** Code manipulation, code-cache execution, and application-state translation. Study its recovery model alongside instrumentation. New transformations still require correct mappings and effect handling.

🔎 [Code Manipulation API](https://www.google.com/search?q=site%3Adynamorio.org%2FAPI_BT.html+Code+Manipulation+State+Translation)
Primary source: `https://dynamorio.org/API_BT.html`

**R6. Instrew — Leveraging LLVM for High Performance Dynamic Binary Instrumentation (2020).** A native-to-Rellume/LLVM runtime pipeline. Useful for understanding executable lifting and instrumentation economics; comparisons against other instrumentation systems do not imply universal acceleration over native execution.

🛠️ [Paper and project](https://www.google.com/search?q=Instrew+Leveraging+LLVM+High+Performance+Dynamic+Binary+Instrumentation+2020)
Primary sources: `https://aengelke.net/pubs/2003-vee.pdf` · `https://github.com/aengelke/instrew`

### Cross-language optimization

**R7. Dynamically Composing Languages in a Modular Way: Supporting C Extensions for Dynamic Languages (Grimmer, Seaton, Würthinger, and Mössenböck, MODULARITY 2015).** Demonstrates shared Ruby/C optimization, cross-language inlining, and flexible representations. TruffleC consumed source through a shared framework; it did not lift arbitrary CPython extension binaries.

🌉 [Paper](https://www.google.com/search?q=%22Dynamically+Composing+Languages+in+a+Modular+Way%22+2015)
Primary source: `https://chrisseaton.com/truffleruby/modularity15/rubyextensions.pdf`

**R8. Sulong toolchain.** LLVM-bitcode execution through a shared optimizing runtime. Its embedded-bitcode path is a useful comparison and optional aid; ordinary native binary support requires a different frontend.

🧬 [Toolchain documentation](https://www.google.com/search?q=site%3Agithub.com%2Foracle%2Fgraal+sulong+TOOLCHAIN.md+embedded+bitcode)
Primary source: `https://github.com/oracle/graal/blob/master/sulong/docs/contributor/TOOLCHAIN.md`

**R9. Dr Wenowdis: Specializing Dynamic Language C Extensions using Type Information (Bernstein and Bolz-Tereick, SOAP 2024).** Typed-method metadata exposes opportunities to reduce conversions and call overhead. A complementary mechanism and useful baseline; metadata is explicitly supplied rather than inferred from arbitrary machine code.

🧪 [Paper](https://www.google.com/search?q=%22Dr+Wenowdis%22+Bernstein+Bolz-Tereick+2024)
Primary source: `https://bernsteinbear.com/assets/img/dr-wenowdis.pdf`

### Selection, economics, and production experience

**R10. On Automating Hybrid Execution of Ahead-of-Time and Just-in-Time Compiled Code (Pichler, Li, Schatz, and Mössenböck, VMIL 2024).** Study how choosing native or JIT-visible execution affects warmup and peak performance. Its GraalVM/bitcode setting differs from unchanged CPython wheels.

📊 [Paper](https://www.google.com/search?q=%22On+Automating+Hybrid+Execution%22+2024)
Primary source: `https://ssw.jku.at/General/Staff/Pichler/VMIL2024.pdf`

**R11. From Interpreting C Extensions to Compiling Them (Benoit Daloze, 2024).** First-hand TruffleRuby experience with cross-language optimization, native execution, compatibility, and startup costs. Use the tradeoffs to design selection experiments.

🧭 [Presentation](https://www.google.com/search?q=Benoit+Daloze+%22From+Interpreting+C+Extensions+to+Compiling+Them%22)
Primary source: `https://eregon.me/blog/assets/research/from-interpreting-c-extensions-to-compiling-them.pdf`

**R12. GraalPy execution and compatibility history.** Its changelog and release notes document changes in native versus LLVM extension execution; GraalVM 25 removed LLVM-bitcode C-extension execution. Its extension API support does not imply CPython binary ABI compatibility. Those deployment differences should inform comparisons.

📚 [History and compatibility documentation](https://www.google.com/search?q=GraalPy+25+LLVM+bitcode+C+extensions+removed+CPython+ABI+Native-Extensions)
Primary sources: `https://github.com/oracle/graalpython/blob/master/CHANGELOG.md` · `https://www.graalvm.org/release-notes/JDK_25/` · `https://github.com/oracle/graalpython/blob/master/docs/user/Native-Extensions.md`

### Additional components and semantic references

**R13. Remill.** Alternative instruction-semantics lifting into LLVM; compare the representation and supported target behavior.

🔩 [Project](https://www.google.com/search?q=site%3Agithub.com%2Flifting-bits%2Fremill+machine+code+LLVM)
Primary source: `https://github.com/lifting-bits/remill`

**R14. QBDI.** Selective in-process native instrumentation for discovery and POCs. Evaluate documented execution limits against the chosen experiment.

🔍 [API documentation](https://www.google.com/search?q=site%3Aqbdi.readthedocs.io+API+description+instrumentation)
Primary source: `https://qbdi.readthedocs.io/en/stable/api_description.html`

**R15. Intel Pin.** Another established native instrumentation option for collecting experimental evidence. Compare supported platforms, overhead, and integration requirements.

📍 [Official documentation](https://www.google.com/search?q=Intel+Pin+99850+dynamic+binary+instrumentation+documentation)
Primary source: `https://software.intel.com/sites/landingpage/pintool/docs/99850/Pin/doc/html/index.html`

**R16. rev.ng.** Binary-analysis infrastructure worth considering for recovering structure and meaning. Evaluate the relevant components as building blocks.

🧱 [Project](https://www.google.com/search?q=site%3Agithub.com%2Frevng%2Frevng+binary+analysis)
Primary source: `https://github.com/revng/revng`

**R17. PEP 3146 — Merging Unladen Swallow into CPython.** Historical LLVM/Python JIT work and discussion of optimizing runtime C support. This withdrawn proposal is background on implementation choices and tradeoffs.

🗂️ [PEP](https://www.google.com/search?q=site%3Apeps.python.org%2Fpep-3146+Unladen+Swallow+LLVM)
Primary source: `https://peps.python.org/pep-3146/`

**R18. LLVM Language Reference and vectorizer documentation.** Semantic reference for any LLVM route, especially memory behavior, floating point, poison/undefined behavior, and runtime alias checks. A lifter must establish the validity of the properties it attaches to IR.

📐 [Language semantics and vectorization](https://www.google.com/search?q=site%3Allvm.org%2Fdocs+LangRef+Vectorizers+runtime+pointer+checks)
Primary sources: `https://llvm.org/docs/LangRef.html` · `https://llvm.org/docs/Vectorizers.html`

**R19. CPython free-threading extension and reference-counting documentation.** Starting points for object access, borrowed references, lifetime, and synchronization obligations. Consult the versions matching the project's supported ABI.

🧵 [Free threading and reference counting](https://www.google.com/search?q=site%3Adocs.python.org%2F3.14+free-threading-extensions+refcounting+uniquely+referenced)
Primary sources: `https://docs.python.org/3.14/howto/free-threading-extensions.html` · `https://docs.python.org/3.14/c-api/refcounting.html`
