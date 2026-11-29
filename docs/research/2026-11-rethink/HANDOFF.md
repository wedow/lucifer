# Handoff: November 2026 rethink (parked 2026-11-29)

The project is parked. This file is the entry point for whoever resumes it.

## The bar (owner, 2026-11-27)

Lucifer's goal is still a drop-in `python3` with CPython 3.14t semantics. The bar it is measured against changed:

- Long-running pure-Python code competitive with Go and Java, not just PyPy.
- Short programs (CLI, startup) no slower than stock CPython.
- Threaded web apps (Flask) well above stock CPython.
- Full compatibility with the CPython ecosystem, including native extensions.

The owner believes PyPy-class performance and beyond is reachable, but not from the repo as it stands. Any part may be replaced: interpreter, C layer, object model, Python-written builtins.

## Where master stands

Master is green. The landings this period:

- `291c3edd`: compiled field reads take references to objects owned by another thread. This was Flask's never-settling JIT loop.
- `1a557667`: red-gate fixes.
- `ee5a90df` and `664110df`: the scorecard daily and its statistics.

Baseline from the 2026-11-28 daily, time ratios with 95% intervals:

| Card | Lucifer | Bar |
|---|---|---|
| 1. AWFY vs Go | 9.92x (9.0–10.6) | ≤2x |
| 1. AWFY vs PyPy | 3.21x | ≤1x |
| 1. Held-out real Python vs stock | 1.03x | ≤0.35x |
| 2. Flask throughput vs stock | 0.268x on 1 CPU, 0.399x on 8 | ≥1.5x |
| 3. CLI / startup vs stock | 3.87x / 2.47x | ≤1x |
| 4. Native-heavy vs stock | 2.41x majority, 1.96x mixed, 3.21x boundary | no regression |
| 5. JIT churn after warm-up | 92/111 programs churn (PyPy 76/107) | |

The JIT is fast only on AWFY-style loops. On held-out real programs it runs at about stock CPython speed. Startup, CLI and native-heavy work are all slower than stock.

## What the experiments showed

Each report is in this directory. Evidence links inside them point at scratch trees that were not committed, so treat those links as references only.

| Report | Result |
|---|---|
| [flask-diag](flask-diag.md) | Why Flask never settles: compiled field reads refused objects owned by another thread. Fixed in `291c3edd`. Exits per request fell from 42.6 to 33; throughput stayed flat. |
| [plan-1](plan-1.md), [plan-2](plan-2.md) | First-principles rethink and the native-boundary plan. |
| [native-boundary-brief](native-boundary-brief.md) | The owner's brief on optimizing across the native boundary. |
| [native-poc](native-poc.md) | Fusing a call across an unmodified, stripped `.so`: 22.66 ns vs 143.96 ns (0.16x). Install cost about 11 ms. |
| [region-spike](region-spike.md) | A region compiler built on stock 3.14t: slower than stock on Richards, a win on List. Not a path forward by itself. |
| [abi-survey](abi-survey.md), [csv](abi-survey-packages.csv) | Of the top 200 packages, 6 publish abi3t wheels and 88 need porting. 23 projects compile against numpy, 2 against scipy, none against pandas internals. |
| [abi3t-boundary](abi3t-boundary.md) | Unchanged abi3t wheels (watchfiles, BLAKE3) pass their tests with the object header moved. A free object model behind abi3t is feasible: 5.6k–13.3k lines plus tests. |
| [pandas-fusion](pandas-fusion.md) | `s*2.0+1.0` on a 64 MiB Series goes from 225.91 to 98.03 ms (−57%). No gain on reductions. |
| [retarget-315](retarget-315.md) | Sizing for moving the base to CPython 3.15t, by area. A 3.15t oracle was built locally; it was not committed. |
| [scorecard](scorecard.md), [scorecard-stats](scorecard-stats.md), [daily-scorecard](daily-scorecard.md) | Design of the five-card daily. |

Spike code is pushed as branches `spike/native-poc`, `spike/abi-survey`, `spike/abi3t-boundary` and `spike/pandas-fusion`. None of them is meant to merge as is.

## Proposed direction (not yet approved)

The owner had not decided when the project was parked. The coordinator's recommendation:

1. Retarget the base to CPython 3.15t.
2. Add an abi3t boundary, so stable-ABI extensions see opaque objects.
3. Then run in parallel:
   - a new object model behind that boundary;
   - our own numpy, keeping numpy's C-API for the packages that compile against it;
   - our pandas and scipy on our numpy's faster internal interface, swapped in by the loader;
   - the cross-boundary optimizer from native-poc, with install-time caching.

Extensions built for the cp314t layout stay supported through the existing boundary while this happens.

## Open questions for the owner

1. Approve, change or reject the direction above. In particular: retarget to 3.15t first, or build the abi3t boundary on 3.14t?
2. A new object model: replace the current one, or build next to it and switch over?
3. Ownership of numpy, pandas and scipy: fork upstream and adapt, or rewrite against their test suites?
4. Card 5's "zero churn" target fails even for PyPy. Keep it, or judge churn relative to PyPy?
5. Which lanes go to Claude builders and which to codex? Lucifer builds had been Opus-only, but codex was used for diagnosis and spikes this period.

## Queued tickets and leftovers

- `luc-pl2m`: uncounted frame references.
- `lt-crb9`; item 4 stage 5; item 5 stage 5. These were all queued before the rethink and may be superseded by it.
- The nightly daily chain still runs the Lucifer scorecard daily after the Smalltalk one, and fills the README table.

## Working rules carried over

- Size work in lines, never in time.
- No benchmark-specific optimizations and no behaviour flags or environment switches.
- Every reported change needs 95% intervals that don't overlap; use hyperfine or pyperf for the statistics.
- Never commit details of the local environment (machine paths, host names, local tools). The pre-push hook checks for these.
