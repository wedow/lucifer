#include <Python.h>

/* Consume the first two coordinates; any trailing coordinates are ignored. */
static PyObject *
consume(PyObject *self, PyObject *coordinates)
{
    PyObject *first = PyTuple_GetItem(coordinates, 0);
    if (first == NULL) {
        return NULL;
    }
    PyObject *second = PyTuple_GetItem(coordinates, 1);
    if (second == NULL) {
        return NULL;
    }
    if (!PyFloat_CheckExact(first) || !PyFloat_CheckExact(second)) {
        PyErr_SetString(PyExc_TypeError, "coordinates must be exact floats");
        return NULL;
    }
    double x = PyFloat_AS_DOUBLE(first);
    double y = PyFloat_AS_DOUBLE(second);
    return PyFloat_FromDouble(x * (x - y));
}

/* Handwritten whole-caller timing ceiling, for two exact floats only. */
static PyObject *
upper_other(PyObject *self, PyObject *const *args, Py_ssize_t nargs)
{
    if (nargs != 2 || !PyFloat_CheckExact(args[0]) || !PyFloat_CheckExact(args[1])) {
        PyErr_SetString(PyExc_TypeError, "expected two exact floats");
        return NULL;
    }
    double x = PyFloat_AS_DOUBLE(args[0]) + 1.0;
    double y = PyFloat_AS_DOUBLE(args[1]) * 2.0;
    return PyFloat_FromDouble((x * (x - y)) * 0.5);
}

static PyMethodDef methods[] = {
    {"consume", consume, METH_O, NULL},
    {"upper_other", (PyCFunction)(void (*)(void))upper_other, METH_FASTCALL, NULL},
    {NULL, NULL, 0, NULL}
};

static PyModuleDef_Slot slots[] = {
    {Py_mod_gil, Py_MOD_GIL_NOT_USED},
    {0, NULL}
};

static struct PyModuleDef module = {
    PyModuleDef_HEAD_INIT,
    .m_name = "_other",
    .m_methods = methods,
    .m_slots = slots
};

PyMODINIT_FUNC
PyInit__other(void)
{
    return PyModuleDef_Init(&module);
}
