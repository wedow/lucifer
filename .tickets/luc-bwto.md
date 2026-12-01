---
id: luc-bwto
status: open
deps: []
links: [luc-0x1o]
created: 2026-12-01T10:15:44Z
type: task
priority: 1
parent: luc-dw5e
tags: [gates, harness]
---
# kernelcheck: compare like for like and make every program deterministic on the oracle

With the JIT off the kernel suite is 958 of 965. None of the 7 is a JIT fault. Three differ on every run: dict_capi_bad_argument (the message carries a dictobject.c line number, which the hook lines shift by 3), sysconfig_build (bin/lucifer is an uninstalled build tree, the oracle is installed), kernel_stack_depth (json.dumps at depth 100 overflows the 512 KiB stack on bin/lucifer and not on the oracle; cause not yet known and may be a real difference in stack use). Four are programs whose two oracle runs disagree, so the check can never pass reliably: import_lock_interrupt, threads_container_protocol, threads_dict_unpack_race, trace_opcodes_threads. audit fails on some runs (bin/lucifer recompiles Lib/colorsys.py where the oracle reads a cached pyc). Thread tracebacks on stderr carry absolute standard-library paths, which differ between the two trees. The jit-deopt lane runs its thread programs one at a time into the 600 s limit. The differential suite labels a target that crashes mid-save ERROR, the label meant for oracle or harness faults.

## Acceptance Criteria

The kernel jit-off lane is 965 of 965 on repeated runs, with no expected-failure table and no weakened comparison: the two interpreters are run from equivalent layouts, programs that vary on the oracle are made deterministic or removed, and kernel_stack_depth's cause is found and, if it is a runtime difference, ticketed against the runtime.

