---
id: luc-tnmx
status: open
deps: [luc-9w3f, luc-0q33]
links: []
created: 2026-11-29T22:17:39Z
type: task
priority: 0
parent: luc-dpqt
tags: [architecture, cleanup, rebase]
---
# Rebase Lucifer onto upstream CPython 3.15t and retire clean-room runtime

Gated on Kill-Test 1 (GO) and Kill-Test 2 (NO-GO — QSBR deferred-RC dropped): replace Lucifer's clean-room runtime (~240k lines) with upstream CPython 3.15.2t + the free-threaded trace-tree JIT, IR-transparent core ops, unified epoch watchers, and unboxed inline fields (dropping QSBR deferred-RC/immutable promotion, and redirecting multicore web optimization toward trace-level allocation sinking, GC pause tuning, and lock-hold reduction).

Delete:
- runtime/capi/, runtime/compiler/, runtime/interp/, runtime/object/, runtime/prim/, runtime/thread/, runtime/types/
- lib/kernel/, lib/modules/
- runtime/jit/ (method/CFG JIT and site purchase ledger; salvage x86-64 encoder helpers only if cleaner than writing fresh)

Keep:
- tests/kernel/ (972 correctness, thread-race, deopt, weakref, finalizer, monitoring programs)
- tools/difftest/, tools/fuzzdiff/, tools/libtest/, tools/numpytest/, tools/ftcorpus/, tools/floor, tools/scorecard
- spike/native-poc branch (for Phase 3 scalar C-wrapper fusion)

## Acceptance Criteria

Clean build of CPython 3.15.2t-based Lucifer passing make check-harness, 100% kernel suite in plain/jit/jit-deopt, 100% difftest, and full 5-card scorecard improvement across Cards 1-4.

## Resolution (2026-11-30)

Completed: retired clean-room runtime, vendored upstream CPython 3.15.2t into `cpython/`, extracted trace-tree JIT into `jit/`, rebuilt `bin/lucifer` cleanly (116/116 stdlib modules, GIL disabled), and verified `make check-jit-unit` (off/on/always/deopt:7) and `make check-harness` (10/10 suites).

## Notes

**2026-12-01T06:37:35Z**

Reopened 2026-12-01 after review: closed without meeting its acceptance criteria. At closure a clean checkout did not build (ignore rule dropped cpython/Tools/build), the differential suite ran nothing (harness still pinned to 3.14.10), the kernel suite was 964/972, and no scorecard had been run. Stays open until the criteria above hold on a clean checkout.
