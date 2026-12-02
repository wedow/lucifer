---
id: luc-bwto
status: open
deps: []
links: [luc-0x1o]
created: 2026-12-01T10:15:44Z
type: task
priority: 1
parent: luc-dw5e
tags: [gates, harness]
---
# kernelcheck: compare like for like and make every program deterministic on the oracle

With the JIT off the kernel suite is 958 of 965. None of the 7 is a JIT fault. Three differ on every run: dict_capi_bad_argument (the message carries a dictobject.c line number, which the hook lines shift by 3), sysconfig_build (bin/lucifer is an uninstalled build tree, the oracle is installed), kernel_stack_depth (json.dumps at depth 100 overflows the 512 KiB stack on bin/lucifer and not on the oracle; cause not yet known and may be a real difference in stack use). Four are programs whose two oracle runs disagree, so the check can never pass reliably: import_lock_interrupt, threads_container_protocol, threads_dict_unpack_race, trace_opcodes_threads. audit fails on some runs (bin/lucifer recompiles Lib/colorsys.py where the oracle reads a cached pyc). Thread tracebacks on stderr carry absolute standard-library paths, which differ between the two trees. The jit-deopt lane runs its thread programs one at a time into the 600 s limit. The differential suite labels a target that crashes mid-save ERROR, the label meant for oracle or harness faults.

## Acceptance Criteria

The kernel jit-off lane is 965 of 965 on repeated runs, with no expected-failure table and no weakened comparison: the two interpreters are run from equivalent layouts, programs that vary on the oracle are made deterministic or removed, and kernel_stack_depth's cause is found and, if it is a runtime difference, ticketed against the runtime.


## Notes

**2026-12-01T15:48:50Z**

2026-12-01: until the jit-off lane is clean, tools/floor quick fails on its own baseline for every change that touches cpython/ or tools/. Also found: the stock Lib/test record has 174 NOTRUN (test_peg_generator 98, test_tools 76) because the installed oracle has no source tree beside it, while bin/lucifer runs them; eleven kernel checks (threads_*, trace_opcodes_threads, jit_compile_races_writer) failed and then passed on the gate's retry on a loaded host; one quick run took 3281 s of wall time with 8 jobs, 1293 s of it retrying failed kernel checks one at a time.

**2026-12-01T20:44:53Z**

2026-12-01: landed (c992ec2f..23cd3ee6 before rebase). The oracle is now an uninstalled build tree laid out like bin/lucifer and run as DIR/build/cpython/python; kernelcheck reads each interpreter's standard-library directory as <stdlib>; a check whose oracle run times out now fails. jit-off lane: 964 of 965 on three consecutive identical runs, the one failure being kernel_stack_depth (luc-0x1o). Left to do: repeat the three lanes and re-record results/floor/off (kernel, difftest, fuzz) and the stock Lib/test record with the oracle run by its build path; ten kernel programs still start sys.executable children without the lane's -X flags, as threads_shutdown did; the floor runs threads_ programs concurrently with a 120 s limit where kernelcheck runs them alone, which causes load-induced failures in tools/floor quick. Coverage removed because stock 3.15.2t does not keep it: the small-set in-place-intersection race in threads_container_protocol, and the timing assertion in trace_opcodes_threads. threads_dict_unpack_race found that stock sometimes raises 'dictionary changed size during iteration' iterating the namespace of a class made by type('X', (), d) while another thread works: possibly an upstream free-threading bug.

**2026-12-02T18:07:17Z**

Kernel child launches in `blocking_syscalls`, `code_image_strings`, `os_abort`, `os_process_groups`, `perf_trampoline`, `re_specialize`, `stdlib_extensions` and `threads_daemon_io` now inherit the lane flags. The hash-seed and perf children retain their own startup settings. `sys_flags` reports `sys.executable` without launching a child. The harness check found nine unforwarded launch sites across those eight programs on the base.

The floor makes each kernel `threads_` program a unit of its own and runs those units one at a time after the parallel units. The synthetic floor check reproduced overlapping thread units on the base. Both new checks pass with the changes.

All nine programs passed before and after in plain, jit, jit-off and jit-deopt (13 checks per lane, including the sys_flags variants). Every oracle exit status, stdout and stderr record was unchanged. No new JIT mismatch was exposed in this slice.
