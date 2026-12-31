#!/usr/bin/env python3
"""Adds up my counts of unanswered queries again, from data/:   python3 recount.py"""


def rows(name):
    return [line.split('\t') for line in open(f'data/{name}.tsv').read().splitlines()[1:]]


def total(firmware, queries, group=None):
    n = [(int(asked), int(unanswered)) for _, who, g, what, asked, unanswered in rows('counts') if who == firmware and what.startswith(queries) and group in (None, g)]
    return f'{sum(u for _, u in n):,} of {sum(a for a, _ in n):,}'


print('| | Main | With this PR |\n|---|---|---|')
for queries in 'recording, every 10 ms', 'recording, one at a time', 'settings changed, every 10 ms', 'settings changed, one at a time', '500 at once':
    print(f'| {queries} | {total("main", queries, "table")} | {total("pr", queries, "table")} |')
times = [float(t) for who, what, t in rows('moments') if what == 'recording, one at a time']
events = sum(b - a > 1 for a, b in zip([-9] + times, times))
print(f'Recording, one at a time, main: {events} times in {times[-1]:.0f} s, {60 * events / times[-1]:.1f} a minute')
print('The final code of the PR:', total('pr', '', 'final'))
print('Link mode, every run:', total('main', 'Link'), 'on main,', total('pr', 'Link'), 'with the PR')
for firmware in 'main', 'pr':
    print(f'500 at once on the trend screen, {firmware}:', *[u for _, who, _, what, _, u in rows('counts') if who == firmware and what == '500 at once, trend screen'])

print('\nThe script, second by second:')
for name in 'main-1', 'main-2', 'pr':
    for part in 'idle', 'recording':
        last = [r for r in rows('seconds-' + name) if r[0] == part]
        print(f'{name}, {part}: {last[-1][4]} of {last[-1][2]} lost, in {sum(int(b[4]) > int(a[4]) for a, b in zip([[0] * 5] + last, last))} of {len(last)} seconds')
