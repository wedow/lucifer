# An unchanged abi3t wheel on two object layouts

**watchfiles 1.3.0 passed all 36 upstream native-watcher tests on both altered hosts.** The same binary ran with a 48-byte object header and an 80-byte header. BLAKE3 1.0.11 also ran on both, including buffer export and cross-thread updates. Its full upstream suite stopped at an unconditional NumPy import.

| Free-threaded 3.15.2 host | Base object bytes | Type-pointer offset in bytes | watchfiles native suite | GIL after suite |
|---|---:|---:|---|---|
| Stock, negative control | 32 | 24 (stock definition) | Layout assertion failed before pytest | — |
| 16-byte prefix | 48 | 40, measured | 36 passed | Disabled |
| 48-byte prefix | 80 | 72, measured | 36 passed | Disabled |

## Host and control

Two scratch builds of the CPython 3.15.2 free-threaded runtime supply the real C API over a deliberately incompatible object header. This takes two added lines of C and avoids writing a second implementation of 90 symbols, including the callbacks those functions install. The pointer handed to the extension starts at the new prefix. The type, refcounts, mutex and payload all move. The same runtime that allocates the object implements the API that acts on it. [CPython 3.15.2 source release](https://www.python.org/downloads/release/python-3152/) · [upstream object definition](https://github.com/python/cpython/blob/v3.15.2/Include/object.h)

To reproduce, add `unsigned char boundary_prefix[BOUNDARY_PREFIX];` as the first field of the free-threaded `struct _object`. Add `{ 0 },` as the first element of the corresponding positional `PyObject_HEAD_INIT` initializer, retaining its macro continuation. The internal initializer uses designated fields. In two empty build directories configure the same patched source with `--disable-gil --without-ensurepip` and `CFLAGS="-O1 -g0 -DBOUNDARY_PREFIX=N"`, substituting 16 and 48 for N. Build the interpreter and its stdlib extensions together. Run each interpreter directly from its own build directory.

Both runs use the survey's `watchfiles-1.3.0-cp315-abi3.abi3t-linux_x86_64.whl`, SHA-256 `f0e7ac5ca9715be00fa4465973453c5895b4bd819b94b35660c5208bc96c4161`. Its native member hashes to `73eb8bbab9ee2e20bd66a13474abb49b0a2a9ec45e42d086d0e7146d8466e95a`. Each watchfiles suite run imports the module, reads the file at its resolved path, and compares its bytes with the member in the verified ZIP. Loading follows the ordinary extension loader. The exported entry point is `PyModExport__rust_notify`. [watchfiles release](https://pypi.org/project/watchfiles/1.3.0/#files)

The first test, written before patching the header, failed on the survey's stock interpreter at `assert object.__basicsize__ == 48` (actual 32). In each altered build the driver reads the pointer-sized word at `id(obj) + 24 + N` and compares it with `id(type(obj))`. It also checks that the word at the stock offset differs. The samples include a singleton, a fresh base object, a tuple, a Python instance and the native watcher type. The host-side check is independent of the wheel's return values.

```python
# N is the prefix size for this build.
assert object.__basicsize__ == 32 + N
for obj in (object(), None, (), Sentinel(), native.RustNotify):
    assert ctypes.c_void_p.from_address(id(obj) + 24 + N).value == id(type(obj))
    assert ctypes.c_void_p.from_address(id(obj) + 24).value != id(type(obj))
```

## What crossed the boundary

The 36 cases are the release's entire `tests/test_rust_notify.py`, SHA-256 `cfdd504c312ac20c74ac1b34eac41a742853f77a85717b15779a427ed5fe2f76`. They exercise OS notifications and polling, path lists and change sets, watcher destruction, callbacks into Python, error messages and permission failures. Both runs used the upstream permission-test override pointing to an unreadable scratch directory. Run pytest with plugin autoload disabled, `-p pytest_timeout -q --import-mode=importlib -o addopts=` and this file. Record `sys._is_gil_enabled()` before and after. [Upstream tests](https://github.com/samuelcolvin/watchfiles/blob/v1.3.0/tests/test_rust_notify.py)

- **Identity and lifetime.** Each native object has one stable address for its lifetime. The host computes the extension's instance-data address through `PyObject_GetTypeData`. On both hosts, calling a watcher's native `__enter__` from a worker returned the original Python object by identity. A temporary callable returned by an `is_set` property survived the native watcher's thread-state detach/restore, ran on the calling worker, and raised the exact exception instance Python caught. A weak reference cleared after that call and collection.
- **Reference ownership.** A separate host probe passed raw addresses through the same exported API. It transferred one owned reference with `PyTuple_SetItem` and fetched the same address with `PyTuple_GetItem`. Releasing the tuple cleared a weak reference to the item. In a second trial, promoting the borrow with `_Py_IncRef` kept the item alive after tuple release. A worker queried its type at that address and dropped the last reference. Collection cleared the weak reference on both hosts.
- **Buffers and threads.** The buffer descriptor retains its public layout. Exporters own the backing storage, and the host keeps the owner alive until release. watchfiles imports no buffer API. BLAKE3 exercises buffer acquisition and release during a free-threaded update.

These runs establish independence from stock object offsets on the exercised paths. Python introspection can report an object's basic size, as the control demonstrates. Moving objects and Lucifer's task scheduler remain untested.

## Second package, BLAKE3

The unmodified 1.0.11 PyPI sdist built with its Cargo.lock, PyO3 0.29.2 and maturin 1.16.0. The build used `maturin build --locked --features pyo3/abi3t-py315 --compatibility linux -i "$STOCK_PYTHON"`, with the stock 3.15.2t interpreter as the target. Both hosts loaded the same native member of the resulting `blake3-1.0.11-cp315-abi3.abi3t-linux_x86_64.whl` and checked its bytes against the wheel. Native member SHA-256 was `7818b4df0e27700499c06a54d847b2eae514b9d2fcdf544461d0b66c377fc61f`. Of its 103 Python imports, 82 overlap watchfiles. Additions include `PyObject_GetBuffer`, `PyBuffer_IsContiguous` and `PyBuffer_Release`. [BLAKE3 release and sources](https://pypi.org/project/blake3/1.0.11/#files)

**What broke was test collection.** The unmodified test module raised `ModuleNotFoundError` at its top-level `import numpy` on the first altered host. NumPy is a test dependency here. In a scratch copy, moving that one import into its sole consumer, `test_strided_array_fails`, allowed the other **27 upstream tests to pass on each host** with that case deselected. The NumPy exporter case remains unverified.

Separately, both hosts passed all 22 published unkeyed vectors and rejected a strided Python memoryview with `BufferError`. A Python exporter supplied a bytearray during a 10 KiB update, received exactly one release for its view and could immediately resize the bytearray. Collection reclaimed the exporter. Two workers updated the same hasher. Both calls returned that hasher by identity, and the digest matched serial input. The GIL stayed disabled. These checks exercise buffer ownership, a native call that detaches the calling thread, and access from multiple threads.

## Native imports

`nm -D --undefined-only` on the extracted watchfiles shared object gives 90 Python and 88 system/toolchain names. Data and function classifications below come from the release manifest. All names are listed. The system list omits ELF version suffixes, which the same command prints. Direct ELF dependencies are `libc.so.6`, `libgcc_s.so.1` and `ld-linux-x86-64.so.2`. [Stable ABI manifest](https://github.com/python/cpython/blob/v3.15.2/Misc/stable_abi.toml)

Python functions (74)

```text
PyBytes_AsString PyBytes_Size PyDict_Next PyDict_Size PyErr_CheckSignals
PyErr_GetRaisedException PyErr_GivenExceptionMatches PyErr_NewExceptionWithDoc PyErr_PrintEx
PyErr_SetObject PyErr_SetRaisedException PyErr_SetString PyErr_WriteUnraisable
PyEval_RestoreThread PyEval_SaveThread PyException_GetTraceback PyException_SetCause
PyException_SetTraceback PyGILState_Ensure PyGILState_Release PyImport_Import PyIter_NextItem
PyList_Append PyList_New PyLong_AsUnsignedLongLong PyLong_FromLong PyLong_FromSsize_t
PyNumber_Index PyObject_CallNoArgs PyObject_DelItem PyObject_GC_UnTrack
PyObject_GenericGetDict PyObject_GenericSetDict PyObject_GetAttr PyObject_GetItem
PyObject_GetIter PyObject_GetTypeData PyObject_IsTrue PyObject_Repr PyObject_SetAttr
PyObject_SetAttrString PyObject_SetItem PyObject_Size PyObject_Str PyObject_VectorcallMethod
PySequence_Check PySet_Add PySet_New PyTraceBack_Print PyTuple_GetItem PyTuple_New
PyTuple_SetItem PyTuple_Size PyType_Freeze PyType_FromSlots PyType_GetFlags
PyType_GetModuleName PyType_GetName PyType_GetQualName PyType_GetSlot PyType_IsSubtype
PyUnicode_AsEncodedString PyUnicode_AsUTF8AndSize PyUnicode_EqualToUTF8AndSize
PyUnicode_FromStringAndSize PyUnicode_InternInPlace Py_GetConstantBorrowed Py_IS_TYPE
Py_InitializeEx Py_IsFinalizing Py_IsInitialized Py_TYPE _Py_DecRef _Py_IncRef
```

Python data (16)

```text
PyBaseObject_Type PyBool_Type PyExc_AttributeError PyExc_BaseException PyExc_FileNotFoundError
PyExc_OSError PyExc_PermissionError PyExc_RuntimeError PyExc_TypeError PyExc_ValueError
PyList_Type PyLong_Type PyModule_Type PyTuple_Type PyType_Type PyUnicode_Type
```

System and toolchain (88)

```text
_ITM_deregisterTMCloneTable _ITM_registerTMCloneTable _Unwind_Backtrace
_Unwind_DeleteException _Unwind_GetDataRelBase _Unwind_GetIP _Unwind_GetIPInfo
_Unwind_GetLanguageSpecificData _Unwind_GetRegionStart _Unwind_GetTextRelBase
_Unwind_RaiseException _Unwind_Resume _Unwind_SetGR _Unwind_SetIP __cxa_finalize
__cxa_thread_atexit_impl __errno_location __gmon_start__ __tls_get_addr __xpg_strerror_r abort
bcmp calloc clock_gettime clock_nanosleep close closedir dirfd dl_iterate_phdr dlsym
epoll_create1 epoll_ctl epoll_wait eventfd fcntl free fstat64 fstatat64 getauxval getcwd
getenv getrandom gettid inotify_add_watch inotify_init1 inotify_rm_watch lseek64 lstat64
malloc memcmp memcpy memmove memset mmap64 mprotect munmap open64 opendir pause poll
posix_memalign pthread_attr_destroy pthread_attr_getguardsize pthread_attr_getstack
pthread_attr_init pthread_attr_setstacksize pthread_create pthread_detach pthread_getattr_np
pthread_key_create pthread_key_delete pthread_self pthread_setname_np pthread_setspecific read
readdir64 readlink realloc realpath sched_yield sigaltstack stat64 statx strlen syscall
sysconf write writev
```

## What Lucifer would need

At the prototype's base revision (`ae720dc1`), the loader looks up `PyInit_*`. Of watchfiles' 90 imports, 88 names appear in the cp314t oracle export inventory. The exceptions are `Py_IS_TYPE` and `PyType_FromSlots`. Weak stubs can satisfy linking, so each matching operation still needs a behavioural check. Existing negative-basicsize and type-data code gives the type builder somewhere to attach the new slot decoder. [Loader](runtime/interp/import.c) · [type specifications](runtime/capi/typespec.c) · [export inventory](results/abi/cp314t-exports.tsv)

For sizing, assume one nonmoving native object representation per process, existing Lucifer operations reused, and Linux x86-64 as the first target. The opaque mode admits compatible native dependencies throughout the import graph. The existing cp314t mode keeps its own layout. Direct struct access in a legacy dependency, including through a capsule, requires a compatible implementation or a separate process. CPython's 3.15.2 Stable ABI manifest yields 811 function and 141 data names when counting unconditional entries plus `HAVE_FORK` and `PY_HAVE_THREAD_NATIVE_ID`. This is an inventory for review across the ABI families. Checking each entry's applicability and behaviour is part of the work. [ABI contract](https://peps.python.org/pep-0803/) · [Lucifer layout and JIT materialization](docs/DESIGN.md#4-object-model-and-memory)

| Incremental work | Estimated source lines | Basis |
|---|---:|---|
| Loader, metadata and module lifecycle | 600–1,200 | Suffix selection, version/ABI checks, export slots, create/exec, state, reload and error cleanup. The existing loader and module files total 882 lines. |
| Type and callback slots | 800–1,600 | Decode new slot arrays, inheritance, payload alignment, slot lookup, dealloc/traverse/clear and callback signatures. The existing type-spec file is 803 lines. |
| API and exported data | 3,200–8,000 | Allow roughly 4–10 changed lines per function across the 811-name inventory, including shared implementations and data aliases. Reuse working operations, bind static types, constants and exceptions to canonical addresses, fill required stubs. |
| Storage, threading and JIT integration | 1,000–2,500 | Materialize stable addresses on escape, account for roots retained by native code, preserve borrowed/strong/stolen references, pin buffer storage and metadata until release, and pin tasks across foreign calls, detach and re-entry. |
| Conformance tests | 2,000–5,000 | Positive and negative loader cases, two layouts, ownership on exceptions, slots, concurrent callbacks, buffer release, and reference behaviour against 3.15t. |

The resulting estimate is **5.6k–13.3k implementation lines plus 2k–5k test lines**. This assumes the existing runtime supplies the underlying Python operations. An unfinished subsystem behind a stub, a moving collector, or transparent mixed-layout native calls would need separate sizing. Python-language and stdlib compatibility with packages requiring 3.15 also needs its own acceptance criteria. The 3.14t runtime cannot claim the cp315 wheel tag from this experiment alone. [Carrier pinning](docs/DESIGN.md#54-pinning) · [buffer implementation](runtime/capi/buffer.c)

## Local evidence

The scratch directory `build/abi3t-boundary/` retains the two host builds, both wheels, the build Makefile, `check_watch.py`, `watch_lifetime.py`, `refs.py`, `check_blake.py`, and per-run logs. The experiment used 3 build and 12 test invocations, all serialized. The negative layout control and the original BLAKE3 collection failure are included in that count.
