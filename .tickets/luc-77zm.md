---
id: luc-77zm
status: open
deps: [luc-u890]
links: []
created: 2026-11-30T06:10:07Z
type: task
priority: 1
parent: luc-dpqt
tags: [jit, perf, cli]
---
# jit: zero-regression cold startup and CLI (<= 1.0x stock on import, pyflakes, black)

Eliminate the remaining +3.3-6.1% cold-CLI overhead observed in KT1 (import json/re/urllib.parse 1.033x, pyflakes 1.047x, black 1.061x) caused by loops hitting threshold 512 and aborting on unimplemented opcodes: tune adaptive hotness thresholds and fast bailout on uncompilable loops, complete hot re/parser bytecodes, and evaluate whether a lightweight persistent trace cache pays off for repeated CLI runs.

## Acceptance Criteria

Paired 25-sample interleaved runs show <= 1.01x stock on -S -c pass, -c pass, import json/re/urllib.parse, pyflakes, and black with byte-for-byte output parity.

