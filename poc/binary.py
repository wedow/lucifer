"""Decode the file with binutils, then validate instructions and imports in memory."""
import ctypes
import os
import re
import subprocess
from dataclasses import dataclass

from scalars import need


@dataclass
class Instruction:
    op: str
    args: list
    end: int
    raw: bytes


class Image:
    def __init__(self, path, base):
        self.base = base
        self.regions = []
        stat = os.stat(path)
        with open("/proc/self/maps") as maps:
            for line in maps:
                span, perms, _, device, inode, *_ = line.split(maxsplit=5)
                major, minor = (int(x, 16) for x in device.split(":"))
                if (os.makedev(major, minor), int(inode)) == (stat.st_dev, stat.st_ino):
                    start, end = (int(x, 16) for x in span.split("-"))
                    self.regions.append((start - base, end - base, perms))
        def dump(*options):
            return subprocess.check_output(["objdump", *options, path], text=True,
                                           env=dict(os.environ, LC_ALL="C"))
        self.insns = {}
        for line in dump("-dw", "-Mintel").splitlines():
            m = re.fullmatch(r"\s*([0-9a-f]+):\t([0-9a-f ]+)\t([^#]+)(?:#.*)?", line)
            if m:
                pc = int(m[1], 16)
                raw = bytes.fromhex(m[2])
                words = m[3].strip().split(None, 1)
                args = words[1].split(",") if len(words) == 2 else []
                self.insns[pc] = Instruction(words[0], args, pc + len(raw), raw)
        self.reloc = {}
        for line in dump("-R").splitlines():
            words = line.split()
            if len(words) == 3 and words[1] in {"R_X86_64_GLOB_DAT", "R_X86_64_JUMP_SLOT"}:
                self.reloc[int(words[0], 16)] = words[2].split("@")[0]

    def read(self, pc, length, *, execute=False, readonly=False):
        need(any(start <= pc and pc + length <= end and p[0] == "r"
                 and (not execute or p[2] == "x") and (not readonly or p[1] != "w")
                 for start, end, p in self.regions), "unexpected image memory access")
        return ctypes.string_at(self.base + pc, length)

    def instruction(self, pc):
        need(pc in self.insns, "no decoded instruction")
        i = self.insns[pc]
        need(self.read(pc, len(i.raw), execute=True, readonly=True) == i.raw, "code changed")
        return i

    def cstring(self, pc):
        data = bytearray()
        for pos in range(128):
            byte = self.read(pc + pos, 1, readonly=True)
            if byte == b"\0":
                return bytes(data)
            data += byte
        need(False, "unbounded format string")

    def imported(self, pc, allowed):
        name = self.reloc.get(pc)
        need(name in allowed, "unsupported import " + str(name))
        address = int.from_bytes(self.read(pc, 8), "little")
        need(address == ctypes.cast(getattr(ctypes.pythonapi, name), ctypes.c_void_p).value,
             "unexpected resolved symbol")
        return name
