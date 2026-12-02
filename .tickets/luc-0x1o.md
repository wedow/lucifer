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


## Notes

**2026-12-01T20:44:53Z**

2026-12-01, cause found: jit/lu_emit_x64.c declares 'static _Thread_local KTDeferBuf kt_tls_defer' (512 pointers, 4104 bytes), which raises the interpreter's static TLS from 0x30 to 0x1048 bytes (readelf -lW on both binaries). glibc takes static TLS from the top of every thread's stack, so each thread has about 4 KiB less stack even with -X lucifer_jit=off: deepest json.dumps nesting in a 64 KiB thread is 105 on stock and 85 here, and 1051 against 1031 at 256 KiB. The main thread is unaffected. Configure arguments, pyconfig.h and layout were ruled out. The 47 fuzz json_diff failures are the same thing. Fix: allocate the buffer per thread on the heap or hang it off the thread state. tests/kernel/kernel_stack_depth is the test and is the one failure left in the jit-off lane.

**2026-12-02T13:21:20Z**

2026-12-02: in work on branch luc-0x1o (coordinator's lane); another session should not start it.

**2026-12-02T23:00:33Z**

2026-12-02: parked. One unreviewed commit on an unpushed branch luc-0x1o moves the JIT's per-thread state off static TLS; it predates the exit-value buffer that luc-ubgo added and has to take that in too.
