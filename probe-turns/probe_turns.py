#!/usr/bin/env python3
"""Times how long the meter takes to get back to its 50 mV range. Steps and results: README.md.
python3 probe_turns.py PORT        (needs pyserial; it only reads the meter, and logs every answer to log.tsv)"""
import sys, time

ROUNDS = [1, 1, 1, 1, 1, 15]        # seconds to wait on 50 mV before going to High again
HIGH = 1                            # seconds on High
SMALL = ('50 mV', '500 mV')         # the ranges below High


def set_voltage(name):
    """You switch by hand when it says so. To run it unattended, set your generator here instead."""
    print(f'  now {name}', flush=True)


def test(ask, set_voltage=set_voltage, clock=time.monotonic, sleep=time.sleep, log=None):
    start, times = clock(), []

    def poll():
        rng, volts = ask('RANGE?'), ask('MEAS?')
        if log:
            print(f'{clock() - start:.2f}', rng, volts, sep='\t', file=log, flush=True)
        sleep(0.1)
        return rng

    def wait(is_done):
        while not is_done(poll()):
            pass
        return clock()

    def stay(seconds):
        end = clock() + seconds
        wait(lambda rng: clock() >= end)

    set_voltage('Low')
    wait(lambda rng: rng == '50 mV')
    for before in ROUNDS:
        stay(before)
        set_voltage('High')
        wait(lambda rng: rng and rng not in SMALL)
        stay(HIGH)
        set_voltage('Low')
        left = wait(lambda rng: rng in SMALL)  # the meter has seen Low
        times.append(wait(lambda rng: rng == '50 mV') - left)
        print(f'  back on 50 mV after {times[-1]:.1f} s', flush=True)
    return times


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
    if ask('FUNC?') != '"VOLT"' or ask('AUTO?') != '1':
        sys.exit('No answer, or the meter is not on DC volts, AUTO.')
    with open('log.tsv', 'w') as log:
        print('seconds', 'range', 'volts', sep='\t', file=log)
        print('Seconds:', *[round(t, 1) for t in test(ask, log=log)])
