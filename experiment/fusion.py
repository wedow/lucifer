"""A two-operation, caller-guarded array hook for the stock Series dispatcher."""
import ctypes
import dis
import math
import operator
import sys
from contextvars import ContextVar
from pathlib import Path

import numpy as np
import pandas as pd
from pandas.api.extensions import ExtensionArray, ExtensionDtype
from pandas.core import ops


class _ProductDtype(ExtensionDtype):
    name = "private float64 product"
    type = np.float64
    kind = "f"


class _Product(ExtensionArray):
    """Only the stock Series constructor and the second array op see this."""
    dtype = _ProductDtype()

    def __init__(self, source, factor):
        self.source = source
        self.factor = factor

    def __len__(self):
        return len(self.source)

    def __getitem__(self, item):
        return self.source[item] * self.factor


_active = ContextVar("array plan", default=None)
_stock = ops.arithmetic_op
_dispatch_names = ("__mul__", "__add__", "_arith_method", "_construct_result",
                   "__init__", "__finalize__", "_align_for_op")
_dispatch = tuple(getattr(pd.Series, name) for name in _dispatch_names)
_numeric = np.dtype("float64")
_dso = ctypes.CDLL(str(Path("build/pandas-fusion/loop.so").resolve()))
_loop = _dso.affine_loop
_loop.argtypes = (ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
                  ctypes.c_double, ctypes.c_double)
_loop.restype = None


def _array_op(left, right, op):
    state = _active.get()
    if state is not None and type(right) is float:
        plan, source = state
        if op is operator.mul and left is source and right == plan.factor:
            return _Product(source, right)
        if (op is operator.add and type(left) is _Product
                and left.source is source and right == plan.offset):
            result = np.empty(len(source), dtype=_numeric)
            _loop(source.ctypes.data, result.ctypes.data, len(source), left.factor, right)
            plan.fused += 1
            return result
    return _stock(left, right, op)


def _constants(code):
    ins = list(dis.get_instructions(code))
    if (code.co_argcount == 1 and not code.co_exceptiontable and len(ins) == 7
            and [i.opname for i in ins] == ["RESUME", "LOAD_FAST_BORROW", "LOAD_CONST",
                                            "BINARY_OP", "LOAD_CONST", "BINARY_OP",
                                            "RETURN_VALUE"]
            and ins[1].arg == 0 and ins[3].argrepr == "*" and ins[5].argrepr == "+"
            and all(type(i.argval) is float and math.isfinite(i.argval) for i in (ins[2], ins[4]))):
        return ins[2].argval, ins[4].argval


class specialize:
    def __init__(self, func, enabled=True):
        self.func = func
        self.code = func.__code__
        constants = _constants(self.code)
        self.enabled = enabled and constants is not None
        self.factor, self.offset = constants or (None, None)
        self.fused = 0

    def __enter__(self):
        if ops.arithmetic_op is not _stock:
            raise RuntimeError("array hook already installed")
        ops.arithmetic_op = _array_op
        return self

    def __exit__(self, *exc):
        ops.arithmetic_op = _stock

    def run(self, s):
        if (self.enabled and self.func.__code__ is self.code and type(s) is pd.Series
                and type(s.index) is pd.RangeIndex and not s.attrs
                and type(s.name) in (type(None), str, int)
                and type(s.index.name) in (type(None), str, int)
                and type(s._values) is np.ndarray and s.dtype == _numeric
                and s._values.flags.c_contiguous and s._values.flags.aligned
                and not sys.gettrace() and not sys.getprofile()
                and not any(sys.monitoring.get_tool(i) is not None for i in range(6))
                and s.__dict__.keys() <= {"_mgr", "_attrs", "_flags", "_name"}
                and all(getattr(pd.Series, n) is f for n, f in zip(_dispatch_names, _dispatch))):
            token = _active.set((self, s._values))
            try:
                return self.func(s)
            finally:
                _active.reset(token)
        return self.func(s)
