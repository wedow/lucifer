# Class lookup leaves self explicit for both method descriptors and slot wrappers.
def noargs(values):
    for _ in values:
        result = str.upper("abc")
    return result


def one_arg(values):
    items = []
    for value in values:
        list.append(items, value)
    return len(items), items[0], items[-1]


def fastcall(values):
    for value in values:
        result = str.find("abcabc", "bc", value % 4, 6)
    return result


def slot_repr(values):
    for value in values:
        result = int.__repr__(value)
    return result


def slot_add(values):
    for value in values:
        result = int.__add__(value, 1)
    return result


def wrong_arity(values):
    for value in values:
        try:
            int.__repr__(value, None)
        except TypeError as exc:
            result = type(exc).__name__, str(exc)
        else:
            return "missing TypeError"
    return result


values = list(range(3000))
for run in (noargs, one_arg, fastcall, slot_repr, slot_add, wrong_arity):
    try:
        print(run.__name__, run(values))
    except TypeError as exc:
        print(run.__name__, type(exc).__name__, str(exc))
