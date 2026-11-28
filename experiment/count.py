import json
import sys

import numpy as np
import pandas as pd
import _meter
from cases import affine

modern = sys.version_info[:2] == (3, 14)
if modern:
    from fusion import specialize


pd.set_option("compute.use_numexpr", False)
_meter.install()
rows = []
for n in (32768, 8388608):
    s = pd.Series(np.arange(n, dtype="f8"), copy=False, name="v")
    for arm in (("stock", "off", "on") if modern else ("stock",)):
        if arm == "stock":
            _meter.start(8*n)
            result = affine(s)
            sample = _meter.stop()
        else:
            with specialize(affine, enabled=arm == "on") as plan:
                _meter.start(8*n)
                result = plan.run(s)
                sample = _meter.stop()
                assert plan.fused == int(arm == "on")
        allocs, size, full, arrays = sample
        assert full == (1 if arm == "on" else 2), sample
        if modern:
            assert arrays == allocs == (1 if arm == "on" else 4), sample
            assert size == (8*n if arm == "on" else 16*n + 16), sample
        assert result.iloc[-1] == (n - 1) * 2. + 1.
        rows.append(dict(n=n, arm=arm, calls=allocs, bytes=size,
                         full_buffers=full, ndarray_creations=arrays if modern else None))
print(json.dumps(rows, indent=2))
