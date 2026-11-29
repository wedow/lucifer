# Lucifer runtime scorecards · 26 November 2026

Only **2/14 AWFY programs** settled on both Lucifer and Go. Their geomean was 1.95× Go. Across all 14 programs Lucifer took **9.91× Go** on the final-five diagnostic. The compute release bar is ≤2× Go and ≤1× PyPy on the full panel. PLAN2 also proposes warm-suite targets of ≤0.35× stock and ≤0.72× PyPy. Flask on one server CPU reached 0.267× stock throughput. Lucifer took 3.89× stock time on the CLI suite and 2.16× on startup.

Built fetched `origin/master` at `1a5576678282`. Branch `luc-scorecard`, scorecard commit `bf99280a`, ticket `luc-9wxh`. [Summary](results/scorecard-2026-11-26/summary.md) · [Per-row CSV](results/scorecard-2026-11-26/summary.csv) · [Raw observations](build/scorecard/run-a7dmqk6d/) · [Target rationale](../rethink-plan/PLAN2.md)

## Definitions

**1 · Pure-Python compute.** Use all 14 verified AWFY Python/Go ports at the status inner counts and ten outer iterations in a fresh process. For the pinned pyperformance workloads, take eight consecutive pyperf values starting at the first measured task call, using the stock status loop counts. A value can contain several operations. Score median seconds per operation in the verified steady suffix divided by matched Go, PyPy and stock times, where each implementation exists. Weight each manifest once and score AWFY and held-outs independently. Every card 1 pyperformance ID below is prospectively held out of tuning. Prior tuning exposure is unknown. [AWFY driver](tools/bench/awfy) · [Corpus](tools/bench/corpus)

**2 · Applications.** Use the unchanged Flask Todo app, 64 keep-alive connections and the daily request mix. Each fresh server gets 10 s warm and 10 s measured. Report the median of three rates and errors, the eight-to-one-CPU speedup and p99. Compare response transcripts to stock and check the concurrent updates on a fresh server. For upstream programs tagged apps or template, report per pyperf operation. Django, Mako and Chameleon each render once per operation. FastAPI does 150 requests per operation. Keep throughput windows free of profiling. [Flask mix](tools/bench/web/mix.lua) · [Server layout](tools/bench/web/bench)

Count instructions and cycles on a separate warm execution per completed request/render. Sample hardware cycles by period at the leaf. The disjoint buckets are identified JIT code, evaluator dispatch, runtime C (including statically linked helpers and libc/libm), extension DSOs, kernel and unresolved. Lucifer JIT code uses matching executable and writable mappings of the same backing. PyPy anonymous code can remain unresolved. For threaded servers the CPU budget includes server threads and inherited tasks. Client work is excluded from server counters. Leaf shares measure executing PCs. Stock classification follows native operations down the stack. [Compiler allocator](runtime/jit/codemem.c) · [Prior request diagnosis](../flask-diag/REPORT.md)

**3 · Short programs.** Time a fresh process from launch through exit. Use the six status CLI commands, the import suite and both pyperformance startup variants. Reuse status output checks, calibration and its best-of-three statistic after cache priming. Any additional manifest driver that calls pyperf’s bench_command also belongs here. For that worker use the final-five median at the fixed loop count. Report each whole-process time over stock, with CLI and startup geomeans separately. [Short-program inputs and output checks](tools/bench/corpus)

**4 · Native and mixed programs.** After eight uninstrumented values on stock 3.14t with the GIL off, sample approximately 0.8 s of the same work with user cycles at 249 Hz and 4 KiB DWARF stacks. Count extension DSOs, recognized native libraries and static CPython Modules code reached before the innermost evaluator. Include their callees. For multi-task manifests sum native cycles per task operation and divide by summed user cycles per task operation. A majority is >50%. Mixed is 5–50%. Report each group separately. Two additional guard rows call cmath.isfinite/isclose on preboxed complex inputs with checked results. Use median seconds per operation over the last five values, divided by stock.

**5 · Time to steady state.** Let F be the median of the final five values. Starting after the last value outside [0.95F, 1.05F], require at least five consecutive values through the end. The first operation of this suffix is one-based. No such suffix means **unsettled**. AWFY records completed-iteration boundaries. Pyperf reports at batch resolution. Flask uses ten consecutive two-second client windows, each reopening its connections. Onset is resolved to the first request of a window. Workload warm time starts at the first measured task, while Flask wall time starts at server launch. Lucifer unit-event replay reports cumulative compile ms through the last observation and rebuild attempts and kills after the matched onset. PyPy replay reports tracing + backend ms and compiled/freed loop and bridge counts. Stock and Go have no runtime JIT here.

## AWFY and the release bars

Ratios below use two settled medians when available. **†** uses the final-five medians of both arms as a diagnostic. A dash means the comparison lacks a measured operand. Each Go ms cell gives its suffix median, or its final-five median with †.

| AWFY | Go ms | PyPy/Go | stock/Go | Lucifer/Go | Lucifer/PyPy | Lucifer/stock |
|---|---|---|---|---|---|---|
| Bounce | 35.2 | 1.19† | 59.6 | 4.64† | 3.91† | 0.079† |
| CD | 106† | 2.69† | 30.8† | 10.7† | 3.97† | 0.342 |
| DeltaBlue | 39.9† | 2.15† | 20.7† | 15.2† | 7.1† | 0.734† |
| Havlak | 228† | 2.55† | 20.6† | 12.4† | 4.88† | 0.606 |
| Json | 50.4† | 2.46† | 21.9† | 7.9† | 3.21† | 0.36† |
| List | 24.8 | 13.3 | 51.7 | 11.3† | 0.846† | 0.218† |
| Mandelbrot | 47 | 1.16 | 34.5 | 1.17 | 1.01 | 0.0339 |
| NBody | 23.7† | 3.3† | 98.7† | 14.8† | 4.48† | 0.15† |
| Permute | 24.8† | 7.77† | 99.9† | 41.4† | 5.32† | 0.414† |
| Queens | 17.4† | 5.79† | 69.1† | 19† | 3.28† | 0.275† |
| Richards | 89.4† | 2.19† | 59.7† | 12.1† | 5.54† | 0.203† |
| Sieve | 36.2† | 3.79† | 71.4† | 8.68† | 2.29† | 0.122† |
| Storage | 482 | 0.647† | 4.41† | 3.26 | 5.04† | 0.741† |
| Towers | 18.3† | 15† | 89.9† | 22.7† | 1.51† | 0.253† |

## Pinned pyperformance classification and baseline

Apply the lifetime rule first, then upstream application tags, then measured native share. Below 5% goes on card 1. A missing profile goes in the unmeasured guard group on card 4, with no vote. The locked release excludes dask. The library has 97 manifest IDs including both startup variants. A multi-task program contributes the sum of per-task times on each arm only when every constituent is present. Ratios marked † use final-five values. Percentages near the 5% and 50% cuts are sensitive to sampling and unwind depth. Lucifer/stock was 0.821× (4/37) on strictly settled held-outs and 1.06× (37/37) on final-five diagnostics. Held-out Lucifer/PyPy on the latter basis was 3.93× (36/37). The native-majority and mixed time ratios to stock were 2.26× (20/20) and 1.95× (27/27). Parentheses give paired manifest coverage. [Manifest reader](tools/bench/corpus) · [Pinned artifacts](tools/bench/corpus.lock.json)

| Manifest | Card | Stock native % | Lucifer/stock | Lucifer/PyPy | PyPy/stock |
|---|---|---|---|---|---|
| 2to3 | 3 short | — | 5.15 | 1.42 | 3.62 |
| argparse | 1 held out | 2.72 | 2.69† | 1.98† | 1.36† |
| argparse_subparsers | 1 held out | 4.13 | 1.47† | 0.917† | 1.61† |
| async_generators | 1 held out | 0 | 3.15† | 5.08† | 0.621† |
| async_tree | 4 mixed | 24.3 | 2.13 | 1.6 | 1.33 |
| async_tree_cpu_io_mixed | 4 mixed | 49.3 | 4.82 | 3.87 | 1.25 |
| async_tree_cpu_io_mixed_tg | 4 majority | 50.3 | 5.01 | 4.11 | 1.22 |
| async_tree_eager | 4 mixed | 23.3 | 2.51 | 0.873 | 2.87 |
| async_tree_eager_cpu_io_mixed | 4 majority | 62.3 | 5.7 | 3.41 | 1.67 |
| async_tree_eager_cpu_io_mixed_tg | 4 majority | 53 | 5.07 | 4.03 | 1.26 |
| async_tree_eager_io | 4 mixed | 20.7 | 1.91 | 2.19 | 0.871 |
| async_tree_eager_io_tg | 4 mixed | 28.4 | 2.1 | 2.58 | 0.812 |
| async_tree_eager_memoization | 4 mixed | 20.6 | 3.56 | 1.87 | 1.91 |
| async_tree_eager_memoization_tg | 4 mixed | 27.3 | 3.54 | 2.69 | 1.32 |
| async_tree_eager_tg | 4 mixed | 20.8 | 2.54 | 1.73 | 1.47 |
| async_tree_io | 4 mixed | 22 | 1.97 | 2.24 | 0.88 |
| async_tree_io_tg | 4 mixed | 23.2 | 2.03 | 2.53 | 0.804 |
| async_tree_memoization | 4 mixed | 22.4 | 2.31 | 1.8 | 1.29 |
| async_tree_memoization_tg | 4 mixed | 20.8 | 2.24 | 1.76 | 1.28 |
| async_tree_tg | 4 mixed | 20.2 | 2.47 | 1.87 | 1.32 |
| asyncio_tcp | 4 mixed | 14.4 | 1.23 | 0.192 | 6.43 |
| asyncio_tcp_ssl | 4 majority | 78.5 | 5.95 | 1.23 | 4.85 |
| asyncio_websockets | 4 majority | 97.6 | 1.03 | 0.916 | 1.12 |
| base64 | 1 held out | 4.56 | 0.922† | 4.69† | 0.197† |
| bpe_tokeniser | 1 held out | 0.0254 | 0.672† | 2.29† | 0.288 |
| chameleon | 2 app | — | 1.73† | 8.69† | 0.199† |
| chaos | 1 held out | 0.936 | 0.427† | 6.5† | 0.0658† |
| comprehensions | 1 held out | 0 | 1.11† | 3.34† | 0.331† |
| concurrent_imap | 4 mixed | 27.1 | 4.82 | 2.65 | 1.82 |
| coroutines | 1 held out | 0 | 1.37† | 2.59† | 0.527† |
| coverage | 1 held out | 4.67 | 3.03† | 14.4† | 0.211† |
| crypto_pyaes | 1 held out | 0 | 0.667† | 17.4† | 0.0383† |
| dask | 4 unmeasured | — | — | — | — |
| deepcopy | 1 held out | 0.446 | 1.26† | 3.75† | 0.336† |
| deltablue | 1 held out | 0 | 0.941† | 5.45† | 0.173† |
| django_template | 2 app | — | 1.2† | 8.96† | 0.134† |
| docutils | 2 app | — | 2.35 | 2.31† | 1.01† |
| dulwich_log | 4 mixed | 24.2 | 3.58 | 6.2 | 0.577 |
| fannkuch | 1 held out | 0 | 0.923† | 6.83† | 0.135† |
| fastapi | 2 app | — | 2.44† | — | — |
| float | 4 mixed | 11.6 | 0.423 | 3.28 | 0.129 |
| gc_collect | 4 majority | 93.5 | 1.29 | 0.495 | 2.61 |
| gc_traversal | 4 majority | 95.4 | 1.8 | 0.727 | 2.48 |
| generators | 1 held out | 0 | 1.63† | 2.65† | 0.615† |
| genshi | 2 app | — | 2.72† | 4.62† | 0.589† |
| go | 1 held out | 0.88 | 0.771† | 0.845† | 0.912† |
| hexiom | 1 held out | 0 | 0.718† | 2.39† | 0.301† |
| html5lib | 2 app | — | 2.12† | 4.9† | 0.432† |
| json_dumps | 4 majority | 73.1 | 2.79 | 6.08 | 0.458 |
| json_loads | 4 majority | 88.7 | 2.65 | 9.9 | 0.268 |
| logging | 4 mixed | 7.61 | 1.21 | 3.8 | 0.317 |
| mako | 2 app | — | 2.06† | 4.42† | 0.466† |
| mdp | 1 held out | 2.02 | 3.52 | 1.31 | 2.69 |
| meteor_contest | 1 held out | 0 | 3.12† | 8.43† | 0.37† |
| nbody | 1 held out | 0 | 0.386† | 5.83† | 0.0661† |
| networkx | 1 held out | 3.01 | 1.14† | 1.37† | 0.836† |
| networkx_connected_components | 1 held out | 0 | 1.11† | 1.13† | 0.981† |
| networkx_k_core | 1 held out | 0 | 1.46 | 1.87† | 0.774† |
| nqueens | 1 held out | 0 | 1.17† | 4.82† | 0.242† |
| pathlib | 4 mixed | 41.7 | 1.24 | 2.71 | 0.456 |
| pickle | 4 majority | 100 | 1.77 | 1.08 | 1.64 |
| pickle_dict | 4 majority | 99.1 | 1.27 | 0.309 | 4.12 |
| pickle_list | 4 majority | 99.4 | 1.23 | 0.329 | 3.75 |
| pickle_pure_python | 4 mixed | 12.9 | 1.39 | 25.8 | 0.054 |
| pidigits | 1 held out | 0 | 1.27† | 1.73† | 0.734 |
| pprint | 1 held out | 2.67 | 2.09† | 10.4† | 0.201† |
| pyflate | 1 held out | 0.523 | 1.24† | 6.2 | 0.2† |
| python_startup | 3 short | — | 2.05 | 1.14 | 1.8 |
| python_startup_no_site | 3 short | — | 1.86 | 0.846 | 2.2 |
| raytrace | 1 held out | 0.612 | 0.464† | 15.9† | 0.0291† |
| regex_compile | 1 held out | 1.66 | 2.13† | — | — |
| regex_dna | 4 majority | 100 | 0.745 | 1.69 | 0.44 |
| regex_effbot | 4 majority | 93.2 | 1.68 | 1.75 | 0.957 |
| regex_v8 | 4 majority | 87.1 | 4.21 | 4.32 | 0.974 |
| richards | 1 held out | 0 | 0.182† | 4.99† | 0.0365† |
| richards_super | 1 held out | 0 | 0.196† | 8.63† | 0.0227† |
| scimark | 4 mixed | 19.6 | 0.125 | 7.66 | 0.0163 |
| spectral_norm | 1 held out | 0 | 0.096 | 2.66† | 0.0354† |
| sphinx | 2 app | — | 2.66 | 1.41† | 1.88† |
| sqlalchemy_declarative | 4 mixed | 8.36 | 3.03 | — | — |
| sqlalchemy_imperative | 4 mixed | 9.68 | 2.16 | 3.51 | 0.617 |
| sqlglot_v2 | 1 held out | 0.495 | 2.08† | 2.92† | 0.711† |
| sqlglot_v2_optimize | 1 held out | 0 | 2.57† | 1.48† | 1.73† |
| sqlglot_v2_parse | 1 held out | 0.562 | 1.23† | 1.91† | 0.647† |
| sqlglot_v2_transpile | 1 held out | 0 | 1.5† | 1.51† | 0.99† |
| sqlite_synth | 4 majority | 79.5 | 3.67 | 1.73 | 2.11 |
| sympy | 4 mixed | 6.89 | 2.64 | 5.71 | 0.462 |
| telco | 4 majority | 60.4 | 2.6 | 3.75 | 0.694 |
| tomli_loads | 1 held out | 3.01 | 0.921 | 2.1 | 0.438 |
| tornado_http | 2 app | — | 3.62† | 1.46† | 2.47† |
| typing_runtime_protocols | 4 mixed | 12.8 | 2.51 | 0.844 | 2.97 |
| unpack_sequence | 1 held out | 0 | 0.946† | 509† | 0.00186† |
| unpickle | 4 majority | 88.2 | 1.9 | 0.9 | 2.12 |
| unpickle_list | 4 majority | 93.5 | 1.5 | 0.545 | 2.74 |
| unpickle_pure_python | 4 mixed | 8.83 | 1.64 | 11.8 | 0.139 |
| xdsl | 4 mixed | 5.79 | 2.29 | 14.4 | 0.159 |
| xml_etree | 4 majority | 55 | 2.05 | — | — |

## Serving and render attribution

| Server CPUs / client | Runtime | Median req/s | Range, 3 servers | Errors | p99 ms | × stock |
|---|---|---|---|---|---|---|
| flask.1 | cpython | 2189.3 | 2185.1–2195.8 | 0 | 7.56e+03 | 1 |
| flask.1 | lucifer | 583.7 | 580.1–592.9 | 0 | 8.01e+03 | 0.267 |
| flask.1 | pypy | 8490.1 | 8157.3–8548.7 | 0 | 146 | 3.88 |
| flask.8 | lucifer | — | insufficient disjoint CPUs | — | — | — |
| flask.8.shared | cpython | 8501.9 | 8390.4–8567.5 | 0 | 34.3 | 1 |
| flask.8.shared | lucifer | 3448.1 | 3405.4–3534.8 | 0 | 61.8 | 0.406 |
| flask.8.shared | pypy | 2893.9 | 2826.2–2922.1 | 0 | 71.3 | 0.34 |

The extremes of the three fresh servers on each runtime bound the observed throughput ratios at flask.1 0.264–0.271×, S=2.71% and flask.8.shared 0.397–0.421×, S=5.99%. This unpaired envelope is provisional for change gates.

The test allocation leaves four logical CPUs for a server after reserving disjoint client cores. The supplemental eight-CPU point shares CPUs with the client. The quiet 26 November daily reported stock 2,612 / 10,234 req/s and Lucifer 536 / 3,376.5 req/s at one/eight CPUs, using cached stock controls. The eight-disjoint release comparison needs a fresh quiet run. [Daily web table](results/status-2026-11-26/summary.md)

| Operation | Runtime | Render/s | M ins/op | M cycles/op | JIT % | Interp % | C % | Ext % | Kernel % | Unknown % |
|---|---|---|---|---|---|---|---|---|---|---|
| flask.1.shared.profile | cpython | — | 1.52 | 1.93 | 0 | 31.3 | 63.2 | 0.292 | 5.18 | 0 |
| flask.1.shared.profile | lucifer | — | 4.3 | 7.83 | 30.3 | 4.11 | 55.1 | 0.0986 | 10.4 | 0 |
| flask.1.shared.profile | pypy | — | 0.39 | 0.495 | 0 | 1.46 | 55.1 | 0 | 16.6 | 26.8 |
| django_template | cpython | 18.5† | 395 | 230 | 0 | 41.1 | 58.9 | 0 | 0 | 0 |
| django_template | lucifer | 15.3† | 438 | 279 | 33.4 | 1.62 | 64.4 | 0 | 0.54 | 0 |
| django_template | pypy | 137† | 56.3 | 30.9 | 0 | 0 | 55.2 | 0 | 1.86 | 43 |
| mako | cpython | 49.4† | 159 | 83.9 | 0 | 26.9 | 72.5 | 0 | 0.597 | 0 |
| mako | lucifer | 24† | 360 | 161 | 29.9 | 0 | 69.5 | 0 | 0.546 | 0 |
| mako | pypy | 106† | 61.1 | 37.7 | 0 | 1.33 | 80.1 | 0 | 0.663 | 18 |

Lucifer used 438 million instructions per Django render against 395 million on stock. Mako used 360 million against 159 million. Runtime C took 64% and 70% of Lucifer’s sampled cycles respectively. The profiled Flask server and client share one CPU. The CSV includes operation counts and the other application paths.

## Short programs and boundary controls

The six-command CLI geomean was 3.89× (6/6) of stock and the startup geomean was 2.16× (3/3). The two boxed-call controls have their own per-call denominator.

| Program | Stock ms/process or ns/call | Lucifer/stock | PyPy/stock |
|---|---|---|---|
| cli.black | 471 | 4.31 | 3.6 |
| cli.isort | 138 | 3.49 | 1.89 |
| cli.markdown | 122 | 4.38 | 1.75 |
| cli.pycodestyle | 880 | 3.8 | 2.2 |
| cli.pyflakes | 766 | 1.9 | 2.17 |
| cli.pygments | 288 | 7.27 | 3.12 |
| startup.import_stdlib | 104 | 2.62 | 1.35 |
| startup.python_startup | 14.8 | 2.05 | 1.8 |
| startup.python_startup_no_site | 10.4 | 1.86 | 2.2 |
| boundary.cmath.isclose | 97.8 | 1.86 | 0.522 |
| boundary.cmath.isfinite | 59.5 | 2.88 | 0.0527 |

## Settling and compiler activity

| Runtime | AWFY settled / observed | Held-out tasks | Application paths | Replays with post-onset kills / counted |
|---|---|---|---|---|
| cpython | 12/14 | 14/50 | 5/12 | — |
| lucifer | 4/14 | 17/50 | 3/12 | 17/24 |
| pypy | 5/14 | 7/50 | 0/12 | — |
| go | 4/14 | — | — | — |

| Lucifer trace | First steady op | Warm ms | Compile ms | Later rebuilds / kills |
|---|---|---|---|---|
| awfy.CD | 5 | 4.61e+03 | 161.6 | 17 / 14 |
| pyperformance.django_template | unsettled | — | 225.4 | — |
| pyperformance.sphinx | 3 | 1.21e+04 | 3536 | 675 / 672 |
| flask.1 | unsettled | — | 4651 | — |
| flask.8.shared | 29313 | 1.1e+04 | 6123 | 158 / 153 |

## Change gates and repeated-run noise

Use five interleaved fresh base/change pairs on the nominated workload and recheck held-outs. For an unchanged-runtime ratio with observed range [lo, hi], use S = hi/lo − 1 as the empirical noise floor, with the floors below. This range describes the sample. Five independent paired wins above the required threshold give a one-sided sign-test p = 1/32 under exchangeability. A missing pair, a new incorrect result or lost settling coverage prevents a progress claim. Freeze the base stock classification and input sizes for a change comparison. The release targets apply separately.

| Representative | Metric | Paired n/5 | Lucifer/stock range | S |
|---|---|---|---|---|
| awfy.Bounce | final_s † (1 settled pair) | 5 | 0.0756–0.0888 | 17.4% |
| pyperformance.argparse_subparsers | final_s † (0 settled pairs) | 5 | 1.53–1.79 | 17.1% |
| pyperformance.tomli_loads | final_s † (2 settled pairs) | 5 | 0.923–0.976 | 5.75% |
| pyperformance.django_template | final_s † (0 settled pairs) | 5 | 1.22–1.46 | 19.5% |
| pyperformance.django_template | cycles_per_unit | 5 | 1.2–1.27 | 5.96% |
| cli.markdown | seconds | 5 | 4.32–4.57 | 5.7% |
| startup.python_startup | seconds | 5 | 2.07–2.22 | 7.46% |
| boundary.cmath.isclose | seconds | 5 | 1.65–2.04 | 23.5% |
| boundary.cmath.isfinite | seconds | 5 | 2.44–2.9 | 18.6% |
| pyperformance.asyncio_tcp_ssl | seconds | 5 | 6.06–6.17 | 1.85% |
| awfy.Bounce | first_steady_op | 1 | 6–6 | — |
| pyperformance.argparse_subparsers | first_steady_op | 0 | — | — |
| pyperformance.django_template | first_steady_op | 0 | — | — |
| pyperformance.tomli_loads | first_steady_op | 2 | 1.5–2 | 33.3% |

Repeated Lucifer warm-wall ranges, conditional on reaching the band, were awfy.Bounce 1/5, 810–810 ms · pyperformance.argparse_subparsers 0/5 · pyperformance.django_template 0/5 · pyperformance.tomli_loads 2/5, 3.07e+03–5.94e+03 ms. Fewer than five successes leave the warm-wall noise bound unresolved. Total compiler-time ranges included awfy.Bounce 11.9–13.6 ms and pyperformance.django_template 230–241 ms.

Select the smallest SHA-256 of a single-task stock program ID per group among measured programs, independently of candidate speed. AWFY uses the bare name. Both boundary controls repeat. A further single-task held-out chosen by the same hash from previously settled pairs checks whether a positive settling claim repeats. An unstable final-five diagnostic cannot qualify a steady-time win. The Flask table gives its independent three-server spread.

**1.** Lower the held-out time ratio and the nominated compute ratio by at least max(5%, S). Preserve paired coverage in both suites and keep any slowdown in the other suite within its observed noise. Release needs ≤1× PyPy and ≤2× Go on verified compute. **2.** Raise req/s by max(10%, S) at both disjoint CPU counts with zero errors, correct responses and stable p99. For render work, lower cycles/render by max(5%, S) with a matching throughput gain and a named attribution change. Release needs ≥1.5× stock at both points, ≥4× scaling and p99 no worse than stock.

**3.** Lower the nominated whole-process ratio by max(5%, S), with no resolved regression in either the six CLI or three startup rows. Release requires every row ≤1× stock. **4.** Lower time/operation on an unchanged native-majority application by max(10%, S), with stable bulk/native guard coverage. A boundary-only effect can establish a microbenchmark gain. Transfer requires an application result. **5.** Reach the stable band at least one whole measurement batch earlier and reduce warm wall time by at least the larger of 10% of the base time and the observed absolute warm-wall range. Require five comparable settled pairs, no extra post-onset kills/rebuilds and no increase in compile time larger than its base repeat range. A previously unsettled row must settle in all five changed runs to count as recovered.

## Coverage and verification

The nine daily reservations took 72.2 minutes including their waits. The longest took 15.8 minutes. The CSV contains 715 observations across the five cards. The separate repair and repeatability reservation took 19.7 minutes and produced 130 repeat observations. The baseline used CPython 3.14.10t with the GIL off, PyPy 7.3.23 (Python 3.11.15) and the verified Go ports built with Go 1.27.3 (port source tree `02d94aef0760`). With the runtime paths and prefixes set, `tools/scorecard --runtimes cpython,lucifer,pypy,go` repeats the daily. `--repeatability RUN` adds the paired experiment. [Binary fingerprints and durations](build/scorecard/run-a7dmqk6d/run.json)

The driver was developed during the baseline. Saved series supplied the corrected process classification and warning-path normalization. Two stock application workers and PyPy’s AWFY compiler diagnostics were rerun separately. All other baseline timings come from their original workers. There was one full four-runtime run. The fixed eight- or ten-value windows establish stability only through the end of observation. PyPy JIT PCs without a symbol stay in the unresolved attribution column.

PyPy failed the pinned checks on FastAPI (missing pydantic-core), SQLAlchemy declarative (mapping error), regex_compile (stderr differs) and xml_etree (different task names). The corpus lock excludes dask on all runtimes. The app/CLI checks cover these fixtures. Full ecosystem compatibility and a Java comparison are outside this baseline.

Two specification checks failed before implementation. All seven focused checks passed, including rederiving the settling decisions from the saved series. Three nearby kernel programs passed in each of plain, JIT and JIT-deopt. The harness gate passed. There were 17 reservations and three nested kernel steps, counting the initial build retry. [Red](build/scorecard/red.log) · [Green](build/scorecard/green.log) · [Kernel modes](build/scorecard/kernel.log) · [Harness](build/scorecard/harness.log)
