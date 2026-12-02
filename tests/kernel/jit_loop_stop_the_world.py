# A stop-the-world taken by one thread (gc.collect(), sys._current_frames())
# completes while another thread spins in a hot loop that makes no calls, also
# a hundred in a row. A loop that never polls would never park and the request
# would wait forever: faulthandler ends the run with a traceback.
import faulthandler
import gc
import sys
import threading

faulthandler.dump_traceback_later(60, exit=True)

stop = [False]
spinning = threading.Event()
counts = []


def spin():
    i = 0
    while not stop[0]:
        i += 1
        if i == 100000:
            spinning.set()
    counts.append(i)


def collect_100():
    for _ in range(100):
        gc.collect()
    return 100


for request in (gc.collect, sys._current_frames, collect_100):
    stop[0] = False
    spinning.clear()
    counts.clear()
    t = threading.Thread(target=spin)
    t.start()
    spinning.wait()
    r = request()
    stop[0] = True
    t.join(30)
    print(request.__name__, type(r).__name__, t.is_alive(), counts[0] >= 100000)
faulthandler.cancel_dump_traceback_later()
