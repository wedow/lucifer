---
id: luc-x55j
status: open
deps: []
links: []
created: 2026-12-02T18:20:22Z
type: bug
priority: 1
parent: luc-dllt
tags: [jit, memory]
---
# jit: fixed-size tables that drop entries or can be overrun

Left after luc-ubgo removed the 64-value limit. (1) The emitter's inline patch list drops an entry silently when full (if (n_h2c < KT_MAX_PATCHES)), where the macros beside it mark the trace as not compilable. (2) Snapshot capture and frame rebuilding stop at KT_MAX_SLOTS (128) and the recorder's shadow-stack push has no bounds check; the entry limits count locals (callee under 112, root locals plus entry stack under 120) but not how far the operand stack grows inside the trace, so a frame with about 110 locals and a deep stack could pass 128. A probe with 110 locals and a 30-deep call matched stock, without confirming that it compiled. (3) The epilogue jump list is bounded only because guards stay under their own limit.

## Acceptance Criteria

Each table either grows, or the trace is not compiled when it would not fit; no entry is dropped silently and no push is unchecked; a test reaches the slot limit and matches stock.

