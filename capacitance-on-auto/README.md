# Capacitance on auto: how long the first value takes

You need a capacitor of 10 µF or more. No relay is needed.

## Minimal reproduction

1. Capacitance, auto, nothing connected. Wait until the display shows 0.
2. Connect the discharged capacitor and count the seconds until a value shows.

**Expected:** a value as soon as the meter can have one. A 100 µF capacitor can be measured in about 3 seconds.
**Actual:** on main it usually takes 16 to 20 seconds from 10 to 1570 µF, and never took less than 13. The value is right.

On each range that is too small, auto waits 2 to 6 seconds before it goes up.

## My results

XDM1241, 4 tries for each capacitor, 8 at 499 nF and 5.0 µF. The time is the median from open leads to the first value within 2.5 % of the settled one. Behind it, how many values were further off.

| Reads | main | with the change | OWON V4.9.1 |
|---|---|---|---|
| 1.54 nF | 1.7 s, 0 of 36 | 1.0 s, 0 of 40 |  |
| 102 nF | 3.6 s, 3 of 35 | 1.1 s, 0 of 44 |  |
| 499 nF | 4.1 s, 7 of 63 | 1.5 s, 0 of 72 |  |
| 1.05 µF | 6.2 s, 3 of 36 | 0.7 s, 0 of 56 |  |
| 5.0 µF | 11.0 s, 8 of 40 | 1.6 s, 0 of 56 |  |
| 10.2 µF | 16.3 s, 0 of 36 | 1.4 s, 0 of 86 | 9.2 s, 0 of 32 |
| 44.4 µF | 15.7 s, 0 of 36 | 2.2 s, 0 of 64 |  |
| 102 µF | 18.4 s, 0 of 31 | 2.6 s, 0 of 64 | 12.7 s, 0 of 27 |
| 511 µF | 19.8 s, 0 of 23 | 9.3 s, 0 of 20 | 23.5 s, 2 of 18 |
| 522 µF | 18.1 s, 0 of 37 | 9.5 s, 0 of 20 |  |
| 561 µF | 19.1 s, 0 of 26 | 12.2 s, 0 of 56 |  |
| 621 µF | 18.2 s, 0 of 43 | 9.1 s, 0 of 61 |  |
| 1094 µF | 19.0 s, 0 of 32 | 6.3 s, 0 of 48 | 24.2 s, 1 of 43 |
| 1725 µF | 18.8 s, 0 of 36 | 6.3 s, 0 of 52 |  |

Main and the change are 0.2.6-rc1. The change includes [#96](https://github.com/halucinatedhex/OpenOWON/pull/96) and [#100](https://github.com/halucinatedhex/OpenOWON/pull/100), which weren't in main yet. At 5.0 µF main went on to the 50 µF range in 8 of 8 tries, with the change it stayed on 5 µF in 8 of 8.

OWON's column is from other sessions, with 3 tries from 100 µF up. Below 10 µF I had other capacitors there: 1.7 s and 3 of 39 at 1.03 nF, 1.7 s and 3 of 39 at 9.8 nF, 2.7 s and 4 of 38 at 101 nF, 4.7 s and 3 of 37 at 0.93 µF.

From 10 µF up, the first value was at most 0.9 % off the settled one with the change, and 1.0 % on main.

### With a resistor across

0.50 µF, 3 tries each on the manual 500 nF range, 2 on auto:

| Across it | main, manual | with the change, manual | main, auto | with the change, auto |
|---|---|---|---|---|
| nothing | 0.499 µF, 1.7 s | 0.498 µF, 1.5 s | 0.498 µF, 4.0 s | 0.497 µF, 1.5 s |
| 1 MΩ | 0.487 µF, -2 %, 1.3 s | 0.486 µF, -2 %, 1.7 s | 0.486 µF, -2 %, 3.8 s | 0.485 µF, -2 %, 1.2 s |
| 100 kΩ | 0.411 µF, -18 %, 1.7 s | overload | 0.409 µF, -18 %, 3.9 s | 0.409 µF, -18 %, 1.1 s |
| 91 kΩ | 0.404 µF, -19 %, 1.7 s | overload | 0.403 µF, -19 %, 4.0 s | 0.402 µF, -19 %, 1.2 s |
| 47 kΩ | overload | overload | no value | no value |
| 10 kΩ | overload | overload | no value | no value |

The value at the end, how far off it is without the resistor, and when it came. With 47 and 10 kΩ, auto goes up and down between the ranges for as long as they are connected, on main every 1 to 4 s, with the change every 0.2 to 0.6 s, about 3 times a second.

### When a capacitor counts as too big

Auto goes up when a charge or a discharge lasts longer than a limit: 50 ms on 50 and 500 nF, 370 ms on 5 µF, 415 ms on 50 µF, 2060 ms on 500 µF. While no value is shown, the firmware looks at the chip's counters every 13 to 515 ms for that, depending on the range. A manual range has the same limits and shows an overload.

- The limits are at least 20 % above the longest charge or discharge at full scale, worked out from what I observed on my XDM1241. Measured on 500 nF and 5 µF: 25 and 22 %. At 105 % of full scale, where auto still stays, that leaves 19 and 16 %.
- I found data for two other meters. They were at most 2 % slower than mine, one from its log, one worked out from its factory calibration.
- In the simulator, a meter 1.6 times slower waits longer on auto and shows an overload near the top of a manual range.

### Not tried

- A capacitor near the top of the 50 nF range. The limit there is 12 times the longest charge at full scale.
- More than 44 µF on the 50 µF range.
- More than 100 µF on the manual 500 µF range. On auto, with the same limit, 511 and 522 µF worked.
- A resistor across a capacitor on the other ranges.
- The manual 50 mF range with this change. It doesn't count charges, so the limits don't apply.

## The readings

`data/` has every reading behind the table and the other numbers in the pull request. I asked the meter for the value and the range about every 0.2 s, and a relay connected the capacitor. `since` counts the seconds since then, `seconds` from the start of the run. The capacitors have their nominal values there: the 470 µF reads about 511. 480, 517, 570 and 1570 µF are two or three capacitors in parallel. Below 10 µF the names are rounded readings, and 500 nF and 5 µF are two in parallel. No value means the meter had no reading at that moment.

- `main.tsv`, `pr.tsv`: from 10 µF up, 0.2.6-rc1 without and with the change.
- `main-below-10uF.tsv`, `pr-below-10uF.tsv`: the same below 10 µF.
- `main-resistor.tsv`, `pr-resistor.tsv`: 500 nF with a resistor of 10 kΩ to 1 MΩ across it, on the manual 500 nF range and on auto. `OL` is an overload.
- `charging.tsv`: how long a charge and a discharge lasted, the mean of each count, from a version that also logs them.
- `manual.tsv`: single capacitors on manual ranges, without and with the change.
- `owon.tsv`: OWON's firmware, two runs. The second starts at try 21.
- `without-96.tsv`: 517 and 570 µF with two earlier versions of the change, both without #96, 8 tries each. Auto left the right range in 5 of 16 tries there, and no value came for about 10 s. With #96: 0 of 32.
- `with-96.tsv`: the same capacitors with #96, 24 tries. This version also logged the charging. 8 more tries are in `pr.tsv`.
- `swaps-pr.tsv`: 1000 µF swapped for 10 and 47 µF, 24 times.

Six gaps of 2 to 5 seconds within a try, one each in `main.tsv`, `main-resistor.tsv`, `pr.tsv` and `swaps-pr.tsv` and two in `without-96.tsv`, are queries that got no answer.

This counts everything again, the table first:

    python3 recount.py

A value counts when it changes. 0, no reading, and the `6.000000E-06` or the like that OWON's firmware answers at a range change are left out.
