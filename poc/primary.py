import native


def calculate(a, b):
    x = a + 1.0
    y = b * 2.0
    return native.combine((x, y)) * 0.5
