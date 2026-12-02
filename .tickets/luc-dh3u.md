---
id: luc-dh3u
status: open
deps: []
links: []
created: 2026-12-02T14:19:43Z
type: feature
priority: 1
parent: luc-dllt
tags: [jit, capability]
---
# jit: compile attribute loads on a class instead of ending the trace

The recorder has no path for LOAD_ATTR whose owner is a class (Cls.CONST, Cls.method, int.__repr__, a classmethod or staticmethod reached through the class): recording ends there, so no loop containing one is compiled past that point. What should exist: look the name up as type.__getattribute__ does (a data descriptor on the metaclass, then the class's own MRO with the descriptor bound to (None, cls), then the metaclass), and compile the result as a constant under guards on the class's identity and on the version tags of the class and its metaclass. Until the wrong metaclass-only path was removed (luc-xt58) this case produced wrong argument counts.

## Acceptance Criteria

A loop that reads a class constant, calls a function through its class, calls a classmethod and a staticmethod through the class, and calls int.__repr__(x) is compiled as one trace and matches stock in every lane, including after the class attribute is rebound mid-loop and after the class's __bases__ change.

