# Queries over serial without an answer

You need the meter and its USB cable, nothing on the leads.

## Minimal reproduction

1. DC volts, with the second (dual) reading off.
2. Record every 15 ms: `LOG:INT 0.015`, then `LOG:STAR`. This replaces the recording in the meter.
3. Send `MEAS?` every 10 ms for two minutes, without waiting for the answers.
4. Count the answers.
5. To compare: the same without a recording.

**Expected:** an answer to every query.
**Actual:** on main 38 and 51 of 12,000 got none with a recording (two runs), one to four about every 7 seconds. Without one, none was lost.

About every 7 seconds the recording fills a flash page and the meter erases the next one. The CPU stands still for about 30 ms, and queries that arrive then are lost.

## Run it

`count_lost.py` does all of this in about 3 minutes, one without a recording and two with one:

    pip install pyserial
    python3 count_lost.py PORT

It asks before it replaces the recording. The recording interval is put back at the end. It says when queries were lost, and writes the counts of every second to `log.tsv`.

## My results

XDM1241 with OpenOWON 0.2.6-rc1: two runs of the script on main, one with the PR.

| | Without a recording | With a recording |
|---|---|---|
| Main | 0 of 6,000 lost, twice | 38 and 51 of 12,000 lost |
| With the serial PR | 0 of 6,000 lost | 0 of 12,000 lost |
