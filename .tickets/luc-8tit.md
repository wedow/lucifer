---
id: luc-8tit
status: open
deps: []
links: []
created: 2026-12-01T10:15:44Z
type: bug
priority: 0
parent: luc-dllt
tags: [jit, crash]
---
# jit: segfaults in the default mode on kernel programs

With no flags set bin/lucifer dies with signal 11 on tests/kernel/jit_unpack_dispatch (every run, single-threaded), tests/kernel/iter_fast_paths (some runs, single-threaded) and tests/kernel/threads_iter_exhaust (every run, threaded). With -X lucifer_jit=always tests/diff/corpus/threads_patch_mid_loop also dies with signal 11 on some runs. All four pass with -X lucifer_jit=off. The two threaded programs may share a cause with luc-b7is.

## Acceptance Criteria

The four programs pass in the plain, jit and jit-deopt lanes on repeated runs, and each cause has a test in tests/jit.


## Notes

**2026-12-01T12:23:29Z**

2026-12-01, from the first Lib/test and fuzz runs with -X lucifer_jit=always: 'Fatal Python error: Segmentation fault' in test_unittest (1102 cases lost), test_shutil (227), test_ipaddress (212), test_sax (192), test_asyncio.test_selector_events (131), test_urllib (106) and test_float (54); the fuzz suite's accel_diff merge cases exit -11 (7 cases). All pass with the JIT off.
