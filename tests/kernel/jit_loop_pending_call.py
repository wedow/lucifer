# A pending call (Py_AddPendingCall) made from another thread runs on the main
# thread while it spins in a hot loop that makes no calls. A loop that never
# polls would spin forever: faulthandler ends the run with a traceback.
import _testcapi
import faulthandler
import threading

faulthandler.dump_traceback_later(60, exit=True)

ran = []
spinning = threading.Event()


def pending():
    ran.append(threading.current_thread() is threading.main_thread())


def schedule():
    spinning.wait()
    _testcapi._pending_threadfunc(pending)


for _ in range(3):
    ran.clear()
    spinning.clear()
    t = threading.Thread(target=schedule)
    t.start()
    i = 0
    while not ran:
        i += 1
        if i == 100000:
            spinning.set()
    t.join(30)
    print("pending call", ran, i >= 100000)
faulthandler.cancel_dump_traceback_later()
