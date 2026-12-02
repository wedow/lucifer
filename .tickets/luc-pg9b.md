---
id: luc-pg9b
status: closed
deps: []
links: []
created: 2026-12-01T22:41:33Z
type: bug
priority: 0
parent: luc-dllt
tags: [jit, crash]
---
# jit: segfault at startup when a module's bytecode has to be written (PYTHONPYCACHEPREFIX)

Every run of 'PYTHONPYCACHEPREFIX=DIR bin/lucifer -X lucifer_jit=always -c "print(1)"' dies with signal 11 during interpreter start-up, whether DIR is empty or already populated; the default mode and -X lucifer_jit=always without the variable both exit 0. faulthandler shows the Python stack in the import system's bytecode-writing path: _path_stat, called from _path_is_mode_type, _path_isdir, set_data, _cache_bytecode, get_code, exec_module (frozen importlib._bootstrap_external), with _Py_VectorCallInstrumentation_StackRefSteal on top of the C stack. The numpy and PyPI harnesses both set this variable, so with the JIT forced on neither corpus runs a single test: numpy reports 'interpreter failed startup or NumPy import' for all 52,287 cases, and pytest returns -11 during collection for all 24 PyPI packages.

## Acceptance Criteria

The command above exits 0 on repeated runs and is a test in tests/jit or tests/kernel. A jit-mode floor run of the numpy and PyPI corpora executes tests.


## Notes

**2026-12-02T13:21:20Z**

2026-12-02: in work on branch luc-pg9b (coordinator's lane); another session should not start it.

**2026-12-02T14:17:36Z**

Cause: the recorder's generic one-argument call path (CALL of a callable that is not a Python function, with no self) popped the callable, the NULL and the argument off the live frame before making the call during recording. When the call raised, recording aborted without pushing them back, so the interpreter resumed at the CALL with its stack three entries short and called whatever lay below (a non-callable, so a segfault while formatting the error). At start-up the trace rooted in SourceFileLoader.set_data's loop over the cache directory's parents reached os.stat of a parent that does not exist yet. Fix: make the call first and pop only once it has succeeded, so an abort leaves the frame as the interpreter had it. Test: tests/kernel/jit_call_raises_recorded.py (red on master in the jit, plain and jit-deopt lanes, signal 11; green in all four lanes, 20/20 in jit). The jit-mode corpus floor run named in the acceptance criteria is the coordinator's.

**2026-12-02T14:27:04Z**

Follow-up on review: the recorder made a raising call for real, cleared the error and aborted, so the interpreter ran the same call again (a callee's side effect before its raise happened twice per aborted recording; 2003 calls for 2000 in a list loop). Compiled code had the same gap at a guard exit: a call that raised left its exception pending while the interpreter ran the instruction again (SystemError 'returned a result with an exception set' for os.stat; doubled calls under deopt stress). Now both hand the exception to the interpreter at the instruction that raised: the loop hook moves past it and returns an error, so the interpreter unwinds from there and runs it once. Recorder sites that keep the exception: the generic one-argument call, the Python-function call fallback, the CALL_FUNCTION_EX one-argument fallback, and the generic STORE_SUBSCR (__setitem__). Inside a virtual generator the recorder still drops the error. The test covers each of these, the compiled-call raise, and a traceback through an inlined frame.

**2026-12-02T14:28:04Z**

2026-12-02: reviewed. Two follow-ups split out: luc-v7ke (getattr default swallows every exception) and luc-6r3w (generator frames still re-run a raising step).
