# Scorecard daily

The replacement is executable at `the daily runner script`. The live entry point and daily chain remain installed. Branch `luc-daily-scorecard` includes scorecard runner `bf99280a` and uses the verified Go port at source tree `02d94aef0760`.

## Nightly order

1. Honor the chain’s date claim or claim the date for a standalone run. Fetch and build a fresh detached checkout of `origin/master`, the pinned Go ports and the locked benchmark corpus.
2. Run fast-float, blocking, writable globals, C-API, full kernel, both full JIT kernel lanes, embedding and JIT/differential checks. Record the ABI inventory and suite counts. Saturday runs all installed Lib/test modules and Sunday runs every NumPy shard. The README carries the actual date of each weekly count.
3. On Monday, refresh stock’s expected outputs and loop counts. Keep the previous complete calibration if stock fails. Measure stock and PyPy performance fresh every day.
4. Measure all five cards across Lucifer, stock CPython 3.14t, PyPy and the applicable Go ports. Single-core work uses the assigned core. Flask throughput and attribution use separate server processes. The exclusive chain hold makes its CPU set available for disjoint client and server placement.
5. Write the headline, detail and attribution tables, Gates and Problems to the dated Markdown and CSV record. Rewrite the README from the newest CSV. Publish the record alone on top of current master and notify the owner, including failed gates. The daily returns a failing status after recording correctness failures.

The separate post-publication conformance floor in the previous launcher is outside this replacement. The floor tool and its baselines remain available. The calibration keeps all 202 corpus entries that the floor consumes.

## Verification

The code, result files and README on the branch match the tested revision. Later commits update the workflow notes and ticket.

The November 26 baseline reproduces all 715 archived observations, with gate counts from the separate correctness run on that date. Replaying the original raw data produced an identical CSV. A one-time note in the archived Markdown identifies the source of its correctness results.

The first trial exposed a scoped launcher that depended on a variable absent in clean-environment kernel tests. It also placed Unix sockets under a path longer than the OS limit. The corrected launcher restores the incoming environment after entering the memory scope, and the trial gives workers a short temporary directory. A direct comparison on this checkout also found that under the shell's C.UTF-8 locale CPython uses surrogateescape for stdin/stdout and Lucifer uses strict.

## Full trial

The dry run used `DAILY_TAG=2026-11-27`, `DAILY_REF=luc-daily-scorecard` at `c1a344cc`, and `DAILY_DRY_RUN=1`. It ran from 2026-11-26T22:56:52+00:00 to 2026-11-27T00:28:41+00:00, **1 h 31 min 49 s** including queue waits. The 9 scorecard arms took 73.5 minutes. All four requested runtimes and five cards contributed to the 715 detail rows. The trial produced the README, both summary files, gate logs and raw measurements. Publishing and ntfy were disabled. Exit status was `1`.

[Markdown](build/daily-scorecard/run-2026-11-27-3040904/results/scorecard-2026-11-27/summary.md) · [CSV](build/daily-scorecard/run-2026-11-27-3040904/results/scorecard-2026-11-27/summary.csv) · [trial README](build/daily-scorecard/run-2026-11-27-3040904/README.md) · [run log](build/daily-scorecard/e2e.log).

The one-CPU Flask comparison has no score because stock reported one request error. Lucifer completed that run with zero errors. Eight disjoint server CPUs were unavailable in the shared allocation. The shared-client diagnostic remains visible in the detail table. The chain’s exclusive CPU layout and weekend jobs were not timed in this trial. The November 21 Lib/test run took 28 minutes, and the November 15 NumPy run took 41½ minutes. Adding the longer historical run to the measured weekday time leaves about 3 h 47 min of the six-hour ceiling. The schedule and failure handling passed fixture tests.

Monday’s stock calibration was also run against the trial checkout in **19 min 33 s**. It regenerated all 202 oracle checks with identical expected outputs and recalibrated 65 loop counts. Its output is in [trial scratch](build/daily-scorecard/run-2026-11-27-3040904/build/daily-scorecard/reference-trial.json).

The normal tool suite passed `make check-harness` (133 checks). The seven nearby kernel programs passed all 13 checks in each of the plain, JIT and JIT-deopt lanes (39 total). The independently checked record includes all five scorecard sections, CPU attribution, failed and unsettled rows, the gate CSV results, dated README rows and no private paths. `bash -n` passed.

Two correctness gates failed in the trial.

- `check-kernel` (fail) exit 2, stdio
- `check-kernel-jit` (fail) exit 2, remaining jit-deopt lane exited 1, stdio

### Trial headline

| Card | Lucifer | Paired / observed | Target | Change since yesterday |
|---|---|---|---|---|
| 1. Pure-Python compute / Held-out real Python programs | Go 1.85×, PyPy 1.06×<br>stock 0.696× | Go 2/14, PyPy 1/14<br>stock 4/37 | AWFY ≤2× Go and ≤1× PyPy time on all 14<br>Warm-suite bar ≤0.35× stock and ≤0.72× PyPy | Go -5.32%, PyPy +5.5%<br>stock coverage changed |
| 2. Flask throughput vs stock | 1 CPU —, 8 CPUs — | 1 CPU 0/1, 8 CPUs 0/1 | ≥1.5× stock at both counts, ≥4× scaling, zero errors, p99 ≤stock | 1 CPU —, 8 CPUs — |
| 3. Short programs vs stock | CLI 4.03×, startup 2.2× | CLI 6/6, startup 3/3 | Each CLI and startup program ≤1× stock time | CLI +3.61%, startup +2.1% |
| 4. Native-heavy programs vs stock | majority 2.32×, mixed 2.03× | majority 20/20, mixed 27/27 | ≥10% gain on a second wheel, no bulk regression; warm-suite bar ≤0.35× stock | majority +2.69%, mixed coverage changed |
| 5. Time to steady state | 21/77 settled | 55 unsettled, 1 unavailable | Track onset and compile cost; PLAN2 sets no numeric settling target | coverage changed |

### Trial README

| Metric | Score | Counts | Date |
|---|---|---|---|
| Pure-Python compute vs Go / PyPy | Go 1.85×, PyPy 1.06× | Go 2/14, PyPy 1/14 | 2026-11-27 |
| Held-out real Python programs vs CPython 3.14t | stock 0.696× | stock 4/37 | 2026-11-27 |
| Web (Flask, 1 and 8 CPUs) vs CPython 3.14t | 1 CPU —, 8 CPUs — | 1 CPU 0/1, 8 CPUs 0/1 | 2026-11-27 |
| Short programs (CLI, startup) vs CPython 3.14t | CLI 4.03×, startup 2.2× | CLI 6/6, startup 3/3 | 2026-11-27 |
| Native-heavy programs vs CPython 3.14t | majority 2.32×, mixed 2.03× | majority 20/20, mixed 27/27 | 2026-11-27 |
| Programs that reach steady state | 21/77 settled | 55 unsettled, 1 unavailable | 2026-11-27 |
| C-API functions implemented | 70.8% | 1,153 of 1,628 | 2026-11-27 |
| numpy test suite passing | 97.1% | 50,745 of 52,273 collected | 2026-11-15 |
| `Lib/test` passing, relative to CPython | 79.8% | 40,528 of CPython's 50,816 | 2026-11-21 |
| Kernel programs passing (worst measured mode) | 99.8% | 970 of 972, 3 modes (worst lane) | 2026-11-27 |
| Differential programs matching CPython (worst measured JIT mode) | 100.0% | 193 of 193, 2 modes (worst lane) | 2026-11-27 |

## Retirement

Removed `tools/status`, its integration-only tests, composite score reader, historical-delta reader and obsolete cached timings. `results/corpus-reference.json` retains only checks and loop counts from the old reference. Dated `results/status-*/` history, the scoreboard and independently used benchmark drivers remain.

## Branch commits

- `bf99280a` perf: separate runtime scores by workload
- `e48ddb0d` feat: publish per-card README scores
- `5fd36498` bench: keep the corpus oracle checks used by scorecards and the floor
- `00f3f7cc` feat: record daily and weekly correctness gates beside scorecards
- `42519e75` feat: report the daily scorecard by workload
- `5ce89d0d` fix: write scorecard records with unix line endings
- `caf70f14` bench: record the first daily scorecards
- `75472eb1` build: allow scoped interpreter commands in daily gates
- `326fa31c` fix: retain scorecard coverage after interrupted measurements
- `9e26e96b` fix: retain actionable gate failures and incomplete runs
- `c1a344cc` fix: preserve the scorecard worker temporary directory
- `66f222eb` docs: describe scorecard records and separate floor runs
- `4bb4e151` chore: close the daily scorecard ticket

## Installation

Land `luc-daily-scorecard` on master and make that revision available at `origin/master`. Then run `mv -T the daily runner script the daily runner script` on the test host. The chain already calls that path.
