#!/bin/bash
set -eu -o pipefail
d=$PWD/build/pandas-fusion
mkdir -p "$d/tmp"
export TMPDIR="$d/tmp" UV_CACHE_DIR="$d/uv-cache" UV_PYTHON_INSTALL_DIR="$d/python"
export XDG_DATA_HOME="$d/data" XDG_CACHE_HOME="$d/cache" XDG_STATE_HOME="$d/state"
export PYTHONDONTWRITEBYTECODE=1 OPENBLAS_NUM_THREADS=1
uv python install --no-bin 3.9
test -d "$d/cp39" || uv venv --python 3.9 "$d/cp39"
uv pip install --python "$d/cp39" --only-binary :all: numpy==1.26.4 pandas==2.2.2 python-dateutil==2.9.0.post0
curl -fsSL https://downloads.python.org/pypy/pypy3.9-v7.3.16-linux64.tar.gz -o "$d/pypy.tar.gz"
echo "95885b864c5b1560d6ae3bc1fd00b3732cac6db5328beb9cd425bf0cdee0e5b0  $d/pypy.tar.gz" | sha256sum -c -
tar -xf "$d/pypy.tar.gz" -C "$d"
test -d "$d/pp39" || uv venv --python "$d/pypy3.9-v7.3.16-linux64/bin/pypy3" "$d/pp39"
uv pip install --python "$d/pp39" --only-binary :all: numpy==1.26.4 python-dateutil==2.9.0.post0 pytz tzdata
pkg=pandas-2.2.2-py39hd7fe133_1
curl -fsSL "https://conda.anaconda.org/conda-forge/linux-64/$pkg.conda" -o "$d/$pkg.conda"
echo "4c013da65903f7be1d5192ccae45ddfe67d94af3f4babf2e0be0213f87c889e1  $d/$pkg.conda" | sha256sum -c -
unzip -p "$d/$pkg.conda" "pkg-$pkg.tar.zst" | tar --zstd -xf - -C "$d/pp39/lib/pypy3.9/site-packages" --strip-components=3 --wildcards 'lib/python3.9/site-packages/*'
for interpreter in cp39 pp39; do
    "$d/$interpreter/bin/python" -c 'import pandas, numpy; print(pandas.__version__, numpy.__version__, pandas.Series([1.]) * 2 + 1)'
done
