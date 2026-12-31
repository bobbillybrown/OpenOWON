#!/usr/bin/env python3
"""Counts the swaps with a value of neither capacitor in a log of swap_caps.py:   python3 recount.py data/swaps-main-48.tsv"""
import sys

NEAR = 0.025                # a value within 2.5 % of A counts as A, as in swap_caps.py
tries = {}
for line in open(sys.argv[1]).read().splitlines()[1:]:
    _, n, part, farads = line.split('\t')
    tries.setdefault(int(n), []).append((part, float(farads)))
wrong = 0
for n, readings in tries.items():
    a = [value for part, value in readings if part == 'A'][-1]
    neither = {value for part, value in readings if part == 'B' and 0 < value < 1 and abs(value / a - 1) > NEAR}
    wrong += bool(neither)
    if neither:
        print(f'{n}:', ', '.join(f'{1e6 * value:.0f} uF' for value in sorted(neither)), f'(A is {1e6 * a:.0f})')
print(f'A value of neither in {wrong} of {len(tries)} swaps.')
