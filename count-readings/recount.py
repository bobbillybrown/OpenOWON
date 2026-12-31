#!/usr/bin/env python3
"""Counts the readings of my recordings again, from data/:   python3 recount.py"""

READING = 65310 / 4915200       # seconds a reading takes on my meter, see README.md

for line in open('data/recordings.tsv').read().splitlines()[1:]:
    leads, screen, firmware, seconds, stored, file = line.split('\t')
    counted = len(open('data/' + file).read().splitlines()) - 1 if file else int(stored)
    due = float(seconds) / READING
    print(f'{leads:9}  {screen:9}  {firmware:11}  {seconds:>5} s: {counted:,} of {due:,.0f}, {100 * (1 - counted / due):.1f} % lost',
          '' if file else '  (the count only)', '' if counted == int(stored) else f'  NOT THE METER\'S OWN COUNT, {stored}', sep='')
