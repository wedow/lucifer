"""KeyboardInterrupt while _imp.acquire_lock waits: as in CPython
(_PyRecursiveMutex_Lock) the wait is not interrupted, so the exception
arrives with the import lock held (luc-yi7s)."""
import _imp
import _thread
import sys
import threading

ready = threading.Event()
main = threading.main_thread()


def acquire():
    _imp.acquire_lock()


def at_acquire():
    """The main thread is on acquire's call line: no instruction before the
    call takes an interrupt, and the call takes it only once it returns."""
    frame = sys._current_frames()[main.ident]
    return frame.f_code is acquire.__code__ and frame.f_lineno == acquire.__code__.co_firstlineno + 1


def waiting():
    """The main thread sleeps: on the call line, in acquire_lock's wait."""
    with open(f'/proc/self/task/{main.native_id}/stat') as f:
        return f.read().rpartition(')')[2].split()[0] == 'S'


def holder():
    _imp.acquire_lock()
    ready.set()
    while not at_acquire():
        pass
    _thread.interrupt_main()
    while not waiting():
        pass
    _imp.release_lock()


t = threading.Thread(target=holder)
t.start()
ready.wait()
held = None
try:
    acquire()
    print('no interrupt')
except KeyboardInterrupt:
    try:
        _imp.release_lock()
        held = True
    except RuntimeError:
        held = False
t.join()
print('held when interrupted', held, _imp.lock_held())
