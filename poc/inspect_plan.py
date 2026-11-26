"""Show the trusted imports, walked instructions and scalar lowering for one caller."""
import importlib
from pathlib import Path
import sys

from specialize import plan


if __name__ == "__main__":
    original = importlib.import_module(sys.argv[1]).calculate
    _, _, blob, ir, native = plan(original)
    for pc in native.path:
        i = native.image.insns[pc]
        print(f"{pc:04x}  {i.op} {', '.join(i.args)}")
    print("Resolved API operations:", *native.calls)
    print(*ir.trace, sep="\n")
    Path(sys.argv[2]).write_bytes(blob)
