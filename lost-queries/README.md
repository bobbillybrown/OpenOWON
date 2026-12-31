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

## The counts

`data/` has the counts behind the tables here and in [#101](https://github.com/halucinatedhex/OpenOWON/pull/101). `main` and `pr` are 0.2.6-rc1 without and with the change, where `counts.tsv` doesn't say 0.2.5.

- `seconds-main-1.tsv`, `seconds-main-2.tsv`, `seconds-pr.tsv`: the three runs of the script, second by second: queries sent, answers, and how many were lost so far.
- `counts.tsv`: the longer runs of the pull request, how many queries I sent and how many got no answer. `table` is its table, `final` the repeat with the final code, `screens` long pastes on the number and the trend screen, `link` every run in Link mode that isn't in the others.
- `moments.tsv`: when queries were lost in the runs of the table, in seconds from the start of that row's test. At most the first 60 of each row. One at a time, a query counts there when no answer came within 0.15 s, so one that was only late has a moment too.

**The longer runs kept only these totals and moments,** not every query or every second, so they can be added up again but not counted from the single answers. The speed of the main loop is not in these files.

    python3 recount.py

It prints the table of the pull request, the other counts in its text, and the three runs of the script.
