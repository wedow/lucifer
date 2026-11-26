"""Straight-line binary64 SSA. Keep each value in its own SSE register."""
from dataclasses import dataclass
import struct


class Unsupported(Exception):
    pass


def need(ok, reason):
    if not ok:
        raise Unsupported(reason)


@dataclass(frozen=True)
class Double:
    reg: int


class Scalars:
    def __init__(self, *, guard_nan=True):
        self.code = bytearray()
        self.next_reg = 2
        self.constants = []
        self.exits = []
        self.trace = []
        # Preserve the interpreter's NaN payload selection, including signaling NaNs.
        if guard_nan:
            for reg in (0, 1):
                self.guard(Double(reg), Double(reg), "jp")

    def fresh(self):
        need(self.next_reg < 16, "scalar register budget")
        value = Double(self.next_reg)
        self.next_reg += 1
        return value

    def emit_rr(self, prefix, opcode, dst, src):
        need(isinstance(dst, Double) and isinstance(src, Double), "expected scalar")
        d, s = dst.reg, src.reg
        rex = 0x40 | ((d >> 3) << 2) | (s >> 3)
        self.code += prefix
        if rex != 0x40:
            self.code.append(rex)
        self.code += bytes((0x0f, opcode, 0xc0 | ((d & 7) << 3) | (s & 7)))

    def constant(self, number):
        result = self.fresh()
        self.code += b"\xf2" + (b"\x44" if result.reg >= 8 else b"")
        self.code += bytes((0x0f, 0x10, 5 | ((result.reg & 7) << 3)))
        self.constants.append((len(self.code), struct.pack("<d", number)))
        self.code += bytes(4)
        return result

    def binary(self, op, a, b):
        dst = self.fresh()
        self.emit_rr(b"\xf2", 0x10, dst, a)
        self.emit_rr(b"\xf2", {"addsd": 0x58, "subsd": 0x5c, "mulsd": 0x59}[op], dst, b)
        self.trace.append(f"v{dst.reg} = {op} v{a.reg}, v{b.reg}")
        return dst

    def guard(self, a, b, jump):
        flags = {"je": 4, "jne": 5, "jb": 2, "jbe": 6, "jae": 3, "ja": 7,
                 "jp": 10, "jnp": 11}
        need(jump in flags, "unsupported floating condition")
        self.emit_rr(b"\x66", 0x2e, a, b)
        self.code += bytes((0x0f, 0x80 + flags[jump]))
        self.exits.append(len(self.code))
        self.code += bytes(4)
        self.trace.append(f"exit if {jump} after ucomisd v{a.reg}, v{b.reg}")

    def finish(self, value, second=None):
        need(isinstance(value, Double), "caller result")
        self.code += b"\xf2" + (b"\x44" if value.reg >= 8 else b"")
        self.code += bytes((0x0f, 0x11, ((value.reg & 7) << 3) | 7))  # movsd [rdi],xmmN
        if second is not None:
            need(isinstance(second, Double), "second scalar")
            self.code += b"\xf2" + (b"\x44" if second.reg >= 8 else b"")
            self.code += bytes((0x0f, 0x11, 0x47 | ((second.reg & 7) << 3), 8))
        self.code += b"\xb8\x01\x00\x00\x00\xc3"  # success
        def patch(pos):
            struct.pack_into("<i", self.code, pos, len(self.code) - pos - 4)
        for pos in self.exits:
            patch(pos)
        self.code += b"\x31\xc0\xc3"  # pre-effect exit
        for pos, literal in self.constants:
            patch(pos)
            self.code += literal
        return bytes(self.code)
