# 15 ms recordings: readings lost, and how long one takes

You need the meter, its USB cable and the two leads, connected to each other.

## Minimal reproduction

1. DC volts, with the second (dual) reading off and the measuring screen open.
2. Record every 15 ms for a minute: `LOG:INT 0.015`, `LOG:STAR`, a minute later `LOG:STOP`. This replaces the recording in the meter.
3. Ask how many readings were stored: `LOG:POIN?`.
4. The same with the record screen open: `SYST:KEY RECORD` first.

**Expected:** about as many readings with either screen.
**Actual:** on main many more are missing with the record screen open: 3,154 stored against 4,320, of about 4,520.

The record screen takes 200 ms or more to draw, and only 4 readings can wait meanwhile.

**The counts depend on the input,** as that decides how much is drawn. In recordings of 130 s with a voltage from a generator, main stored 7,649 with the record screen open and 9,444 with the measuring screen, of 9,784. That is 22 and 3 % lost.

## Run it

`count_readings.py` does all of this in about 3 minutes. Leave the measuring screen open, then, with your meter's serial port for PORT:

    pip install pyserial
    python3 count_readings.py PORT

It asks before it replaces the recording. It sets DC volts, the dual reading and the interval itself, and puts them back at the end, also after Ctrl-C. If the meter was on another function, REL is off afterwards, and the statistics and the trend graph start again. It prints the firmware version, not the serial number.

## How long a reading takes

A reading is called 15 ms, but the time depends on the clock of the meter's front end. In a recording of 20 s the script keeps asking how many readings are stored, and notes when the number goes up. That happens on a steady beat, and the beat is the time per reading. A lost reading leaves a gap but doesn't move the others off the beat, so it doesn't matter how many get lost. From that time and the counts it works out how many readings each recording lost. About 0.4 % of that is the start and the stop.

| Clock | A reading takes | |
|---|---|---|
| 4.9152 MHz | 13.29 ms | measured on my meter |
| 4 MHz | 16.33 ms | if the time scales with the clock |
| 4 MHz | 15.36 ms | by the datasheet's formula, which gives 12.5 ms for my meter |

If it finds no steady beat, or another time than these, it says so.

## My results

XDM1241 with OpenOWON 0.2.6-rc1 (main), one run of the script for each input. A reading took 13.29 ms in both.

| Leads | Screen open | main | with #98 |
|---|---|---|---|
| joined | measuring | 4,320, 4.4 % lost | 4,357, 3.6 % lost |
| joined | record | 3,154, 30.2 % lost | 4,399, 2.7 % lost |
| nothing connected | measuring | 4,180, 7.5 % lost | 4,354, 3.7 % lost |
| nothing connected | record | 3,122, 30.9 % lost | 4,413, 2.4 % lost |

A relay connected the leads, through 100 Ω or less.
