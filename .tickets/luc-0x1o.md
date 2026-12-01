---
id: luc-0x1o
status: open
deps: []
links: [luc-bwto]
created: 2026-12-01T12:23:29Z
type: bug
priority: 1
parent: luc-dpqt
tags: [runtime, stack]
---
# runtime: json overflows the C stack earlier than stock with the JIT off

With -X lucifer_jit=off, under the kernel harness's 512 KiB stack, tests/kernel/kernel_stack_depth prints '100 json.dumps Stack overflow (used N kB)' where the oracle prints '100 json.dumps ok'. The fuzz suite's off run shows the same in 47 json_diff deep-nesting cases. Both interpreters are 3.15.2t built with the same flags, so the JIT-off build uses more C stack on this path than stock; the cause is not known (hook lines in dictobject.c, the build-tree layout, or the extra objects linked into the interpreter are candidates).

## Acceptance Criteria

The cause is identified. kernel_stack_depth and the 47 json_diff cases match the oracle with the JIT off, or the difference is shown to come from the harness and is fixed there.

