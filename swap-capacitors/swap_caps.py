#!/usr/bin/env python3
"""Swaps capacitor A for B and counts how often the meter shows a value of neither. Steps and results: README.md.
python3 swap_caps.py PORT [TRIES]        Needs pyserial. It only reads the meter, and logs every answer to log.tsv."""
import sys, time

CHARGE = 3.0        # seconds between two values of A: the tries are spread over this
NEAR = 0.025        # A's own values are closer together than this


def set_part(name):
    """You swap them when it says so. To run it unattended, switch your relays here instead."""
    print(f'  now {name}', flush=True)


def near(value, other):
    return bool(value and other) and abs(value / other - 1) <= NEAR


def test(ask, set_part=set_part, tries=20, clock=time.monotonic, sleep=time.sleep, log=None):
    start, wrong = clock(), 0

    def poll(part):
        farads = ask('MEAS?')
        if log:
            print(f'{clock() - start:.2f}', n, part, farads, sep='\t', file=log, flush=True)
        sleep(0.1)
        return float(farads)

    for n in range(1, tries + 1):
        set_part('A')
        before, a = 0, poll('A')
        while a == before or not near(a, before):      # until two values in a row agree
            before, a = a, poll('A')
        end = clock() + CHARGE * (n * 0.618 % 1)        # another moment of the charge each time
        while clock() < end:
            a = poll('A')
        set_part('B')
        neither = []
        while (value := poll('B')) != 0:                # B is too small for this range: it reads 0
            if value < 1 and not near(value, a):        # 9.91E+37: no reading
                neither.append(value)
        wrong += bool(neither)
        print(f'{n}:', ', '.join(f'{1e6 * v:.0f} uF' for v in dict.fromkeys(neither)) + f' (A is {1e6 * a:.0f})' if neither else 'fine', flush=True)
    print(f'A value of neither part in {wrong} of {tries} tries.')
    return wrong


def open_meter(name):
    import serial
    port = serial.Serial(name, 115200, timeout=1)

    def ask(question):
        for _ in range(5):
            while port.in_waiting:        # whole lines, or the end of a status line looks like an answer
                port.readline()
            port.write(question.encode() + b'\n')
            end = time.monotonic() + 1
            while time.monotonic() < end:
                answer = port.readline().decode(errors='replace').strip()
                if answer and '=' not in answer:       # skips the status line the meter sends every second
                    return answer
        sys.exit('The meter does not answer.')
    return ask


if __name__ == '__main__':
    ask = open_meter(sys.argv[1])
    print(ask('*IDN?').split(',')[-1])
    if ask('FUNC?') != '"CAP"' or ask('AUTO?') != '0' or ask('RANGE?') != '5 mF':
        sys.exit('The meter is not on capacitance with a manual range of 5 mF.')
    with open('log.tsv', 'w') as log:
        print('seconds', 'try', 'part', 'farads', sep='\t', file=log)
        test(ask, tries=int(sys.argv[2]) if len(sys.argv) > 2 else 20, log=log)
