#!/usr/bin/env python3
"""Counts the queries the meter leaves unanswered, without and with a recording. Steps and results: README.md.
python3 count_lost.py PORT        (needs pyserial. It replaces the recording in the meter, and asks first)"""
import re, sys, time

EVERY = 0.010                       # seconds between two queries
IDLE, RECORDING = 60, 120           # seconds of asking. The meter's memory is full after about 140 s of recording
NUMBER = re.compile(rb'[+-]?\d+(\.\d+)?(E[+-]?\d+)?\s*')


def count(port, seconds, name, log):
    """Sends MEAS? every 10 ms without waiting for the answers. Returns how many it sent and how many got no answer.
    Answers don't say which query they belong to, so it only counts them: a line that is just a number is an answer, the status
    line the meter sends every second is not. A late answer is missing for a moment, a lost one for good. So the lost ones are
    the fewest missing at any moment of a second, and in the end those still missing 1 s after the last query."""
    port.reset_input_buffer()
    port.timeout = 0.002
    start, rest, sent, answers, lost, second, fewest = time.monotonic(), b'', 0, 0, 0, 1, 0
    while (now := time.monotonic() - start) < seconds + 1:
        if now >= second:
            print(name, second, sent, answers, fewest, sep='\t', file=log, flush=True)
            if fewest > lost:
                print(f'  {name}, {second} s: {fewest - lost} lost', flush=True)
            lost, second, fewest = fewest, second + 1, sent
        if now < seconds and now >= sent * EVERY:
            port.write(b'MEAS?\n')
            sent += 1
        *lines, rest = (rest + port.read(port.in_waiting or 1)).split(b'\n')
        answers += sum(bool(NUMBER.fullmatch(line)) for line in lines)
        fewest = min(fewest, sent - answers)
    return f'{sent - answers} of {sent} lost'


def ask(port, question):
    port.timeout = 0.5
    for _ in range(5):                  # a query can get lost here too
        while port.in_waiting:          # whole lines, or the end of a status line looks like an answer
            port.readline()
        port.write(b'\n' + question.encode() + b'\n')
        for _ in range(2):              # the status line can come before the answer
            answer = port.readline().decode(errors='replace').strip()
            if answer and '=' not in answer:
                return answer
    sys.exit('The meter does not answer.')


def put(port, command, question, wanted):
    for _ in range(5):
        port.write(b'\n' + command.encode() + b'\n')
        time.sleep(0.3)
        if ask(port, question) == wanted:
            return
    sys.exit(f'The meter did not take {command}')


def test(port, log):
    interval = ask(port, 'LOG:INT?')
    results = [count(port, IDLE, 'idle', log)]
    try:
        put(port, 'LOG:INT 0.015', 'LOG:INT?', '0.015')
        put(port, 'LOG:STAR', 'LOG:STAT?', '1')
        results.append(count(port, RECORDING, 'recording', log))
    finally:
        put(port, 'LOG:STOP', 'LOG:STAT?', '0')
        put(port, f'LOG:INT {interval}' if interval != '0' else 'LOG:INT MAN', 'LOG:INT?', interval)
    print(f'Idle: {results[0]}. Recording: {results[1]}.')
    return results


if __name__ == '__main__':
    import serial
    port = serial.Serial(sys.argv[1], 115200)
    print(ask(port, '*IDN?').split(',')[-1])
    if ask(port, 'FUNC?') != '"VOLT"' or ask(port, 'LOG:STAT?') != '0':
        sys.exit('The meter is not on DC volts, or it is recording.')
    input(f'This replaces the recording in the meter ({ask(port, "LOG:POIN?")} readings). Enter: go on. Ctrl-C: stop. ')
    with open('log.tsv', 'w') as log:
        print('part', 'second', 'sent', 'answers', 'lost', sep='\t', file=log)
        test(port, log)
