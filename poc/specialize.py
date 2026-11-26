"""Compile the supported CPython bytecodes and the reached native path together."""
import dis
import inspect
import math
import platform
import subprocess
import sys
import types
from dataclasses import dataclass

import _engine
from binary import Image
from lift import Box, Native, Pair
from scalars import Double, Scalars, Unsupported, need


@dataclass(frozen=True)
class Module:
    key: str
    obj: types.ModuleType


@dataclass(frozen=True)
class Method:
    module: Module
    attr: str
    obj: object


NULL = object()


def plan(original, *, pieces=None):
    need(platform.machine() == "x86_64" and sys.platform == "linux" and
         sys.version_info[:2] == (3, 14), "requires Linux x86-64 CPython 3.14t")
    need(type(original) is types.FunctionType, "requires Python function")
    need(type(original.__globals__) is dict, "requires exact globals dictionary")
    code = original.__code__
    need(code.co_argcount == 2 and not code.co_kwonlyargcount and not code.co_exceptiontable
         and not code.co_freevars and not code.co_cellvars
         and not code.co_flags & (inspect.CO_VARARGS | inspect.CO_VARKEYWORDS |
                                  inspect.CO_GENERATOR | inspect.CO_COROUTINE |
                                  inspect.CO_ASYNC_GENERATOR), "unsupported frame")
    ir = Scalars()
    local = dict(zip(code.co_varnames, (Box(Double(0)), Box(Double(1)))))
    stack = []
    method = None
    lifter = None
    fresh = set()
    for i in dis.get_instructions(code, adaptive=False):
        op = i.opname
        if op == "RESUME":
            continue
        if op in {"LOAD_FAST_BORROW", "LOAD_FAST"}:
            stack.append(local[i.argval])
        elif op in {"LOAD_FAST_BORROW_LOAD_FAST_BORROW", "LOAD_FAST_LOAD_FAST"}:
            stack.extend(local[k] for k in i.argval)
        elif op == "STORE_FAST":
            local[i.argval] = stack.pop()
        elif op == "LOAD_CONST":
            need(type(i.argval) is float and math.isfinite(i.argval), "unsupported literal")
            stack.append(Box(ir.constant(i.argval)))
        elif op == "BINARY_OP":
            ops = {"+": "addsd", "*": "mulsd", "-": "subsd"}
            right, left = stack.pop(), stack.pop()
            need(isinstance(left, Box) and isinstance(right, Box) and i.argrepr in ops,
                 "unsupported numeric operation")
            value = Box(ir.binary(ops[i.argrepr], left.value, right.value))
            stack.append(value)
            fresh.add(value)
        elif op == "LOAD_GLOBAL":
            obj = original.__globals__[i.argval]
            need(type(obj) is types.ModuleType and not i.arg & 1, "requires exact module")
            stack.append(Module(i.argval, obj))
        elif op == "LOAD_ATTR":
            mod = stack.pop()
            need(isinstance(mod, Module) and not i.arg & 1, "unsupported attribute lookup")
            need(all(i.argval not in vars(t) for t in types.ModuleType.__mro__),
                 "module type attribute")
            stack.append(Method(mod, i.argval, vars(mod.obj)[i.argval]))
        elif op == "PUSH_NULL":
            stack.append(NULL)
        elif op == "BUILD_TUPLE":
            need(i.arg == 2 and len(stack) >= 2, "requires pair")
            stack[-2:] = [Pair(tuple(stack[-2:]))]
        elif op == "CALL":
            need(method is None and i.arg == 1, "requires one unary call")
            arg, receiver, method = stack.pop(), stack.pop(), stack.pop()
            need(isinstance(arg, Pair) and all(isinstance(x, Box) for x in arg.items)
                 and receiver is NULL and isinstance(method, Method), "call protocol")
            entry, base, path = _engine.entry(method.obj)
            image = Image(path, base)
            if pieces is not None:
                # End the compiled prefix at the materialized control boundary.
                need(not stack, "live stack at materialized call")
                pieces.append(ir.finish(*(x.value for x in arg.items)))
                ir = Scalars()
                arg = Pair((Box(Double(0)), Box(Double(1))))
            lifter = Native(image, _engine.layout(), ir, arg)
            result = lifter.run(entry - base)
            if pieces is not None:
                need(isinstance(result, Box), "materialized result type")
                pieces.append(ir.finish(result.value))
                # A diagnostic continuation has only the returned scalar. Its
                # straight-line arithmetic and finite literals have no exits.
                ir = Scalars(guard_nan=False)
                local.clear()
                fresh.clear()
                result = Box(Double(0))
            stack.append(result)
        elif op == "RETURN_VALUE":
            need(method is not None and len(stack) == 1 and isinstance(stack[0], Box)
                 and stack[0] in fresh and i.offset + 2 == len(code.co_code), "caller return")
            return code, method, ir.finish(stack.pop().value), ir, lifter
        else:
            raise Unsupported("unsupported bytecode " + op)
    raise Unsupported("missing return")


def optimize(original):
    try:
        code, method, blob, _, _ = plan(original)
        return _engine.install(original, method.module.key, method.module.obj, method.attr,
                               method.obj, blob, code)
    except (Unsupported, KeyError, IndexError, ValueError, TypeError, OSError,
            AttributeError, subprocess.SubprocessError):
        return original


def materialized(original, *, lifted):
    """Diagnostic compiled caller retaining the two boxes, pair, and native box."""
    pieces = []
    code, method, post, _, _ = plan(original, pieces=pieces)
    pre, middle = pieces
    blob = pre + post + (middle if lifted else b"")
    return _engine.install(original, method.module.key, method.module.obj, method.attr,
                           method.obj, blob, code, len(pre), len(pre + post) if lifted else 0)
