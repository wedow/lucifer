/* Standalone, single-threaded allocation probe. Install once per process. */
#define PY_SSIZE_T_CLEAN
#define NPY_TARGET_VERSION NPY_1_22_API_VERSION
#define NPY_NO_DEPRECATED_API NPY_1_7_API_VERSION
#include <Python.h>
#include <numpy/arrayobject.h>

static PyDataMemAllocator parent;
static PyObject *parent_capsule;
static size_t counts, bytes, full, target, arrays;
static int recording;

static void record(size_t n)
{
    if (recording) {
        counts++;
        bytes += n;
        full += n == target;
    }
}

static void *alloc_data(void *ctx, size_t n)
{
    record(n);
    return parent.malloc(ctx, n);
}

static void *calloc_data(void *ctx, size_t n, size_t size)
{
    record(n * size);
    return parent.calloc(ctx, n, size);
}

static void *resize_data(void *ctx, void *ptr, size_t n)
{
    record(n);
    return parent.realloc(ctx, ptr, n);
}

#ifdef Py_GIL_DISABLED
static int trace(PyObject *obj, PyRefTracerEvent event, void *unused)
{
    (void)unused;
    if (recording && event == PyRefTracer_CREATE && Py_TYPE(obj) == &PyArray_Type)
        arrays++;
    return 0;
}

#endif

static PyObject *install(PyObject *self, PyObject *ignored)
{
    (void)self;
    (void)ignored;
    static PyDataMem_Handler meter = {.name = "array bytes", .version = 1};
    if (parent_capsule) {
        PyErr_SetString(PyExc_RuntimeError, "meter requires a fresh process");
        return NULL;
    }
    parent_capsule = PyDataMem_GetHandler();
    if (!parent_capsule) return NULL;
    PyDataMem_Handler *original = PyCapsule_GetPointer(parent_capsule, "mem_handler");
    if (!original) return NULL;
    parent = original->allocator;
    meter.allocator = (PyDataMemAllocator){parent.ctx, alloc_data, calloc_data,
                                           resize_data, parent.free};
    PyObject *capsule = PyCapsule_New(&meter, "mem_handler", NULL);
    if (!capsule) return NULL;
    PyObject *old = PyDataMem_SetHandler(capsule);
    Py_DECREF(capsule);
    if (!old) return NULL;
    Py_DECREF(old);
#ifdef Py_GIL_DISABLED
    if (PyRefTracer_GetTracer(NULL)) {
        PyErr_SetString(PyExc_RuntimeError, "another reference tracer is active");
        return NULL;
    }
    if (PyRefTracer_SetTracer(trace, NULL) < 0) return NULL;
#endif
    Py_RETURN_NONE;
}

static PyObject *start(PyObject *self, PyObject *size)
{
    (void)self;
    target = PyLong_AsSize_t(size);
    if (PyErr_Occurred()) return NULL;
    counts = bytes = full = arrays = 0;
    recording = 1;
    Py_RETURN_NONE;
}

static PyObject *stop(PyObject *self, PyObject *ignored)
{
    (void)self;
    (void)ignored;
    recording = 0;
    return Py_BuildValue("(nnnn)", (Py_ssize_t)counts, (Py_ssize_t)bytes,
                         (Py_ssize_t)full, (Py_ssize_t)arrays);
}

static PyMethodDef methods[] = {
    {"install", install, METH_NOARGS, NULL}, {"start", start, METH_O, NULL},
    {"stop", stop, METH_NOARGS, NULL}, {NULL, NULL, 0, NULL}
};

#ifdef Py_GIL_DISABLED
static PyModuleDef_Slot slots[] = {{Py_mod_gil, Py_MOD_GIL_NOT_USED}, {0, NULL}};
#endif
static struct PyModuleDef module = {
    PyModuleDef_HEAD_INIT, .m_name = "_meter", .m_methods = methods,
#ifdef Py_GIL_DISABLED
    .m_slots = slots,
#endif
};

PyMODINIT_FUNC PyInit__meter(void)
{
    import_array();
#ifdef Py_GIL_DISABLED
    return PyModuleDef_Init(&module);
#else
    return PyModule_Create(&module);
#endif
}
