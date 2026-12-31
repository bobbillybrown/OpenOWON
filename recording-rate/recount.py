#!/usr/bin/env python3
"""Counts the table and the other numbers of the pull request again, from data/:   python3 recount.py"""

FIRMWARE = 'main', 'pr'


def rows(name):
    return [line.split('\t') for line in open(f'data/{name}.tsv').read().splitlines()[1:]]


def stored_a_second(firmware, start, end):
    """In the recording at 15 ms, between two answers to LOG:POIN?, by the seconds since the last key"""
    p = [(float(t), int(n)) for f, t, n in rows('dimming') if f == firmware and start <= float(t) <= end]
    return (p[-1][1] - p[0][1]) / (p[-1][0] - p[0][0])


R = {(f, name): (float(seconds), int(n)) for f, name, _, seconds, n in rows('recordings')}
NEXT, AGAIN = 'after a full one', 'stopped and started again'
print('| | main | this PR |\n|---|---|---|')
print('| Stored in 20 s at 1 s, after a full recording |', *(f'{R[f, NEXT][1]:,} |' for f in FIRMWARE))
print('| Stored in 10 s, stopped and started again |', *(f'{R[f, AGAIN][1]} |' for f in FIRMWARE))
print('| Stored a second at 15 ms, before → after dimming |', *(f'{stored_a_second(f, 0, 55):.1f} → {stored_a_second(f, 63, 74):.1f} |' for f in FIRMWARE))

print('\nThe other numbers:')
for f in FIRMWARE:
    seconds, n = R[f, 'until the log is full']
    print(f'{f}: the log was full after {seconds:.0f} s at 15 ms')
a_second = R['main', NEXT][1] / R['main', NEXT][0]
print(f'main, at 1 s after it: {a_second:.1f} readings a second, which fill the log in {n / a_second:.0f} s. It should take {n / 3600:.1f} hours')
