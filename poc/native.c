#include <Python.h>
#include "transfer.inc"

static PyObject *combine(PyObject *self, PyObject *pair) {
    if (!PyTuple_CheckExact(pair) || PyTuple_GET_SIZE(pair) != 2) {
        PyErr_SetString(PyExc_TypeError, "expected a pair");
        return NULL;
    }
    PyObject *left = PyTuple_GET_ITEM(pair, 0);
    PyObject *right = PyTuple_GET_ITEM(pair, 1);
    if (!PyFloat_CheckExact(left) || !PyFloat_CheckExact(right)) {
        PyErr_SetString(PyExc_TypeError, "expected floats");
        return NULL;
    }
    double x = PyFloat_AS_DOUBLE(left);
    if (x == 0.0) {
        PyErr_SetString(PyExc_ValueError, "zero first item");
        return NULL;
    }
    return PyFloat_FromDouble(x + PyFloat_AS_DOUBLE(right));
}

static PyObject *kept;
static PyObject *publish(PyObject *self, PyObject *pair) {
    Py_XSETREF(kept, Py_NewRef(pair));
    return combine(self, pair);
}
static PyObject *saved(PyObject *self, PyObject *unused) {
    return Py_XNewRef(kept);
}
static PyMethodDef methods[] = {
    {"combine", combine, METH_O, NULL},
    {"publish", publish, METH_O, NULL},
    {"saved", saved, METH_NOARGS, NULL},
    {"transfer_probe", transfer_probe, METH_O, NULL},
    {NULL}
};
static PyModuleDef_Slot slots[] = {{Py_mod_gil, Py_MOD_GIL_NOT_USED}, {0}};
static struct PyModuleDef module = {
    PyModuleDef_HEAD_INIT, "native", NULL, 0, methods, slots
};
PyMODINIT_FUNC PyInit_native(void) { return PyModuleDef_Init(&module); }
