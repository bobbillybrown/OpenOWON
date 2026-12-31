#!/usr/bin/env python3
"""Fills the log with a 15 ms recording, then records at 1 s. Does that recording get one reading a second, or one every 15 ms? Steps and results: README.md.
python3 next_recording.py PORT        (needs pyserial. It replaces the recording in the meter, and asks first)"""
import sys, time

FULL_S = 360            # the log is full after about 2:25 on my meter, later on one with a 4 MHz front end
NEXT_S, AGAIN_S = 20, 10        # the recording at 1 s after it, and the same once more after a stop
# question, command, value for the test. A dimming screen would end the 15 ms too early
SETTINGS = [('FUNC?', 'FUNC ', '"VOLT"'), ('FUNC2?', 'FUNC2 ', 'NONe'), ('LOG:FULL?', 'LOG:FULL ', 'STOP'),
            ('SYST:SETT? dim', 'SYST:SETT dim,', '0,NEVER'), ('LOG:INT?', 'LOG:INT ', '0.015')]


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


def change(port, question, command, value):
    if ask(port, question) != value:
        if (question, value) == ('LOG:INT?', '0'):      # recording by key
            command += 'MAN'
        else:
            command += value.split(',')[0]              # the dimming's answer is a number and its text
        put(port, command, question, value)


def count(port, seconds):
    """Starts a recording. Returns how many readings it has after that time."""
    start = put(port, 'LOG:STAR', 'LOG:STAT?', '1')
    time.sleep(max(0, seconds - (time.monotonic() - start)))
    readings = int(ask(port, 'LOG:POIN?'))
    print(f'{readings} readings in {seconds} s', flush=True)
    return readings


def test(port):
    before = [(question, command, ask(port, question)) for question, command, _ in SETTINGS]
    try:
        for setting in SETTINGS:
            change(port, *setting)
        time.sleep(5)                   # the meter finds its range and saves the settings
        print('Recording at 15 ms until the log is full, 2 to 4 minutes ... ', end='', flush=True)
        start = put(port, 'LOG:STAR', 'LOG:STAT?', '1')
        while ask(port, 'LOG:STAT?') != '0':
            if time.monotonic() - start > FULL_S:
                sys.exit(f'Not full after {FULL_S} s, so this run cannot tell.')
            time.sleep(1)
        seconds, readings = time.monotonic() - start, ask(port, 'LOG:POIN?')
        if readings != ask(port, 'LOG:CAP?'):
            sys.exit(f'It ended early, with {readings} readings, so this run cannot tell. Was a key pressed?')
        print(f'{readings} readings in {seconds:.0f} s', flush=True)
        change(port, 'LOG:INT?', 'LOG:INT ', '1')     # no LOG:STOP before the next recording: that would hide the fault
        print('The next recording, at 1 s ... ', end='', flush=True)
        after_full = count(port, NEXT_S)
        put(port, 'LOG:STOP', 'LOG:STAT?', '0')
        print('Stopped and started again ... ', end='', flush=True)
        after_stop = count(port, AGAIN_S)
    finally:
        for _ in range(2):              # with a full log nothing shows whether the meter got it, and it ends the 15 ms
            put(port, 'LOG:STOP', 'LOG:STAT?', '0')
        for setting in before:
            change(port, *setting)
    if not 9 <= after_stop <= 12:
        print("Can't tell: the recording after the stop should have about 10 readings.")
    elif after_full >= 200:
        print(f'The fault is there: about {NEXT_S} readings were due after the full recording, not {after_full}.')
    elif 19 <= after_full <= 22:
        print('The fault is not there: the recording after the full one got one reading a second.')
    else:
        print(f"Can't tell: {after_full} readings after the full recording are neither one a second nor one every 15 ms.")


if __name__ == '__main__':
    import serial
    port = serial.Serial(sys.argv[1], 115200, timeout=0.5)
    print(ask(port, '*IDN?').split(',')[-1])        # the firmware only, not the serial number
    if ask(port, 'LOG:STAT?') != '0':
        sys.exit('The meter is recording.')
    input(f'This replaces the recording in the meter ({ask(port, "LOG:POIN?")} readings). Enter: go on. Ctrl-C: stop. ')
    test(port)
