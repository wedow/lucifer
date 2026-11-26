#ifdef UPPER_ONLY

/* Handwritten timing ceiling for the complete held-out calculation. */
static inline double
transfer_upper(double a, double b)
{
    double x = a + 1.0;
    double y = b * 2.0;
    return (y - x) * 0.5;
}

#else

static PyObject *
transfer_probe(PyObject *self, PyObject *pair)
{
    double first, second;
    if (!PyArg_ParseTuple(pair, "dd", &first, &second)) {
        return NULL;
    }
    return PyFloat_FromDouble(second - first);
}

#endif
