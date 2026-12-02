---
id: luc-z8mw
status: in_progress
deps: []
links: []
created: 2026-12-01T10:15:44Z
type: bug
priority: 1
parent: luc-dllt
tags: [runtime, flags]
---
# runtime: reject invalid -X lucifer_jit and -X lucifer_stress values

An unknown value such as -X lucifer_jit=alwys or -X lucifer_stress=bogus is silently ignored, so a mistyped lane runs the default mode and reports its results under the wrong name. The retired runtime exited 2 with a message naming the option; the kernel harness flag rows that checked this were removed because the new runtime cannot pass them.

## Acceptance Criteria

An invalid value for either option exits 2 with a message naming the option, and tools/kernelcheck FLAG_ROWS checks it again.


## Notes

**2026-12-02T14:20:49Z**

2026-12-02: in work on branch luc-z8mw (coordinator's lane); another session should not start it.
