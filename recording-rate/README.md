# The recording after a full 15 ms one

You need the meter, nothing on the leads. **This replaces the recording on the meter.**

## Minimal reproduction

1. DC volts. Press RECORD, then F3 until it says 15 ms. WHEN FULL is on STOP, as it is by default. Press F1 and wait until the log is full, about 2:25.
2. Press F3 until it says 1 s, then F1. Look at the number of readings after 20 seconds.

**Expected:** about 20 readings.
**Actual:** about 1,500 on main. Each counts as a whole second.

Press F1 twice, to stop and start again, and it stores one a second.

Over the USB cable it is `LOG:INT 0.015` and `LOG:STAR`, the same wait, then `LOG:INT 1` and `LOG:STAR`, and `LOG:POIN?` after 20 seconds. The script below does it this way.

## Run it

`next_recording.py` does this in 3 to 5 minutes and says whether the fault is there. Connect nothing to the leads, then, with your meter's serial port for PORT:

    pip install pyserial
    python3 next_recording.py PORT

Leave the keys alone while it runs. It asks before it replaces the recording. It sets DC volts, the dual reading, the interval, WHEN FULL and **Dim after** itself, and puts them back at the end, also after Ctrl-C. If the meter was on another function, REL is off afterwards, and the statistics and the trend graph start again. It prints the firmware version, not the serial number.

A log that takes longer than 6 minutes to fill, or a count between the two cases, gives "can't tell". So should SPEED at ULO, which stores a point every 2 s, but I haven't tried that. The script doesn't try the dimming screen.

## The dimming screen

1. Set **Dim after** to 1 min. It is off by default.
2. Start a 15 ms recording and leave the keys alone.

**Expected:** about 75 readings a second all the time.
**Actual:** about 5 a second on main once the screen has dimmed. They still count as 15 ms apart.

## My results

XDM1241 with OpenOWON 0.2.6-rc2, one run each, nothing connected. A script pressed the keys over the USB cable (`SYST:KEY`). The front end of my meter runs at 4.9152 MHz. At 4 MHz there should be fewer readings a second.

| | main | [#106](https://github.com/halucinatedhex/OpenOWON/pull/106) |
|---|---|---|
| Stored in 20 s at 1 s, after a full recording | 1,545 | 21 |
| Stored in 10 s, stopped and started again | 11 | 11 |
| Stored a second at 15 ms, before → after dimming | 75.1 → 5.0 | 75.2 → 73.4 |

What `next_recording.py` counted, one more run each at SPEED low:

| | main | #106 |
|---|---|---|
| Log full after | 143 s | 143 s |
| Stored in 20 s at 1 s, after a full recording | 1,506 | 20 |
| Stored in 10 s, stopped and started again | 10 | 10 |
| What it said | The fault is there | The fault is not there |

## The counts

`data/` has the numbers behind the table. `main` and `pr` are 0.2.6-rc2 without and with the change.

- `recordings.tsv`: how long each recording ran, and how many readings it had stored by then.
- `conversions.tsv`: how many conversions the meter made in each second of the two recordings at 1 s, from its status lines.
- `dimming.tsv`: the answers to `LOG:POIN?` during the 15 ms recording, `since_key` in seconds since the last key. The screen dims at 60.
- `script-output.txt`: what `next_recording.py` printed.

The readings themselves were not kept. This counts everything again, the table first:

    python3 recount.py
