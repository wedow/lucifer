---
id: luc-lr41
status: open
deps: []
links: []
created: 2026-12-01T10:15:44Z
type: bug
priority: 1
parent: luc-dllt
tags: [jit]
---
# jit: remaining kernel and Lib/test differences with the JIT forced on

Not yet attributed to a cause. Kernel, jit lane: ast_module (exit 1; output stops after the first Module(...) dump), jit_slow_path_counts (the per-thread count lists differ from the oracle's all-zero lists). Lib/test under -X lucifer_jit=always, passing with it off: test_capi.test_misc test_update_from_dict ("'NoneType' object is not callable"), test_opcache test_load_global_module (LOAD_GLOBAL_MODULE not specialized), and the regrtest worker itself once raised "'str' object is not callable".

## Acceptance Criteria

Each item is either fixed with a test or moved to a ticket naming its cause; none remains here.

