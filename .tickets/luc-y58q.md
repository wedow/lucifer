---
id: luc-y58q
status: open
deps: []
links: []
created: 2026-12-02T17:57:03Z
type: bug
priority: 0
parent: luc-b7is
tags: [jit, threads, memory]
---
# jit: read lists and dict slots by the interpreter's lock-free protocol

Stage 4 of the design on luc-b7is. A compiled list read loads the size and the array pointer separately, never checks the capacity of the array it actually got, and does not test that the list is owned by this thread or marked shared, so a resize by another thread can make it read past the array or from an array freed at once. A compiled dict-slot read loads the keys object twice, once for the version check and once for the slot, with an offset computed for the first. The enumerate helper reads a list item and takes its reference in two steps.

## Acceptance Criteria

Tests with a reader in a compiled loop and writers that resize, clear and refill the list or dict match stock on repeated runs in every lane. The emitted sequences match the order the interpreter's lock-free getters use.

