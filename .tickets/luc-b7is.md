---
id: luc-b7is
status: open
deps: []
links: []
created: 2026-12-01T06:37:35Z
type: bug
priority: 0
parent: luc-dpqt
tags: [jit, threads, soundness]
---
# jit: use-after-free when another thread replaces a field a trace is reading

Compiled field, list-item and dict-slot loads (IR_LOAD_INLINE_OBJ, IR_LIST_GET, IR_LOAD_DICT_SLOT) borrow the pointer without taking a reference. With the GIL disabled another thread can store to the same location and free the object while the trace still uses it. Reproduced in the default mode: four threads loop reading holder.child.val while three threads assign holder.child = Child(i); the process dumps core with the JIT on and passes with it off.

## Acceptance Criteria

The reader/writer race above is a test in tests/ that fails before the fix and passes in on, always and deopt modes, repeated enough to be reliable. Every load from a location another thread can write holds the value safely for as long as the trace uses it. Richards and the template render are re-measured afterwards by the coordinator; the earlier numbers do not carry over.


## Notes

**2026-12-01T10:15:44Z**

2026-12-01: tests/kernel/threads_iter_exhaust (default mode, every run) and tests/diff/corpus/threads_patch_mid_loop (always mode, some runs) also die with signal 11; they are listed on luc-8tit and may be this bug.

**2026-12-02T17:46:34Z**

2026-12-02: in work (coordinator's lane); another session should not start it.

**2026-12-02T17:57:03Z**

2026-12-02, design (survey of every compiled load, store and exit preceded it; nothing in cpython/jit/ takes a reference on a loaded value, checks ownership, or takes an object lock).

Two facts of the free-threaded runtime carry the design. (1) An object whose ob_tid is the current thread can only be freed by the current thread: another thread's decref lands in the shared count and queues the object for this thread to merge at its next eval-breaker stop. Object memory is not handed to another thread's allocator, so 'ob_tid == me' read from a block that was freed meanwhile cannot be true. (2) The interpreter serialises writers of an object's fields, list items and dict slots with the object's own mutex (LOCK_OBJECT), reads the old value under it and drops it after unlocking; a second writer that reads the old value outside that lock drops it twice.

The rule for compiled code: it may use an object pointer only while something it controls keeps the object alive. A value is one of: a constant the trace holds; a root-frame value (the frame owns it; the trace's own write-back must defer the old value's decref); owned (a counted reference parked in the deferred-decref buffer until the iteration ends); or borrowed, which is allowed only for an immortal object or one owned by the current thread, and only until the next point that can run arbitrary code.

Stage 1, stores (this ticket). Every compiled store to an instance field, slot, list item or dict slot takes the owner's mutex on the fast path (one compare-and-swap; if it is held, leave the trace before changing anything), reads the old value, stores, unlocks, then defers the old value's decref. This is what the interpreter's specialised stores do. It is the cause of the ticket's crash with several writers.

Stage 2, loads (this ticket). After a compiled load of an object pointer from a field, slot, cell, list item or dict slot: immortal, or ob_tid equal to the current thread, continues borrowed (two compares on the hot path). Anything else goes to a cold helper that takes a real reference the way the interpreter does (deferred-refcount objects need none; otherwise try-incref and re-check the slot still holds the pointer), parks it in the deferred buffer, and leaves the trace if it cannot. A boxed int or float read through such a pointer follows the same rule before its payload is read.

Stage 3, calls (child ticket). Before every runtime call that can run Python code, drop references or reach an eval-breaker stop, each borrowed value that is live after the call is turned into an owned one. A trace drains only the part of the deferred buffer it filled, so a nested trace cannot release an outer trace's values. The root-slot write-back defers the old value's decref.

Stage 4, containers (child ticket). List reads follow the interpreter's lock-free protocol: the list is owned by this thread or marked shared, else leave the trace; size, then array pointer, then a capacity check against the array's own header, then the item. A dict slot is read from the same keys object whose version was checked. Helper loads (enumerate over a list) use the runtime's reference-returning getters.

Cost to expect and to measure at each stage with instruction counts and single-thread timing on a core lease (Richards, a field-store loop, a list loop): loads gain two compares; stores gain two locked instructions, which is the price the stock free-threaded interpreter already pays per store and is the part to watch.

**2026-12-02T23:00:33Z**

2026-12-02: parked. Stage 1 (compiled stores take the owner's lock) is one commit on an unpushed branch luc-b7is; stage 2 (loads) is a work-in-progress commit on top of it whose new tests passed 20 of 20 in the plain and jit lanes; the other lanes, the neighbours and the cost table were not run. Neither is reviewed.
