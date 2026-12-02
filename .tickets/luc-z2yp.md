---
id: luc-z2yp
status: open
deps: []
links: []
created: 2026-12-02T17:47:15Z
type: bug
priority: 1
parent: luc-dllt
tags: [jit, perf]
---
# jit: a write to any watched dict fails every trace's globals guard

Compiled code guards globals with one process-wide epoch that every write to any watched dict bumps. A module-level loop 'for _ in range(400): gc.collect()' writes the global _ each pass; a thread spinning in an unrelated compiled loop then leaves its trace each time and grows a chain of 24 full-body bridges, one per allowed depth (seen in the JIT's debug output during luc-gi5r). Any program that rebinds a module global in a loop does this to every trace in the process. What should exist: invalidation scoped to the dict and key a trace actually read, as upstream's dict watchers and per-key versions allow.

## Acceptance Criteria

A thread's compiled loop that reads no global keeps running its trace while another thread rebinds an unrelated module global; a test shows it by instruction count or by a time bound that the current behaviour fails by a wide margin.

