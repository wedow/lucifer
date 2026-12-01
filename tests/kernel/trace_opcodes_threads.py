# A frame that traces opcodes while busy threads run around it gets every
# trace event it gets alone, and the same result.
import sys
import threading

stop = False


def spin():
    x = 0
    while not stop:
        x += 1


events = {}


def tracer(frame, event, arg):
    frame.f_trace_opcodes = True
    if frame.f_code is work.__code__:
        events[event] = events.get(event, 0) + 1
    return tracer


def work():
    s = 0
    for i in range(20000):
        s += i
    return s


def traced():
    events.clear()
    sys.settrace(tracer)
    result = work()
    sys.settrace(None)
    return result, dict(events)


alone = traced()
spinners = [threading.Thread(target=spin) for _ in range(4)]
for t in spinners:
    t.start()
crowded = traced()
stop = True
for t in spinners:
    t.join()
print(alone == crowded, crowded)
