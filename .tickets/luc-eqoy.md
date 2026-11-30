---
id: luc-eqoy
status: closed
deps: []
links: []
created: 2026-11-10T05:15:07Z
type: task
priority: 2
tags: [perf, capi]
---
# telco is 12.4x CPython with _decimal: profile the extension-call boundary

With CPython's _decimal over libmpdec (luc-clibs), pyperformance telco went from 51x to 12.4x CPython 3.14t (best of 3: 0.0105 s CPython, 0.538 s master, 0.131 s branch). The pure-Python diagnosis expected about 3.65x of tier overhead once libmpdec does the arithmetic. A short perf record of the worker puts libmpdec and _decimal at a small share and Lucifer at 85% (eval_frame 21%, dict probes, type_lookup, allocation), but the sample is small and includes startup (unverified). Profile a longer run: Decimal operators reach nb_add/nb_multiply through the kernel's generic binary_op and wrapper descriptors, and Decimal construction through type.__call__, so the extension-call path is the likely cost.


## Notes

**2026-11-10T11:58:07Z**

Re-measured on luc-custom2 (C _decimal, kernel customization): telco 10.7x CPython 3.14t wall (master 11.3x); a 20-loop worker runs 18.7G instructions against CPython's 2.2G. libmpdec plus _decimal are 2.8% of instructions, compiled code 19%, the rest the runtime. The cost is the operator path, not the extension: user-level Decimal * Decimal goes h_binary_op -> the kernel binary_op's own compiled unit -> type_lookup at run time (7% with prim_type_lookup) -> call_special of the C slot's wrapper_descriptor (h_call, lu_jit_bind, lu_jit_call about 6%), because binary_op does not inline where the special method is a C slot wrapper (two calls it cannot inline). Also each decimal operation's current_context reaches PyContextVar_Get -> PyObject_CallMethod into Python. Levers: (1) when both operand types are known and the method the kernel dispatcher folds to is a C type's nb_* slot wrapper, compile the slot call directly (binary_op1's subtype order), which serves every C extension's numbers (numpy too); (2) PyContextVar_Get without a Python call.

**2026-11-10T13:11:11Z**

luc-custom2 2527745: operators whose operands' types have extension C number slots run CPython's binary_op1 on them instead of the kernel's binary_op (which found the slot wrapper and called it through call_special), and PyContextVar_Get reads a value the current context holds in C instead of calling ContextVar.get. telco per loop: 708M -> 555M instructions (CPython 90M). A profile by Python function now puts struct.unpack at 25% of the loop (bytes(memoryview(...)), a tuple over a genexpr, slicing and int.from_bytes per item), BytesIO.read at 15% and the remaining ContextVar.get calls at under 10%; the decimal arithmetic is a small share.

**2026-11-10T19:22:03Z**

luc-custom3: struct.unpack and BytesIO.read stay in Python and compile through general mechanisms: bytes and bytearray slices made natively (step 1 through the bytes constructor, so singletons hold), bytes(bytes|bytearray) and set(genexpr) as kernel twins of their __init__/__new__, property getters specialized (LOAD_ATTR_PROPERTY, inlined by the tier, also in polymorphic arms), method descriptors bound natively, ContextVar.get reading the context's _data natively, PyUnicode_Compare natively, and float/bytes/set truth tests natively. telco per loop 552M -> 322M instructions (CPython 90M); wall 8.6x -> 5.4x CPython. Micro: BytesIO.read 22463 -> 6438, decimal quantize 7352 -> 3915 (x100k instructions).
