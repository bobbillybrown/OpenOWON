# Using OpenOWON

Key names are the front-panel labels from OWON's manual.

## The measurement screen

<img src="screens/measure.png" width="480" alt="Measurement screen">

- **Middle:** the reading, in the meter's large digits, with its unit. The
  digits are equal width (Utility → **Digits**), so the decimal point stays
  still while the reading changes; it moves only when the range does.
  A new reading is drawn left to right, each digit top to bottom in one
  go, so a digit never shows its new top over its old bottom.
- **Top bar:** what's active: REC, RMT (remote control), HOLD, REL, HI-RES,
  STATS, dBm or dB.
- **Footer:** the range (AUTO when autoranging) and the function.
- **Right-hand column:** what the five softkeys beside the screen (F1–F5, top to bottom) do on this screen.
- **Line under the reading:** min/max/average, the volts and the
  reference while the reading shows dBm or dB, duty cycle,
  the cold-junction temperature with the thermocouple's raw EMF in mV (to
  check a probe against a reference), or the REL offset, depending on
  what's active.

### Choosing a function

| Key | Selects | Press again |
| --- | --- | --- |
| V | DC voltage | AC ↔ DC |
| I | DC current | AC ↔ DC. F5 opens **More**, where the **mA** and **A** inputs are chosen |
| OHM | resistance | continuity, then diode, then back |
| CAP | capacitance | |
| FREQ | frequency | frequency ↔ period (the FREQ key; F5 opens **More**) |
| TEMP | thermocouple (type K) | type K → PT100 → PT1000, shown where the range is. F5 opens **More** here too |

### Range

- **Autoranging is on by default.** It reaches the right range in at most
  two steps, and from 50 mV to 1000 V in either direction.
- **The reading appears as soon as the range is right**, not on the next
  display update.
- **Noise near a range boundary doesn't make it flip back and forth.**
- **It doesn't hunt.** After an overload sends it up from a range, it goes
  back down onto that range only once the readings have had 2 s to settle
  and two in a row say so (a clear drop, like lifting the leads, still goes
  down at once). If it hunts anyway, the wait doubles each time. In AC, a
  reading under 1% of a range doesn't send it straight to the bottom
  range: from 750 V, 0.6 V goes to 50 V, then 5 V. `DIAG:RANGE?` lists the
  last eight range changes, for a bug report. Not in ohms: there an
  overload means lifted leads, and ohms waits for readings that agree
  instead, so probing one part after another stays fast.
- **Current has two inputs,** the mA jack (500 µA – 500 mA) and the A jack
  (5 A, 10 A). Ranging stays on the selected one, and too much current for
  the mA input shows overload. Move the lead and pick the other input on the
**More** page (F5). In DC and AC
  current, **leave the V jack empty**: a voltage on it above ~2 V adds to
  the reading.
- **UP / DOWN** choose a range by hand, which switches autoranging off.
- **F2** turns autoranging back on.

### Softkeys

| Key | Does |
| --- | --- |
| F1 | **REL**: the current reading becomes zero. Works with statistics. In dBm or dB it works on the dB figure: the level it is pressed at reads 0.00 dB (see dBm and dB below) |
| F2 | auto ↔ manual range |
| F3 | **VIEW**: number → number + mini trend → number + mini histogram → graph → histogram → number |
| F4 | clear statistics and the graph |
| F5 | **More**: a menu of the softkeys, with **the reading still on screen and still updating**. On DC and AC current it is the function's own page, with the input (mA or A) on it; everywhere else the common page, with **Speed**, **Beeper**, **Theme** and the **dBm reference** on it. In dual display: **EXIT**. On the graph screen: pause |

Every key press clicks, as on stock (turn the beeper off in the Utility
menu to silence it). The colour theme is in the Utility menu.

### The function's own menu

DC and AC current have a page of their own. Press **F5** and the softkeys
become the menu while **the reading stays on screen and keeps updating**:
**Input** on the first key, three empty keys, and **Back** on the last.

Every other function gets the **common page**: **Speed**, **Beeper** and
**Theme** on the first three keys, and **Back** on the last. On the volts
screens the **dBm reference** is on the fourth key as well - the dBm maths
is volts only, so that key is blank on the other screens. Each of them is a
setting of the meter itself, so the page shows its value.

**The softkeys are the way into the menu.** A key with a list of choices
opens a small box below the reading with the choices: the two jacks for
**Input**, the speeds for **Speed**, the themes for **Theme**, the
impedances for the **dBm reference**. Press the same key again to cycle to
the next choice (the number changes as you watch), the up and down arrows
cycle too, and the **Range** key takes the highlighted one and closes the
box. A list longer than six shows six at a time, and the box moves with the
cursor, so every choice can be seen - the dBm reference has seventeen.

The box belongs to the key that opened it: **any other soft key closes
it**, the way **Back** does, and does nothing else. With no box open, the
**Range** key does what the key under the cursor would do - for **Theme**,
it opens the theme box - and **Back** on the last key goes back. The up and
down arrows move the cursor from key to key while no box is open.

Other functions will get menus the same way: a page of rows, one engine for
all of them, and the same box for any setting that is a list (docs/ui-panel-framework.md).

The jack is on the range line anyway ("500 mA", "5 A"), so the menu is only
needed to change it.

<img src="screens/panel-dc-current.png" width="480" alt="The current functions' menu">

### Other keys

| Key | Does |
| --- | --- |
| RUN/STOP | cycles **Run → Hold → Auto-hold → Run** (the top bar shows HOLD or A-HOLD, red while a value is held). Under remote control: return to the front panel |
| MATH | off → min/max/average → dBm → dB → off (dBm and dB in DC and AC volts only; elsewhere min/max/average → off). See dBm and dB below |
| UTILITY | the Utility menu |
| RECORD | the record screen |
| DUAL | dual display (below) |

<img src="screens/stats.png" width="480" alt="Statistics">

### dBm and dB

In DC and AC volts, MATH's third and fourth presses show the level in
**dBm** and then in **dB**, in the big digits with two decimals, as stock's
dB/dBm menu does (EEVblog #380). The line under them shows the volts and
the reference: `0.7746 V AC   REF 600 Ω` in dBm, `0.7746 V AC   REF 9.92 dBm`
in dB. The top bar says dBm or dB.

- **dBm** is the power the voltage would put into the reference impedance,
  against 1 mW: 0.7746 V into 600 Ω is 0.00 dBm. The **dBm reference** on
  the **More** page (F5) steps the impedance through stock's 17 values
  (50 Ω to 8 kΩ), as Utility → **dBm reference** does.
- **dB** is that dBm minus Utility → **dB reference** (stock's *dB Rel*):
  with the reference at 9.92 dBm, 0.7746 V into 600 Ω reads −9.92 dB.
- **REL** (F1) in dBm or dB makes the level it is pressed at the reference:
  the big digits read **0.00 dB** there and follow the level in dB from it
  (twice the voltage reads +6.02 dB, half −6.02 dB), whatever the
  impedance. The line under them shows the volts, as measured, and
  `REL <level> dBm`. REL off goes back to dBm or dB as before: REL never
  changes the dB reference. MATH moving into, out of or between dBm and dB
  turns REL off, so dBm and dB always come from the volts as measured
  (issue #29, EEVblog #382).
- Overload and no reading stay words (`overload`, `-----`); AC below 1 % of
  the range shows LOW, as in volts. `MEAS?` and `MEAS:SHOW?`, SAVE, recording,
  the graph and the Link page all give the dBm or dB figure the display
  shows.

<img src="screens/db.png" width="480" alt="dB against a 9.92 dBm reference">

### AC below 1% of the range: LOW

AC volts and AC current can't measure below 1% of the range (5 mV on
500 mV, the lowest AC volts range). Stock shows **0** there, which looks
like no signal at all; OpenOWON shows **LOW**, dimmed, where the digits go,
with the unit under it. 4.9 mV AC reads LOW; 5.0 mV reads 5.00 mV.

- **REL on:** no floor, the value shows, as on stock. (In dBm and dB REL
  works on the dB figure, so the floor stays.)
- **Dual display:** LOW where the AC reading is (the main reading, or the
  line under it when swapped). An AC second reading beside DC has no
  floor and shows its value.
- **Statistics** (MIN/MAX/AVG) skip LOW readings; the trend graph draws
  them at 0.
- **Recording, SAVE, and the serial port** keep stock's 0: `MEAS?` gives
  `0.000000E+00`, `MEAS:SHOW?` `000.00mVAC`, so scripts see no change.
- **Live view** (the Link page) shows LOW, dimmed, as the meter does; its
  plot has the raw readings, as before.
- **Capacitance** keeps stock's 0 below 1% of its range.

### Capacitance

Capacitance covers 50 nF to 50 mF in seven ranges. A reading takes about
1.3 s on the lower ranges, longer for large capacitors (about 3 s on the
5 mF range and 5.5 s on 50 mF), because they take longer to charge. If you
know the value roughly, choosing the range with UP/DOWN is quicker than
autoranging.

After version 0.2.5, the ranges up to 500 µF read up to 2.4% higher than
before, as OWON's V4.9.1 does. A user calibration made on them with 0.2.5
or earlier has to be redone.

### Bar graph

Turn on **BAR GRAPH** in the Utility menu for an analog-style bar under the
reading, scaled to the range's full scale, with ticks every 10%. It has
two styles:

- **ON**: the bar's length is the reading's size, from the left, over the
  whole width, whatever the sign: -2.5 V and +2.5 V on the 5 V range both
  fill half the bar. A minus at the bar's left end says the reading is
  negative. This is the bar most meters have, and it uses the full width
  in DC too.
- **CENTRE**: zero in the middle for DC volts and current (and with REL
  on), so negative readings go left and each sign has half the width; the
  other functions run from the left. Handy for nulling a bridge or
  trimming to zero.

Past full scale the whole bar turns to the warning colour. Frequency and
temperature have no full scale, so no bar; nor in dBm and dB.

<img src="screens/bargraph.png" width="480" alt="Bar graph ON, -2.5 V on the 5 V range">

The bar follows **every reading the front end takes**, while the digits
keep the pace SPEED sets: at VLO and ULO the digits show the mean of each
1 or 2 s window and the bar moves with each conversion inside it (about 4
a second), an analog-style trend; at mid and high in DC it takes each
conversion too (up to ~16 a second) where the digits change every 0.2 s.
SPEED still sets how fast the front end converts. Only the bar's strip is
redrawn between readings. In HOLD and auto-hold the bar keeps running
while the digits hold, so a held reading still shows whether the input is
steady. Continuity's bar keeps the display's pace, so its beeper stays as
quick as it is.

### HI-RES: one more digit in DC volts

Turn on **HI-RES** in the Utility menu (default off) and DC volts shows one
digit more than stock: 1.23456 V instead of 1.2346 V on the 5 V range,
12.3456 V on 50 V. The extra digit is drawn dimmer and the top bar says
HI-RES, because it is **resolution, not accuracy**: it shows small changes
(a cell settling, a drift, a 20 µV step), while the reading's accuracy is
what it was. It flickers by a couple of counts from reading to reading;
STATS or the histogram's mean average that out. Its noise was worked out
from readings on our meter (`docs/measurement.md`, "How many digits AD1
carries").

It applies on the 5 V range and up, at SPEED low, VLO and ULO (which
convert at low's rate and then average, so the extra digit steadies). On
50 mV and 500 mV the extra digit would be mostly noise, and at SPEED mid
and high it is not measured, so those stay at five digits. Other functions are unchanged.
Remote readings (`MEAS?`, `READ?`) already carry seven significant figures
whatever the setting.

### The 10 A input's duty limit

The 10 A input is rated for 30 seconds above 7 A, then 30 seconds off.
After 30 s above 7 A the line under the reading says **OVER 7 A FOR …:
REMOVE THE LOAD** and an alarm beeps every second (at the beeper's pitch,
a little higher). When the current drops it counts down **10 A INPUT: REST
… s**. Nothing happens below 7 A or on the mA input.

### Auto-hold

Press **RUN/STOP** twice (Run → Hold → Auto-hold; the top bar shows A-HOLD). When a
reading holds steady for about a second (within 0.1%; capacitance: within
1%, since its readings come slower and scatter more; at SPEED VLO or ULO,
and in AC at low and mid, three readings in a row, about 3 or 6 s at VLO
or ULO) and is a real
measurement (not open leads, above 2% of the range), the display freezes
on it and the meter beeps once. Take the probes away and the reading stays,
so you can probe a point, look down and read it. Probe the next point and
the display moves to the new reading with another beep, even if it is
close to the last one, once the probes have been away in between. A held
reading that only wavers and settles back is not a new one.

The top bar's HOLD or A-HOLD is **red while the digits show a held
value** and green while they are live: A-HOLD is green while it waits for
a steady reading, turns red when it holds, and flashes green for one
reading as it takes each new one.

Only the display holds: the graph, statistics, recording and `MEAS?` over
the serial port keep reading live; `MEAS:SHOW?` answers what the display
shows, held or not. Continuity is never held. RUN/STOP is
still the manual hold: one press holds, a second switches to auto-hold, a third returns to running.

## Dual display

Two readings of one signal: AC volts or current with its frequency, or
**the AC and DC parts of the same input** (DC volts with AC volts, AC
volts with DC volts, and the same for current), for instance the ripple
on a supply rail beside its DC level.

<img src="screens/dual.png" width="480" alt="Dual display: AC volts with frequency">

| Key | Does |
| --- | --- |
| DUAL (in volts or current) | shows the choice of second reading on the softkeys: F1 **FREQ** (AC only), F2 **DC** or **AC** (the other half of the same input) |
| DUAL (while on) | swaps the main and second readings |
| F5 **EXIT** | turns dual display off |

**Rules:**
- **Measuring:** the meter alternates between the two measurements, about
  five main readings to one second reading. With AC and DC together the
  second reading uses the matching range on the other side (5 V DC with
  5 V AC) and follows the main one's range; the relays may click as it
  alternates. With DC on the input the AC reading comes about every 3 s
  (AC with DC on the input, below), and the DC one pauses while it is taken.
- **Other functions:** DUAL does nothing.
- **Math:** turning dual on switches off REL, statistics and dBm. Turning any
  of those on, or changing function, switches dual off.
- **Recording:** saves the main AC reading.
- **Serial:** `MEAS?` then returns both readings, `MEAS2?` the frequency,
  and `FUNC2?` returns `FREQ`, as stock does (`scpi.md`).

DC current with DC volts (and so watts) is the **POWER** view below.

**AC frequency range:** AC readings start to read low above about 4 kHz.
When dual display knows the frequency is above that, the line under the
reading warns **> 4 kHz: AC reads low**. The 5 V range uses the meter's
own factory AC bandwidth trim, as stock does: within 0.3% of its 100 Hz
reading up to 4 kHz on the owner's meter (0.2.4-rc2 and earlier: −3% at
1 kHz, −14% at 4 kHz, and a 500 Hz warning).

**AC with DC on the input** (a battery, a supply rail): AC volts and
current block DC with a capacitor, which takes about a second to recharge
each time the meter changes range or switches between DC and AC. The meter
waits it out: after each change an AC reading is shown only once two in a
row agree, so a battery reads LOW (no AC: below 1% of the range, above)
and autoranging settles on the lowest range instead of cycling. The first reading takes about 1.4 s with DC
present (at most 2.5 s), about 1 s without.

## Power and energy

On DC current, **DUAL → F3 POWER** measures the voltage too, in turn with
the current on the same connection, and shows:

- **watts** as the big reading (V × I, signed);
- the **volts and current** underneath;
- **energy (Wh), charge (Ah) and the time** they cover, added up from
  every reading since you turned power on or pressed **F4 CLEAR Wh**.

Wire it low side: supply or charger − to **COM**, the load (or battery)
between supply + and the **mA** or **A** jack, and the **VΩ** lead to the
supply +.

**Above 5 mA, use the A jack** (F5 on DC current; the 5 A range resolves
0.1 mA). On the mA jack's 50 mA and 500 mA ranges a relay inside the meter
would have to switch for every volts reading, and switching it breaks the
current path for the moment the volts are read. So on those two ranges
POWER only reads volts up to 500 mV, and shows the volts over range above
that, rather than interrupting your circuit. The 500 µA and 5 mA ranges
and the A jack read every voltage. The volts then include the meter's shunt drop. Current the other
way (a battery discharging, or swapped leads) gives negative watts, and
the totals count down: they are net energy and charge.

**Leave the VΩ jack empty when measuring current** (outside POWER). On
this meter a voltage above about 2 V on that jack adds to the current
reading. POWER keeps the lead connected, so on the A jack it measures and
subtracts that error.

The volts range itself; the current ranges as usual. Volts and current
each update about every 1.5 s at SPEED low, VLO and ULO, faster at mid
and high. The
graph (VIEW) follows the watts. **F5 EXIT** ends it; changing function
ends it too, and the totals start again next time.

**Recording** in power mode logs the watts: the session shows W when you
browse it, `LOG:FUNC?` answers `"POW"` and `LOG:DATA?` returns watts. The
15 ms interval isn't offered (volts and current alternate); 200 ms and up
are. Turning power on or off ends a recording, as changing function does.

Remote: `FUNC2 POW`, then `MEAS:POW?`, `MEAS:ENER?` (Wh), `MEAS:CHAR?`
(Ah), `MEAS:ENER:TIME?` (s), `CALC:ENER:CLE` (`scpi.md`).

<img src="screens/power.png" width="480" alt="Power and energy">

## Mini trend and histogram under the reading

VIEW (F3) once keeps the big reading and draws the **trend** of recent
readings under it, in the space the unit used (the unit moves to the
right, smaller). VIEW again shows their **histogram** there instead, with
the mean marked. Both use the graph's readings and span; CLEAR (F4) starts
them afresh.

<img src="screens/mini-trend.png" width="320" alt="Mini trend under the reading">
<img src="screens/mini-hist.png" width="320" alt="Mini histogram under the reading">

## The trend graph

VIEW (F3) a third time shows a full-screen graph of recent readings. The
live reading stays in the top bar.

<img src="screens/graph.png" width="480" alt="Trend graph">

| Key | Does |
| --- | --- |
| F1 | **span**: 51 s, 4 min or 26 min across the screen (a point a reading: at SPEED VLO 4 min, 21 min or 2 h; at ULO twice that; in AC at low and mid, the span stretches with the window too) |
| F2 | **scale**: fit the trace, or the range's full scale (e.g. ±5 V) |
| F3 | the histogram (below) |
| F4 | clear |
| F5 | pause the graph; the reading carries on |

### Histogram

Press VIEW (F3) again on the graph screen for a **histogram** of the same
readings: 32 bars across their spread, the mean marked, and MEAN, SD
(standard deviation) and N at the top. Useful for judging noise, for
instance when choosing the speed setting. SPAN, PAUSE and CLEAR work as on
the graph. VIEW once more returns to the reading.

## Recording

RECORD opens the record screen.

<img src="screens/record.png" width="480" alt="Recording a session">

| Key | Does |
| --- | --- |
| F1 | start / stop. Starting a new recording replaces the old one |
| F2 | **AUTO**: a reading every interval. **MANUAL**: one per F4 press |
| F3 | interval: **15 ms**, 200 ms, 1, 2, 5, 10, 30 s, 1 or 5 min. At 15 ms (DC volts, DC current and ohms) the meter converts every 15 ms and records every reading, as stock's internal recorder does: 10,668 readings is about 2.7 minutes, for catching transients. At 200 ms it records every new reading: about 4 a second for DC volts and ohms, faster for continuity and diode. At SPEED VLO or ULO it records the readings shown, each a 1 s or 2 s mean: an interval shorter than that records one a window, and the session's interval is the window's (200 ms at VLO records a reading a second, and says 1 s). AC at low and mid does the same with its 0.75 s and 0.5 s windows |
| F4 | manual mode: take a reading. Auto mode, before starting: **WHEN FULL**, STOP (the recording ends at 10,668 readings) or ROLL (it carries on, overwriting the oldest readings, so it always holds the latest 10,668) |
| F5 (**EXIT**) or RECORD | back to the measurement. Recording carries on, with REC in the top bar |
| ▲ / ▼ | browse: a cursor on the plot, moved forward / back. The top line shows that reading exactly (the plot shows averages), its number, and when it was taken: the clock time if the meter's clock is set (`#13: 3  14:05:32`), else the time since the start (`#13: 3  +0:00:12`) |
| RANGE | browse in steps of 1 or 16 plot points |

**Capacity and behaviour:**
- **Up to 10,668 readings**, stored as they're taken. With WHEN FULL set to
  ROLL the recording never fills: the top line shows ROLL, and the log holds
  the newest 10,668 readings (at 200 ms, the last 35 minutes; at 1 min, the
  last 7 days).
- **Power cuts lose nothing already written.** The recording is still there
  at the next power-on.
- **One quantity per recording.** Changing function or unit ends the
  recording, so it stays in one unit.
- **Overloads are logged** as overloads.
- **Timestamps:** with the meter's clock set, each recording keeps its
  start time; `LOG:TIME?` returns it (`2026-11-15T14:05:20`), and every
  reading's time follows from the interval.

**The clock.** The meter has a real-time clock with a backup cell, so it
keeps time with the power off. Set it over the serial port:
`SYST:DATE 2026,11,15` and `SYST:TIME 14,05,00` (24-hour); Utility → CLOCK
shows it. No time zones: it keeps whatever time you set. The Link's page
(and the installer app's Live view) sets it for you when it opens: if the
clock isn't set or is up to 5 minutes out, it's set from the computer or
phone showing the page; further out (another time zone, daylight saving),
the page asks first. ⚙ → Clock → **Sync from this computer** sets it any
time; the row then reads the clock back from the meter and shows the new
time.

With a Link on a network with internet access, the Link can keep the
clock by NTP instead: ⚙ → **Meter clock by NTP** (off until you turn it
on; [details](link.md#the-meters-clock-by-ntp)). It sets the clock in the
time zone you pick (by place, "UK (London)", or **This device's**) each time it syncs (hourly) and whenever the meter
starts, and the page then leaves the clock alone when it opens.

**Downloading:** `LOG:DATA?` over the serial port returns the readings
(see Remote control below).

## Saved readings

A list of single readings you save by hand, **each in its own function and
unit**: a voltage, then a current, then a resistance, all in one list, as
stock's record list allows (forum #331). It sits beside the recording
above and doesn't change it.

<img src="screens/saved.png" width="480" alt="Saved readings">

**To save:** press RECORD twice to open SAVED and press **F1**: it saves
exactly what the display shows (REL, dBm/dB, the temperature unit, period,
power's watts), clicks, and shows `SAVED #3` for two seconds. The saved
readings are listed on that same screen.

**The SAVED screen** (RECORD from the record screen; RECORD again or F5
returns to the measurement):

| Key | Does |
| --- | --- |
| F1 **SAVE** | saves the reading as it stands now (the number is how many are saved) |
| F2 **DELETE LAST** | deletes the newest reading |
| F3 **CLEAR** | press twice (the second press reads SURE?): deletes every reading |
| F5 **EXIT** | back to the measurement |
| ▲ / ▼ | a row up / down |
| RANGE | a page down (from the end, back to the top) |

Each row shows the reading's number, the clock time it was saved (if the
meter's clock is set), and the value with its unit.

- **169 readings** (one flash page: the one above it belongs to OWON's
  bootloader). A full list refuses to save and says `SAVED: FULL`;
  nothing is overwritten. A delete also uses one place in the list (the
  flash can't rewrite what it holds), so a full list can only be cleared.
- **Power cuts lose nothing already saved.** A save cut by a power loss
  leaves no half-written reading.
- **Overloads are saved** as OVERLOAD; a LOW AC reading is saved as 0, as
  stock shows it. With no reading on screen yet
  (`-----`), F5 says `SAVED: NO READING`.
- **An update erases the list**, as it erases the recording and settings
  (B8).
- **Over the serial port:** `SAVE:DATA?` returns the list in stock's
  `INT:RECord?` format, each reading with its own function and unit;
  `SAVE:TAKE` saves the current reading (Remote control below).

## The Utility menu

UTILITY opens it.
- **Pick a row:** UP/DOWN (or F1/F2).
- **Change it:** F3/F4 (the RANGE key also steps a value down).
- **Close:** UTILITY, F5 (**EXIT**) or RUN/STOP.

Changes apply at once and are remembered. The rows come in groups, with a
line between: display, measuring, sound, system.

<img src="screens/utility.png" width="480" alt="Utility menu">

| Setting | Choices |
| --- | --- |
| Backlight | 10–100% |
| Dim after | never, 1, 5, 15 or 30 min of no key presses; the first key press only wakes the screen |
| Auto off | never, 5, 10, 15, 30 or 60 min (default never): the meter switches itself off after this long with no key presses and no remote commands, and never while a recording runs. 30 s before, a notice goes over the screen with a beep (a dimmed screen lights up for it); any key keeps the meter on and does nothing else. Uses the same switch-off as Power off below |
| Theme | stock, dark, amber, paper, synthwave (neon on violet, a sunset glow above the footer), bench (the live view page's Bench: white on near-black, sky-blue units and traces, an amber mean line on the histograms), studio (the Live view page's light theme: white bars and keys on pale grey, blue accents), phosphor (green on black like an old HP CRT, the Live view page's Phosphor colours) |
| Bar graph | OFF / ON / CENTRE (default OFF): ON is full width for either sign with a minus at the left for negative readings, CENTRE puts zero in the middle in DC and with REL; either follows every conversion: see Bar graph above |
| Digits | FIXED / STOCK (default FIXED): FIXED gives every digit of the big reading the same width, so the decimal point doesn't shift as digits change, and a digit that changes is redrawn on its own, against flicker (forum #334); STOCK draws them as stock does, each its own width |
| Hi-res | OFF / DC V (default OFF): one digit more in DC volts, drawn dimmer, from the 5 V range up at SPEED low: see HI-RES above |
| Low batt off | on / off (default on): switches the meter off once the cell has read below 3.20 V for a minute (the gauge's 0% is 3.30 V), after a 30 s notice. A key gives it 5 more minutes; remote commands don't, so a program polling the meter can't run the cell flat. Only on a meter whose factory record names it an XDM1241 (the MODEL row); the row is hidden on an XDM1041 or when the model can't be read, so a mains meter never switches off for its battery reading. Not while charging lifts the voltage |
| Battery gauge | AUTO / ON / OFF (default AUTO): the gauge at the top right. AUTO hides it on a meter with no cell: an XDM1041 (or any model but the XDM1241, read from the factory record), or a battery reading below 2.8 V, which no cell could give. ON and OFF override that |
| Speed | ULO / VLO / low / mid / high (default low): a reading every ~246 / 123 / 61 ms at low / mid / high for DC volts, DC current, ohms and temperature (low is the quietest of those; even low is faster than stock's fastest). **VLO** shows a reading a second and **ULO** one every two seconds, each the **mean** of the conversions in that window (taken at low's rate), so the display is calmer as well as slower. A range or function change, an overload or REL starts a new window, so the first reading after one is not averaged across it; a step bigger than a tenth of the range shows at once. STATS, recording, auto-hold and `MEAS?` take the shown readings; power mode keeps low's pace (its watts and Wh follow every volts/current pair). **AC volts and AC current** follow SPEED too: the front end gives an AC reading about every 240 ms at every speed, so the meter averages them. High shows each one, as before; **mid** shows the mean of each 0.5 s, **low** of each 0.75 s, VLO of each second and ULO of each two seconds. The same restarts apply, the first reading after a range or function change comes at once, and LOW (below 1% of the range) is decided on the mean. In dual display the AC reading follows the windows; the Hz or DC reading beside it keeps its own pace. Continuity, diode (and the beeper), capacitance and frequency keep their own rates at every speed |
| Continuity threshold | 5 – 1000 Ω (default 50 Ω) |
| Diode threshold | 0.1 – 3.0 V in 0.1 V steps (default 0.7 V): the diode beep sounds once when a junction drops less than this. Raise it to about 2–3 V to beep on LEDs |
| Temperature unit | °C, °F, K |
| CJ offset | −5.0 – +5.0 °C in 0.1 °C steps (default 0): added to the cold-junction (terminal) temperature the meter measures for thermocouples. Set it if the CJ reading under a type-K measurement differs from a thermometer at the input terminals |
| PT100 leads | 0.00 – 5.00 Ω in 0.05 Ω steps: your test leads' resistance, subtracted from PT100 readings (a 2-wire PT100 reads about 2.6 °C high per ohm of lead). Or set it exactly over SCPI: select PT100, short the probe's two wires together at the sensor end, send `TEMP:RTD:LEAD NULL`. The line under a PT100 reading shows the raw resistance and the correction in use |
| dBm reference | 50 – 8000 Ω (default 600 Ω): the impedance dBm and dB are worked out into. It is on the **More** page (F5) as well, so it can be stepped while MATH shows dBm or dB |
| dB reference | −200.00 – +200.00 dBm (default 0.00): MATH dB shows the reading's dBm minus this, as stock's *dB Rel*. This row steps 1 dB a press; the **Fine** row under it steps the same value 0.01 dB. Also `CALC:DB:REF <dBm>` over SCPI and the Link page's settings |
| Beeper | on / off: the key click; continuity sounds while the leads are below the threshold, within tens of milliseconds at any speed; diode gives one short beep when a junction drops between 0 V and the diode threshold, and again only after the leads open |
| Beep pitch | 1000 – 4000 Hz in 500 Hz steps (default 3000 Hz, close to stock's 3.04 kHz). Plays a test beep as you change it. The key click sounds a little higher, so you can tell a key from a result |
| Beep volume | 10 – 100% (default 100%). Plays a test beep as you change it |
| Beep style | a preset for the settings below: **CLASSIC** (plain, as stock), **SOFT** (fades in and out), **CHIRP** (glides up), **DROP** (glides down), **DOUBLE** (two short beeps; continuity pulses), **TWO-TONE** (high then low; continuity alternates), **WARBLE** (trills between two pitches). **CUSTOM** appears when you change the settings yourself. The key click is always a plain single beep |
| Attack | 0 – 50 ms: how quickly a beep swells to full volume (0 = instant, as stock) |
| Release | 0 – 300 ms: how long a beep fades after it ends. A short beep never fades for longer than it lasted, so clicks stay crisp; continuity fades by the full amount when the leads part |
| Glide | −50 – +50%: each beep slides up (or down) in pitch by this much (continuity stays steady) |
| Pattern | SINGLE, DOUBLE, TWO-TONE, WARBLE (as the styles of those names) |
| Click length | 10 – 80 ms: the key click (default 30 ms) |
| Click volume | OFF, 10 – 100% (default 50%): the key click and auto-hold's beep, separate from Beep volume, so keys can be quiet while continuity stays loud. Continuity, diode and the 10 A warning always use Beep volume |
| Wi-Fi | on / off (default on): the radio of the OpenOWON Link front end ([`link.md`](link.md)). This row and the next appear only when a Link is fitted. Off saves the battery; USB keeps working |
| Wi-Fi setup | shows what the front end reports: its network, its address (`http://<name>.local`), the signal. **F1 SETUP** puts it in setup mode: the page then shows the setup network's name and password (`openowon`, the same on every Link) and two QR codes, one to join it from a phone, one to open the setup page. EXIT goes back |
| Baud | 9600 – 115200. With a Link front end fitted, this is the USB side's rate (the front end talks to the meter at 115200) |
| Power off | press RIGHT twice: the meter switches itself off, as its power button does. Also `SYST:SETT power_off,1` and the Link page's "Switch off now". Settings are saved and a recording is closed first. It works the way stock V4.x switches off (it asks the power controller through PA12); checked on our meter 2026-12-08. If the meter is still on 3 s later, the notice says POWER-OFF DID NOT TAKE, the row shows FAILED, and nothing switches off by itself until the next power-on |
| Load defaults | press RIGHT twice |
| Version, model, clock, serial number | information only. The model and serial number are read from the meter's factory record, as stock reads them (UNKNOWN and `-` if they can't be read) |
| Serial number: show | FULL / LAST 4 / HIDDEN (default FULL), the row under the serial number: how much of it the menu (and the Link page) shows, for photos and screenshots. Display only: `*IDN?` still reports the whole number |
| Battery | the cell's voltage and charge (%), also shown as the gauge at the top right of every screen, which turns red at 10% (Battery gauge above). NONE with the voltage on a meter with no cell. The % is from a typical 18650 curve, so take it as a guide; while charging it reads high |
| Calibration | its status; **RIGHT opens the calibration page**: every factory slot by function and range, with its gain (as % from 1.000), its zero, any user correction on it (U), and BAD if the factory gain is implausible (that range then runs without it). ▲/▼ scroll, LEFT or EXIT go back |

## What the meter remembers

At power-on, the meter comes back as you left it:
- function, and the range of every function;
- auto/manual ranging;
- speed;
- every Utility menu setting;
- graph span;
- recording mode and interval.

Settings are saved a few seconds after the last change, in storage that a
power cut mid-save cannot corrupt.

A setting that belongs to one function - a threshold or a tolerance on the
volts screen, say - is remembered for that function alone, and keeps its
own value across a power cycle. A setting that belongs to the whole meter
(the backlight, the theme, the beep) still applies everywhere, as before.
[settings-record.md](settings-record.md) explains how this is
stored, and why the record grew when it did.

## Your own calibration

The meter always uses its factory calibration, which this firmware never
changes. On top of it you can add your own correction for any range, if
you have a better reference. It's done over the serial port
([`docs/user-calibration.md`](user-calibration.md)):

1. Select the range by hand, e.g. `CONF:VOLT:DC 5` (the 5 V range).
2. Short the leads, send `CAL:USER:ZERO`, and wait for `CAL:USER:STAT?` to
   say `DONE` (it averages 16 readings).
3. Apply a reference near full scale, send `CAL:USER:GAIN 4.0400` (the
   reference's value), and wait again.

The top bar shows **UCAL** on a range with your correction, and the Utility
menu's CALIBRATION row says FACTORY + USER n. Corrections over 2% (gain) or
1% of the range (zero) are refused as a wrong range or reference.
`CAL:USER:CLEAR` (or `CLEAR ALL`) returns to the factory calibration.
`CAL:FACT:LIST?` lists the factory slots as the calibration page shows them.

## Live view

The installer app's **Live view** shows the meter in your web browser, over
the USB cable (OpenOWON 0.2.0 or later; [install guide](install.md#live-view)):

- the reading, large, with its range and flags, and the bar graph;
- a plot of everything since the page opened: lin or log axis, the reading
  with a moving average, a ±1σ band, min/max, a linear fit, the second
  reading, a reference snapshot and limit lines; drag to select a stretch,
  scroll to zoom;
- statistics (mean, median, σ, RMS, peak-peak, min, max, slope) and a
  histogram, for the whole view or the stretch you selected;
- every function, range, speed (U V S M F: ULO, VLO, low, mid, high), hold,
  REL, math and dual control, and every Utility setting (⚙), which change
  the meter as you click. The plot keeps every conversion at VLO and ULO
  too; the big reading is the meter's, a window's mean;
- eight themes, the meter's Stock (yellow and cyan), Dark and Amber among
  them; PNG and CSV export.

The history lives in the page: closing it ends it. The live view holds the
meter's USB port while it runs, so SCPI tools wait until you stop it.

## Updates

The installer app checks for a newer release when you press **Check for
updates** (never by itself), says what
your meter runs against it, and downloads the new images on one click,
checked against the release's SHA-256. Installing stays its own button:
nothing reaches the meter until you press **Install**
([install guide](install.md#updating)).

## New releases

With an OpenOWON Link on a network with internet access, press **Check
now** in ⚙ → **Updates** and the Link looks on GitHub for a newer
release. It never checks by itself. When one is newer than the Link or
the meter, ⚙ says so and a bar on the Link's page too ("OpenOWON 0.2.3
is available: Link and meter · What's new · Update the Link to 0.2.3").
Nothing is installed until you click. The result shows until the Link
restarts; then ⚙ says "Not checked yet". If the Link doesn't know the
time yet (HTTPS needs it), it first sets its own clock by NTP, for up to
15 s ("Setting the Link's clock…") ([details](link.md#new-releases)).

Updating takes one click per part, straight from GitHub, with no file to
download and choose ([details](link.md#updating-from-github-in-one-click)):

- **The Link first**, when both are newer. It downloads its update,
  checks it against the release's size and SHA-256, restarts into it,
  and the page reconnects. Its Wi-Fi settings stay.
- **Then the meter**, only while it runs OpenOWON. The page asks first:
  a meter update **erases its settings, recordings and saved readings**
  (as every install does; calibration is never touched), and the meter
  must stay on until it shows the new version.

Over OpenOWON, an update (from GitHub or a file chosen in ⚙ → Firmware)
needs no copy of stock kept on the Link. An install from stock, or onto a
meter the Link can't identify, first asks for the way back: stock
V4.9.1, `XDM1041_OS_V4.9.1_20260111.bin`, which ⚙ → Firmware links while
none is kept ([on GitHub](https://github.com/halucinatedhex/OpenOWON/blob/main/firmware/XDM1041_OS_V4.9.1_20260111.bin)).
Putting stock back always needs it
([details](link.md#updating-from-github-in-one-click)).

A download that doesn't match the release is never used, and the page
says what went wrong. A Link last flashed over USB (Flash Link) with
this version or later also goes back to its previous firmware by itself
if a new one fails to start; one flashed earlier updates the same way,
without that safety net.

If the Link ever stops answering (its page silent for a minute, or no
network at all for three), it restarts itself: never during an install,
and no more than twice in a row ([details](link.md#troubleshooting)).

## Remote control

The serial port (115200 baud, 8N1 by default) speaks SCPI. A few examples:

```
*IDN?                     OWON,XDM1241,<serial>,<version>
CONF:VOLT:DC 5            DC volts, 5 V range
MEAS?                     1.234500E+00
CALC:FUNC AVER            statistics on
LOG:INT 1                 record every second
LOG:STAR                  start recording
LOG:DATA? 0,100           the first 100 readings
```

- **Compatibility:** replies use stock's formats, so existing tools keep
  working, including OWON's own log download (`int:record?`), which reads
  our much larger log.
- **Front panel locking:** `SYST:REM` locks the front panel; RUN/STOP (or
  `SYST:LOC`) unlocks it.
- **Every Utility setting by name:** `SYST:SETT:LIST?`, `SYST:SETT? backlight`,
  `SYST:SETT backlight,40`; any front-panel key: `SYST:KEY RUNSTOP`.
- **Full command list:** [`scpi.md`](scpi.md).

## Calibration

- **Factory calibration:** the firmware uses the meter's own factory
  calibration, read from flash. The Utility menu shows **FACTORY** when it
  loaded correctly.
- **If the record looks damaged:** it reads **UNITY n BAD**, uses unity
  gains, and leaves the record untouched.
- **Never written:** the firmware never writes the calibration.
