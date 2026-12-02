/*
 * Kill-Test 1: General Free-Threaded Trace & Side-Exit Bridge Recorder
 *
 * Steps through live CPython 3.15.2t bytecode execution one instruction at a
 * time, recording linear SSA IR + mid-trace deopt snapshots across Python
 * calls, descriptors, closures, virtual iterators, and IR-transparent builtins.
 */

#include "lu_jit.h"
#include "opcode.h"
#include "pycore_opcode_metadata.h"
#include "pycore_opcode_utils.h"
#include "pycore_dict.h"
#include "pycore_long.h"
#include "pycore_object.h"
#include "pycore_pystate.h"
#include "pycore_ceval.h"
#include "pycore_frame.h"
#include "pycore_function.h"
#include "pycore_range.h"
#include "pycore_intrinsics.h"
#include "pycore_unicodeobject.h"
#include <string.h>

/* Virtual value kinds tracked during recording */
enum {
    VK_NONE       = 0,
    VK_TUPLE2     = 1,  /* (va, vb) with subkinds vta, vtb */
    VK_EMPTY_LIST = 2,  /* [] */
    VK_RANGE      = 3,  /* range(start=va, stop=vb, step=vstep) */
    VK_REV_LIST   = 4,  /* reversed(list=va) at index vb */
    VK_LIST_ITER  = 5,  /* iter(list=va) at index vb (when oparg==0) */
    VK_LIST1      = 6,  /* [va] with element type vta */
    VK_TUPLE1     = 7,  /* (va,) with element type vta */
    VK_EMPTY_TUPLE= 8,  /* () */
    VK_EMPTY_DICT = 9,  /* {} */
    VK_TUPLE_ITER = 10, /* iter(tuple=const_obj) at step vstep */
    VK_RANGE_ITER = 11, /* iter(range(start=va, stop=vb)) (oparg==0) */
    VK_EMPTY_ITER = 12, /* empty iterator (e.g. {}.values() or iter(())) */
    VK_CHAIN1     = 13, /* 1-item virtual iterator (va, vta) at step vstep (0 or 1) */
    VK_GEN        = 14, /* virtual pure generator (const_obj=gen_func, va/vta=elem0, vstep=0/1) */
};

typedef struct {
    uint16_t  ref;       /* SSA IR ref, or KT_REF_NONE if NULL/virtual */
    uint8_t   type;      /* KTType */
    uint8_t   vkind;     /* VK_* */
    uint16_t  va, vb;    /* virtual sub-refs */
    uint8_t   vta, vtb;  /* sub-types for VK_TUPLE2 */
    int64_t   vstep;     /* step for VK_RANGE */
    int       is_tagint; /* 1 if this slot holds a CPython 3.15 tagged int */
    PyObject *const_obj; /* non-NULL if compile-time known constant */
    PyObject *velem0;    /* borrowed concrete elem0 for VK_CHAIN1 during recording */
} ShadowVal;

typedef struct {
    _PyInterpreterFrame *cf;
    PyCodeObject        *code;
    PyFunctionObject    *func;
    uint16_t             func_ref;   /* IR ref for dynamic closure func, or KT_REF_NONE */
    int                  pc;
    int                  return_off; /* caller return_offset for this frame */
    int                  nlocals;
    int                  sp;         /* operand stack depth */
    int                  discard_ret; /* 1 if caller discards RETURN_VALUE (e.g. __setitem__) */
    ShadowVal            slots[KT_MAX_SLOTS]; /* [0..nlocals-1] locals, [nlocals..] stack */
} ShadowFrame;

typedef struct {
    PyThreadState *tstate;
    KTTrace       *tr;
    ShadowFrame    frames[KT_MAX_FRAMES];
    int            depth; /* 0 = root */
    int            start_pc;
    PyCodeObject  *start_code;
    int            start_stack_depth;
    int            steps;
    int            root_dirty[KT_MAX_SLOTS]; /* which root slots changed */
    int            aborted;
    /* Exact pre-instruction snapshot of top frame (immune to post-pop guards) */
    int            snap_valid;
    int            snap_depth;
    int            snap_pc;
    int            snap_sp;
    ShadowVal      snap_slots[KT_MAX_SLOTS];
    /* Bridge: the IR ref loading each of the parent guard's exit values */
    uint16_t       live_map[KT_MAX_IR];
    /* Pure virtual generator stepping state (non-escaping <genexpr>) */
    int               vgen_active;
    int               vgen_depth;
    int               vgen_yielded;
    int               vgen_finished;
    _PyStackRef       vgen_val_cr;
    ShadowVal         vgen_val_sv;
    int               vgen_has_saved;
    int               vgen_saved_pc;
    int               vgen_saved_sp;
    int               vgen_saved_nlocals;
    PyCodeObject     *vgen_saved_code;
    PyFunctionObject *vgen_saved_func;
    ShadowVal         vgen_saved_slots[32];
    _PyStackRef       vgen_saved_crs[32];
    int               in_setitem_inline;
    int               setitem_depth;
} Recorder;

/* ---- IR & Pinning Helpers ---- */

static void
pin_obj(KTTrace *tr, PyObject *obj)
{
    if (!obj || _Py_IsImmortal(obj)) return;
    for (int i = 0; i < tr->n_pinned; i++) {
        if (tr->pinned_objs[i] == obj) return;
    }
    if (tr->n_pinned >= tr->cap_pinned) {
        int nc = tr->cap_pinned ? tr->cap_pinned * 2 : 32;
        PyObject **np = (PyObject **)PyMem_Realloc(tr->pinned_objs, (size_t)nc * sizeof(PyObject *));
        if (!np) return;
        tr->pinned_objs = np;
        tr->cap_pinned = nc;
    }
    tr->pinned_objs[tr->n_pinned++] = Py_NewRef(obj);
}

static uint16_t
emit_ir(Recorder *R, uint8_t op, uint8_t type, uint16_t a, uint16_t b, uint64_t aux, int guard_idx)
{
    KTTrace *tr = R->tr;
    if (tr->n_ir >= KT_MAX_IR - 4) {
        R->aborted = 1;
        return KT_REF_NONE;
    }
    if (tr->n_ir >= tr->cap_ir) {
        int nc = tr->cap_ir * 2;
        if (nc > KT_MAX_IR) nc = KT_MAX_IR;
        KTIR *np = (KTIR *)PyMem_Realloc(tr->ir, (size_t)nc * sizeof(KTIR));
        if (!np) { R->aborted = 1; return KT_REF_NONE; }
        tr->ir = np;
        tr->cap_ir = nc;
    }
    uint16_t idx = (uint16_t)tr->n_ir++;
    KTIR *ins = &tr->ir[idx];
    ins->op = op;
    ins->type = type;
    ins->flags = 0;
    ins->reg = -1;
    ins->a = a;
    ins->b = b;
    ins->spill = -1;
    ins->guard_idx = (int16_t)guard_idx;
    ins->aux = aux;
    return idx;
}

static uint16_t
emit_const_obj(Recorder *R, PyObject *obj)
{
    pin_obj(R->tr, obj);
    return emit_ir(R, IR_CONST_OBJ, KT_T_OBJ, KT_REF_NONE, KT_REF_NONE,
                   (uint64_t)(uintptr_t)obj, -1);
}

static uint16_t
emit_const_int(Recorder *R, int64_t v)
{
    return emit_ir(R, IR_CONST_INT, KT_T_INT, KT_REF_NONE, KT_REF_NONE, (uint64_t)v, -1);
}

static uint16_t
emit_const_bool(Recorder *R, int v)
{
    return emit_ir(R, IR_CONST_BOOL, KT_T_BOOL, KT_REF_NONE, KT_REF_NONE, (uint64_t)(v ? 1 : 0), -1);
}

static ShadowVal
sv_null(void)
{
    ShadowVal s;
    memset(&s, 0, sizeof(s));
    s.ref = KT_REF_NONE;
    return s;
}

static ShadowVal
sv_obj(uint16_t ref, PyObject *cobj)
{
    ShadowVal s = sv_null();
    s.ref = ref;
    s.type = KT_T_OBJ;
    s.const_obj = cobj;
    return s;
}

static ShadowVal
sv_int(uint16_t ref)
{
    ShadowVal s = sv_null();
    s.ref = ref;
    s.type = KT_T_INT;
    return s;
}

static ShadowVal
sv_tagint(uint16_t ref)
{
    ShadowVal s = sv_null();
    s.ref = ref;
    s.type = KT_T_INT;
    s.is_tagint = 1;
    return s;
}

static ShadowVal
sv_bool(uint16_t ref)
{
    ShadowVal s = sv_null();
    s.ref = ref;
    s.type = KT_T_BOOL;
    return s;
}

/* The instruction being recorded raised in its own operation (a call or a
 * __setitem__ that ran for real). Abort and keep the exception: the loop hook
 * hands it to the interpreter at this instruction, which unwinds from there
 * as if it had raised it, and never runs it a second time. A virtual
 * generator's frame is the recorder's own, so there the error is dropped. */
static int
rec_raised(Recorder *R)
{
    if (R->vgen_active) PyErr_Clear();
    R->aborted = 1;
    return -1;
}

/* ---- Snapshot Capture (Exact Pre-Instruction State for Mid-Trace Deopt) ---- */

static int
rec_make_guard(Recorder *R)
{
    KTTrace *tr = R->tr;
    if (tr->n_guards >= KT_MAX_GUARDS - 1) {
        R->aborted = 1;
        return -1;
    }
    if (tr->n_guards >= tr->cap_guards) {
        int nc = tr->cap_guards * 2;
        if (nc > KT_MAX_GUARDS) nc = KT_MAX_GUARDS;
        KTGuard *np = (KTGuard *)PyMem_Realloc(tr->guards, (size_t)nc * sizeof(KTGuard));
        if (!np) { R->aborted = 1; return -1; }
        tr->guards = np;
        tr->cap_guards = nc;
    }
    int gi = tr->n_guards++;
    int max_d = (R->vgen_active || R->in_setitem_inline) ? R->snap_depth : R->depth;
    KTGuard *g = &tr->guards[gi];
    memset(g, 0, sizeof(*g));
    g->owner = tr;
    g->snap.nframes = (uint8_t)(max_d + 1);
    g->snap.first_frame = (uint16_t)tr->n_snap_frames;

    for (int d = 0; d <= max_d; d++) {
        if (tr->n_snap_frames >= KT_MAX_GUARDS * 8) { R->aborted = 1; return -1; }
        if (tr->n_snap_frames >= tr->cap_snap_frames) {
            int nc = tr->cap_snap_frames * 2;
            if (nc > KT_MAX_GUARDS * 8) nc = KT_MAX_GUARDS * 8;
            KTSnapFrame *np = (KTSnapFrame *)PyMem_Realloc(tr->snap_frames, (size_t)nc * sizeof(KTSnapFrame));
            if (!np) { R->aborted = 1; return -1; }
            tr->snap_frames = np;
            tr->cap_snap_frames = nc;
        }
        ShadowFrame *f = &R->frames[d];
        int sf_idx = tr->n_snap_frames++;
        KTSnapFrame *sf = &tr->snap_frames[sf_idx];
        sf->code = f->code;
        /* A frame whose function is read at run time (func_ref) must not
         * keep that function alive: deoptimization takes it from func_ref. */
        sf->func = f->func_ref == KT_REF_NONE ? f->func : NULL;
        sf->func_ref = f->func_ref;
        pin_obj(tr, (PyObject *)f->code);
        pin_obj(tr, (PyObject *)sf->func);
        int use_pre = (R->snap_valid && d == R->snap_depth);
        sf->pc = use_pre ? R->snap_pc : f->pc;
        sf->return_off = f->return_off;
        sf->nlocals = (uint16_t)f->nlocals;
        sf->nstack = (uint16_t)(use_pre ? R->snap_sp : f->sp);
        sf->first_entry = (uint16_t)tr->n_snap_entries;
        sf->num_entries = 0;

        ShadowVal *src_slots = use_pre ? R->snap_slots : f->slots;
        int total = f->nlocals + sf->nstack;
        for (int s = 0; s < total && s < KT_MAX_SLOTS; s++) {
            ShadowVal *sv = &src_slots[s];
            if (sv->ref == KT_REF_NONE && sv->vkind == VK_NONE && sv->const_obj == NULL) {
                continue;
            }
            if (tr->n_snap_entries >= KT_MAX_SNAP_VALS) { R->aborted = 1; return -1; }
            if (tr->n_snap_entries >= tr->cap_snap_entries) {
                int nc = tr->cap_snap_entries * 2;
                if (nc > KT_MAX_SNAP_VALS) nc = KT_MAX_SNAP_VALS;
                KTSnapEntry *np = (KTSnapEntry *)PyMem_Realloc(tr->snap_entries, (size_t)nc * sizeof(KTSnapEntry));
                if (!np) { R->aborted = 1; return -1; }
                tr->snap_entries = np;
                tr->cap_snap_entries = nc;
            }
            KTSnapEntry *e = &tr->snap_entries[tr->n_snap_entries++];
            memset(e, 0, sizeof(*e));
            e->slot = (uint8_t)s;
            if (sv->vkind == VK_TUPLE2) {
                e->kind = KT_SV_VIRT_TUPLE2;
                e->ref = sv->va;
                e->ref2 = sv->vb;
                e->subkind1 = (sv->vta == KT_T_INT) ? KT_SV_IR_INT : KT_SV_IR_OBJ;
                e->subkind2 = (sv->vtb == KT_T_INT) ? KT_SV_IR_INT : KT_SV_IR_OBJ;
            } else if (sv->vkind == VK_EMPTY_LIST) {
                e->kind = KT_SV_VIRT_LIST0;
            } else if (sv->vkind == VK_RANGE) {
                e->kind = KT_SV_VIRT_RANGE;
                e->ref = sv->va;
                e->ref2 = sv->vb;
            } else if (sv->vkind == VK_RANGE_ITER) {
                e->kind = KT_SV_VIRT_RANGEITER;
                e->ref = sv->va;
                e->ref2 = sv->vb;
            } else if (sv->vkind == VK_TUPLE_ITER) {
                e->kind = KT_SV_VIRT_LISTITER;
                e->ref = emit_const_obj(R, sv->const_obj);
                e->ref2 = emit_const_int(R, sv->vstep);
            } else if (sv->vkind == VK_REV_LIST) {
                e->kind = KT_SV_VIRT_REVLIST;
                e->ref = sv->va;
                e->ref2 = sv->vb;
            } else if (sv->vkind == VK_LIST_ITER) {
                e->kind = KT_SV_VIRT_LISTITER;
                e->ref = sv->va;
                e->ref2 = sv->vb;
            } else if (sv->vkind == VK_EMPTY_TUPLE) {
                e->kind = KT_SV_VIRT_TUPLE0;
            } else if (sv->vkind == VK_EMPTY_DICT) {
                e->kind = KT_SV_VIRT_DICT0;
            } else if (sv->vkind == VK_TUPLE1 || sv->vkind == VK_LIST1) {
                e->kind = KT_SV_VIRT_TUPLE1;
                e->ref = sv->va;
                e->subkind1 = (sv->vta == KT_T_INT) ? KT_SV_IR_INT : KT_SV_IR_OBJ;
            } else if (sv->vkind == VK_EMPTY_ITER) {
                e->kind = KT_SV_VIRT_EMPTY_ITER;
            } else if (sv->vkind == VK_CHAIN1) {
                e->kind = KT_SV_VIRT_CHAIN1;
                if (sv->vstep == 0 && sv->va != KT_REF_NONE) {
                    e->ref = sv->va;
                    e->subkind1 = (sv->vta == KT_T_INT) ? KT_SV_IR_INT : KT_SV_IR_OBJ;
                } else {
                    e->ref = KT_REF_NONE;
                    e->subkind1 = KT_SV_NULL;
                }
            } else if (sv->vkind == VK_GEN) {
                e->kind = KT_SV_VIRT_GEN1;
                e->const_obj = sv->const_obj;
                pin_obj(tr, sv->const_obj);
                if (sv->vstep == 0 && sv->va != KT_REF_NONE) {
                    e->ref = sv->va;
                    e->subkind1 = (sv->vta == KT_T_INT) ? KT_SV_IR_INT : KT_SV_IR_OBJ;
                } else {
                    e->ref = KT_REF_NONE;
                    e->subkind1 = KT_SV_NULL;
                }
            } else if (sv->const_obj != NULL && sv->type == KT_T_OBJ) {
                e->kind = KT_SV_CONST_OBJ;
                e->const_obj = sv->const_obj;
                pin_obj(tr, sv->const_obj);
            } else if (sv->type == KT_T_INT) {
                e->kind = sv->is_tagint ? KT_SV_IR_TAGINT : KT_SV_IR_INT;
                e->ref = sv->ref;
            } else if (sv->type == KT_T_BOOL) {
                e->kind = KT_SV_IR_BOOL;
                e->ref = sv->ref;
            } else {
                e->kind = KT_SV_IR_OBJ;
                e->ref = sv->ref;
            }
            tr->snap_frames[sf_idx].num_entries++;
        }
    }
    return gi;
}

/* Emit an instruction that exits to the interpreter when its check fails */
static uint16_t
emit_checked(Recorder *R, uint8_t op, uint8_t type, uint16_t a, uint16_t b, uint64_t aux)
{
    int gi = rec_make_guard(R);
    if (gi < 0) return KT_REF_NONE;
    uint16_t ir = emit_ir(R, op, type, a, b, aux, gi);
    if (ir != KT_REF_NONE) R->tr->guards[gi].ir_idx = ir;
    return ir;
}

static uint16_t
emit_guard(Recorder *R, uint8_t op, uint16_t a, uint16_t b, uint64_t aux)
{
    return emit_checked(R, op, KT_T_VOID, a, b, aux);
}

static void
emit_type_ver_guard(Recorder *R, uint16_t obj_ref, PyTypeObject *tp)
{
    if (!tp) return;
    unsigned int saved_ver = FT_ATOMIC_LOAD_UINT_RELAXED(tp->tp_version_tag);
    if (kt_watch_type(tp)) {
        uint64_t ep = __atomic_load_n(&kt_global_dict_epoch, __ATOMIC_ACQUIRE);
        if (saved_ver == 0 || FT_ATOMIC_LOAD_UINT_RELAXED(tp->tp_version_tag) == saved_ver) {
            emit_guard(R, IR_GUARD_GLOBAL_EPOCH, KT_REF_NONE, KT_REF_NONE, ep);
            return;
        }
        R->aborted = 1;
        return;
    }
    if (saved_ver != 0) {
        if (obj_ref != KT_REF_NONE) {
            emit_guard(R, IR_GUARD_TYPE_VER, obj_ref, KT_REF_NONE, saved_ver);
        } else {
            emit_guard(R, IR_GUARD_TYPE_VER, KT_REF_NONE, emit_const_obj(R, (PyObject *)tp), saved_ver);
        }
    }
}

static void
emit_func_ver_guard(Recorder *R, PyFunctionObject *fn)
{
    if (!fn) return;
    uint32_t saved_ver = fn->func_version;
    if (kt_watch_funcs()) {
        uint64_t ep = __atomic_load_n(&kt_global_dict_epoch, __ATOMIC_ACQUIRE);
        if (fn->func_version == saved_ver) {
            emit_guard(R, IR_GUARD_GLOBAL_EPOCH, KT_REF_NONE, KT_REF_NONE, ep);
            return;
        }
        R->aborted = 1;
        return;
    }
    if (saved_ver != 0) {
        uint16_t fnc = emit_const_obj(R, (PyObject *)fn);
        emit_guard(R, IR_GUARD_FUNC_VER, fnc, KT_REF_NONE, saved_ver);
    }
}

/* Guard a function the trace does not hold. Its address may be reused by
 * another function once it is freed, so guard what the inlined body depends
 * on: its type, code object (pinned) and globals. The call then reads the
 * defaults, keyword defaults and closure from it at run time. */
static void
emit_func_shape_guard(Recorder *R, uint16_t fn_ref, PyFunctionObject *fn)
{
    emit_guard(R, IR_GUARD_TYPE, fn_ref, KT_REF_NONE, (uint64_t)(uintptr_t)&PyFunction_Type);
    pin_obj(R->tr, fn->func_code);
    uint16_t g_ref = emit_const_obj(R, fn->func_globals);
    emit_guard(R, IR_GUARD_FUNC_CODE, fn_ref, g_ref, (uint64_t)(uintptr_t)fn->func_code);
}

/* Convert ShadowVal to T_OBJ IR ref */
static uint16_t
ensure_obj(Recorder *R, ShadowVal *sv)
{
    if (sv->vkind == VK_EMPTY_LIST) {
        int gi = rec_make_guard(R);
        uint16_t r = emit_ir(R, IR_NEW_EMPTY_LIST, KT_T_OBJ, KT_REF_NONE, KT_REF_NONE, 0, gi);
        if (gi >= 0 && r != KT_REF_NONE) R->tr->guards[gi].ir_idx = r;
        sv->vkind = VK_NONE;
        sv->ref = r;
        sv->type = KT_T_OBJ;
        return r;
    }
    if (sv->type == KT_T_OBJ && sv->ref != KT_REF_NONE) return sv->ref;
    if (sv->const_obj != NULL) return emit_const_obj(R, sv->const_obj);
    if (sv->type == KT_T_INT) {
        int gi = rec_make_guard(R);
        uint16_t r = emit_ir(R, IR_BOX_INT, KT_T_OBJ, sv->ref, KT_REF_NONE, 0, gi);
        if (gi >= 0 && r != KT_REF_NONE) R->tr->guards[gi].ir_idx = r;
        return r;
    }
    if (sv->type == KT_T_BOOL) {
        return emit_ir(R, IR_BOOL_TO_OBJ, KT_T_OBJ, sv->ref, KT_REF_NONE, 0, -1);
    }
    R->aborted = 1;
    return KT_REF_NONE;
}

/* Convert ShadowVal to T_INT IR ref */
static uint16_t
ensure_int(Recorder *R, ShadowVal *sv, PyObject *concrete)
{
    if (sv->type == KT_T_INT && sv->ref != KT_REF_NONE) return sv->ref;
    if (sv->type == KT_T_BOOL && sv->ref != KT_REF_NONE) return sv->ref;
    if (concrete && PyLong_CheckExact(concrete)) {
        int64_t dummy = 0;
        if (!kt_rt_unbox_int(concrete, &dummy)) { R->aborted = 1; return KT_REF_NONE; }
        uint16_t oref = ensure_obj(R, sv);
        int gi = rec_make_guard(R);
        uint16_t r = emit_ir(R, IR_UNBOX_INT, KT_T_INT, oref, KT_REF_NONE, 0, gi);
        if (gi >= 0 && r != KT_REF_NONE) R->tr->guards[gi].ir_idx = r;
        return r;
    }
    R->aborted = 1;
    return KT_REF_NONE;
}

/* Convert ShadowVal to T_BOOL IR ref */
static uint16_t
ensure_bool(Recorder *R, ShadowVal *sv, PyObject *concrete)
{
    if (sv->type == KT_T_BOOL && sv->ref != KT_REF_NONE) return sv->ref;
    if (sv->type == KT_T_INT && sv->ref != KT_REF_NONE) {
        uint16_t z = emit_const_int(R, 0);
        return emit_ir(R, IR_CMP_NE_I64, KT_T_BOOL, sv->ref, z, 0, -1);
    }
    uint16_t oref = ensure_obj(R, sv);
    if (concrete == Py_True || concrete == Py_False) {
        emit_guard(R, IR_GUARD_TYPE, oref, KT_REF_NONE, (uint64_t)(uintptr_t)&PyBool_Type);
        uint16_t t = emit_const_obj(R, Py_True);
        return emit_ir(R, IR_CMP_IS, KT_T_BOOL, oref, t, 0, -1);
    }
    return emit_ir(R, IR_OBJ_IS_TRUTHY, KT_T_BOOL, oref, KT_REF_NONE, 0, -1);
}

/* ---- Concrete Stack Helpers ---- */

static inline _PyStackRef *cf_sp(ShadowFrame *f) {
    return f->cf->localsplus + f->nlocals + f->sp;
}
static inline PyObject *cf_peek(ShadowFrame *f, int back) {
    _PyStackRef r = cf_sp(f)[-back];
    if (PyStackRef_IsNull(r) || PyStackRef_IsTaggedInt(r)) return NULL;
    return PyStackRef_AsPyObjectBorrow(r);
}
static inline void sf_push(ShadowFrame *f, _PyStackRef cr, ShadowVal sv) {
    int idx = f->nlocals + f->sp;
    f->cf->localsplus[idx] = cr;
    f->slots[idx] = sv;
    f->sp++;
    f->cf->stackpointer = f->cf->localsplus + f->nlocals + f->sp;
}
static inline void sf_pop(ShadowFrame *f, _PyStackRef *cr_out, ShadowVal *sv_out) {
    f->sp--;
    int idx = f->nlocals + f->sp;
    if (cr_out) *cr_out = f->cf->localsplus[idx];
    else PyStackRef_XCLOSE(f->cf->localsplus[idx]);
    f->cf->localsplus[idx] = PyStackRef_NULL;
    if (sv_out) *sv_out = f->slots[idx];
    f->slots[idx] = sv_null();
    f->cf->stackpointer = f->cf->localsplus + f->nlocals + f->sp;
}

/* Push an inlined Python function call onto the recorder's frame stack */
static int
rec_enter_pyfunc(Recorder *R, PyFunctionObject *func, uint16_t func_ref, int has_self,
                 _PyStackRef self_cr, ShadowVal self_sv,
                 int nargs, _PyStackRef *arg_crs, ShadowVal *arg_svs,
                 PyObject *kwnames, int caller_next_pc, int return_off)
{
    if (R->depth + 1 >= KT_MAX_FRAMES) return 0;
    PyCodeObject *code = (PyCodeObject *)func->func_code;
    if ((code->co_flags & (CO_GENERATOR | CO_COROUTINE | CO_ASYNC_GENERATOR)) != 0) {
        return 0;
    }
    /* Don't inline functions containing SET_FUNCTION_ATTRIBUTE (complex nested closures/defaults) */
    {
        Py_ssize_t n_units = Py_SIZE(code);
        _Py_CODEUNIT *cbc = _PyCode_CODE(code);
        for (Py_ssize_t ci = 0; ci < n_units; ci++) {
            uint8_t op = _PyOpcode_Deopt[cbc[ci].op.code];
            if (op == SET_FUNCTION_ATTRIBUTE) return 0;
            ci += _PyOpcode_Caches[op];
        }
    }
    int has_varargs = (code->co_flags & CO_VARARGS) != 0;
    int has_varkw   = (code->co_flags & CO_VARKEYWORDS) != 0;
    int total_pos = nargs + has_self;
    int nkw = kwnames ? (int)PyTuple_GET_SIZE(kwnames) : 0;
    int npos_given = total_pos - nkw;
    int argcount = code->co_argcount;
    int kwonly = code->co_kwonlyargcount;
    int nparams = argcount + kwonly;
    if (code->co_nlocalsplus >= KT_MAX_SLOTS - 16) return 0;
    if (npos_given > argcount) {
        /* Support *args when 1 extra positional arg (e.g. @keep_lazy_text wrapper(*args, **kwargs)) */
        if (!(has_varargs && argcount == 0 && npos_given == 1 && nkw == 0)) {
            return 0;
        }
    }

    /* Prepare argument slots for callee */
    _PyStackRef param_cr[KT_MAX_SLOTS];
    ShadowVal   param_sv[KT_MAX_SLOTS];
    uint8_t     filled[KT_MAX_SLOTS];
    for (int i = 0; i < nparams + has_varargs + has_varkw; i++) {
        param_cr[i] = PyStackRef_NULL;
        param_sv[i] = sv_null();
        filled[i] = 0;
    }

    int pos_idx = 0;
    if (has_self) {
        param_cr[0] = self_cr;
        param_sv[0] = self_sv;
        filled[0] = 1;
        pos_idx = 1;
    }
    int extra_pos_idx = -1;
    for (int i = 0; i < nargs - nkw; i++) {
        if (pos_idx < argcount) {
            param_cr[pos_idx] = arg_crs[i];
            param_sv[pos_idx] = arg_svs[i];
            filled[pos_idx] = 1;
            pos_idx++;
        } else {
            extra_pos_idx = i;
        }
    }
    /* Map keyword args by name */
    for (int i = 0; i < nkw; i++) {
        PyObject *kname = PyTuple_GET_ITEM(kwnames, i);
        int found = -1;
        for (int p = 0; p < nparams; p++) {
            PyObject *pname = PyTuple_GET_ITEM(code->co_localsplusnames, p);
            if (pname == kname || PyUnicode_Compare(pname, kname) == 0) {
                found = p;
                break;
            }
        }
        if (found < 0 || filled[found]) return 0;
        param_cr[found] = arg_crs[(nargs - nkw) + i];
        param_sv[found] = arg_svs[(nargs - nkw) + i];
        filled[found] = 1;
    }
    /* Fill missing defaults: constants of a function the trace holds (its
     * version guard covers reassignment, a watch covers keyword defaults
     * changed in place), read at run time from any other (func_ref). */
    int ndef = func->func_defaults ? (int)PyTuple_GET_SIZE(func->func_defaults) : 0;
    int def_start = argcount - ndef;
    uint16_t defs_ref = KT_REF_NONE;
    for (int p = 0; p < argcount; p++) {
        if (!filled[p]) {
            if (p < def_start) return 0;
            PyObject *dv = PyTuple_GET_ITEM(func->func_defaults, p - def_start);
            param_cr[p] = PyStackRef_FromPyObjectNew(dv);
            if (func_ref == KT_REF_NONE) {
                param_sv[p] = sv_obj(emit_const_obj(R, dv), dv);
            } else {
                if (defs_ref == KT_REF_NONE) {
                    defs_ref = emit_checked(R, IR_LOAD_INLINE_OBJ, KT_T_OBJ, func_ref, KT_REF_NONE,
                                            offsetof(PyFunctionObject, func_defaults));
                    uint16_t len = emit_ir(R, IR_LIST_LEN, KT_T_INT, defs_ref, KT_REF_NONE, 0, -1);
                    emit_guard(R, IR_GUARD_INT_EQ, len, emit_const_int(R, ndef), 0);
                }
                param_sv[p] = sv_obj(emit_ir(R, IR_TUPLE_GET, KT_T_OBJ, defs_ref, KT_REF_NONE,
                                             (uint64_t)(p - def_start), -1), NULL);
            }
            filled[p] = 1;
        }
    }
    uint16_t kwdefs_ref = KT_REF_NONE;
    for (int p = argcount; p < nparams; p++) {
        if (!filled[p]) {
            if (!func->func_kwdefaults) return 0;
            PyObject *pname = PyTuple_GET_ITEM(code->co_localsplusnames, p);
            PyObject *dv = PyDict_GetItem(func->func_kwdefaults, pname);
            if (!dv) return 0;
            param_cr[p] = PyStackRef_FromPyObjectNew(dv);
            if (func_ref == KT_REF_NONE) {
                if (!kt_watch_dict(func->func_kwdefaults)) return 0;
                param_sv[p] = sv_obj(emit_const_obj(R, dv), dv);
            } else {
                if (kwdefs_ref == KT_REF_NONE) {
                    kwdefs_ref = emit_checked(R, IR_LOAD_INLINE_OBJ, KT_T_OBJ, func_ref, KT_REF_NONE,
                                              offsetof(PyFunctionObject, func_kwdefaults));
                }
                param_sv[p] = sv_obj(emit_checked(R, IR_DICT_LOOKUP_STR, KT_T_OBJ, kwdefs_ref,
                                                  emit_const_obj(R, pname), 0), NULL);
            }
            filled[p] = 1;
        }
    }

    /* Bind virtual *args and **kwargs slots if present */
    int extra_slot = nparams;
    if (has_varargs) {
        if (extra_pos_idx >= 0) {
            PyObject *tup = PyTuple_New(1);
            if (!tup) return 0;
            PyTuple_SET_ITEM(tup, 0, PyStackRef_AsPyObjectSteal(arg_crs[extra_pos_idx]));
            ShadowVal vsv = sv_null();
            vsv.type = KT_T_VIRT;
            vsv.vkind = VK_TUPLE1;
            vsv.va = (arg_svs[extra_pos_idx].type == KT_T_INT) ? arg_svs[extra_pos_idx].ref
                                                               : ensure_obj(R, &arg_svs[extra_pos_idx]);
            vsv.vta = (arg_svs[extra_pos_idx].type == KT_T_INT) ? KT_T_INT : KT_T_OBJ;
            param_cr[extra_slot] = PyStackRef_FromPyObjectSteal(tup);
            param_sv[extra_slot] = vsv;
        } else {
            PyObject *tup = PyTuple_New(0);
            ShadowVal vsv = sv_null();
            vsv.type = KT_T_VIRT;
            vsv.vkind = VK_EMPTY_TUPLE;
            param_cr[extra_slot] = PyStackRef_FromPyObjectSteal(tup);
            param_sv[extra_slot] = vsv;
        }
        extra_slot++;
    }
    if (has_varkw) {
        PyObject *d = PyDict_New();
        if (!d) return 0;
        ShadowVal vsv = sv_null();
        vsv.type = KT_T_VIRT;
        vsv.vkind = VK_EMPTY_DICT;
        param_cr[extra_slot] = PyStackRef_FromPyObjectSteal(d);
        param_sv[extra_slot] = vsv;
        extra_slot++;
    }

    /* Update caller frame's pc, return_offset, and stackpointer for Tier-1 return */
    ShadowFrame *caller = &R->frames[R->depth];
    caller->pc = caller_next_pc;
    caller->cf->instr_ptr = _PyFrame_GetBytecode(caller->cf) + caller_next_pc - return_off;
    caller->cf->return_offset = (uint16_t)return_off;
    caller->cf->stackpointer = caller->cf->localsplus + caller->nlocals + caller->sp;

    /* Push real CPython frame for recording */
    _PyStackRef fref = PyStackRef_FromPyObjectNew((PyObject *)func);
    _PyInterpreterFrame *nf;
    if (_PyThreadState_HasStackSpace(R->tstate, code->co_framesize)) {
        nf = _PyFrame_PushUnchecked(R->tstate, fref, 0, caller->cf);
    } else {
        nf = _PyThreadState_PushFrame(R->tstate, code->co_framesize);
        _PyFrame_Initialize(R->tstate, nf, fref, NULL, code, 0, caller->cf);
    }
    R->tstate->current_frame = nf;
    R->tstate->py_recursion_remaining--;

    R->depth++;
    ShadowFrame *callee = &R->frames[R->depth];
    memset(callee, 0, sizeof(*callee));
    callee->cf = nf;
    callee->code = code;
    callee->func = func;
    callee->func_ref = func_ref;
    callee->pc = 0;
    callee->return_off = return_off;
    callee->nlocals = code->co_nlocalsplus;
    callee->sp = 0;
    for (int i = 0; i < KT_MAX_SLOTS; i++) callee->slots[i] = sv_null();
    for (int i = 0; i < extra_slot; i++) {
        nf->localsplus[i] = param_cr[i];
        callee->slots[i] = param_sv[i];
    }
    nf->instr_ptr = _PyFrame_GetBytecode(nf);
    nf->stackpointer = nf->localsplus + callee->nlocals;
    return 1;
}

/* Helper: lookup dict unicode entry byte offset from ma_keys (requires combined unicode dict) */
static int
find_dict_unicode_value_offset(PyDictObject *mp, PyObject *key, uint32_t *ver_out)
{
    if (mp->ma_values != NULL) return -1;
    PyDictKeysObject *dk = mp->ma_keys;
    if (!DK_IS_UNICODE(dk)) return -1;
    uint32_t ver = _PyDict_GetKeysVersionForCurrentState(_PyInterpreterState_GET(), mp);
    if (ver == 0) return -1;
    Py_ssize_t ix = _PyDictKeys_StringLookup(dk, key);
    if (ix < 0) return -1;
    PyDictUnicodeEntry *entries = DK_UNICODE_ENTRIES(dk);
    int byte_off = (int)((char *)&entries[ix].me_value - (char *)dk);
    *ver_out = ver;
    return byte_off;
}

/* Helper: find inline attribute byte offset on a heap-type instance */
static int
find_inline_attr_offset(PyObject *owner, PyObject *name, int *valid_off_out)
{
    PyTypeObject *tp = Py_TYPE(owner);
    if (!(tp->tp_flags & Py_TPFLAGS_INLINE_VALUES)) return -1;
    if (_PyObject_GetManagedDict(owner) != NULL) return -1;
    PyDictValues *ivs = _PyObject_InlineValues(owner);
    if (!FT_ATOMIC_LOAD_UINT8(ivs->valid)) return -1;
    PyDictKeysObject *keys = ((PyHeapTypeObject *)tp)->ht_cached_keys;
    if (!keys) return -1;
    Py_ssize_t ix = _PyDictKeys_StringLookupSplit(keys, name);
    if (ix < 0) return -1;
    *valid_off_out = (int)((char *)&ivs->valid - (char *)owner);
    return (int)((char *)&ivs->values[ix] - (char *)owner);
}

/* ---- Pure Virtual Generator & Simple __setitem__ Helpers ---- */

static int rec_step(Recorder *R);

static void
cleanup_vgen(Recorder *R)
{
    if (R->vgen_has_saved) {
        for (int s = 0; s < 32; s++) {
            PyStackRef_XCLOSE(R->vgen_saved_crs[s]);
            R->vgen_saved_crs[s] = PyStackRef_NULL;
        }
        R->vgen_has_saved = 0;
    }
}

/* Step saved pure virtual generator once.
 * Returns: 1 if yielded (*out_cr, *out_sv populated), 0 if finished, -1 on abort. */
static int
vgen_step_once(Recorder *R, ShadowFrame *caller_f, _PyStackRef *out_cr, ShadowVal *out_sv)
{
    if (R->vgen_active || !R->vgen_has_saved) { R->aborted = 1; return -1; }
    if (R->depth + 1 >= KT_MAX_FRAMES ||
        R->vgen_saved_nlocals + R->vgen_saved_sp >= 32) {
        R->aborted = 1;
        return -1;
    }
    _PyStackRef gfref = PyStackRef_FromPyObjectNew((PyObject *)R->vgen_saved_func);
    _PyInterpreterFrame *nf;
    if (_PyThreadState_HasStackSpace(R->tstate, R->vgen_saved_code->co_framesize)) {
        nf = _PyFrame_PushUnchecked(R->tstate, gfref, 0, caller_f->cf);
    } else {
        nf = _PyThreadState_PushFrame(R->tstate, R->vgen_saved_code->co_framesize);
        _PyFrame_Initialize(R->tstate, nf, gfref, NULL, R->vgen_saved_code, 0, caller_f->cf);
    }
    R->tstate->current_frame = nf;
    R->tstate->py_recursion_remaining--;
    R->depth++;
    ShadowFrame *gf = &R->frames[R->depth];
    memset(gf, 0, sizeof(*gf));
    gf->cf = nf;
    gf->code = R->vgen_saved_code;
    gf->func = R->vgen_saved_func;
    gf->func_ref = KT_REF_NONE;
    gf->pc = R->vgen_saved_pc;
    gf->nlocals = R->vgen_saved_nlocals;
    gf->sp = R->vgen_saved_sp;
    for (int s = 0; s < KT_MAX_SLOTS; s++) gf->slots[s] = sv_null();
    int saved_tot = gf->nlocals + gf->sp;
    for (int s = 0; s < saved_tot && s < 32; s++) {
        nf->localsplus[s] = R->vgen_saved_crs[s];
        R->vgen_saved_crs[s] = PyStackRef_NULL;
        gf->slots[s] = R->vgen_saved_slots[s];
    }
    nf->instr_ptr = _PyFrame_GetBytecode(nf) + gf->pc;
    nf->stackpointer = nf->localsplus + gf->nlocals + gf->sp;
    /* Push None onto generator stack matching CPython _FOR_ITER_GEN_FRAME / SEND */
    sf_push(gf, PyStackRef_None, sv_obj(emit_const_obj(R, Py_None), Py_None));

    R->vgen_active = 1;
    R->vgen_depth = R->depth;
    R->vgen_yielded = 0;
    R->vgen_finished = 0;
    R->vgen_val_cr = PyStackRef_NULL;
    R->vgen_val_sv = sv_null();

    int vrc = 0;
    while (!R->aborted) {
        vrc = rec_step(R);
        if (vrc != 0) break;
    }

    if (!R->aborted && vrc == 3 && R->vgen_yielded) {
        int new_tot = gf->nlocals + gf->sp;
        if (new_tot > 32) {
            R->aborted = 1;
        } else {
            R->vgen_saved_pc = gf->pc;
            R->vgen_saved_sp = gf->sp;
            for (int s = 0; s < new_tot; s++) {
                R->vgen_saved_crs[s] = nf->localsplus[s];
                nf->localsplus[s] = PyStackRef_NULL;
                R->vgen_saved_slots[s] = gf->slots[s];
            }
        }
    }
    /* Always pop temporary generator frame cleanly! */
    R->vgen_active = 0;
    R->tstate->current_frame = caller_f->cf;
    _PyEval_FrameClearAndPop(R->tstate, nf);
    R->tstate->py_recursion_remaining++;
    R->depth--;

    if (R->aborted) {
        PyStackRef_XCLOSE(R->vgen_val_cr);
        R->vgen_val_cr = PyStackRef_NULL;
        return -1;
    }
    if (vrc == 3 && R->vgen_yielded) {
        *out_cr = R->vgen_val_cr;
        *out_sv = R->vgen_val_sv;
        R->vgen_val_cr = PyStackRef_NULL;
        R->vgen_val_sv = sv_null();
        return 1;
    }
    if (vrc == 4 && R->vgen_finished) {
        cleanup_vgen(R);
        return 0;
    }
    PyStackRef_XCLOSE(R->vgen_val_cr);
    R->vgen_val_cr = PyStackRef_NULL;
    R->aborted = 1;
    return -1;
}

/* Verify a __setitem__ code object performs only pure loads/indexing followed by ONE
 * final STORE_SUBSCR + LOAD_CONST + RETURN_VALUE (zero mutations before the store!). */
static int
is_simple_setitem_code(PyCodeObject *code)
{
    if (!code || code->co_argcount != 3 || code->co_kwonlyargcount != 0 ||
        (code->co_flags & (CO_VARARGS | CO_VARKEYWORDS | CO_GENERATOR | CO_COROUTINE | CO_ASYNC_GENERATOR))) {
        return 0;
    }
    Py_ssize_t n_units = Py_SIZE(code);
    if (n_units > 64) return 0;
    _Py_CODEUNIT *bc = _PyCode_CODE(code);
    int stage = 0; /* 0 = before STORE_SUBSCR, 1 = saw STORE_SUBSCR, 2 = saw LOAD_CONST, 3 = saw RETURN_VALUE */
    for (Py_ssize_t i = 0; i < n_units; i++) {
        uint8_t op = _PyOpcode_Deopt[bc[i].op.code];
        if (stage == 0) {
            if (op == STORE_SUBSCR) {
                stage = 1;
            } else {
                switch (op) {
                    case RESUME: case NOP: case NOT_TAKEN: case EXTENDED_ARG:
                    case LOAD_FAST: case LOAD_FAST_BORROW: case LOAD_FAST_CHECK:
                    case LOAD_FAST_LOAD_FAST: case LOAD_FAST_BORROW_LOAD_FAST_BORROW:
                    case LOAD_CONST: case LOAD_SMALL_INT: case LOAD_COMMON_CONSTANT:
                    case LOAD_ATTR: case BINARY_OP: case COPY: case SWAP:
                        break;
                    default:
                        return 0;
                }
            }
        } else if (stage == 1) {
            if (op == LOAD_CONST || op == LOAD_COMMON_CONSTANT) stage = 2;
            else if (op != NOP && op != NOT_TAKEN) return 0;
        } else if (stage == 2) {
            if (op == RETURN_VALUE) stage = 3;
            else if (op != NOP && op != NOT_TAKEN) return 0;
        } else {
            return 0;
        }
        i += _PyOpcode_Caches[op];
    }
    return stage == 3;
}

/* ---- Single Bytecode Recording Step ---- */

static int
rec_step(Recorder *R)
{
    ShadowFrame *f = &R->frames[R->depth];
    _Py_CODEUNIT *bc = _PyFrame_GetBytecode(f->cf);
    int pc = f->pc;
    uint8_t raw_op = bc[pc].op.code;
    int oparg = bc[pc].op.arg;
    int instr_pc = pc;

    while (raw_op == EXTENDED_ARG) {
        pc++;
        raw_op = bc[pc].op.code;
        oparg = (oparg << 8) | bc[pc].op.arg;
    }

    uint8_t base_op = _PyOpcode_Deopt[raw_op];
    int next_pc = pc + 1 + _PyOpcode_Caches[base_op];
    f->cf->instr_ptr = bc + instr_pc;

    /* Check for loop closing BEFORE executing next instruction if we've stepped > 0 */
    if (R->steps > 0 && R->depth == 0 && f->code == R->start_code &&
        instr_pc == R->start_pc && f->sp == R->start_stack_depth) {
        /* Write back any modified root slots */
        int total = f->nlocals + f->sp;
        for (int s = 0; s < total && s < KT_MAX_SLOTS; s++) {
            if (!R->root_dirty[s]) continue;
            ShadowVal *sv = &f->slots[s];
            if (sv->is_tagint && sv->type == KT_T_INT) {
                emit_ir(R, IR_STORE_ROOT_TAGINT, KT_T_VOID, sv->ref, KT_REF_NONE, (uint64_t)s, -1);
            } else if (sv->ref != KT_REF_NONE || sv->const_obj != NULL) {
                uint16_t r = ensure_obj(R, sv);
                emit_ir(R, IR_STORE_ROOT_SLOT, KT_T_VOID, r, KT_REF_NONE, (uint64_t)s, -1);
            }
        }
        emit_ir(R, IR_LOOP_BACK, KT_T_VOID, KT_REF_NONE, KT_REF_NONE, 0, -1);
        return 2; /* CLOSED LOOP! */
    }

    if (R->steps >= 2000) {
        R->aborted = 1;
        return -1;
    }
    R->steps++;

    if (!R->vgen_active && !R->in_setitem_inline) {
        /* Capture exact pre-instruction top-frame state for any guards emitted by this opcode */
        R->snap_valid = 1;
        R->snap_depth = R->depth;
        R->snap_pc    = instr_pc;
        R->snap_sp    = f->sp;
        int pre_total = f->nlocals + f->sp;
        if (pre_total > KT_MAX_SLOTS) pre_total = KT_MAX_SLOTS;
        memcpy(R->snap_slots, f->slots, (size_t)pre_total * sizeof(ShadowVal));
    } else if (R->vgen_active) {
        /* Strict side-effect-free whitelist inside pure virtual generator */
        switch (base_op) {
            case RESUME: case NOP: case NOT_TAKEN: case POP_TOP: case PUSH_NULL:
            case COPY: case SWAP:
            case LOAD_FAST: case LOAD_FAST_BORROW: case LOAD_FAST_CHECK:
            case LOAD_FAST_LOAD_FAST: case LOAD_FAST_BORROW_LOAD_FAST_BORROW:
            case LOAD_FAST_AND_CLEAR:
            case STORE_FAST: case STORE_FAST_STORE_FAST: case STORE_FAST_LOAD_FAST:
            case LOAD_CONST: case LOAD_COMMON_CONSTANT: case LOAD_SMALL_INT:
            case LOAD_GLOBAL: case LOAD_DEREF:
            case GET_ITER: case FOR_ITER: case END_FOR: case POP_ITER:
            case IS_OP: case COMPARE_OP: case CONTAINS_OP:
            case TO_BOOL: case UNARY_NOT: case BINARY_OP:
            case POP_JUMP_IF_FALSE: case POP_JUMP_IF_TRUE:
            case POP_JUMP_IF_NONE: case POP_JUMP_IF_NOT_NONE:
            case JUMP_FORWARD: case JUMP_BACKWARD: case JUMP_BACKWARD_NO_INTERRUPT:
            case CALL: case RETURN_GENERATOR: case YIELD_VALUE: case RETURN_VALUE:
                break;
            default:
                R->aborted = 1;
                return -1;
        }
    }

    switch (base_op) {
        case RESUME:
        case NOP:
        case NOT_TAKEN:
            f->pc = next_pc;
            return 0;

        case COPY_FREE_VARS: {
            PyObject *closure = f->func->func_closure;
            int offset = f->code->co_nlocalsplus - oparg;
            for (int i = 0; i < oparg; i++) {
                PyObject *cell = PyTuple_GET_ITEM(closure, i);
                f->cf->localsplus[offset + i] = PyStackRef_FromPyObjectNew(cell);
                if (f->func_ref != KT_REF_NONE) {
                    uint16_t cref = emit_ir(R, IR_LOAD_CLOSURE_CELL, KT_T_OBJ, f->func_ref,
                                            KT_REF_NONE, (uint64_t)i, -1);
                    f->slots[offset + i] = sv_obj(cref, NULL);
                } else {
                    f->slots[offset + i] = sv_obj(emit_const_obj(R, cell), cell);
                }
            }
            f->pc = next_pc;
            return 0;
        }

        case LOAD_FAST:
        case LOAD_FAST_BORROW:
        case LOAD_FAST_CHECK: {
            _PyStackRef cr = PyStackRef_DUP(f->cf->localsplus[oparg]);
            ShadowVal sv = f->slots[oparg];
            if (PyStackRef_IsNull(cr)) { R->aborted = 1; return -1; }
            sf_push(f, cr, sv);
            f->pc = next_pc;
            return 0;
        }

        case LOAD_FAST_LOAD_FAST:
        case LOAD_FAST_BORROW_LOAD_FAST_BORROW: {
            int a1 = oparg >> 4, a2 = oparg & 15;
            _PyStackRef c1 = PyStackRef_DUP(f->cf->localsplus[a1]);
            _PyStackRef c2 = PyStackRef_DUP(f->cf->localsplus[a2]);
            sf_push(f, c1, f->slots[a1]);
            sf_push(f, c2, f->slots[a2]);
            f->pc = next_pc;
            return 0;
        }

        case LOAD_FAST_AND_CLEAR: {
            _PyStackRef cr = f->cf->localsplus[oparg];
            ShadowVal sv = f->slots[oparg];
            f->cf->localsplus[oparg] = PyStackRef_NULL;
            f->slots[oparg] = sv_null();
            if (R->depth == 0) R->root_dirty[oparg] = 1;
            sf_push(f, cr, sv);
            f->pc = next_pc;
            return 0;
        }

        case STORE_FAST: {
            _PyStackRef cr; ShadowVal sv;
            sf_pop(f, &cr, &sv);
            PyStackRef_XCLOSE(f->cf->localsplus[oparg]);
            f->cf->localsplus[oparg] = cr;
            f->slots[oparg] = sv;
            if (R->depth == 0) R->root_dirty[oparg] = 1;
            f->pc = next_pc;
            return 0;
        }

        case STORE_FAST_LOAD_FAST: {
            int a1 = oparg >> 4, a2 = oparg & 15;
            _PyStackRef cr; ShadowVal sv;
            sf_pop(f, &cr, &sv);
            PyStackRef_XCLOSE(f->cf->localsplus[a1]);
            f->cf->localsplus[a1] = cr;
            f->slots[a1] = sv;
            if (R->depth == 0) R->root_dirty[a1] = 1;
            sf_push(f, PyStackRef_DUP(f->cf->localsplus[a2]), f->slots[a2]);
            f->pc = next_pc;
            return 0;
        }

        case STORE_FAST_STORE_FAST: {
            int a1 = oparg >> 4, a2 = oparg & 15;
            _PyStackRef c1, c2; ShadowVal s1, s2;
            sf_pop(f, &c1, &s1);
            sf_pop(f, &c2, &s2);
            PyStackRef_XCLOSE(f->cf->localsplus[a1]);
            f->cf->localsplus[a1] = c1;
            f->slots[a1] = s1;
            PyStackRef_XCLOSE(f->cf->localsplus[a2]);
            f->cf->localsplus[a2] = c2;
            f->slots[a2] = s2;
            if (R->depth == 0) { R->root_dirty[a1] = 1; R->root_dirty[a2] = 1; }
            f->pc = next_pc;
            return 0;
        }

        case DELETE_FAST: {
            PyStackRef_XCLOSE(f->cf->localsplus[oparg]);
            f->cf->localsplus[oparg] = PyStackRef_NULL;
            f->slots[oparg] = sv_null();
            if (R->depth == 0) R->root_dirty[oparg] = 1;
            f->pc = next_pc;
            return 0;
        }

        case LOAD_CONST: {
            PyObject *c = PyTuple_GET_ITEM(f->code->co_consts, oparg);
            ShadowVal sv;
            if (PyLong_CheckExact(c)) {
                int64_t iv = 0;
                if (kt_rt_unbox_int(c, &iv)) {
                    sv = sv_int(emit_const_int(R, iv));
                    sv.const_obj = c;
                } else {
                    sv = sv_obj(emit_const_obj(R, c), c);
                }
            } else if (c == Py_True || c == Py_False) {
                sv = sv_bool(emit_const_bool(R, c == Py_True));
                sv.const_obj = c;
            } else {
                sv = sv_obj(emit_const_obj(R, c), c);
            }
            sf_push(f, PyStackRef_FromPyObjectNew(c), sv);
            f->pc = next_pc;
            return 0;
        }

        case LOAD_SMALL_INT: {
            PyObject *c = PyLong_FromLong(oparg);
            ShadowVal sv = sv_int(emit_const_int(R, oparg));
            sv.const_obj = c;
            sf_push(f, PyStackRef_FromPyObjectSteal(c), sv);
            f->pc = next_pc;
            return 0;
        }

        case LOAD_COMMON_CONSTANT: {
            PyObject *c = R->tstate->interp->common_consts[oparg];
            ShadowVal sv;
            if (c == Py_True || c == Py_False) {
                sv = sv_bool(emit_const_bool(R, c == Py_True));
                sv.const_obj = c;
            } else if (PyLong_CheckExact(c)) {
                int64_t iv = 0;
                if (kt_rt_unbox_int(c, &iv)) {
                    sv = sv_int(emit_const_int(R, iv));
                    sv.const_obj = c;
                } else {
                    sv = sv_obj(emit_const_obj(R, c), c);
                }
            } else {
                sv = sv_obj(emit_const_obj(R, c), c);
            }
            sf_push(f, PyStackRef_FromPyObjectNew(c), sv);
            f->pc = next_pc;
            return 0;
        }

        case PUSH_NULL:
            sf_push(f, PyStackRef_NULL, sv_null());
            f->pc = next_pc;
            return 0;

        case POP_TOP:
            sf_pop(f, NULL, NULL);
            f->pc = next_pc;
            return 0;

        case COPY: {
            int idx = f->nlocals + f->sp - oparg;
            sf_push(f, PyStackRef_DUP(f->cf->localsplus[idx]), f->slots[idx]);
            f->pc = next_pc;
            return 0;
        }

        case SWAP: {
            int top = f->nlocals + f->sp - 1;
            int oth = f->nlocals + f->sp - oparg;
            _PyStackRef tc = f->cf->localsplus[top];
            f->cf->localsplus[top] = f->cf->localsplus[oth];
            f->cf->localsplus[oth] = tc;
            ShadowVal ts = f->slots[top];
            f->slots[top] = f->slots[oth];
            f->slots[oth] = ts;
            f->pc = next_pc;
            return 0;
        }

        case LOAD_DEREF: {
            PyObject *cell = PyStackRef_AsPyObjectBorrow(f->cf->localsplus[oparg]);
            if (!PyCell_Check(cell)) { R->aborted = 1; return -1; }
            PyObject *val = PyCell_GET(cell);
            if (!val) { R->aborted = 1; return -1; }
            uint16_t cref = ensure_obj(R, &f->slots[oparg]);
            int gi = rec_make_guard(R);
            uint16_t r = emit_ir(R, IR_LOAD_CELL, KT_T_OBJ, cref, KT_REF_NONE, 0, gi);
            if (gi >= 0 && r != KT_REF_NONE) R->tr->guards[gi].ir_idx = r;
            /* If closure cell holds an existing root local (e.g. outer self), alias to it! */
            uint16_t out_r = r;
            if (R->depth > 0 && !R->vgen_active && !R->in_setitem_inline) {
                ShadowFrame *rf = &R->frames[0];
                int lim = rf->nlocals < 8 ? rf->nlocals : 8;
                for (int s = 0; s < lim; s++) {
                    _PyStackRef rcr = rf->cf->localsplus[s];
                    if (!PyStackRef_IsNull(rcr) && !PyStackRef_IsTaggedInt(rcr) &&
                        PyStackRef_AsPyObjectBorrow(rcr) == val &&
                        rf->slots[s].type == KT_T_OBJ && rf->slots[s].ref != KT_REF_NONE) {
                        emit_guard(R, IR_GUARD_INT_EQ, r, rf->slots[s].ref, 0);
                        out_r = rf->slots[s].ref;
                        break;
                    }
                }
            }
            sf_push(f, PyStackRef_FromPyObjectNew(val), sv_obj(out_r, NULL));
            f->pc = next_pc;
            return 0;
        }

        case LOAD_GLOBAL: {
            PyObject *name = PyTuple_GET_ITEM(f->code->co_names, oparg >> 1);
            PyDictObject *globals = (PyDictObject *)f->cf->f_globals;
            PyDictObject *builtins = (PyDictObject *)f->cf->f_builtins;
            PyObject *val = NULL;

            /* Fast path: CPython 3.15 lock-free PyDict_Watch global epoch guard!
             * Collapses ALL module/builtin LOAD_GLOBALs across the trace into ONE 3-inst check! */
            if (PyDict_CheckExact((PyObject *)globals) && kt_watch_dict((PyObject *)globals)) {
                uint64_t ep = __atomic_load_n(&kt_global_dict_epoch, __ATOMIC_ACQUIRE);
                val = PyDict_GetItem((PyObject *)globals, name);
                if (val != NULL) {
                    emit_guard(R, IR_GUARD_GLOBAL_EPOCH, KT_REF_NONE, KT_REF_NONE, ep);
                    ShadowVal sv;
                    if (val == Py_True || val == Py_False) {
                        sv = sv_bool(emit_const_bool(R, val == Py_True));
                        sv.const_obj = val;
                    } else if (PyLong_CheckExact(val)) {
                        int64_t iv = 0;
                        if (kt_rt_unbox_int(val, &iv)) {
                            sv = sv_int(emit_const_int(R, iv));
                            sv.const_obj = val;
                        } else {
                            sv = sv_obj(emit_const_obj(R, val), val);
                        }
                    } else {
                        sv = sv_obj(emit_const_obj(R, val), val);
                    }
                    sf_push(f, PyStackRef_FromPyObjectNew(val), sv);
                    if (oparg & 1) sf_push(f, PyStackRef_NULL, sv_null());
                    f->pc = next_pc;
                    return 0;
                }
                if (builtins && PyDict_CheckExact((PyObject *)builtins) &&
                    kt_watch_dict((PyObject *)builtins)) {
                    ep = __atomic_load_n(&kt_global_dict_epoch, __ATOMIC_ACQUIRE);
                    if (PyDict_GetItem((PyObject *)globals, name) == NULL) {
                        val = PyDict_GetItem((PyObject *)builtins, name);
                        if (val != NULL) {
                            emit_guard(R, IR_GUARD_GLOBAL_EPOCH, KT_REF_NONE, KT_REF_NONE, ep);
                            ShadowVal sv;
                            if (val == Py_True || val == Py_False) {
                                sv = sv_bool(emit_const_bool(R, val == Py_True));
                                sv.const_obj = val;
                            } else {
                                sv = sv_obj(emit_const_obj(R, val), val);
                            }
                            sf_push(f, PyStackRef_FromPyObjectNew(val), sv);
                            if (oparg & 1) sf_push(f, PyStackRef_NULL, sv_null());
                            f->pc = next_pc;
                            return 0;
                        }
                    }
                }
            }

            /* Fallback if dict watcher unavailable */
            uint32_t gver = 0, bver = 0;
            int goff = find_dict_unicode_value_offset(globals, name, &gver);
            if (goff >= 0) {
                uint16_t gd = emit_const_obj(R, (PyObject *)globals);
                emit_guard(R, IR_GUARD_DICT_KEYS_VER, gd, KT_REF_NONE, gver);
                int gi = rec_make_guard(R);
                uint16_t lr = emit_ir(R, IR_LOAD_DICT_SLOT, KT_T_OBJ, gd, KT_REF_NONE, (uint64_t)goff, gi);
                if (gi >= 0 && lr != KT_REF_NONE) R->tr->guards[gi].ir_idx = lr;
                val = PyDict_GetItem((PyObject *)globals, name);
                if (!val) { R->aborted = 1; return -1; }
                ShadowVal sv;
                if (val == Py_None || val == Py_True || val == Py_False) {
                    emit_guard(R, IR_GUARD_OBJ_EQ, lr, KT_REF_NONE, (uint64_t)(uintptr_t)val);
                    sv = (val == Py_None) ? sv_obj(emit_const_obj(R, val), val)
                                          : sv_bool(emit_const_bool(R, val == Py_True));
                    sv.const_obj = val;
                } else if (PyLong_CheckExact(val)) {
                    int64_t iv = 0;
                    if (kt_rt_unbox_int(val, &iv)) {
                        emit_guard(R, IR_GUARD_OBJ_EQ, lr, KT_REF_NONE, (uint64_t)(uintptr_t)val);
                        sv = sv_int(emit_const_int(R, iv));
                        sv.const_obj = val;
                    } else {
                        sv = sv_obj(lr, NULL);
                    }
                } else {
                    emit_guard(R, IR_GUARD_OBJ_EQ, lr, KT_REF_NONE, (uint64_t)(uintptr_t)val);
                    pin_obj(R->tr, val);
                    sv = sv_obj(lr, val);
                }
                sf_push(f, PyStackRef_FromPyObjectNew(val), sv);
            } else {
                uint32_t gv = _PyDict_GetKeysVersionForCurrentState(_PyInterpreterState_GET(), globals);
                int boff = PyDict_CheckExact(builtins)
                           ? find_dict_unicode_value_offset(builtins, name, &bver) : -1;
                if (gv == 0 || boff < 0) { R->aborted = 1; return -1; }
                uint16_t gd = emit_const_obj(R, (PyObject *)globals);
                emit_guard(R, IR_GUARD_DICT_KEYS_VER, gd, KT_REF_NONE, gv);
                uint16_t bd = emit_const_obj(R, (PyObject *)builtins);
                emit_guard(R, IR_GUARD_DICT_KEYS_VER, bd, KT_REF_NONE, bver);
                val = PyDict_GetItem((PyObject *)builtins, name);
                if (!val) { R->aborted = 1; return -1; }
                int gi = rec_make_guard(R);
                uint16_t lr = emit_ir(R, IR_LOAD_DICT_SLOT, KT_T_OBJ, bd, KT_REF_NONE, (uint64_t)boff, gi);
                if (gi >= 0 && lr != KT_REF_NONE) R->tr->guards[gi].ir_idx = lr;
                emit_guard(R, IR_GUARD_OBJ_EQ, lr, KT_REF_NONE, (uint64_t)(uintptr_t)val);
                pin_obj(R->tr, val);
                sf_push(f, PyStackRef_FromPyObjectNew(val), sv_obj(lr, val));
            }
            if (oparg & 1) {
                sf_push(f, PyStackRef_NULL, sv_null());
            }
            f->pc = next_pc;
            return 0;
        }

        case LOAD_ATTR: {
            PyObject *name = PyTuple_GET_ITEM(f->code->co_names, oparg >> 1);
            int method_form = oparg & 1;
            PyObject *owner = cf_peek(f, 1);
            /* Class lookup also searches the class MRO. A metaclass lookup
             * alone can pick the wrong descriptor and insert a spurious self.
             * Leave the stack untouched so the interpreter binds it. */
            if (!owner || PyType_Check(owner)) { R->aborted = 1; return -1; }
            _PyStackRef owner_cr; ShadowVal owner_sv;
            sf_pop(f, &owner_cr, &owner_sv);

            /* Virtual empty dict method lookup (e.g. kwargs.values) without materializing {}! */
            if (owner_sv.vkind == VK_EMPTY_DICT && method_form) {
                PyObject *mdescr = _PyType_Lookup(&PyDict_Type, name);
                if (mdescr && _PyType_HasFeature(Py_TYPE(mdescr), Py_TPFLAGS_METHOD_DESCRIPTOR)) {
                    uint16_t dref = emit_const_obj(R, mdescr);
                    sf_push(f, PyStackRef_FromPyObjectNew(mdescr), sv_obj(dref, mdescr));
                    sf_push(f, owner_cr, owner_sv);
                    f->pc = next_pc;
                    return 0;
                }
            }

            uint16_t oref = ensure_obj(R, &owner_sv);
            PyTypeObject *tp = Py_TYPE(owner);

            /* 0. __slots__ / PyMemberDescrObject (Py_T_OBJECT_EX) — 1-instruction load! */
            PyObject *descr = _PyType_Lookup(tp, name);
            if (descr && Py_IS_TYPE(descr, &PyMemberDescr_Type) && tp->tp_version_tag != 0) {
                PyMemberDef *mdef = ((PyMemberDescrObject *)descr)->d_member;
                if (mdef && (mdef->type == Py_T_OBJECT_EX || mdef->type == _Py_T_OBJECT)) {
                    int moff = (int)mdef->offset;
                    PyObject *val = *(PyObject **)((char *)owner + moff);
                    if (val != NULL) {
                        emit_guard(R, IR_GUARD_TYPE, oref, KT_REF_NONE, (uint64_t)(uintptr_t)tp);
                        emit_type_ver_guard(R, oref, tp);
                        int gi = rec_make_guard(R);
                        uint16_t r = emit_ir(R, IR_LOAD_INLINE_OBJ, KT_T_OBJ, oref, KT_REF_NONE, (uint64_t)moff, gi);
                        if (gi >= 0 && r != KT_REF_NONE) R->tr->guards[gi].ir_idx = r;
                        sf_push(f, PyStackRef_FromPyObjectNew(val), sv_obj(r, NULL));
                        if (method_form) sf_push(f, PyStackRef_NULL, sv_null());
                        PyStackRef_CLOSE(owner_cr);
                        f->pc = next_pc;
                        return 0;
                    }
                }
            }

            /* 1. Try instance inline attribute first */
            int valid_off = 0;
            int val_off = find_inline_attr_offset(owner, name, &valid_off);
            int is_data_descr = descr && Py_TYPE(descr)->tp_descr_set != NULL;

            if (!is_data_descr && val_off >= 0) {
                PyObject **slot_p = (PyObject **)((char *)owner + val_off);
                PyObject *raw_val = FT_ATOMIC_LOAD_PTR_ACQUIRE(*slot_p);
                if (raw_val != NULL) {
                    emit_guard(R, IR_GUARD_TYPE, oref, KT_REF_NONE, (uint64_t)(uintptr_t)tp);
                    if (tp->tp_version_tag != 0) {
                        emit_type_ver_guard(R, oref, tp);
                    }
                    emit_guard(R, IR_GUARD_INLINE_VALID, oref, KT_REF_NONE, (uint64_t)valid_off);

                    if (_kt_is_tagged_int(raw_val) || PyLong_CheckExact(raw_val)) {
                        int64_t iv = 0;
                        if (kt_rt_unbox_int(raw_val, &iv)) {
                            int gi = rec_make_guard(R);
                            uint16_t r = emit_ir(R, IR_LOAD_INLINE_INT, KT_T_INT, oref, KT_REF_NONE, (uint64_t)val_off, gi);
                            if (gi >= 0 && r != KT_REF_NONE) R->tr->guards[gi].ir_idx = r;
                            PyObject *boxed = _kt_is_tagged_int(raw_val) ? PyLong_FromLongLong(iv) : Py_NewRef(raw_val);
                            sf_push(f, PyStackRef_FromPyObjectSteal(boxed), sv_int(r));
                            if (method_form) sf_push(f, PyStackRef_NULL, sv_null());
                            PyStackRef_CLOSE(owner_cr);
                            f->pc = next_pc;
                            return 0;
                        }
                    }
                    int gi = rec_make_guard(R);
                    uint16_t r = emit_ir(R, IR_LOAD_INLINE_OBJ, KT_T_OBJ, oref, KT_REF_NONE, (uint64_t)val_off, gi);
                    if (gi >= 0 && r != KT_REF_NONE) R->tr->guards[gi].ir_idx = r;
                    sf_push(f, PyStackRef_FromPyObjectNew(raw_val), sv_obj(r, NULL));
                    if (method_form) sf_push(f, PyStackRef_NULL, sv_null());
                    PyStackRef_CLOSE(owner_cr);
                    f->pc = next_pc;
                    return 0;
                }
            }

            /* 2. Method / non-data descriptor lookup on type */
            if (descr != NULL && tp->tp_version_tag != 0) {
                emit_guard(R, IR_GUARD_TYPE, oref, KT_REF_NONE, (uint64_t)(uintptr_t)tp);
                emit_type_ver_guard(R, oref, tp);
                /* Ensure not shadowed in inline values (if type has inline values) */
                if ((tp->tp_flags & Py_TPFLAGS_INLINE_VALUES) && !is_data_descr) {
                    if (_PyObject_GetManagedDict(owner) != NULL) {
                        sf_push(f, owner_cr, owner_sv);
                        R->aborted = 1;
                        return -1;
                    }
                    PyDictValues *ivs = _PyObject_InlineValues(owner);
                    if (!ivs->valid) {
                        sf_push(f, owner_cr, owner_sv);
                        R->aborted = 1;
                        return -1;
                    }
                    emit_guard(R, IR_GUARD_INLINE_VALID, oref, KT_REF_NONE,
                               (uint64_t)((char *)&ivs->valid - (char *)owner));
                    /* If key is in ht_cached_keys, abort cleanly (slot is currently NULL) */
                    if (val_off >= 0) {
                        sf_push(f, owner_cr, owner_sv);
                        R->aborted = 1;
                        return -1;
                    }
                }

                if (method_form && _PyType_HasFeature(Py_TYPE(descr), Py_TPFLAGS_METHOD_DESCRIPTOR)) {
                    uint16_t dref = emit_const_obj(R, descr);
                    sf_push(f, PyStackRef_FromPyObjectNew(descr), sv_obj(dref, descr));
                    sf_push(f, owner_cr, owner_sv);
                    f->pc = next_pc;
                    return 0;
                }
                if (Py_IS_TYPE(descr, &PyStaticMethod_Type)) {
                    PyObject *fn = PyObject_GetAttrString(descr, "__func__");
                    if (!fn) { PyErr_Clear(); sf_push(f, owner_cr, owner_sv); R->aborted = 1; return -1; }
                    uint16_t fnref = emit_const_obj(R, fn);
                    sf_push(f, PyStackRef_FromPyObjectSteal(fn), sv_obj(fnref, fn));
                    if (method_form) sf_push(f, PyStackRef_NULL, sv_null());
                    PyStackRef_CLOSE(owner_cr);
                    f->pc = next_pc;
                    return 0;
                }
                if (!Py_TYPE(descr)->tp_descr_get) {
                    uint16_t dref = emit_const_obj(R, descr);
                    sf_push(f, PyStackRef_FromPyObjectNew(descr), sv_obj(dref, descr));
                    if (method_form) sf_push(f, PyStackRef_NULL, sv_null());
                    PyStackRef_CLOSE(owner_cr);
                    f->pc = next_pc;
                    return 0;
                }
            }

            /* 3. Module attribute */
            if (PyModule_Check(owner)) {
                PyObject *md = PyModule_GetDict(owner);
                if (md && PyDict_CheckExact(md) && kt_watch_dict(md)) {
                    uint64_t ep = __atomic_load_n(&kt_global_dict_epoch, __ATOMIC_ACQUIRE);
                    PyObject *mv = PyDict_GetItem(md, name);
                    if (mv != NULL) {
                        emit_guard(R, IR_GUARD_OBJ_EQ, oref, KT_REF_NONE, (uint64_t)(uintptr_t)owner);
                        emit_guard(R, IR_GUARD_GLOBAL_EPOCH, KT_REF_NONE, KT_REF_NONE, ep);
                        uint16_t r = emit_const_obj(R, mv);
                        sf_push(f, PyStackRef_FromPyObjectNew(mv), sv_obj(r, mv));
                        if (method_form) sf_push(f, PyStackRef_NULL, sv_null());
                        PyStackRef_CLOSE(owner_cr);
                        f->pc = next_pc;
                        return 0;
                    }
                }
                uint32_t mver = 0;
                int moff = PyDict_CheckExact(md)
                           ? find_dict_unicode_value_offset((PyDictObject *)md, name, &mver) : -1;
                if (moff >= 0) {
                    emit_guard(R, IR_GUARD_OBJ_EQ, oref, KT_REF_NONE, (uint64_t)(uintptr_t)owner);
                    uint16_t mdref = emit_const_obj(R, md);
                    emit_guard(R, IR_GUARD_DICT_KEYS_VER, mdref, KT_REF_NONE, mver);
                    int gi = rec_make_guard(R);
                    uint16_t r = emit_ir(R, IR_LOAD_DICT_SLOT, KT_T_OBJ, mdref, KT_REF_NONE, (uint64_t)moff, gi);
                    if (gi >= 0 && r != KT_REF_NONE) R->tr->guards[gi].ir_idx = r;
                    PyObject *mv = PyDict_GetItem(md, name);
                    if (!mv) { sf_push(f, owner_cr, owner_sv); R->aborted = 1; return -1; }
                    emit_guard(R, IR_GUARD_OBJ_EQ, r, KT_REF_NONE, (uint64_t)(uintptr_t)mv);
                    pin_obj(R->tr, mv);
                    sf_push(f, PyStackRef_FromPyObjectNew(mv), sv_obj(r, mv));
                    if (method_form) sf_push(f, PyStackRef_NULL, sv_null());
                    PyStackRef_CLOSE(owner_cr);
                    f->pc = next_pc;
                    return 0;
                }
            }

            /* Restore and abort if unhandled attr shape */
            sf_push(f, owner_cr, owner_sv);
            R->aborted = 1;
            return -1;
        }

        case STORE_ATTR: {
            PyObject *name = PyTuple_GET_ITEM(f->code->co_names, oparg);
            PyObject *owner = cf_peek(f, 1);
            if (!owner) { R->aborted = 1; return -1; }
            PyTypeObject *tp = Py_TYPE(owner);
            int valid_off = 0;
            int val_off = find_inline_attr_offset(owner, name, &valid_off);
            PyObject *descr = _PyType_Lookup(tp, name);
            if (val_off < 0 || (descr && Py_TYPE(descr)->tp_descr_set != NULL) || tp->tp_version_tag == 0) {
                R->aborted = 1;
                return -1;
            }
            /* Only fast-store when slot already populated (so insertion order array doesn't change!) */
            PyObject **slot_p = (PyObject **)((char *)owner + val_off);
            if (*slot_p == NULL) {
                R->aborted = 1;
                return -1;
            }

            _PyStackRef owner_cr, val_cr;
            ShadowVal owner_sv, val_sv;
            sf_pop(f, &owner_cr, &owner_sv);
            sf_pop(f, &val_cr, &val_sv);

            uint16_t oref = ensure_obj(R, &owner_sv);
            emit_guard(R, IR_GUARD_TYPE, oref, KT_REF_NONE, (uint64_t)(uintptr_t)tp);
            emit_type_ver_guard(R, oref, tp);
            emit_guard(R, IR_GUARD_INLINE_VALID, oref, KT_REF_NONE, (uint64_t)valid_off);

            PyObject *val_o = PyStackRef_IsTaggedInt(val_cr) ? NULL : PyStackRef_AsPyObjectBorrow(val_cr);
            if (val_sv.type == KT_T_INT && val_sv.ref != KT_REF_NONE) {
                emit_ir(R, IR_STORE_INLINE_INT, KT_T_VOID, oref, val_sv.ref, (uint64_t)val_off, -1);
                int64_t iv = 0;
                if (PyStackRef_IsTaggedInt(val_cr)) iv = PyStackRef_UntagInt(val_cr);
                else kt_rt_unbox_int(val_o, &iv);
                kt_rt_store_inline_int(owner, val_off, iv);
            } else {
                uint16_t vref = ensure_obj(R, &val_sv);
                emit_ir(R, IR_STORE_INLINE_OBJ, KT_T_VOID, oref, vref, (uint64_t)val_off, -1);
                kt_rt_store_inline_obj(owner, val_off, val_o);
            }
            PyStackRef_CLOSE(owner_cr);
            PyStackRef_CLOSE(val_cr);
            f->pc = next_pc;
            return 0;
        }

        case BINARY_OP: {
            PyObject *right_o = cf_peek(f, 1);
            PyObject *left_o = cf_peek(f, 2);
            if (!left_o || !right_o) { R->aborted = 1; return -1; }

            if (oparg == NB_SUBSCR) {
                /* 1. list[int] */
                if (PyList_CheckExact(left_o) && PyLong_CheckExact(right_o)) {
                    int64_t idx = 0;
                    if (!kt_rt_unbox_int(right_o, &idx)) { R->aborted = 1; return -1; }
                    int64_t orig_idx = idx;
                    Py_ssize_t len = PyList_GET_SIZE(left_o);
                    if (idx < 0) idx += len;
                    if (idx < 0 || idx >= len) { R->aborted = 1; return -1; }

                    _PyStackRef r_cr, l_cr; ShadowVal r_sv, l_sv;
                    sf_pop(f, &r_cr, &r_sv);
                    sf_pop(f, &l_cr, &l_sv);
                    uint16_t lref = ensure_obj(R, &l_sv);
                    uint16_t iref = ensure_int(R, &r_sv, right_o);
                    emit_guard(R, IR_GUARD_TYPE, lref, KT_REF_NONE, (uint64_t)(uintptr_t)&PyList_Type);
                    if (orig_idx < 0) {
                        if (!(iref < R->tr->n_ir && R->tr->ir[iref].op == IR_CONST_INT &&
                              (int64_t)R->tr->ir[iref].aux < 0)) {
                            emit_guard(R, IR_GUARD_INT_LT, iref, emit_const_int(R, 0), 0);
                        }
                        uint16_t len_r = emit_ir(R, IR_LIST_LEN, KT_T_INT, lref, KT_REF_NONE, 0, -1);
                        iref = emit_ir(R, IR_ADD_I64, KT_T_INT, len_r, iref, 0, -1);
                    }
                    int gi = rec_make_guard(R);
                    uint16_t res = emit_ir(R, IR_LIST_GET, KT_T_OBJ, lref, iref, 0, gi);
                    if (gi >= 0 && res != KT_REF_NONE) R->tr->guards[gi].ir_idx = res;
                    PyObject *item = PyList_GET_ITEM(left_o, idx);
                    sf_push(f, PyStackRef_FromPyObjectNew(item), sv_obj(res, NULL));
                    PyStackRef_CLOSE(l_cr);
                    PyStackRef_CLOSE(r_cr);
                    f->pc = next_pc;
                    return 0;
                }
                /* 2. dict[str] (including dict subclasses inheriting dict.__getitem__) */
                if (PyDict_Check(left_o) &&
                    (PyDict_CheckExact(left_o) ||
                     _PyType_Lookup(Py_TYPE(left_o), &_Py_ID(__getitem__)) ==
                     _PyType_Lookup(&PyDict_Type, &_Py_ID(__getitem__))) &&
                    PyUnicode_CheckExact(right_o)) {
                    uint32_t dver = 0;
                    int doff = find_dict_unicode_value_offset((PyDictObject *)left_o, right_o, &dver);
                    PyObject *item = PyDict_GetItem(left_o, right_o);
                    if (!item) { R->aborted = 1; return -1; }

                    _PyStackRef r_cr, l_cr; ShadowVal r_sv, l_sv;
                    sf_pop(f, &r_cr, &r_sv);
                    sf_pop(f, &l_cr, &l_sv);
                    uint16_t lref = ensure_obj(R, &l_sv);
                    emit_guard(R, IR_GUARD_TYPE, lref, KT_REF_NONE, (uint64_t)(uintptr_t)Py_TYPE(left_o));
                    if (!PyDict_CheckExact(left_o)) {
                        emit_type_ver_guard(R, lref, Py_TYPE(left_o));
                    }
                    uint16_t res;
                    if (doff >= 0 && l_sv.const_obj == left_o && r_sv.const_obj == right_o) {
                        emit_guard(R, IR_GUARD_DICT_KEYS_VER, lref, KT_REF_NONE, dver);
                        int gi = rec_make_guard(R);
                        res = emit_ir(R, IR_LOAD_DICT_SLOT, KT_T_OBJ, lref, KT_REF_NONE, (uint64_t)doff, gi);
                        if (gi >= 0 && res != KT_REF_NONE) R->tr->guards[gi].ir_idx = res;
                    } else {
                        uint16_t kref = ensure_obj(R, &r_sv);
                        int gi = rec_make_guard(R);
                        res = emit_ir(R, IR_DICT_LOOKUP_STR, KT_T_OBJ, lref, kref, 0, gi);
                        if (gi >= 0 && res != KT_REF_NONE) R->tr->guards[gi].ir_idx = res;
                    }
                    sf_push(f, PyStackRef_FromPyObjectNew(item), sv_obj(res, NULL));
                    PyStackRef_CLOSE(l_cr);
                    PyStackRef_CLOSE(r_cr);
                    f->pc = next_pc;
                    return 0;
                }
                /* 3. Custom Python __getitem__ (e.g. Context[key]) — inline it! */
                PyTypeObject *ltp = Py_TYPE(left_o);
                PyObject *gi_fn = _PyType_Lookup(ltp, &_Py_ID(__getitem__));
                if (gi_fn && PyFunction_Check(gi_fn) && ltp->tp_version_tag != 0) {
                    _PyStackRef r_cr, l_cr; ShadowVal r_sv, l_sv;
                    sf_pop(f, &r_cr, &r_sv);
                    sf_pop(f, &l_cr, &l_sv);
                    uint16_t lref = ensure_obj(R, &l_sv);
                    emit_guard(R, IR_GUARD_TYPE, lref, KT_REF_NONE, (uint64_t)(uintptr_t)ltp);
                    emit_type_ver_guard(R, lref, ltp);
                    if (rec_enter_pyfunc(R, (PyFunctionObject *)gi_fn, KT_REF_NONE, 1, l_cr, l_sv,
                                         1, &r_cr, &r_sv, NULL, next_pc, next_pc - instr_pc)) {
                        return 0;
                    }
                    sf_push(f, l_cr, l_sv);
                    sf_push(f, r_cr, r_sv);
                }
                R->aborted = 1;
                return -1;
            }

            /* Integer arithmetic */
            if (PyLong_CheckExact(left_o) && PyLong_CheckExact(right_o)) {
                uint8_t irop = IR_NOP;
                int64_t lv = 0, rv = 0, outv = 0;
                if (!kt_rt_unbox_int(left_o, &lv) || !kt_rt_unbox_int(right_o, &rv)) {
                    R->aborted = 1; return -1;
                }
                switch (oparg) {
                    case NB_ADD: case NB_INPLACE_ADD:
                        irop = IR_ADD_I64; outv = lv + rv; break;
                    case NB_SUBTRACT: case NB_INPLACE_SUBTRACT:
                        irop = IR_SUB_I64; outv = lv - rv; break;
                    case NB_MULTIPLY: case NB_INPLACE_MULTIPLY:
                        irop = IR_MUL_I64; outv = lv * rv; break;
                    case NB_FLOOR_DIVIDE: case NB_INPLACE_FLOOR_DIVIDE:
                        if (rv <= 0 || lv < 0) { R->aborted = 1; return -1; }
                        irop = IR_FLOORDIV_I64; outv = lv / rv; break;
                    case NB_AND: case NB_INPLACE_AND:
                        irop = IR_BITAND_I64; outv = lv & rv; break;
                    case NB_XOR: case NB_INPLACE_XOR:
                        irop = IR_BITXOR_I64; outv = lv ^ rv; break;
                    case NB_OR: case NB_INPLACE_OR:
                        irop = IR_BITOR_I64; outv = lv | rv; break;
                    default:
                        R->aborted = 1; return -1;
                }
                _PyStackRef r_cr, l_cr; ShadowVal r_sv, l_sv;
                sf_pop(f, &r_cr, &r_sv);
                sf_pop(f, &l_cr, &l_sv);
                uint16_t lr = ensure_int(R, &l_sv, left_o);
                uint16_t rr = ensure_int(R, &r_sv, right_o);
                int gi = (irop == IR_ADD_I64 || irop == IR_SUB_I64 || irop == IR_MUL_I64 || irop == IR_FLOORDIV_I64)
                         ? rec_make_guard(R) : -1;
                uint16_t res = emit_ir(R, irop, KT_T_INT, lr, rr, 0, gi);
                if (gi >= 0 && res != KT_REF_NONE) R->tr->guards[gi].ir_idx = res;
                PyObject *ro = PyLong_FromLongLong((long long)outv);
                sf_push(f, PyStackRef_FromPyObjectSteal(ro), sv_int(res));
                PyStackRef_CLOSE(l_cr);
                PyStackRef_CLOSE(r_cr);
                f->pc = next_pc;
                return 0;
            }

            R->aborted = 1;
            return -1;
        }

        case STORE_SUBSCR: {
            /* stack: val (-3), container (-2), key (-1) */
            PyObject *key_o = cf_peek(f, 1);
            PyObject *cont_o = cf_peek(f, 2);
            PyObject *val_o = cf_peek(f, 3);
            if (!key_o || !cont_o || !val_o) { R->aborted = 1; return -1; }

            /* 1. list[int] = val */
            if (PyList_CheckExact(cont_o) && PyLong_CheckExact(key_o)) {
                int64_t idx = 0;
                if (!kt_rt_unbox_int(key_o, &idx)) { R->aborted = 1; return -1; }
                _PyStackRef k_cr, c_cr, v_cr; ShadowVal k_sv, c_sv, v_sv;
                sf_pop(f, &k_cr, &k_sv);
                sf_pop(f, &c_cr, &c_sv);
                sf_pop(f, &v_cr, &v_sv);
                uint16_t cref = ensure_obj(R, &c_sv);
                uint16_t iref = ensure_int(R, &k_sv, key_o);
                emit_guard(R, IR_GUARD_TYPE, cref, KT_REF_NONE, (uint64_t)(uintptr_t)&PyList_Type);
                int gi = rec_make_guard(R);
                if (v_sv.type == KT_T_INT && v_sv.ref != KT_REF_NONE) {
                    uint16_t r = emit_ir(R, IR_LIST_SET_INT, KT_T_VOID, cref, iref, (uint64_t)v_sv.ref, gi);
                    if (gi >= 0 && r != KT_REF_NONE) R->tr->guards[gi].ir_idx = r;
                } else {
                    uint16_t vref = ensure_obj(R, &v_sv);
                    uint16_t r = emit_ir(R, IR_LIST_SET, KT_T_VOID, cref, iref, (uint64_t)vref, gi);
                    if (gi >= 0 && r != KT_REF_NONE) R->tr->guards[gi].ir_idx = r;
                }
                kt_rt_list_set(cont_o, idx, val_o);
                PyStackRef_CLOSE(k_cr); PyStackRef_CLOSE(c_cr); PyStackRef_CLOSE(v_cr);
                f->pc = next_pc;
                return 0;
            }

            /* 2. dict[str] = val (constant dict + existing key -> 3-instruction direct slot store!) */
            if (PyDict_CheckExact(cont_o) && PyUnicode_CheckExact(key_o) &&
                f->slots[f->nlocals + f->sp - 2].const_obj == cont_o) {
                uint32_t dver = 0;
                int doff = find_dict_unicode_value_offset((PyDictObject *)cont_o, key_o, &dver);
                if (doff >= 0) {
                    _PyStackRef k_cr, c_cr, v_cr; ShadowVal k_sv, c_sv, v_sv;
                    sf_pop(f, &k_cr, &k_sv);
                    sf_pop(f, &c_cr, &c_sv);
                    sf_pop(f, &v_cr, &v_sv);
                    uint16_t cref = ensure_obj(R, &c_sv);
                    emit_guard(R, IR_GUARD_TYPE, cref, KT_REF_NONE, (uint64_t)(uintptr_t)&PyDict_Type);
                    if (k_sv.const_obj != key_o) {
                        /* The slot offset belongs to this key: hold it so its address stays its own */
                        uint16_t kref = ensure_obj(R, &k_sv);
                        emit_guard(R, IR_GUARD_OBJ_EQ, kref, KT_REF_NONE, (uint64_t)(uintptr_t)key_o);
                        pin_obj(R->tr, key_o);
                    }
                    emit_guard(R, IR_GUARD_DICT_KEYS_VER, cref, KT_REF_NONE, dver);
                    if (v_sv.type == KT_T_INT && v_sv.ref != KT_REF_NONE) {
                        emit_ir(R, IR_STORE_DICT_SLOT_INT, KT_T_VOID, cref, v_sv.ref, (uint64_t)doff, -1);
                    } else {
                        uint16_t vref = ensure_obj(R, &v_sv);
                        emit_ir(R, IR_STORE_DICT_SLOT, KT_T_VOID, cref, vref, (uint64_t)doff, -1);
                    }
                    kt_rt_store_dict_slot(cont_o, doff, val_o);
                    PyStackRef_CLOSE(k_cr); PyStackRef_CLOSE(c_cr); PyStackRef_CLOSE(v_cr);
                    f->pc = next_pc;
                    return 0;
                }
            }

            /* 2b. Dynamic exact dict (or dict subclass inheriting dict.__setitem__) [str] = val */
            if (PyDict_Check(cont_o) &&
                (PyDict_CheckExact(cont_o) ||
                 _PyType_Lookup(Py_TYPE(cont_o), &_Py_ID(__setitem__)) ==
                 _PyType_Lookup(&PyDict_Type, &_Py_ID(__setitem__))) &&
                PyUnicode_CheckExact(key_o)) {
                _PyStackRef k_cr, c_cr, v_cr; ShadowVal k_sv, c_sv, v_sv;
                sf_pop(f, &k_cr, &k_sv);
                sf_pop(f, &c_cr, &c_sv);
                sf_pop(f, &v_cr, &v_sv);
                uint16_t cref = ensure_obj(R, &c_sv);
                uint16_t kref = ensure_obj(R, &k_sv);
                emit_guard(R, IR_GUARD_TYPE, cref, KT_REF_NONE, (uint64_t)(uintptr_t)Py_TYPE(cont_o));
                if (!PyDict_CheckExact(cont_o)) {
                    emit_type_ver_guard(R, cref, Py_TYPE(cont_o));
                }
                emit_guard(R, IR_GUARD_TYPE, kref, KT_REF_NONE, (uint64_t)(uintptr_t)&PyUnicode_Type);
                if (PyDict_SetItem(cont_o, key_o, val_o) < 0) {
                    PyErr_Clear();
                    sf_push(f, v_cr, v_sv);
                    sf_push(f, c_cr, c_sv);
                    sf_push(f, k_cr, k_sv);
                    R->aborted = 1;
                    return -1;
                }
                int gi = rec_make_guard(R);
                uint16_t r;
                if (v_sv.type == KT_T_INT && v_sv.ref != KT_REF_NONE) {
                    r = emit_ir(R, IR_DICT_SET_STR_INT, KT_T_VOID, cref, kref, (uint64_t)v_sv.ref, gi);
                } else {
                    uint16_t vref = ensure_obj(R, &v_sv);
                    r = emit_ir(R, IR_DICT_SET_STR, KT_T_VOID, cref, kref, (uint64_t)vref, gi);
                }
                if (gi >= 0 && r != KT_REF_NONE) R->tr->guards[gi].ir_idx = r;
                PyStackRef_CLOSE(k_cr); PyStackRef_CLOSE(c_cr); PyStackRef_CLOSE(v_cr);
                f->pc = next_pc;
                return 0;
            }

            /* 2c. Inline simple pure-lookup + final-store Python __setitem__ (e.g. Context.__setitem__) */
            if (!R->in_setitem_inline && !R->vgen_active) {
                PyTypeObject *ctp = Py_TYPE(cont_o);
                PyObject *si_fn = _PyType_Lookup(ctp, &_Py_ID(__setitem__));
                if (si_fn && PyFunction_Check(si_fn) && ctp->tp_version_tag != 0 &&
                    is_simple_setitem_code((PyCodeObject *)((PyFunctionObject *)si_fn)->func_code)) {
                    int save_ir = R->tr->n_ir;
                    int save_g  = R->tr->n_guards;
                    int save_sf = R->tr->n_snap_frames;
                    int save_se = R->tr->n_snap_entries;
                    _PyStackRef k_cr, c_cr, v_cr; ShadowVal k_sv, c_sv, v_sv;
                    sf_pop(f, &k_cr, &k_sv);
                    sf_pop(f, &c_cr, &c_sv);
                    sf_pop(f, &v_cr, &v_sv);
                    uint16_t cref = ensure_obj(R, &c_sv);
                    emit_guard(R, IR_GUARD_TYPE, cref, KT_REF_NONE, (uint64_t)(uintptr_t)ctp);
                    emit_type_ver_guard(R, cref, ctp);
                    emit_func_ver_guard(R, (PyFunctionObject *)si_fn);
                    _PyStackRef acrs[2] = { PyStackRef_DUP(k_cr), PyStackRef_DUP(v_cr) };
                    ShadowVal asvs[2] = { k_sv, v_sv };
                    _PyStackRef c_dup = PyStackRef_DUP(c_cr);
                    if (rec_enter_pyfunc(R, (PyFunctionObject *)si_fn, KT_REF_NONE, 1, c_dup, c_sv,
                                         2, acrs, asvs, NULL, next_pc, next_pc - instr_pc)) {
                        R->frames[R->depth].discard_ret = 1;
                        R->in_setitem_inline = 1;
                        R->setitem_depth = R->depth;
                        int src = 0;
                        while (!R->aborted) {
                            src = rec_step(R);
                            if (src != 0) break;
                        }
                        R->in_setitem_inline = 0;
                        if (!R->aborted && src == 5) {
                            PyStackRef_CLOSE(k_cr); PyStackRef_CLOSE(c_cr); PyStackRef_CLOSE(v_cr);
                            return 0;
                        }
                        /* Clean rollback before store -> fall through to IR_SETITEM_OBJ */
                        while (R->depth >= R->setitem_depth) {
                            _PyInterpreterFrame *dying = R->frames[R->depth].cf;
                            R->tstate->current_frame = dying->previous;
                            _PyEval_FrameClearAndPop(R->tstate, dying);
                            R->tstate->py_recursion_remaining++;
                            R->depth--;
                        }
                        R->aborted = 0;
                        R->tr->n_ir = save_ir;
                        R->tr->n_guards = save_g;
                        R->tr->n_snap_frames = save_sf;
                        R->tr->n_snap_entries = save_se;
                        f->pc = instr_pc;
                    } else {
                        PyStackRef_CLOSE(c_dup);
                        PyStackRef_CLOSE(acrs[0]);
                        PyStackRef_CLOSE(acrs[1]);
                        R->tr->n_ir = save_ir;
                        R->tr->n_guards = save_g;
                        R->tr->n_snap_frames = save_sf;
                        R->tr->n_snap_entries = save_se;
                    }
                    sf_push(f, v_cr, v_sv);
                    sf_push(f, c_cr, c_sv);
                    sf_push(f, k_cr, k_sv);
                }
            }

            /* 3. General fallback via PyObject_SetItem (safe for any custom __setitem__!) */
            if (R->in_setitem_inline) {
                /* Inside simple __setitem__ inline, abort so outer STORE_SUBSCR rolls back cleanly */
                R->aborted = 1;
                return -1;
            }
            {
                _PyStackRef k_cr, c_cr, v_cr; ShadowVal k_sv, c_sv, v_sv;
                sf_pop(f, &k_cr, &k_sv);
                sf_pop(f, &c_cr, &c_sv);
                sf_pop(f, &v_cr, &v_sv);
                uint16_t cref = ensure_obj(R, &c_sv);
                uint16_t kref = ensure_obj(R, &k_sv);
                uint16_t vref = ensure_obj(R, &v_sv);
                if (PyObject_SetItem(cont_o, key_o, val_o) < 0) {
                    sf_push(f, v_cr, v_sv);
                    sf_push(f, c_cr, c_sv);
                    sf_push(f, k_cr, k_sv);
                    return rec_raised(R);
                }
                int gi = rec_make_guard(R);
                uint16_t r = emit_ir(R, IR_SETITEM_OBJ, KT_T_VOID, cref, kref, (uint64_t)vref, gi);
                if (gi >= 0 && r != KT_REF_NONE) R->tr->guards[gi].ir_idx = r;
                PyStackRef_CLOSE(k_cr); PyStackRef_CLOSE(c_cr); PyStackRef_CLOSE(v_cr);
                f->pc = next_pc;
                return 0;
            }
        }

        case IS_OP: {
            PyObject *ro = cf_peek(f, 1);
            PyObject *lo = cf_peek(f, 2);
            if (!lo || !ro) { R->aborted = 1; return -1; }
            _PyStackRef r_cr, l_cr; ShadowVal r_sv, l_sv;
            sf_pop(f, &r_cr, &r_sv);
            sf_pop(f, &l_cr, &l_sv);
            int b = oparg ? (lo != ro) : (lo == ro);
            uint16_t res;
            if (l_sv.const_obj != NULL && r_sv.const_obj != NULL) {
                res = emit_const_bool(R, b);
            } else {
                uint16_t lr = ensure_obj(R, &l_sv);
                uint16_t rr = ensure_obj(R, &r_sv);
                uint8_t cmp_op = oparg ? IR_CMP_IS_NOT : IR_CMP_IS;
                res = emit_ir(R, cmp_op, KT_T_BOOL, lr, rr, 0, -1);
            }
            sf_push(f, b ? PyStackRef_True : PyStackRef_False, sv_bool(res));
            PyStackRef_CLOSE(l_cr);
            PyStackRef_CLOSE(r_cr);
            f->pc = next_pc;
            return 0;
        }

        case COMPARE_OP: {
            int cmp = oparg >> 5;
            PyObject *ro = cf_peek(f, 1);
            PyObject *lo = cf_peek(f, 2);
            if (!lo || !ro) { R->aborted = 1; return -1; }

            if (PyLong_CheckExact(lo) && PyLong_CheckExact(ro)) {
                int64_t lv = 0, rv = 0;
                if (!kt_rt_unbox_int(lo, &lv) || !kt_rt_unbox_int(ro, &rv)) {
                    R->aborted = 1; return -1;
                }
                _PyStackRef r_cr, l_cr; ShadowVal r_sv, l_sv;
                sf_pop(f, &r_cr, &r_sv);
                sf_pop(f, &l_cr, &l_sv);
                uint16_t lr = ensure_int(R, &l_sv, lo);
                uint16_t rr = ensure_int(R, &r_sv, ro);
                static const uint8_t cmpmap[6] = {
                    IR_CMP_LT_I64, IR_CMP_LE_I64, IR_CMP_EQ_I64,
                    IR_CMP_NE_I64, IR_CMP_GT_I64, IR_CMP_GE_I64
                };
                uint16_t res = emit_ir(R, cmpmap[cmp], KT_T_BOOL, lr, rr, 0, -1);
                int b = 0;
                switch (cmp) {
                    case Py_LT: b = (lv < rv); break;
                    case Py_LE: b = (lv <= rv); break;
                    case Py_EQ: b = (lv == rv); break;
                    case Py_NE: b = (lv != rv); break;
                    case Py_GT: b = (lv > rv); break;
                    case Py_GE: b = (lv >= rv); break;
                }
                sf_push(f, b ? PyStackRef_True : PyStackRef_False, sv_bool(res));
                PyStackRef_CLOSE(l_cr); PyStackRef_CLOSE(r_cr);
                f->pc = next_pc;
                return 0;
            }
            /* None == x / x == None / None != x (Richards uses _NO_WORK == packet everywhere!) */
            if ((cmp == Py_EQ || cmp == Py_NE) && (lo == Py_None || ro == Py_None)) {
                /* Only safe if the other side is None OR a type whose __eq__ is object.__eq__ (no override) */
                PyObject *other = (lo == Py_None) ? ro : lo;
                if (other == Py_None || Py_TYPE(other)->tp_richcompare == PyBaseObject_Type.tp_richcompare) {
                    _PyStackRef r_cr, l_cr; ShadowVal r_sv, l_sv;
                    sf_pop(f, &r_cr, &r_sv);
                    sf_pop(f, &l_cr, &l_sv);
                    uint16_t lr = ensure_obj(R, &l_sv);
                    uint16_t rr = ensure_obj(R, &r_sv);
                    if (other != Py_None) {
                        uint16_t oref = (lo == Py_None) ? rr : lr;
                        PyTypeObject *otp = Py_TYPE(other);
                        emit_guard(R, IR_GUARD_TYPE, oref, KT_REF_NONE, (uint64_t)(uintptr_t)otp);
                        if (otp->tp_version_tag != 0)
                            emit_type_ver_guard(R, oref, otp);
                    }
                    uint16_t res = emit_ir(R, (cmp == Py_EQ) ? IR_CMP_IS : IR_CMP_IS_NOT,
                                           KT_T_BOOL, lr, rr, 0, -1);
                    int b = (cmp == Py_EQ) ? (lo == ro) : (lo != ro);
                    sf_push(f, b ? PyStackRef_True : PyStackRef_False, sv_bool(res));
                    PyStackRef_CLOSE(l_cr); PyStackRef_CLOSE(r_cr);
                    f->pc = next_pc;
                    return 0;
                }
            }
            R->aborted = 1;
            return -1;
        }

        case CONTAINS_OP: {
            PyObject *cont = cf_peek(f, 1);
            PyObject *key  = cf_peek(f, 2);
            if (!cont || !key) { R->aborted = 1; return -1; }
            if (PyDict_Check(cont) &&
                (PyDict_CheckExact(cont) ||
                 _PyType_Lookup(Py_TYPE(cont), &_Py_ID(__contains__)) ==
                 _PyType_Lookup(&PyDict_Type, &_Py_ID(__contains__))) &&
                PyUnicode_CheckExact(key)) {
                _PyStackRef c_cr, k_cr; ShadowVal c_sv, k_sv;
                sf_pop(f, &c_cr, &c_sv);
                sf_pop(f, &k_cr, &k_sv);
                uint16_t cref = ensure_obj(R, &c_sv);
                uint16_t kref = ensure_obj(R, &k_sv);
                emit_guard(R, IR_GUARD_TYPE, cref, KT_REF_NONE, (uint64_t)(uintptr_t)Py_TYPE(cont));
                if (!PyDict_CheckExact(cont)) {
                    emit_type_ver_guard(R, cref, Py_TYPE(cont));
                }
                int has = PyDict_Contains(cont, key) == 1;
                uint32_t dver = _PyDict_GetKeysVersionForCurrentState(_PyInterpreterState_GET(), (PyDictObject *)cont);
                uint16_t res;
                if (dver != 0 && ((PyDictObject *)cont)->ma_values == NULL &&
                    c_sv.const_obj == cont && k_sv.const_obj == key) {
                    emit_guard(R, IR_GUARD_DICT_KEYS_VER, cref, KT_REF_NONE, dver);
                    res = emit_const_bool(R, oparg ? !has : has);
                } else {
                    res = emit_ir(R, IR_DICT_CONTAINS_STR, KT_T_BOOL, cref, kref, 0, -1);
                    if (oparg) res = emit_ir(R, IR_NOT_BOOL, KT_T_BOOL, res, KT_REF_NONE, 0, -1);
                }
                int b = oparg ? !has : has;
                sf_push(f, b ? PyStackRef_True : PyStackRef_False, sv_bool(res));
                PyStackRef_CLOSE(c_cr); PyStackRef_CLOSE(k_cr);
                f->pc = next_pc;
                return 0;
            }
            R->aborted = 1;
            return -1;
        }

        case TO_BOOL: {
            PyObject *o = cf_peek(f, 1);
            if (!o) { R->aborted = 1; return -1; }
            _PyStackRef cr; ShadowVal sv;
            sf_pop(f, &cr, &sv);
            uint16_t br;
            int b;
            if (sv.type != KT_T_BOOL && sv.type != KT_T_INT && (o == Py_True || o == Py_False)) {
                /* Direct pointer identity guard on Py_True / Py_False (3 insts, zero ob_type chase!) */
                uint16_t oref = ensure_obj(R, &sv);
                emit_guard(R, IR_GUARD_OBJ_EQ, oref, KT_REF_NONE, (uint64_t)(uintptr_t)o);
                b = (o == Py_True) ? 1 : 0;
                br = emit_const_bool(R, b);
            } else {
                br = ensure_bool(R, &sv, o);
                b = PyObject_IsTrue(o) > 0;
            }
            sf_push(f, b ? PyStackRef_True : PyStackRef_False, sv_bool(br));
            PyStackRef_CLOSE(cr);
            f->pc = next_pc;
            return 0;
        }

        case UNARY_NOT: {
            PyObject *o = cf_peek(f, 1);
            if (!o) { R->aborted = 1; return -1; }
            _PyStackRef cr; ShadowVal sv;
            sf_pop(f, &cr, &sv);
            uint16_t nr;
            int b;
            if (sv.type != KT_T_BOOL && sv.type != KT_T_INT && (o == Py_True || o == Py_False)) {
                uint16_t oref = ensure_obj(R, &sv);
                emit_guard(R, IR_GUARD_OBJ_EQ, oref, KT_REF_NONE, (uint64_t)(uintptr_t)o);
                b = (o == Py_True) ? 0 : 1;
                nr = emit_const_bool(R, b);
            } else {
                uint16_t br = ensure_bool(R, &sv, o);
                nr = emit_ir(R, IR_NOT_BOOL, KT_T_BOOL, br, KT_REF_NONE, 0, -1);
                b = !(PyObject_IsTrue(o) > 0);
            }
            sf_push(f, b ? PyStackRef_True : PyStackRef_False, sv_bool(nr));
            PyStackRef_CLOSE(cr);
            f->pc = next_pc;
            return 0;
        }

        case POP_JUMP_IF_FALSE:
        case POP_JUMP_IF_TRUE: {
            PyObject *o = cf_peek(f, 1);
            if (!o) { R->aborted = 1; return -1; }
            int is_true = (o == Py_True);
            int jump = (base_op == POP_JUMP_IF_TRUE) ? is_true : !is_true;
            /* Emit guard BEFORE popping so snapshot at instr_pc has condition on stack! */
            ShadowVal *top_sv = &f->slots[f->nlocals + f->sp - 1];
            int known_match = (top_sv->type == KT_T_BOOL && top_sv->ref < R->tr->n_ir &&
                               R->tr->ir[top_sv->ref].op == IR_CONST_BOOL &&
                               ((R->tr->ir[top_sv->ref].aux != 0) == is_true));
            if (!known_match) {
                uint16_t br = ensure_bool(R, top_sv, o);
                emit_guard(R, is_true ? IR_GUARD_TRUE : IR_GUARD_FALSE, br, KT_REF_NONE, 0);
            }
            sf_pop(f, NULL, NULL);
            if (jump) {
                f->pc = next_pc + oparg;
            } else {
                f->pc = next_pc + (bc[next_pc].op.code == NOT_TAKEN ? 1 : 0);
            }
            return 0;
        }

        case POP_JUMP_IF_NONE:
        case POP_JUMP_IF_NOT_NONE: {
            PyObject *o = cf_peek(f, 1);
            if (!o) { R->aborted = 1; return -1; }
            int is_none = (o == Py_None);
            int jump = (base_op == POP_JUMP_IF_NONE) ? is_none : !is_none;
            ShadowVal *top_sv = &f->slots[f->nlocals + f->sp - 1];
            uint16_t oref = ensure_obj(R, top_sv);
            emit_guard(R, is_none ? IR_GUARD_OBJ_EQ : IR_GUARD_OBJ_NE,
                       oref, KT_REF_NONE, (uint64_t)(uintptr_t)Py_None);
            sf_pop(f, NULL, NULL);
            if (jump) {
                f->pc = next_pc + oparg;
            } else {
                f->pc = next_pc + (bc[next_pc].op.code == NOT_TAKEN ? 1 : 0);
            }
            return 0;
        }

        case JUMP_FORWARD:
            f->pc = next_pc + oparg;
            return 0;

        case JUMP_BACKWARD:
        case JUMP_BACKWARD_NO_INTERRUPT:
            /* Poll eval_breaker on backedges (skip inside 1-item pure virtual generator) */
            if (!R->vgen_active) {
                emit_guard(R, IR_GUARD_EVAL_BREAKER, KT_REF_NONE, KT_REF_NONE, 0);
            }
            f->pc = next_pc - oparg;
            return 0;

        case GET_ITER: {
            PyObject *it_o = cf_peek(f, 1);
            if (!it_o) { R->aborted = 1; return -1; }
            _PyStackRef cr; ShadowVal sv;
            sf_pop(f, &cr, &sv);

            if (sv.vkind == VK_CHAIN1 || sv.vkind == VK_EMPTY_ITER) {
                /* iter(iterator) is iterator! */
                sf_push(f, cr, sv);
                sf_push(f, PyStackRef_NULL, sv_null());
                f->pc = next_pc;
                return 0;
            }

            if (sv.vkind == VK_REV_LIST) {
                /* Virtual reversed(list): keep VK_REV_LIST with vb = cur_idx = len(list) - 1 */
                uint16_t len_r = emit_ir(R, IR_LIST_LEN, KT_T_INT, sv.va, KT_REF_NONE, 0, -1);
                uint16_t start_r = emit_ir(R, IR_SUB_I64, KT_T_INT, len_r, emit_const_int(R, 1), 0, -1);
                sv.vb = start_r;
                sf_push(f, cr, sv);
                sf_push(f, PyStackRef_NULL, sv_null());
                f->pc = next_pc;
                return 0;
            }

            _PyStackRef idx_cr = PyStackRef_NULL;
            _PyStackRef iter_cr = _PyEval_GetIter(cr, &idx_cr, oparg);
            if (PyStackRef_IsError(iter_cr)) { R->aborted = 1; return -1; }

            if (PyStackRef_IsTaggedInt(idx_cr)) {
                /* 3.15 two-slot virtual iteration over range / list / tuple / str! */
                sf_push(f, iter_cr, sv);
                sf_push(f, idx_cr, sv_tagint(emit_const_int(R, 0)));
            } else if (sv.vkind == VK_RANGE) {
                /* Virtual range iterator when GET_ITER has oparg==0 (e.g. Richards worker range(4)) */
                sv.vkind = VK_RANGE_ITER;
                sf_push(f, iter_cr, sv);
                sf_push(f, PyStackRef_NULL, sv_null());
            } else if (PyList_Check(it_o)) {
                /* Virtual list iterator when GET_ITER has oparg==0 (e.g. Django nodelist_loop/filters) */
                uint16_t lref = ensure_obj(R, &sv);
                emit_guard(R, IR_GUARD_TYPE, lref, KT_REF_NONE, (uint64_t)(uintptr_t)Py_TYPE(it_o));
                ShadowVal lsv = sv_null();
                lsv.type = KT_T_VIRT;
                lsv.vkind = VK_LIST_ITER;
                lsv.va = lref;
                lsv.vb = emit_const_int(R, 0);
                sf_push(f, iter_cr, lsv);
                sf_push(f, PyStackRef_NULL, sv_null());
            } else if (PyTuple_CheckExact(it_o) && R->depth > 0) {
                /* Virtual tuple iterator inside inlined callee (e.g. Variable._resolve_lookup self.lookups) */
                uint16_t tref = ensure_obj(R, &sv);
                emit_guard(R, IR_GUARD_TYPE, tref, KT_REF_NONE, (uint64_t)(uintptr_t)&PyTuple_Type);
                if (sv.const_obj != it_o) {
                    emit_guard(R, IR_GUARD_OBJ_EQ, tref, KT_REF_NONE, (uint64_t)(uintptr_t)it_o);
                }
                pin_obj(R->tr, it_o);
                ShadowVal tsv = sv_null();
                tsv.type = KT_T_VIRT;
                tsv.vkind = VK_TUPLE_ITER;
                tsv.const_obj = it_o;
                tsv.vstep = 0;
                sf_push(f, iter_cr, tsv);
                sf_push(f, PyStackRef_NULL, sv_null());
            } else {
                /* Non-virtual iterator: leave concrete (iter_cr, NULL) on frame and abort trace cleanly */
                sf_push(f, iter_cr, sv_null());
                sf_push(f, PyStackRef_NULL, sv_null());
                f->pc = next_pc;
                R->aborted = 1;
                return -1;
            }
            f->pc = next_pc;
            return 0;
        }

        case FOR_ITER: {
            _PyStackRef idx_cr = cf_sp(f)[-1];
            _PyStackRef it_cr  = cf_sp(f)[-2];
            ShadowVal *idx_sv  = &f->slots[f->nlocals + f->sp - 1];
            ShadowVal *it_sv   = &f->slots[f->nlocals + f->sp - 2];
            PyObject *it_o = PyStackRef_AsPyObjectBorrow(it_cr);

            /* Case 0a: virtual range_iterator (GET_ITER oparg==0 on VK_RANGE) */
            if (it_sv->vkind == VK_RANGE_ITER && !PyStackRef_IsTaggedInt(idx_cr)) {
                uint16_t cur_r = it_sv->va;
                PyObject *item = PyIter_Next(it_o);
                if (PyErr_Occurred()) { PyErr_Clear(); R->aborted = 1; return -1; }
                if (item == NULL) {
                    emit_guard(R, IR_GUARD_INT_GE, cur_r, it_sv->vb, 0);
                    f->pc = next_pc + oparg + 1;
                    return 0;
                }
                emit_guard(R, IR_GUARD_INT_LT, cur_r, it_sv->vb, 0);
                it_sv->va = emit_ir(R, IR_ADD_I64, KT_T_INT, cur_r, emit_const_int(R, 1), 0, -1);
                sf_push(f, PyStackRef_FromPyObjectSteal(item), sv_int(cur_r));
                f->pc = next_pc;
                return 0;
            }

            /* Case 0b: virtual list_iterator (GET_ITER oparg==0 on PyList_Check) */
            if (it_sv->vkind == VK_LIST_ITER && !PyStackRef_IsTaggedInt(idx_cr)) {
                uint16_t lref = it_sv->va;
                uint16_t cur_r = it_sv->vb;
                uint16_t len_r = emit_ir(R, IR_LIST_LEN, KT_T_INT, lref, KT_REF_NONE, 0, -1);
                PyObject *item = PyIter_Next(it_o);
                if (PyErr_Occurred()) { PyErr_Clear(); R->aborted = 1; return -1; }
                if (item == NULL) {
                    emit_guard(R, IR_GUARD_INT_GE, cur_r, len_r, 0);
                    f->pc = next_pc + oparg + 1;
                    return 0;
                }
                emit_guard(R, IR_GUARD_INT_LT, cur_r, len_r, 0);
                int gi = rec_make_guard(R);
                uint16_t elem = emit_ir(R, IR_LIST_GET, KT_T_OBJ, lref, cur_r, 0, gi);
                if (gi >= 0 && elem != KT_REF_NONE) R->tr->guards[gi].ir_idx = elem;
                it_sv->vb = emit_ir(R, IR_ADD_I64, KT_T_INT, cur_r, emit_const_int(R, 1), 0, -1);
                sf_push(f, PyStackRef_FromPyObjectSteal(item), sv_obj(elem, NULL));
                f->pc = next_pc;
                return 0;
            }

            /* Case 0c: virtual tuple_iterator (unrolled constant tuple inside callee) */
            if (it_sv->vkind == VK_TUPLE_ITER && !PyStackRef_IsTaggedInt(idx_cr) && it_sv->const_obj) {
                PyObject *item = PyIter_Next(it_o);
                if (PyErr_Occurred()) { PyErr_Clear(); R->aborted = 1; return -1; }
                if (item == NULL) {
                    f->pc = next_pc + oparg + 1;
                    return 0;
                }
                PyObject *elem_o = PyTuple_GET_ITEM(it_sv->const_obj, it_sv->vstep);
                it_sv->vstep++;
                uint16_t elem = emit_const_obj(R, elem_o);
                sf_push(f, PyStackRef_FromPyObjectSteal(item), sv_obj(elem, elem_o));
                f->pc = next_pc;
                return 0;
            }

            /* Case 0d: virtual reversed(list) (e.g. Context.__getitem__)! */
            if (it_sv->vkind == VK_REV_LIST && !PyStackRef_IsTaggedInt(idx_cr)) {
                uint16_t lref = it_sv->va;
                uint16_t cur_r = it_sv->vb;
                PyObject *item = PyIter_Next(it_o);
                if (PyErr_Occurred()) { PyErr_Clear(); R->aborted = 1; return -1; }
                if (item == NULL) {
                    emit_guard(R, IR_GUARD_INT_LT, cur_r, emit_const_int(R, 0), 0);
                    f->pc = next_pc + oparg + 1;
                    return 0;
                }
                emit_guard(R, IR_GUARD_INT_GE, cur_r, emit_const_int(R, 0), 0);
                int gi = rec_make_guard(R);
                uint16_t elem = emit_ir(R, IR_LIST_GET, KT_T_OBJ, lref, cur_r, 0, gi);
                if (gi >= 0 && elem != KT_REF_NONE) R->tr->guards[gi].ir_idx = elem;
                uint16_t nxt = emit_ir(R, IR_SUB_I64, KT_T_INT, cur_r, emit_const_int(R, 1), 0, -1);
                it_sv->vb = nxt;
                sf_push(f, PyStackRef_FromPyObjectSteal(item), sv_obj(elem, NULL));
                f->pc = next_pc;
                return 0;
            }

            /* Case 0e: virtual empty iterator */
            if (it_sv->vkind == VK_EMPTY_ITER && !PyStackRef_IsTaggedInt(idx_cr)) {
                f->pc = next_pc + oparg + 1;
                return 0;
            }

            /* Case 0f: virtual 1-element chain iterator (e.g. itertools.chain((x,), {}.values())) */
            if (it_sv->vkind == VK_CHAIN1 && !PyStackRef_IsTaggedInt(idx_cr)) {
                PyObject *item = PyIter_Next(it_o);
                if (PyErr_Occurred()) { PyErr_Clear(); R->aborted = 1; return -1; }
                if (item == NULL || it_sv->vstep >= 1) {
                    Py_XDECREF(item);
                    f->pc = next_pc + oparg + 1;
                    return 0;
                }
                it_sv->vstep = 1;
                ShadowVal esv = (it_sv->vta == KT_T_INT) ? sv_int(it_sv->va) : sv_obj(it_sv->va, NULL);
                sf_push(f, PyStackRef_FromPyObjectSteal(item), esv);
                f->pc = next_pc;
                return 0;
            }

            /* Case 0g: pure virtual generator expression (e.g. for x in (expr for a in chain)) */
            if (it_sv->vkind == VK_GEN && !PyStackRef_IsTaggedInt(idx_cr) &&
                !R->vgen_active && R->vgen_has_saved) {
                _PyStackRef v_cr = PyStackRef_NULL;
                ShadowVal v_sv = sv_null();
                int s = vgen_step_once(R, f, &v_cr, &v_sv);
                if (s < 0) return -1;
                PyObject *citem = PyIter_Next(it_o);
                if (PyErr_Occurred()) {
                    PyErr_Clear();
                    PyStackRef_XCLOSE(v_cr);
                    R->aborted = 1;
                    return -1;
                }
                if (s == 1 && citem != NULL) {
                    PyStackRef_XCLOSE(v_cr);
                    it_sv->vstep++;
                    sf_push(f, PyStackRef_FromPyObjectSteal(citem), v_sv);
                    f->pc = next_pc;
                    return 0;
                }
                if (s == 0 && citem == NULL) {
                    f->pc = next_pc + oparg + 1;
                    return 0;
                }
                Py_XDECREF(citem);
                PyStackRef_XCLOSE(v_cr);
                R->aborted = 1;
                return -1;
            }

            /* Case 1: 3.15 2-slot virtual range/list/tuple iteration! */
            if (PyStackRef_IsTaggedInt(idx_cr)) {
                intptr_t cur_idx = PyStackRef_UntagInt(idx_cr);
                if (it_sv->vkind == VK_RANGE) {
                    /* Virtual range(start=va, stop=vb, step=vstep)! */
                    uint16_t cur_r = idx_sv->ref;
                    _PyStackRef new_idx = idx_cr;
                    _PyStackRef item = _PyForIter_VirtualIteratorNext(R->tstate, f->cf, it_cr, &new_idx);
                    if (PyStackRef_IsError(item)) { R->aborted = 1; return -1; }
                    if (!PyStackRef_IsValid(item)) {
                        emit_guard(R, IR_GUARD_INT_GE, cur_r, it_sv->vb, 0);
                        f->pc = next_pc + oparg + 1;
                        return 0;
                    }
                    emit_guard(R, IR_GUARD_INT_LT, cur_r, it_sv->vb, 0);
                    uint16_t one = emit_const_int(R, 1);
                    uint16_t nxt = emit_ir(R, IR_ADD_I64, KT_T_INT, cur_r, one, 0, -1);
                    f->cf->localsplus[f->nlocals + f->sp - 1] = new_idx;
                    f->slots[f->nlocals + f->sp - 1] = sv_tagint(nxt);
                    if (R->depth == 0) R->root_dirty[f->nlocals + f->sp - 1] = 1;
                    sf_push(f, item, sv_int(cur_r));
                    f->pc = next_pc;
                    return 0;
                }
                if (it_sv->vkind == VK_EMPTY_LIST) {
                    f->pc = next_pc + oparg + 1;
                    return 0;
                }
                if (PyList_Check(it_o)) {
                    uint16_t lref = ensure_obj(R, it_sv);
                    uint16_t cur_r = idx_sv->ref;
                    emit_guard(R, IR_GUARD_TYPE, lref, KT_REF_NONE, (uint64_t)(uintptr_t)Py_TYPE(it_o));
                    uint16_t len_r = emit_ir(R, IR_LIST_LEN, KT_T_INT, lref, KT_REF_NONE, 0, -1);
                    _PyStackRef new_idx = idx_cr;
                    _PyStackRef item = _PyForIter_VirtualIteratorNext(R->tstate, f->cf, it_cr, &new_idx);
                    if (PyStackRef_IsError(item)) { R->aborted = 1; return -1; }
                    if (!PyStackRef_IsValid(item)) {
                        emit_guard(R, IR_GUARD_INT_GE, cur_r, len_r, 0);
                        f->pc = next_pc + oparg + 1;
                        return 0;
                    }
                    emit_guard(R, IR_GUARD_INT_LT, cur_r, len_r, 0);
                    int gi = rec_make_guard(R);
                    uint16_t elem = emit_ir(R, IR_LIST_GET, KT_T_OBJ, lref, cur_r, 0, gi);
                    if (gi >= 0 && elem != KT_REF_NONE) R->tr->guards[gi].ir_idx = elem;
                    uint16_t nxt = emit_ir(R, IR_ADD_I64, KT_T_INT, cur_r, emit_const_int(R, 1), 0, -1);
                    f->cf->localsplus[f->nlocals + f->sp - 1] = new_idx;
                    f->slots[f->nlocals + f->sp - 1] = sv_tagint(nxt);
                    if (R->depth == 0) R->root_dirty[f->nlocals + f->sp - 1] = 1;
                    sf_push(f, item, sv_obj(elem, NULL));
                    f->pc = next_pc;
                    return 0;
                }
                if (PyTuple_CheckExact(it_o) && R->depth > 0) {
                    uint16_t tref = ensure_obj(R, it_sv);
                    uint16_t cur_r = idx_sv->ref;
                    emit_guard(R, IR_GUARD_TYPE, tref, KT_REF_NONE, (uint64_t)(uintptr_t)&PyTuple_Type);
                    emit_guard(R, IR_GUARD_INT_EQ, cur_r, emit_const_int(R, (int64_t)cur_idx), 0);
                    Py_ssize_t tlen = PyTuple_GET_SIZE(it_o);
                    _PyStackRef new_idx = idx_cr;
                    _PyStackRef item = _PyForIter_VirtualIteratorNext(R->tstate, f->cf, it_cr, &new_idx);
                    if (PyStackRef_IsError(item)) { R->aborted = 1; return -1; }
                    if (!PyStackRef_IsValid(item)) {
                        if (it_sv->const_obj != it_o) {
                            emit_guard(R, IR_GUARD_OBJ_EQ, tref, KT_REF_NONE, (uint64_t)(uintptr_t)it_o);
                        }
                        f->pc = next_pc + oparg + 1;
                        return 0;
                    }
                    /* Guard tuple identity when unrolling small tuples like self.lookups */
                    if (it_sv->const_obj != it_o) {
                        emit_guard(R, IR_GUARD_OBJ_EQ, tref, KT_REF_NONE, (uint64_t)(uintptr_t)it_o);
                    }
                    PyObject *elem_o = PyTuple_GET_ITEM(it_o, cur_idx);
                    uint16_t elem = emit_const_obj(R, elem_o);
                    uint16_t nxt = emit_ir(R, IR_ADD_I64, KT_T_INT, cur_r, emit_const_int(R, 1), 0, -1);
                    f->cf->localsplus[f->nlocals + f->sp - 1] = new_idx;
                    f->slots[f->nlocals + f->sp - 1] = sv_tagint(nxt);
                    sf_push(f, item, sv_obj(elem, elem_o));
                    (void)tlen;
                    f->pc = next_pc;
                    return 0;
                }
                (void)cur_idx;
            }

            /* Case 2: enumerate(range) — virtual 2-tuple (i, val), zero tuple alloc! */
            if (Py_IS_TYPE(it_o, &PyEnum_Type)) {
                int64_t e_idx = 0, e_val = 0;
                if (kt_rt_enum_step_range(it_o, &e_idx, &e_val)) {
                    uint16_t eref = ensure_obj(R, it_sv);
                    int gi = rec_make_guard(R);
                    uint16_t step_r = emit_ir(R, IR_ENUM_STEP_RANGE, KT_T_VOID, eref, KT_REF_NONE, 0, gi);
                    if (gi >= 0 && step_r != KT_REF_NONE) R->tr->guards[gi].ir_idx = step_r;
                    uint16_t idx_r = emit_ir(R, IR_ENUM_GET_IDX, KT_T_INT, step_r, KT_REF_NONE, 0, -1);
                    uint16_t val_r = emit_ir(R, IR_ENUM_GET_VAL, KT_T_INT, step_r, KT_REF_NONE, 0, -1);
                    /* Concrete 2-tuple for recorder concrete stack */
                    PyObject *tup = PyTuple_New(2);
                    PyTuple_SET_ITEM(tup, 0, PyLong_FromLongLong((long long)e_idx));
                    PyTuple_SET_ITEM(tup, 1, PyLong_FromLongLong((long long)e_val));
                    ShadowVal vsv = sv_null();
                    vsv.type = KT_T_VIRT;
                    vsv.vkind = VK_TUPLE2;
                    vsv.va = idx_r; vsv.vta = KT_T_INT;
                    vsv.vb = val_r; vsv.vtb = KT_T_INT;
                    sf_push(f, PyStackRef_FromPyObjectSteal(tup), vsv);
                    f->pc = next_pc;
                    return 0;
                }
                PyObject *e_obj = NULL;
                if (kt_rt_enum_step_list(it_o, &e_idx, &e_obj)) {
                    uint16_t eref = ensure_obj(R, it_sv);
                    int gi = rec_make_guard(R);
                    uint16_t step_r = emit_ir(R, IR_ENUM_STEP_LIST, KT_T_VOID, eref, KT_REF_NONE, 0, gi);
                    if (gi >= 0 && step_r != KT_REF_NONE) R->tr->guards[gi].ir_idx = step_r;
                    uint16_t idx_r = emit_ir(R, IR_ENUM_GET_IDX, KT_T_INT, step_r, KT_REF_NONE, 0, -1);
                    uint16_t val_r = emit_ir(R, IR_ENUM_GET_VAL, KT_T_OBJ, step_r, KT_REF_NONE, 0, -1);
                    PyObject *tup = PyTuple_New(2);
                    PyTuple_SET_ITEM(tup, 0, PyLong_FromLongLong((long long)e_idx));
                    PyTuple_SET_ITEM(tup, 1, Py_NewRef(e_obj));
                    ShadowVal vsv = sv_null();
                    vsv.type = KT_T_VIRT;
                    vsv.vkind = VK_TUPLE2;
                    vsv.va = idx_r; vsv.vta = KT_T_INT;
                    vsv.vb = val_r; vsv.vtb = KT_T_OBJ;
                    sf_push(f, PyStackRef_FromPyObjectSteal(tup), vsv);
                    f->pc = next_pc;
                    return 0;
                }
            }

            R->aborted = 1;
            return -1;
        }

        case END_FOR:
            sf_pop(f, NULL, NULL);
            f->pc = next_pc;
            return 0;

        case POP_ITER:
            sf_pop(f, NULL, NULL);
            sf_pop(f, NULL, NULL);
            f->pc = next_pc;
            return 0;

        case UNPACK_SEQUENCE: {
            if (oparg == 2) {
                ShadowVal *top_sv = &f->slots[f->nlocals + f->sp - 1];
                PyObject *top_o = cf_peek(f, 1);
                if (top_sv->vkind == VK_TUPLE2 && top_o && PyTuple_CheckExact(top_o)) {
                    /* Virtual 2-tuple unpack — ZERO instructions emitted! */
                    _PyStackRef cr; ShadowVal sv;
                    sf_pop(f, &cr, &sv);
                    PyObject *o0 = PyTuple_GET_ITEM(top_o, 0);
                    PyObject *o1 = PyTuple_GET_ITEM(top_o, 1);
                    /* Note: UNPACK_SEQUENCE pushes right-to-left (item[1] first, item[0] on top) */
                    ShadowVal sv1 = (sv.vtb == KT_T_INT) ? sv_int(sv.vb) : sv_obj(sv.vb, NULL);
                    ShadowVal sv0 = (sv.vta == KT_T_INT) ? sv_int(sv.va) : sv_obj(sv.va, NULL);
                    sf_push(f, PyStackRef_FromPyObjectNew(o1), sv1);
                    sf_push(f, PyStackRef_FromPyObjectNew(o0), sv0);
                    PyStackRef_CLOSE(cr);
                    f->pc = next_pc;
                    return 0;
                }
                if (top_o && PyTuple_CheckExact(top_o) && PyTuple_GET_SIZE(top_o) == 2) {
                    _PyStackRef cr; ShadowVal sv;
                    sf_pop(f, &cr, &sv);
                    uint16_t tref = ensure_obj(R, &sv);
                    emit_guard(R, IR_GUARD_TYPE, tref, KT_REF_NONE, (uint64_t)(uintptr_t)&PyTuple_Type);
                    uint16_t r0 = emit_ir(R, IR_TUPLE_GET, KT_T_OBJ, tref, KT_REF_NONE, 0, -1);
                    uint16_t r1 = emit_ir(R, IR_TUPLE_GET, KT_T_OBJ, tref, KT_REF_NONE, 1, -1);
                    sf_push(f, PyStackRef_FromPyObjectNew(PyTuple_GET_ITEM(top_o, 1)), sv_obj(r1, NULL));
                    sf_push(f, PyStackRef_FromPyObjectNew(PyTuple_GET_ITEM(top_o, 0)), sv_obj(r0, NULL));
                    PyStackRef_CLOSE(cr);
                    f->pc = next_pc;
                    return 0;
                }
            }
            R->aborted = 1;
            return -1;
        }

        case BUILD_TUPLE: {
            if (oparg >= 0 && oparg <= 8) {
                int all_const = 1;
                for (int i = 0; i < oparg; i++) {
                    ShadowVal *sv = &f->slots[f->nlocals + f->sp - 1 - i];
                    if (sv->const_obj == NULL) { all_const = 0; break; }
                }
                if (all_const) {
                    PyObject *tup = PyTuple_New(oparg);
                    if (!tup) { R->aborted = 1; return -1; }
                    for (int i = oparg - 1; i >= 0; i--) {
                        _PyStackRef cr; ShadowVal sv;
                        sf_pop(f, &cr, &sv);
                        PyTuple_SET_ITEM(tup, i, PyStackRef_AsPyObjectSteal(cr));
                    }
                    uint16_t tref = emit_const_obj(R, tup);
                    sf_push(f, PyStackRef_FromPyObjectSteal(tup), sv_obj(tref, tup));
                    f->pc = next_pc;
                    return 0;
                }
            }
            R->aborted = 1;
            return -1;
        }

        case BUILD_LIST: {
            if (oparg == 0) {
                PyObject *l = PyList_New(0);
                ShadowVal sv = sv_null();
                sv.type = KT_T_VIRT;
                sv.vkind = VK_EMPTY_LIST;
                sf_push(f, PyStackRef_FromPyObjectSteal(l), sv);
                f->pc = next_pc;
                return 0;
            }
            if (oparg == 1) {
                _PyStackRef v_cr; ShadowVal v_sv;
                sf_pop(f, &v_cr, &v_sv);
                PyObject *l = PyList_New(1);
                if (!l) { sf_push(f, v_cr, v_sv); R->aborted = 1; return -1; }
                PyList_SET_ITEM(l, 0, PyStackRef_AsPyObjectSteal(v_cr));
                ShadowVal sv = sv_null();
                sv.type = KT_T_VIRT;
                sv.vkind = VK_LIST1;
                sv.va = (v_sv.type == KT_T_INT) ? v_sv.ref : ensure_obj(R, &v_sv);
                sv.vta = (v_sv.type == KT_T_INT) ? KT_T_INT : KT_T_OBJ;
                sf_push(f, PyStackRef_FromPyObjectSteal(l), sv);
                f->pc = next_pc;
                return 0;
            }
            R->aborted = 1;
            return -1;
        }

        case LIST_EXTEND: {
            /* stack: list (-1 - oparg), iterable (-1) */
            _PyStackRef it_cr; ShadowVal it_sv;
            sf_pop(f, &it_cr, &it_sv);
            int lidx = f->nlocals + f->sp - oparg;
            PyObject *list_o = PyStackRef_AsPyObjectBorrow(f->cf->localsplus[lidx]);
            PyObject *it_o = PyStackRef_AsPyObjectBorrow(it_cr);
            ShadowVal *lsv = &f->slots[lidx];
            if (lsv->vkind == VK_LIST1 &&
                (it_sv.vkind == VK_EMPTY_LIST || it_sv.vkind == VK_EMPTY_TUPLE)) {
                /* Extending [x] with empty [] or () is a no-op! */
                PyStackRef_CLOSE(it_cr);
                f->pc = next_pc;
                return 0;
            }
            if (lsv->vkind == VK_EMPTY_LIST && it_sv.vkind == VK_TUPLE1) {
                /* Extending [] with (x,) -> [x] (VK_LIST1)! */
                PyList_Append(list_o, PyTuple_GET_ITEM(it_o, 0));
                lsv->vkind = VK_LIST1;
                lsv->va = it_sv.va;
                lsv->vta = it_sv.vta;
                PyStackRef_CLOSE(it_cr);
                f->pc = next_pc;
                return 0;
            }
            sf_push(f, it_cr, it_sv);
            R->aborted = 1;
            return -1;
        }

        case CALL_INTRINSIC_1: {
            if (oparg == INTRINSIC_LIST_TO_TUPLE) {
                _PyStackRef l_cr; ShadowVal l_sv;
                sf_pop(f, &l_cr, &l_sv);
                PyObject *lo = PyStackRef_AsPyObjectBorrow(l_cr);
                if (l_sv.vkind == VK_LIST1 && PyList_CheckExact(lo) && PyList_GET_SIZE(lo) == 1) {
                    PyObject *tup = PyTuple_New(1);
                    PyTuple_SET_ITEM(tup, 0, Py_NewRef(PyList_GET_ITEM(lo, 0)));
                    l_sv.vkind = VK_TUPLE1;
                    sf_push(f, PyStackRef_FromPyObjectSteal(tup), l_sv);
                    PyStackRef_CLOSE(l_cr);
                    f->pc = next_pc;
                    return 0;
                }
                if (l_sv.vkind == VK_EMPTY_LIST) {
                    PyObject *tup = PyTuple_New(0);
                    l_sv.vkind = VK_EMPTY_TUPLE;
                    sf_push(f, PyStackRef_FromPyObjectSteal(tup), l_sv);
                    PyStackRef_CLOSE(l_cr);
                    f->pc = next_pc;
                    return 0;
                }
                sf_push(f, l_cr, l_sv);
            }
            R->aborted = 1;
            return -1;
        }

        case BUILD_MAP: {
            if (oparg == 0) {
                PyObject *d = PyDict_New();
                ShadowVal sv = sv_null();
                sv.type = KT_T_VIRT;
                sv.vkind = VK_EMPTY_DICT;
                sf_push(f, PyStackRef_FromPyObjectSteal(d), sv);
                f->pc = next_pc;
                return 0;
            }
            R->aborted = 1;
            return -1;
        }

        case DICT_MERGE: {
            _PyStackRef m_cr; ShadowVal m_sv;
            sf_pop(f, &m_cr, &m_sv);
            int didx = f->nlocals + f->sp - oparg;
            if (f->slots[didx].vkind == VK_EMPTY_DICT && m_sv.vkind == VK_EMPTY_DICT) {
                PyStackRef_CLOSE(m_cr);
                f->pc = next_pc;
                return 0;
            }
            sf_push(f, m_cr, m_sv);
            R->aborted = 1;
            return -1;
        }

        case LIST_APPEND: {
            _PyStackRef v_cr; ShadowVal v_sv;
            sf_pop(f, &v_cr, &v_sv);
            int lidx = f->nlocals + f->sp - oparg;
            PyObject *list_o = PyStackRef_AsPyObjectBorrow(f->cf->localsplus[lidx]);
            PyObject *val_o  = PyStackRef_AsPyObjectBorrow(v_cr);
            uint16_t lref = ensure_obj(R, &f->slots[lidx]);
            uint16_t vref = ensure_obj(R, &v_sv);
            int gi = rec_make_guard(R);
            uint16_t r = emit_ir(R, IR_LIST_APPEND, KT_T_VOID, lref, vref, 0, gi);
            if (gi >= 0 && r != KT_REF_NONE) R->tr->guards[gi].ir_idx = r;
            PyList_Append(list_o, val_o);
            PyStackRef_CLOSE(v_cr);
            f->pc = next_pc;
            return 0;
        }

        case MAKE_FUNCTION: {
            PyObject *code_o = cf_peek(f, 1);
            ShadowVal *code_sv = &f->slots[f->nlocals + f->sp - 1];
            if (code_o && PyCode_Check(code_o) && code_sv->const_obj == code_o) {
                _PyStackRef c_cr; ShadowVal c_sv;
                sf_pop(f, &c_cr, &c_sv);
                PyObject *fn = PyFunction_New(code_o, f->cf->f_globals);
                if (!fn) { PyErr_Clear(); sf_push(f, c_cr, c_sv); R->aborted = 1; return -1; }
                _PyFunction_SetVersion((PyFunctionObject *)fn, ((PyCodeObject *)code_o)->co_version);
                uint16_t fref = emit_const_obj(R, fn);
                sf_push(f, PyStackRef_FromPyObjectSteal(fn), sv_obj(fref, fn));
                PyStackRef_CLOSE(c_cr);
                f->pc = next_pc;
                return 0;
            }
            R->aborted = 1;
            return -1;
        }

        case RETURN_GENERATOR: {
            if (R->vgen_active && R->depth == R->vgen_depth) {
                f->pc = next_pc;
                return 6;
            }
            R->aborted = 1;
            return -1;
        }

        case YIELD_VALUE: {
            if (R->vgen_active && R->depth == R->vgen_depth) {
                sf_pop(f, &R->vgen_val_cr, &R->vgen_val_sv);
                f->pc = next_pc;
                R->vgen_yielded = 1;
                return 3;
            }
            R->aborted = 1;
            return -1;
        }

        case CALL:
        case CALL_KW: {
            int is_kw = (base_op == CALL_KW);
            _PyStackRef kwn_cr = PyStackRef_NULL;
            PyObject *kwnames = NULL;
            if (is_kw) {
                kwn_cr = cf_sp(f)[-1];
                kwnames = PyStackRef_AsPyObjectBorrow(kwn_cr);
            }
            int kw_off = is_kw ? 1 : 0;
            _PyStackRef self_cr = cf_sp(f)[-1 - oparg - kw_off];
            _PyStackRef call_cr = cf_sp(f)[-2 - oparg - kw_off];
            PyObject *callable = PyStackRef_AsPyObjectBorrow(call_cr);
            int has_self = !PyStackRef_IsNull(self_cr);
            PyObject *self_o = has_self ? PyStackRef_AsPyObjectBorrow(self_cr) : NULL;

            if (R->vgen_active) {
                if (is_kw || has_self) { R->aborted = 1; return -1; }
                int pure_b = (callable == (PyObject *)&PyType_Type) ||
                             (PyCFunction_Check(callable) &&
                              (strcmp(((PyCFunctionObject *)callable)->m_ml->ml_name, "isinstance") == 0 ||
                               strcmp(((PyCFunctionObject *)callable)->m_ml->ml_name, "issubclass") == 0 ||
                               strcmp(((PyCFunctionObject *)callable)->m_ml->ml_name, "len") == 0 ||
                               strcmp(((PyCFunctionObject *)callable)->m_ml->ml_name, "hasattr") == 0));
                if (!pure_b) { R->aborted = 1; return -1; }
            }

            /* Unwrap bound method if called via CALL with self==NULL */
            int unwrapped_method = 0;
            if (!has_self && PyMethod_Check(callable)) {
                self_o = PyMethod_GET_SELF(callable);
                callable = PyMethod_GET_FUNCTION(callable);
                has_self = 1;
                unwrapped_method = 1;
            }

            /* 0. Virtual pure generator instantiation: genexpr(VK_CHAIN1 | VK_EMPTY_ITER)
             * In CPython 3.15, genexpr is called with either CALL 0 (self=arg0) or CALL 1 (self=NULL, arg0). */
            if (!is_kw && !unwrapped_method &&
                ((has_self && oparg == 0) || (!has_self && oparg == 1)) &&
                !R->vgen_active && !R->vgen_has_saved && PyFunction_Check(callable)) {
                PyFunctionObject *gfn = (PyFunctionObject *)callable;
                PyCodeObject *gcode = (PyCodeObject *)gfn->func_code;
                ShadowVal *a0_sv_p = &f->slots[f->nlocals + f->sp - 1];
                if ((gcode->co_flags & CO_GENERATOR) != 0 &&
                    gcode->co_argcount == 1 && gcode->co_kwonlyargcount == 0 &&
                    gcode->co_nlocalsplus < 24 &&
                    gfn->func_closure == NULL && gfn->func_defaults == NULL &&
                    gfn->func_kwdefaults == NULL &&
                    (a0_sv_p->vkind == VK_CHAIN1 || a0_sv_p->vkind == VK_EMPTY_ITER) &&
                    R->depth + 1 < KT_MAX_FRAMES) {
                    _PyStackRef a0_cr = PyStackRef_NULL, n_cr = PyStackRef_NULL, c_cr = PyStackRef_NULL;
                    ShadowVal a0_sv = sv_null(), n_sv = sv_null(), c_sv = sv_null();
                    sf_pop(f, &a0_cr, &a0_sv);
                    if (!has_self) sf_pop(f, &n_cr, &n_sv);
                    sf_pop(f, &c_cr, &c_sv);
                    PyObject *a0_o = PyStackRef_AsPyObjectBorrow(a0_cr);
                    PyObject *gargs[1] = { a0_o };
                    PyObject *gen_o = PyObject_Vectorcall(callable, gargs, 1, NULL);
                    PyObject *dup_tup = (a0_sv.vkind == VK_CHAIN1 && a0_sv.vstep == 0 && a0_sv.velem0)
                                        ? PyTuple_Pack(1, a0_sv.velem0)
                                        : PyTuple_New(0);
                    PyObject *dup_it = dup_tup ? PyObject_GetIter(dup_tup) : NULL;
                    Py_XDECREF(dup_tup);
                    if (gen_o && dup_it) {
                        /* Step prologue (RESUME / LOAD_FAST .0 / GET_ITER) up to RETURN_GENERATOR */
                        _PyStackRef gfref = PyStackRef_FromPyObjectNew(callable);
                        _PyInterpreterFrame *nf;
                        if (_PyThreadState_HasStackSpace(R->tstate, gcode->co_framesize)) {
                            nf = _PyFrame_PushUnchecked(R->tstate, gfref, 0, f->cf);
                        } else {
                            nf = _PyThreadState_PushFrame(R->tstate, gcode->co_framesize);
                            _PyFrame_Initialize(R->tstate, nf, gfref, NULL, gcode, 0, f->cf);
                        }
                        R->tstate->current_frame = nf;
                        R->tstate->py_recursion_remaining--;
                        R->depth++;
                        ShadowFrame *gf = &R->frames[R->depth];
                        memset(gf, 0, sizeof(*gf));
                        gf->cf = nf;
                        gf->code = gcode;
                        gf->func = gfn;
                        gf->func_ref = KT_REF_NONE;
                        gf->pc = 0;
                        gf->nlocals = gcode->co_nlocalsplus;
                        gf->sp = 0;
                        for (int s = 0; s < KT_MAX_SLOTS; s++) gf->slots[s] = sv_null();
                        nf->localsplus[0] = PyStackRef_FromPyObjectSteal(dup_it);
                        dup_it = NULL;
                        gf->slots[0] = a0_sv;
                        nf->instr_ptr = _PyFrame_GetBytecode(nf);
                        nf->stackpointer = nf->localsplus + gf->nlocals;

                        R->vgen_active = 1;
                        R->vgen_depth = R->depth;
                        int vrc = 0;
                        while (!R->aborted) {
                            vrc = rec_step(R);
                            if (vrc != 0) break;
                        }
                        int init_ok = (!R->aborted && vrc == 6 && gf->nlocals + gf->sp <= 32);
                        if (init_ok) {
                            pin_obj(R->tr, callable);
                            R->vgen_has_saved = 1;
                            R->vgen_saved_code = gcode;
                            R->vgen_saved_func = gfn;
                            R->vgen_saved_pc = gf->pc;
                            R->vgen_saved_nlocals = gf->nlocals;
                            R->vgen_saved_sp = gf->sp;
                            for (int s = 0; s < 32; s++) {
                                R->vgen_saved_slots[s] = sv_null();
                                R->vgen_saved_crs[s] = PyStackRef_NULL;
                            }
                            int tot = gf->nlocals + gf->sp;
                            for (int s = 0; s < tot; s++) {
                                R->vgen_saved_crs[s] = nf->localsplus[s];
                                nf->localsplus[s] = PyStackRef_NULL;
                                R->vgen_saved_slots[s] = gf->slots[s];
                            }
                        }
                        R->vgen_active = 0;
                        R->tstate->current_frame = f->cf;
                        _PyEval_FrameClearAndPop(R->tstate, nf);
                        R->tstate->py_recursion_remaining++;
                        R->depth--;

                        if (init_ok) {
                            ShadowVal gsv = sv_null();
                            gsv.type = KT_T_VIRT;
                            gsv.vkind = VK_GEN;
                            gsv.const_obj = callable;
                            gsv.va = (a0_sv.vkind == VK_CHAIN1 && a0_sv.vstep == 0) ? a0_sv.va : KT_REF_NONE;
                            gsv.vta = a0_sv.vta;
                            gsv.vstep = (a0_sv.vkind == VK_CHAIN1 && a0_sv.vstep == 0) ? 0 : 1;
                            sf_push(f, PyStackRef_FromPyObjectSteal(gen_o), gsv);
                            PyStackRef_CLOSE(a0_cr);
                            PyStackRef_CLOSE(c_cr);
                            f->pc = next_pc;
                            return 0;
                        }
                        R->aborted = 0;
                    }
                    PyErr_Clear();
                    Py_XDECREF(gen_o);
                    Py_XDECREF(dup_it);
                    sf_push(f, c_cr, c_sv);
                    if (!has_self) sf_push(f, n_cr, n_sv);
                    sf_push(f, a0_cr, a0_sv);
                }
            }

            /* 1. Inline Python Function! */
            if (PyFunction_Check(callable)) {
                PyFunctionObject *fn = (PyFunctionObject *)callable;
                ShadowVal *call_sv_p = &f->slots[f->nlocals + f->sp - 2 - oparg - kw_off];
                uint16_t fn_ref = ensure_obj(R, call_sv_p);
                /* A callable the trace holds keeps its function and self: compile
                 * them in. Any other is read at run time (see emit_func_shape_guard). */
                uint16_t live_fn = KT_REF_NONE, live_self = KT_REF_NONE;
                if (call_sv_p->const_obj == PyStackRef_AsPyObjectBorrow(call_cr)) {
                    emit_func_ver_guard(R, fn);
                } else {
                    live_fn = fn_ref;
                    if (unwrapped_method) {
                        emit_guard(R, IR_GUARD_TYPE, fn_ref, KT_REF_NONE, (uint64_t)(uintptr_t)&PyMethod_Type);
                        live_fn = emit_checked(R, IR_LOAD_INLINE_OBJ, KT_T_OBJ, fn_ref, KT_REF_NONE,
                                               offsetof(PyMethodObject, im_func));
                        live_self = emit_checked(R, IR_LOAD_INLINE_OBJ, KT_T_OBJ, fn_ref, KT_REF_NONE,
                                                 offsetof(PyMethodObject, im_self));
                    }
                    emit_func_shape_guard(R, live_fn, fn);
                }

                /* Pop kwnames, args, self, callable */
                if (is_kw) sf_pop(f, &kwn_cr, NULL);
                _PyStackRef acrs[16]; ShadowVal asvs[16];
                if (oparg > 16) { R->aborted = 1; return -1; }
                for (int i = oparg - 1; i >= 0; i--) sf_pop(f, &acrs[i], &asvs[i]);
                ShadowVal s_sv; _PyStackRef s_cr;
                sf_pop(f, &s_cr, &s_sv);
                ShadowVal c_sv; _PyStackRef c_cr;
                sf_pop(f, &c_cr, &c_sv);

                if (unwrapped_method) {
                    s_cr = PyStackRef_FromPyObjectNew(self_o);
                    s_sv = live_self != KT_REF_NONE ? sv_obj(live_self, NULL)
                                                    : sv_obj(emit_const_obj(R, self_o), self_o);
                }
                if (rec_enter_pyfunc(R, fn, live_fn, has_self, s_cr, s_sv, oparg, acrs, asvs,
                                     kwnames, next_pc, next_pc - instr_pc)) {
                    PyStackRef_CLOSE(c_cr);
                    if (is_kw) PyStackRef_CLOSE(kwn_cr);
                    return 0;
                }
                if (!is_kw && !has_self && oparg == 1) {
                    PyObject *a0_arr[1] = { PyStackRef_AsPyObjectBorrow(acrs[0]) };
                    PyObject *ro = PyObject_Vectorcall(callable, a0_arr, 1, NULL);
                    if (ro) {
                        uint16_t a0_r = ensure_obj(R, &asvs[0]);
                        int gi = rec_make_guard(R);
                        uint16_t res = emit_ir(R, IR_CALL_OBJ_1, KT_T_OBJ, fn_ref, a0_r, 0, gi);
                        if (gi >= 0 && res != KT_REF_NONE) R->tr->guards[gi].ir_idx = res;
                        sf_push(f, PyStackRef_FromPyObjectSteal(ro), sv_obj(res, NULL));
                        PyStackRef_CLOSE(acrs[0]);
                        PyStackRef_CLOSE(c_cr);
                        f->pc = next_pc;
                        return 0;
                    }
                }
                /* Could not inline, or the call raised — restore stack before aborting */
                if (unwrapped_method) PyStackRef_CLOSE(s_cr);
                sf_push(f, c_cr, c_sv);
                sf_push(f, unwrapped_method ? PyStackRef_NULL : s_cr, unwrapped_method ? sv_null() : s_sv);
                for (int i = 0; i < oparg; i++) sf_push(f, acrs[i], asvs[i]);
                if (is_kw) sf_push(f, kwn_cr, sv_null());
                return rec_raised(R);
            }

            /* 2. Builtin fast paths (non-kw) */
            if (!is_kw && !has_self) {
                ShadowVal *bcall_sv = &f->slots[f->nlocals + f->sp - 2 - oparg];
                /* Helper macro: ensure callable identity guarded if not compile-time constant */
                #define GUARD_BUILTIN_CALLABLE() do { \
                    if (bcall_sv->const_obj != callable) { \
                        emit_guard(R, IR_GUARD_OBJ_EQ, ensure_obj(R, bcall_sv), \
                                   KT_REF_NONE, (uint64_t)(uintptr_t)callable); \
                    } \
                } while (0)

                /* any(gen) / all(gen) on pure virtual generator or empty iter (e.g. keep_lazy.wrapper) */
                if (PyCFunction_Check(callable) && oparg == 1 &&
                    (strcmp(((PyCFunctionObject *)callable)->m_ml->ml_name, "any") == 0 ||
                     strcmp(((PyCFunctionObject *)callable)->m_ml->ml_name, "all") == 0)) {
                    int is_any = (strcmp(((PyCFunctionObject *)callable)->m_ml->ml_name, "any") == 0);
                    ShadowVal *a0_sv_p = &f->slots[f->nlocals + f->sp - 1];
                    if (a0_sv_p->vkind == VK_EMPTY_ITER) {
                        GUARD_BUILTIN_CALLABLE();
                        int res = is_any ? 0 : 1;
                        sf_pop(f, NULL, NULL);
                        sf_pop(f, NULL, NULL);
                        sf_pop(f, NULL, NULL);
                        sf_push(f, res ? PyStackRef_True : PyStackRef_False, sv_bool(emit_const_bool(R, res)));
                        f->pc = next_pc;
                        return 0;
                    }
                    if (a0_sv_p->vkind == VK_GEN && !R->vgen_active && R->vgen_has_saved) {
                        GUARD_BUILTIN_CALLABLE();
                        int res = is_any ? 0 : 1;
                        int ok = 0;
                        for (int iter_n = 0; iter_n < 16; iter_n++) {
                            _PyStackRef v_cr = PyStackRef_NULL;
                            ShadowVal v_sv = sv_null();
                            int s = vgen_step_once(R, f, &v_cr, &v_sv);
                            if (s < 0) return -1;
                            if (s == 0) { ok = 1; break; }
                            PyObject *vo = PyStackRef_IsTaggedInt(v_cr) ? NULL : PyStackRef_AsPyObjectBorrow(v_cr);
                            int truthy = PyStackRef_IsTaggedInt(v_cr)
                                         ? (PyStackRef_UntagInt(v_cr) != 0)
                                         : (vo != NULL && PyObject_IsTrue(vo) > 0);
                            if (PyErr_Occurred()) {
                                PyErr_Clear();
                                PyStackRef_XCLOSE(v_cr);
                                R->aborted = 1;
                                return -1;
                            }
                            int known_const = (v_sv.type == KT_T_BOOL && v_sv.ref < R->tr->n_ir &&
                                               R->tr->ir[v_sv.ref].op == IR_CONST_BOOL &&
                                               ((R->tr->ir[v_sv.ref].aux != 0) == truthy));
                            if (!known_const) {
                                uint16_t br = ensure_bool(R, &v_sv, vo);
                                emit_guard(R, truthy ? IR_GUARD_TRUE : IR_GUARD_FALSE, br, KT_REF_NONE, 0);
                            }
                            PyStackRef_XCLOSE(v_cr);
                            if (is_any && truthy) { res = 1; ok = 1; break; }
                            if (!is_any && !truthy) { res = 0; ok = 1; break; }
                        }
                        if (!ok) { R->aborted = 1; return -1; }
                        cleanup_vgen(R);
                        sf_pop(f, NULL, NULL);
                        sf_pop(f, NULL, NULL);
                        sf_pop(f, NULL, NULL);
                        sf_push(f, res ? PyStackRef_True : PyStackRef_False, sv_bool(emit_const_bool(R, res)));
                        f->pc = next_pc;
                        return 0;
                    }
                }
                /* Pure str-subclass constructor (e.g. SafeString(s)) — avoids heap-clobber barrier! */
                if (oparg == 1 && PyType_Check(callable) && callable != (PyObject *)&PyUnicode_Type) {
                    PyTypeObject *stp = (PyTypeObject *)callable;
                    PyObject *a0 = cf_peek(f, 1);
                    if (a0 && PyUnicode_CheckExact(a0) &&
                        PyType_FastSubclass(stp, Py_TPFLAGS_UNICODE_SUBCLASS) &&
                        stp->tp_new == PyUnicode_Type.tp_new &&
                        stp->tp_init == PyBaseObject_Type.tp_init &&
                        stp->tp_version_tag != 0) {
                        GUARD_BUILTIN_CALLABLE();
                        emit_type_ver_guard(R, KT_REF_NONE, stp);
                        _PyStackRef a_cr; ShadowVal a_sv;
                        sf_pop(f, &a_cr, &a_sv);
                        sf_pop(f, NULL, NULL);
                        sf_pop(f, NULL, NULL);
                        uint16_t sref = ensure_obj(R, &a_sv);
                        emit_guard(R, IR_GUARD_TYPE, sref, KT_REF_NONE, (uint64_t)(uintptr_t)&PyUnicode_Type);
                        pin_obj(R->tr, callable);
                        PyObject *sargs[1] = { a0 };
                        PyObject *ro = PyObject_Vectorcall(callable, sargs, 1, NULL);
                        if (!ro) { PyErr_Clear(); PyStackRef_CLOSE(a_cr); R->aborted = 1; return -1; }
                        int gi = rec_make_guard(R);
                        uint16_t res = emit_ir(R, IR_MARK_SAFE_STR, KT_T_OBJ, sref, KT_REF_NONE,
                                               (uint64_t)(uintptr_t)stp, gi);
                        if (gi >= 0 && res != KT_REF_NONE) R->tr->guards[gi].ir_idx = res;
                        sf_push(f, PyStackRef_FromPyObjectSteal(ro), sv_obj(res, NULL));
                        PyStackRef_CLOSE(a_cr);
                        f->pc = next_pc;
                        return 0;
                    }
                }
                /* range(n) -> virtual range! */
                if (callable == (PyObject *)&PyRange_Type && oparg == 1) {
                    PyObject *a0 = cf_peek(f, 1);
                    int64_t stop = 0;
                    if (a0 && PyLong_CheckExact(a0) && kt_rt_unbox_int(a0, &stop)) {
                        GUARD_BUILTIN_CALLABLE();
                        _PyStackRef a_cr; ShadowVal a_sv;
                        sf_pop(f, &a_cr, &a_sv);
                        sf_pop(f, NULL, NULL); /* null */
                        sf_pop(f, NULL, NULL); /* range type */
                        uint16_t stop_r = ensure_int(R, &a_sv, a0);
                        PyObject *rargs[1] = { a0 };
                        PyObject *robj = PyObject_Vectorcall((PyObject *)&PyRange_Type, rargs, 1, NULL);
                        ShadowVal rsv = sv_null();
                        rsv.type = KT_T_VIRT;
                        rsv.vkind = VK_RANGE;
                        rsv.va = emit_const_int(R, 0);
                        rsv.vb = stop_r;
                        rsv.vstep = 1;
                        sf_push(f, PyStackRef_FromPyObjectSteal(robj), rsv);
                        PyStackRef_CLOSE(a_cr);
                        f->pc = next_pc;
                        return 0;
                    }
                }
                /* str(int) -> IR_STR_FROM_INT; str(exact str) -> identity! */
                if (callable == (PyObject *)&PyUnicode_Type && oparg == 1) {
                    PyObject *a0 = cf_peek(f, 1);
                    if (a0 && PyUnicode_CheckExact(a0)) {
                        _PyStackRef a_cr; ShadowVal a_sv;
                        sf_pop(f, &a_cr, &a_sv);
                        sf_pop(f, NULL, NULL);
                        sf_pop(f, NULL, NULL);
                        uint16_t sref = ensure_obj(R, &a_sv);
                        emit_guard(R, IR_GUARD_TYPE, sref, KT_REF_NONE, (uint64_t)(uintptr_t)&PyUnicode_Type);
                        sf_push(f, a_cr, sv_obj(sref, a_sv.const_obj));
                        f->pc = next_pc;
                        return 0;
                    }
                    if (a0 && PyLong_CheckExact(a0)) {
                        int64_t iv = 0;
                        if (kt_rt_unbox_int(a0, &iv)) {
                            _PyStackRef a_cr; ShadowVal a_sv;
                            sf_pop(f, &a_cr, &a_sv);
                            sf_pop(f, NULL, NULL);
                            sf_pop(f, NULL, NULL);
                            uint16_t ir = ensure_int(R, &a_sv, a0);
                            int gi = rec_make_guard(R);
                            uint16_t sr = emit_ir(R, IR_STR_FROM_INT, KT_T_OBJ, ir, KT_REF_NONE, 0, gi);
                            if (gi >= 0 && sr != KT_REF_NONE) R->tr->guards[gi].ir_idx = sr;
                            PyObject *so = PyObject_Str(a0);
                            if (!so) { PyErr_Clear(); PyStackRef_CLOSE(a_cr); R->aborted = 1; return -1; }
                            sf_push(f, PyStackRef_FromPyObjectSteal(so), sv_obj(sr, NULL));
                            PyStackRef_CLOSE(a_cr);
                            f->pc = next_pc;
                            return 0;
                        }
                    }
                }
                /* itertools.chain(VK_TUPLE1|VK_EMPTY_TUPLE, VK_EMPTY_ITER) -> virtual VK_CHAIN1! */
                if (oparg == 2 && PyType_Check(callable) &&
                    strcmp(((PyTypeObject *)callable)->tp_name, "itertools.chain") == 0) {
                    ShadowVal *a1_sv_p = &f->slots[f->nlocals + f->sp - 1];
                    ShadowVal *a0_sv_p = &f->slots[f->nlocals + f->sp - 2];
                    PyObject *a0_o = cf_peek(f, 2);
                    PyObject *a1_o = cf_peek(f, 1);
                    if (a0_o && a1_o && a1_sv_p->vkind == VK_EMPTY_ITER &&
                        (a0_sv_p->vkind == VK_TUPLE1 || a0_sv_p->vkind == VK_EMPTY_TUPLE)) {
                        _PyStackRef a1_cr, a0_cr; ShadowVal a1_sv, a0_sv;
                        sf_pop(f, &a1_cr, &a1_sv);
                        sf_pop(f, &a0_cr, &a0_sv);
                        sf_pop(f, NULL, NULL);
                        sf_pop(f, NULL, NULL);
                        PyObject *cargs[2] = { a0_o, a1_o };
                        PyObject *ch = PyObject_Vectorcall(callable, cargs, 2, NULL);
                        if (!ch) { PyErr_Clear(); PyStackRef_CLOSE(a0_cr); PyStackRef_CLOSE(a1_cr); R->aborted = 1; return -1; }
                        ShadowVal csv = sv_null();
                        csv.type = KT_T_VIRT;
                        if (a0_sv.vkind == VK_TUPLE1 && PyTuple_CheckExact(a0_o) && PyTuple_GET_SIZE(a0_o) == 1) {
                            csv.vkind = VK_CHAIN1;
                            csv.va = a0_sv.va;
                            csv.vta = a0_sv.vta;
                            csv.vstep = 0;
                            csv.velem0 = PyTuple_GET_ITEM(a0_o, 0);
                        } else {
                            csv.vkind = VK_EMPTY_ITER;
                        }
                        sf_push(f, PyStackRef_FromPyObjectSteal(ch), csv);
                        PyStackRef_CLOSE(a0_cr);
                        PyStackRef_CLOSE(a1_cr);
                        f->pc = next_pc;
                        return 0;
                    }
                }
                /* len(list) -> IR_LIST_LEN */
                if (PyCFunction_Check(callable) && oparg == 1 &&
                    strcmp(((PyCFunctionObject *)callable)->m_ml->ml_name, "len") == 0) {
                    PyObject *a0 = cf_peek(f, 1);
                    if (a0 && PyList_CheckExact(a0)) {
                        _PyStackRef a_cr; ShadowVal a_sv;
                        sf_pop(f, &a_cr, &a_sv);
                        sf_pop(f, NULL, NULL);
                        sf_pop(f, NULL, NULL);
                        uint16_t lref = ensure_obj(R, &a_sv);
                        emit_guard(R, IR_GUARD_TYPE, lref, KT_REF_NONE, (uint64_t)(uintptr_t)&PyList_Type);
                        uint16_t lr = emit_ir(R, IR_LIST_LEN, KT_T_INT, lref, KT_REF_NONE, 0, -1);
                        sf_push(f, PyStackRef_FromPyObjectSteal(PyLong_FromSsize_t(PyList_GET_SIZE(a0))), sv_int(lr));
                        PyStackRef_CLOSE(a_cr);
                        f->pc = next_pc;
                        return 0;
                    }
                }
                /* type(x) -> constant type after GUARD_TYPE! */
                if (callable == (PyObject *)&PyType_Type && oparg == 1) {
                    PyObject *a0 = cf_peek(f, 1);
                    if (a0) {
                        _PyStackRef a_cr; ShadowVal a_sv;
                        sf_pop(f, &a_cr, &a_sv);
                        sf_pop(f, NULL, NULL);
                        sf_pop(f, NULL, NULL);
                        PyTypeObject *atp = Py_TYPE(a0);
                        uint16_t aref = ensure_obj(R, &a_sv);
                        emit_guard(R, IR_GUARD_TYPE, aref, KT_REF_NONE, (uint64_t)(uintptr_t)atp);
                        sf_push(f, PyStackRef_FromPyObjectNew((PyObject *)atp),
                                sv_obj(emit_const_obj(R, (PyObject *)atp), (PyObject *)atp));
                        PyStackRef_CLOSE(a_cr);
                        f->pc = next_pc;
                        return 0;
                    }
                }
                /* isinstance(x, cls) / issubclass(t, cls) -> constant fold! */
                if (PyCFunction_Check(callable) && oparg == 2) {
                    const char *cname = ((PyCFunctionObject *)callable)->m_ml->ml_name;
                    if (strcmp(cname, "isinstance") == 0) {
                        PyObject *cls = cf_peek(f, 1);
                        PyObject *obj = cf_peek(f, 2);
                        if (obj && cls && PyType_Check(cls)) {
                            int res = PyObject_IsInstance(obj, cls);
                            if (res >= 0) {
                                _PyStackRef c_cr, o_cr; ShadowVal c_sv, o_sv;
                                sf_pop(f, &c_cr, &c_sv);
                                sf_pop(f, &o_cr, &o_sv);
                                sf_pop(f, NULL, NULL);
                                sf_pop(f, NULL, NULL);
                                uint16_t oref = ensure_obj(R, &o_sv);
                                emit_guard(R, IR_GUARD_TYPE, oref, KT_REF_NONE, (uint64_t)(uintptr_t)Py_TYPE(obj));
                                if (c_sv.const_obj != cls) {
                                    uint16_t cref = ensure_obj(R, &c_sv);
                                    emit_guard(R, IR_GUARD_OBJ_EQ, cref, KT_REF_NONE, (uint64_t)(uintptr_t)cls);
                                }
                                sf_push(f, res ? PyStackRef_True : PyStackRef_False,
                                        sv_bool(emit_const_bool(R, res)));
                                PyStackRef_CLOSE(c_cr); PyStackRef_CLOSE(o_cr);
                                f->pc = next_pc;
                                return 0;
                            }
                        }
                    }
                    if (strcmp(cname, "issubclass") == 0) {
                        PyObject *cls = cf_peek(f, 1);
                        PyObject *sub = cf_peek(f, 2);
                        if (sub && cls && PyType_Check(sub) && PyType_Check(cls)) {
                            int res = PyObject_IsSubclass(sub, cls);
                            if (res >= 0) {
                                _PyStackRef c_cr, s_cr; ShadowVal c_sv, s_sv;
                                sf_pop(f, &c_cr, &c_sv);
                                sf_pop(f, &s_cr, &s_sv);
                                sf_pop(f, NULL, NULL);
                                sf_pop(f, NULL, NULL);
                                if (s_sv.const_obj != sub) {
                                    emit_guard(R, IR_GUARD_OBJ_EQ, ensure_obj(R, &s_sv), KT_REF_NONE, (uint64_t)(uintptr_t)sub);
                                }
                                if (c_sv.const_obj != cls) {
                                    emit_guard(R, IR_GUARD_OBJ_EQ, ensure_obj(R, &c_sv), KT_REF_NONE, (uint64_t)(uintptr_t)cls);
                                }
                                sf_push(f, res ? PyStackRef_True : PyStackRef_False,
                                        sv_bool(emit_const_bool(R, res)));
                                PyStackRef_CLOSE(c_cr); PyStackRef_CLOSE(s_cr);
                                f->pc = next_pc;
                                return 0;
                            }
                        }
                    }
                    if (strcmp(cname, "hasattr") == 0) {
                        PyObject *nm = cf_peek(f, 1);
                        PyObject *obj = cf_peek(f, 2);
                        if (obj && nm && PyType_Check(obj) && PyUnicode_CheckExact(nm) &&
                            ((PyTypeObject *)obj)->tp_version_tag != 0) {
                            GUARD_BUILTIN_CALLABLE();
                            int res = PyObject_HasAttr(obj, nm);
                            _PyStackRef n_cr, o_cr; ShadowVal n_sv, o_sv;
                            sf_pop(f, &n_cr, &n_sv);
                            sf_pop(f, &o_cr, &o_sv);
                            sf_pop(f, NULL, NULL);
                            sf_pop(f, NULL, NULL);
                            uint16_t oref = ensure_obj(R, &o_sv);
                            emit_guard(R, IR_GUARD_OBJ_EQ, oref, KT_REF_NONE, (uint64_t)(uintptr_t)obj);
                            emit_type_ver_guard(R, KT_REF_NONE, (PyTypeObject *)obj);
                            if (n_sv.const_obj != nm) {
                                emit_guard(R, IR_GUARD_OBJ_EQ, ensure_obj(R, &n_sv),
                                           KT_REF_NONE, (uint64_t)(uintptr_t)nm);
                            }
                            sf_push(f, res ? PyStackRef_True : PyStackRef_False,
                                    sv_bool(emit_const_bool(R, res)));
                            PyStackRef_CLOSE(n_cr); PyStackRef_CLOSE(o_cr);
                            f->pc = next_pc;
                            return 0;
                        }
                    }
                }
                /* callable(obj) -> constant-fold on guarded type! */
                if (PyCFunction_Check(callable) && oparg == 1 &&
                    strcmp(((PyCFunctionObject *)callable)->m_ml->ml_name, "callable") == 0) {
                    PyObject *obj = cf_peek(f, 1);
                    if (obj) {
                        int res = PyCallable_Check(obj);
                        _PyStackRef o_cr; ShadowVal o_sv;
                        sf_pop(f, &o_cr, &o_sv);
                        sf_pop(f, NULL, NULL);
                        sf_pop(f, NULL, NULL);
                        if (o_sv.type == KT_T_INT) {
                            /* Unboxed int is never callable */
                            res = 0;
                        } else {
                            uint16_t oref = ensure_obj(R, &o_sv);
                            emit_guard(R, IR_GUARD_TYPE, oref, KT_REF_NONE, (uint64_t)(uintptr_t)Py_TYPE(obj));
                        }
                        sf_push(f, res ? PyStackRef_True : PyStackRef_False,
                                sv_bool(emit_const_bool(R, res)));
                        PyStackRef_CLOSE(o_cr);
                        f->pc = next_pc;
                        return 0;
                    }
                }
                /* reversed(list) -> virtual VK_REV_LIST (zero iterator alloc!) */
                if (callable == (PyObject *)&PyReversed_Type && oparg == 1) {
                    PyObject *arg0 = cf_peek(f, 1);
                    if (arg0 && PyList_CheckExact(arg0)) {
                        _PyStackRef a0_cr; ShadowVal a0_sv;
                        sf_pop(f, &a0_cr, &a0_sv);
                        sf_pop(f, NULL, NULL);
                        sf_pop(f, NULL, NULL);
                        uint16_t lref = ensure_obj(R, &a0_sv);
                        emit_guard(R, IR_GUARD_TYPE, lref, KT_REF_NONE, (uint64_t)(uintptr_t)&PyList_Type);
                        PyObject *rev = PyObject_CallOneArg((PyObject *)&PyReversed_Type, arg0);
                        if (!rev) { PyErr_Clear(); R->aborted = 1; return -1; }
                        ShadowVal rsv = sv_null();
                        rsv.type = KT_T_VIRT;
                        rsv.vkind = VK_REV_LIST;
                        rsv.va = lref;
                        sf_push(f, PyStackRef_FromPyObjectSteal(rev), rsv);
                        PyStackRef_CLOSE(a0_cr);
                        f->pc = next_pc;
                        return 0;
                    }
                }
                /* getattr(func, const_name, default) -> constant fold on a function the trace holds */
                if (PyCFunction_Check(callable) && oparg == 3 &&
                    strcmp(((PyCFunctionObject *)callable)->m_ml->ml_name, "getattr") == 0) {
                    PyObject *dflt = cf_peek(f, 1);
                    PyObject *nm   = cf_peek(f, 2);
                    PyObject *obj  = cf_peek(f, 3);
                    if (obj && nm && dflt && PyFunction_Check(obj) && PyUnicode_CheckExact(nm) &&
                        f->slots[f->nlocals + f->sp - 3].const_obj == obj &&
                        f->slots[f->nlocals + f->sp - 2].const_obj == nm &&
                        f->slots[f->nlocals + f->sp - 1].const_obj == dflt) {
                        PyFunctionObject *fn = (PyFunctionObject *)obj;
                        PyObject *fdict = fn->func_dict;
                        uint32_t fdver = (fdict && PyDict_CheckExact(fdict))
                                         ? _PyDict_GetKeysVersionForCurrentState(_PyInterpreterState_GET(), (PyDictObject *)fdict)
                                         : 0;
                        if (fdict == NULL || fdver != 0) {
                            PyObject *val = PyObject_GetAttr(obj, nm);
                            if (!val) { PyErr_Clear(); val = Py_NewRef(dflt); }
                            _PyStackRef d_cr, n_cr, o_cr; ShadowVal d_sv, n_sv, o_sv;
                            sf_pop(f, &d_cr, &d_sv);
                            sf_pop(f, &n_cr, &n_sv);
                            sf_pop(f, &o_cr, &o_sv);
                            sf_pop(f, NULL, NULL);
                            sf_pop(f, NULL, NULL);
                            if (fdict != NULL) {
                                uint16_t fdref = emit_const_obj(R, fdict);
                                emit_guard(R, IR_GUARD_DICT_KEYS_VER, fdref, KT_REF_NONE, fdver);
                            }
                            ShadowVal rsv = (val == Py_True || val == Py_False)
                                            ? sv_bool(emit_const_bool(R, val == Py_True))
                                            : sv_obj(emit_const_obj(R, val), val);
                            rsv.const_obj = val;
                            sf_push(f, PyStackRef_FromPyObjectSteal(val), rsv);
                            PyStackRef_CLOSE(d_cr); PyStackRef_CLOSE(n_cr); PyStackRef_CLOSE(o_cr);
                            f->pc = next_pc;
                            return 0;
                        }
                    }
                }
                /* hasattr(obj, name) */
                if (oparg == 2 && PyCFunction_Check(callable) &&
                    strcmp(((PyCFunctionObject *)callable)->m_ml->ml_name, "hasattr") == 0) {
                    PyObject *nm  = cf_peek(f, 1);
                    PyObject *obj = cf_peek(f, 2);
                    if (obj && nm && PyUnicode_CheckExact(nm)) {
                        PyTypeObject *tp = Py_TYPE(obj);
                        int has = PyObject_HasAttr(obj, nm);
                        PyObject *descr = _PyType_Lookup(tp, nm);
                        int can_fold = (tp->tp_getattro == PyObject_GenericGetAttr &&
                                        tp->tp_version_tag != 0 &&
                                        ((has && descr != NULL && !Py_IS_TYPE(descr, &PyProperty_Type)) ||
                                         (!has && descr == NULL && tp->tp_dictoffset == 0 &&
                                          !(tp->tp_flags & Py_TPFLAGS_MANAGED_DICT))));
                        _PyStackRef n_cr, o_cr; ShadowVal n_sv, o_sv;
                        sf_pop(f, &n_cr, &n_sv);
                        sf_pop(f, &o_cr, &o_sv);
                        sf_pop(f, NULL, NULL);
                        sf_pop(f, NULL, NULL);
                        uint16_t oref = ensure_obj(R, &o_sv);
                        uint16_t res_b;
                        if (can_fold && n_sv.const_obj == nm) {
                            emit_guard(R, IR_GUARD_TYPE, oref, KT_REF_NONE, (uint64_t)(uintptr_t)tp);
                            emit_type_ver_guard(R, oref, tp);
                            res_b = emit_const_bool(R, has ? 1 : 0);
                        } else {
                            uint16_t nref = ensure_obj(R, &n_sv);
                            uint16_t fn_r = emit_const_obj(R, callable);
                            int gi = rec_make_guard(R);
                            uint16_t ro = emit_ir(R, IR_CALL_OBJ_2, KT_T_OBJ, fn_r, oref, nref, gi);
                            if (gi >= 0 && ro != KT_REF_NONE) R->tr->guards[gi].ir_idx = ro;
                            res_b = emit_ir(R, IR_OBJ_IS_TRUTHY, KT_T_BOOL, ro, KT_REF_NONE, 0, -1);
                        }
                        sf_push(f, has ? PyStackRef_True : PyStackRef_False, sv_bool(res_b));
                        PyStackRef_CLOSE(n_cr); PyStackRef_CLOSE(o_cr);
                        f->pc = next_pc;
                        return 0;
                    }
                }
                #undef GUARD_BUILTIN_CALLABLE
            }

            /* 3. Method descriptor fast paths (dict.values on VK_EMPTY_DICT, list.append, str.replace, str.join) */
            if (!is_kw && has_self && Py_IS_TYPE(callable, &PyMethodDescr_Type)) {
                PyMethodDescrObject *md = (PyMethodDescrObject *)callable;
                const char *mname = md->d_method->ml_name;
                /* dict.values() on VK_EMPTY_DICT -> VK_EMPTY_ITER (zero alloc!) */
                if (oparg == 0 && strcmp(mname, "values") == 0 &&
                    f->slots[f->nlocals + f->sp - 1].vkind == VK_EMPTY_DICT) {
                    _PyStackRef s_cr, c_cr; ShadowVal s_sv, c_sv;
                    sf_pop(f, &s_cr, &s_sv);
                    sf_pop(f, &c_cr, &c_sv);
                    PyObject *vargs[1] = { self_o };
                    PyObject *vo = PyObject_Vectorcall(callable, vargs, 1, NULL);
                    if (!vo) { PyErr_Clear(); sf_push(f, c_cr, c_sv); sf_push(f, s_cr, s_sv); R->aborted = 1; return -1; }
                    ShadowVal esv = sv_null();
                    esv.type = KT_T_VIRT;
                    esv.vkind = VK_EMPTY_ITER;
                    sf_push(f, PyStackRef_FromPyObjectSteal(vo), esv);
                    PyStackRef_CLOSE(s_cr); PyStackRef_CLOSE(c_cr);
                    f->pc = next_pc;
                    return 0;
                }
                /* list.append(x) */
                if (oparg == 1 && PyList_CheckExact(self_o) && strcmp(mname, "append") == 0) {
                    _PyStackRef a_cr, s_cr, c_cr; ShadowVal a_sv, s_sv, c_sv;
                    sf_pop(f, &a_cr, &a_sv);
                    sf_pop(f, &s_cr, &s_sv);
                    sf_pop(f, &c_cr, &c_sv);
                    uint16_t lref = ensure_obj(R, &s_sv);
                    uint16_t vref = ensure_obj(R, &a_sv);
                    int gi = rec_make_guard(R);
                    uint16_t r = emit_ir(R, IR_LIST_APPEND, KT_T_VOID, lref, vref, 0, gi);
                    if (gi >= 0 && r != KT_REF_NONE) R->tr->guards[gi].ir_idx = r;
                    PyList_Append(self_o, PyStackRef_AsPyObjectBorrow(a_cr));
                    sf_push(f, PyStackRef_None, sv_obj(emit_const_obj(R, Py_None), Py_None));
                    PyStackRef_CLOSE(a_cr); PyStackRef_CLOSE(s_cr); PyStackRef_CLOSE(c_cr);
                    f->pc = next_pc;
                    return 0;
                }
                /* str.replace(old_1char, new_str) */
                if (oparg == 2 && PyUnicode_Check(self_o) && strcmp(mname, "replace") == 0) {
                    PyObject *new_s = cf_peek(f, 1);
                    PyObject *old_s = cf_peek(f, 2);
                    if (old_s && new_s && PyUnicode_CheckExact(old_s) &&
                        PyUnicode_IS_COMPACT_ASCII(old_s) && PyUnicode_GET_LENGTH(old_s) == 1 &&
                        PyUnicode_CheckExact(new_s)) {
                        int ch = (unsigned char)PyUnicode_1BYTE_DATA(old_s)[0];
                        _PyStackRef n_cr, o_cr, s_cr, c_cr;
                        ShadowVal n_sv, o_sv, s_sv, c_sv;
                        sf_pop(f, &n_cr, &n_sv);
                        sf_pop(f, &o_cr, &o_sv);
                        sf_pop(f, &s_cr, &s_sv);
                        sf_pop(f, &c_cr, &c_sv);
                        uint16_t sref = ensure_obj(R, &s_sv);
                        if (o_sv.const_obj != old_s) {
                            emit_guard(R, IR_GUARD_OBJ_EQ, ensure_obj(R, &o_sv),
                                       KT_REF_NONE, (uint64_t)(uintptr_t)old_s);
                        }
                        if (n_sv.const_obj != new_s) {
                            emit_guard(R, IR_GUARD_OBJ_EQ, ensure_obj(R, &n_sv),
                                       KT_REF_NONE, (uint64_t)(uintptr_t)new_s);
                        }
                        pin_obj(R->tr, new_s);
                        int gi = rec_make_guard(R);
                        uint16_t res = emit_ir(R, IR_STR_REPLACE_1, KT_T_OBJ, sref, (uint16_t)ch,
                                               (uint64_t)(uintptr_t)new_s, gi);
                        if (gi >= 0 && res != KT_REF_NONE) R->tr->guards[gi].ir_idx = res;
                        PyObject *ro = PyUnicode_Replace(self_o, old_s, new_s, -1);
                        if (!ro) { PyErr_Clear(); PyStackRef_CLOSE(n_cr); PyStackRef_CLOSE(o_cr); PyStackRef_CLOSE(s_cr); PyStackRef_CLOSE(c_cr); R->aborted = 1; return -1; }
                        sf_push(f, PyStackRef_FromPyObjectSteal(ro), sv_obj(res, NULL));
                        PyStackRef_CLOSE(n_cr); PyStackRef_CLOSE(o_cr);
                        PyStackRef_CLOSE(s_cr); PyStackRef_CLOSE(c_cr);
                        f->pc = next_pc;
                        return 0;
                    }
                }
                /* str.join(list) */
                if (oparg == 1 && PyUnicode_Check(self_o) && strcmp(mname, "join") == 0) {
                    PyObject *arg0 = cf_peek(f, 1);
                    if (arg0 && PyList_CheckExact(arg0)) {
                        _PyStackRef a_cr, s_cr, c_cr; ShadowVal a_sv, s_sv, c_sv;
                        sf_pop(f, &a_cr, &a_sv);
                        sf_pop(f, &s_cr, &s_sv);
                        sf_pop(f, &c_cr, &c_sv);
                        uint16_t sref = ensure_obj(R, &s_sv);
                        uint16_t lref = ensure_obj(R, &a_sv);
                        emit_guard(R, IR_GUARD_TYPE, lref, KT_REF_NONE, (uint64_t)(uintptr_t)&PyList_Type);
                        int gi = rec_make_guard(R);
                        uint16_t res = emit_ir(R, IR_STR_JOIN_LIST, KT_T_OBJ, sref, lref, 0, gi);
                        if (gi >= 0 && res != KT_REF_NONE) R->tr->guards[gi].ir_idx = res;
                        PyObject *ro = PyUnicode_Join(self_o, arg0);
                        sf_push(f, PyStackRef_FromPyObjectSteal(ro), sv_obj(res, NULL));
                        PyStackRef_CLOSE(a_cr); PyStackRef_CLOSE(s_cr); PyStackRef_CLOSE(c_cr);
                        f->pc = next_pc;
                        return 0;
                    }
                }
            }

            /* 4. Generic 1-arg / 2-arg callable fallback (keeps trace unbroken!) */
            if (!is_kw && !has_self && (oparg == 1 || oparg == 2)) {
                if (oparg == 1) {
                    /* Call before popping: if it raises, the abort leaves the
                     * interpreter's CALL operands in place. */
                    PyObject *a0_arr[1] = { PyStackRef_AsPyObjectBorrow(cf_sp(f)[-1]) };
                    PyObject *ro = PyObject_Vectorcall(callable, a0_arr, 1, NULL);
                    if (!ro) return rec_raised(R);
                    _PyStackRef a0_cr, c_cr; ShadowVal a0_sv, c_sv;
                    sf_pop(f, &a0_cr, &a0_sv);
                    sf_pop(f, NULL, NULL);
                    sf_pop(f, &c_cr, &c_sv);
                    uint16_t cref = ensure_obj(R, &c_sv);
                    uint16_t a0r  = ensure_obj(R, &a0_sv);
                    int gi = rec_make_guard(R);
                    uint16_t res = emit_ir(R, IR_CALL_OBJ_1, KT_T_OBJ, cref, a0r, 0, gi);
                    if (gi >= 0 && res != KT_REF_NONE) R->tr->guards[gi].ir_idx = res;
                    sf_push(f, PyStackRef_FromPyObjectSteal(ro), sv_obj(res, NULL));
                    PyStackRef_CLOSE(a0_cr); PyStackRef_CLOSE(c_cr);
                    f->pc = next_pc;
                    return 0;
                }
            }

            R->aborted = 1;
            return -1;
        }

        case CALL_FUNCTION_EX: {
            /* stack: func (-4), null (-3), callargs (-2), kwargs (-1) */
            _PyStackRef kw_cr   = cf_sp(f)[-1];
            _PyStackRef args_cr = cf_sp(f)[-2];
            _PyStackRef fn_cr   = cf_sp(f)[-4];
            ShadowVal *kw_sv    = &f->slots[f->nlocals + f->sp - 1];
            ShadowVal *args_sv  = &f->slots[f->nlocals + f->sp - 2];
            PyObject *fn_o = PyStackRef_AsPyObjectBorrow(fn_cr);
            PyObject *args_o = PyStackRef_AsPyObjectBorrow(args_cr);
            int empty_kw = PyStackRef_IsNull(kw_cr) || (kw_sv->vkind == VK_EMPTY_DICT);
            /* Fast inline when kwargs is NULL/empty and callargs is virtual or small tuple */
            if (empty_kw && PyFunction_Check(fn_o) &&
                (args_sv->vkind == VK_EMPTY_LIST || args_sv->vkind == VK_EMPTY_TUPLE ||
                 args_sv->vkind == VK_TUPLE1 || args_sv->vkind == VK_LIST1 ||
                 (PyTuple_CheckExact(args_o) && PyTuple_GET_SIZE(args_o) <= 1))) {
                int na = (args_sv->vkind == VK_EMPTY_LIST || args_sv->vkind == VK_EMPTY_TUPLE) ? 0
                         : ((args_sv->vkind == VK_TUPLE1 || args_sv->vkind == VK_LIST1) ? 1
                            : (int)PyTuple_GET_SIZE(args_o));
                _PyStackRef fkw, fargs, fnull, ffn;
                ShadowVal skw, sargs, snull, sfn;
                sf_pop(f, &fkw, &skw);
                sf_pop(f, &fargs, &sargs);
                sf_pop(f, &fnull, &snull);
                sf_pop(f, &ffn, &sfn);
                uint16_t fn_ref = ensure_obj(R, &sfn);
                PyFunctionObject *fn = (PyFunctionObject *)fn_o;
                uint16_t live_fn = KT_REF_NONE;
                if (sfn.const_obj == fn_o) {
                    emit_func_ver_guard(R, fn);
                } else {
                    live_fn = fn_ref;
                    emit_func_shape_guard(R, live_fn, fn);
                }
                _PyStackRef acrs[1]; ShadowVal asvs[1];
                if (na == 1) {
                    PyObject *a0 = PyTuple_CheckExact(args_o) ? PyTuple_GET_ITEM(args_o, 0) : PyList_GET_ITEM(args_o, 0);
                    acrs[0] = PyStackRef_FromPyObjectNew(a0);
                    if (sargs.vkind == VK_TUPLE1 || sargs.vkind == VK_LIST1) {
                        asvs[0] = (sargs.vta == KT_T_INT) ? sv_int(sargs.va) : sv_obj(sargs.va, NULL);
                    } else {
                        uint16_t aref = ensure_obj(R, &sargs);
                        asvs[0] = sv_obj(emit_ir(R, IR_TUPLE_GET, KT_T_OBJ, aref, KT_REF_NONE, 0, -1), NULL);
                    }
                }
                if (rec_enter_pyfunc(R, fn, live_fn, 0, PyStackRef_NULL, sv_null(), na, acrs, asvs,
                                     NULL, next_pc, next_pc - instr_pc)) {
                    PyStackRef_XCLOSE(fkw); PyStackRef_CLOSE(fargs); PyStackRef_CLOSE(ffn);
                    return 0;
                }
                if (na == 1) {
                    PyObject *a0_o = PyStackRef_AsPyObjectBorrow(acrs[0]);
                    PyObject *args1[1] = { a0_o };
                    PyObject *ro = PyObject_Vectorcall(fn_o, args1, 1, NULL);
                    if (ro) {
                        uint16_t a0_r = ensure_obj(R, &asvs[0]);
                        int gi = rec_make_guard(R);
                        uint16_t res = emit_ir(R, IR_CALL_OBJ_1, KT_T_OBJ, fn_ref, a0_r, 0, gi);
                        if (gi >= 0 && res != KT_REF_NONE) R->tr->guards[gi].ir_idx = res;
                        sf_push(f, PyStackRef_FromPyObjectSteal(ro), sv_obj(res, NULL));
                        PyStackRef_CLOSE(acrs[0]);
                        PyStackRef_XCLOSE(fkw); PyStackRef_CLOSE(fargs); PyStackRef_CLOSE(ffn);
                        f->pc = next_pc;
                        return 0;
                    }
                    PyStackRef_CLOSE(acrs[0]);
                }
                sf_push(f, ffn, sfn);
                sf_push(f, fnull, snull);
                sf_push(f, fargs, sargs);
                sf_push(f, fkw, skw);
            }
            return rec_raised(R);
        }

        case RETURN_VALUE: {
            if (R->vgen_active && R->depth == R->vgen_depth) {
                sf_pop(f, NULL, NULL);
                R->vgen_finished = 1;
                return 4;
            }
            if (R->depth == 0) {
                /* Trace exited the root function! Abort (don't trace non-loop returns here) */
                R->aborted = 1;
                return -1;
            }
            _PyStackRef ret_cr; ShadowVal ret_sv;
            sf_pop(f, &ret_cr, &ret_sv);
            /* Pop real CPython frame */
            int discard = f->discard_ret;
            _PyInterpreterFrame *dying = f->cf;
            _PyInterpreterFrame *prev = dying->previous;
            R->tstate->current_frame = prev;
            _PyEval_FrameClearAndPop(R->tstate, dying);
            R->tstate->py_recursion_remaining++;
            R->depth--;
            ShadowFrame *caller = &R->frames[R->depth];
            if (discard) {
                PyStackRef_CLOSE(ret_cr);
                if (R->in_setitem_inline && R->depth + 1 == R->setitem_depth) {
                    return 5;
                }
            } else {
                sf_push(caller, ret_cr, ret_sv);
            }
            return 0;
        }

        default:
            R->aborted = 1;
            return -1;
    }
}

/* ---- Initialize Trace Allocation & Recording Entry Points ---- */

static KTTrace *
alloc_trace(PyCodeObject *root_code, int root_pc, int stack_depth, int is_bridge, KTTrace *root_trace)
{
    KTTrace *tr = (KTTrace *)PyMem_Calloc(1, sizeof(KTTrace));
    if (!tr) return NULL;
    tr->root_code = root_code;
    tr->root_pc = root_pc;
    tr->root_stack_depth = stack_depth;
    tr->is_bridge = is_bridge;
    tr->root_trace = is_bridge ? root_trace : tr;
    tr->bridge_depth = is_bridge ? (root_trace->bridge_depth + 1) : 0;
    tr->cap_ir = 256;
    tr->cap_guards = 64;
    tr->cap_snap_frames = 256;
    tr->cap_snap_entries = 1024;
    tr->ir = (KTIR *)PyMem_Calloc((size_t)tr->cap_ir, sizeof(KTIR));
    tr->guards = (KTGuard *)PyMem_Calloc((size_t)tr->cap_guards, sizeof(KTGuard));
    tr->snap_frames = (KTSnapFrame *)PyMem_Calloc((size_t)tr->cap_snap_frames, sizeof(KTSnapFrame));
    tr->snap_entries = (KTSnapEntry *)PyMem_Calloc((size_t)tr->cap_snap_entries, sizeof(KTSnapEntry));
    if (!tr->ir || !tr->guards || !tr->snap_frames || !tr->snap_entries) {
        kt_free_trace(tr);
        return NULL;
    }
    return tr;
}

/* Compute which local slots in root_code are provably never modified by bytecode */
static void
compute_root_readonly(PyCodeObject *code, uint8_t readonly[KT_MAX_SLOTS])
{
    memset(readonly, 0, KT_MAX_SLOTS);
    int nloc = code->co_nlocalsplus < KT_MAX_SLOTS ? code->co_nlocalsplus : KT_MAX_SLOTS;
    for (int s = 0; s < nloc; s++) readonly[s] = 1;
    Py_ssize_t n_units = Py_SIZE(code);
    _Py_CODEUNIT *bc = _PyCode_CODE(code);
    int ext = 0;
    for (Py_ssize_t i = 0; i < n_units; i++) {
        uint8_t raw = bc[i].op.code;
        int arg = (ext << 8) | bc[i].op.arg;
        if (raw == EXTENDED_ARG) { ext = arg; continue; }
        ext = 0;
        uint8_t op = _PyOpcode_Deopt[raw];
        if (op == STORE_FAST || op == DELETE_FAST || op == LOAD_FAST_AND_CLEAR) {
            if (arg >= 0 && arg < nloc) readonly[arg] = 0;
        } else if (op == STORE_FAST_STORE_FAST) {
            int a1 = arg >> 4, a2 = arg & 15;
            if (a1 < nloc) readonly[a1] = 0;
            if (a2 < nloc) readonly[a2] = 0;
        } else if (op == STORE_FAST_LOAD_FAST) {
            int a1 = arg >> 4;
            if (a1 < nloc) readonly[a1] = 0;
        }
        i += _PyOpcode_Caches[op];
    }
}

static void
init_shadow_from_frame(Recorder *R, int d, _PyInterpreterFrame *cf, int is_root, int is_bridge)
{
    ShadowFrame *f = &R->frames[d];
    memset(f, 0, sizeof(*f));
    f->cf = cf;
    f->code = _PyFrame_GetCode(cf);
    f->func = _PyFrame_GetFunction(cf);
    f->func_ref = KT_REF_NONE;
    f->pc = (int)(cf->instr_ptr - _PyFrame_GetBytecode(cf));
    f->return_off = cf->return_offset;
    f->nlocals = f->code->co_nlocalsplus;
    f->sp = (int)(cf->stackpointer - (cf->localsplus + f->nlocals));
    for (int i = 0; i < KT_MAX_SLOTS; i++) f->slots[i] = sv_null();

    int total = f->nlocals + f->sp;
    if (is_root && !is_bridge) {
        R->tr->root_n_slots = total < KT_MAX_SLOTS ? total : KT_MAX_SLOTS;
    }
    for (int s = 0; s < total && s < KT_MAX_SLOTS; s++) {
        _PyStackRef cr = cf->localsplus[s];
        if (PyStackRef_IsNull(cr)) {
            if (is_root && !is_bridge) R->tr->root_slot_kind[s] = 0;
            continue;
        }
        if (is_root && !is_bridge) {
            if (PyStackRef_IsTaggedInt(cr)) {
                R->tr->root_slot_kind[s] = 2;
                uint16_t r = emit_ir(R, IR_LOAD_ROOT_TAGINT, KT_T_INT, KT_REF_NONE, KT_REF_NONE, (uint64_t)s, -1);
                f->slots[s] = sv_tagint(r);
            } else {
                R->tr->root_slot_kind[s] = 1;
                uint16_t r = emit_ir(R, IR_LOAD_ROOT_SLOT, KT_T_OBJ, KT_REF_NONE, KT_REF_NONE, (uint64_t)s, -1);
                f->slots[s] = sv_obj(r, NULL);
            }
        }
    }
}

static void
sync_out_state(Recorder *R, _PyInterpreterFrame **frame_p, _Py_CODEUNIT **next_instr_p, _PyStackRef **sp_p)
{
    ShadowFrame *top = &R->frames[R->depth];
    _Py_CODEUNIT *bc = _PyFrame_GetBytecode(top->cf);
    top->cf->instr_ptr = bc + top->pc;
    top->cf->stackpointer = top->cf->localsplus + top->nlocals + top->sp;
    *frame_p = top->cf;
    *next_instr_p = top->cf->instr_ptr;
    *sp_p = top->cf->stackpointer;
}

KTTrace *
kt_record_root(PyThreadState *tstate,
               _PyInterpreterFrame **frame_p,
               _Py_CODEUNIT **next_instr_p,
               _PyStackRef **sp_p,
               PyCodeObject *root_code,
               int root_pc)
{
    _PyInterpreterFrame *root = *frame_p;
    int stack_depth = (int)(*sp_p - _PyFrame_Stackbase(root));
    if (root_code->co_nlocalsplus + stack_depth >= KT_MAX_SLOTS - 8) return NULL;

    KTTrace *tr = alloc_trace(root_code, root_pc, stack_depth, 0, NULL);
    if (!tr) return NULL;

    Recorder *R = (Recorder *)PyMem_Calloc(1, sizeof(Recorder));
    if (!R) { kt_free_trace(tr); return NULL; }
    R->tstate = tstate;
    R->tr = tr;
    R->depth = 0;
    R->start_code = root_code;
    R->start_pc = root_pc;
    R->start_stack_depth = stack_depth;

    root->instr_ptr = *next_instr_p;
    root->stackpointer = *sp_p;

    /* Loop header starts right at trace entry so bridges can jump directly back! */
    emit_ir(R, IR_LOOP_HEADER, KT_T_VOID, KT_REF_NONE, KT_REF_NONE, 0, -1);
    init_shadow_from_frame(R, 0, root, 1, 0);

    int rc = 0;
    while (!R->aborted) {
        rc = rec_step(R);
        if (rc != 0) break;
    }

    sync_out_state(R, frame_p, next_instr_p, sp_p);
    int ok = (rc == 2 && !R->aborted);
    if (!ok) {
        static int kt_dbg_ab = -1;
        if (kt_dbg_ab < 0) kt_dbg_ab = (getenv("KT_DEBUG") != NULL);
        if (kt_dbg_ab) {
            ShadowFrame *tf = &R->frames[R->depth];
            _Py_CODEUNIT *tbc = _PyFrame_GetBytecode(tf->cf);
            int op = _PyOpcode_Deopt[tbc[tf->pc].op.code];
            fprintf(stderr, "[KT ABORT %s=%s:%d] at %s:%d depth=%d steps=%d ir=%d op=%d\n",
                    tr->is_bridge ? "bridge" : "root",
                    PyUnicode_AsUTF8(tr->root_code->co_qualname), tr->root_pc,
                    PyUnicode_AsUTF8(tf->code->co_qualname), tf->pc,
                    R->depth, R->steps, tr->n_ir, op);
        }
    }
    cleanup_vgen(R);
    PyMem_Free(R);
    if (!ok) {
        kt_free_trace(tr);
        return NULL;
    }
    return tr;
}

static uint16_t
map_live_ref(const KTGuard *tg, const uint16_t *live_map, uint16_t orig)
{
    for (int k = 0; k < tg->n_live; k++) {
        if (tg->live[k].ref == orig) return live_map[k];
    }
    return KT_REF_NONE;
}

KTTrace *
kt_record_bridge(PyThreadState *tstate,
                 _PyInterpreterFrame **frame_p,
                 _Py_CODEUNIT **next_instr_p,
                 _PyStackRef **sp_p,
                 KTGuard *trigger_guard)
{
    KTTrace *parent = trigger_guard->owner;
    KTTrace *root_tr = parent->root_trace;
    if (!root_tr) return NULL;

    KTTrace *tr = alloc_trace(root_tr->root_code, root_tr->root_pc,
                              root_tr->root_stack_depth, 1, root_tr);
    if (!tr) return NULL;
    tr->parent_guard = trigger_guard;
    tr->bridge_depth = parent->bridge_depth + 1;

    Recorder *R = (Recorder *)PyMem_Calloc(1, sizeof(Recorder));
    if (!R) { kt_free_trace(tr); return NULL; }
    R->tstate = tstate;
    R->tr = tr;
    R->start_code = root_tr->root_code;
    R->start_pc = root_tr->root_pc;
    R->start_stack_depth = root_tr->root_stack_depth;

    /* Walk reconstructed CPython frames from *frame_p down to depth 0 */
    int nframes = trigger_guard->snap.nframes;
    if (nframes <= 0 || nframes > KT_MAX_FRAMES) {
        PyMem_Free(R); kt_free_trace(tr); return NULL;
    }
    _PyInterpreterFrame *cframes[KT_MAX_FRAMES];
    _PyInterpreterFrame *cf = *frame_p;
    for (int d = nframes - 1; d >= 0; d--) {
        if (!cf) { PyMem_Free(R); kt_free_trace(tr); return NULL; }
        cframes[d] = cf;
        cf = cf->previous;
    }
    R->depth = nframes - 1;

    /* Load live inputs transferred in exit_vals[0..n_live-1] */
    uint16_t *live_map = R->live_map;
    for (int k = 0; k < trigger_guard->n_live; k++) {
        uint16_t orig_ref = trigger_guard->live[k].ref;
        uint8_t orig_type = parent->ir[orig_ref].type;
        live_map[k] = emit_ir(R, IR_LOAD_EXIT_VAL, orig_type, KT_REF_NONE, KT_REF_NONE, (uint64_t)k, -1);
    }

    /* Map snapshot entries back onto shadow frames */
    for (int d = 0; d < nframes; d++) {
        init_shadow_from_frame(R, d, cframes[d], 0, 1);
        KTSnapFrame *sf = &parent->snap_frames[trigger_guard->snap.first_frame + d];
        R->frames[d].pc = sf->pc;
        R->frames[d].return_off = sf->return_off;
        if (sf->func_ref != KT_REF_NONE) {
            R->frames[d].func_ref = map_live_ref(trigger_guard, live_map, sf->func_ref);
        }
        for (int ei = 0; ei < sf->num_entries; ei++) {
            KTSnapEntry *e = &parent->snap_entries[sf->first_entry + ei];
            ShadowVal sv = sv_null();
            if ((e->kind == KT_SV_CONST_OBJ || e->kind == KT_SV_IR_BOOL) && e->const_obj) {
                if (e->const_obj == Py_True || e->const_obj == Py_False) {
                    sv = sv_bool(emit_const_bool(R, e->const_obj == Py_True));
                    sv.const_obj = e->const_obj;
                } else {
                    sv = sv_obj(emit_const_obj(R, e->const_obj), e->const_obj);
                }
            } else if (e->kind == KT_SV_VIRT_LIST0) {
                sv.type = KT_T_VIRT; sv.vkind = VK_EMPTY_LIST;
            } else if (e->kind == KT_SV_VIRT_TUPLE0) {
                sv.type = KT_T_VIRT; sv.vkind = VK_EMPTY_TUPLE;
            } else if (e->kind == KT_SV_VIRT_DICT0) {
                sv.type = KT_T_VIRT; sv.vkind = VK_EMPTY_DICT;
            } else if (e->kind == KT_SV_VIRT_EMPTY_ITER) {
                sv.type = KT_T_VIRT; sv.vkind = VK_EMPTY_ITER;
            } else if (e->kind == KT_SV_VIRT_CHAIN1 || e->kind == KT_SV_VIRT_GEN1) {
                PyMem_Free(R); kt_free_trace(tr); return NULL;
            } else if (e->kind == KT_SV_VIRT_TUPLE1) {
                sv.type = KT_T_VIRT; sv.vkind = VK_TUPLE1;
                sv.va = map_live_ref(trigger_guard, live_map, e->ref);
                sv.vta = (e->subkind1 == KT_SV_IR_INT) ? KT_T_INT : KT_T_OBJ;
            } else if (e->kind == KT_SV_VIRT_RANGE || e->kind == KT_SV_VIRT_RANGEITER ||
                       e->kind == KT_SV_VIRT_REVLIST || e->kind == KT_SV_VIRT_LISTITER) {
                sv.type = KT_T_VIRT;
                sv.vkind = (e->kind == KT_SV_VIRT_RANGE) ? VK_RANGE :
                           (e->kind == KT_SV_VIRT_RANGEITER) ? VK_RANGE_ITER :
                           (e->kind == KT_SV_VIRT_REVLIST) ? VK_REV_LIST : VK_LIST_ITER;
                sv.va = map_live_ref(trigger_guard, live_map, e->ref);
                sv.vb = map_live_ref(trigger_guard, live_map, e->ref2);
                sv.vstep = 1;
            } else if (e->kind == KT_SV_VIRT_TUPLE2) {
                sv.type = KT_T_VIRT; sv.vkind = VK_TUPLE2;
                sv.va = map_live_ref(trigger_guard, live_map, e->ref);
                sv.vb = map_live_ref(trigger_guard, live_map, e->ref2);
                sv.vta = (e->subkind1 == KT_SV_IR_INT) ? KT_T_INT : KT_T_OBJ;
                sv.vtb = (e->subkind2 == KT_SV_IR_INT) ? KT_T_INT : KT_T_OBJ;
            } else if (e->kind == KT_SV_IR_OBJ || e->kind == KT_SV_IR_INT ||
                       e->kind == KT_SV_IR_TAGINT || e->kind == KT_SV_IR_BOOL) {
                uint16_t mapped = map_live_ref(trigger_guard, live_map, e->ref);
                if (e->kind == KT_SV_IR_OBJ) sv = sv_obj(mapped, NULL);
                else if (e->kind == KT_SV_IR_INT) sv = sv_int(mapped);
                else if (e->kind == KT_SV_IR_TAGINT) sv = sv_tagint(mapped);
                else sv = sv_bool(mapped);
            }
            if (e->slot < KT_MAX_SLOTS) R->frames[d].slots[e->slot] = sv;
        }
    }
    /* Bridges only need to write back potentially mutable root slots on re-entry to loop_entry */
    uint8_t root_ro[KT_MAX_SLOTS];
    compute_root_readonly(root_tr->root_code, root_ro);
    for (int s = 0; s < R->frames[0].nlocals + R->frames[0].sp && s < KT_MAX_SLOTS; s++) {
        if (!root_ro[s]) R->root_dirty[s] = 1;
    }

    int rc = 0;
    while (!R->aborted) {
        rc = rec_step(R);
        if (rc != 0) break;
    }

    sync_out_state(R, frame_p, next_instr_p, sp_p);
    int ok = (rc == 2 && !R->aborted);
    if (!ok) {
        static int kt_dbg_ab = -1;
        if (kt_dbg_ab < 0) kt_dbg_ab = (getenv("KT_DEBUG") != NULL);
        if (kt_dbg_ab) {
            ShadowFrame *tf = &R->frames[R->depth];
            _Py_CODEUNIT *tbc = _PyFrame_GetBytecode(tf->cf);
            int op = _PyOpcode_Deopt[tbc[tf->pc].op.code];
            fprintf(stderr, "[KT ABORT %s=%s:%d] at %s:%d depth=%d steps=%d ir=%d op=%d\n",
                    tr->is_bridge ? "bridge" : "root",
                    PyUnicode_AsUTF8(tr->root_code->co_qualname), tr->root_pc,
                    PyUnicode_AsUTF8(tf->code->co_qualname), tf->pc,
                    R->depth, R->steps, tr->n_ir, op);
        }
    }
    cleanup_vgen(R);
    PyMem_Free(R);
    if (!ok) {
        kt_free_trace(tr);
        return NULL;
    }
    return tr;
}
