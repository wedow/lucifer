---
id: luc-qsw6
status: open
deps: [luc-s6m7, luc-m6tn]
links: []
created: 2026-11-30T06:10:07Z
type: task
priority: 1
parent: luc-dpqt
tags: [perf, web, gc, threads]
---
# web: 8-CPU Flask/FastAPI scaling via trace-tree JIT, allocation sinking, and GC pause reduction

Attack the real 8-CPU Flask bottlenecks identified by Kill-Test 2 perf attribution (STW GC pauses 10.9% wall time, single-thread EvalFrameDefault/mimalloc/frame/dict 37.8%, Store.lock hold duration): compile hot WSGI/ASGI request paths (Flask/Werkzeug/Jinja2/FastAPI) through the trace-tree JIT, cut GC trigger rate via trace allocation sinking, and evaluate adaptive free-threaded GC thresholds and pause reduction.

## Acceptance Criteria

Paired 1-CPU and 8-CPU wrk benchmarks on tools/bench/web/app.py show >= 2.0x throughput over stock 3.15.2t at 1 CPU and >= 1.5x at 8 CPUs with lower p99 latency and exact bench check parity.

