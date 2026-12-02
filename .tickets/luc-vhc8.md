---
id: luc-vhc8
status: open
deps: []
links: []
created: 2026-12-01T20:46:56Z
type: task
priority: 1
parent: luc-dw5e
tags: [gates, harness, packages]
---
# conformance: finish the package corpora on 3.15.2t

Round 3 of the harness retarget landed numpy 2.5.4, the 24-package PyPI corpus and the free-threading CPython corpus on cp315t with off baselines (numpy matches the oracle test for test). Left: (1) ft-packages is not collected or recorded: its collection ran past the 180 s collection deadline on packaging's parallel lane; the measured lane durations are packaging 3181 s, multidict 898 s, cramjam 682 s, joblib 647 s. (2) The PyPI harness runs the oracle from its venv's python but bin/lucifer with --site outside any venv, so subprocesses started with sys.executable cannot import the package: all 84 off-mode differences from the oracle (pydantic-core 78, pillow 3, click 2, python-dateutil 1) come from this, not from the runtime. (3) The ft-cpython off baseline has 93 test_hashlib cases recorded TIMEOUT under host load, and differs from the stock record by 83 test_embed cases that skip on an installed oracle; both go away with a re-record against the build-tree oracle. (4) No jit-mode run of any package corpus has been made. (5) results/floor/quick.tsv has no package units; reselecting needs unit timings for every corpus from one timed off run. (6) Packages with no cp315t or abi3t wheel on PyPI as of 2026-12-01: bcrypt 5.0.0 and ndindex 1.10.1 (ft-packages corpus members, reported NOTRUN), psutil 7.2.2 (a dependency in the ft and PyPI locks), numba 0.68.1 and numpy-quaddtype 1.1.0 (numpy optional dependencies, their tests skip). frozenlist now resolves to its pure wheel, so its C extension is no longer tested. Whether to build any of these from source is the owner's decision.

## Acceptance Criteria

ft-packages is collected, recorded on the oracle and in results/floor/off. The PyPI harness runs both interpreters from equivalent environments and its off run matches the oracle. The ft-cpython baseline has no load-induced timeout. A jit-mode run of each package corpus is compared against the off floor and its failures are ticketed by cause. quick.tsv is reselected over all corpora.


## Notes

**2026-12-01T22:41:33Z**

2026-12-01: the ft-cpython off baseline is re-recorded against the build-tree oracle (12094 PASS, 771 SKIP, 8 XFAIL, no timeout). First jit-mode run of the package corpora: ft-cpython as noted on luc-8tit; numpy and PyPI ran no test at all because of luc-pg9b. Item 3 of this ticket is done; item 4 is blocked on luc-pg9b.

**2026-12-02T03:52:20Z**

2026-12-02: item 2 (PyPI harness environments) is in work on branch luc-vhc8-pypi. Item 1: the last ft-packages collection failed on packaging/parallel; that lane runs longer than one test unit may, so the unit has to be split (the runner has --case-shard) before the corpus can be collected and recorded.

**2026-12-02T16:29:42Z**

2026-12-02: item 2 done: the PyPI harness runs lucifer from its own venv and the off floor matches the stock record on all 139610 cases. Item 1: the harness change landed (a unit per lane, package and case shard; packaging runs as 20 units, the worst 455 s on stock); the stock record of the whole corpus is being recorded, the off floor follows. Left: jit-mode runs of the package corpora (item 4) and the quick slice (item 5). Known gap, same as the kernel lane: children started with sys.executable do not get the mode's -X flags, so in an off run they use the default JIT.

**2026-12-02T23:00:33Z**

2026-12-02: parked. The stock record of the free-threading package corpus stopped after 25 of its units; the partial record is not committed. The off floor and the jit-mode runs were not started.
