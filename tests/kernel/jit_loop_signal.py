# A signal sent to the main thread from another thread runs its Python handler
# while the main thread spins in a hot loop that makes no calls. A loop that
# never polls would spin forever: faulthandler ends the run with a traceback.
import faulthandler
import signal
import threading

faulthandler.dump_traceback_later(60, exit=True)

got = []
spinning = threading.Event()
main = threading.get_ident()


def handler(signum, frame):
    got.append((signum, frame.f_code.co_name))


def send():
    spinning.wait()
    signal.pthread_kill(main, signal.SIGUSR1)


def spin():
    i = 0
    while not got:
        i += 1
        if i == 100000:
            spinning.set()
    return i >= 100000


signal.signal(signal.SIGUSR1, handler)
for _ in range(3):
    got.clear()
    spinning.clear()
    t = threading.Thread(target=send)
    t.start()
    ok = spin()
    t.join(30)
    print("signal", ok, got == [(signal.SIGUSR1, "spin")])
faulthandler.cancel_dump_traceback_later()
