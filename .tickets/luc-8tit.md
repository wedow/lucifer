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

