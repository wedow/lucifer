# Agent rules

- `vendor/` (ignored) holds shallow clones of reference sources: CPython, PyPy, numpy, pyperformance, are-we-fast-yet, free-threaded-compatibility. Read and count them; never build, install or execute anything from them.
- Cite sources with URLs or file paths; mark anything not verified as "unverified".
- Commit nothing specific to a person, host or local environment: no home-directory paths, user names, hostnames, private repository names or local tool names. The repository is public.

## Architecture Boundaries

- `cpython/` is upstream CPython 3.15.2t with a minimal hook surface (~135 hand-edited lines across `bytecodes.c`, `dictobject.c`, `codeobject.c`, `pylifecycle.c`, `ceval.c`, `Makefile.pre.in`, `_testinternalcapi/interpreter.c`, `Tools/cases_generator/analyzer.py`, plus the six files `make regen-cases` generates from `bytecodes.c`). Interpreter hooks go in `bytecodes.c`, never in a generated file. Keep CPython diffs tiny and surgical so upstream upgrades stay cheap.
- `cpython/jit/` holds Lucifer's in-process free-threaded trace-tree JIT (`lu_jit.h`, `lu_record.c`, `lu_opt.c`, `lu_emit_x64.c`). Keep it inside `cpython/` so a copy of the interpreter source tree can build on its own. Put all recording, SSA optimization, register allocation, codegen, watcher logic, and deoptimization here.

## Workflow

- Open work is tracked with `tk` (tickets in `.tickets/`). Run `tk help` before using it, create tickets with `-a ""` (no assignee: the repo is public), and use `tk ready` to list unblocked work.
- Each task runs in its own git worktree and branch, named after its ticket. The coordinator reviews and merges to master.
- Tests are binary-level wherever possible. They run `bin/lucifer` on Python source and compare against stock CPython 3.15.2t (`-X lucifer_jit=off` or the CPython oracle), never against internal counters or struct offsets. Write the test first and show it failing.
- `make check-harness` and `make check-jit-unit` must pass before merge.
- Commits: terse conventional messages (lowercase imperative subject; the body says why). No attribution trailers.
- Maximal simplicity: the simplest mechanism that earns the result. Consolidate what you touch and delete what becomes dead.
- Held-out benchmarks are not in this repository. Builders never look for them or ask about them.

## Gates

- **Quick JIT gate:** `make check-jit-unit` runs `tests/jit/test_jit.py` in `off`, `on`, `always`, and `deopt:7` modes.
- **Per-change conformance gate:** `tools/floor quick` builds `bin/lucifer` and runs kernel, difftest, jitcheck, and the `results/floor/quick.tsv` slice. Diffs touching only `cpython/jit/` run `jit` and `deopt` modes. Changes elsewhere in `cpython/` or in `tools/` also run `off`.
- **Full conformance floor:** `tools/floor run --mode jit --out DIR`, the same for `deopt`, and `tools/floor compare results/floor/off DIR`.
- **Re-recording the off baseline:** `tools/floor run --mode off --out results/floor/off` on master after a deliberate conformance gain; never to absorb a regression.
