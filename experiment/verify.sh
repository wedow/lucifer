#!/bin/bash
set -eu
d=$PWD/build/pandas-fusion
export PYTHONDONTWRITEBYTECODE=1 OPENBLAS_NUM_THREADS=1 OMP_NUM_THREADS=1
"$RUNNER" test --max 15m -- "$PYTHON" experiment/test_fusion.py -v
"$RUNNER" test --max 15m -- env PYTHONPATH="$d" "$PYTHON" experiment/count.py > "$d/counts.json"
for vm in cp39 pp39; do
    "$RUNNER" test --max 15m -- env PYTHONPATH="$d/$vm" "$d/$vm/bin/python" experiment/count.py > "$d/$vm-counts.json"
done
