# An exception sent with PyThreadState_SetAsyncExc reaches a thread spinning in
# a hot loop that makes no calls, and stops it where the loop runs. A loop that
# never polls would spin forever: faulthandler ends the run with a traceback.
import ctypes
import faulthandler
import threading

faulthandler.dump_traceback_later(60, exit=True)


class Stop(Exception):
    pass


ready = threading.Event()
result = []


def spin():
    i = 0
    try:
        while True:
            i += 1
            if i == 100000:
                ready.set()
    except Stop as e:
        result.append((i > 100000, e.__traceback__.tb_frame.f_code.co_name))


for _ in range(3):
    ready.clear()
    result.clear()
    t = threading.Thread(target=spin)
    t.start()
    ready.wait()
    n = ctypes.pythonapi.PyThreadState_SetAsyncExc(ctypes.c_ulong(t.ident), ctypes.py_object(Stop))
    t.join(30)
    print("async exception", n, t.is_alive(), result)
faulthandler.cancel_dump_traceback_later()
