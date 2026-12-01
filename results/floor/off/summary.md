# Conformance floor: mode off (-X lucifer_jit=off)

| corpus | runs | unit s | total | PASS | FAIL | ERROR | SKIP | XFAIL | XPASS | TIMEOUT | CRASH | NOTRUN |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| kernel | 1 | 1943 | 965 | 964 | 1 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| difftest | 1 | 1402 | 193 | 193 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| jitcheck | 1 | 1 | 1 | 1 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| fuzzdiff | 1 | 2914 | 88000 | 87915 | 46 | 39 | 0 | 0 | 0 | 0 | 0 | 0 |
| libtest | 1 | 6770 | 58441 | 52603 | 3 | 2 | 5820 | 13 | 0 | 0 | 0 | 0 |
| ft-cpython | 1 | 2350 | 12873 | 12011 | 0 | 0 | 761 | 8 | 0 | 93 | 0 | 0 |
| pypi | 1 | 2120 | 139610 | 136196 | 94 | 0 | 2515 | 805 | 0 | 0 | 0 | 0 |
| numpy | 1 | 11295 | 52287 | 51137 | 5 | 0 | 1113 | 30 | 2 | 0 | 0 | 0 |

Unit s is the corpus's units' seconds summed; the last run took 3138 s of wall time with 2 jobs.

## ft-packages not run: results/ft-packages/inventory.json is not collected
