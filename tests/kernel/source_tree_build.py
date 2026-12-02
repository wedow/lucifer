"""The interpreter's reported source tree can build without its parent."""
from pathlib import Path
import subprocess
import sysconfig
import tempfile

srcdir = sysconfig.get_config_var("abs_srcdir") or sysconfig.get_config_var("srcdir")
tmp = Path(tempfile.mkdtemp(dir=Path.cwd()))
try:
    source = Path(tmp, "src")
    build = Path(tmp, "build")
    subprocess.run(["cp", "-R", srcdir, source], check=True)
    (build / "Objects").mkdir(parents=True)

    # Reuse configure's output to build one core object from the copied sources.
    subprocess.run(
        ["cp", sysconfig.get_makefile_filename(), sysconfig.get_config_h_filename(), build],
        check=True,
    )
    obj = "Objects/codeobject.o"
    result = subprocess.run(
        ["make", "-o", "Makefile", f"srcdir={source}", f"abs_srcdir={source}",
         f"VPATH={source}", obj],
        cwd=build, capture_output=True, text=True,
    )
    assert result.returncode == 0, result.stderr
    assert (build / obj).is_file()
finally:
    subprocess.run(["rm", "-rf", tmp], check=True)

print("copied source builds")
