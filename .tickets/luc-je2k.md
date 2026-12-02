---
id: luc-je2k
status: closed
deps: []
links: []
created: 2026-12-02T03:52:20Z
type: bug
priority: 2
parent: luc-r7hb
tags: [build, conformance]
---
# build: a copy of the cpython/ tree cannot build, so test_freeze errors

test.test_tools.test_freeze.TestFreeze.test_freeze_simple_script copies the interpreter's source directory, configures it and runs make. Stock 3.15.2t passes it from its build tree. On bin/lucifer (JIT off) make stops with: No rule to make target '<copy>/cpython/../jit/lu_jit.h', needed by 'Objects/codeobject.o'. The Makefile.pre.in hook names the JIT sources by a path outside the source directory, so only the whole repository builds, not cpython/ alone. This is the one Lib/test ERROR in the off baseline that the stock record now contradicts.

## Acceptance Criteria

The freeze test passes on bin/lucifer with the JIT off, or the source directory the runtime reports is one that builds when copied. No skip or exclusion of the test.


## Notes

**2026-12-02T14:20:49Z**

2026-12-02: in work on branch luc-je2k (coordinator's lane); another session should not start it.

**2026-12-02T14:46:14Z**

The build looked for the JIT sources next to cpython/, but a copy of the interpreter source tree did not include that neighboring directory. Moving the JIT sources inside cpython/jit/ lets the copied tree build without changing how tools find or copy it.

**2026-12-02T16:46:05Z**

2026-12-02: gated after rebase: test_freeze_simple_script passes on lucifer with the JIT off (9 min 53 s), source_tree_build and five neighbours pass in all four lanes, check-jit-unit and check-harness pass. A future re-vendoring of upstream must keep cpython/jit/.
