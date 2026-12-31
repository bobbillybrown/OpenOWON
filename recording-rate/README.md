# The recording after a full 15 ms one

You need the meter, nothing on the leads. **This replaces the recording on the meter.**

## Minimal reproduction

1. DC volts. Press RECORD, then F3 until it says 15 ms. WHEN FULL is on STOP, as it is by default. Press F1 and wait until the log is full, about 2:25.
2. Press F3 until it says 1 s, then F1. Look at the number of readings after 20 seconds.

**Expected:** about 20 readings.
**Actual:** about 1,500 on main. Each counts as a whole second.

Press F1 twice, to stop and start again, and it stores one a second.

Over the USB cable it is `LOG:INT 0.015` and `LOG:STAR`, the same wait, then `LOG:INT 1` and `LOG:STAR`, and `LOG:POIN?` after 20 seconds. I have only tried this way in a simulator, with the same result.

## The dimming screen

1. Set **Dim after** to 1 min. It is off by default.
2. Start a 15 ms recording and leave the keys alone.

**Expected:** about 75 readings a second all the time.
**Actual:** about 5 a second on main once the screen has dimmed. They still count as 15 ms apart.

## My results

XDM1241 with OpenOWON 0.2.6-rc2, one run each, nothing connected. A script pressed the keys over the USB cable (`SYST:KEY`). The front end of my meter runs at 4.9152 MHz. At 4 MHz there should be fewer readings a second.

| | main | this PR |
|---|---|---|
| Stored in 20 s at 1 s, after a full recording | 1,545 | 21 |
| Stored in 10 s, stopped and started again | 11 | 11 |
| Stored a second at 15 ms, before → after dimming | 75.1 → 5.0 | 75.2 → 73.4 |

## The counts

`data/` has the numbers behind the table. `main` and `pr` are 0.2.6-rc2 without and with the change.

- `recordings.tsv`: how long each recording ran, and how many readings it had stored by then.
- `conversions.tsv`: how many conversions the meter made in each second of the two recordings at 1 s, from its status lines.
- `dimming.tsv`: the answers to `LOG:POIN?` during the 15 ms recording, `since_key` in seconds since the last key. The screen dims at 60.

The readings themselves were not kept. This counts everything again, the table first:

    python3 recount.py
