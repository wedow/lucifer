#ifndef Py_KT_JIT_H
#define Py_KT_JIT_H

#include "Python.h"
#include "pycore_interpframe.h"
#include "pycore_code.h"
#include "pycore_stackref.h"
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Kill-Test 1: In-process free-threaded Trace-Tree JIT on CPython 3.15.2t
 *
 * Tagged 61-bit signed integers stored directly inside opaque PyDictValues
 * (instance inline attributes, while _PyObject_GetManagedDict(obj) == NULL).
 * Uses CPython 3.15's exact Py_INT_TAG (low 2 bits == 3).
 */
#define KT_TAG_INT_MASK ((uintptr_t)3)
#define KT_TAG_INT_VAL  ((uintptr_t)3)

static inline int
_kt_is_tagged_int(PyObject *p)
{
    return ((uintptr_t)p & KT_TAG_INT_MASK) == KT_TAG_INT_VAL;
}

static inline int
_kt_fits_tagged_int(int64_t v)
{
    return v >= (-(INT64_C(1) << 60)) && v < (INT64_C(1) << 60);
}

static inline PyObject *
_kt_tag_int(int64_t v)
{
    return (PyObject *)(((uintptr_t)v << 2) | KT_TAG_INT_VAL);
}

static inline int64_t
_kt_untag_int(PyObject *p)
{
    return ((intptr_t)p) >> 2;
}

static inline PyObject *
_kt_box_tagged_int(PyObject *p)
{
    return PyLong_FromSsize_t((Py_ssize_t)_kt_untag_int(p));
}

/* Public hooks into CPython 3.15.2t */
PyAPI_FUNC(int) _kt_jit_loop_hook(PyThreadState *tstate,
                                  _PyInterpreterFrame **frame_p,
                                  _Py_CODEUNIT **next_instr_p,
                                  _PyStackRef **sp_p,
                                  _Py_CODEUNIT *backedge_instr);
void _kt_jit_code_dealloc(PyCodeObject *code);

/* ---- Trace-Tree SSA IR ---- */

#define KT_MAX_IR        4096
#define KT_MAX_GUARDS    1024
#define KT_MAX_SNAP_VALS 32768
#define KT_MAX_FRAMES    16
#define KT_MAX_SLOTS     128
#define KT_MAX_VIRTS     64
#define KT_REF_NONE      0xFFFF

#define KT_LOOP_THRESHOLD    32
#define KT_BRIDGE_THRESHOLD  16
#define KT_MAX_BRIDGE_DEPTH  24

typedef enum {
    KT_T_VOID  = 0,
    KT_T_OBJ   = 1,  /* Borrowed PyObject* (or tagged int in inline slot) */
    KT_T_INT   = 2,  /* Unboxed int64_t */
    KT_T_BOOL  = 3,  /* Unboxed 0 or 1 */
    KT_T_PTR   = 4,  /* Raw C pointer (PyDictKeysObject*, etc.) */
    KT_T_VIRT  = 5,  /* Virtual object (zero runtime storage; aux = virt_id) */
} KTType;

typedef enum {
    IR_NOP = 0,

    /* Constants */
    IR_CONST_OBJ,        /* aux = (uint64_t)PyObject* (immortal or trace-pinned) */
    IR_CONST_INT,        /* aux = (uint64_t)(int64_t)val */
    IR_CONST_BOOL,       /* aux = 0 or 1 */
    IR_CONST_PTR,        /* aux = (uint64_t)void* */

    /* Root frame / Bridge entry I/O */
    IR_LOAD_ROOT_SLOT,   /* loads PyObject* from root->localsplus[aux] (masks tag) */
    IR_LOAD_ROOT_TAGINT, /* loads int64_t from tagged int in root->localsplus[aux] */
    IR_LOAD_EXIT_VAL,    /* bridge entry: loads int64_t/PyObject* from exit_vals[aux] */
    IR_STORE_ROOT_SLOT,  /* a = val (T_OBJ), aux = slot index */
    IR_STORE_ROOT_TAGINT,/* a = val (T_INT), aux = slot index (stores PyStackRef_TagInt) */

    /* Guards (each carries guard_id in g_idx; b/aux = expected value) */
    IR_GUARD_TYPE,           /* a = obj, aux = (uint64_t)PyTypeObject* */
    IR_GUARD_TYPE_VER,       /* a = obj (or NULL if aux2=tp), aux = tp_version_tag; check tp->tp_version_tag */
    IR_GUARD_OBJ_EQ,         /* a = obj, aux = (uint64_t)PyObject* */
    IR_GUARD_OBJ_NE,         /* a = obj, aux = (uint64_t)PyObject* */
    IR_GUARD_TRUE,           /* a = bool/int (must be != 0) */
    IR_GUARD_FALSE,          /* a = bool/int (must be == 0) */
    IR_GUARD_INLINE_VALID,   /* a = obj: checks managed_dict==NULL && inline_values->valid */
    IR_GUARD_DICT_KEYS_VER,  /* a = dict: checks ma_values==NULL && ma_keys->dk_version == aux */
    IR_GUARD_GLOBAL_EPOCH,   /* checks kt_global_dict_epoch == aux (via PyDict_Watch) */
    IR_GUARD_DICT_SAME_KEYS, /* a = dict: checks ma_keys == (void*)aux */
    IR_GUARD_FUNC_VER,       /* a = func: checks func_version == aux */
    IR_GUARD_FUNC_CODE,      /* a = func: checks func_code == (PyCodeObject*)aux */
    IR_GUARD_EVAL_BREAKER,   /* polls tstate->eval_breaker == 0 */
    IR_GUARD_IS_TAGINT,      /* a = raw inline word: must have low 2 bits == 3 */
    IR_GUARD_NOT_TAGINT,     /* a = raw inline word: must have low 2 bits == 0 && != NULL */
    IR_GUARD_LIST_LEN_GT,    /* a = list, b = idx (int64): checks 0 <= idx < ob_size */
    IR_GUARD_INT_LT,         /* a = i64, b = i64: exits if !(a < b) */
    IR_GUARD_INT_GE,         /* a = i64, b = i64: exits if !(a >= b) */
    IR_GUARD_INT_EQ,         /* a = i64, b = i64: exits if !(a == b) */
    IR_GUARD_INT_NE,         /* a = i64, b = i64: exits if !(a != b) */

    /* Boxing / Unboxing */
    IR_UNBOX_INT,            /* a = PyObject* (checks PyLong_Type + compact 1-digit) -> T_INT */
    IR_UNBOX_TAGINT,         /* a = raw tagged word (from inline slot) -> T_INT (sar 2) */
    IR_BOX_INT,              /* a = T_INT -> T_OBJ (small-int table or PyLong_FromLongLong) */
    IR_TAG_INT,              /* a = T_INT -> raw tagged word ((v<<2)|3) for inline slot */
    IR_BOOL_TO_OBJ,          /* a = T_BOOL -> Py_True / Py_False */
    IR_OBJ_IS_TRUTHY,        /* a = T_OBJ -> T_BOOL (fast bool/None/int/str/list check) */

    /* Unboxed int64 arithmetic & comparisons */
    IR_ADD_I64,              /* a + b (with overflow guard) */
    IR_SUB_I64,              /* a - b (with overflow guard) */
    IR_MUL_I64,              /* a * b (with overflow guard) */
    IR_FLOORDIV_I64,         /* a // b (b > 0 fast path; b == 2 -> sar 1) */
    IR_BITAND_I64,           /* a & b */
    IR_BITXOR_I64,           /* a ^ b */
    IR_BITOR_I64,            /* a | b */
    IR_LSHIFT_I64,           /* a << b */
    IR_RSHIFT_I64,           /* a >> b */
    IR_NEG_I64,              /* -a */
    IR_CMP_EQ_I64,
    IR_CMP_NE_I64,
    IR_CMP_LT_I64,
    IR_CMP_LE_I64,
    IR_CMP_GT_I64,
    IR_CMP_GE_I64,
    IR_CMP_IS,               /* a == b (pointer equality) -> T_BOOL */
    IR_CMP_IS_NOT,           /* a != b -> T_BOOL */
    IR_NOT_BOOL,             /* !a -> T_BOOL */

    /* IR-transparent object / container operations */
    IR_LOAD_INLINE_RAW,      /* a = obj, aux = byte_offset -> raw word (obj or tagged int) */
    IR_LOAD_INLINE_OBJ,      /* a = obj, aux = byte_offset -> T_OBJ (checks !=NULL, untags? no, guards not-tagint) */
    IR_LOAD_INLINE_INT,      /* a = obj, aux = byte_offset -> T_INT (handles BOTH tagged int AND PyLongObject!) */
    IR_STORE_INLINE_OBJ,     /* a = obj, b = val (T_OBJ), aux = byte_offset */
    IR_STORE_INLINE_INT,     /* a = obj, b = val (T_INT), aux = byte_offset (stores tagged int! zero alloc!) */

    IR_LOAD_CELL,            /* a = PyCellObject* -> T_OBJ (ob_ref, checks != NULL) */
    IR_LOAD_CLOSURE_CELL,    /* a = PyFunctionObject*, aux = freevar idx -> T_OBJ (PyCellObject*) */

    /* Direct dict Unicode-entry slot access (after IR_GUARD_DICT_KEYS_VER) */
    IR_LOAD_DICT_SLOT,       /* a = dict, aux = byte offset from dk_entries (me_value) -> T_OBJ */
    IR_STORE_DICT_SLOT,      /* a = dict, b = val (T_OBJ), aux = byte offset from dk_entries */
    IR_STORE_DICT_SLOT_INT,  /* a = dict, b = val (T_INT), aux = byte offset from dk_entries */
    IR_DICT_LOOKUP_STR,      /* a = dict, b = str_key -> T_OBJ (NULL guard) */
    IR_DICT_CONTAINS_STR,    /* a = dict, b = str_key -> T_BOOL */
    IR_DICT_SET_STR,         /* a = dict, b = str_key, aux = val_ref (T_OBJ) -> T_VOID */
    IR_DICT_SET_STR_INT,     /* a = dict, b = str_key, aux = val_ref (T_INT) -> T_VOID */

    /* List / Tuple / Range / Enumerate operations */
    IR_LIST_LEN,             /* a = list -> T_INT (ob_size) */
    IR_LIST_GET,             /* a = list, b = idx (T_INT) -> T_OBJ (bounds guarded) */
    IR_LIST_SET,             /* a = list, b = idx (T_INT), aux = val_ref (T_OBJ) */
    IR_LIST_SET_INT,         /* a = list, b = idx (T_INT), aux = val_ref (T_INT) */
    IR_LIST_APPEND,          /* a = list, b = val (T_OBJ) -> T_VOID */
    IR_SETITEM_OBJ,          /* a = cont, b = key (T_OBJ), aux = val_ref (T_OBJ) -> T_VOID */
    IR_TUPLE_GET,            /* a = tuple, aux = idx -> T_OBJ */

    /* Enumerate + RangeIter fast inline step (mutates existing enum/rangeiter in-place) */
    IR_ENUM_STEP_RANGE,      /* a = enumobject* -> advances en_index & rangeiter, guards not done; sets enum_i & enum_item */
    IR_ENUM_STEP_LIST,       /* a = enumobject* -> advances en_index & listiter, guards not done; sets enum_i & enum_item */
    IR_ENUM_GET_IDX,         /* a = IR_ENUM_STEP_* ref -> T_INT */
    IR_ENUM_GET_VAL,         /* a = IR_ENUM_STEP_* ref -> T_INT or T_OBJ */
    IR_RANGE_GET_START,      /* a = rangeobject* -> T_INT */
    IR_RANGE_GET_STOP,       /* a = rangeobject* -> T_INT */
    IR_RANGE_GET_STEP,       /* a = rangeobject* -> T_INT */

    /* String / Builtin fast helpers (IR-transparent) */
    IR_STR_FROM_INT,         /* a = T_INT -> T_OBJ (new ref or immortal cached str!) */
    IR_STR_REPLACE_1,        /* a = str (T_OBJ), b = old_char (int), aux = new_str (PyObject*) -> T_OBJ */
    IR_STR_JOIN_LIST,        /* a = sep (T_OBJ), b = list (T_OBJ) -> T_OBJ */
    IR_MARK_SAFE_STR,        /* a = str (T_OBJ), aux = SafeString type -> T_OBJ */
    IR_NEW_EMPTY_LIST,       /* -> T_OBJ (new empty list) */

    /* Generic C helper fallback (1..4 args, keeps trace alive across rare C calls!) */
    IR_CALL_HELPER_1,        /* a = arg0, aux = fn_ptr (PyObject*(*)(PyObject*)) */
    IR_CALL_HELPER_2,        /* a = arg0, b = arg1, aux = fn_ptr */
    IR_CALL_OBJ_1,           /* a = callable, b = arg0 -> T_OBJ (vectorcall 1 arg) */
    IR_CALL_OBJ_2,           /* a = callable, b = arg0, aux = arg1_ref -> T_OBJ */
    IR_CALL_METHOD_1,        /* a = descr/func, b = self, aux = arg0_ref -> T_OBJ */

    /* Virtual objects (zero machine code emitted!) */
    IR_VIRT_TUPLE2,          /* a = elem0, b = elem1 */
    IR_VIRT_EMPTY_LIST,      /* empty list that never escapes */

    /* Loop control */
    IR_LOOP_HEADER,          /* Marks start of loop body (after preamble) */
    IR_LOOP_BACK,            /* Jumps to loop header */

    IR_OP_COUNT
} KTIROp;

typedef struct {
    uint8_t  op;
    uint8_t  type;       /* KTType */
    uint8_t  flags;      /* bit 0: dead/eliminated, bit 1: hoisted to preamble, bit 2: owns_ref */
    int8_t   reg;        /* assigned x86-64 reg (0..15) or -1 if spilled/none */
    uint16_t a;          /* operand 1 IR ref (or KT_REF_NONE) */
    uint16_t b;          /* operand 2 IR ref (or KT_REF_NONE) */
    int16_t  spill;      /* stack spill slot index (0..N) or -1 */
    int16_t  guard_idx;  /* index into trace->guards[], or -1 */
    uint64_t aux;        /* immediate / pointer / offset / third ref */
} KTIR;

#define KT_IR_DEAD     0x01
#define KT_IR_PREAMBLE 0x02
#define KT_IR_OWNED    0x04  /* result holds a strong ref that must be released on exit/overwrite */
#define KT_IR_NO_RC    0x08  /* store where both old & new values are proven immortal -> 1-inst mov */
#define KT_IR_OLD_IMM  0x10  /* store where old value is proven immortal (skip old rc) */
#define KT_IR_OLD_OBJ  0x20  /* store where old value is proven non-NULL non-tagint PyObject* */
#define KT_IR_VAL_IMM  0x40  /* store where new value is proven immortal (skip val rc) */

/* Snapshot value kind for mid-trace deoptimization */
typedef enum {
    KT_SV_NULL = 0,
    KT_SV_IR_OBJ,       /* IR ref holding PyObject* */
    KT_SV_IR_INT,       /* IR ref holding int64_t (needs boxing on deopt) */
    KT_SV_IR_TAGINT,    /* IR ref holding int64_t (needs PyStackRef_TagInt on deopt) */
    KT_SV_IR_BOOL,      /* IR ref holding 0/1 (needs Py_True/Py_False on deopt) */
    KT_SV_CONST_OBJ,    /* constant PyObject* in snap_consts */
    KT_SV_VIRT_TUPLE2,  /* virtual 2-tuple (val_a, val_b are IR refs or consts) */
    KT_SV_VIRT_LIST0,   /* virtual empty list */
    KT_SV_VIRT_RANGE,   /* virtual range(ref=start, ref2=stop) */
    KT_SV_VIRT_RANGEITER,/* virtual iter(range(ref=cur, ref2=stop)) */
    KT_SV_VIRT_REVLIST, /* virtual reversed(ref=list) at index ref2 */
    KT_SV_VIRT_LISTITER,/* virtual iter(ref=list) at index ref2 */
    KT_SV_VIRT_TUPLE0,  /* virtual empty tuple () */
    KT_SV_VIRT_DICT0,   /* virtual empty dict {} */
    KT_SV_VIRT_TUPLE1,  /* virtual 1-tuple (ref, subkind1) */
    KT_SV_VIRT_EMPTY_ITER, /* virtual empty iterator iter(()) */
    KT_SV_VIRT_CHAIN1,  /* virtual 1-item iter((ref,)) (subkind1=KT_SV_NULL if exhausted) */
    KT_SV_VIRT_GEN1,    /* virtual gen_func(iter((ref,))) (const_obj=gen_func, subkind1=KT_SV_NULL if empty/exhausted) */
} KTSnapValKind;

typedef struct {
    uint8_t  kind;
    uint8_t  slot;      /* local or stack slot index */
    uint16_t ref;       /* IR ref (or const index / virt elem 0) */
    uint16_t ref2;      /* virt elem 1 */
    uint8_t  subkind1;  /* KT_SV_* for virt elem 0 */
    uint8_t  subkind2;  /* KT_SV_* for virt elem 1 */
    PyObject *const_obj; /* for KT_SV_IR_BOOL, optional constant on real guard failure */
} KTSnapEntry;

typedef struct {
    PyCodeObject     *code;
    PyFunctionObject *func;
    uint16_t          func_ref;    /* IR ref for dynamic closure func, or KT_REF_NONE */
    int               pc;          /* bytecode offset (in code units) to resume at */
    int               return_off;  /* caller's return_offset if depth < top */
    uint16_t          nlocals;
    uint16_t          nstack;
    uint16_t          first_entry; /* index into trace->snap_entries[] */
    uint16_t          num_entries;
} KTSnapFrame;

typedef struct {
    uint8_t  nframes;
    uint16_t first_frame; /* index into trace->snap_frames[] */
} KTSnap;

typedef struct KTTrace KTTrace;

/* A value a guard's exit saves to exit_vals[], with what was proven about it there */
typedef struct {
    uint16_t      ref;           /* IR ref */
    uint8_t       inline_valid;
    PyTypeObject *type;
    PyObject     *obj;
} KTLive;

typedef struct {
    KTSnap    snap;
    uint32_t  exit_count;
    uint16_t  ir_idx;
    uint16_t  n_live;       /* live[0..n_live-1] are saved to exit_vals[0..n_live-1], */
    uint16_t  cap_live;     /* one per distinct IR ref, so n_live <= KT_MAX_IR */
    KTLive   *live;
    uint64_t  parent_global_epoch;
    PyTypeObject *parent_tp[16];
    uint32_t  parent_tp_ver[16];
    uint8_t   n_parent_tp;
    uint8_t   n_parent_heap;
    uint8_t   parent_heap_kind[32];
    uint16_t  parent_heap_obj_k[32];
    int16_t   parent_heap_off[32];
    int16_t   parent_heap_val_k[32];  /* live index, or -1 if const_obj */
    PyObject *parent_heap_const[32];
    uint8_t  *patch_addr;   /* address of 4-byte rel32 jump displacement in cold stub */
    uint8_t  *jcc_addrs[8]; /* direct guard jcc rel32 addresses to patch straight to bridge */
    uint8_t   n_jcc_addrs;
    uint8_t   jcc_overflow;
    KTTrace  *owner;        /* trace owning this guard */
    KTTrace  *bridge;       /* compiled side-exit bridge, or NULL */
} KTGuard;

/* Loop-carried root slot mapping (for root loop backedge) */
typedef struct {
    uint16_t slot;          /* index in root->localsplus */
    uint16_t entry_ref;     /* IR ref loaded at loop entry */
    uint16_t back_ref;      /* IR ref at loop backedge */
    uint8_t  type;          /* KT_T_OBJ or KT_T_INT (tagged) */
    uint8_t  is_tagint;     /* 1 if stored as PyStackRef_TagInt in frame */
} KTLoopPhi;

struct KTTrace {
    PyCodeObject *root_code;
    int           root_pc;
    int           root_stack_depth;
    int           is_bridge;
    int           root_n_slots;
    uint8_t       root_slot_kind[KT_MAX_SLOTS]; /* 0=NULL, 1=OBJ, 2=TAGINT */
    KTTrace      *root_trace;     /* self if root, else parent root trace */
    KTGuard      *parent_guard;   /* trigger guard if bridge, else NULL */
    int           bridge_depth;

    /* IR & optimization state */
    KTIR         *ir;
    int           n_ir;
    int           cap_ir;
    int           loop_header_ir; /* IR index where loop body starts */

    /* Root loop-carried phis */
    KTLoopPhi     phis[KT_MAX_SLOTS];
    int           n_phis;

    /* Guards & snapshots */
    KTGuard      *guards;
    int           n_guards;
    int           cap_guards;
    KTSnapFrame  *snap_frames;
    int           n_snap_frames;
    int           cap_snap_frames;
    KTSnapEntry  *snap_entries;
    int           n_snap_entries;
    int           cap_snap_entries;

    /* Pinned references kept alive while trace exists */
    PyObject    **pinned_objs;
    int           n_pinned;
    int           cap_pinned;

    /* Emitted x86-64 machine code */
    uint8_t      *code_start;
    uint8_t      *loop_entry;     /* loop body entry point (for backedge & bridges!) */
    size_t        code_size;
    int           n_spills;

    /* Entry function: returns failing KTGuard* (or NULL on error) */
    KTGuard *(*fn)(PyThreadState *tstate, _PyInterpreterFrame *root_frame, int64_t *exit_vals);

    /* Diagnostics */
    uint64_t      entries;
    uint64_t      exits;
};

/* Internal APIs across kt_record.c / kt_opt.c / kt_emit_x64.c */
KTTrace *kt_record_root(PyThreadState *tstate,
                        _PyInterpreterFrame **frame_p,
                        _Py_CODEUNIT **next_instr_p,
                        _PyStackRef **sp_p,
                        PyCodeObject *root_code,
                        int root_pc);

KTTrace *kt_record_bridge(PyThreadState *tstate,
                          _PyInterpreterFrame **frame_p,
                          _Py_CODEUNIT **next_instr_p,
                          _PyStackRef **sp_p,
                          KTGuard *trigger_guard);

int kt_optimize_trace(KTTrace *tr);
int  kt_emit_x64(KTTrace *tr);
void kt_patch_guard_bridge(KTGuard *g, KTTrace *bridge);
void kt_free_trace(KTTrace *tr);

/* Runtime JIT configuration (-X lucifer_jit=off|on|always, -X lucifer_stress=deopt[:N]) */
PyAPI_DATA(uint16_t) lu_jit_threshold;
extern int      lu_jit_stress_deopt;
PyStatus _lu_jit_init_config(const PyConfig *config);

/* Global dict / type / function watcher epoch */
extern uint64_t kt_global_dict_epoch;
int kt_watch_dict(PyObject *dict);
int kt_watch_type(PyTypeObject *tp);
int kt_watch_funcs(void);

/* Runtime helpers called from emitted x86-64 code */
PyObject *kt_rt_box_int(int64_t v);
int       kt_rt_unbox_int(PyObject *obj, int64_t *out);
void      kt_rt_store_inline_obj(PyObject *owner, int byte_off, PyObject *val);
void      kt_rt_store_inline_int(PyObject *owner, int byte_off, int64_t val);
void      kt_rt_store_dict_slot(PyObject *dict, int entry_off, PyObject *val);
void      kt_rt_store_dict_slot_int(PyObject *dict, int entry_off, int64_t val);
int       kt_rt_dict_set_str(PyObject *dict, PyObject *key, PyObject *val);
int       kt_rt_dict_set_str_int(PyObject *dict, PyObject *key, int64_t val);
int       kt_rt_list_set(PyObject *list, int64_t idx, PyObject *val);
int       kt_rt_list_set_int(PyObject *list, int64_t idx, int64_t val);
int       kt_rt_list_append(PyObject *list, PyObject *val);
int       kt_rt_setitem_obj(PyObject *cont, PyObject *key, PyObject *val);
PyObject *kt_rt_str_from_int(int64_t v);
PyObject *kt_rt_str_replace_1(PyObject *s, int old_ch, PyObject *new_str);
PyObject *kt_rt_str_join_list(PyObject *sep, PyObject *list);
PyObject *kt_rt_mark_safe_str(PyObject *s, PyTypeObject *safe_tp);
PyObject *kt_rt_dict_lookup_str(PyObject *dict, PyObject *key);
int64_t   kt_rt_dict_contains_str(PyObject *dict, PyObject *key);
int       kt_rt_enum_step_range(PyObject *enum_obj, int64_t *out_idx, int64_t *out_val);
int       kt_rt_enum_step_list(PyObject *enum_obj, int64_t *out_idx, PyObject **out_val);
PyObject *kt_rt_call_obj_1(PyObject *callable, PyObject *a0);
PyObject *kt_rt_call_obj_2(PyObject *callable, PyObject *a0, PyObject *a1);
PyObject *kt_rt_call_method_1(PyObject *descr, PyObject *self, PyObject *a0);
int64_t   kt_rt_obj_is_truthy(PyObject *obj);
PyObject *kt_rt_new_empty_list(void);

#ifdef __cplusplus
}
#endif
#endif /* Py_KT_JIT_H */
