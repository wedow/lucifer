# Conformance floor: mode off (-X lucifer_jit=off)

| corpus | runs | unit s | total | PASS | FAIL | ERROR | SKIP | XFAIL | XPASS | TIMEOUT | CRASH | NOTRUN |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| kernel | 1 | 3574 | 965 | 958 | 7 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| difftest | 1 | 158 | 193 | 193 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| jitcheck | 1 | 1 | 1 | 1 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| fuzzdiff | 1 | 4404 | 88000 | 87914 | 47 | 39 | 0 | 0 | 0 | 0 | 0 | 0 |
| libtest | 1 | 6770 | 58441 | 52603 | 3 | 2 | 5820 | 13 | 0 | 0 | 0 | 0 |

Unit s is the corpus's units' seconds summed; the last run took 555 s of wall time with 8 jobs.
