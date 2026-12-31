#!/usr/bin/env python3
"""Counts the table and the other numbers of the pull request again, from data/:   python3 recount.py"""
from statistics import median

NEAR = 0.025                # a value within 2.5 % of the settled one is right


def tries(name):
    """[(capacitor, [(seconds since it was connected, range, farads or 0)])]"""
    out = {}
    for line in open(f'data/{name}.tsv').read().splitlines()[1:]:
        _, n, capacitor, since, in_range, farads = line.split('\t')
        out.setdefault(int(n), (capacitor, []))[1].append((float(since), in_range, float(farads or 0)))
    return list(out.values())


def values(readings):
    """The new values: not 0, not the open leads' few pF, not the 6.000000E-06 or the like that OWON's firmware answers at a range change"""
    return [(t, now) for (_, _, before), (t, _, now) in zip(readings, readings[1:]) if now != before and now > 1e-10 and f'{now:.6E}'[:8] != '6.000000']


def count(files, capacitor):
    """Per try the time of the first right value and how far off the first value was, then all values too far off, all values, the settled value"""
    runs = [values(r) for f in files for c, r in tries(f) if c == capacitor]
    if not runs:
        return None
    settled = median(v[-1][1] for v in runs)
    off = [[(t, abs(now / settled - 1)) for t, now in v] for v in runs]
    return [next(t for t, e in v if e <= NEAR) for v in off], [v[0][1] for v in off], sum(e > NEAR for v in off for _, e in v), sum(map(len, off)), settled


COLUMNS = {'main': ('main-0.2.5', 'main'), 'this PR': ('pr-0.2.5', 'pr'), 'OWON V4.9.1': ('owon',)}
print('| Reads | ' + ' | '.join(COLUMNS) + ' |\n|---|---|---|---|')
big = {name: [] for name in COLUMNS}
for capacitor in '1 nF, 10 nF, 100 nF, 1 uF, 10 uF, 47 uF, 100 uF, 470 uF, 480 uF, 517 uF, 570 uF, 1000 uF, 1570 uF'.split(', '):
    row = {name: count(files, capacitor) for name, files in COLUMNS.items()}
    f = row['this PR'][-1]
    print(f'| {f * 1e9:.3g} nF' if f < 5e-7 else f'| {f * 1e6:.2f} uF' if f < 5e-6 else f'| {f * 1e6:.1f} uF' if f < 1e-4 else f'| {f * 1e6:.0f} uF',
          *(f'{median(c[0]):.1f} s, {c[2]} of {c[3]}' if c else '' for c in row.values()), sep=' | ', end=' |\n')
    if f > 5e-6:
        for name, c in row.items():
            big[name].append(c)

print('\nFrom 10 uF up:')
for name in 'main', 'this PR':
    times = [median(c[0]) for c in big[name]]
    print(f'{name}: first right value after {min(times):.1f} to {max(times):.1f} s (medians), first value at most {100 * max(max(c[1]) for c in big[name]):.1f} % off, {sum(len(c[0]) for c in big[name])} tries')
for name, wanted in ('main', '5mF'), ('pr', '500uF'):
    gaps = [b[0] - a[0] for c, r in tries(name) if c in ('470 uF', '480 uF') and r[-1][1] == wanted for a, b in zip(values(r), values(r)[1:])]
    print(f'{name}, 470 and 480 uF where it stayed on {wanted}: a new value every {median(gaps):.1f} s')

print('\n517 and 570 uF, auto left 5 mF again:')
for title, files in ('without #96', ['without-96']), ('with #96', ['with-96', 'pr']):
    runs = [r for f in files for c, r in tries(f) if c in ('517 uF', '570 uF')]
    left = [[t for (_, a, _), (t, b, _) in zip(r, r[1:]) if a == '5mF' and b != '5mF'] for r in runs]
    waits = [next(at for at, _ in values(r) if at > t) - t for r, times in zip(runs, left) for t in times if values(r)[-1][0] > t]
    print(f'{title}: in {sum(map(bool, left))} of {len(runs)} tries' + (f', the next value {min(waits):.1f} to {max(waits):.1f} s later' if waits else ''))

wrong, swaps = 0, tries('swaps-pr')
for capacitor, r in swaps:
    own = median(values(x)[-1][1] for c, x in swaps if c == capacitor)
    wrong += any(abs(v / own - 1) > NEAR and abs(v / r[0][2] - 1) > NEAR for _, v in values(r))
print(f'\n1000 uF swapped for 10 or 47 uF: a value of neither in {wrong} of {len(swaps)} swaps')
