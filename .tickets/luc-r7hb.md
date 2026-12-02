---
id: luc-r7hb
status: open
deps: [luc-dllt, luc-dw5e]
links: []
created: 2026-11-30T06:10:07Z
type: task
priority: 0
parent: luc-dpqt
tags: [conformance, floor, testing]
---
# conformance: establish CPython 3.15.2t floor baseline and Lib/test + numpy gates

Re-record results/floor/off on CPython 3.15.2t (-X lucifer_jit=off), verify Lib/test and unmodified cp315t numpy test suites against bin/lucifer in off/jit/deopt modes, and refresh results/floor/quick.tsv for the 3.15.2t trace-tree JIT.

## Acceptance Criteria

results/floor/off recorded on CPython 3.15.2t; tools/floor quick passes; Lib/test and numpy pass rates match stock CPython 3.15.2t across off, jit, and deopt.


## Notes

**2026-12-01T12:23:29Z**

2026-12-01: off baseline recorded on branch luc-dw5e-floor (in review): kernel 958/965, difftest 193/193, fuzz 87914/88000 (47 FAIL are luc-0x1o, 39 ERROR are cases the oracle itself fails), Lib/test 52603 PASS, 3 FAIL, 2 ERROR of 58441 (test_support needs cpython/Doc, which is not vendored; test_freeze errors; test_imaplib two timeout tests; test_threading test_set_and_clear). numpy, the free-threading corpora, PyPI and workloads are not in the baseline until their harnesses are retargeted.

**2026-12-01T15:48:50Z**

2026-12-01: results/floor/off is recorded on master (6ab0d91c) for kernel, difftest, jitcheck, fuzz and Lib/test. First tools/floor quick on master: FAIL, 47,499 floor passes lost. off: kernel 958/965, Lib/test slice 0 lost, fuzz slice 31000/31000. on: kernel 950/965. jit: kernel 945/965, difftest 159/193, Lib/test slice 1998 lost, fuzz slice 8 FAIL. deopt: kernel 908/965, difftest, Lib/test and fuzz slices not passing at all (luc-pyda).

**2026-12-02T03:52:20Z**

2026-12-02: the stock Lib/test record is complete on the build-tree oracle: 52078 PASS, 6350 SKIP, 13 XFAIL, no NOTRUN (test_peg_generator 98 and test_tools 77 now run and pass). Lucifer's test_freeze error has a cause and its own ticket: luc-je2k.
