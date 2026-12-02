"""Keep child interpreters in their kernelcheck lane."""
import ast
from pathlib import Path
import unittest

SOURCES = Path(__file__).resolve().parents[1] / "kernel"
FLAG_PROBES = {
    "jit_float_island",  # Deliberately varies the child's -X lucifer_stress setting.
    "site_startup",      # Varies startup flags and forwards the lane separately.
    "sys_flags",        # Reports sys.executable but does not launch it.
}
INTERPRETER_FLAGS = "subprocess._args_from_interpreter_flags()"
FORWARDED_FLAGS = {
    INTERPRETER_FLAGS,
    # Tests that need different isolation or site settings must still forward the lane.
    f"(arg for arg in {INTERPRETER_FLAGS} if arg not in ('-I', '-S'))",
}


def unforwarded_launches(source):
    """Require the inherited flags right after sys.executable, before any child arguments."""
    tree = ast.parse(source)
    forwarded = set()
    for node in ast.walk(tree):
        if isinstance(node, (ast.List, ast.Tuple)) and len(node.elts) >= 2:
            exe, flags = node.elts[:2]
            if isinstance(flags, ast.Starred) and ast.unparse(flags.value) in FORWARDED_FLAGS:
                forwarded.add(exe)
    return [node.lineno for node in ast.walk(tree)
            if isinstance(node, ast.Attribute) and node.attr == "executable"
            and isinstance(node.value, ast.Name) and node.value.id == "sys"
            and node not in forwarded]


class KernelChildFlagsTest(unittest.TestCase):
    def test_kernel_children_inherit_interpreter_flags(self):
        missing = []
        for path in sorted(SOURCES.glob("*.py")):
            if path.stem not in FLAG_PROBES:
                missing.extend(f"{path.stem}:{line}" for line in unforwarded_launches(path.read_bytes()))
        self.assertFalse(missing, "child interpreters without inherited flags:\n" + "\n".join(missing))

    def test_helper_does_not_hide_a_missing_or_misplaced_forward(self):
        source = f"""
def run(source):
    command = [sys.executable, '-c', source, *{INTERPRETER_FLAGS}]
    subprocess.run(command)
run('pass')
"""
        self.assertEqual(unforwarded_launches(source), [3])
        self.assertEqual(unforwarded_launches(
            source.replace(f"'-c', source, *{INTERPRETER_FLAGS}", f"*{INTERPRETER_FLAGS}, '-c', source")), [])
