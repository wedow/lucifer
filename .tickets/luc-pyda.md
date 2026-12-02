---
id: luc-pyda
status: in_progress
deps: []
links: [luc-tf2q]
created: 2026-12-01T10:15:44Z
type: bug
priority: 0
parent: luc-dllt
tags: [jit, deopt]
---
# jit: forced deopt corrupts running C-level state (invalid SRE code on import json)

Under -X lucifer_jit=always -X lucifer_stress=deopt:7, 'import json' raises RuntimeError 'invalid SRE code' from re.compile in Lib/json/encoder.py on every run, while the same re.compile alone passes. The differential suite imports json in its launcher, so all 193 programs are NOTRUN in deopt mode. The kernel jit-deopt lane fails 38 programs that pass in the jit lane: the regex and json programs (re_errors, re_corpus, re_specialize, json_module, json_encoder_subclasses, json_scan_random), wrong values (bigint, int_word_edges, jit_caught, jit_class_dispatch, jit_loops, jit_profiled_callee, jit_root_frames, jit_virtual_generators, jit_virtual_iterators), lost error detail (err_group, err_group_nested, err_notes, thread_excepthook, and the 'Did you mean' suggestion in compile_exec, err_frozenset_add, import_builtin, opcode_module), exit 1 where the oracle exits 0 (compile_threads, deep_container_recursion, float_parse, instantiate_fast_paths, jit_calls, multiprocessing_forkserver, port_builtin_functions, socket_network, syntax_error_fields, tokenize_module), and threads (attr_field_kinds_threads, fork_hooks, passwd_threads, threads_attr_site_flip). luc-tf2q (import warnings) is one more instance.

## Acceptance Criteria

make check-jit runs all 193 programs in deopt mode and reports the count honestly; the kernel jit-deopt lane has no failure that the jit lane does not have; each distinct cause found has a test in tests/jit that runs under deopt:7.


## Notes

**2026-12-01T12:23:29Z**

2026-12-01: the same import failure makes the Lib/test slice NOTRUN (its probe imports json) and every fuzz case FAIL under deopt:7. bigint prints 40320 where 34! is expected.

**2026-12-02T13:21:20Z**

2026-12-02: in work on branch luc-pyda (coordinator's lane); another session should not start it.
