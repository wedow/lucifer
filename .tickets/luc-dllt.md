---
id: luc-dllt
status: open
deps: []
links: []
created: 2026-11-30T06:10:07Z
type: task
priority: 0
parent: luc-dpqt
tags: [jit, correctness, conformance]
---
# jit: pass tests/kernel and difftest in jit and jit-deopt lanes

Bring tests/kernel (921 binary-level programs) and tests/diff (193 programs) to 100% pass on bin/lucifer across off, on, always (-X lucifer_jit=always), and deopt (-X lucifer_jit=always -X lucifer_stress=deopt:7) against stock CPython 3.15.2t. Fix every recorder abort/stack-restore bug, mid-trace deoptimization mismatch, inline tagged-int boundary bug, and refcount leak uncovered by the corpus.

## Acceptance Criteria

make check-jit-unit, make check-jit (difftest always + deopt), and make check-kernel / make check-kernel-jit pass with zero regressions vs -X lucifer_jit=off.


## Notes

**2026-12-01T10:15:44Z**

2026-12-01, first real numbers (master 24f33dae, harness now runs programs; the earlier 964/972 compared two 'Bad magic number' errors). Kernel, 965 checks: jit-off 958, plain 952, jit 945, jit-deopt 907. Differential, 193 programs: always 158 PASS, 34 ERROR, 1 CRASH; deopt 0 run. Causes are split into luc-8tit (segfaults), luc-xt58 (method-descriptor calls), luc-pyda (forced deopt), luc-gi5r (signals), luc-oagh (tracing), luc-oylv (object lifetime), luc-lr41 (unattributed), luc-z8mw (flag validation). The 7 jit-off failures are harness work: luc-bwto.

**2026-12-02T17:10:31Z**

2026-12-02: kernel and differential corpora on master after the method-descriptor and forced-deopt fixes (before the start-up crash fix), against 965/193 the day before. Default mode: kernel 958 of 966 (was 950), differential 193 of 193. Forced JIT: kernel 949 (was 945), differential 193 (was 159). Forced deopt: kernel 948 (was 908), differential 193 (was not runnable). Failing in the default mode: entry_frame_end, entry_tools_midcall, jit_namespace_collect_threads, jit_unpack_dispatch, kernel_stack_depth (luc-0x1o), threads_deferred_returns, threads_iter_exhaust, trace_midloop_inlined_loop. Forced JIT adds ast_module, branch_not_taken_midloop, gen_adopt_closure_release, jit_namespace_collect, jit_slow_path_counts, threads_cache_churn, threads_entry_pending (luc-gi5r), tools_toggle_points, trace_midloop. Forced deopt has those without entry_frame_end and jit_unpack_dispatch, plus iter_fast_paths, threads_delegation, threads_kill_under_calls. The run shared a loaded host, so the threads_ programs need a second look before they count as bugs.
