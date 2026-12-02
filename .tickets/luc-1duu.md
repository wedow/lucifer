---
id: luc-1duu
status: open
deps: []
links: []
created: 2026-12-02T18:20:21Z
type: feature
priority: 1
parent: luc-dllt
tags: [jit, capability]
---
# jit: a loop that adds floats is not compiled

The recorder ends the recording at BINARY_OP for float operands: a loop such as x = x + 0.25 runs in the interpreter in the default and forced modes. Seen while fixing luc-ubgo; not measured. Every numeric program with floats is affected.

## Acceptance Criteria

Loops doing float add, subtract, multiply, divide and comparison compile and match stock bit for bit (including nan, inf, signed zero and int/float mixes) in every lane, with instruction counts before and after.

