---
id: luc-fxkg
status: open
deps: []
links: []
created: 2026-12-02T17:47:15Z
type: bug
priority: 2
parent: luc-dllt
tags: [jit, perf]
---
# jit: a compiled loop runs slower after sys.settrace was set and cleared (unverified)

Seen once during luc-gi5r and not confirmed: a loop ran 1.5 to 1.6 times slower after sys.settrace(f); sys.settrace(None) with the JIT on, against 0.8 to 1.1 times with it off. Unconfirmed reading: the loop hook refuses to enter compiled code while any eval-breaker bit is set, and the instrumentation version bits stay set after tracing is switched off.

## Acceptance Criteria

Measured with instruction counts before and after a settrace on/off pair; either the slowdown is shown not to exist, or compiled code is entered again once tracing is off.

