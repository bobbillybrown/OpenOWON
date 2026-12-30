#!/usr/bin/env python3
"""Finds how long a reading of a 15 ms recording takes, and counts how many are stored with the measuring screen and with the record screen open. Steps and results: README.md.
python3 count_readings.py PORT        (needs pyserial. It replaces the recording in the meter, and asks first)"""
import cmath, random, sys, time

SECONDS = 60                    # each of the two recordings that are compared
TIMING = 20                     # the one that finds how long a reading takes
# 65,310 clocks a reading is what I measured at 4.9152 MHz, 61,440 is the datasheet's formula
KNOWN = {'my meter with a 4.9152 MHz front end': 65310 / 4915.2, "4 MHz by the datasheet's formula": 61440 / 4000, '4 MHz if the time scales with the clock': 65310 / 4000}


def ask(port, question):
    for _ in range(5):                  # a query can get lost
        while port.in_waiting:          # whole lines, or the end of a status line looks like an answer
            port.readline()
        port.write(b'\n' + question.encode() + b'\n')
        for _ in range(2):              # the status line can come before the answer
            answer = port.readline().decode(errors='replace').strip()
            if answer and '=' not in answer:
                return answer
    sys.exit('The meter does not answer.')


def put(port, command, question, wanted):
    """Sends the command until the meter has taken it. Returns when that was."""
    for _ in range(5):
        port.write(b'\n' + command.encode() + b'\n')
        sent = time.monotonic()
        time.sleep(0.3)
        if ask(port, question) == wanted:
            return sent
    sys.exit(f'The meter did not take {command}')


def record(port, screen):
    """One recording. Returns its readings per second."""
    print(f'{screen} screen open, {SECONDS} s ... ', end='', flush=True)
    start = put(port, 'LOG:STAR', 'LOG:STAT?', '1')
    time.sleep(SECONDS - (time.monotonic() - start))
    if ask(port, 'LOG:STAT?') != '1':
        sys.exit('The recording ended early. Was a key pressed?')
    seconds = put(port, 'LOG:STOP', 'LOG:STAT?', '0') - start
    readings = int(ask(port, 'LOG:POIN?'))
    print(f'{readings} readings in {seconds:.1f} s', flush=True)
    return readings / seconds or sys.exit('No readings.')


def arrivals(port):
    """Asks for the number of readings all the time. Returns the moments at which it went up."""
    times, last, before = [], None, 0
    end = time.monotonic() + TIMING
    while (sent := time.monotonic()) < end:
        now = int(ask(port, 'LOG:POIN?'))
        got = time.monotonic()
        if last is not None and now > last and got - before < 0.02:     # else it isn't known well enough when
            times.append((before + got) / 2)
        last, before = now, sent
        time.sleep(random.uniform(0, 0.004))        # a steady rhythm of my own would show up in the result
    return times


def period(times):
    """The time per reading in ms, and how well the moments fit it (0 to 1). The readings keep time like a clock's ticks. A lost one is a tick that nobody
    heard: the others still fall on the beat. So nothing has to be assumed about how many got lost."""
    def fit(ms):
        return abs(sum(cmath.exp(2j * cmath.pi * 1000 * (t - times[0]) / ms) for t in times)) / len(times)
    if len(times) < 200:
        return 0, 0
    best = max((12 + i / 500 for i in range(3001)), key=fit)            # 12 to 18 ms
    return best, fit(best)


def test(port):
    before = [(name, ask(port, name + '?')) for name in ('FUNC', 'FUNC2', 'LOG:INT')]
    opened = False
    try:
        for name, value in ('FUNC', '"VOLT"'), ('FUNC2', 'NONe'), ('LOG:INT', '0.015'):
            if ask(port, name + '?') != value:
                put(port, f'{name} {value}', name + '?', value)
        time.sleep(5)                   # the meter finds its range and saves the interval
        print(f'How long does a reading take? {TIMING} s ... ', end='', flush=True)
        put(port, 'LOG:STAR', 'LOG:STAT?', '1')
        ms, fit = period(arrivals(port))
        put(port, 'LOG:STOP', 'LOG:STAT?', '0')
        print(f'{ms:.2f} ms (fit {fit:.2f})', flush=True)
        measuring = record(port, 'Measuring')
        opened = True
        port.write(b'\nSYST:KEY RECORD\n')
        time.sleep(1)
        shown = record(port, 'Record')
    finally:
        put(port, 'LOG:STOP', 'LOG:STAT?', '0')
        if opened:
            port.write(b'\nSYST:KEY F5\n')      # EXIT
        for name, value in before:
            if ask(port, name + '?') != value:
                put(port, f'{name} {"MAN" if (name, value) == ("LOG:INT", "0") else value}', name + '?', value)
    print(f'Record screen against measuring screen: {round(100 * (shown / measuring - 1)):+d} % readings')
    if fit < 0.4:
        print('The readings show no steady beat, so this run cannot tell how long one takes.')
        return measuring, shown, None
    print(f'Lost: {100 - measuring * ms / 10:.1f} % with the measuring screen, {100 - shown * ms / 10:.1f} % with the record screen')
    found = [name for name, real in KNOWN.items() if abs(ms / real - 1) < 0.005] or ['none of the times I know']
    print(f'A reading takes {ms:.2f} ms: {found[0]}')
    return measuring, shown, ms


if __name__ == '__main__':
    import serial
    port = serial.Serial(sys.argv[1], 115200, timeout=0.5)
    print(ask(port, '*IDN?').split(',')[-1])        # the firmware only, not the serial number
    if ask(port, 'LOG:STAT?') != '0':
        sys.exit('The meter is recording.')
    input(f'This replaces the recording in the meter ({ask(port, "LOG:POIN?")} readings). Enter: go on. Ctrl-C: stop. ')
    test(port)
