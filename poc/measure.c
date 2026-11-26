#include <Python.h>
#include <errno.h>
#include <linux/perf_event.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

enum { PAIRS = 64 };

typedef struct {
    PyObject *callable;
    PyObject *pairs[PAIRS][2];
    Py_ssize_t calls;
} Workload;

static int
parse_workload(PyObject *args, Workload *work)
{
    PyObject *pairs;
    if (!PyArg_ParseTuple(args, "OOn", &work->callable, &pairs, &work->calls)) {
        return -1;
    }
    if (work->calls <= 0 || !PyTuple_CheckExact(pairs) || PyTuple_GET_SIZE(pairs) != PAIRS) {
        PyErr_SetString(PyExc_ValueError, "expected 64 input pairs and a positive call count");
        return -1;
    }
    for (int i = 0; i < PAIRS; ++i) {
        PyObject *pair = PyTuple_GET_ITEM(pairs, i);
        if (!PyTuple_CheckExact(pair) || PyTuple_GET_SIZE(pair) != 2) {
            PyErr_SetString(PyExc_TypeError, "each input must be a pair");
            return -1;
        }
        for (int j = 0; j < 2; ++j) {
            work->pairs[i][j] = PyTuple_GET_ITEM(pair, j);
            if (!PyFloat_CheckExact(work->pairs[i][j])) {
                PyErr_SetString(PyExc_TypeError, "expected preboxed float inputs");
                return -1;
            }
        }
    }
    return 0;
}

static int
run(Workload *work, uint64_t *checksum)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    for (Py_ssize_t i = 0; i < work->calls; ++i) {
        PyObject *result = PyObject_Vectorcall(work->callable, work->pairs[i % PAIRS], 2, NULL);
        if (!result) {
            return -1;
        }
        if (!PyFloat_CheckExact(result)) {
            Py_DECREF(result);
            PyErr_SetString(PyExc_TypeError, "the measured caller must return an exact float");
            return -1;
        }
        double value = PyFloat_AS_DOUBLE(result);
        uint64_t bits;
        memcpy(&bits, &value, sizeof(bits));
        hash = (hash ^ bits) * UINT64_C(1099511628211);
        Py_DECREF(result);
    }
    *checksum = hash;
    return 0;
}

static PyObject *
sample(PyObject *self, PyObject *args)
{
    Workload work;
    if (parse_workload(args, &work) < 0) {
        return NULL;
    }
    struct perf_event_attr attr = {
        .type = PERF_TYPE_HARDWARE,
        .size = sizeof(attr),
        .config = PERF_COUNT_HW_INSTRUCTIONS,
        .read_format = PERF_FORMAT_TOTAL_TIME_ENABLED | PERF_FORMAT_TOTAL_TIME_RUNNING,
        .disabled = 1,
        .pinned = 1,
        .exclude_kernel = 1,
        .exclude_hv = 1,
    };
    int fd = syscall(SYS_perf_event_open, &attr, 0, -1, -1, PERF_FLAG_FD_CLOEXEC);
    int perf_error = fd < 0 ? errno : 0;
    if (!perf_error && ioctl(fd, PERF_EVENT_IOC_ENABLE, 0) < 0) {
        perf_error = errno;
    }

    struct timespec start, stop;
    uint64_t checksum;
    int clock_error = 0, failed = 0;
    if (clock_gettime(CLOCK_MONOTONIC_RAW, &start) < 0) {
        clock_error = errno;
    } else if (run(&work, &checksum) < 0) {
        failed = 1;
    } else if (clock_gettime(CLOCK_MONOTONIC_RAW, &stop) < 0) {
        clock_error = errno;
    }

    struct { uint64_t value, enabled, running; } event = {0};
    if (!perf_error && ioctl(fd, PERF_EVENT_IOC_DISABLE, 0) < 0) {
        perf_error = errno;
    }
    if (!perf_error) {
        ssize_t count = read(fd, &event, sizeof(event));
        if (count < 0) {
            perf_error = errno;
        } else if (count != sizeof(event) || event.value == 0 || event.running == 0 ||
                   event.enabled != event.running) {
            perf_error = EIO;
        }
    }
    if (fd >= 0) {
        close(fd);
    }
    if (failed) {
        return NULL;
    }
    if (clock_error) {
        errno = clock_error;
        return PyErr_SetFromErrno(PyExc_OSError);
    }
    long long ns = (long long)(stop.tv_sec - start.tv_sec) * 1000000000LL
        + stop.tv_nsec - start.tv_nsec;
    if (ns <= 0) {
        PyErr_SetString(PyExc_RuntimeError, "nonpositive sample interval");
        return NULL;
    }
    if (perf_error) {
        return Py_BuildValue("LOsK", ns, Py_None, strerror(perf_error),
                             (unsigned long long)checksum);
    }
    return Py_BuildValue("LKOK", ns, (unsigned long long)event.value, Py_None,
                         (unsigned long long)checksum);
}

typedef struct { unsigned long long floats, tuples; } Counts;
static _Thread_local Counts *active;

static int
trace_creation(PyObject *obj, PyRefTracerEvent event, void *data)
{
    if (active && event == PyRefTracer_CREATE) {
        active->floats += PyFloat_CheckExact(obj);
        active->tuples += PyTuple_CheckExact(obj);
    }
    return 0;
}

static PyObject *
count(PyObject *self, PyObject *args)
{
    Workload work;
    if (parse_workload(args, &work) < 0) {
        return NULL;
    }
    if (PyRefTracer_GetTracer(NULL)) {
        PyErr_SetString(PyExc_RuntimeError, "allocation counting requires a fresh tracer");
        return NULL;
    }
    if (PyRefTracer_SetTracer(trace_creation, NULL) < 0) {
        return NULL;
    }
    Counts counts = {0};
    uint64_t checksum;
    active = &counts;
    int status = run(&work, &checksum);
    active = NULL;
    if (PyRefTracer_SetTracer(NULL, NULL) < 0 || status < 0) {
        return NULL;
    }
    return Py_BuildValue("KKK", counts.floats, counts.tuples, (unsigned long long)checksum);
}

static PyMethodDef methods[] = {
    {"sample", sample, METH_VARARGS, NULL},
    {"count", count, METH_VARARGS, NULL},
    {NULL, NULL, 0, NULL},
};

static int
setup(PyObject *module)
{
    PyObject *capsule = PyCapsule_New((void *)trace_creation, "poc.meter_reftracer", NULL);
    return capsule ? PyModule_Add(module, "tracer", capsule) : -1;
}

static PyModuleDef_Slot slots[] = {
    {Py_mod_exec, setup},
    {Py_mod_gil, Py_MOD_GIL_NOT_USED},
    {0, NULL},
};

static struct PyModuleDef module = {
    PyModuleDef_HEAD_INIT, "_meter", NULL, 0, methods, slots
};

PyMODINIT_FUNC
PyInit__meter(void)
{
    return PyModuleDef_Init(&module);
}
