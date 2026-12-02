/*
 * Kill-Test 1: Linear-Trace SSA Optimizer & Register Allocator
 *
 * Passes:
 *   1. Forward GVN / CSE / Redundant Guard Elimination / Heap Forwarding /
 *      Box-Unbox Cancellation / Virtual Tuple Folding
 *   2. Backward Dead Code Elimination (preserving guards, side effects,
 *      snapshot uses, and loop-back phis)
 *   3. Loop-Invariant Preamble Marking (for root traces)
 *   4. Live-Range Calculation & Linear-Scan Register Allocation
 */

#include "lu_jit.h"
#include <string.h>

/* ---- Forward Value & Heap Tracking State ---- */

typedef struct {
    PyTypeObject *known_type[KT_MAX_IR];
    uint32_t      known_tp_ver[KT_MAX_IR];
    PyObject     *known_obj[KT_MAX_IR];
    uint8_t       known_inline_valid[KT_MAX_IR];
    uint8_t       known_is_int[KT_MAX_IR];
    int64_t       known_int_val[KT_MAX_IR];
    uint32_t      known_dict_ver[KT_MAX_IR];
    uint16_t      canon[KT_MAX_IR];       /* forwarding alias */
    uint16_t      boxed_from[KT_MAX_IR];  /* if ref = BOX_INT(x), boxed_from[ref] = x */
    uint16_t      unboxed_of[KT_MAX_IR];  /* if ref = UNBOX_INT(o), unboxed_of[o] = ref */
    PyTypeObject *checked_tp[64];
    uint32_t      checked_tp_ver[64];
    int           n_checked_tp;
    PyObject     *checked_fn[64];
    uint32_t      checked_fn_ver[64];
    int           n_checked_fn;
    uint64_t      checked_global_epoch;
    PyObject     *const_obj_val[256];
    uint16_t      const_obj_ref[256];
    int           n_const_obj;
    int64_t       const_int_val[256];
    uint16_t      const_int_ref[256];
    int           n_const_int;
    uint16_t      const_bool_ref[2];
} KTOptState;

#define KT_MAX_HEAP_CACHE 128

typedef struct {
    uint16_t  obj_ref;
    int32_t   offset;
    uint16_t  val_ref;    /* KT_REF_NONE if known only via val_const */
    PyObject *val_const;  /* non-NULL if known compile-time constant PyObject* */
    uint8_t   kind;       /* 1 = inline_obj, 2 = inline_int, 3 = dict_slot, 4 = cell */
} KTHeapEntry;

static uint16_t
resolve_ref(const KTOptState *st, uint16_t r)
{
    if (r == KT_REF_NONE) return KT_REF_NONE;
    int guard = 0;
    while (st->canon[r] != r && guard++ < 16) {
        r = st->canon[r];
    }
    return r;
}

static int
ir_is_side_effect(uint8_t op)
{
    switch (op) {
        case IR_STORE_ROOT_SLOT:
        case IR_STORE_ROOT_TAGINT:
        case IR_STORE_INLINE_OBJ:
        case IR_STORE_INLINE_INT:
        case IR_STORE_DICT_SLOT:
        case IR_STORE_DICT_SLOT_INT:
        case IR_DICT_SET_STR:
        case IR_DICT_SET_STR_INT:
        case IR_LIST_SET:
        case IR_LIST_SET_INT:
        case IR_LIST_APPEND:
        case IR_SETITEM_OBJ:
        case IR_ENUM_STEP_RANGE:
        case IR_ENUM_STEP_LIST:
        case IR_CALL_HELPER_1:
        case IR_CALL_HELPER_2:
        case IR_CALL_OBJ_1:
        case IR_CALL_OBJ_2:
        case IR_CALL_METHOD_1:
        case IR_LOOP_HEADER:
        case IR_LOOP_BACK:
            return 1;
        default:
            return 0;
    }
}

static int
ir_is_guard(uint8_t op)
{
    return (op >= IR_GUARD_TYPE && op <= IR_GUARD_INT_NE);
}

static int
ir_clobbers_heap(uint8_t op)
{
    switch (op) {
        case IR_CALL_HELPER_1:
        case IR_CALL_HELPER_2:
        case IR_CALL_OBJ_1:
        case IR_CALL_OBJ_2:
        case IR_CALL_METHOD_1:
        case IR_SETITEM_OBJ:
            return 1;
        default:
            return 0;
    }
}

static inline int
ir_has_aux_ref(uint8_t op)
{
    switch (op) {
        case IR_LIST_SET:
        case IR_LIST_SET_INT:
        case IR_SETITEM_OBJ:
        case IR_DICT_SET_STR:
        case IR_DICT_SET_STR_INT:
        case IR_CALL_OBJ_2:
        case IR_CALL_METHOD_1:
            return 1;
        default:
            return 0;
    }
}

static int
ir_clobbers_caller_regs(uint8_t op)
{
    switch (op) {
        case IR_BOX_INT:
        case IR_STORE_DICT_SLOT:
        case IR_STORE_DICT_SLOT_INT:
        case IR_DICT_LOOKUP_STR:
        case IR_DICT_CONTAINS_STR:
        case IR_DICT_SET_STR:
        case IR_DICT_SET_STR_INT:
        case IR_LIST_SET:
        case IR_LIST_APPEND:
        case IR_SETITEM_OBJ:
        case IR_ENUM_STEP_RANGE:
        case IR_ENUM_STEP_LIST:
        case IR_STR_FROM_INT:
        case IR_STR_REPLACE_1:
        case IR_STR_JOIN_LIST:
        case IR_MARK_SAFE_STR:
        case IR_NEW_EMPTY_LIST:
        case IR_CALL_HELPER_1:
        case IR_CALL_HELPER_2:
        case IR_CALL_OBJ_1:
        case IR_CALL_OBJ_2:
        case IR_CALL_METHOD_1:
        case IR_OBJ_IS_TRUTHY:
            return 1;
        default:
            return 0;
    }
}

static void
heap_clear(KTHeapEntry *hc, int *nhc)
{
    *nhc = 0;
}

static void
heap_invalidate_offset(KTHeapEntry *hc, int *nhc, uint8_t kind, int32_t offset)
{
    int w = 0;
    for (int i = 0; i < *nhc; i++) {
        if (hc[i].kind == kind && hc[i].offset == offset) {
            continue;
        }
        hc[w++] = hc[i];
    }
    *nhc = w;
}

static KTHeapEntry *
heap_find_entry(KTHeapEntry *hc, int nhc, uint8_t kind, uint16_t obj, int32_t off)
{
    for (int i = nhc - 1; i >= 0; i--) {
        if (hc[i].kind == kind && hc[i].obj_ref == obj && hc[i].offset == off) {
            return &hc[i];
        }
    }
    return NULL;
}

static uint16_t
heap_find(const KTHeapEntry *hc, int nhc, uint8_t kind, uint16_t obj, int32_t off)
{
    for (int i = nhc - 1; i >= 0; i--) {
        if (hc[i].kind == kind && hc[i].obj_ref == obj && hc[i].offset == off) {
            return hc[i].val_ref;
        }
    }
    return KT_REF_NONE;
}

static void
heap_put(KTHeapEntry *hc, int *nhc, uint8_t kind, uint16_t obj, int32_t off, uint16_t val, PyObject *vconst)
{
    for (int i = 0; i < *nhc; i++) {
        if (hc[i].kind == kind && hc[i].obj_ref == obj && hc[i].offset == off) {
            hc[i].val_ref = val;
            hc[i].val_const = vconst;
            return;
        }
    }
    if (*nhc < KT_MAX_HEAP_CACHE) {
        hc[*nhc].kind = kind;
        hc[*nhc].obj_ref = obj;
        hc[*nhc].offset = off;
        hc[*nhc].val_ref = val;
        hc[*nhc].val_const = vconst;
        (*nhc)++;
    }
}

static void
rewrite_snapshot_refs(KTTrace *tr, const KTOptState *st)
{
    for (int i = 0; i < tr->n_snap_frames; i++) {
        KTSnapFrame *sf = &tr->snap_frames[i];
        if (sf->func_ref != KT_REF_NONE) {
            sf->func_ref = resolve_ref(st, sf->func_ref);
        }
    }
    for (int i = 0; i < tr->n_snap_entries; i++) {
        KTSnapEntry *e = &tr->snap_entries[i];
        if (e->kind == KT_SV_IR_OBJ || e->kind == KT_SV_IR_INT ||
            e->kind == KT_SV_IR_TAGINT || e->kind == KT_SV_IR_BOOL) {
            e->ref = resolve_ref(st, e->ref);
        }
        else if (e->kind == KT_SV_VIRT_RANGE || e->kind == KT_SV_VIRT_RANGEITER ||
                 e->kind == KT_SV_VIRT_REVLIST || e->kind == KT_SV_VIRT_LISTITER) {
            e->ref = resolve_ref(st, e->ref);
            e->ref2 = resolve_ref(st, e->ref2);
        }
        else if (e->kind == KT_SV_VIRT_TUPLE1) {
            e->ref = resolve_ref(st, e->ref);
        }
        else if (e->kind == KT_SV_VIRT_CHAIN1 || e->kind == KT_SV_VIRT_GEN1) {
            if (e->ref != KT_REF_NONE &&
                (e->subkind1 == KT_SV_IR_OBJ || e->subkind1 == KT_SV_IR_INT ||
                 e->subkind1 == KT_SV_IR_BOOL)) {
                e->ref = resolve_ref(st, e->ref);
            }
        }
        else if (e->kind == KT_SV_VIRT_TUPLE2) {
            if (e->subkind1 == KT_SV_IR_OBJ || e->subkind1 == KT_SV_IR_INT ||
                e->subkind1 == KT_SV_IR_BOOL) {
                e->ref = resolve_ref(st, e->ref);
            }
            if (e->subkind2 == KT_SV_IR_OBJ || e->subkind2 == KT_SV_IR_INT ||
                e->subkind2 == KT_SV_IR_BOOL) {
                e->ref2 = resolve_ref(st, e->ref2);
            }
        }
    }
    for (int i = 0; i < tr->n_phis; i++) {
        tr->phis[i].entry_ref = resolve_ref(st, tr->phis[i].entry_ref);
        tr->phis[i].back_ref = resolve_ref(st, tr->phis[i].back_ref);
    }
}

/* ---- Pass 1: Forward Optimization ---- */

static void
opt_forward(KTTrace *tr)
{
    KTOptState *st = (KTOptState *)PyMem_Calloc(1, sizeof(KTOptState));
    if (!st) return;

    KTHeapEntry hc[KT_MAX_HEAP_CACHE];
    int nhc = 0;

    for (int i = 0; i < tr->n_ir; i++) {
        st->canon[i] = (uint16_t)i;
        st->boxed_from[i] = KT_REF_NONE;
        st->unboxed_of[i] = KT_REF_NONE;
    }
    st->const_bool_ref[0] = KT_REF_NONE;
    st->const_bool_ref[1] = KT_REF_NONE;

    /* Seed bridge optimizer with proven facts from parent guard! */
    if (tr->is_bridge && tr->parent_guard != NULL) {
        KTGuard *pg = tr->parent_guard;
        st->checked_global_epoch = pg->parent_global_epoch;
        for (int k = 0; k < pg->n_parent_tp && st->n_checked_tp < 64; k++) {
            st->checked_tp[st->n_checked_tp] = pg->parent_tp[k];
            st->checked_tp_ver[st->n_checked_tp] = pg->parent_tp_ver[k];
            st->n_checked_tp++;
        }
        uint16_t exit_to_ir[64];
        for (int k = 0; k < 64; k++) exit_to_ir[k] = KT_REF_NONE;
        for (int i = 0; i < tr->n_ir && tr->ir[i].op == IR_LOAD_EXIT_VAL; i++) {
            if (tr->ir[i].aux < 64) exit_to_ir[tr->ir[i].aux] = (uint16_t)i;
        }
        for (int k = 0; k < pg->n_parent_heap; k++) {
            uint16_t oref = exit_to_ir[pg->parent_heap_obj_k[k]];
            if (oref == KT_REF_NONE) continue;
            uint16_t vref = (pg->parent_heap_val_k[k] >= 0) ? exit_to_ir[pg->parent_heap_val_k[k]] : KT_REF_NONE;
            PyObject *vc = pg->parent_heap_const[k];
            if (vref != KT_REF_NONE || vc != NULL) {
                heap_put(hc, &nhc, pg->parent_heap_kind[k], oref, pg->parent_heap_off[k], vref, vc);
            }
        }
    }

    for (int i = 0; i < tr->n_ir; i++) {
        KTIR *ins = &tr->ir[i];
        if (ins->flags & KT_IR_DEAD) continue;

        /* Rewrite operands to canonical refs */
        if (ins->a != KT_REF_NONE) ins->a = resolve_ref(st, ins->a);
        if (ins->b != KT_REF_NONE) ins->b = resolve_ref(st, ins->b);
        if (ir_has_aux_ref(ins->op)) {
            if (ins->aux < (uint64_t)tr->n_ir) {
                ins->aux = resolve_ref(st, (uint16_t)ins->aux);
            }
        }

        /* Reset heap forwarding across loop header boundary */
        if (ins->op == IR_LOOP_HEADER) {
            heap_clear(hc, &nhc);
            memset(st->known_inline_valid, 0, sizeof(st->known_inline_valid));
            st->checked_global_epoch = 0;
            st->n_checked_tp = 0;
            st->n_checked_fn = 0;
            continue;
        }

        switch (ins->op) {
            case IR_LOAD_EXIT_VAL: {
                if (tr->is_bridge && tr->parent_guard != NULL && ins->aux < 64) {
                    KTGuard *pg = tr->parent_guard;
                    if (pg->live_type[ins->aux] != NULL) {
                        st->known_type[i] = pg->live_type[ins->aux];
                    }
                    if (pg->live_obj[ins->aux] != NULL) {
                        st->known_obj[i] = pg->live_obj[ins->aux];
                    }
                    if (pg->live_inline_valid[ins->aux]) {
                        st->known_inline_valid[i] = 1;
                    }
                }
                break;
            }
            case IR_CONST_OBJ: {
                PyObject *o = (PyObject *)ins->aux;
                int dup = -1;
                for (int k = 0; k < st->n_const_obj; k++) {
                    if (st->const_obj_val[k] == o) { dup = k; break; }
                }
                if (dup >= 0) {
                    st->canon[i] = st->const_obj_ref[dup];
                    ins->flags |= KT_IR_DEAD;
                    break;
                }
                if (st->n_const_obj < 256) {
                    st->const_obj_val[st->n_const_obj] = o;
                    st->const_obj_ref[st->n_const_obj] = (uint16_t)i;
                    st->n_const_obj++;
                }
                st->known_obj[i] = o;
                if (o != NULL) {
                    st->known_type[i] = Py_TYPE(o);
                    if (PyLong_CheckExact(o)) {
                        int overflow = 0;
                        long long v = PyLong_AsLongLongAndOverflow(o, &overflow);
                        if (!overflow) {
                            st->known_is_int[i] = 1;
                            st->known_int_val[i] = (int64_t)v;
                        }
                    }
                }
                break;
            }
            case IR_CONST_INT: {
                int64_t v = (int64_t)ins->aux;
                int dup = -1;
                for (int k = 0; k < st->n_const_int; k++) {
                    if (st->const_int_val[k] == v) { dup = k; break; }
                }
                if (dup >= 0) {
                    st->canon[i] = st->const_int_ref[dup];
                    ins->flags |= KT_IR_DEAD;
                    break;
                }
                if (st->n_const_int < 256) {
                    st->const_int_val[st->n_const_int] = v;
                    st->const_int_ref[st->n_const_int] = (uint16_t)i;
                    st->n_const_int++;
                }
                st->known_is_int[i] = 1;
                st->known_int_val[i] = v;
                break;
            }
            case IR_CONST_BOOL: {
                int bv = ins->aux ? 1 : 0;
                ins->aux = (uint64_t)bv;
                if (st->const_bool_ref[bv] != KT_REF_NONE) {
                    st->canon[i] = st->const_bool_ref[bv];
                    ins->flags |= KT_IR_DEAD;
                } else {
                    st->const_bool_ref[bv] = (uint16_t)i;
                }
                break;
            }
            case IR_NOT_BOOL: {
                if (ins->a < tr->n_ir && tr->ir[ins->a].op == IR_CONST_BOOL) {
                    int nbv = tr->ir[ins->a].aux ? 0 : 1;
                    if (st->const_bool_ref[nbv] != KT_REF_NONE) {
                        st->canon[i] = st->const_bool_ref[nbv];
                        ins->flags |= KT_IR_DEAD;
                    } else {
                        ins->op = IR_CONST_BOOL;
                        ins->a = KT_REF_NONE;
                        ins->b = KT_REF_NONE;
                        ins->aux = (uint64_t)nbv;
                        st->const_bool_ref[nbv] = (uint16_t)i;
                    }
                }
                break;
            }

            case IR_GUARD_TYPE: {
                PyTypeObject *tp = (PyTypeObject *)ins->aux;
                if (st->known_type[ins->a] == tp) {
                    ins->flags |= KT_IR_DEAD;
                } else {
                    st->known_type[ins->a] = tp;
                }
                break;
            }
            case IR_GUARD_TYPE_VER: {
                uint32_t ver = (uint32_t)ins->aux;
                PyTypeObject *tp = (ins->a != KT_REF_NONE) ? st->known_type[ins->a]
                                   : ((ins->b != KT_REF_NONE && ins->b < tr->n_ir &&
                                       tr->ir[ins->b].op == IR_CONST_OBJ)
                                      ? (PyTypeObject *)tr->ir[ins->b].aux : NULL);
                int already = 0;
                if (ins->a != KT_REF_NONE && st->known_tp_ver[ins->a] == ver) {
                    already = 1;
                } else if (tp != NULL && ver != 0) {
                    for (int k = 0; k < st->n_checked_tp; k++) {
                        if (st->checked_tp[k] == tp && st->checked_tp_ver[k] == ver) {
                            already = 1;
                            break;
                        }
                    }
                }
                if (already) {
                    ins->flags |= KT_IR_DEAD;
                } else {
                    if (ins->a != KT_REF_NONE) st->known_tp_ver[ins->a] = ver;
                    if (tp != NULL && ver != 0 && st->n_checked_tp < 64) {
                        st->checked_tp[st->n_checked_tp] = tp;
                        st->checked_tp_ver[st->n_checked_tp] = ver;
                        st->n_checked_tp++;
                    }
                }
                break;
            }
            case IR_GUARD_OBJ_EQ: {
                PyObject *o = (PyObject *)ins->aux;
                if (st->known_obj[ins->a] == o) {
                    ins->flags |= KT_IR_DEAD;
                } else {
                    st->known_obj[ins->a] = o;
                    if (o) st->known_type[ins->a] = Py_TYPE(o);
                    for (int k = 0; k < nhc; k++) {
                        if (hc[k].val_ref == ins->a) hc[k].val_const = o;
                    }
                }
                break;
            }
            case IR_GUARD_OBJ_NE: {
                PyObject *o = (PyObject *)ins->aux;
                if (st->known_obj[ins->a] != NULL && st->known_obj[ins->a] != o) {
                    ins->flags |= KT_IR_DEAD;
                }
                break;
            }
            case IR_GUARD_INLINE_VALID: {
                if (st->known_inline_valid[ins->a]) {
                    ins->flags |= KT_IR_DEAD;
                } else {
                    st->known_inline_valid[ins->a] = 1;
                }
                break;
            }
            case IR_GUARD_DICT_KEYS_VER: {
                uint32_t v = (uint32_t)ins->aux;
                if (st->known_dict_ver[ins->a] == v && v != 0) {
                    ins->flags |= KT_IR_DEAD;
                } else {
                    st->known_dict_ver[ins->a] = v;
                }
                break;
            }
            case IR_GUARD_GLOBAL_EPOCH: {
                if (ins->aux != 0 && st->checked_global_epoch == ins->aux) {
                    ins->flags |= KT_IR_DEAD;
                } else {
                    st->checked_global_epoch = ins->aux;
                }
                break;
            }
            case IR_GUARD_FUNC_VER: {
                uint32_t fv = (uint32_t)ins->aux;
                PyObject *fo = (ins->a < tr->n_ir) ? st->known_obj[ins->a] : NULL;
                int already = 0;
                if (fo != NULL && fv != 0) {
                    for (int k = 0; k < st->n_checked_fn; k++) {
                        if (st->checked_fn[k] == fo && st->checked_fn_ver[k] == fv) {
                            already = 1;
                            break;
                        }
                    }
                }
                if (already) {
                    ins->flags |= KT_IR_DEAD;
                } else if (fo != NULL && fv != 0 && st->n_checked_fn < 64) {
                    st->checked_fn[st->n_checked_fn] = fo;
                    st->checked_fn_ver[st->n_checked_fn] = fv;
                    st->n_checked_fn++;
                }
                break;
            }
            case IR_GUARD_TRUE:
            case IR_GUARD_FALSE: {
                int orig_want_true = (ins->op == IR_GUARD_TRUE);
                uint16_t orig_c = ins->a;
                int want_true = orig_want_true;
                uint16_t c = orig_c;
                int nsteps = 0;
                while (c < tr->n_ir && tr->ir[c].op == IR_NOT_BOOL && nsteps++ < 8) {
                    want_true = !want_true;
                    c = resolve_ref(st, tr->ir[c].a);
                }
                if (c < tr->n_ir && tr->ir[c].op == IR_CONST_BOOL) {
                    int cv = (tr->ir[c].aux != 0);
                    if (cv == want_true) {
                        ins->flags |= KT_IR_DEAD;
                        break;
                    }
                }
                if (c < tr->n_ir) {
                    KTIR *cmp = &tr->ir[c];
                    uint8_t new_op = 0;
                    uint16_t na = KT_REF_NONE, nb = KT_REF_NONE;
                    uint64_t naux = 0;
                    if (cmp->op == IR_CMP_IS || cmp->op == IR_CMP_IS_NOT) {
                        int eq = (cmp->op == IR_CMP_IS) ? want_true : !want_true;
                        uint16_t ca = resolve_ref(st, cmp->a);
                        uint16_t cb = resolve_ref(st, cmp->b);
                        if (cb < tr->n_ir && tr->ir[cb].op == IR_CONST_OBJ) {
                            new_op = eq ? IR_GUARD_OBJ_EQ : IR_GUARD_OBJ_NE;
                            na = ca; nb = KT_REF_NONE; naux = tr->ir[cb].aux;
                        } else if (ca < tr->n_ir && tr->ir[ca].op == IR_CONST_OBJ) {
                            new_op = eq ? IR_GUARD_OBJ_EQ : IR_GUARD_OBJ_NE;
                            na = cb; nb = KT_REF_NONE; naux = tr->ir[ca].aux;
                        } else {
                            new_op = eq ? IR_GUARD_INT_EQ : IR_GUARD_INT_NE;
                            na = ca; nb = cb; naux = 0;
                        }
                    } else if (cmp->op >= IR_CMP_EQ_I64 && cmp->op <= IR_CMP_GE_I64) {
                        uint16_t ca = resolve_ref(st, cmp->a);
                        uint16_t cb = resolve_ref(st, cmp->b);
                        switch (cmp->op) {
                            case IR_CMP_EQ_I64: new_op = want_true ? IR_GUARD_INT_EQ : IR_GUARD_INT_NE; na = ca; nb = cb; break;
                            case IR_CMP_NE_I64: new_op = want_true ? IR_GUARD_INT_NE : IR_GUARD_INT_EQ; na = ca; nb = cb; break;
                            case IR_CMP_LT_I64: new_op = want_true ? IR_GUARD_INT_LT : IR_GUARD_INT_GE; na = ca; nb = cb; break;
                            case IR_CMP_GE_I64: new_op = want_true ? IR_GUARD_INT_GE : IR_GUARD_INT_LT; na = ca; nb = cb; break;
                            case IR_CMP_LE_I64: new_op = want_true ? IR_GUARD_INT_GE : IR_GUARD_INT_LT; na = cb; nb = ca; break;
                            case IR_CMP_GT_I64: new_op = want_true ? IR_GUARD_INT_LT : IR_GUARD_INT_GE; na = cb; nb = ca; break;
                        }
                    } else if (c != orig_c) {
                        new_op = want_true ? IR_GUARD_TRUE : IR_GUARD_FALSE;
                        na = c; nb = KT_REF_NONE; naux = 0;
                    }
                    if (new_op != 0) {
                        if (ins->guard_idx >= 0 && ins->guard_idx < tr->n_guards) {
                            KTGuard *g = &tr->guards[ins->guard_idx];
                            PyObject *fail_bool = orig_want_true ? Py_False : Py_True;
                            for (int fi = 0; fi < g->snap.nframes; fi++) {
                                KTSnapFrame *sf = &tr->snap_frames[g->snap.first_frame + fi];
                                for (int ei = 0; ei < sf->num_entries; ei++) {
                                    KTSnapEntry *e = &tr->snap_entries[sf->first_entry + ei];
                                    if (e->kind == KT_SV_IR_BOOL && resolve_ref(st, e->ref) == orig_c) {
                                        e->const_obj = fail_bool;
                                        /* Only stress can exit before testing the condition. */
                                        if (lu_jit_stress_deopt <= 0) {
                                            e->kind = KT_SV_CONST_OBJ;
                                            e->ref = KT_REF_NONE;
                                        }
                                    }
                                }
                            }
                        }
                        ins->op = new_op;
                        ins->a = na;
                        ins->b = nb;
                        ins->aux = naux;
                        if (new_op == IR_GUARD_OBJ_EQ && na < tr->n_ir) {
                            PyObject *o = (PyObject *)naux;
                            if (st->known_obj[na] == o) {
                                ins->flags |= KT_IR_DEAD;
                            } else {
                                st->known_obj[na] = o;
                                if (o) st->known_type[na] = Py_TYPE(o);
                                for (int k = 0; k < nhc; k++) {
                                    if (hc[k].val_ref == na) hc[k].val_const = o;
                                }
                            }
                        } else if (new_op == IR_GUARD_OBJ_NE && na < tr->n_ir) {
                            PyObject *o = (PyObject *)naux;
                            if (st->known_obj[na] != NULL && st->known_obj[na] != o) {
                                ins->flags |= KT_IR_DEAD;
                            }
                        } else if ((new_op == IR_GUARD_INT_EQ || new_op == IR_GUARD_INT_NE ||
                                    new_op == IR_GUARD_INT_LT || new_op == IR_GUARD_INT_GE) &&
                                   na < tr->n_ir && nb < tr->n_ir &&
                                   tr->ir[na].type == KT_T_INT && tr->ir[nb].type == KT_T_INT &&
                                   st->known_is_int[na] && st->known_is_int[nb]) {
                            int64_t va = st->known_int_val[na], vb = st->known_int_val[nb];
                            int ok = (new_op == IR_GUARD_INT_EQ) ? (va == vb) :
                                     (new_op == IR_GUARD_INT_NE) ? (va != vb) :
                                     (new_op == IR_GUARD_INT_LT) ? (va < vb) : (va >= vb);
                            if (ok) ins->flags |= KT_IR_DEAD;
                        }
                    }
                }
                break;
            }

            /* Box / Unbox cancellation */
            case IR_BOX_INT:
                st->boxed_from[i] = ins->a;
                st->known_type[i] = &PyLong_Type;
                if (st->known_is_int[ins->a]) {
                    st->known_is_int[i] = 1;
                    st->known_int_val[i] = st->known_int_val[ins->a];
                }
                break;

            case IR_UNBOX_INT: {
                if (st->boxed_from[ins->a] != KT_REF_NONE) {
                    st->canon[i] = st->boxed_from[ins->a];
                    ins->flags |= KT_IR_DEAD;
                } else if (st->known_is_int[ins->a]) {
                    int64_t kv = st->known_int_val[ins->a];
                    ins->op = IR_CONST_INT;
                    ins->a = KT_REF_NONE;
                    ins->b = KT_REF_NONE;
                    ins->guard_idx = -1;
                    ins->aux = (uint64_t)kv;
                    st->known_is_int[i] = 1;
                    st->known_int_val[i] = kv;
                } else if (st->unboxed_of[ins->a] != KT_REF_NONE) {
                    st->canon[i] = st->unboxed_of[ins->a];
                    ins->flags |= KT_IR_DEAD;
                } else {
                    st->unboxed_of[ins->a] = (uint16_t)i;
                }
                break;
            }

            /* Inline attribute forwarding */
            case IR_LOAD_INLINE_OBJ: {
                KTHeapEntry *he = heap_find_entry(hc, nhc, 1, ins->a, (int32_t)ins->aux);
                if (he != NULL && he->val_ref != KT_REF_NONE) {
                    st->canon[i] = he->val_ref;
                    ins->flags |= KT_IR_DEAD;
                } else if (he != NULL && he->val_const != NULL) {
                    PyObject *o = he->val_const;
                    int dup = -1;
                    for (int k = 0; k < st->n_const_obj; k++) {
                        if (st->const_obj_val[k] == o) { dup = k; break; }
                    }
                    if (dup >= 0) {
                        st->canon[i] = st->const_obj_ref[dup];
                        ins->flags |= KT_IR_DEAD;
                    } else {
                        ins->op = IR_CONST_OBJ;
                        ins->a = KT_REF_NONE;
                        ins->b = KT_REF_NONE;
                        ins->guard_idx = -1;
                        ins->aux = (uint64_t)(uintptr_t)o;
                        if (st->n_const_obj < 256) {
                            st->const_obj_val[st->n_const_obj] = o;
                            st->const_obj_ref[st->n_const_obj] = (uint16_t)i;
                            st->n_const_obj++;
                        }
                        st->known_obj[i] = o;
                        st->known_type[i] = Py_TYPE(o);
                    }
                } else {
                    heap_put(hc, &nhc, 1, ins->a, (int32_t)ins->aux, (uint16_t)i, NULL);
                }
                break;
            }
            case IR_LOAD_INLINE_INT: {
                uint16_t prev = heap_find(hc, nhc, 2, ins->a, (int32_t)ins->aux);
                if (prev != KT_REF_NONE) {
                    st->canon[i] = prev;
                    ins->flags |= KT_IR_DEAD;
                } else {
                    heap_put(hc, &nhc, 2, ins->a, (int32_t)ins->aux, (uint16_t)i, NULL);
                }
                break;
            }
            case IR_STORE_INLINE_OBJ: {
                KTHeapEntry *he = heap_find_entry(hc, nhc, 1, ins->a, (int32_t)ins->aux);
                PyObject *old_c = he ? (he->val_const ? he->val_const
                                        : (he->val_ref != KT_REF_NONE ? st->known_obj[he->val_ref] : NULL))
                                     : NULL;
                PyObject *new_c = (ins->b < tr->n_ir) ? st->known_obj[ins->b] : NULL;
                if ((he && he->val_ref != KT_REF_NONE && he->val_ref == ins->b) ||
                    (old_c != NULL && old_c == new_c)) {
                    /* Provably redundant store (field already holds exact same object!) */
                    ins->flags |= KT_IR_DEAD;
                    break;
                }
                if (new_c != NULL && _Py_IsImmortal(new_c)) {
                    ins->flags |= KT_IR_VAL_IMM;
                }
                if (old_c != NULL && _Py_IsImmortal(old_c) &&
                    new_c != NULL && _Py_IsImmortal(new_c)) {
                    /* Both old & new are proven immortal -> 1-instruction mov! */
                    ins->flags |= KT_IR_NO_RC;
                } else if (old_c != NULL && _Py_IsImmortal(old_c)) {
                    ins->flags |= KT_IR_OLD_IMM;
                } else if (he != NULL) {
                    ins->flags |= KT_IR_OLD_OBJ;
                }
                /* Invalidate any cached loads at this offset across possible aliases, then record */
                heap_invalidate_offset(hc, &nhc, 1, (int32_t)ins->aux);
                heap_invalidate_offset(hc, &nhc, 2, (int32_t)ins->aux);
                heap_put(hc, &nhc, 1, ins->a, (int32_t)ins->aux, ins->b, new_c);
                break;
            }
            case IR_STORE_INLINE_INT: {
                heap_invalidate_offset(hc, &nhc, 1, (int32_t)ins->aux);
                heap_invalidate_offset(hc, &nhc, 2, (int32_t)ins->aux);
                heap_put(hc, &nhc, 2, ins->a, (int32_t)ins->aux, ins->b, NULL);
                break;
            }

            /* Cell forwarding */
            case IR_LOAD_CELL: {
                uint16_t prev = heap_find(hc, nhc, 4, ins->a, 0);
                if (prev != KT_REF_NONE) {
                    st->canon[i] = prev;
                    ins->flags |= KT_IR_DEAD;
                } else {
                    heap_put(hc, &nhc, 4, ins->a, 0, (uint16_t)i, NULL);
                }
                break;
            }

            /* Dict slot forwarding */
            case IR_LOAD_DICT_SLOT: {
                uint16_t prev = heap_find(hc, nhc, 3, ins->a, (int32_t)ins->aux);
                if (prev != KT_REF_NONE) {
                    st->canon[i] = prev;
                    ins->flags |= KT_IR_DEAD;
                } else {
                    heap_put(hc, &nhc, 3, ins->a, (int32_t)ins->aux, (uint16_t)i, NULL);
                }
                break;
            }
            case IR_STORE_DICT_SLOT: {
                heap_invalidate_offset(hc, &nhc, 3, (int32_t)ins->aux);
                heap_put(hc, &nhc, 3, ins->a, (int32_t)ins->aux, ins->b, NULL);
                break;
            }
            case IR_STORE_DICT_SLOT_INT: {
                heap_invalidate_offset(hc, &nhc, 3, (int32_t)ins->aux);
                break;
            }
            case IR_DICT_SET_STR:
            case IR_DICT_SET_STR_INT: {
                int w = 0;
                for (int k = 0; k < nhc; k++) {
                    if (hc[k].kind != 3) hc[w++] = hc[k];
                }
                nhc = w;
                memset(st->known_dict_ver, 0, sizeof(st->known_dict_ver));
                st->checked_global_epoch = 0;
                break;
            }

            /* Constant fold int comparisons & arithmetic */
            case IR_ADD_I64:
            case IR_SUB_I64:
            case IR_BITAND_I64:
            case IR_BITXOR_I64:
                if (st->known_is_int[ins->a] && st->known_is_int[ins->b]) {
                    int64_t va = st->known_int_val[ins->a];
                    int64_t vb = st->known_int_val[ins->b];
                    int64_t vr = 0;
                    int ovf = 0;
                    if (ins->op == IR_ADD_I64) ovf = __builtin_add_overflow(va, vb, &vr);
                    else if (ins->op == IR_SUB_I64) ovf = __builtin_sub_overflow(va, vb, &vr);
                    else if (ins->op == IR_BITAND_I64) vr = va & vb;
                    else vr = va ^ vb;
                    if (!ovf) {
                        ins->op = IR_CONST_INT;
                        ins->a = KT_REF_NONE;
                        ins->b = KT_REF_NONE;
                        ins->guard_idx = -1;
                        ins->aux = (uint64_t)vr;
                        st->known_is_int[i] = 1;
                        st->known_int_val[i] = vr;
                    }
                }
                break;

            default:
                if (ir_clobbers_heap(ins->op)) {
                    heap_clear(hc, &nhc);
                    memset(st->known_inline_valid, 0, sizeof(st->known_inline_valid));
                    memset(st->known_dict_ver, 0, sizeof(st->known_dict_ver));
                    st->n_checked_tp = 0;
                    st->n_checked_fn = 0;
                    st->checked_global_epoch = 0;
                }
                break;
        }
    }

    rewrite_snapshot_refs(tr, st);
    PyMem_Free(st);
}

/* ---- Pass 2: Dead Code Elimination & Snapshot Live-Ref Collection ---- */

static void
add_live(KTGuard *g, uint16_t ref)
{
    if (ref == KT_REF_NONE) return;
    for (int i = 0; i < g->n_live; i++) {
        if (g->live_refs[i] == ref) return;
    }
    if (g->n_live < 64) {
        g->live_refs[g->n_live++] = ref;
    }
}

static void
opt_dce_and_liveness(KTTrace *tr)
{
    uint8_t used[KT_MAX_IR];
    memset(used, 0, sizeof(used));

    /* Collect live IR refs needed by each guard's snapshot */
    for (int gi = 0; gi < tr->n_guards; gi++) {
        KTGuard *g = &tr->guards[gi];
        g->n_live = 0;
        if (g->ir_idx < tr->n_ir &&
            ((tr->ir[g->ir_idx].flags & KT_IR_DEAD) || tr->ir[g->ir_idx].guard_idx != gi)) {
            continue;
        }
        /* Frame functions first: deoptimization has no other way to find them */
        for (int fi = 0; fi < g->snap.nframes; fi++) {
            KTSnapFrame *sf = &tr->snap_frames[g->snap.first_frame + fi];
            if (sf->func_ref != KT_REF_NONE) {
                add_live(g, sf->func_ref);
                if (sf->func_ref < tr->n_ir) used[sf->func_ref] = 1;
            }
        }
        for (int fi = 0; fi < g->snap.nframes; fi++) {
            KTSnapFrame *sf = &tr->snap_frames[g->snap.first_frame + fi];
            for (int ei = 0; ei < sf->num_entries; ei++) {
                KTSnapEntry *e = &tr->snap_entries[sf->first_entry + ei];
                if (e->kind == KT_SV_IR_OBJ || e->kind == KT_SV_IR_INT ||
                    e->kind == KT_SV_IR_TAGINT || e->kind == KT_SV_IR_BOOL) {
                    add_live(g, e->ref);
                    if (e->ref < tr->n_ir) used[e->ref] = 1;
                }
                else if (e->kind == KT_SV_VIRT_RANGE || e->kind == KT_SV_VIRT_RANGEITER ||
                         e->kind == KT_SV_VIRT_REVLIST || e->kind == KT_SV_VIRT_LISTITER) {
                    add_live(g, e->ref);
                    if (e->ref < tr->n_ir) used[e->ref] = 1;
                    add_live(g, e->ref2);
                    if (e->ref2 < tr->n_ir) used[e->ref2] = 1;
                }
                else if (e->kind == KT_SV_VIRT_TUPLE1) {
                    add_live(g, e->ref);
                    if (e->ref < tr->n_ir) used[e->ref] = 1;
                }
                else if (e->kind == KT_SV_VIRT_CHAIN1 || e->kind == KT_SV_VIRT_GEN1) {
                    if (e->ref != KT_REF_NONE &&
                        (e->subkind1 == KT_SV_IR_OBJ || e->subkind1 == KT_SV_IR_INT ||
                         e->subkind1 == KT_SV_IR_BOOL)) {
                        add_live(g, e->ref);
                        if (e->ref < tr->n_ir) used[e->ref] = 1;
                    }
                }
                else if (e->kind == KT_SV_VIRT_TUPLE2) {
                    if (e->subkind1 == KT_SV_IR_OBJ || e->subkind1 == KT_SV_IR_INT ||
                        e->subkind1 == KT_SV_IR_BOOL) {
                        add_live(g, e->ref);
                        if (e->ref < tr->n_ir) used[e->ref] = 1;
                    }
                    if (e->subkind2 == KT_SV_IR_OBJ || e->subkind2 == KT_SV_IR_INT ||
                        e->subkind2 == KT_SV_IR_BOOL) {
                        add_live(g, e->ref2);
                        if (e->ref2 < tr->n_ir) used[e->ref2] = 1;
                    }
                }
            }
        }
    }

    /* Mark loop-back phi values used */
    for (int i = 0; i < tr->n_phis; i++) {
        if (tr->phis[i].entry_ref < tr->n_ir) used[tr->phis[i].entry_ref] = 1;
        if (tr->phis[i].back_ref < tr->n_ir) used[tr->phis[i].back_ref] = 1;
    }

    /* Backward sweep */
    for (int i = tr->n_ir - 1; i >= 0; i--) {
        KTIR *ins = &tr->ir[i];
        if (ins->flags & KT_IR_DEAD) continue;
        if (ir_is_side_effect(ins->op) || ir_is_guard(ins->op)) {
            used[i] = 1;
        }
        if (!used[i]) {
            ins->flags |= KT_IR_DEAD;
            continue;
        }
        if (ins->a != KT_REF_NONE && ins->a < tr->n_ir) used[ins->a] = 1;
        if (ins->b != KT_REF_NONE && ins->b < tr->n_ir) used[ins->b] = 1;
        if (ir_has_aux_ref(ins->op) && ins->aux < (uint64_t)tr->n_ir) {
            used[ins->aux] = 1;
        }
    }
}

/* ---- Pass 2.5: Record Proven Type / Inline / Epoch Facts Onto Each Guard For Child Bridges ---- */

static void
opt_record_guard_facts(KTTrace *tr)
{
    if (tr->n_ir <= 0 || tr->n_guards <= 0) return;
    PyTypeObject **kt = (PyTypeObject **)PyMem_Calloc((size_t)tr->n_ir, sizeof(PyTypeObject *));
    PyObject **ko = (PyObject **)PyMem_Calloc((size_t)tr->n_ir, sizeof(PyObject *));
    uint8_t *kiv = (uint8_t *)PyMem_Calloc((size_t)tr->n_ir, 1);
    if (!kt || !ko || !kiv) {
        PyMem_Free(kt);
        PyMem_Free(ko);
        PyMem_Free(kiv);
        return;
    }

    KTHeapEntry hc[KT_MAX_HEAP_CACHE];
    int nhc = 0;

    uint64_t gep = 0;
    PyTypeObject *ctp[16];
    uint32_t cver[16];
    int n_ctp = 0;

    if (tr->is_bridge && tr->parent_guard != NULL) {
        KTGuard *pg = tr->parent_guard;
        gep = pg->parent_global_epoch;
        for (int k = 0; k < pg->n_parent_tp && n_ctp < 16; k++) {
            ctp[n_ctp] = pg->parent_tp[k];
            cver[n_ctp] = pg->parent_tp_ver[k];
            n_ctp++;
        }
        uint16_t exit_to_ir[64];
        for (int k = 0; k < 64; k++) exit_to_ir[k] = KT_REF_NONE;
        for (int i = 0; i < tr->n_ir && tr->ir[i].op == IR_LOAD_EXIT_VAL; i++) {
            if (tr->ir[i].aux < 64) exit_to_ir[tr->ir[i].aux] = (uint16_t)i;
        }
        for (int k = 0; k < pg->n_parent_heap; k++) {
            uint16_t oref = exit_to_ir[pg->parent_heap_obj_k[k]];
            if (oref == KT_REF_NONE) continue;
            uint16_t vref = (pg->parent_heap_val_k[k] >= 0) ? exit_to_ir[pg->parent_heap_val_k[k]] : KT_REF_NONE;
            PyObject *vc = pg->parent_heap_const[k];
            if (vref != KT_REF_NONE || vc != NULL) {
                heap_put(hc, &nhc, pg->parent_heap_kind[k], oref, pg->parent_heap_off[k], vref, vc);
            }
        }
    }

    for (int i = 0; i < tr->n_ir; i++) {
        KTIR *ins = &tr->ir[i];
        if (ins->flags & KT_IR_DEAD) continue;

        if (ins->op == IR_LOOP_HEADER) {
            gep = 0;
            n_ctp = 0;
            nhc = 0;
            memset(kiv, 0, (size_t)tr->n_ir);
            continue;
        }

        /* Snapshot facts strictly BEFORE ins executes (so failing guard never assumes its own check passed!) */
        if (ins->guard_idx >= 0 && ins->guard_idx < tr->n_guards) {
            KTGuard *g = &tr->guards[ins->guard_idx];
            g->parent_global_epoch = gep;
            g->n_parent_tp = (uint8_t)n_ctp;
            for (int k = 0; k < n_ctp; k++) {
                g->parent_tp[k] = ctp[k];
                g->parent_tp_ver[k] = cver[k];
            }
            for (int k = 0; k < g->n_live; k++) {
                uint16_t r = g->live_refs[k];
                g->live_type[k] = (r < tr->n_ir) ? kt[r] : NULL;
                g->live_obj[k] = (r < tr->n_ir) ? ko[r] : NULL;
                g->live_inline_valid[k] = (r < tr->n_ir) ? kiv[r] : 0;
            }
            g->n_parent_heap = 0;
            for (int h = 0; h < nhc && g->n_parent_heap < 32; h++) {
                if (hc[h].kind != 1 && hc[h].kind != 2) continue;
                int ok = -1, vk = -1;
                for (int k = 0; k < g->n_live; k++) {
                    if (g->live_refs[k] == hc[h].obj_ref) ok = k;
                    if (hc[h].val_ref != KT_REF_NONE && g->live_refs[k] == hc[h].val_ref) vk = k;
                }
                if (ok < 0) continue;
                PyObject *vc = hc[h].val_const;
                if (vc == NULL && hc[h].val_ref < tr->n_ir) vc = ko[hc[h].val_ref];
                if (vk < 0 && vc == NULL) continue;
                int slot = g->n_parent_heap++;
                g->parent_heap_kind[slot] = hc[h].kind;
                g->parent_heap_obj_k[slot] = (uint8_t)ok;
                g->parent_heap_off[slot] = (int16_t)hc[h].offset;
                g->parent_heap_val_k[slot] = (int8_t)vk;
                g->parent_heap_const[slot] = vc;
            }
        }

        /* Update post-conditions after ins succeeds */
        switch (ins->op) {
            case IR_LOAD_EXIT_VAL:
                if (tr->is_bridge && tr->parent_guard != NULL && ins->aux < 64) {
                    kt[i] = tr->parent_guard->live_type[ins->aux];
                    ko[i] = tr->parent_guard->live_obj[ins->aux];
                    kiv[i] = tr->parent_guard->live_inline_valid[ins->aux];
                }
                break;
            case IR_CONST_OBJ:
                if (ins->aux != 0) {
                    ko[i] = (PyObject *)ins->aux;
                    kt[i] = Py_TYPE((PyObject *)ins->aux);
                }
                break;
            case IR_BOX_INT:
                kt[i] = &PyLong_Type;
                break;
            case IR_GUARD_TYPE:
                if (ins->a < tr->n_ir) kt[ins->a] = (PyTypeObject *)ins->aux;
                break;
            case IR_GUARD_OBJ_EQ:
                if (ins->a < tr->n_ir && ins->aux != 0) {
                    PyObject *o = (PyObject *)ins->aux;
                    ko[ins->a] = o;
                    kt[ins->a] = Py_TYPE(o);
                    for (int h = 0; h < nhc; h++) {
                        if (hc[h].val_ref == ins->a) hc[h].val_const = o;
                    }
                }
                break;
            case IR_GUARD_INLINE_VALID:
                if (ins->a < tr->n_ir) kiv[ins->a] = 1;
                break;
            case IR_GUARD_GLOBAL_EPOCH:
                gep = ins->aux;
                break;
            case IR_LOAD_INLINE_OBJ:
                heap_put(hc, &nhc, 1, ins->a, (int32_t)ins->aux, (uint16_t)i, NULL);
                break;
            case IR_LOAD_INLINE_INT:
                heap_put(hc, &nhc, 2, ins->a, (int32_t)ins->aux, (uint16_t)i, NULL);
                break;
            case IR_STORE_INLINE_OBJ: {
                PyObject *nc = (ins->b < tr->n_ir) ? ko[ins->b] : NULL;
                heap_invalidate_offset(hc, &nhc, 1, (int32_t)ins->aux);
                heap_invalidate_offset(hc, &nhc, 2, (int32_t)ins->aux);
                heap_put(hc, &nhc, 1, ins->a, (int32_t)ins->aux, ins->b, nc);
                break;
            }
            case IR_STORE_INLINE_INT:
                heap_invalidate_offset(hc, &nhc, 1, (int32_t)ins->aux);
                heap_invalidate_offset(hc, &nhc, 2, (int32_t)ins->aux);
                heap_put(hc, &nhc, 2, ins->a, (int32_t)ins->aux, ins->b, NULL);
                break;
            case IR_GUARD_TYPE_VER: {
                uint32_t v = (uint32_t)ins->aux;
                PyTypeObject *tp = (ins->a != KT_REF_NONE && ins->a < tr->n_ir) ? kt[ins->a]
                                   : ((ins->b != KT_REF_NONE && ins->b < tr->n_ir &&
                                       tr->ir[ins->b].op == IR_CONST_OBJ)
                                      ? (PyTypeObject *)tr->ir[ins->b].aux : NULL);
                if (tp != NULL && v != 0) {
                    int found = 0;
                    for (int k = 0; k < n_ctp; k++) {
                        if (ctp[k] == tp && cver[k] == v) { found = 1; break; }
                    }
                    if (!found && n_ctp < 16) {
                        ctp[n_ctp] = tp;
                        cver[n_ctp] = v;
                        n_ctp++;
                    }
                }
                break;
            }
            case IR_DICT_SET_STR:
            case IR_DICT_SET_STR_INT:
                gep = 0;
                break;
            default:
                if (ir_clobbers_heap(ins->op)) {
                    gep = 0;
                    n_ctp = 0;
                    nhc = 0;
                    memset(kiv, 0, (size_t)tr->n_ir);
                }
                break;
        }
    }

    PyMem_Free(kt);
    PyMem_Free(ko);
    PyMem_Free(kiv);
}

/* ---- Pass 3: Linear-Scan Register Allocation ----
 *
 * Reserved registers:
 *   RSP (4), RBP (5): trace stack frame
 *   R13 (13): _PyInterpreterFrame *root_frame
 *   RAX (0), RCX (1), RDX (2): emitter scratch registers
 *   (tstate, exit_vals, defer_n_ptr, tid live in [RBP - 48..-72])
 *
 * Allocatable registers:
 *   Callee-saved (survive C helper calls): RBX (3), R12 (12), R14 (14), R15 (15)
 *   Caller-saved (fast in call-free spans): R8 (8), R9 (9), R10 (10), R11 (11)
 */

static const int CALLEE_REGS[] = { 3, 12, 14, 15 };
static const int CALLER_REGS[] = { 8, 9, 10, 11 };

static void
opt_regalloc(KTTrace *tr)
{
    int last_use[KT_MAX_IR];
    uint8_t crosses_call[KT_MAX_IR];
    int n_calls_before[KT_MAX_IR + 1];

    n_calls_before[0] = 0;
    for (int i = 0; i < tr->n_ir; i++) {
        last_use[i] = -1;
        crosses_call[i] = 0;
        tr->ir[i].reg = -1;
        tr->ir[i].spill = -1;
        int is_call = (!(tr->ir[i].flags & KT_IR_DEAD) && ir_clobbers_caller_regs(tr->ir[i].op));
        n_calls_before[i + 1] = n_calls_before[i] + is_call;
    }

    /* Compute last_use for every live IR ref */
    for (int i = 0; i < tr->n_ir; i++) {
        KTIR *ins = &tr->ir[i];
        if (ins->flags & KT_IR_DEAD) continue;
        if (ins->a != KT_REF_NONE && ins->a < tr->n_ir) {
            if (i > last_use[ins->a]) last_use[ins->a] = i;
        }
        if (ins->b != KT_REF_NONE && ins->b < tr->n_ir) {
            if (i > last_use[ins->b]) last_use[ins->b] = i;
        }
        if (ir_has_aux_ref(ins->op) && ins->aux < (uint64_t)tr->n_ir) {
            if (i > last_use[ins->aux]) last_use[ins->aux] = i;
        }
        if (ins->guard_idx >= 0 && ins->guard_idx < tr->n_guards) {
            KTGuard *g = &tr->guards[ins->guard_idx];
            for (int k = 0; k < g->n_live; k++) {
                uint16_t r = g->live_refs[k];
                if (r < tr->n_ir && i > last_use[r]) {
                    last_use[r] = i;
                }
            }
        }
    }
    /* Loop-carried phi values are live to the end of the trace */
    for (int i = 0; i < tr->n_phis; i++) {
        uint16_t er = tr->phis[i].entry_ref;
        uint16_t br = tr->phis[i].back_ref;
        if (er < tr->n_ir && tr->n_ir - 1 > last_use[er]) last_use[er] = tr->n_ir - 1;
        if (br < tr->n_ir && tr->n_ir - 1 > last_use[br]) last_use[br] = tr->n_ir - 1;
    }

    for (int i = 0; i < tr->n_ir; i++) {
        if (last_use[i] > i) {
            if (n_calls_before[last_use[i] + 1] > n_calls_before[i + 1]) {
                crosses_call[i] = 1;
            }
        }
    }

    int reg_owner[16];
    for (int r = 0; r < 16; r++) reg_owner[r] = -1;
    int spill_owner[256];
    for (int s = 0; s < 256; s++) spill_owner[s] = -1;
    int next_spill = 0;

    /* For bridges, pre-allocate live IR_LOAD_EXIT_VAL entries preferring the parent trace's
     * exact register/spill slot so direct guard->bridge jumps need near-zero moves! */
    int start_ir = 0;
    if (tr->is_bridge && tr->parent_guard != NULL && tr->parent_guard->owner != NULL) {
        KTGuard *pg = tr->parent_guard;
        KTTrace *parent = pg->owner;
        while (start_ir < tr->n_ir && tr->ir[start_ir].op == IR_LOAD_EXIT_VAL) {
            start_ir++;
        }
        /* Sub-pass 1a: claim matching parent registers first */
        for (int i = 0; i < start_ir; i++) {
            KTIR *ins = &tr->ir[i];
            if ((ins->flags & KT_IR_DEAD) || last_use[i] < i || ins->aux >= pg->n_live) continue;
            uint16_t pref = pg->live_refs[ins->aux];
            if (pref >= parent->n_ir) continue;
            int preg = parent->ir[pref].reg;
            if (preg >= 0 && preg < 16 && reg_owner[preg] < 0) {
                int is_callee = (preg == 3 || preg == 12 || preg == 14 || preg == 15);
                int is_caller = (preg >= 8 && preg <= 11);
                if (is_callee || (is_caller && !crosses_call[i])) {
                    ins->reg = (int8_t)preg;
                    reg_owner[preg] = i;
                }
            }
        }
        /* Sub-pass 1b: allocate remaining live IR_LOAD_EXIT_VALs (free reg, else matching parent spill) */
        for (int i = 0; i < start_ir; i++) {
            KTIR *ins = &tr->ir[i];
            if ((ins->flags & KT_IR_DEAD) || last_use[i] < i || ins->reg >= 0 || ins->spill >= 0) continue;
            int chosen = -1;
            if (!crosses_call[i]) {
                for (int k = 0; k < (int)(sizeof(CALLER_REGS) / sizeof(CALLER_REGS[0])); k++) {
                    if (reg_owner[CALLER_REGS[k]] < 0) { chosen = CALLER_REGS[k]; break; }
                }
            }
            if (chosen < 0) {
                for (int k = 0; k < (int)(sizeof(CALLEE_REGS) / sizeof(CALLEE_REGS[0])); k++) {
                    if (reg_owner[CALLEE_REGS[k]] < 0) { chosen = CALLEE_REGS[k]; break; }
                }
            }
            if (chosen >= 0) {
                ins->reg = (int8_t)chosen;
                reg_owner[chosen] = i;
            } else {
                int sp = -1;
                if (ins->aux < pg->n_live) {
                    uint16_t pref = pg->live_refs[ins->aux];
                    if (pref < parent->n_ir) {
                        int psp = parent->ir[pref].spill;
                        if (psp >= 0 && psp < 240 && spill_owner[psp] < 0) {
                            sp = psp;
                            if (sp >= next_spill) next_spill = sp + 1;
                        }
                    }
                }
                if (sp < 0) {
                    for (int s = 0; s < next_spill; s++) {
                        if (spill_owner[s] < 0) { sp = s; break; }
                    }
                }
                if (sp < 0) sp = next_spill++;
                if (sp < 256) spill_owner[sp] = i;
                ins->spill = (int16_t)sp;
            }
        }
    }

    for (int i = start_ir; i < tr->n_ir; i++) {
        /* Free expired registers and spill slots */
        for (int r = 0; r < 16; r++) {
            int o = reg_owner[r];
            if (o >= 0 && last_use[o] < i) {
                reg_owner[r] = -1;
            }
        }
        for (int s = 0; s < next_spill; s++) {
            int o = spill_owner[s];
            if (o >= 0 && last_use[o] < i) {
                spill_owner[s] = -1;
            }
        }

        KTIR *ins = &tr->ir[i];
        if ((ins->flags & KT_IR_DEAD) || ins->type == KT_T_VOID || ins->type == KT_T_VIRT ||
            ins->op == IR_CONST_OBJ || ins->op == IR_CONST_INT ||
            ins->op == IR_CONST_BOOL || ins->op == IR_CONST_PTR) {
            continue;
        }
        if (last_use[i] < i) {
            /* Unused result (e.g. side-effect op with ignored result) */
            continue;
        }

        /* Try to allocate a register */
        int chosen = -1;
        if (!crosses_call[i]) {
            for (int k = 0; k < (int)(sizeof(CALLER_REGS) / sizeof(CALLER_REGS[0])); k++) {
                int r = CALLER_REGS[k];
                if (reg_owner[r] < 0) {
                    chosen = r;
                    break;
                }
            }
        }
        if (chosen < 0) {
            for (int k = 0; k < (int)(sizeof(CALLEE_REGS) / sizeof(CALLEE_REGS[0])); k++) {
                int r = CALLEE_REGS[k];
                if (reg_owner[r] < 0) {
                    chosen = r;
                    break;
                }
            }
        }

        if (chosen >= 0) {
            ins->reg = (int8_t)chosen;
            reg_owner[chosen] = i;
        } else {
            int sp = -1;
            for (int s = 0; s < next_spill; s++) {
                if (spill_owner[s] < 0) { sp = s; break; }
            }
            if (sp < 0) {
                sp = next_spill++;
            }
            if (sp < 256) spill_owner[sp] = i;
            ins->spill = (int16_t)sp;
        }
    }

    tr->n_spills = next_spill;
}

void
kt_optimize_trace(KTTrace *tr)
{
    opt_forward(tr);
    opt_dce_and_liveness(tr);
    opt_record_guard_facts(tr);
    opt_regalloc(tr);
}
