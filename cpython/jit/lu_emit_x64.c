/*
 * Kill-Test 1: Direct x86-64 Machine Code Emitter, Runtime Helpers,
 * Mid-Trace Deoptimization, Side-Exit Bridge Patching, and Trace Table.
 */

#include "lu_jit.h"
#include "pycore_dict.h"
#include "pycore_long.h"
#include "pycore_object.h"
#include "pycore_pystate.h"
#include "pycore_ceval.h"
#include "pycore_frame.h"
#include "pycore_unicodeobject.h"
#include "pycore_range.h"
#include "pycore_list.h"
#include <pthread.h>
#include <errno.h>
#include <limits.h>
#include <sys/mman.h>
#include <string.h>
#include <stdio.h>
#include <wchar.h>

/* Runtime JIT configuration (-X lucifer_jit=off|on|always, -X lucifer_stress=deopt[:N]) */
uint16_t lu_jit_threshold = 512;
int      lu_jit_stress_deopt = 0;
static _Thread_local int64_t lu_tls_deopt_ctr = 0;

static const wchar_t *
xoption_value(const wchar_t *option, const wchar_t *name)
{
    size_t len = wcslen(name);
    if (wcsncmp(option, name, len) != 0) {
        return NULL;
    }
    if (option[len] == L'=') {
        return option + len + 1;
    }
    return option[len] == L'\0' ? option + len : NULL;
}

static int
deopt_interval(const wchar_t *value)
{
    if (wcscmp(value, L"deopt") == 0) {
        return 7;
    }
    if (wcsncmp(value, L"deopt:", 6) != 0) {
        return 0;
    }
    wchar_t *end;
    errno = 0;
    long interval = wcstol(value + 6, &end, 10);
    if (errno == ERANGE || *end || interval <= 0 || interval > INT_MAX) {
        return 0;
    }
    return (int)interval;
}

static PyStatus
invalid_xoption(const char *name, const wchar_t *value)
{
    PyObject *arg = PyUnicode_FromWideChar(value, -1);
    if (arg == NULL) {
        return PyStatus_NoMemory();
    }
    PyObject *message = PyUnicode_FromFormat("-X %s: invalid value %R\n", name, arg);
    Py_DECREF(arg);
    if (message == NULL) {
        return PyStatus_NoMemory();
    }
    const char *text = PyUnicode_AsUTF8(message);
    if (text == NULL) {
        Py_DECREF(message);
        return PyStatus_NoMemory();
    }
    fputs(text, stderr);
    Py_DECREF(message);
    return PyStatus_Exit(2);
}

PyStatus
_lu_jit_init_config(const PyConfig *config)
{
    if (!config) return PyStatus_Ok();
    uint16_t threshold = lu_jit_threshold;
    int stress_deopt = lu_jit_stress_deopt;
    for (Py_ssize_t i = 0; i < config->xoptions.length; i++) {
        const wchar_t *opt = config->xoptions.items[i];
        if (!opt) continue;

        const wchar_t *value = xoption_value(opt, L"lucifer_jit");
        if (value != NULL) {
            if (wcscmp(value, L"off") == 0) {
                threshold = 0;
            } else if (wcscmp(value, L"on") == 0) {
                threshold = 512;
            } else if (wcscmp(value, L"always") == 0) {
                threshold = 2;
            } else {
                return invalid_xoption("lucifer_jit", value);
            }
            continue;
        }

        value = xoption_value(opt, L"lucifer_stress");
        if (value != NULL) {
            stress_deopt = deopt_interval(value);
            if (stress_deopt == 0) {
                return invalid_xoption("lucifer_stress", value);
            }
        }
    }
    lu_jit_threshold = threshold;
    lu_jit_stress_deopt = stress_deopt;
    return PyStatus_Ok();
}

/* ---- Executable Code Arena (16 MB RWX for kill-test, mutex-protected) ---- */

#define KT_ARENA_SIZE (16 * 1024 * 1024)
#define KT_HOT_LIMIT  (8 * 1024 * 1024)
static uint8_t *g_arena = NULL;
static size_t   g_hot_used = 0;
static size_t   g_cold_used = KT_HOT_LIMIT;
static PyMutex  g_jit_mutex = { 0 };

/* Global watched-dict / type / function epoch (incremented lock-free on any mutation) */
uint64_t kt_global_dict_epoch = 1;
static int kt_dict_watcher_id = -1;
static int kt_type_watcher_id = -1;
static int kt_func_watcher_id = -1;

static int
kt_dict_watcher_cb(PyDict_WatchEvent event, PyObject *dict,
                   PyObject *key, PyObject *new_value)
{
    (void)event; (void)dict; (void)key; (void)new_value;
    __atomic_add_fetch(&kt_global_dict_epoch, 1, __ATOMIC_RELEASE);
    return 0;
}

static int
kt_type_watcher_cb(PyTypeObject *tp)
{
    (void)tp;
    __atomic_add_fetch(&kt_global_dict_epoch, 1, __ATOMIC_RELEASE);
    return 0;
}

static int
kt_func_watcher_cb(PyFunction_WatchEvent event, PyFunctionObject *func, PyObject *new_value)
{
    (void)func; (void)new_value;
    if (event == PyFunction_EVENT_MODIFY_CODE ||
        event == PyFunction_EVENT_MODIFY_DEFAULTS ||
        event == PyFunction_EVENT_MODIFY_KWDEFAULTS) {
        __atomic_add_fetch(&kt_global_dict_epoch, 1, __ATOMIC_RELEASE);
    }
    return 0;
}

int
kt_watch_dict(PyObject *dict)
{
    if (!dict || !PyDict_CheckExact(dict)) return 0;
    int wid = __atomic_load_n(&kt_dict_watcher_id, __ATOMIC_ACQUIRE);
    if (wid < 0) {
        PyMutex_Lock(&g_jit_mutex);
        wid = kt_dict_watcher_id;
        if (wid < 0) {
            wid = PyDict_AddWatcher(kt_dict_watcher_cb);
            if (wid < 0) {
                PyErr_Clear();
                PyMutex_Unlock(&g_jit_mutex);
                return 0;
            }
            __atomic_store_n(&kt_dict_watcher_id, wid, __ATOMIC_RELEASE);
        }
        PyMutex_Unlock(&g_jit_mutex);
    }
    if ((FT_ATOMIC_LOAD_UINT64_RELAXED(((PyDictObject *)dict)->_ma_watcher_tag) & (1ULL << wid)) == 0) {
        if (PyDict_Watch(wid, dict) < 0) {
            PyErr_Clear();
            return 0;
        }
    }
    return 1;
}

int
kt_watch_type(PyTypeObject *tp)
{
    if (!tp) return 0;
    if (tp->tp_flags & (Py_TPFLAGS_IMMUTABLETYPE | _Py_TPFLAGS_STATIC_BUILTIN)) {
        return 1;
    }
    int wid = __atomic_load_n(&kt_type_watcher_id, __ATOMIC_ACQUIRE);
    if (wid < 0) {
        PyMutex_Lock(&g_jit_mutex);
        wid = kt_type_watcher_id;
        if (wid < 0) {
            wid = PyType_AddWatcher(kt_type_watcher_cb);
            if (wid < 0) {
                PyErr_Clear();
                PyMutex_Unlock(&g_jit_mutex);
                return 0;
            }
            __atomic_store_n(&kt_type_watcher_id, wid, __ATOMIC_RELEASE);
        }
        PyMutex_Unlock(&g_jit_mutex);
    }
    if (((tp->tp_watched & (1 << wid)) == 0) ||
        FT_ATOMIC_LOAD_UINT_RELAXED(tp->tp_version_tag) == 0) {
        if (PyType_Watch(wid, (PyObject *)tp) < 0) {
            PyErr_Clear();
            return 0;
        }
    }
    return FT_ATOMIC_LOAD_UINT_RELAXED(tp->tp_version_tag) != 0;
}

int
kt_watch_funcs(void)
{
    int wid = __atomic_load_n(&kt_func_watcher_id, __ATOMIC_ACQUIRE);
    if (wid >= 0) return 1;
    PyMutex_Lock(&g_jit_mutex);
    wid = kt_func_watcher_id;
    if (wid < 0) {
        wid = PyFunction_AddWatcher(kt_func_watcher_cb);
        if (wid < 0) {
            PyErr_Clear();
            PyMutex_Unlock(&g_jit_mutex);
            return 0;
        }
        __atomic_store_n(&kt_func_watcher_id, wid, __ATOMIC_RELEASE);
    }
    PyMutex_Unlock(&g_jit_mutex);
    return 1;
}

/* Small integer string cache "0".."1023" (initialized lazily on first str(small_int)) */
static PyObject *g_int_str_cache[1024];
static int g_int_str_inited = 0;

static void
init_int_str_cache(void)
{
    if (__atomic_load_n(&g_int_str_inited, __ATOMIC_ACQUIRE)) return;
    PyMutex_Lock(&g_jit_mutex);
    if (!g_int_str_inited) {
        for (int i = 0; i < 1024; i++) {
            char buf[16];
            int n = snprintf(buf, sizeof(buf), "%d", i);
            PyObject *s = PyUnicode_FromStringAndSize(buf, n);
            if (s) {
                _Py_SetImmortal(s);
                g_int_str_cache[i] = s;
            }
        }
        __atomic_store_n(&g_int_str_inited, 1, __ATOMIC_RELEASE);
    }
    PyMutex_Unlock(&g_jit_mutex);
}

static int
arena_ensure_init(void)
{
    if (g_arena == NULL) {
        g_arena = (uint8_t *)mmap(NULL, KT_ARENA_SIZE,
                                  PROT_READ | PROT_WRITE | PROT_EXEC,
                                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (g_arena == MAP_FAILED) {
            g_arena = NULL;
            return 0;
        }
        g_hot_used = 0;
        g_cold_used = KT_HOT_LIMIT;
    }
    return 1;
}

static uint8_t *
arena_alloc_hot(size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (!arena_ensure_init() || g_hot_used + n > KT_HOT_LIMIT) return NULL;
    uint8_t *p = g_arena + g_hot_used;
    g_hot_used += n;
    return p;
}

static uint8_t *
arena_alloc_cold(size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (!arena_ensure_init() || g_cold_used + n > KT_ARENA_SIZE) return NULL;
    uint8_t *p = g_arena + g_cold_used;
    g_cold_used += n;
    return p;
}

/* ---- Per-Thread Deferred Decref Buffer (Prevents UAF on Borrowed Trace Regs & Temp Leaks) ---- */

typedef struct {
    int64_t   n;
    PyObject *buf[512];
} KTDeferBuf;

static _Thread_local KTDeferBuf kt_tls_defer = { 0 };
static _Thread_local int kt_in_trace = 0;

static void
kt_rt_drain_defer(void)
{
    while (kt_tls_defer.n > 0) {
        PyObject *o = kt_tls_defer.buf[--kt_tls_defer.n];
        Py_DECREF(o);
    }
}

static inline void
kt_defer_decref(PyObject *old)
{
    if (old == NULL || _kt_is_tagged_int(old) || _Py_IsImmortal(old)) {
        return;
    }
    if (!kt_in_trace) {
        Py_DECREF(old);
        return;
    }
    /* Fast path: owned by current thread with local refcnt > 1 -> cannot free! */
    if (_Py_IsOwnedByCurrentThread(old)) {
        uint32_t local = old->ob_ref_local;
        if (local > 1) {
            old->ob_ref_local = local - 1;
            return;
        }
    }
    if (kt_tls_defer.n < 512) {
        kt_tls_defer.buf[kt_tls_defer.n++] = old;
    } else {
        Py_DECREF(old);
    }
}

static inline PyObject *
kt_defer_own(PyObject *obj)
{
    if (obj != NULL && kt_in_trace && !_Py_IsImmortal(obj)) {
        if (kt_tls_defer.n < 512) {
            kt_tls_defer.buf[kt_tls_defer.n++] = obj;
        }
    }
    return obj;
}

/* ---- Runtime Helpers Called From Emitted x86-64 Code ---- */

PyObject *
kt_rt_box_int(int64_t v)
{
    return kt_defer_own(PyLong_FromLongLong((long long)v));
}

int
kt_rt_unbox_int(PyObject *obj, int64_t *out)
{
    if (obj == NULL) return 0;
    if (_kt_is_tagged_int(obj)) {
        *out = _kt_untag_int(obj);
        return 1;
    }
    if (!PyLong_CheckExact(obj)) return 0;
    PyLongObject *lo = (PyLongObject *)obj;
    uintptr_t tag = lo->long_value.lv_tag;
    uintptr_t ndigits = tag >> _PyLong_NON_SIZE_BITS;
    if (ndigits == 0) {
        *out = 0;
        return 1;
    }
    if (ndigits == 1) {
        int64_t d = (int64_t)lo->long_value.ob_digit[0];
        *out = ((tag & _PyLong_SIGN_MASK) == 2) ? -d : d;
        return 1;
    }
    if (ndigits == 2) {
        int64_t d = ((int64_t)lo->long_value.ob_digit[1] << PyLong_SHIFT) |
                     (int64_t)lo->long_value.ob_digit[0];
        *out = ((tag & _PyLong_SIGN_MASK) == 2) ? -d : d;
        return 1;
    }
    return 0;
}

void
kt_rt_store_inline_obj(PyObject *owner, int byte_off, PyObject *val)
{
    PyObject **slot = (PyObject **)((char *)owner + byte_off);
    PyObject *old = *slot;
    Py_XINCREF(val);
    FT_ATOMIC_STORE_PTR_RELEASE(*slot, val);
    if (old == NULL) {
        PyDictValues *values = _PyObject_InlineValues(owner);
        Py_ssize_t ix = slot - values->values;
        _PyDictValues_AddToInsertionOrder(values, ix);
    } else {
        kt_defer_decref(old);
    }
}

void
kt_rt_store_inline_int(PyObject *owner, int byte_off, int64_t val)
{
    PyObject **slot = (PyObject **)((char *)owner + byte_off);
    PyObject *old = *slot;
    int can_tag = (_PyObject_GetManagedDict(owner) == NULL) && _kt_fits_tagged_int(val);
    PyObject *nv = can_tag ? _kt_tag_int(val)
                           : PyLong_FromLongLong((long long)val);
    if (!nv) return;
    FT_ATOMIC_STORE_PTR_RELEASE(*slot, nv);
    if (old == NULL) {
        PyDictValues *values = _PyObject_InlineValues(owner);
        Py_ssize_t ix = slot - values->values;
        _PyDictValues_AddToInsertionOrder(values, ix);
    } else {
        kt_defer_decref(old);
    }
}

void
kt_rt_store_dict_slot(PyObject *dict, int entry_off, PyObject *val)
{
    PyDictObject *mp = (PyDictObject *)dict;
    PyObject **slot = (PyObject **)((char *)mp->ma_keys + entry_off);
    PyObject *old = *slot;
    Py_XINCREF(val);
    FT_ATOMIC_STORE_PTR_RELEASE(*slot, val);
    if (FT_ATOMIC_LOAD_UINT64_RELAXED(mp->_ma_watcher_tag) & DICT_WATCHER_MASK) {
        __atomic_add_fetch(&kt_global_dict_epoch, 1, __ATOMIC_RELEASE);
    }
    kt_defer_decref(old);
}

void
kt_rt_store_dict_slot_int(PyObject *dict, int entry_off, int64_t val)
{
    PyObject *boxed = PyLong_FromLongLong((long long)val);
    if (!boxed) return;
    PyDictObject *mp = (PyDictObject *)dict;
    PyObject **slot = (PyObject **)((char *)mp->ma_keys + entry_off);
    PyObject *old = *slot;
    FT_ATOMIC_STORE_PTR_RELEASE(*slot, boxed);
    if (FT_ATOMIC_LOAD_UINT64_RELAXED(mp->_ma_watcher_tag) & DICT_WATCHER_MASK) {
        __atomic_add_fetch(&kt_global_dict_epoch, 1, __ATOMIC_RELEASE);
    }
    kt_defer_decref(old);
}

static inline Py_hash_t
kt_str_hash(PyObject *key)
{
    Py_hash_t h = FT_ATOMIC_LOAD_SSIZE_RELAXED(((PyASCIIObject *)key)->hash);
    if (h == -1) h = PyObject_Hash(key);
    return h;
}

int
kt_rt_dict_set_str(PyObject *dict, PyObject *key, PyObject *val)
{
    Py_hash_t h = kt_str_hash(key);
    if (h == -1) return 0;
    return _PyDict_SetItem_KnownHash(dict, key, val, h) == 0 ? 1 : 0;
}

int
kt_rt_dict_set_str_int(PyObject *dict, PyObject *key, int64_t val)
{
    PyObject *vo = PyLong_FromLongLong((long long)val);
    if (!vo) return 0;
    Py_hash_t h = kt_str_hash(key);
    if (h == -1) { Py_DECREF(vo); return 0; }
    int r = _PyDict_SetItem_KnownHash(dict, key, vo, h);
    Py_DECREF(vo);
    return r == 0 ? 1 : 0;
}

int
kt_rt_list_set(PyObject *list, int64_t idx, PyObject *val)
{
    PyListObject *lp = (PyListObject *)list;
    Py_ssize_t n = Py_SIZE(lp);
    if (idx < 0) idx += n;
    if (idx < 0 || idx >= n) return 0;
    PyObject *old = lp->ob_item[idx];
    Py_INCREF(val);
    FT_ATOMIC_STORE_PTR_RELEASE(lp->ob_item[idx], val);
    kt_defer_decref(old);
    return 1;
}

int
kt_rt_list_set_int(PyObject *list, int64_t idx, int64_t val)
{
    PyListObject *lp = (PyListObject *)list;
    Py_ssize_t n = Py_SIZE(lp);
    if (idx < 0) idx += n;
    if (idx < 0 || idx >= n) return 0;
    PyObject *boxed = PyLong_FromLongLong((long long)val);
    if (!boxed) return 0;
    PyObject *old = lp->ob_item[idx];
    FT_ATOMIC_STORE_PTR_RELEASE(lp->ob_item[idx], boxed);
    kt_defer_decref(old);
    return 1;
}

int
kt_rt_list_append(PyObject *list, PyObject *val)
{
    return PyList_Append(list, val) == 0 ? 1 : 0;
}

int
kt_rt_setitem_obj(PyObject *cont, PyObject *key, PyObject *val)
{
    return PyObject_SetItem(cont, key, val) == 0 ? 1 : 0;
}

PyObject *
kt_rt_str_from_int(int64_t v)
{
    if ((uint64_t)v < 1024ULL) {
        if (!__atomic_load_n(&g_int_str_inited, __ATOMIC_ACQUIRE)) {
            init_int_str_cache();
        }
        if (g_int_str_cache[v] != NULL) {
            return g_int_str_cache[v]; /* immortal! */
        }
    }
    char buf[32];
    char *p = buf + sizeof(buf);
    uint64_t u = (v < 0) ? ((uint64_t)(-(v + 1)) + 1ULL) : (uint64_t)v;
    do {
        *--p = (char)('0' + (u % 10));
        u /= 10;
    } while (u != 0);
    if (v < 0) *--p = '-';
    return kt_defer_own(PyUnicode_FromStringAndSize(p, (Py_ssize_t)((buf + sizeof(buf)) - p)));
}

PyObject *
kt_rt_str_replace_1(PyObject *s, int old_ch, PyObject *new_str)
{
    if (PyUnicode_CheckExact(s) && PyUnicode_IS_COMPACT_ASCII(s)) {
        Py_ssize_t len = PyUnicode_GET_LENGTH(s);
        const char *data = (const char *)PyUnicode_1BYTE_DATA(s);
        if (memchr(data, old_ch, (size_t)len) == NULL) {
            return s; /* unchanged borrowed ref — zero refcount churn! */
        }
    }
    char c = (char)old_ch;
    PyObject *old_s = PyUnicode_FromStringAndSize(&c, 1);
    if (!old_s) return NULL;
    PyObject *res = PyUnicode_Replace(s, old_s, new_str, -1);
    Py_DECREF(old_s);
    return kt_defer_own(res);
}

PyObject *
kt_rt_str_join_list(PyObject *sep, PyObject *list)
{
    return kt_defer_own(PyUnicode_Join(sep, list));
}

PyObject *
kt_rt_mark_safe_str(PyObject *s, PyTypeObject *safe_tp)
{
    if (Py_IS_TYPE(s, safe_tp)) {
        return kt_defer_own(Py_NewRef(s));
    }
    PyObject *args[1] = { s };
    return kt_defer_own(PyObject_Vectorcall((PyObject *)safe_tp, args, 1, NULL));
}

PyObject *
kt_rt_dict_lookup_str(PyObject *dict, PyObject *key)
{
    Py_hash_t h = kt_str_hash(key);
    if (h == -1) return NULL;
    PyObject *res = NULL;
    if (_PyDict_GetItemRef_KnownHash((PyDictObject *)dict, key, h, &res) <= 0) {
        return NULL;
    }
    return kt_defer_own(res);
}

int64_t
kt_rt_dict_contains_str(PyObject *dict, PyObject *key)
{
    Py_hash_t h = kt_str_hash(key);
    if (h == -1) return 0;
    return _PyDict_Contains_KnownHash(dict, key, h) == 1 ? 1 : 0;
}

/* Matches CPython Objects/enumobject.c & Objects/rangeobject.c layouts */
typedef struct {
    PyObject_HEAD
    Py_ssize_t en_index;
    PyObject  *en_sit;
    PyObject  *en_result;
    PyObject  *en_longindex;
    PyObject  *one;
} kt_enumobject;

int
kt_rt_enum_step_range(PyObject *enum_obj, int64_t *out_idx, int64_t *out_val)
{
    kt_enumobject *en = (kt_enumobject *)enum_obj;
    if (!Py_IS_TYPE(en, &PyEnum_Type) || en->en_longindex != NULL) return 0;
    PyObject *sit = en->en_sit;
    if (sit == NULL || !Py_IS_TYPE(sit, &PyRangeIter_Type)) return 0;
    _PyRangeIterObject *r = (_PyRangeIterObject *)sit;
    if (r->len <= 0) return 0;
    long val = r->start;
    r->start += r->step;
    r->len--;
    Py_ssize_t idx = en->en_index;
    en->en_index = idx + 1;
    *out_idx = (int64_t)idx;
    *out_val = (int64_t)val;
    return 1;
}

int
kt_rt_enum_step_list(PyObject *enum_obj, int64_t *out_idx, PyObject **out_val)
{
    kt_enumobject *en = (kt_enumobject *)enum_obj;
    if (!Py_IS_TYPE(en, &PyEnum_Type) || en->en_longindex != NULL) return 0;
    PyObject *sit = en->en_sit;
    if (sit == NULL || !Py_IS_TYPE(sit, &PyListIter_Type)) return 0;
    _PyListIterObject *it = (_PyListIterObject *)sit;
    PyListObject *seq = it->it_seq;
    if (seq == NULL) return 0;
    Py_ssize_t i = it->it_index;
    if (i >= Py_SIZE(seq)) return 0;
    PyObject *item = PyList_GET_ITEM(seq, i);
    it->it_index = i + 1;
    Py_ssize_t idx = en->en_index;
    en->en_index = idx + 1;
    *out_idx = (int64_t)idx;
    *out_val = kt_defer_own(Py_NewRef(item));
    return 1;
}

PyObject *
kt_rt_call_obj_1(PyObject *callable, PyObject *a0)
{
    PyObject *args[1] = { a0 };
    return kt_defer_own(PyObject_Vectorcall(callable, args, 1, NULL));
}

PyObject *
kt_rt_call_obj_2(PyObject *callable, PyObject *a0, PyObject *a1)
{
    PyObject *args[2] = { a0, a1 };
    return kt_defer_own(PyObject_Vectorcall(callable, args, 2, NULL));
}

PyObject *
kt_rt_call_method_1(PyObject *descr, PyObject *self, PyObject *a0)
{
    PyObject *args[2] = { self, a0 };
    return kt_defer_own(PyObject_Vectorcall(descr, args, 2, NULL));
}

int64_t
kt_rt_obj_is_truthy(PyObject *obj)
{
    if (obj == Py_True) return 1;
    if (obj == Py_False || obj == Py_None) return 0;
    return PyObject_IsTrue(obj) > 0 ? 1 : 0;
}

PyObject *
kt_rt_new_empty_list(void)
{
    return kt_defer_own(PyList_New(0));
}

/* Store to root frame slot safely (handles owned ref update) */
static void
kt_rt_store_root_slot(_PyInterpreterFrame *root, int slot, PyObject *val)
{
    _PyStackRef old = root->localsplus[slot];
    root->localsplus[slot] = PyStackRef_FromPyObjectNew(val);
    PyStackRef_XCLOSE(old);
}

/* ---- Minimal, Verified x86-64 Assembler ---- */

enum {
    RAX = 0, RCX = 1, RDX = 2, RBX = 3,
    RSP = 4, RBP = 5, RSI = 6, RDI = 7,
    R8  = 8, R9  = 9, R10 = 10, R11 = 11,
    R12 = 12, R13 = 13, R14 = 14, R15 = 15
};

enum {
    CC_O  = 0x0, CC_NO = 0x1, CC_B  = 0x2, CC_AE = 0x3,
    CC_E  = 0x4, CC_NE = 0x5, CC_BE = 0x6, CC_A  = 0x7,
    CC_S  = 0x8, CC_NS = 0x9, CC_L  = 0xC, CC_GE = 0xD,
    CC_LE = 0xE, CC_G  = 0xF
};

typedef struct {
    uint8_t *buf;
    size_t   len;
    size_t   cap;
    int      oom;
} Emit;

static inline void e_u8(Emit *e, uint8_t b) {
    if (e->len < e->cap) e->buf[e->len++] = b; else e->oom = 1;
}
static inline void e_u32(Emit *e, uint32_t v) {
    if (e->len + 4 <= e->cap) { memcpy(e->buf + e->len, &v, 4); e->len += 4; }
    else e->oom = 1;
}
static inline void e_u64(Emit *e, uint64_t v) {
    if (e->len + 8 <= e->cap) { memcpy(e->buf + e->len, &v, 8); e->len += 8; }
    else e->oom = 1;
}
static inline void e_rex(Emit *e, int w, int r, int x, int b) {
    uint8_t v = 0x40 | (w ? 8 : 0) | ((r & 8) ? 4 : 0) | ((x & 8) ? 2 : 0) | ((b & 8) ? 1 : 0);
    if (v != 0x40) e_u8(e, v);
}
static inline void e_modrm_rr(Emit *e, int reg, int rm) {
    e_u8(e, (uint8_t)(0xC0 | ((reg & 7) << 3) | (rm & 7)));
}
static inline void e_modrm_disp(Emit *e, int reg, int base, int32_t disp) {
    int b7 = base & 7;
    if (disp == 0 && b7 != 5) {
        e_u8(e, (uint8_t)(((reg & 7) << 3) | b7));
        if (b7 == 4) e_u8(e, 0x24);
    } else if (disp >= -128 && disp <= 127) {
        e_u8(e, (uint8_t)(0x40 | ((reg & 7) << 3) | b7));
        if (b7 == 4) e_u8(e, 0x24);
        e_u8(e, (uint8_t)(int8_t)disp);
    } else {
        e_u8(e, (uint8_t)(0x80 | ((reg & 7) << 3) | b7));
        if (b7 == 4) e_u8(e, 0x24);
        e_u32(e, (uint32_t)disp);
    }
}

static void e_push(Emit *e, int r) { if (r >= 8) e_u8(e, 0x41); e_u8(e, 0x50 + (r & 7)); }
static void e_pop(Emit *e, int r)  { if (r >= 8) e_u8(e, 0x41); e_u8(e, 0x58 + (r & 7)); }
static void e_ret(Emit *e)         { e_u8(e, 0xC3); }

static void e_mov_rr(Emit *e, int dst, int src) {
    if (dst == src) return;
    e_rex(e, 1, src, 0, dst); e_u8(e, 0x89); e_modrm_rr(e, src, dst);
}
static void e_mov_ri64(Emit *e, int dst, uint64_t imm) {
    if (imm == 0) {
        e_rex(e, 0, dst, 0, dst); e_u8(e, 0x31); e_modrm_rr(e, dst, dst);
        return;
    }
    if (imm <= 0x7FFFFFFFULL) {
        e_rex(e, 0, 0, 0, dst); e_u8(e, 0xB8 + (dst & 7)); e_u32(e, (uint32_t)imm);
        return;
    }
    e_rex(e, 1, 0, 0, dst); e_u8(e, 0xB8 + (dst & 7)); e_u64(e, imm);
}
static void e_mov_rm64(Emit *e, int dst, int base, int32_t disp) {
    e_rex(e, 1, dst, 0, base); e_u8(e, 0x8B); e_modrm_disp(e, dst, base, disp);
}
static void e_mov_rm32(Emit *e, int dst, int base, int32_t disp) {
    e_rex(e, 0, dst, 0, base); e_u8(e, 0x8B); e_modrm_disp(e, dst, base, disp);
}
static void e_mov_mr64(Emit *e, int base, int32_t disp, int src) {
    e_rex(e, 1, src, 0, base); e_u8(e, 0x89); e_modrm_disp(e, src, base, disp);
}
static void e_mov_mr32(Emit *e, int base, int32_t disp, int src) {
    e_rex(e, 0, src, 0, base); e_u8(e, 0x89); e_modrm_disp(e, src, base, disp);
}
static void e_mov_r_sib8(Emit *e, int dst, int base, int idx) {
    /* mov dst, [base + idx*8] */
    e_rex(e, 1, dst, idx, base);
    e_u8(e, 0x8B);
    int b7 = base & 7;
    if (b7 == 5) {
        e_u8(e, (uint8_t)(0x44 | ((dst & 7) << 3)));
        e_u8(e, (uint8_t)(0xC0 | ((idx & 7) << 3) | b7));
        e_u8(e, 0);
    } else {
        e_u8(e, (uint8_t)(0x04 | ((dst & 7) << 3)));
        e_u8(e, (uint8_t)(0xC0 | ((idx & 7) << 3) | b7));
    }
}
static void e_mov_sib8_r(Emit *e, int base, int idx, int src) {
    /* mov [base + idx*8], src */
    e_rex(e, 1, src, idx, base);
    e_u8(e, 0x89);
    int b7 = base & 7;
    if (b7 == 5) {
        e_u8(e, (uint8_t)(0x44 | ((src & 7) << 3)));
        e_u8(e, (uint8_t)(0xC0 | ((idx & 7) << 3) | b7));
        e_u8(e, 0);
    } else {
        e_u8(e, (uint8_t)(0x04 | ((src & 7) << 3)));
        e_u8(e, (uint8_t)(0xC0 | ((idx & 7) << 3) | b7));
    }
}
static void e_imul_rri8(Emit *e, int dst, int src, int8_t imm) {
    e_rex(e, 1, dst, 0, src); e_u8(e, 0x6B); e_modrm_rr(e, dst, src); e_u8(e, (uint8_t)imm);
}
static void e_lea_disp(Emit *e, int dst, int base, int32_t disp) {
    e_rex(e, 1, dst, 0, base); e_u8(e, 0x8D); e_modrm_disp(e, dst, base, disp);
}
static void e_alu_rr(Emit *e, uint8_t op, int dst, int src) {
    e_rex(e, 1, src, 0, dst); e_u8(e, op); e_modrm_rr(e, src, dst);
}
static void e_add_rr(Emit *e, int d, int s) { e_alu_rr(e, 0x01, d, s); }
static void e_sub_rr(Emit *e, int d, int s) { e_alu_rr(e, 0x29, d, s); }
static void e_and_rr(Emit *e, int d, int s) { e_alu_rr(e, 0x21, d, s); }
static void e_or_rr(Emit *e, int d, int s)  { e_alu_rr(e, 0x09, d, s); }
static void e_xor_rr(Emit *e, int d, int s) { e_alu_rr(e, 0x31, d, s); }
static void e_cmp_rr(Emit *e, int a, int b) { e_alu_rr(e, 0x39, a, b); }
static void e_test_rr(Emit *e, int a, int b){ e_alu_rr(e, 0x85, a, b); }
static void e_imul_rr(Emit *e, int d, int s) {
    e_rex(e, 1, d, 0, s); e_u8(e, 0x0F); e_u8(e, 0xAF); e_modrm_rr(e, d, s);
}
static void e_alu_ri32(Emit *e, int subop, int dst, int32_t imm) {
    e_rex(e, 1, 0, 0, dst);
    if (imm >= -128 && imm <= 127) {
        e_u8(e, 0x83); e_modrm_rr(e, subop, dst); e_u8(e, (uint8_t)(int8_t)imm);
    } else {
        e_u8(e, 0x81); e_modrm_rr(e, subop, dst); e_u32(e, (uint32_t)imm);
    }
}
static void e_add_ri(Emit *e, int d, int32_t imm) { e_alu_ri32(e, 0, d, imm); }
static void e_sub_ri(Emit *e, int d, int32_t imm) { e_alu_ri32(e, 5, d, imm); }
static void e_and_ri(Emit *e, int d, int32_t imm) { e_alu_ri32(e, 4, d, imm); }
static void e_or_ri(Emit *e, int d, int32_t imm)  { e_alu_ri32(e, 1, d, imm); }
static void e_xor_ri(Emit *e, int d, int32_t imm) { e_alu_ri32(e, 6, d, imm); }
static void e_cmp_ri(Emit *e, int d, int32_t imm) { e_alu_ri32(e, 7, d, imm); }
static void e_cmp_ri32(Emit *e, int d, int32_t imm) {
    e_rex(e, 0, 0, 0, d);
    if (imm >= -128 && imm <= 127) {
        e_u8(e, 0x83); e_modrm_rr(e, 7, d); e_u8(e, (uint8_t)(int8_t)imm);
    } else {
        e_u8(e, 0x81); e_modrm_rr(e, 7, d); e_u32(e, (uint32_t)imm);
    }
}
static void e_test_al_imm8(Emit *e, uint8_t imm) {
    e_u8(e, 0xA8); e_u8(e, imm);
}
static void e_test_ri32(Emit *e, int r, uint32_t imm) {
    e_rex(e, 0, 0, 0, r); e_u8(e, 0xF7); e_modrm_rr(e, 0, r); e_u32(e, imm);
}
static void e_cmp_rm64(Emit *e, int reg, int base, int32_t disp) {
    e_rex(e, 1, reg, 0, base); e_u8(e, 0x3B); e_modrm_disp(e, reg, base, disp);
}
static void e_cmp_m64_i8(Emit *e, int base, int32_t disp, int8_t imm) {
    e_rex(e, 1, 0, 0, base); e_u8(e, 0x83); e_modrm_disp(e, 7, base, disp); e_u8(e, (uint8_t)imm);
}
static void e_cmp_m32_i8(Emit *e, int base, int32_t disp, int8_t imm) {
    e_rex(e, 0, 0, 0, base); e_u8(e, 0x83); e_modrm_disp(e, 7, base, disp); e_u8(e, (uint8_t)imm);
}
static void e_cmp_m8_i8(Emit *e, int base, int32_t disp, uint8_t imm) {
    e_rex(e, 0, 0, 0, base); e_u8(e, 0x80); e_modrm_disp(e, 7, base, disp); e_u8(e, imm);
}
static void e_test_m8_i8(Emit *e, int base, int32_t disp, uint8_t imm) {
    e_rex(e, 0, 0, 0, base); e_u8(e, 0xF6); e_modrm_disp(e, 0, base, disp); e_u8(e, imm);
}
static void e_cmp_m64_i32(Emit *e, int base, int32_t disp, int32_t imm) {
    e_rex(e, 1, 0, 0, base);
    if (imm >= -128 && imm <= 127) {
        e_u8(e, 0x83); e_modrm_disp(e, 7, base, disp); e_u8(e, (uint8_t)(int8_t)imm);
    } else {
        e_u8(e, 0x81); e_modrm_disp(e, 7, base, disp); e_u32(e, (uint32_t)imm);
    }
}
static void e_add_m32_i8(Emit *e, int base, int32_t disp, int8_t imm) {
    e_rex(e, 0, 0, 0, base); e_u8(e, 0x83); e_modrm_disp(e, 0, base, disp); e_u8(e, (uint8_t)imm);
}
static void e_sub_m32_i8(Emit *e, int base, int32_t disp, int8_t imm) {
    e_rex(e, 0, 0, 0, base); e_u8(e, 0x83); e_modrm_disp(e, 5, base, disp); e_u8(e, (uint8_t)imm);
}
static void e_sar_ri(Emit *e, int d, uint8_t sh) {
    e_rex(e, 1, 0, 0, d); e_u8(e, 0xC1); e_modrm_rr(e, 7, d); e_u8(e, sh);
}
static void e_shl_ri(Emit *e, int d, uint8_t sh) {
    e_rex(e, 1, 0, 0, d); e_u8(e, 0xC1); e_modrm_rr(e, 4, d); e_u8(e, sh);
}
static void e_neg_r(Emit *e, int d) {
    e_rex(e, 1, 0, 0, d); e_u8(e, 0xF7); e_modrm_rr(e, 3, d);
}
static void e_setcc_al(Emit *e, int cc) {
    e_u8(e, 0x0F); e_u8(e, (uint8_t)(0x90 | cc)); e_u8(e, 0xC0);
    /* movzx rax, al */
    e_u8(e, 0x48); e_u8(e, 0x0F); e_u8(e, 0xB6); e_u8(e, 0xC0);
}
static void e_call_r(Emit *e, int r) {
    if (r >= 8) e_u8(e, 0x41);
    e_u8(e, 0xFF); e_modrm_rr(e, 2, r);
}
static size_t e_jmp_rel32_placeholder(Emit *e) {
    e_u8(e, 0xE9);
    size_t pos = e->len;
    e_u32(e, 0);
    return pos;
}
static size_t e_jcc_rel32_placeholder(Emit *e, int cc) {
    e_u8(e, 0x0F); e_u8(e, (uint8_t)(0x80 | cc));
    size_t pos = e->len;
    e_u32(e, 0);
    return pos;
}
static void e_patch_rel32(Emit *e, size_t disp_pos, size_t target_pos) {
    int32_t rel = (int32_t)((intptr_t)target_pos - (intptr_t)(disp_pos + 4));
    memcpy(e->buf + disp_pos, &rel, 4);
}
/* Fixed frame slots relative to RBP (below 5 callee-saved pushes at -8..-40):
 *   -48: PyThreadState *tstate
 *   -56: int64_t *exit_vals
 *   -64: int64_t *defer_n_ptr (&kt_tls_defer.n)
 *   -72: int64_t  cur_tid
 * Spills start at -80 (max 240 spills -> -1992, leaving 104 bytes above RSP at -2096). */
#define KT_OFF_TSTATE    (-48)
#define KT_OFF_EXITVALS  (-56)
#define KT_OFF_DEFER_PTR (-64)
#define KT_OFF_TID       (-72)

/* exit_vals[]: a guard's live values from index 0 (at most one per IR ref),
 * then three words the entry passes in. One per thread: an exit's values are
 * read before any other trace can run on the thread. */
#define KT_EV_DEFER_PTR  KT_MAX_IR
#define KT_EV_TID        (KT_MAX_IR + 1)
#define KT_EV_STRESS_CTR (KT_MAX_IR + 2)

/* The thread's exit_vals, made the first time it enters compiled code and freed
 * when it exits; NULL if it cannot be made. Static TLS would take its size out
 * of every thread's stack. */
static pthread_key_t kt_exit_vals_key;
static int kt_exit_vals_key_ok;
static pthread_once_t kt_exit_vals_once = PTHREAD_ONCE_INIT;

static void
kt_exit_vals_key_create(void)
{
    kt_exit_vals_key_ok = pthread_key_create(&kt_exit_vals_key, free) == 0;
}

static int64_t *
kt_thread_exit_vals(void)
{
    pthread_once(&kt_exit_vals_once, kt_exit_vals_key_create);
    if (!kt_exit_vals_key_ok) return NULL;
    int64_t *ev = (int64_t *)pthread_getspecific(kt_exit_vals_key);
    if (ev == NULL) {
        ev = (int64_t *)malloc((KT_MAX_IR + 3) * sizeof(int64_t));
        if (ev != NULL && pthread_setspecific(kt_exit_vals_key, ev) != 0) {
            free(ev);
            ev = NULL;
        }
    }
    return ev;
}

static inline int32_t spill_off(int slot) {
    return -80 - slot * 8;
}

static inline int
is_const_i32(const KTTrace *tr, uint16_t ref, int32_t *out)
{
    if (ref >= tr->n_ir) return 0;
    const KTIR *c = &tr->ir[ref];
    if (c->op != IR_CONST_INT) return 0;
    int64_t v = (int64_t)c->aux;
    if (v >= INT32_MIN && v <= INT32_MAX) {
        *out = (int32_t)v;
        return 1;
    }
    return 0;
}

/* Load IR value into target reg */
static void
emit_load_val(Emit *e, const KTTrace *tr, uint16_t ref, int dst_reg)
{
    const KTIR *ins = &tr->ir[ref];
    if (ins->reg >= 0) {
        e_mov_rr(e, dst_reg, ins->reg);
    } else if (ins->spill >= 0) {
        e_mov_rm64(e, dst_reg, RBP, spill_off(ins->spill));
    } else if (ins->op == IR_CONST_INT || ins->op == IR_CONST_OBJ ||
               ins->op == IR_CONST_BOOL || ins->op == IR_CONST_PTR) {
        e_mov_ri64(e, dst_reg, ins->aux);
    } else {
        e_mov_ri64(e, dst_reg, 0);
    }
}

/* Return assigned register directly if already in a reg, else load into scratch */
static inline int
get_val_reg(Emit *e, const KTTrace *tr, uint16_t ref, int scratch)
{
    const KTIR *ins = &tr->ir[ref];
    if (ins->reg >= 0) return ins->reg;
    emit_load_val(e, tr, ref, scratch);
    return scratch;
}

/* Store result from src_reg into IR instruction's assigned reg/spill */
static void
emit_store_res(Emit *e, const KTIR *ins, int src_reg)
{
    if (ins->reg >= 0) {
        e_mov_rr(e, ins->reg, src_reg);
    } else if (ins->spill >= 0) {
        e_mov_mr64(e, RBP, spill_off(ins->spill), src_reg);
    }
}

/* Call C function fn_ptr; caller-saved registers are guaranteed not live across calls by regalloc */
static void
emit_call_c(Emit *e, void *fn_ptr)
{
    e_mov_ri64(e, RAX, (uint64_t)(uintptr_t)fn_ptr);
    e_call_r(e, RAX);
}

/* Cold slow-path C call that preserves caller-saved allocatable regs R8..R11 (32-byte push keeps 16B align!) */
static void
emit_call_c_preserve_caller(Emit *e, void *fn_ptr)
{
    e_push(e, R8);
    e_push(e, R9);
    e_push(e, R10);
    e_push(e, R11);
    e_mov_ri64(e, RAX, (uint64_t)(uintptr_t)fn_ptr);
    e_call_r(e, RAX);
    e_pop(e, R11);
    e_pop(e, R10);
    e_pop(e, R9);
    e_pop(e, R8);
}

typedef struct {
    uint8_t  skind; /* 1=reg, 2=spill, 3=const */
    int32_t  sval;
    uint64_t simm;
    uint8_t  dkind; /* 1=reg, 2=spill */
    int32_t  dval;
} BridgeMove;

static inline int
bm_loc_eq(uint8_t k1, int32_t v1, uint8_t k2, int32_t v2)
{
    return k1 == k2 && v1 == v2;
}

static void
emit_one_move(Emit *e, uint8_t skind, int32_t sval, uint64_t simm,
              uint8_t dkind, int32_t dval)
{
    if (dkind == 1) {
        if (skind == 1) e_mov_rr(e, dval, sval);
        else if (skind == 2) e_mov_rm64(e, dval, RBP, spill_off(sval));
        else e_mov_ri64(e, dval, simm);
    } else {
        if (skind == 1) e_mov_mr64(e, RBP, spill_off(dval), sval);
        else if (skind == 2) {
            e_mov_rm64(e, RAX, RBP, spill_off(sval));
            e_mov_mr64(e, RBP, spill_off(dval), RAX);
        } else {
            e_mov_ri64(e, RAX, simm);
            e_mov_mr64(e, RBP, spill_off(dval), RAX);
        }
    }
}

static void
emit_bridge_parallel_move(Emit *e, const KTTrace *tr)
{
    KTGuard *pg = tr->parent_guard;
    KTTrace *parent = pg->owner;
    BridgeMove *mv = (BridgeMove *)PyMem_Malloc(((size_t)pg->n_live + 1) * sizeof(BridgeMove));
    int nmv = 0;
    if (!mv) { e->oom = 1; return; }

    for (int i = 0; i < tr->n_ir && tr->ir[i].op == IR_LOAD_EXIT_VAL; i++) {
        const KTIR *ins = &tr->ir[i];
        if ((ins->flags & KT_IR_DEAD) || (ins->reg < 0 && ins->spill < 0)) continue;
        if (ins->aux >= pg->n_live) continue;
        uint16_t pref = pg->live[ins->aux].ref;
        if (pref >= parent->n_ir) continue;
        const KTIR *pins = &parent->ir[pref];
        BridgeMove m;
        if (pins->reg >= 0) {
            m.skind = 1; m.sval = pins->reg; m.simm = 0;
        } else if (pins->spill >= 0) {
            m.skind = 2; m.sval = pins->spill; m.simm = 0;
        } else if (pins->op == IR_CONST_INT || pins->op == IR_CONST_OBJ ||
                   pins->op == IR_CONST_BOOL || pins->op == IR_CONST_PTR) {
            m.skind = 3; m.sval = 0; m.simm = pins->aux;
        } else {
            m.skind = 3; m.sval = 0; m.simm = 0;
        }
        if (ins->reg >= 0) {
            m.dkind = 1; m.dval = ins->reg;
        } else {
            m.dkind = 2; m.dval = ins->spill;
        }
        if (m.skind != 3 && bm_loc_eq(m.skind, m.sval, m.dkind, m.dval)) continue;
        mv[nmv++] = m;
    }

    while (nmv > 0) {
        int picked = -1;
        for (int j = 0; j < nmv; j++) {
            int blocked = 0;
            for (int k = 0; k < nmv; k++) {
                if (k == j) continue;
                if (mv[k].skind != 3 && bm_loc_eq(mv[k].skind, mv[k].sval, mv[j].dkind, mv[j].dval)) {
                    blocked = 1;
                    break;
                }
            }
            if (!blocked) { picked = j; break; }
        }
        if (picked >= 0) {
            emit_one_move(e, mv[picked].skind, mv[picked].sval, mv[picked].simm,
                          mv[picked].dkind, mv[picked].dval);
            mv[picked] = mv[--nmv];
        } else {
            uint8_t ck = mv[0].skind;
            int32_t cv = mv[0].sval;
            emit_one_move(e, ck, cv, mv[0].simm, 1, RDX);
            for (int k = 0; k < nmv; k++) {
                if (mv[k].skind != 3 && bm_loc_eq(mv[k].skind, mv[k].sval, ck, cv)) {
                    mv[k].skind = 1;
                    mv[k].sval = RDX;
                }
            }
        }
    }
    PyMem_Free(mv);
}

/* ---- Main Trace Emitter ---- */

#define KT_MAX_PATCHES 2048
typedef struct {
    size_t disp_pos;
    int    guard_idx;
} GuardPatch;

typedef struct {
    size_t src_disp;
    size_t dst_off;
} CrossPatch;

int
kt_emit_x64(KTTrace *tr)
{
    if (tr->n_spills > 240) return -1;

    size_t tmp_cap = 256 * 1024;
    size_t cold_cap = 512 * 1024;
    uint8_t *tmp_buf = (uint8_t *)PyMem_Malloc(tmp_cap);
    uint8_t *cold_buf = (uint8_t *)PyMem_Malloc(cold_cap);
    if (!tmp_buf || !cold_buf) { PyMem_Free(tmp_buf); PyMem_Free(cold_buf); return -1; }
    Emit em = { .buf = tmp_buf, .len = 0, .cap = tmp_cap, .oom = 0 };
    Emit em_cold = { .buf = cold_buf, .len = 0, .cap = cold_cap, .oom = 0 };
    Emit *e = &em;
    Emit *ec = &em_cold;

    GuardPatch patches[KT_MAX_PATCHES];
    int n_patches = 0;
    GuardPatch cold_gpatches[KT_MAX_PATCHES];
    int n_cold_gpatches = 0;
    CrossPatch h2c_patches[KT_MAX_PATCHES];
    int n_h2c = 0;
    CrossPatch c2h_patches[KT_MAX_PATCHES];
    int n_c2h = 0;

    size_t loop_header_off = 0;
    size_t epilogue_jumps[KT_MAX_GUARDS + 4];
    int n_epi_jmps = 0;

    int direct_bridge = (tr->is_bridge && tr->parent_guard != NULL &&
                         tr->parent_guard->owner != NULL &&
                         !tr->parent_guard->jcc_overflow &&
                         tr->parent_guard->n_jcc_addrs > 0);

    /* Root prologue: allocate fixed 2056-byte aligned frame (240 spill slots max) */
    if (!tr->is_bridge) {
        e_push(e, RBP);
        e_mov_rr(e, RBP, RSP);
        e_push(e, RBX);
        e_push(e, R12);
        e_push(e, R13);
        e_push(e, R14);
        e_push(e, R15);
        /* 5 callee-saved pushes = 40 bytes; + return addr + rbp = 56 bytes.
         * Subtract 2056 => 2112 = 16 * 132 (16-byte aligned for SysV C calls). */
        e_sub_ri(e, RSP, 2056);
        e_mov_mr64(e, RBP, KT_OFF_TSTATE, RDI);   /* [RBP - 48] = tstate */
        e_mov_rr(e, R13, RSI);                    /* R13 = root_frame */
        e_mov_mr64(e, RBP, KT_OFF_EXITVALS, RDX); /* [RBP - 56] = exit_vals */
        e_mov_rm64(e, RAX, RDX, KT_EV_DEFER_PTR * 8);
        e_mov_mr64(e, RBP, KT_OFF_DEFER_PTR, RAX);/* [RBP - 64] = &kt_tls_defer.n */
        e_mov_rm64(e, RAX, RDX, KT_EV_TID * 8);
        e_mov_mr64(e, RBP, KT_OFF_TID, RAX);      /* [RBP - 72] = cur_tid */
    } else if (direct_bridge) {
        /* Direct guard->bridge jump: shuffle parent regs/spills straight to bridge locs! */
        emit_bridge_parallel_move(e, tr);
    }

    int32_t root_locals_off = (int32_t)offsetof(_PyInterpreterFrame, localsplus);
    int32_t tstate_eb_off   = (int32_t)offsetof(PyThreadState, eval_breaker);
    int32_t ob_type_off     = (int32_t)offsetof(PyObject, ob_type);
    int32_t tp_ver_off      = (int32_t)offsetof(PyTypeObject, tp_version_tag);
    int32_t dict_keys_off   = (int32_t)offsetof(PyDictObject, ma_keys);
    int32_t dict_vals_off   = (int32_t)offsetof(PyDictObject, ma_values);
    int32_t dk_ver_off      = (int32_t)offsetof(PyDictKeysObject, dk_version);
    int32_t list_size_off   = (int32_t)offsetof(PyVarObject, ob_size);
    int32_t list_item_off   = (int32_t)offsetof(PyListObject, ob_item);
    int32_t tuple_item_off  = (int32_t)offsetof(PyTupleObject, ob_item);
    int32_t cell_ref_off    = (int32_t)offsetof(PyCellObject, ob_ref);
    int32_t func_ver_off    = (int32_t)offsetof(PyFunctionObject, func_version);
    int32_t func_code_off   = (int32_t)offsetof(PyFunctionObject, func_code);
    int32_t func_clos_off   = (int32_t)offsetof(PyFunctionObject, func_closure);
    int32_t func_glob_off   = (int32_t)offsetof(PyFunctionObject, func_globals);
    int32_t ref_local_off   = (int32_t)offsetof(PyObject, ob_ref_local);
    int32_t ob_tid_off      = (int32_t)offsetof(PyObject, ob_tid);
    int32_t long_tag_off    = (int32_t)offsetof(PyLongObject, long_value.lv_tag);
    int32_t long_digit_off  = (int32_t)offsetof(PyLongObject, long_value.ob_digit);

    #define ADD_GUARD_JMP(cc, gidx) do { \
        if (n_patches < KT_MAX_PATCHES) { \
            patches[n_patches].disp_pos = e_jcc_rel32_placeholder(e, (cc)); \
            patches[n_patches].guard_idx = (gidx); \
            n_patches++; \
        } else { e->oom = 1; } \
    } while (0)
    #define ADD_COLD_GUARD_JMP(cc, gidx) do { \
        if (n_cold_gpatches < KT_MAX_PATCHES) { \
            cold_gpatches[n_cold_gpatches].disp_pos = e_jcc_rel32_placeholder(ec, (cc)); \
            cold_gpatches[n_cold_gpatches].guard_idx = (gidx); \
            n_cold_gpatches++; \
        } else { ec->oom = 1; } \
    } while (0)
    #define ADD_H2C_JCC(cc, cold_target) do { \
        if (n_h2c < KT_MAX_PATCHES) { \
            h2c_patches[n_h2c].src_disp = e_jcc_rel32_placeholder(e, (cc)); \
            h2c_patches[n_h2c].dst_off = (cold_target); \
            n_h2c++; \
        } else { e->oom = 1; } \
    } while (0)
    #define ADD_C2H_JMP(hot_target) do { \
        if (n_c2h < KT_MAX_PATCHES) { \
            c2h_patches[n_c2h].src_disp = e_jmp_rel32_placeholder(ec); \
            c2h_patches[n_c2h].dst_off = (hot_target); \
            n_c2h++; \
        } else { ec->oom = 1; } \
    } while (0)

    for (int i = 0; i < tr->n_ir; i++) {
        KTIR *ins = &tr->ir[i];
        if (ins->flags & KT_IR_DEAD) continue;

        /* Optional -X lucifer_stress=deopt:N forced mid-trace deopt (0 bytes when disabled!) */
        if (lu_jit_stress_deopt > 0 &&
            ins->op >= IR_GUARD_TYPE && ins->op <= IR_GUARD_INT_NE &&
            ins->guard_idx >= 0) {
            e_mov_rm64(e, RAX, RBP, KT_OFF_EXITVALS);
            e_mov_rm64(e, RCX, RAX, KT_EV_STRESS_CTR * 8);
            e_mov_rm64(e, RAX, RCX, 0);
            e_sub_ri(e, RAX, 1);
            e_mov_mr64(e, RCX, 0, RAX);
            ADD_GUARD_JMP(CC_LE, ins->guard_idx);
        }

        switch (ins->op) {
            case IR_NOP:
            case IR_VIRT_TUPLE2:
            case IR_VIRT_EMPTY_LIST:
                break;

            case IR_LOOP_HEADER:
                loop_header_off = e->len;
                break;

            case IR_CONST_OBJ:
            case IR_CONST_INT:
            case IR_CONST_BOOL:
            case IR_CONST_PTR:
                /* Constants are never allocated to regs/spills; materialized inline at use sites! */
                break;

            case IR_LOAD_ROOT_SLOT: {
                int dst = (ins->reg >= 0) ? ins->reg : RAX;
                e_mov_rm64(e, dst, R13, root_locals_off + (int32_t)ins->aux * 8);
                /* Mask off Py_TAG_BITS (bits 0..1) */
                e_and_ri(e, dst, ~3);
                if (ins->reg < 0) emit_store_res(e, ins, dst);
                break;
            }

            case IR_LOAD_ROOT_TAGINT: {
                int dst = (ins->reg >= 0) ? ins->reg : RAX;
                e_mov_rm64(e, dst, R13, root_locals_off + (int32_t)ins->aux * 8);
                e_sar_ri(e, dst, 2);
                if (ins->reg < 0) emit_store_res(e, ins, dst);
                break;
            }

            case IR_LOAD_EXIT_VAL:
                if (!direct_bridge) {
                    e_mov_rm64(e, RCX, RBP, KT_OFF_EXITVALS);
                    e_mov_rm64(e, RAX, RCX, (int32_t)ins->aux * 8);
                    emit_store_res(e, ins, RAX);
                }
                break;

            case IR_STORE_ROOT_SLOT: {
                int rv = get_val_reg(e, tr, ins->a, RDX);
                e_mov_rm64(e, RAX, R13, root_locals_off + (int32_t)ins->aux * 8);
                e_and_ri(e, RAX, ~3);
                e_cmp_rr(e, RAX, rv);
                size_t cold_off = ec->len;
                ADD_H2C_JCC(CC_NE, cold_off);
                size_t resume_off = e->len;
                e_mov_rr(ec, RDX, rv);
                e_mov_rr(ec, RDI, R13);
                e_mov_ri64(ec, RSI, ins->aux);
                emit_call_c_preserve_caller(ec, (void *)kt_rt_store_root_slot);
                ADD_C2H_JMP(resume_off);
                break;
            }

            case IR_STORE_ROOT_TAGINT:
                emit_load_val(e, tr, ins->a, RAX);
                e_shl_ri(e, RAX, 2);
                e_or_ri(e, RAX, 3);
                e_mov_mr64(e, R13, root_locals_off + (int32_t)ins->aux * 8, RAX);
                break;

            /* ---- Guards ---- */
            case IR_GUARD_EVAL_BREAKER:
                e_mov_rm64(e, RAX, RBP, KT_OFF_TSTATE);
                e_cmp_m64_i8(e, RAX, tstate_eb_off, 0);
                ADD_GUARD_JMP(CC_NE, ins->guard_idx);
                break;

            case IR_GUARD_TYPE: {
                int r = get_val_reg(e, tr, ins->a, RAX);
                e_mov_ri64(e, RCX, ins->aux);
                e_cmp_rm64(e, RCX, r, ob_type_off);
                ADD_GUARD_JMP(CC_NE, ins->guard_idx);
                break;
            }

            case IR_GUARD_TYPE_VER: {
                if (ins->a != KT_REF_NONE) {
                    int r = get_val_reg(e, tr, ins->a, RAX);
                    e_mov_rm64(e, RAX, r, ob_type_off);
                } else {
                    emit_load_val(e, tr, ins->b, RAX);
                }
                e_mov_rm32(e, RAX, RAX, tp_ver_off);
                if ((uint32_t)ins->aux <= 0x7FFFFFFFU) {
                    e_cmp_ri32(e, RAX, (int32_t)(uint32_t)ins->aux);
                } else {
                    e_mov_ri64(e, RCX, (uint32_t)ins->aux);
                    e_cmp_rr(e, RAX, RCX);
                }
                ADD_GUARD_JMP(CC_NE, ins->guard_idx);
                break;
            }

            case IR_GUARD_OBJ_EQ: {
                int r = get_val_reg(e, tr, ins->a, RAX);
                e_mov_ri64(e, RCX, ins->aux);
                e_cmp_rr(e, r, RCX);
                ADD_GUARD_JMP(CC_NE, ins->guard_idx);
                break;
            }

            case IR_GUARD_OBJ_NE: {
                int r = get_val_reg(e, tr, ins->a, RAX);
                e_mov_ri64(e, RCX, ins->aux);
                e_cmp_rr(e, r, RCX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                break;
            }

            case IR_GUARD_TRUE: {
                int r = get_val_reg(e, tr, ins->a, RAX);
                e_test_rr(e, r, r);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                break;
            }

            case IR_GUARD_FALSE: {
                int r = get_val_reg(e, tr, ins->a, RAX);
                e_test_rr(e, r, r);
                ADD_GUARD_JMP(CC_NE, ins->guard_idx);
                break;
            }

            case IR_GUARD_INLINE_VALID: {
                int r = get_val_reg(e, tr, ins->a, RAX);
                /* managed dict at [obj + MANAGED_DICT_OFFSET] must be NULL */
                e_cmp_m64_i8(e, r, (int32_t)MANAGED_DICT_OFFSET, 0);
                ADD_GUARD_JMP(CC_NE, ins->guard_idx);
                /* inline values valid byte at [obj + aux] must be != 0 */
                e_cmp_m8_i8(e, r, (int32_t)ins->aux, 0);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                break;
            }

            case IR_GUARD_DICT_KEYS_VER:
                emit_load_val(e, tr, ins->a, RAX);
                e_mov_rm64(e, RCX, RAX, dict_vals_off);
                e_test_rr(e, RCX, RCX);
                ADD_GUARD_JMP(CC_NE, ins->guard_idx);
                e_mov_rm64(e, RCX, RAX, dict_keys_off);
                e_mov_rm32(e, RAX, RCX, dk_ver_off);
                e_mov_ri64(e, RDX, (uint32_t)ins->aux);
                e_cmp_rr(e, RAX, RDX);
                ADD_GUARD_JMP(CC_NE, ins->guard_idx);
                break;

            case IR_GUARD_GLOBAL_EPOCH:
                e_mov_ri64(e, RAX, (uint64_t)(uintptr_t)&kt_global_dict_epoch);
                if (ins->aux <= 0x7FFFFFFFULL) {
                    e_cmp_m64_i32(e, RAX, 0, (int32_t)ins->aux);
                } else {
                    e_mov_rm64(e, RAX, RAX, 0);
                    e_mov_ri64(e, RCX, ins->aux);
                    e_cmp_rr(e, RAX, RCX);
                }
                ADD_GUARD_JMP(CC_NE, ins->guard_idx);
                break;

            case IR_GUARD_FUNC_VER: {
                int r = get_val_reg(e, tr, ins->a, RAX);
                e_mov_rm32(e, RAX, r, func_ver_off);
                if ((uint32_t)ins->aux <= 0x7FFFFFFFU) {
                    e_cmp_ri32(e, RAX, (int32_t)(uint32_t)ins->aux);
                } else {
                    e_mov_ri64(e, RCX, (uint32_t)ins->aux);
                    e_cmp_rr(e, RAX, RCX);
                }
                ADD_GUARD_JMP(CC_NE, ins->guard_idx);
                break;
            }

            case IR_GUARD_FUNC_CODE: {
                /* Check func->func_code == (PyCodeObject*)aux AND (if b != NONE) func->func_globals == b */
                int r = get_val_reg(e, tr, ins->a, RAX);
                e_mov_ri64(e, RDX, ins->aux);
                e_cmp_rm64(e, RDX, r, func_code_off);
                ADD_GUARD_JMP(CC_NE, ins->guard_idx);
                if (ins->b != KT_REF_NONE) {
                    int rb = get_val_reg(e, tr, ins->b, RDX);
                    e_cmp_rm64(e, rb, r, func_glob_off);
                    ADD_GUARD_JMP(CC_NE, ins->guard_idx);
                }
                break;
            }

            case IR_GUARD_LIST_LEN_GT: {
                int rl = get_val_reg(e, tr, ins->a, RAX);
                e_mov_rm64(e, RAX, rl, list_size_off);
                int ri = get_val_reg(e, tr, ins->b, RCX);
                /* require 0 <= idx < len (unsigned cmp idx < len) */
                e_cmp_rr(e, ri, RAX);
                ADD_GUARD_JMP(CC_AE, ins->guard_idx);
                break;
            }

            case IR_GUARD_INT_LT:
            case IR_GUARD_INT_GE:
            case IR_GUARD_INT_EQ:
            case IR_GUARD_INT_NE: {
                int32_t imm = 0;
                if (is_const_i32(tr, ins->b, &imm)) {
                    int ra = get_val_reg(e, tr, ins->a, RAX);
                    if (imm == 0 && (ins->op == IR_GUARD_INT_EQ || ins->op == IR_GUARD_INT_NE)) {
                        e_test_rr(e, ra, ra);
                    } else {
                        e_cmp_ri(e, ra, imm);
                    }
                    int cc = (ins->op == IR_GUARD_INT_LT) ? CC_GE :
                             (ins->op == IR_GUARD_INT_GE) ? CC_L :
                             (ins->op == IR_GUARD_INT_EQ) ? CC_NE : CC_E;
                    ADD_GUARD_JMP(cc, ins->guard_idx);
                } else if (is_const_i32(tr, ins->a, &imm)) {
                    int rb = get_val_reg(e, tr, ins->b, RAX);
                    if (imm == 0 && (ins->op == IR_GUARD_INT_EQ || ins->op == IR_GUARD_INT_NE)) {
                        e_test_rr(e, rb, rb);
                    } else {
                        e_cmp_ri(e, rb, imm);
                    }
                    /* Swapped: imm < b <=> b > imm (fail LE); imm >= b <=> b <= imm (fail G) */
                    int cc = (ins->op == IR_GUARD_INT_LT) ? CC_LE :
                             (ins->op == IR_GUARD_INT_GE) ? CC_G :
                             (ins->op == IR_GUARD_INT_EQ) ? CC_NE : CC_E;
                    ADD_GUARD_JMP(cc, ins->guard_idx);
                } else {
                    int ra = get_val_reg(e, tr, ins->a, RAX);
                    int rb = get_val_reg(e, tr, ins->b, RCX);
                    e_cmp_rr(e, ra, rb);
                    int cc = (ins->op == IR_GUARD_INT_LT) ? CC_GE :
                             (ins->op == IR_GUARD_INT_GE) ? CC_L :
                             (ins->op == IR_GUARD_INT_EQ) ? CC_NE : CC_E;
                    ADD_GUARD_JMP(cc, ins->guard_idx);
                }
                break;
            }

            /* ---- Boxing / Unboxing ---- */
            case IR_UNBOX_INT: {
                /* 1-branch inline fast path for non-negative compact PyLong (0..2^30-1; gh-147988 guarantees ob_digit[0]==0 for 0!) */
                int ra = get_val_reg(e, tr, ins->a, RCX);
                e_mov_ri64(e, RDX, (uint64_t)(uintptr_t)&PyLong_Type);
                e_cmp_rm64(e, RDX, ra, ob_type_off);
                size_t cold_off = ec->len;
                ADD_H2C_JCC(CC_NE, cold_off);
                e_mov_rm64(e, RDX, ra, long_tag_off);
                e_and_ri(e, RDX, ~4);
                e_cmp_ri(e, RDX, (1 << _PyLong_NON_SIZE_BITS));
                ADD_H2C_JCC(CC_A, cold_off);
                e_mov_rm32(e, RAX, ra, long_digit_off);
                size_t store_off = e->len;
                emit_store_res(e, ins, RAX);
                /* Cold slow path: negative, 2-digit, or tagged */
                e_mov_rr(ec, RDI, ra);
                e_mov_rr(ec, RSI, RSP);
                emit_call_c_preserve_caller(ec, (void *)kt_rt_unbox_int);
                e_test_rr(ec, RAX, RAX);
                ADD_COLD_GUARD_JMP(CC_E, ins->guard_idx);
                e_mov_rm64(ec, RAX, RSP, 0);
                ADD_C2H_JMP(store_off);
                break;
            }

            case IR_BOX_INT:
                emit_load_val(e, tr, ins->a, RDI);
                emit_call_c(e, (void *)kt_rt_box_int);
                e_test_rr(e, RAX, RAX);
                if (ins->guard_idx >= 0) ADD_GUARD_JMP(CC_E, ins->guard_idx);
                emit_store_res(e, ins, RAX);
                break;

            case IR_BOOL_TO_OBJ: {
                emit_load_val(e, tr, ins->a, RAX);
                e_mov_ri64(e, RCX, (uint64_t)(uintptr_t)Py_False);
                e_mov_ri64(e, RDX, (uint64_t)(uintptr_t)Py_True);
                e_test_rr(e, RAX, RAX);
                /* cmovne rcx, rdx */
                e_rex(e, 1, RCX, 0, RDX); e_u8(e, 0x0F); e_u8(e, 0x45); e_modrm_rr(e, RCX, RDX);
                emit_store_res(e, ins, RCX);
                break;
            }

            case IR_OBJ_IS_TRUTHY:
                emit_load_val(e, tr, ins->a, RDI);
                emit_call_c(e, (void *)kt_rt_obj_is_truthy);
                emit_store_res(e, ins, RAX);
                break;

            /* ---- Int64 Arithmetic & Comparisons ---- */
            case IR_ADD_I64: {
                int32_t imm = 0;
                if (is_const_i32(tr, ins->b, &imm)) {
                    emit_load_val(e, tr, ins->a, RAX);
                    e_add_ri(e, RAX, imm);
                } else if (is_const_i32(tr, ins->a, &imm)) {
                    emit_load_val(e, tr, ins->b, RAX);
                    e_add_ri(e, RAX, imm);
                } else {
                    emit_load_val(e, tr, ins->a, RAX);
                    emit_load_val(e, tr, ins->b, RCX);
                    e_add_rr(e, RAX, RCX);
                }
                if (ins->guard_idx >= 0) ADD_GUARD_JMP(CC_O, ins->guard_idx);
                emit_store_res(e, ins, RAX);
                break;
            }

            case IR_SUB_I64: {
                int32_t imm = 0;
                if (is_const_i32(tr, ins->b, &imm)) {
                    emit_load_val(e, tr, ins->a, RAX);
                    e_sub_ri(e, RAX, imm);
                } else {
                    emit_load_val(e, tr, ins->a, RAX);
                    emit_load_val(e, tr, ins->b, RCX);
                    e_sub_rr(e, RAX, RCX);
                }
                if (ins->guard_idx >= 0) ADD_GUARD_JMP(CC_O, ins->guard_idx);
                emit_store_res(e, ins, RAX);
                break;
            }

            case IR_MUL_I64:
                emit_load_val(e, tr, ins->a, RAX);
                emit_load_val(e, tr, ins->b, RCX);
                e_imul_rr(e, RAX, RCX);
                if (ins->guard_idx >= 0) ADD_GUARD_JMP(CC_O, ins->guard_idx);
                emit_store_res(e, ins, RAX);
                break;

            case IR_FLOORDIV_I64:
                /* Fast path for positive power-of-2 divisor (e.g. // 2 -> sar 1) */
                if (tr->ir[ins->b].op == IR_CONST_INT && tr->ir[ins->b].aux == 2) {
                    emit_load_val(e, tr, ins->a, RAX);
                    e_sar_ri(e, RAX, 1);
                    emit_store_res(e, ins, RAX);
                } else {
                    emit_load_val(e, tr, ins->a, RAX);
                    emit_load_val(e, tr, ins->b, RCX);
                    e_test_rr(e, RCX, RCX);
                    if (ins->guard_idx >= 0) ADD_GUARD_JMP(CC_LE, ins->guard_idx);
                    /* cqo; idiv rcx (valid for a >= 0, b > 0) */
                    e_test_rr(e, RAX, RAX);
                    if (ins->guard_idx >= 0) ADD_GUARD_JMP(CC_S, ins->guard_idx);
                    e_u8(e, 0x48); e_u8(e, 0x99); /* cqo */
                    e_rex(e, 1, 0, 0, RCX); e_u8(e, 0xF7); e_modrm_rr(e, 7, RCX);
                    emit_store_res(e, ins, RAX);
                }
                break;

            case IR_BITAND_I64: {
                int32_t imm = 0;
                if (is_const_i32(tr, ins->b, &imm)) {
                    emit_load_val(e, tr, ins->a, RAX);
                    e_and_ri(e, RAX, imm);
                } else if (is_const_i32(tr, ins->a, &imm)) {
                    emit_load_val(e, tr, ins->b, RAX);
                    e_and_ri(e, RAX, imm);
                } else {
                    emit_load_val(e, tr, ins->a, RAX);
                    emit_load_val(e, tr, ins->b, RCX);
                    e_and_rr(e, RAX, RCX);
                }
                emit_store_res(e, ins, RAX);
                break;
            }

            case IR_BITXOR_I64: {
                int32_t imm = 0;
                if (is_const_i32(tr, ins->b, &imm)) {
                    emit_load_val(e, tr, ins->a, RAX);
                    e_xor_ri(e, RAX, imm);
                } else if (is_const_i32(tr, ins->a, &imm)) {
                    emit_load_val(e, tr, ins->b, RAX);
                    e_xor_ri(e, RAX, imm);
                } else {
                    emit_load_val(e, tr, ins->a, RAX);
                    emit_load_val(e, tr, ins->b, RCX);
                    e_xor_rr(e, RAX, RCX);
                }
                emit_store_res(e, ins, RAX);
                break;
            }

            case IR_BITOR_I64: {
                int32_t imm = 0;
                if (is_const_i32(tr, ins->b, &imm)) {
                    emit_load_val(e, tr, ins->a, RAX);
                    e_or_ri(e, RAX, imm);
                } else if (is_const_i32(tr, ins->a, &imm)) {
                    emit_load_val(e, tr, ins->b, RAX);
                    e_or_ri(e, RAX, imm);
                } else {
                    emit_load_val(e, tr, ins->a, RAX);
                    emit_load_val(e, tr, ins->b, RCX);
                    e_or_rr(e, RAX, RCX);
                }
                emit_store_res(e, ins, RAX);
                break;
            }

            case IR_NEG_I64:
                emit_load_val(e, tr, ins->a, RAX);
                e_neg_r(e, RAX);
                if (ins->guard_idx >= 0) ADD_GUARD_JMP(CC_O, ins->guard_idx);
                emit_store_res(e, ins, RAX);
                break;

            case IR_CMP_EQ_I64: case IR_CMP_NE_I64:
            case IR_CMP_LT_I64: case IR_CMP_LE_I64:
            case IR_CMP_GT_I64: case IR_CMP_GE_I64:
            case IR_CMP_IS:     case IR_CMP_IS_NOT: {
                int32_t imm = 0;
                int is_i64 = (ins->op != IR_CMP_IS && ins->op != IR_CMP_IS_NOT);
                if (is_i64 && is_const_i32(tr, ins->b, &imm)) {
                    emit_load_val(e, tr, ins->a, RAX);
                    if (imm == 0 && (ins->op == IR_CMP_EQ_I64 || ins->op == IR_CMP_NE_I64)) {
                        e_test_rr(e, RAX, RAX);
                    } else {
                        e_cmp_ri(e, RAX, imm);
                    }
                } else {
                    emit_load_val(e, tr, ins->a, RAX);
                    emit_load_val(e, tr, ins->b, RCX);
                    e_cmp_rr(e, RAX, RCX);
                }
                int cc = CC_E;
                switch (ins->op) {
                    case IR_CMP_EQ_I64: case IR_CMP_IS:     cc = CC_E;  break;
                    case IR_CMP_NE_I64: case IR_CMP_IS_NOT: cc = CC_NE; break;
                    case IR_CMP_LT_I64: cc = CC_L;  break;
                    case IR_CMP_LE_I64: cc = CC_LE; break;
                    case IR_CMP_GT_I64: cc = CC_G;  break;
                    case IR_CMP_GE_I64: cc = CC_GE; break;
                }
                e_setcc_al(e, cc);
                emit_store_res(e, ins, RAX);
                break;
            }

            case IR_NOT_BOOL:
                emit_load_val(e, tr, ins->a, RAX);
                e_test_rr(e, RAX, RAX);
                e_setcc_al(e, CC_E);
                emit_store_res(e, ins, RAX);
                break;

            /* ---- IR-Transparent Inline Attr & Dict & Container Ops ---- */
            case IR_LOAD_INLINE_OBJ: {
                int ro = get_val_reg(e, tr, ins->a, RCX);
                e_mov_rm64(e, RAX, ro, (int32_t)ins->aux);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                /* Ensure not a tagged int */
                e_test_al_imm8(e, 3);
                ADD_GUARD_JMP(CC_NE, ins->guard_idx);
                emit_store_res(e, ins, RAX);
                break;
            }

            case IR_LOAD_INLINE_INT: {
                int ro = get_val_reg(e, tr, ins->a, RCX);
                e_mov_rm64(e, RAX, ro, (int32_t)ins->aux);
                size_t cold_off = ec->len;
                /* Hot inline fast path for BOTH tagged ints AND read-only boxed non-neg compact PyLong! */
                e_test_al_imm8(e, 1);
                size_t j_boxed = e_jcc_rel32_placeholder(e, CC_E);
                e_sar_ri(e, RAX, 2);
                size_t j_done = e_jmp_rel32_placeholder(e);
                e_patch_rel32(e, j_boxed, e->len);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                e_mov_ri64(e, RDX, (uint64_t)(uintptr_t)&PyLong_Type);
                e_cmp_rm64(e, RDX, RAX, ob_type_off);
                ADD_H2C_JCC(CC_NE, cold_off);
                e_mov_rm64(e, RDX, RAX, long_tag_off);
                e_and_ri(e, RDX, ~4);
                e_cmp_ri(e, RDX, (1 << _PyLong_NON_SIZE_BITS));
                ADD_H2C_JCC(CC_A, cold_off);
                e_mov_rm32(e, RAX, RAX, long_digit_off);
                e_patch_rel32(e, j_done, e->len);
                size_t store_off = e->len;
                emit_store_res(e, ins, RAX);
                /* Cold slow path in ec: negative, 2-digit, or non-int */
                e_mov_rr(ec, RDI, RAX);
                e_mov_rr(ec, RSI, RSP);
                emit_call_c_preserve_caller(ec, (void *)kt_rt_unbox_int);
                e_test_rr(ec, RAX, RAX);
                ADD_COLD_GUARD_JMP(CC_E, ins->guard_idx);
                e_mov_rm64(ec, RAX, RSP, 0);
                ADD_C2H_JMP(store_off);
                break;
            }

            case IR_STORE_INLINE_OBJ: {
                int ro = get_val_reg(e, tr, ins->a, RCX); /* owner (never RAX/RDX/RDI/RSI) */
                int rv = get_val_reg(e, tr, ins->b, RAX); /* val (never RCX/RDX/RDI/RSI) */
                /* 0. Both old & new proven immortal -> single mov instruction! */
                if (ins->flags & KT_IR_NO_RC) {
                    e_mov_mr64(e, ro, (int32_t)ins->aux, rv);
                    break;
                }
                int val_immortal = ((ins->flags & KT_IR_VAL_IMM) != 0) ||
                                   (ins->b < tr->n_ir && tr->ir[ins->b].op == IR_CONST_OBJ &&
                                    tr->ir[ins->b].aux != 0 &&
                                    _Py_IsImmortal((PyObject *)tr->ir[ins->b].aux));
                size_t cold_off = ec->len;
                /* 1. Old proven immortal (e.g. None -> obj): 7-inst hot path (handles mortal OR immortal val!) */
                if ((ins->flags & KT_IR_OLD_IMM) && !val_immortal) {
                    e_cmp_m32_i8(e, rv, ref_local_off, -1);
                    size_t j_val_imm1 = e_jcc_rel32_placeholder(e, CC_E);
                    e_mov_rm64(e, RSI, RBP, KT_OFF_TID);
                    e_cmp_rm64(e, RSI, rv, ob_tid_off);
                    ADD_H2C_JCC(CC_NE, cold_off);
                    e_add_m32_i8(e, rv, ref_local_off, 1);
                    e_patch_rel32(e, j_val_imm1, e->len);
                    e_mov_mr64(e, ro, (int32_t)ins->aux, rv);
                    size_t resume_off = e->len;
                    e_mov_rr(ec, RDI, ro);
                    e_mov_rr(ec, RDX, rv);
                    e_mov_ri64(ec, RSI, ins->aux);
                    emit_call_c_preserve_caller(ec, (void *)kt_rt_store_inline_obj);
                    ADD_C2H_JMP(resume_off);
                    break;
                }
                /* Common prefix for cases 2 & 3 */
                e_mov_rm64(e, RDX, ro, (int32_t)ins->aux); /* old */
                e_cmp_rr(e, RDX, rv);
                size_t j_done1 = e_jcc_rel32_placeholder(e, CC_E);
                if (!(ins->flags & KT_IR_OLD_OBJ)) {
                    e_test_rr(e, RDX, RDX);
                    ADD_H2C_JCC(CC_E, cold_off);
                    e_test_ri32(e, RDX, 3);
                    ADD_H2C_JCC(CC_NE, cold_off);
                }
                if (val_immortal) {
                    /* 2. Proven-immortal val (None/True/False): inline decref OR inline defer push! */
                    e_cmp_m32_i8(e, RDX, ref_local_off, -1);
                    size_t j_old_imm2 = e_jcc_rel32_placeholder(e, CC_E);
                    e_mov_rm64(e, RSI, RBP, KT_OFF_TID);
                    e_cmp_rm64(e, RSI, RDX, ob_tid_off);
                    ADD_H2C_JCC(CC_NE, cold_off);
                    e_mov_rm32(e, RDI, RDX, ref_local_off);
                    e_cmp_ri32(e, RDI, 2);
                    size_t j_defer2 = e_jcc_rel32_placeholder(e, CC_B);
                    e_sub_ri(e, RDI, 1);
                    e_mov_mr32(e, RDX, ref_local_off, RDI);
                    e_patch_rel32(e, j_old_imm2, e->len);
                    e_mov_mr64(e, ro, (int32_t)ins->aux, rv);
                    size_t j_done2 = e_jmp_rel32_placeholder(e);
                    /* Inline defer push when old->ob_ref_local == 1 (ZERO C calls on packet handoffs!) */
                    e_patch_rel32(e, j_defer2, e->len);
                    e_cmp_ri32(e, RDI, 1);
                    ADD_H2C_JCC(CC_NE, cold_off);
                    e_mov_rm64(e, RDI, RBP, KT_OFF_DEFER_PTR);
                    e_mov_rm64(e, RSI, RDI, 0);
                    e_cmp_ri(e, RSI, 512);
                    ADD_H2C_JCC(CC_AE, cold_off);
                    e_add_ri(e, RSI, 1);
                    e_mov_sib8_r(e, RDI, RSI, RDX);
                    e_mov_mr64(e, RDI, 0, RSI);
                    e_mov_mr64(e, ro, (int32_t)ins->aux, rv);
                    e_patch_rel32(e, j_done2, e->len);
                } else {
                    /* 3. General single-threaded fast path (handles immortal old/val & ref==1 defer inline!) */
                    e_mov_rm64(e, RSI, RBP, KT_OFF_TID);
                    /* Validate val without mutating anything */
                    e_cmp_m32_i8(e, rv, ref_local_off, -1);
                    size_t j_val_ok = e_jcc_rel32_placeholder(e, CC_E);
                    e_cmp_rm64(e, RSI, rv, ob_tid_off);
                    ADD_H2C_JCC(CC_NE, cold_off);
                    e_patch_rel32(e, j_val_ok, e->len);
                    /* Validate & decref/defer old (any bail to cold_off has mutated NOTHING!) */
                    e_cmp_m32_i8(e, RDX, ref_local_off, -1);
                    size_t j_old_done = e_jcc_rel32_placeholder(e, CC_E);
                    e_cmp_rm64(e, RSI, RDX, ob_tid_off);
                    ADD_H2C_JCC(CC_NE, cold_off);
                    e_mov_rm32(e, RDI, RDX, ref_local_off);
                    e_cmp_ri32(e, RDI, 2);
                    size_t j_defer3 = e_jcc_rel32_placeholder(e, CC_B);
                    e_sub_ri(e, RDI, 1);
                    e_mov_mr32(e, RDX, ref_local_off, RDI);
                    size_t j_to_commit = e_jmp_rel32_placeholder(e);
                    /* Inline defer push for old->ob_ref_local == 1 */
                    e_patch_rel32(e, j_defer3, e->len);
                    e_cmp_ri32(e, RDI, 1);
                    ADD_H2C_JCC(CC_NE, cold_off);
                    e_mov_rm64(e, RDI, RBP, KT_OFF_DEFER_PTR);
                    e_mov_rm64(e, RSI, RDI, 0);
                    e_cmp_ri(e, RSI, 512);
                    ADD_H2C_JCC(CC_AE, cold_off);
                    e_add_ri(e, RSI, 1);
                    e_mov_sib8_r(e, RDI, RSI, RDX);
                    e_mov_mr64(e, RDI, 0, RSI);
                    /* Commit val incref (if not immortal) and store */
                    e_patch_rel32(e, j_old_done, e->len);
                    e_patch_rel32(e, j_to_commit, e->len);
                    e_cmp_m32_i8(e, rv, ref_local_off, -1);
                    size_t j_store3 = e_jcc_rel32_placeholder(e, CC_E);
                    e_add_m32_i8(e, rv, ref_local_off, 1);
                    e_patch_rel32(e, j_store3, e->len);
                    e_mov_mr64(e, ro, (int32_t)ins->aux, rv);
                }
                e_patch_rel32(e, j_done1, e->len);
                size_t resume_off = e->len;
                /* Cold fallback in ec */
                e_mov_rr(ec, RDI, ro);
                e_mov_rr(ec, RDX, rv);
                e_mov_ri64(ec, RSI, ins->aux);
                emit_call_c_preserve_caller(ec, (void *)kt_rt_store_inline_obj);
                ADD_C2H_JMP(resume_off);
                break;
            }

            case IR_STORE_INLINE_INT: {
                /* Ultra-fast inline tagged-int store (slow path in ec)! */
                int64_t cval = 0;
                int val_is_const_fit = (ins->b < tr->n_ir && tr->ir[ins->b].op == IR_CONST_INT &&
                                        _kt_fits_tagged_int((int64_t)tr->ir[ins->b].aux));
                if (val_is_const_fit) cval = (int64_t)tr->ir[ins->b].aux;

                int ro = get_val_reg(e, tr, ins->a, RCX); /* owner */
                size_t cold_off = ec->len;
                if (val_is_const_fit) {
                    e_test_m8_i8(e, ro, (int32_t)ins->aux, 1);
                    ADD_H2C_JCC(CC_E, cold_off);
                    e_mov_ri64(e, RAX, (uint64_t)(((uint64_t)cval << 2) | 3ULL));
                    e_mov_mr64(e, ro, (int32_t)ins->aux, RAX);
                    size_t resume_off = e->len;
                    e_mov_rr(ec, RDI, ro);
                    e_mov_ri64(ec, RSI, ins->aux);
                    e_mov_ri64(ec, RDX, (uint64_t)cval);
                    emit_call_c_preserve_caller(ec, (void *)kt_rt_store_inline_int);
                    ADD_C2H_JMP(resume_off);
                } else {
                    emit_load_val(e, tr, ins->b, RAX); /* int64 val */
                    e_mov_rr(e, RDX, RAX);
                    e_shl_ri(e, RDX, 3);
                    e_sar_ri(e, RDX, 3);
                    e_cmp_rr(e, RDX, RAX);
                    ADD_H2C_JCC(CC_NE, cold_off);
                    e_test_m8_i8(e, ro, (int32_t)ins->aux, 1);
                    ADD_H2C_JCC(CC_E, cold_off);
                    e_shl_ri(e, RAX, 2);
                    e_or_ri(e, RAX, 3);
                    e_mov_mr64(e, ro, (int32_t)ins->aux, RAX);
                    size_t resume_off = e->len;
                    e_mov_rr(ec, RDI, ro);
                    e_mov_ri64(ec, RSI, ins->aux);
                    e_mov_rr(ec, RDX, RAX);
                    emit_call_c_preserve_caller(ec, (void *)kt_rt_store_inline_int);
                    ADD_C2H_JMP(resume_off);
                }
                break;
            }

            case IR_LOAD_CELL: {
                int r = get_val_reg(e, tr, ins->a, RCX);
                e_mov_rm64(e, RAX, r, cell_ref_off);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                emit_store_res(e, ins, RAX);
                break;
            }

            case IR_LOAD_CLOSURE_CELL: {
                int r = get_val_reg(e, tr, ins->a, RCX);
                e_mov_rm64(e, RCX, r, func_clos_off);
                e_mov_rm64(e, RAX, RCX, tuple_item_off + (int32_t)ins->aux * 8);
                emit_store_res(e, ins, RAX);
                break;
            }

            case IR_LOAD_DICT_SLOT:
                emit_load_val(e, tr, ins->a, RCX);
                e_mov_rm64(e, RCX, RCX, dict_keys_off);
                e_mov_rm64(e, RAX, RCX, (int32_t)ins->aux);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                emit_store_res(e, ins, RAX);
                break;

            case IR_STORE_DICT_SLOT:
                emit_load_val(e, tr, ins->a, RDI);
                e_mov_ri64(e, RSI, ins->aux);
                emit_load_val(e, tr, ins->b, RDX);
                emit_call_c(e, (void *)kt_rt_store_dict_slot);
                break;

            case IR_STORE_DICT_SLOT_INT:
                emit_load_val(e, tr, ins->a, RDI);
                e_mov_ri64(e, RSI, ins->aux);
                emit_load_val(e, tr, ins->b, RDX);
                emit_call_c(e, (void *)kt_rt_store_dict_slot_int);
                break;

            case IR_DICT_LOOKUP_STR:
                emit_load_val(e, tr, ins->a, RDI);
                emit_load_val(e, tr, ins->b, RSI);
                emit_call_c(e, (void *)kt_rt_dict_lookup_str);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                emit_store_res(e, ins, RAX);
                break;

            case IR_DICT_CONTAINS_STR:
                emit_load_val(e, tr, ins->a, RDI);
                emit_load_val(e, tr, ins->b, RSI);
                emit_call_c(e, (void *)kt_rt_dict_contains_str);
                emit_store_res(e, ins, RAX);
                break;

            case IR_DICT_SET_STR:
                emit_load_val(e, tr, ins->a, RDI);
                emit_load_val(e, tr, ins->b, RSI);
                emit_load_val(e, tr, (uint16_t)ins->aux, RDX);
                emit_call_c(e, (void *)kt_rt_dict_set_str);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                break;

            case IR_DICT_SET_STR_INT:
                emit_load_val(e, tr, ins->a, RDI);
                emit_load_val(e, tr, ins->b, RSI);
                emit_load_val(e, tr, (uint16_t)ins->aux, RDX);
                emit_call_c(e, (void *)kt_rt_dict_set_str_int);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                break;

            case IR_LIST_LEN: {
                int r = get_val_reg(e, tr, ins->a, RCX);
                int dst = (ins->reg >= 0) ? ins->reg : RAX;
                e_mov_rm64(e, dst, r, list_size_off);
                if (ins->reg < 0) emit_store_res(e, ins, dst);
                break;
            }

            case IR_LIST_GET: {
                int rl = get_val_reg(e, tr, ins->a, RAX); /* list */
                int ri = get_val_reg(e, tr, ins->b, RCX); /* idx */
                e_cmp_rm64(e, ri, rl, list_size_off);
                ADD_GUARD_JMP(CC_AE, ins->guard_idx);
                e_mov_rm64(e, RAX, rl, list_item_off);
                int dst = (ins->reg >= 0) ? ins->reg : RAX;
                e_mov_r_sib8(e, dst, RAX, ri);
                if (ins->reg < 0) emit_store_res(e, ins, dst);
                break;
            }

            case IR_LIST_SET:
                emit_load_val(e, tr, ins->a, RDI);
                emit_load_val(e, tr, ins->b, RSI);
                emit_load_val(e, tr, (uint16_t)ins->aux, RDX);
                emit_call_c(e, (void *)kt_rt_list_set);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                break;

            case IR_LIST_SET_INT: {
                uintptr_t small0 = (uintptr_t)&_PyLong_SMALL_INTS[_PY_NSMALLNEGINTS];
                int32_t small_stride = (int32_t)((uintptr_t)&_PyLong_SMALL_INTS[_PY_NSMALLNEGINTS + 1] - small0);
                int rl = get_val_reg(e, tr, ins->a, RCX);            /* list */
                int ri = get_val_reg(e, tr, ins->b, RSI);            /* idx */
                int rv = get_val_reg(e, tr, (uint16_t)ins->aux, RDI);/* int64 val */
                size_t cold_off = ec->len;
                if (small_stride > 0 && small_stride <= 127) {
                    e_mov_rm64(e, RAX, rl, list_size_off);
                    e_cmp_rr(e, ri, RAX);
                    ADD_H2C_JCC(CC_AE, cold_off);
                    e_cmp_ri(e, rv, 256);
                    ADD_H2C_JCC(CC_A, cold_off);
                    e_mov_rm64(e, RAX, rl, list_item_off);
                    e_mov_r_sib8(e, RDX, RAX, ri);
                    e_cmp_m32_i8(e, RDX, ref_local_off, -1);
                    ADD_H2C_JCC(CC_NE, cold_off);
                    /* Fast small-int store (0..256 replacing immortal): ZERO RC, ZERO C CALL! */
                    e_imul_rri8(e, RDX, rv, (int8_t)small_stride);
                    e_mov_ri64(e, RAX, small0);
                    e_add_rr(e, RDX, RAX);
                    e_mov_rm64(e, RAX, rl, list_item_off);
                    e_mov_sib8_r(e, RAX, ri, RDX);
                } else {
                    size_t j = e_jmp_rel32_placeholder(e);
                    if (n_h2c < KT_MAX_PATCHES) { h2c_patches[n_h2c].src_disp = j; h2c_patches[n_h2c].dst_off = cold_off; n_h2c++; }
                }
                size_t resume_off = e->len;
                /* Cold fallback in ec (preserve caller-saved R8..R11!) */
                e_mov_rr(ec, RDX, rv);
                e_mov_rr(ec, RSI, ri);
                e_mov_rr(ec, RDI, rl);
                emit_call_c_preserve_caller(ec, (void *)kt_rt_list_set_int);
                e_test_rr(ec, RAX, RAX);
                ADD_COLD_GUARD_JMP(CC_E, ins->guard_idx);
                ADD_C2H_JMP(resume_off);
                break;
            }

            case IR_LIST_APPEND:
                emit_load_val(e, tr, ins->a, RDI);
                emit_load_val(e, tr, ins->b, RSI);
                emit_call_c(e, (void *)kt_rt_list_append);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                break;

            case IR_SETITEM_OBJ:
                emit_load_val(e, tr, ins->a, RDI);
                emit_load_val(e, tr, ins->b, RSI);
                emit_load_val(e, tr, (uint16_t)ins->aux, RDX);
                emit_call_c(e, (void *)kt_rt_setitem_obj);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                break;

            case IR_TUPLE_GET: {
                int r = get_val_reg(e, tr, ins->a, RCX);
                e_mov_rm64(e, RAX, r, tuple_item_off + (int32_t)ins->aux * 8);
                emit_store_res(e, ins, RAX);
                break;
            }

            case IR_ENUM_STEP_RANGE:
                emit_load_val(e, tr, ins->a, RDI);
                e_mov_rr(e, RSI, RSP);       /* [RSP + 0] = out_idx */
                e_lea_disp(e, RDX, RSP, 8);  /* [RSP + 8] = out_val */
                emit_call_c(e, (void *)kt_rt_enum_step_range);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                break;

            case IR_ENUM_STEP_LIST:
                emit_load_val(e, tr, ins->a, RDI);
                e_mov_rr(e, RSI, RSP);       /* [RSP + 0] = out_idx */
                e_lea_disp(e, RDX, RSP, 8);  /* [RSP + 8] = out_val */
                emit_call_c(e, (void *)kt_rt_enum_step_list);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                break;

            case IR_ENUM_GET_IDX:
                e_mov_rm64(e, RAX, RSP, 0);
                emit_store_res(e, ins, RAX);
                break;

            case IR_ENUM_GET_VAL:
                e_mov_rm64(e, RAX, RSP, 8);
                emit_store_res(e, ins, RAX);
                break;

            case IR_STR_FROM_INT:
                emit_load_val(e, tr, ins->a, RDI);
                emit_call_c(e, (void *)kt_rt_str_from_int);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                emit_store_res(e, ins, RAX);
                break;

            case IR_STR_REPLACE_1:
                emit_load_val(e, tr, ins->a, RDI);
                e_mov_ri64(e, RSI, (uint64_t)ins->b);
                e_mov_ri64(e, RDX, ins->aux);
                emit_call_c(e, (void *)kt_rt_str_replace_1);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                emit_store_res(e, ins, RAX);
                break;

            case IR_STR_JOIN_LIST:
                emit_load_val(e, tr, ins->a, RDI);
                emit_load_val(e, tr, ins->b, RSI);
                emit_call_c(e, (void *)kt_rt_str_join_list);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                emit_store_res(e, ins, RAX);
                break;

            case IR_MARK_SAFE_STR:
                emit_load_val(e, tr, ins->a, RDI);
                e_mov_ri64(e, RSI, ins->aux);
                emit_call_c(e, (void *)kt_rt_mark_safe_str);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                emit_store_res(e, ins, RAX);
                break;

            case IR_NEW_EMPTY_LIST:
                emit_call_c(e, (void *)kt_rt_new_empty_list);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                emit_store_res(e, ins, RAX);
                break;

            case IR_CALL_OBJ_1:
                emit_load_val(e, tr, ins->a, RDI);
                emit_load_val(e, tr, ins->b, RSI);
                emit_call_c(e, (void *)kt_rt_call_obj_1);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                emit_store_res(e, ins, RAX);
                break;

            case IR_CALL_OBJ_2:
                emit_load_val(e, tr, ins->a, RDI);
                emit_load_val(e, tr, ins->b, RSI);
                emit_load_val(e, tr, (uint16_t)ins->aux, RDX);
                emit_call_c(e, (void *)kt_rt_call_obj_2);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                emit_store_res(e, ins, RAX);
                break;

            case IR_CALL_METHOD_1:
                emit_load_val(e, tr, ins->a, RDI);
                emit_load_val(e, tr, ins->b, RSI);
                emit_load_val(e, tr, (uint16_t)ins->aux, RDX);
                emit_call_c(e, (void *)kt_rt_call_method_1);
                e_test_rr(e, RAX, RAX);
                ADD_GUARD_JMP(CC_E, ins->guard_idx);
                emit_store_res(e, ins, RAX);
                break;

            case IR_LOOP_BACK: {
                /* Fast inline deferred-decref drain (zero C calls when objects stay alive with ref>=2!) */
                e_mov_rm64(e, RAX, RBP, KT_OFF_DEFER_PTR); /* &kt_tls_defer.n */
                e_mov_rm64(e, RCX, RAX, 0);                /* n = kt_tls_defer.n */
                e_test_rr(e, RCX, RCX);
                size_t j_empty = e_jcc_rel32_placeholder(e, CC_E);
                e_mov_rm64(e, RSI, RBP, KT_OFF_TID);
                size_t cold_drain = ec->len;
                size_t drain_loop = e->len;
                e_mov_r_sib8(e, RDX, RAX, RCX);            /* o = defer->buf[rcx - 1] (buf is at +8) */
                e_cmp_rm64(e, RSI, RDX, ob_tid_off);
                ADD_H2C_JCC(CC_NE, cold_drain);
                e_cmp_m32_i8(e, RDX, ref_local_off, 2);
                ADD_H2C_JCC(CC_B, cold_drain);
                e_sub_m32_i8(e, RDX, ref_local_off, 1);
                e_sub_ri(e, RCX, 1);
                size_t j_more = e_jcc_rel32_placeholder(e, CC_NE);
                e_patch_rel32(e, j_more, drain_loop);
                e_mov_mr64(e, RAX, 0, RCX);                /* defer->n = 0 */
                e_patch_rel32(e, j_empty, e->len);
                size_t back_jmp_off = e->len;
                if (!tr->is_bridge) {
                    size_t j = e_jmp_rel32_placeholder(e);
                    e_patch_rel32(e, j, loop_header_off);
                } else {
                    /* Bridge jumps back to root_trace->loop_entry (patched after copy to arena) */
                    ins->aux = (uint64_t)e_jmp_rel32_placeholder(e);
                }
                e_mov_mr64(ec, RAX, 0, RCX);               /* persist remaining defer->n before C drain */
                emit_call_c(ec, (void *)kt_rt_drain_defer);
                ADD_C2H_JMP(back_jmp_off);
                break;
            }

            default:
                break;
        }
    }

    /* ---- Cold Guard Exit Stubs & Epilogue (in cold arena region for L1 I-cache!) ---- */
    size_t stub_pos[KT_MAX_GUARDS];
    size_t guard_bridge_disp[KT_MAX_GUARDS];
    for (int gi = 0; gi < tr->n_guards; gi++) {
        stub_pos[gi] = 0;
        guard_bridge_disp[gi] = SIZE_MAX;
    }

    for (int gi = 0; gi < tr->n_guards; gi++) {
        int referenced = 0;
        for (int p = 0; p < n_patches; p++) {
            if (patches[p].guard_idx == gi) { referenced = 1; break; }
        }
        if (!referenced) {
            for (int p = 0; p < n_cold_gpatches; p++) {
                if (cold_gpatches[p].guard_idx == gi) { referenced = 1; break; }
            }
        }
        if (!referenced) continue;

        stub_pos[gi] = ec->len;
        KTGuard *g = &tr->guards[gi];
        /* Save live snapshot values into exit_vals[0..n_live-1] via RCX */
        if (g->n_live > 0) {
            e_mov_rm64(ec, RCX, RBP, KT_OFF_EXITVALS);
            for (int k = 0; k < g->n_live; k++) {
                int r = get_val_reg(ec, tr, g->live[k].ref, RAX);
                e_mov_mr64(ec, RCX, k * 8, r);
            }
        }
        /* Patchable 5-byte bridge jump: initially jumps 0 bytes ahead to C exit */
        guard_bridge_disp[gi] = e_jmp_rel32_placeholder(ec);
        /* Return &tr->guards[gi] to C */
        e_mov_ri64(ec, RAX, (uint64_t)(uintptr_t)g);
        if (n_epi_jmps < KT_MAX_GUARDS + 4) {
            epilogue_jumps[n_epi_jmps++] = e_jmp_rel32_placeholder(ec);
        }
    }

    /* Patch cold->cold guard jumps */
    for (int p = 0; p < n_cold_gpatches; p++) {
        e_patch_rel32(ec, cold_gpatches[p].disp_pos, stub_pos[cold_gpatches[p].guard_idx]);
    }

    /* Shared epilogue in cold region (restores root frame & returns RAX = KTGuard*) */
    size_t epilogue_off = ec->len;
    e_add_ri(ec, RSP, 2056);
    e_pop(ec, R15);
    e_pop(ec, R14);
    e_pop(ec, R13);
    e_pop(ec, R12);
    e_pop(ec, RBX);
    e_pop(ec, RBP);
    e_ret(ec);

    for (int k = 0; k < n_epi_jmps; k++) {
        e_patch_rel32(ec, epilogue_jumps[k], epilogue_off);
    }

    if (e->oom || ec->oom) { PyMem_Free(tmp_buf); PyMem_Free(cold_buf); return -1; }

    /* Copy hot path and cold stubs into split executable arena regions */
    PyMutex_Lock(&g_jit_mutex);
    uint8_t *hot_code = arena_alloc_hot(e->len);
    uint8_t *cold_code = arena_alloc_cold(ec->len);
    PyMutex_Unlock(&g_jit_mutex);
    if (!hot_code || !cold_code) { PyMem_Free(tmp_buf); PyMem_Free(cold_buf); return -1; }

    memcpy(hot_code, e->buf, e->len);
    memcpy(cold_code, ec->buf, ec->len);
    PyMem_Free(tmp_buf);
    PyMem_Free(cold_buf);

    /* Record direct guard jcc addresses for zero-overhead bridge patching */
    for (int gi = 0; gi < tr->n_guards; gi++) {
        tr->guards[gi].n_jcc_addrs = 0;
        tr->guards[gi].jcc_overflow = 0;
    }

    /* Patch hot->cold guard conditional jumps */
    for (int p = 0; p < n_patches; p++) {
        uint8_t *disp_ptr = hot_code + patches[p].disp_pos;
        uint8_t *target = cold_code + stub_pos[patches[p].guard_idx];
        int32_t rel = (int32_t)((intptr_t)target - (intptr_t)(disp_ptr + 4));
        memcpy(disp_ptr, &rel, 4);
        KTGuard *gg = &tr->guards[patches[p].guard_idx];
        if (gg->n_jcc_addrs < 8) gg->jcc_addrs[gg->n_jcc_addrs++] = disp_ptr;
        else gg->jcc_overflow = 1;
    }
    /* Record cold->cold guard conditional jump addresses too */
    for (int p = 0; p < n_cold_gpatches; p++) {
        uint8_t *disp_ptr = cold_code + cold_gpatches[p].disp_pos;
        KTGuard *gg = &tr->guards[cold_gpatches[p].guard_idx];
        if (gg->n_jcc_addrs < 8) gg->jcc_addrs[gg->n_jcc_addrs++] = disp_ptr;
        else gg->jcc_overflow = 1;
    }
    /* Patch hot->cold slow-path jumps */
    for (int p = 0; p < n_h2c; p++) {
        uint8_t *disp_ptr = hot_code + h2c_patches[p].src_disp;
        uint8_t *target = cold_code + h2c_patches[p].dst_off;
        int32_t rel = (int32_t)((intptr_t)target - (intptr_t)(disp_ptr + 4));
        memcpy(disp_ptr, &rel, 4);
    }
    /* Patch cold->hot return jumps */
    for (int p = 0; p < n_c2h; p++) {
        uint8_t *disp_ptr = cold_code + c2h_patches[p].src_disp;
        uint8_t *target = hot_code + c2h_patches[p].dst_off;
        int32_t rel = (int32_t)((intptr_t)target - (intptr_t)(disp_ptr + 4));
        memcpy(disp_ptr, &rel, 4);
    }

    #undef ADD_GUARD_JMP
    #undef ADD_COLD_GUARD_JMP
    #undef ADD_H2C_JCC
    #undef ADD_C2H_JMP

    tr->code_start = hot_code;
    tr->code_size = e->len;
    tr->loop_entry = hot_code + loop_header_off;
    tr->fn = (KTGuard *(*)(PyThreadState *, _PyInterpreterFrame *, int64_t *))(void *)hot_code;

    /* Record absolute patch_addr for each guard's bridge jump (inside cold region) */
    for (int gi = 0; gi < tr->n_guards; gi++) {
        if (guard_bridge_disp[gi] != SIZE_MAX) {
            tr->guards[gi].patch_addr = cold_code + guard_bridge_disp[gi];
        }
    }

    /* Patch bridge IR_LOOP_BACK jumps to root_trace->loop_entry */
    if (tr->is_bridge && tr->root_trace && tr->root_trace->loop_entry) {
        for (int i = 0; i < tr->n_ir; i++) {
            if (!(tr->ir[i].flags & KT_IR_DEAD) && tr->ir[i].op == IR_LOOP_BACK) {
                size_t disp_off = (size_t)tr->ir[i].aux;
                uint8_t *disp_ptr = hot_code + disp_off;
                int32_t rel = (int32_t)((intptr_t)tr->root_trace->loop_entry - (intptr_t)(disp_ptr + 4));
                memcpy(disp_ptr, &rel, 4);
            }
        }
    }

    return 0;
}

void
kt_patch_guard_bridge(KTGuard *g, KTTrace *bridge)
{
    if (!g || !bridge || !bridge->code_start) return;
    g->bridge = bridge;
    if (!g->jcc_overflow && g->n_jcc_addrs > 0) {
        /* Direct guard jcc -> bridge->code_start (bypasses cold stub & exit_vals!) */
        for (int m = 0; m < g->n_jcc_addrs; m++) {
            uint8_t *dp = g->jcc_addrs[m];
            int32_t rel = (int32_t)((intptr_t)bridge->code_start - (intptr_t)(dp + 4));
            __atomic_store_n((int32_t *)dp, rel, __ATOMIC_RELEASE);
        }
        return;
    }
    if (!g->patch_addr) return;
    int32_t rel = (int32_t)((intptr_t)bridge->code_start - (intptr_t)(g->patch_addr + 4));
    __atomic_store_n((int32_t *)g->patch_addr, rel, __ATOMIC_RELEASE);
}

/* ---- Mid-Trace Deoptimization: Reconstruct Exact CPython Tier-1 Frame Chain ---- */

static int
find_live_val(const KTGuard *g, uint16_t ref, const int64_t *exit_vals, int64_t *out)
{
    for (int i = 0; i < g->n_live; i++) {
        if (g->live[i].ref == ref) {
            *out = exit_vals[i];
            return 1;
        }
    }
    return 0;
}

static _PyStackRef
materialize_snap_val(const KTGuard *g, const KTSnapEntry *e, const int64_t *exit_vals, int forced)
{
    int64_t v = 0;
    switch (e->kind) {
        case KT_SV_NULL:
            return PyStackRef_NULL;
        case KT_SV_CONST_OBJ:
            if (e->const_obj == NULL) return PyStackRef_NULL;
            return PyStackRef_FromPyObjectNew(e->const_obj);
        case KT_SV_IR_OBJ:
            if (!find_live_val(g, e->ref, exit_vals, &v) || v == 0) return PyStackRef_NULL;
            return PyStackRef_FromPyObjectNew((PyObject *)(uintptr_t)v);
        case KT_SV_IR_INT: {
            find_live_val(g, e->ref, exit_vals, &v);
            PyObject *lo = PyLong_FromLongLong((long long)v);
            return lo ? PyStackRef_FromPyObjectSteal(lo) : PyStackRef_NULL;
        }
        case KT_SV_IR_TAGINT:
            find_live_val(g, e->ref, exit_vals, &v);
            return PyStackRef_TagInt((intptr_t)v);
        case KT_SV_IR_BOOL:
            if (!forced && e->const_obj != NULL) {
                return e->const_obj == Py_True ? PyStackRef_True : PyStackRef_False;
            }
            find_live_val(g, e->ref, exit_vals, &v);
            return v ? PyStackRef_True : PyStackRef_False;
        case KT_SV_VIRT_TUPLE2: {
            PyObject *t = PyTuple_New(2);
            if (!t) return PyStackRef_NULL;
            int64_t v1 = 0, v2 = 0;
            PyObject *o1 = NULL, *o2 = NULL;
            if (e->subkind1 == KT_SV_IR_INT) {
                find_live_val(g, e->ref, exit_vals, &v1);
                o1 = PyLong_FromLongLong((long long)v1);
            } else if (e->subkind1 == KT_SV_IR_OBJ) {
                find_live_val(g, e->ref, exit_vals, &v1);
                o1 = Py_NewRef((PyObject *)(uintptr_t)v1);
            } else {
                o1 = Py_NewRef(Py_None);
            }
            if (e->subkind2 == KT_SV_IR_INT) {
                find_live_val(g, e->ref2, exit_vals, &v2);
                o2 = PyLong_FromLongLong((long long)v2);
            } else if (e->subkind2 == KT_SV_IR_OBJ) {
                find_live_val(g, e->ref2, exit_vals, &v2);
                o2 = Py_NewRef((PyObject *)(uintptr_t)v2);
            } else {
                o2 = Py_NewRef(Py_None);
            }
            PyTuple_SET_ITEM(t, 0, o1);
            PyTuple_SET_ITEM(t, 1, o2);
            return PyStackRef_FromPyObjectSteal(t);
        }
        case KT_SV_VIRT_LIST0: {
            PyObject *l = PyList_New(0);
            return l ? PyStackRef_FromPyObjectSteal(l) : PyStackRef_NULL;
        }
        case KT_SV_VIRT_RANGE:
        case KT_SV_VIRT_RANGEITER: {
            int64_t s0 = 0, s1 = 0;
            find_live_val(g, e->ref, exit_vals, &s0);
            find_live_val(g, e->ref2, exit_vals, &s1);
            PyObject *a0 = PyLong_FromLongLong((long long)s0);
            PyObject *a1 = PyLong_FromLongLong((long long)s1);
            PyObject *args[2] = { a0, a1 };
            PyObject *r = PyObject_Vectorcall((PyObject *)&PyRange_Type, args, 2, NULL);
            Py_XDECREF(a0); Py_XDECREF(a1);
            if (r && e->kind == KT_SV_VIRT_RANGEITER) {
                PyObject *it = PyObject_GetIter(r);
                Py_DECREF(r);
                r = it;
            }
            return r ? PyStackRef_FromPyObjectSteal(r) : PyStackRef_NULL;
        }
        case KT_SV_VIRT_REVLIST: {
            int64_t lv = 0, idx = 0;
            find_live_val(g, e->ref, exit_vals, &lv);
            find_live_val(g, e->ref2, exit_vals, &idx);
            PyObject *list = (PyObject *)(uintptr_t)lv;
            if (!list || !PyList_Check(list)) return PyStackRef_NULL;
            PyObject *rev = PyObject_CallOneArg((PyObject *)&PyReversed_Type, list);
            if (!rev) return PyStackRef_NULL;
            Py_ssize_t skip = PyList_GET_SIZE(list) - 1 - (Py_ssize_t)idx;
            for (Py_ssize_t k = 0; k < skip; k++) {
                PyObject *tmp = PyIter_Next(rev);
                Py_XDECREF(tmp);
            }
            return PyStackRef_FromPyObjectSteal(rev);
        }
        case KT_SV_VIRT_LISTITER: {
            int64_t lv = 0, idx = 0;
            find_live_val(g, e->ref, exit_vals, &lv);
            find_live_val(g, e->ref2, exit_vals, &idx);
            PyObject *seq = (PyObject *)(uintptr_t)lv;
            if (!seq || !PyList_Check(seq)) return PyStackRef_NULL;
            /* A list's own iterator, as recorded: never a subclass's Python __iter__ */
            PyObject *it = PyList_Type.tp_iter(seq);
            if (!it) return PyStackRef_NULL;
            for (Py_ssize_t k = 0; k < (Py_ssize_t)idx; k++) {
                PyObject *tmp = PyIter_Next(it);
                Py_XDECREF(tmp);
            }
            return PyStackRef_FromPyObjectSteal(it);
        }
        case KT_SV_VIRT_TUPLE0:
            return PyStackRef_FromPyObjectSteal(PyTuple_New(0));
        case KT_SV_VIRT_DICT0: {
            PyObject *d = PyDict_New();
            return d ? PyStackRef_FromPyObjectSteal(d) : PyStackRef_NULL;
        }
        case KT_SV_VIRT_TUPLE1: {
            PyObject *t = PyTuple_New(1);
            if (!t) return PyStackRef_NULL;
            int64_t v1 = 0;
            find_live_val(g, e->ref, exit_vals, &v1);
            PyObject *o1 = (e->subkind1 == KT_SV_IR_INT) ? PyLong_FromLongLong((long long)v1)
                                                         : Py_NewRef((PyObject *)(uintptr_t)v1);
            PyTuple_SET_ITEM(t, 0, o1);
            return PyStackRef_FromPyObjectSteal(t);
        }
        case KT_SV_VIRT_EMPTY_ITER: {
            PyObject *t = PyTuple_New(0);
            if (!t) return PyStackRef_NULL;
            PyObject *it = PyObject_GetIter(t);
            Py_DECREF(t);
            return it ? PyStackRef_FromPyObjectSteal(it) : PyStackRef_NULL;
        }
        case KT_SV_VIRT_CHAIN1: {
            PyObject *t = NULL;
            if (e->subkind1 == KT_SV_NULL || e->ref == KT_REF_NONE) {
                t = PyTuple_New(0);
            } else {
                int64_t v1 = 0;
                find_live_val(g, e->ref, exit_vals, &v1);
                PyObject *o1 = (e->subkind1 == KT_SV_IR_INT)
                               ? PyLong_FromLongLong((long long)v1)
                               : Py_NewRef((PyObject *)(uintptr_t)v1);
                t = PyTuple_New(1);
                if (t && o1) PyTuple_SET_ITEM(t, 0, o1);
                else { Py_XDECREF(o1); Py_CLEAR(t); }
            }
            if (!t) return PyStackRef_NULL;
            PyObject *it = PyObject_GetIter(t);
            Py_DECREF(t);
            return it ? PyStackRef_FromPyObjectSteal(it) : PyStackRef_NULL;
        }
        case KT_SV_VIRT_GEN1: {
            PyObject *fn = e->const_obj;
            if (!fn) return PyStackRef_NULL;
            PyObject *t = NULL;
            if (e->subkind1 == KT_SV_NULL || e->ref == KT_REF_NONE) {
                t = PyTuple_New(0);
            } else {
                int64_t v1 = 0;
                find_live_val(g, e->ref, exit_vals, &v1);
                PyObject *o1 = (e->subkind1 == KT_SV_IR_INT)
                               ? PyLong_FromLongLong((long long)v1)
                               : Py_NewRef((PyObject *)(uintptr_t)v1);
                t = PyTuple_New(1);
                if (t && o1) PyTuple_SET_ITEM(t, 0, o1);
                else { Py_XDECREF(o1); Py_CLEAR(t); }
            }
            if (!t) return PyStackRef_NULL;
            PyObject *it = PyObject_GetIter(t);
            Py_DECREF(t);
            if (!it) return PyStackRef_NULL;
            PyObject *gen = PyObject_CallOneArg(fn, it);
            Py_DECREF(it);
            return gen ? PyStackRef_FromPyObjectSteal(gen) : PyStackRef_NULL;
        }
        default:
            return PyStackRef_NULL;
    }
}

static void
kt_deopt_reconstruct(PyThreadState *tstate,
                     _PyInterpreterFrame **frame_p,
                     _Py_CODEUNIT **next_instr_p,
                     _PyStackRef **sp_p,
                     KTGuard *g,
                     const int64_t *exit_vals,
                     int forced)
{
    KTTrace *tr = g->owner;
    _PyInterpreterFrame *root = *frame_p;
    _PyInterpreterFrame *cur = root;
    /* The root's old values are released last: releasing one can run Python
     * code, which can enter compiled code and overwrite exit_vals. */
    _PyStackRef old[KT_MAX_SLOTS];
    int n_old = (int)(*sp_p - root->localsplus);
    for (int s = 0; s < n_old; s++) {
        old[s] = root->localsplus[s];
        root->localsplus[s] = PyStackRef_NULL;
    }

    for (int fi = 0; fi < g->snap.nframes; fi++) {
        KTSnapFrame *sf = &tr->snap_frames[g->snap.first_frame + fi];
        if (fi == 0) {
            cur = root;
        } else {
            /* Push inlined callee frame onto CPython's frame stack (growing chunk if needed) */
            PyFunctionObject *live_fn = sf->func;
            if (sf->func_ref != KT_REF_NONE) {
                /* The trace does not hold this function: it is always live here */
                int64_t fv = 0;
                find_live_val(g, sf->func_ref, exit_vals, &fv);
                live_fn = (PyFunctionObject *)(uintptr_t)fv;
            }
            _PyStackRef func_ref = PyStackRef_FromPyObjectNew((PyObject *)live_fn);
            _PyInterpreterFrame *nf;
            if (_PyThreadState_HasStackSpace(tstate, sf->code->co_framesize)) {
                nf = _PyFrame_PushUnchecked(tstate, func_ref, 0, cur);
            } else {
                nf = _PyThreadState_PushFrame(tstate, sf->code->co_framesize);
                _PyFrame_Initialize(tstate, nf, func_ref, NULL, sf->code, 0, cur);
            }
            cur->return_offset = (uint16_t)sf->return_off;
            tstate->current_frame = nf;
            tstate->py_recursion_remaining--;
            cur = nf;
        }

        /* Materialize locals & stack entries */
        int nloc = sf->code->co_nlocalsplus;
        int total = nloc + sf->nstack;
        /* First build new values so we don't clobber before reading */
        _PyStackRef tmp[KT_MAX_SLOTS];
        for (int s = 0; s < total && s < KT_MAX_SLOTS; s++) {
            tmp[s] = PyStackRef_NULL;
        }
        for (int ei = 0; ei < sf->num_entries; ei++) {
            KTSnapEntry *e = &tr->snap_entries[sf->first_entry + ei];
            if (e->slot < KT_MAX_SLOTS) {
                tmp[e->slot] = materialize_snap_val(g, e, exit_vals, forced);
            }
        }
        for (int s = 0; s < total && s < KT_MAX_SLOTS; s++) {
            cur->localsplus[s] = tmp[s];
        }

        _Py_CODEUNIT *bc = _PyFrame_GetBytecode(cur);
        cur->stackpointer = cur->localsplus + nloc + sf->nstack;
        if (fi + 1 < g->snap.nframes) {
            uint16_t roff = (uint16_t)tr->snap_frames[g->snap.first_frame + fi + 1].return_off;
            cur->instr_ptr = bc + sf->pc - roff;
            cur->return_offset = roff;
        } else {
            cur->instr_ptr = bc + sf->pc;
            cur->return_offset = 0;
        }
    }

    *frame_p = cur;
    *next_instr_p = cur->instr_ptr;
    *sp_p = cur->stackpointer;
    for (int s = 0; s < n_old; s++) {
        PyStackRef_XCLOSE(old[s]);
    }
}

/* ---- Trace Table (Keyed by (PyCodeObject*, pc), Thread-Safe) ---- */

#define KT_TABLE_SIZE 4096
typedef struct {
    PyCodeObject *code;
    int           pc;
    int           fails;
    KTTrace      *trace;
} KTTableSlot;

static KTTableSlot g_table[KT_TABLE_SIZE];
static int g_table_count = 0;
static uint64_t g_code_bloom[4] = { 0, 0, 0, 0 };

static inline void
kt_bloom_set(PyCodeObject *code)
{
    uintptr_t h = ((uintptr_t)code >> 5) * 11400714819323198485ULL;
    unsigned idx = (unsigned)(h >> 62);
    uint64_t bit = 1ULL << ((h >> 56) & 63);
    __atomic_or_fetch(&g_code_bloom[idx], bit, __ATOMIC_RELAXED);
}

static inline int
kt_bloom_test(PyCodeObject *code)
{
    uintptr_t h = ((uintptr_t)code >> 5) * 11400714819323198485ULL;
    unsigned idx = (unsigned)(h >> 62);
    uint64_t bit = 1ULL << ((h >> 56) & 63);
    return (__atomic_load_n(&g_code_bloom[idx], __ATOMIC_RELAXED) & bit) != 0;
}

static inline uint32_t
kt_hash_key(PyCodeObject *code, int pc)
{
    uintptr_t h = ((uintptr_t)code >> 4) ^ ((uintptr_t)pc * 2654435761ULL);
    h ^= h >> 16;
    return (uint32_t)(h & (KT_TABLE_SIZE - 1));
}

static KTTableSlot *
kt_table_lookup(PyCodeObject *code, int pc, int create)
{
    uint32_t h = kt_hash_key(code, pc);
    for (uint32_t i = 0; i < 64; i++) {
        KTTableSlot *s = &g_table[(h + i) & (KT_TABLE_SIZE - 1)];
        if (s->code == code && s->pc == pc) return s;
        if (s->code == NULL) {
            if (!create) return NULL;
            s->code = code;
            s->pc = pc;
            s->fails = 0;
            s->trace = NULL;
            kt_bloom_set(code);
            __atomic_add_fetch(&g_table_count, 1, __ATOMIC_RELAXED);
            return s;
        }
    }
    return NULL;
}

void
_kt_jit_code_dealloc(PyCodeObject *code)
{
    if (__atomic_load_n(&g_table_count, __ATOMIC_RELAXED) == 0 || !kt_bloom_test(code)) {
        return;
    }
    PyMutex_Lock(&g_jit_mutex);
    for (int i = 0; i < KT_TABLE_SIZE; i++) {
        if (g_table[i].code == code) {
            g_table[i].code = NULL;
            g_table[i].trace = NULL;
            g_table[i].fails = 0;
            __atomic_sub_fetch(&g_table_count, 1, __ATOMIC_RELAXED);
        }
    }
    PyMutex_Unlock(&g_jit_mutex);
}

void
kt_free_trace(KTTrace *tr)
{
    if (!tr) return;
    if (tr->ir) PyMem_Free(tr->ir);
    for (int gi = 0; gi < tr->n_guards; gi++) PyMem_Free(tr->guards[gi].live);
    if (tr->guards) PyMem_Free(tr->guards);
    if (tr->snap_frames) PyMem_Free(tr->snap_frames);
    if (tr->snap_entries) PyMem_Free(tr->snap_entries);
    if (tr->pinned_objs) PyMem_Free(tr->pinned_objs);
    PyMem_Free(tr);
}

/* An exception is pending from the instruction the frame stands at: a call
 * the recorder made for real, or one compiled code made before its guard
 * exited. Hand it to the interpreter, which unwinds from that instruction as
 * if it had raised there, so the instruction does not run a second time. */
static int
kt_raise_at(_PyInterpreterFrame *frame, _Py_CODEUNIT **next_instr_p)
{
    *next_instr_p = frame->instr_ptr + 1;
    return -1;
}

/* ---- Main Entry Hook From JUMP_BACKWARD_NO_JIT ---- */

int
_kt_jit_loop_hook(PyThreadState *tstate,
                  _PyInterpreterFrame **frame_p,
                  _Py_CODEUNIT **next_instr_p,
                  _PyStackRef **sp_p,
                  _Py_CODEUNIT *backedge_instr)
{
    /* Never run compiled trace if JIT is disabled or tracing/profiling/monitoring is active */
    if (lu_jit_threshold == 0 ||
        tstate->c_tracefunc != NULL || tstate->c_profilefunc != NULL ||
        _Py_atomic_load_uintptr_relaxed(&tstate->eval_breaker) != 0) {
        return 0;
    }

    _PyInterpreterFrame *frame = *frame_p;
    PyCodeObject *code = _PyFrame_GetCode(frame);
    if (code->_co_instrumentation_version != 0) {
        return 0;
    }

    _Py_CODEUNIT *bc = _PyFrame_GetBytecode(frame);
    int loop_pc = (int)(*next_instr_p - bc);
    int stack_depth = (int)(*sp_p - _PyFrame_Stackbase(frame));

    PyMutex_Lock(&g_jit_mutex);
    KTTableSlot *slot = kt_table_lookup(code, loop_pc, 1);
    KTTrace *tr = slot ? slot->trace : NULL;
    int fails = slot ? slot->fails : 99;
    PyMutex_Unlock(&g_jit_mutex);

    if (tr == NULL) {
        if (fails >= 3) {
            backedge_instr[1].cache = (uint16_t)(lu_jit_threshold + 1); /* blacklist permanently */
            return 0;
        }
        /* Record a new root trace starting at (code, loop_pc) */
        _PyFrame_SetStackPointer(frame, *sp_p);
        tr = kt_record_root(tstate, frame_p, next_instr_p, sp_p, code, loop_pc);
        if (tr != NULL) {
            if (kt_optimize_trace(tr) == 0 && kt_emit_x64(tr) == 0) {
                static int kt_dbg = -1;
                if (kt_dbg < 0) kt_dbg = (getenv("KT_DEBUG") != NULL);
                if (kt_dbg) {
                    int live_ir = 0, live_g = 0;
                    for (int k = 0; k < tr->n_ir; k++) {
                        if (!(tr->ir[k].flags & KT_IR_DEAD)) {
                            live_ir++;
                            if (tr->ir[k].guard_idx >= 0) live_g++;
                        }
                    }
                    fprintf(stderr, "[KT ROOT] %s:%d ir=%d/%d g=%d/%d spills=%d bytes=%zu\n",
                            PyUnicode_AsUTF8(code->co_qualname), loop_pc,
                            live_ir, tr->n_ir, live_g, tr->n_guards, tr->n_spills, tr->code_size);
                }
                PyMutex_Lock(&g_jit_mutex);
                if (slot && slot->trace == NULL) {
                    slot->trace = tr;
                }
                PyMutex_Unlock(&g_jit_mutex);
                /* After recording 1 iteration, we are already at the next bytecode.
                 * If we closed back at loop_pc with same stack depth, fall through and execute! */
                if (*frame_p != frame || (int)(*next_instr_p - _PyFrame_GetBytecode(*frame_p)) != loop_pc ||
                    (int)(*sp_p - _PyFrame_Stackbase(*frame_p)) != tr->root_stack_depth) {
                    return 1;
                }
            } else {
                kt_free_trace(tr);
                tr = NULL;
                PyMutex_Lock(&g_jit_mutex);
                if (slot) slot->fails++;
                PyMutex_Unlock(&g_jit_mutex);
                return 1;
            }
        } else {
            PyMutex_Lock(&g_jit_mutex);
            if (slot) slot->fails++;
            PyMutex_Unlock(&g_jit_mutex);
            return _PyErr_Occurred(tstate) ? kt_raise_at(*frame_p, next_instr_p) : 1;
        }
    }

    if (tr == NULL || stack_depth != tr->root_stack_depth) {
        return 0;
    }

    /* Verify root frame slot kinds (NULL / OBJ / TAGINT) match compiled trace entry */
    for (int s = 0; s < tr->root_n_slots; s++) {
        _PyStackRef cr = frame->localsplus[s];
        uint8_t kind = PyStackRef_IsNull(cr) ? 0 : (PyStackRef_IsTaggedInt(cr) ? 2 : 1);
        if (kind != tr->root_slot_kind[s]) {
            return 0;
        }
    }

    /* Enter compiled trace-tree machine code! */
    int64_t *exit_vals = kt_thread_exit_vals();
    if (exit_vals == NULL) {
        return 0;
    }
    exit_vals[KT_EV_DEFER_PTR] = (int64_t)(uintptr_t)&kt_tls_defer.n;
    exit_vals[KT_EV_TID] = (int64_t)_Py_ThreadId();
    if (lu_jit_stress_deopt > 0 && lu_tls_deopt_ctr <= 0) {
        lu_tls_deopt_ctr = lu_jit_stress_deopt;
    }
    exit_vals[KT_EV_STRESS_CTR] = (int64_t)(uintptr_t)&lu_tls_deopt_ctr;
    tr->entries++;
    int prev_in_trace = kt_in_trace;
    kt_in_trace = 1;
    KTGuard *failed = tr->fn(tstate, frame, exit_vals);
    kt_in_trace = prev_in_trace;
    if (failed == NULL) {
        kt_rt_drain_defer();
        return 0;
    }
    tr->exits++;
    int forced = lu_jit_stress_deopt > 0 && lu_tls_deopt_ctr <= 0;

    /* Reconstruct exact CPython Tier-1 frame stack at the failing guard FIRST (INCREFs live objs),
     * THEN drain deferred decrefs so no live object could have been freed mid-iteration! */
    kt_deopt_reconstruct(tstate, frame_p, next_instr_p, sp_p, failed, exit_vals, forced);
    kt_rt_drain_defer();
    if (_PyErr_Occurred(tstate)) {
        return kt_raise_at(*frame_p, next_instr_p);
    }

    /* Under -X lucifer_stress=deopt:N, reset counter and skip bridge patching on forced exits */
    if (forced) {
        lu_tls_deopt_ctr = lu_jit_stress_deopt;
        return 1;
    }

    /* An eval-breaker exit stops at the back-edge so that the interpreter services the request
     * there. The trace did nothing wrong: the exit is not counted and never grows a bridge. */
    if (failed->owner->ir[failed->ir_idx].op == IR_GUARD_EVAL_BREAKER) {
        return 1;
    }

    /* If guard is hot and has no bridge yet, record & patch a side-exit bridge! */
    failed->exit_count++;
    if (failed->exit_count == KT_BRIDGE_THRESHOLD &&
        failed->bridge == NULL &&
        failed->owner->bridge_depth < KT_MAX_BRIDGE_DEPTH &&
        tstate->c_tracefunc == NULL && tstate->c_profilefunc == NULL)
    {
        _PyFrame_SetStackPointer(*frame_p, *sp_p);
        KTTrace *bridge = kt_record_bridge(tstate, frame_p, next_instr_p, sp_p, failed);
        if (bridge != NULL) {
            if (kt_optimize_trace(bridge) == 0 && kt_emit_x64(bridge) == 0) {
                static int kt_dbg_b = -1;
                if (kt_dbg_b < 0) kt_dbg_b = (getenv("KT_DEBUG") != NULL);
                if (kt_dbg_b) {
                    int live_ir = 0, live_g = 0;
                    for (int k = 0; k < bridge->n_ir; k++) {
                        if (!(bridge->ir[k].flags & KT_IR_DEAD)) {
                            live_ir++;
                            if (bridge->ir[k].guard_idx >= 0) live_g++;
                        }
                    }
                    fprintf(stderr, "[KT BRIDGE d=%d] %s:%d ir=%d/%d g=%d/%d spills=%d bytes=%zu\n",
                            bridge->bridge_depth, PyUnicode_AsUTF8(bridge->root_code->co_qualname),
                            bridge->root_pc, live_ir, bridge->n_ir, live_g, bridge->n_guards,
                            bridge->n_spills, bridge->code_size);
                }
                kt_patch_guard_bridge(failed, bridge);
            } else {
                kt_free_trace(bridge);
            }
        }
    }

    return _PyErr_Occurred(tstate) ? kt_raise_at(*frame_p, next_instr_p) : 1;
}
