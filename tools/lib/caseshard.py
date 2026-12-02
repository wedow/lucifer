"""Package case shards, shared by the free-threading driver and the floor."""


def case_shard(cases, index, total):
    """The cases of shard INDEX of TOTAL: stripes of test classes and module-level test functions
    in sorted order, so a class's cases, and a function's parametrizations, run together and in
    their own order (a test may rely on the one before it, as on a teardown that clears a cache)."""
    group = lambda case: '::'.join(case.split('[', 1)[0].split('::')[:2])
    chosen = set(sorted({group(case) for case in cases})[index::total])
    return {case for case in cases if group(case) in chosen}
