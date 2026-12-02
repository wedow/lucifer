"""Package case shards, shared by the free-threading driver and the floor."""
import collections


def case_shard(cases, index, total):
    """The cases of shard INDEX of TOTAL: stripes of test classes and module-level test functions
    in sorted order, so a class's cases, and a function's parametrizations, run together and in
    their own order (a test may rely on the one before it, as on a teardown that clears a cache).
    A group over a shard's share of the cases is cut into runs of that share, so no shard is
    mostly one group."""
    group = lambda case: '::'.join(case.split('[', 1)[0].split('::')[:2])
    share = -(-len(cases) // total)
    groups = collections.defaultdict(list)
    for case in sorted(cases):
        groups[group(case)].append(case)
    pieces = [members[i:i + share] for _, members in sorted(groups.items()) for i in range(0, len(members), share)]
    return {case for piece in pieces[index::total] for case in piece}
