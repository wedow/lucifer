"""Execute a bounded native path with private virtual objects and a private stack."""
from dataclasses import dataclass
import re

from scalars import Double, Unsupported, need


@dataclass(frozen=True)
class Box:
    value: Double


@dataclass(frozen=True)
class Pair:
    items: tuple


@dataclass(frozen=True)
class Slot:
    offset: int


@dataclass(frozen=True)
class Literal:
    pc: int


API = {"PyTuple_Size", "PyTuple_GetItem", "PyFloat_AsDouble", "PyFloat_FromDouble",
       "PyArg_ParseTuple"}
MEM = re.compile(r"\[(\w+)([+-](?:0x[0-9a-f]+|[0-9]+))?\]")
SMALL = dict(eax="rax", ebx="rbx", ecx="rcx", edx="rdx", edi="rdi", esi="rsi")
CANARY = object()
PRESERVED = ("rbp", "rbx", "r12", "r13", "r14", "r15")
CALLER_SAVED = {"rax", "rcx", "rdx", "rdi", "rsi", "r8", "r9", "r10", "r11"}


def location(s):
    match = MEM.fullmatch(s.removeprefix("QWORD PTR "))
    need(match, "unsupported address " + s)
    return match[1], int(match[2] or "0", 0)


class Native:
    def __init__(self, image, layout, scalars, pair):
        self.image = image
        self.layout = layout
        self.ir = scalars
        self.saved = {r: object() for r in PRESERVED}
        self.reg = {r: object() for r in CALLER_SAVED}
        self.reg.update(self.saved, rsp=Slot(0), rsi=pair)
        self.stack = {}
        self.flags = None
        self.calls = []
        self.path = []

    def stack_slot(self, ptr):
        need(isinstance(ptr, Slot) and self.reg["rsp"].offset <= ptr.offset <= -8
             and ptr.offset % 8 == 0, "outside allocated private stack")
        return ptr.offset

    def read(self, operand, end):
        if operand == "QWORD PTR fs:0x28":
            # Linux/glibc x86-64 per-thread stack guard. No supported operation
            # can change it, detach the thread, or write outside our stack.
            return CANARY
        if operand.startswith("QWORD PTR "):
            base, disp = location(operand)
            if base == "rip":
                return self.image.imported(end + disp, {"PyFloat_Type", "PyTuple_Type"})
            obj = self.reg.get(base)
            if isinstance(obj, Slot):
                return self.stack[self.stack_slot(Slot(obj.offset + disp))]
            if isinstance(obj, Pair):
                if disp == self.layout["type"]:
                    return "PyTuple_Type"
                if disp == self.layout["size"]:
                    return len(obj.items)
                offset = disp - self.layout["items"]
                need(0 <= offset < len(obj.items) * 8 and offset % 8 == 0, "tuple bounds")
                return obj.items[offset // 8]
            if isinstance(obj, Box):
                if disp == self.layout["value"]:
                    return obj.value
                if disp == self.layout["type"]:
                    return "PyFloat_Type"
            raise Unsupported("unproven object load " + operand)
        if operand.startswith("0x") or operand.isdecimal():
            return int(operand, 0)
        value = self.reg[SMALL.get(operand, operand)]
        if operand in SMALL:
            need(type(value) is int, "truncated noninteger")
            return value & 0xffffffff
        return value

    def write(self, dst, value):
        if dst.startswith("QWORD PTR "):
            base, disp = location(dst)
            ptr = self.reg[base]
            need(isinstance(ptr, Slot), "externally visible store")
            self.stack[self.stack_slot(Slot(ptr.offset + disp))] = value
        elif dst in SMALL:
            need(type(value) is int, "truncated noninteger")
            self.reg[SMALL[dst]] = value & 0xffffffff
        else:
            need(re.fullmatch(r"r(?:[abcd]x|[sd]i|[bs]p|[89]|1[0-5])|xmm(?:[0-9]|1[0-5])", dst),
                 "unsupported register " + dst)
            self.reg[dst] = value

    def api(self, name):
        g = self.reg
        arg = g.get("rdi")
        if name == "PyFloat_FromDouble":
            need(isinstance(g.get("xmm0"), Double), "box input")
            result = Box(g["xmm0"])
        elif name == "PyFloat_AsDouble":
            need(isinstance(arg, Box), "float conversion may call Python")
            result = arg.value
        else:
            need(isinstance(arg, Pair), "API expects virtual tuple")
            if name == "PyTuple_GetItem":
                index = g["rsi"]
                need(type(index) is int and 0 <= index < len(arg.items), "tuple index")
                result = arg.items[index]
            elif name == "PyTuple_Size":
                result = len(arg.items)
            elif name == "PyArg_ParseTuple":
                fmt = g["rsi"]
                need(isinstance(fmt, Literal), "dynamic format")
                units = re.split(b"[:;]", self.image.cstring(fmt.pc), maxsplit=1)[0]
                need(units == b"d" * len(arg.items) and len(units) <= 2, "unsupported format")
                for reg, item in zip(("rdx", "rcx"), arg.items):
                    need(isinstance(item, Box), "parse may call Python")
                    self.stack[self.stack_slot(g[reg])] = item.value
                result = 1
            else:
                raise Unsupported(name)
        self.calls.append(name)
        for reg in list(g):
            if reg in CALLER_SAVED or reg.startswith("xmm"):
                del g[reg]
        g["xmm0" if isinstance(result, Double) else "rax"] = result
        self.flags = None
        return result

    def target(self, token, end):
        if token.startswith("QWORD PTR "):
            base, disp = location(token)
            need(base == "rip", "indirect branch")
            return self.image.imported(end + disp, API)
        address = int(token.split()[0], 16)
        dest = self.image.instruction(address)
        if dest.op == "jmp" and dest.args[0].startswith("QWORD PTR [rip"):
            return self.target(dest.args[0], dest.end)
        return address

    def returned(self, value):
        need(self.reg["rsp"] == Slot(0) and all(self.reg.get(r) is v
             for r, v in self.saved.items()), "unbalanced native frame")
        return value

    def run(self, pc):
        visited = set()
        while len(visited) < 128 and pc not in visited:
            visited.add(pc)
            i = self.image.instruction(pc)
            self.path.append(pc)
            op, args = i.op, i.args
            pc = i.end
            def read(x):
                return self.read(x, pc)
            if op in {"nop", "endbr64"}:
                continue
            if op in {"add", "sub"} and args[0] == "rsp":
                n = read(args[1])
                ptr = self.reg["rsp"].offset + (n if op == "add" else -n)
                need(-1024 <= ptr <= 0, "stack adjustment")
                if ptr > self.reg["rsp"].offset:
                    self.stack = {k: v for k, v in self.stack.items() if k >= ptr}
                self.reg["rsp"] = Slot(ptr)
                self.flags = None
            elif op == "push":
                value = read(args[0])
                offset = self.reg["rsp"].offset - 8
                need(offset >= -1024, "stack budget")
                self.reg["rsp"] = Slot(offset)
                self.stack[offset] = value
            elif op == "pop":
                need(args[0] != "rsp", "nonlinear stack")
                offset = self.stack_slot(self.reg["rsp"])
                self.write(args[0], self.stack.pop(offset))
                self.reg["rsp"] = Slot(offset + 8)
            elif op == "sub" and read(args[0]) is CANARY and read(args[1]) is CANARY:
                self.write(args[0], 0)
                self.flags = ("eq", True)
            elif op == "lea":
                base, offset = location(args[1])
                if base == "rip":
                    self.write(args[0], Literal(pc + offset))
                else:
                    ptr = self.reg[base]
                    need(isinstance(ptr, Slot), "lea base")
                    self.write(args[0], Slot(ptr.offset + offset))
            elif op in {"mov", "movsd", "movapd"}:
                self.write(args[0], read(args[1]))
            elif op in {"pxor", "xorps", "xorpd", "xor"} and args[0] == args[1]:
                if op == "xor":
                    self.write(args[0], 0)
                    self.flags = ("eq", True)
                else:
                    self.write(args[0], self.ir.constant(0.0))
            elif op in {"addsd", "subsd", "mulsd"}:
                self.write(args[0], self.ir.binary(op, read(args[0]), read(args[1])))
            elif op == "cmp":
                left, right = (read(a) for a in args)
                need(type(left) is type(right) and type(left) in (int, str), "unknown comparison")
                self.flags = ("eq", left == right)
            elif op == "test" and args[0] == args[1]:
                value = read(args[0])
                need(type(value) is int or isinstance(value, (Pair, Box)), "unknown test")
                self.flags = ("eq", type(value) is int and value == 0)
            elif op == "ucomisd":
                self.flags = ("fp", read(args[0]), read(args[1]))
            elif op in {"jmp", "call"}:
                dest = self.target(args[0], pc)
                if isinstance(dest, str):
                    result = self.api(dest)
                    if op == "jmp":
                        return self.returned(result)
                else:
                    need(op == "jmp", "unknown call")
                    pc = dest
            elif op.startswith("j") and self.flags:
                if self.flags[0] == "fp":
                    # Take the fallthrough as the hot path. Replay the original
                    # caller on any taken runtime branch, before visible effects.
                    self.ir.guard(*self.flags[1:], op)
                else:
                    need(op in {"je", "jne"}, "unknown integer flags")
                    if self.flags[1] == (op == "je"):
                        pc = int(args[0].split()[0], 16)
            elif op == "ret" and not args:
                return self.returned(self.reg["rax"])
            else:
                raise Unsupported("unsupported instruction " + op + " " + ",".join(args))
        raise Unsupported("cyclic or oversized path")
