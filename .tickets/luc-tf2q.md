---
id: luc-tf2q
status: open
deps: []
links: [luc-pyda]
created: 2026-12-01T06:37:35Z
type: bug
priority: 1
parent: luc-dpqt
tags: [jit, deopt]
---
# jit: import warnings fails under forced deopt

Under -X lucifer_jit=always -X lucifer_stress=deopt:7 with PYTHONDEVMODE=1 and PYTHONWARNINGS set, 'import warnings' raises inside warnings._processoptions. The kernel harness sys_flags check with that environment fails in the jit-deopt lane only.

## Acceptance Criteria

The sys_flags check passes in the jit-deopt lane; the cause is fixed in the deopt path, not skipped.

