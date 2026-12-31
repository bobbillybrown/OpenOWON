# Capacitance on auto: how long the first value takes

You need a capacitor of 10 µF or more. No relay is needed.

## Minimal reproduction

1. Capacitance, auto, nothing connected. Wait until the display shows 0.
2. Connect the discharged capacitor and count the seconds until a value shows.

**Expected:** a value as soon as the meter can have one. A 100 µF capacitor can be measured in about 3 seconds.
**Actual:** on main it usually takes 16 to 20 seconds from 10 to 1570 µF, and never took less than 13. The value is right.

On each range that is too small, auto waits 2 to 6 seconds before it goes up.

## My results

XDM1241, 4 tries for each capacitor. The time is the median from open leads to the first value within 2.5 % of the settled one. Behind it, how many values were further off.

| Reads | main | with the change | OWON V4.9.1 |
|---|---|---|---|
| 1.02 nF ¹ | 1.7 s, 2 of 38 | 1.1 s, 0 of 40 | 1.7 s, 3 of 39 |
| 9.76 nF ¹ | 1.7 s, 3 of 38 | 0.8 s, 0 of 40 | 1.7 s, 3 of 39 |
| 99.4 nF ¹ | 3.2 s, 1 of 33 | 1.2 s, 0 of 43 | 2.7 s, 4 of 38 |
| 0.91 µF ¹ | 6.1 s, 4 of 40 | 0.6 s, 0 of 56 | 4.7 s, 3 of 37 |
| 10.2 µF | 16.3 s, 0 of 36 | 1.4 s, 0 of 86 | 9.2 s, 0 of 32 |
| 44.4 µF | 15.7 s, 0 of 36 | 2.2 s, 0 of 64 |  |
| 102 µF | 18.4 s, 0 of 31 | 2.6 s, 0 of 64 | 12.7 s, 0 of 27 |
| 511 µF | 19.8 s, 0 of 23 | 9.3 s, 0 of 20 | 23.5 s, 2 of 18 |
| 522 µF | 18.1 s, 0 of 37 | 9.5 s, 0 of 20 |  |
| 561 µF | 19.1 s, 0 of 26 | 12.2 s, 0 of 56 |  |
| 621 µF | 18.2 s, 0 of 43 | 9.1 s, 0 of 61 |  |
| 1094 µF | 19.0 s, 0 of 32 | 6.3 s, 0 of 48 | 24.2 s, 1 of 43 |
| 1725 µF | 18.8 s, 0 of 36 | 6.3 s, 0 of 52 |  |

¹ Tentative: main and an earlier version of the change, on 0.2.5. The other rows are from 0.2.6-rc1.

OWON's column is from other sessions, with 3 tries from 100 µF up.

## The readings

`data/` has every reading behind the table and the other numbers in the pull request. I asked the meter for the value and the range about every 0.2 s, and a relay connected the capacitor. `since` counts the seconds since then, `seconds` from the start of the run. The capacitors have their nominal values there: the 470 µF reads about 511. 480, 517, 570 and 1570 µF are two or three capacitors in parallel. No value means the meter had no reading at that moment.

- `main.tsv`, `pr.tsv`: from 10 µF up, 0.2.6-rc1 without and with the change.
- `main-0.2.5.tsv`, `pr-0.2.5.tsv`: below 10 µF.
- `owon.tsv`: OWON's firmware, two runs. The second starts at try 21.
- `without-96.tsv`: 517 and 570 µF with two earlier versions of the change, both without [#96](https://github.com/halucinatedhex/OpenOWON/pull/96), 8 tries each.
- `with-96.tsv`: the same capacitors with #96, 24 tries. This version also logged the charging. 8 more tries are in `pr.tsv`.
- `swaps-pr.tsv`: 1000 µF swapped for 10 and 47 µF, 24 times.

Five gaps of 2 to 5 seconds within a try, one each in `main.tsv`, `pr.tsv` and `swaps-pr.tsv` and two in `without-96.tsv`, are queries that got no answer.

This counts everything again, the table first:

    python3 recount.py

A value counts when it changes. 0, no reading, and the `6.000000E-06` or the like that OWON's firmware answers at a range change are left out.
