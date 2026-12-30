# DC volts: the way back to 50 mV takes longer each time

Low = under 40 mV. High = 1 V or more.

## Minimal reproduction

1. DC volts, AUTO: Low until the meter is on the 50 mV range.
2. High until it shows.
3. Low. Time how long the 50 mV range takes to come back.
4. Repeat 2 and 3 a few times, each within a few seconds of the last.
5. To compare: wait 15 s, then do 2 and 3 once more.

**Expected:** about the same time every time.
**Actual:** 0.1, 4, 8, 16 and 16 s. After the 15 s wait: 0.1 s.

## Run it

Put the meter on DC volts, AUTO, connect a DC source to V and COM, then:

    pip install pyserial
    python3 probe_turns.py PORT

Switch the source when it says so, or put your generator's command into `set_voltage()`. Every reading goes to `log.tsv`.

## My results

XDM1241 with OpenOWON 0.2.6-rc1, a signal generator switching between 0 and 5 V: [my-log.tsv](my-log.tsv). `9.91E+37` in it means the meter had no reading at that moment.
