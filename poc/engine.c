#define _GNU_SOURCE
#include <Python.h>
#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>
#include <sys/mman.h>

typedef int (*Kernel)(double, double, double *);

typedef struct {
    PyObject_HEAD
    vectorcallfunc vectorcall;
    PyObject *original;
    PyObject *code;
    PyObject *module;
    PyObject *target;
    void *text;
    Kernel post;
    Kernel lifted;
    size_t length;
    uint64_t epoch;
    PyRefTracer passive_counter;
} Compiled;

typedef struct {
    int watcher;
    PyRefTracer passive_counter;
} Engine;

/* A conservative epoch shared by installations. An insertion cannot replace
   either existing binding. Each closure keeps its two dictionaries alive. */
static _Atomic uint64_t bindings_epoch;

static int bindings_changed(PyDict_WatchEvent event, PyObject *dict,
                            PyObject *key, PyObject *value) {
    if (event != PyDict_EVENT_ADDED && event != PyDict_EVENT_DEALLOCATED) {
        atomic_fetch_add_explicit(&bindings_epoch, 1, memory_order_release);
    }
    return 0;
}

/* Diagnostic arms materialize the same boundary as the ordinary caller. */
static PyObject *call_on_pair(Compiled *c, PyObject *pair) {
    if (c->lifted) {
        double value;
        if (c->lifted(PyFloat_AS_DOUBLE(PyTuple_GET_ITEM(pair, 0)),
                      PyFloat_AS_DOUBLE(PyTuple_GET_ITEM(pair, 1)), &value)) {
            return PyFloat_FromDouble(value);
        }
    }
    return PyObject_CallOneArg(c->target, pair);
}

static PyObject *materialized_result(Compiled *c, const double inputs[2]) {
    PyObject *x = PyFloat_FromDouble(inputs[0]);
    if (!x) {
        return NULL;
    }
    PyObject *y = PyFloat_FromDouble(inputs[1]);
    if (!y) {
        Py_DECREF(x);
        return NULL;
    }
    PyObject *pair = PyTuple_New(2);
    if (!pair) {
        Py_DECREF(x);
        Py_DECREF(y);
        return NULL;
    }
    PyTuple_SET_ITEM(pair, 0, x);
    PyTuple_SET_ITEM(pair, 1, y);
    PyObject *middle = call_on_pair(c, pair);
    Py_DECREF(pair);
    if (!middle) {
        return NULL;
    }
    double result;
    int ok = PyFloat_CheckExact(middle) &&
             c->post(PyFloat_AS_DOUBLE(middle), 0.0, &result);
    Py_DECREF(middle);
    if (!ok) {
        PyErr_SetString(PyExc_SystemError, "unsupported materialized continuation");
        return NULL;
    }
    return PyFloat_FromDouble(result);
}

static PyObject *invoke(PyObject *self, PyObject *const *args, size_t nargsf,
                        PyObject *kwnames) {
    Compiled *c = (Compiled *)self;
    if (c->original == NULL) {
        PyErr_SetString(PyExc_RuntimeError, "cleared specialization");
        return NULL;
    }
    if (PyVectorcall_NARGS(nargsf) == 2 && kwnames == NULL &&
        PyFloat_CheckExact(args[0]) && PyFloat_CheckExact(args[1]) &&
        __atomic_load_n(&((PyFunctionObject *)c->original)->func_code,
                        __ATOMIC_ACQUIRE) == c->code &&
        __atomic_load_n(&c->module->ob_type, __ATOMIC_ACQUIRE) == &PyModule_Type &&
        atomic_load_explicit(&bindings_epoch, memory_order_acquire) == c->epoch &&
        __atomic_load_n(&PyThreadState_Get()->eval_breaker, __ATOMIC_ACQUIRE) == 0) {
        PyRefTracer tracer = PyRefTracer_GetTracer(NULL);
        double output[2];
        if ((tracer == NULL || tracer == c->passive_counter) &&
            ((Kernel)c->text)(PyFloat_AS_DOUBLE(args[0]), PyFloat_AS_DOUBLE(args[1]),
                              output)) {
            if (c->post) {
                return materialized_result(c, output);
            }
            return PyFloat_FromDouble(output[0]);
        }
    }
    return PyObject_Vectorcall(c->original, args, nargsf, kwnames);
}

static int visit_compiled(Compiled *c, visitproc visit, void *arg) {
    Py_VISIT(c->original);
    Py_VISIT(c->code);
    Py_VISIT(c->module);
    Py_VISIT(c->target);
    return 0;
}

static int clear_compiled(Compiled *c) {
    Py_CLEAR(c->original);
    Py_CLEAR(c->code);
    Py_CLEAR(c->module);
    Py_CLEAR(c->target);
    return 0;
}

static void free_compiled(Compiled *c) {
    PyObject_GC_UnTrack(c);
    clear_compiled(c);
    munmap(c->text, c->length);
    PyObject_GC_Del(c);
}

static PyTypeObject CompiledType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "_engine.Compiled",
    .tp_basicsize = sizeof(Compiled),
    .tp_flags = Py_TPFLAGS_DEFAULT | Py_TPFLAGS_HAVE_VECTORCALL | Py_TPFLAGS_HAVE_GC,
    .tp_vectorcall_offset = offsetof(Compiled, vectorcall),
    .tp_call = PyVectorcall_Call,
    .tp_traverse = (traverseproc)visit_compiled,
    .tp_clear = (inquiry)clear_compiled,
    .tp_dealloc = (destructor)free_compiled,
};

static PyObject *entry(PyObject *self, PyObject *target) {
    if (!PyCFunction_CheckExact(target) || PyCFunction_GET_FLAGS(target) != METH_O) {
        PyErr_SetString(PyExc_ValueError, "require an exact METH_O builtin");
        return NULL;
    }
    void *address = (void *)PyCFunction_GET_FUNCTION(target);
    Dl_info dso;
    if (!dladdr(address, &dso) || !dso.dli_fname || !dso.dli_fbase) {
        PyErr_SetString(PyExc_ValueError, "method entry has no loaded image");
        return NULL;
    }
    return Py_BuildValue("(KKs)", (unsigned long long)(uintptr_t)address,
                         (unsigned long long)(uintptr_t)dso.dli_fbase, dso.dli_fname);
}

static PyObject *layout(PyObject *self, PyObject *unused) {
    return Py_BuildValue("{s:n,s:n,s:n,s:n,s:K,s:K}",
                         "type", (Py_ssize_t)offsetof(PyObject, ob_type),
                         "size", (Py_ssize_t)offsetof(PyVarObject, ob_size),
                         "items", (Py_ssize_t)offsetof(PyTupleObject, ob_item),
                         "value", (Py_ssize_t)offsetof(PyFloatObject, ob_fval),
                         "tuple_type", (unsigned long long)(uintptr_t)&PyTuple_Type,
                         "float_type", (unsigned long long)(uintptr_t)&PyFloat_Type);
}

static PyObject *install(PyObject *self, PyObject *args) {
    PyObject *original, *global, *module, *attr, *target, *bytes, *code = NULL;
    Py_ssize_t post_offset = 0, lifted_offset = 0;
    if (!PyArg_ParseTuple(args, "OOOOOO|Onn:install", &original, &global, &module,
                          &attr, &target, &bytes, &code, &post_offset, &lifted_offset)) {
        return NULL;
    }
    if (!PyFunction_Check(original) || !PyModule_CheckExact(module) ||
        !PyUnicode_CheckExact(global) || !PyUnicode_CheckExact(attr) ||
        !PyCFunction_CheckExact(target) || PyCFunction_GET_FLAGS(target) != METH_O ||
        !PyBytes_CheckExact(bytes) || PyBytes_GET_SIZE(bytes) == 0 ||
        (code && !PyCode_Check(code)) || post_offset < 0 || lifted_offset < 0 ||
        post_offset >= PyBytes_GET_SIZE(bytes) || lifted_offset >= PyBytes_GET_SIZE(bytes) ||
        (lifted_offset && !post_offset)) {
        PyErr_SetString(PyExc_ValueError, "unsupported specialization inputs");
        return NULL;
    }
    Engine *engine = PyModule_GetState(self);
    PyObject *globals = PyFunction_GET_GLOBALS(original);
    PyObject *attrs = PyModule_GetDict(module);
    PyObject *seen_global = NULL, *seen_attr = NULL;
    uint64_t epoch = 0;
    int ok;
    /* Install while excluding a writer between its notification and store.
       Any later mutation invalidates the captured epoch before its store. */
    Py_BEGIN_CRITICAL_SECTION2(globals, attrs);
    ok = PyDict_Watch(engine->watcher, globals) == 0 &&
         PyDict_Watch(engine->watcher, attrs) == 0;
    epoch = atomic_load_explicit(&bindings_epoch, memory_order_acquire);
    Py_END_CRITICAL_SECTION2();
    if (ok) {
        ok = PyDict_GetItemRef(globals, global, &seen_global) == 1 &&
             seen_global == module &&
             PyDict_GetItemRef(attrs, attr, &seen_attr) == 1 &&
             seen_attr == target;
    }
    Py_XDECREF(seen_global);
    Py_XDECREF(seen_attr);
    if (!ok) {
        return PyErr_Occurred() ? NULL : Py_NewRef(original);
    }
    size_t length = (size_t)PyBytes_GET_SIZE(bytes);
    void *mem = mmap(NULL, length, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) {
        return PyErr_SetFromErrno(PyExc_OSError);
    }
    memcpy(mem, PyBytes_AS_STRING(bytes), length);
    if (mprotect(mem, length, PROT_READ | PROT_EXEC) < 0) {
        PyErr_SetFromErrno(PyExc_OSError);
        munmap(mem, length);
        return NULL;
    }
    Compiled *c = PyObject_GC_New(Compiled, &CompiledType);
    if (!c) {
        munmap(mem, length);
        return NULL;
    }
    c->vectorcall = invoke;
    c->original = Py_NewRef(original);
    c->code = code ? Py_NewRef(code) : PyObject_GetAttrString(original, "__code__");
    c->module = Py_NewRef(module);
    c->target = Py_NewRef(target);
    c->epoch = epoch;
    c->passive_counter = __atomic_load_n(&engine->passive_counter, __ATOMIC_ACQUIRE);
    c->text = mem;
    c->post = post_offset ? (Kernel)((char *)mem + post_offset) : NULL;
    c->lifted = lifted_offset ? (Kernel)((char *)mem + lifted_offset) : NULL;
    c->length = length;
    if (!c->code) {
        clear_compiled(c);
        munmap(mem, length);
        PyObject_GC_Del(c);
        return NULL;
    }
    PyObject_GC_Track(c);
    return (PyObject *)c;
}

/* Only the measurement harness opts in to counting the optimized shape.
   Any other reference tracer, including tracemalloc, takes the fallback. */
static PyObject *allow_counter(PyObject *self, PyObject *capsule) {
    void *address = PyCapsule_GetPointer(capsule, "poc.meter_reftracer");
    if (!address) {
        return NULL;
    }
    Engine *engine = PyModule_GetState(self);
    __atomic_store_n(&engine->passive_counter, (PyRefTracer)address, __ATOMIC_RELEASE);
    Py_RETURN_NONE;
}

/* Handwritten whole-caller ceilings, independent of the specialization path. */
#define UPPER_ONLY
#include "transfer.inc"

static int two_floats(PyObject *const *args, Py_ssize_t n) {
    if (n == 2 && PyFloat_CheckExact(args[0]) && PyFloat_CheckExact(args[1])) {
        return 1;
    }
    PyErr_SetString(PyExc_TypeError, "upper bound expects two exact floats");
    return 0;
}

static PyObject *upper_primary(PyObject *self, PyObject *const *args, Py_ssize_t n) {
    if (!two_floats(args, n)) {
        return NULL;
    }
    double x = PyFloat_AS_DOUBLE(args[0]) + 1.0;
    double y = PyFloat_AS_DOUBLE(args[1]) * 2.0;
    if (x == 0.0) {
        PyErr_SetString(PyExc_ValueError, "zero first item");
        return NULL;
    }
    return PyFloat_FromDouble((x + y) * 0.5);
}

static PyObject *upper_transfer(PyObject *self, PyObject *const *args, Py_ssize_t n) {
    if (!two_floats(args, n)) {
        return NULL;
    }
    return PyFloat_FromDouble(transfer_upper(PyFloat_AS_DOUBLE(args[0]),
                                             PyFloat_AS_DOUBLE(args[1])));
}

static PyMethodDef methods[] = {
    {"entry", entry, METH_O, NULL},
    {"layout", layout, METH_NOARGS, NULL},
    {"install", install, METH_VARARGS, NULL},
    {"allow_counter", allow_counter, METH_O, NULL},
    {"upper_primary", _PyCFunction_CAST(upper_primary), METH_FASTCALL, NULL},
    {"upper_transfer", _PyCFunction_CAST(upper_transfer), METH_FASTCALL, NULL},
    {NULL}
};

static int engine_exec(PyObject *self) {
    if (PyType_Ready(&CompiledType) < 0) {
        return -1;
    }
    /* Watcher registrations last for the interpreter lifetime. Reuse one
       slot even if the Python module is removed and imported again. */
    const char *key = "_native_poc_bindings_watcher";
    PyObject *state = PyInterpreterState_GetDict(PyInterpreterState_Get());
    PyObject *id = NULL;
    if (!state || PyDict_GetItemStringRef(state, key, &id) < 0) {
        return -1;
    }
    Engine *engine = PyModule_GetState(self);
    if (id) {
        engine->watcher = (int)PyLong_AsLong(id);
        Py_DECREF(id);
        return engine->watcher < 0 ? -1 : 0;
    }
    engine->watcher = PyDict_AddWatcher(bindings_changed);
    if (engine->watcher < 0) {
        return -1;
    }
    id = PyLong_FromLong(engine->watcher);
    int saved = id ? PyDict_SetItemString(state, key, id) : -1;
    Py_XDECREF(id);
    if (saved < 0) {
        PyDict_ClearWatcher(engine->watcher);
    }
    return saved;
}

static PyModuleDef_Slot slots[] = {
    {Py_mod_exec, engine_exec},
    {Py_mod_gil, Py_MOD_GIL_NOT_USED},
    {Py_mod_multiple_interpreters, Py_MOD_MULTIPLE_INTERPRETERS_NOT_SUPPORTED},
    {0},
};

static struct PyModuleDef module = {
    PyModuleDef_HEAD_INIT, "_engine", NULL, sizeof(Engine), methods, slots
};

PyMODINIT_FUNC PyInit__engine(void) {
    return PyModuleDef_Init(&module);
}
