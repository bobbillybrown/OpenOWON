# Capacitance on 5 mF: the first value can be far off

You need one capacitor, 470 to 1570 µF.

## Minimal reproduction

1. Capacitance, manual range 5 mF, nothing connected.
2. Connect the capacitor and watch the first value.
3. Take it off, empty it through a resistor (100 Ω, a few seconds), and wait until the meter reads 0.
4. Repeat 2 and 3 about 20 times: it depends on the moment you connect it.

**Expected:** the first value is about right.
**Actual:** in 5 of 24 tries it was far off, up to 3.7 times too high, and stayed for 2 to 3 seconds.

A relay board connected the capacitor in these tries.

## More often: swapping two capacitors

Capacitor A is 1000 µF, B is 10 to 47 µF, which reads 0 on this range. Take A off the leads and put B on at once, without emptying anything in between. The meter can show a value that belongs to neither: 17 of 48 swaps did, 309 to 1264 µF for 1.4 to 1.5 seconds.

`swap_caps.py` counts these values. It prints `now A` or `now B` when that capacitor should go on, and logs every reading to `log.tsv`. Empty both capacitors first, then, with your meter's serial port for PORT:

    pip install pyserial
    python3 swap_caps.py PORT 20

I have only run this with a relay board. To run it unattended, put your relay board's commands into `set_part()`.

## My results

XDM1241 with OpenOWON 0.2.6-rc1 (main), a relay board swapping 1000 µF for 10 and 47 µF in turns, 48 swaps: a value of neither in 17. `9.91E+37` in the log means the meter had no reading at that moment.

## The readings

`data/` has every reading behind the two tables and the longer run in the pull request, `main` and `pr` ([the change](https://github.com/halucinatedhex/OpenOWON/pull/100)). Seconds count from the start of a run. The capacitances are the nominal ones: the 1000 µF reads about 1095.

- `connected-*.tsv`: one capacitor at a time connected to open leads, eight times each.
- `swapped-*.tsv`: 1000 µF swapped for 10 and 47 µF, 24 times each on 5 mF and 4 times each on auto.
- `swaps-main-48.tsv`, `swaps-pr-300.tsv`: the longer runs with `swap_caps.py`.

The longer runs can be counted again with

    python3 recount.py data/swaps-main-48.tsv

It lists each swap with a value of neither: 17 of 48 on main, 0 of 300 with the change.
