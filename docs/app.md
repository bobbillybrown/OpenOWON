# The application and the host simulator

The meter's application runs **today on the Mac**, against a simulated
HY3131 and a simulated panel. The same code will run on the meter once
`hal/` provides a `platform_t`.

```sh
make sim        # run scenarios/*.sim, screenshots to build/sim-*.png
make test       # host tests, including end-to-end app tests
make portable   # compile the on-meter layers for Cortex-M4, -Werror
make check      # all three
```

## Layers

```
lib/app/        the application                          portable
  platform.h      everything the app needs from a board (platform_t)
  app.c           functions, ranging, pipeline, keys, view, rendering
  acquire.c       front-end config -> wait for data -> read -> convert
  readout.c       overload limits, autorange, display text
lib/sim/        HOST ONLY
  sim_hy3131.c    bit-level SPI slave + analog model
  sim_lcd.c       8080/DCS panel decoder -> image
  sim_board.c     platform_t: virtual clock, key queue, beeper
tools/meter-sim.c  scripted simulator (make sim)
scenarios/*.sim    scripts; each `expect` line is a check
```

In the simulator, a physical input goes through **the same code that will
run on the meter**:

```
sim_world_t.dcv = 1.2345
  -> sim_hy3131 (model)  -> SPI bits -> lib/afe driver
  -> acquire.c  -> lib/measure  -> app pipeline  -> view
  -> ui (band by band) -> lib/display driver -> 8080 bytes
  -> sim_lcd decoder -> build/sim-*.png
```

The simulator models are the only code that won't ship. The tests check that
the panel image equals a direct full-screen draw of the same view. That
proves the band renderer, the LCD driver and the decoder agree.

## Writing a scenario

```
set dcv 0.0123          # quantities: dcv acv dci aci ohm diode cap freq duty temp cj noise
key V                   # keys: V I OHM CAP FREQ TEMP UP DOWN LEFT RIGHT RUNSTOP MATH F1..F6 ...
run 2000                # virtual milliseconds
expect reading 12.300   # fields: reading unit range func status sub key1..key6 menu reply
expect replynear 47000 1e-5   # next serial reply as a number, within a relative tolerance
shot build/sim-x.bmp
print
```

`meter-sim` exits non-zero if any `expect` fails, so a scenario is a
regression test. `make sim` runs every file in `scenarios/`.

## Pipeline

Per sample (as fast as the HY3131 delivers):
1. `acq_poll` returns a converted SI value (lib/measure).
2. It goes into the filter: a 200-sample average that resets on a step
   larger than 10% of full scale, as stock does.
3. The continuity and diode beeper is decided per sample, not per display
   update.

Every 200 ms (`APP_DISPLAY_MS`):
1. Take the average.
2. Overload check, using the manual's limits.
3. Autorange: up on overload, down below 90% of the next range down.
4. HOLD freezes the view here, and the range: step 3 and the per-sample
   ranging (hunting, overload, capacitance settling gates) are skipped, so
   the range is the one HOLD was pressed on. Power mode keeps ranging: its
   energy integration runs on under HOLD.
5. REL, then low-reading suppression (ACV, ACI, capacitance), then
   min/max/avg and the trend trace. In ACV and ACI a suppressed reading
   shows LOW (`app_view_t.low`, issue #71) and min/max/avg skip it; SCPI,
   recording and SAVE still get stock's 0 from `app_measurement`.

Rendering only happens when something changed, at three levels:

- **Frame:** before composing, `app_render` fingerprints everything
  `app_draw` reads (the view text, theme, screen, menu row, and on the graph
  screens the trace and its scale; about 1 KB). If it matches the last
  frame, nothing is composed (B56: a full compose took 84 ms on the meter).
  Clearing `hash_valid` forces a full redraw. `test_app` walks every screen
  and checks the panel against a fresh full draw after each step, so a field
  missing from the fingerprint fails a test (checked by removing fields).
- **Band:** each 480×20 band is hashed, and only bands that differ from
  last time go out over the bus.
- **Reading strips (issue #78):** the main reading's 96 rows (`UI_READ_Y`,
  `UI_READ_H` in `lib/ui/ui.h`) are not banded. They go as five vertical
  strips, 100 px wide and the digits' full height (one band buffer's worth
  of pixels), left to right. Bands cut each digit into six horizontal
  slices sent tens of milliseconds apart, with front-end and key polls in
  between, so a changing reading tore: the new top over the old bottom
  (EEVblog #334, #364, #366). Now each column of a digit is replaced in one
  blit. The frame is 17 pieces: rows 0-47 in three bands, five strips,
  then nine bands.
- **Strips back to back (owner, 2026-12-15):** at SPEED MID and HIGH the
  front end is polled between pieces (a poll reads INTF only once the
  interrupt line shows a flag). Those polls skip the gaps between the
  reading's strips, so the whole number goes out in one run. A sample
  (61 ms apart at HIGH) waits for the run (~40 ms) and is not lost. Three
  cases keep their polls between strips: ranging, 15 ms recording, and
  continuity. Without them a
  probe touched again while "Open" is drawn beeped 29 ms late in the
  simulator, over issue #2's 25 ms; with them, 10 ms. The keys are still
  scanned between strips: a scan takes ~20 us, and skipping it left the
  keys unscanned for 29 ms in the simulator (10 ms now). The keypad needs
  two scans 20 ms apart, so that would lose short taps. In continuity a
  strip edge inside a digit can still show its left part new for one poll.
  `fb_stock_text` skips the glyphs outside a strip, so the big digits are
  composed about once a frame, not once per band they cross (six);
  `fb_text` skips the labels' glyphs outside it the same way.
  Simulator, panel at 2048 bytes/ms (`sim_board_set_panel_cost`), the
  reading changing at SPEED HIGH: a column of the reading half drawn for up
  to 43 ms before, 10 ms now; the whole reading 44 ms before, 29 ms now; a
  full frame 151 ms before, 150 ms now. The simulator charges no time for a
  poll, so skipping the polls does not change those figures; on the meter
  it removed up to four INTF reads from the run, while every poll still
  read INTF. `test_app` checks it with panel snapshots between blits and
  AFE transactions counted between strips (`sim_lcd_set_hooks`). No
  tearing-effect line is known to be wired, so the panel's own scan can
  still catch a strip half written; that tear lasts one strip, ~10 ms.
- **Digit:** when the only change is digits of the big reading (same
  length, the point, sign and letters where they were, nothing else on the
  screen changed), each changed digit's cell is composed on its own, by the
  same `app_draw` clipped to the cell, and sent in one burst (at most 11 KB),
  with no bands or strips (OpenOWON#8, bobbillybrown; on top of the
  strips above, which still carry every other change of the reading).
  Between two cells the keys are scanned, and continuity, ranging and 15 ms
  recording are polled, as between strips (`render_gap`). With DIGITS FIXED every digit change goes this way; with STOCK
  only when the new digit is as wide as the old (in the stock font, 1/5 and
  4/6), since otherwise the digits to its left move. The strips a cell went into
  are marked stale, so the next full frame sends them even when their hash
  matches what was there before. HI-RES's dim digit is part of the last
  cell's drawing, so it goes the same way. `test_app` checks the panel
  against a full draw after every digit-to-digit change in both modes, and
  with HI-RES on. Checked on an XDM1241 (bobbillybrown's, on 0.2.3,
  without the strips) with DIGITS FIXED: filmed in slow motion, the digits change whole;
  with the reading changing the heartbeat shows about 10 `cells=` a second
  and `bands=` near 0.
- **Readings taken during a frame** wait in a queue until it is drawn: up
  to 4 (`APP_NPEND`), or 24 while recording at 15 ms (`APP_NPEND_REC`),
  because the record screen takes up to 265 ms on an XDM1241, 20
  conversions. Composing and sending one band can take longer than a
  conversion, and so can reading the plot back from flash, so the front end
  is polled in the middle of both.

- **Bar (issue #38):** the bar graph follows every conversion (the last
  sample on the range shown, REL applied), while the digits keep SPEED's
  pace; HOLD, auto-hold and continuity draw it from the shown value. The
  bar's view fields sit between `reading` and `unit` and are left out of
  the frame's fingerprint (`bar_key` has them), so a change of the bar
  alone (and of digit cells with it) composes the bar's rectangle,
  364 × 17 px, by `app_draw` clipped to it, and sends it in one blit
  (12 KB), only if its pixels changed; the bands it lies in are marked
  stale, as for a cell. The AFE rate is not changed: at VLO and ULO that is
  LOW's ~4 a second, at MID and HIGH up to ~16 a second, and each costs an
  `app_build_view` and that one blit. `test_app` counts the bar's moves
  against samples and readings and checks the panel against a full draw.

The `xdm1241-ui` console heartbeat reports `bands=` and `cells=` sent,
`frames=` composed and `skipped=` per second.

## Memory on the meter

From `make portable` and a size probe, Cortex-M4 `-Os`:

| Item | Size |
| --- | --- |
| `app_t` (all app state, filter, trace) | 3.4 KB |
| render band, 480 × 20 RGB565 | 19.2 KB |
| code: app, measure, ui, drivers | ≈ 31 KB, before libc / libm |

That leaves about 25 KB of the 48 KB SRAM for the stack, the HAL, SCPI and
storage. A full 480×320 frame would be 300 KB, which is why the UI renders
in bands (`fb_init_band`).

## Keys

Logical keys follow the manual's front panel (`platform.h`). The physical bit
for each key is a bench item.

| Key | Action |
| --- | --- |
| V / I | DC ↔ AC |
| OHM | resistance → continuity → diode |
| CAP, FREQ, TEMP | select; pressed again: FREQ toggles period, TEMP toggles K/PT100 |
| UP / DOWN | manual range up / down |
| LEFT, F2 | auto ↔ manual range (*provisional*: the manual's auto/manual key is unnamed) |
| RUNSTOP | hold |
| MATH | off → min/max/avg → dBm (DCV/ACV) |
| F1 | REL (graph screen: span) |
| F2 | (graph screen: scale, auto ↔ the range's full scale) |
| F3 | numeric ↔ graph |
| F4 | clear stats and trace |
| F5 | More: the function's own page (the mA/A input) or the common page (speed, beeper, theme, dBm reference); graph screen: pause | No 2W/4W: the XDM1241 has no 4-wire input, and stock maps `CONF:FRES` to resistance |
| F6 | next theme |
| UTILITY | the Utility menu (below) |
| RECORD | the record screen (below) |
| DUAL | dual display: in ACV/ACI, choose FREQ (F1); then DUAL swaps, F6 exits. See `features.md` |

When the backlight has dimmed, the first key press only wakes it.

## Utility menu

`lib/app/menu.c`. UP/DOWN or F1/F2 pick a row, LEFT/RIGHT or F3/F4 change it,
UTILITY, F6 or RUN/STOP close it. A function key closes it and does its job.
Every change applies at once and is saved like any other setting.

| Row | Values | Source |
| --- | --- | --- |
| BACKLIGHT | 10-100% in 10s | stock System menu (stock's own table never goes below 31%) |
| DIM AFTER | never, 1, 5, 15, 30 min; dims to 10% | ours (wishlist: power) |
| BEEPER | on / off | stock Beeper menu |
| CONT THRESHOLD | 5 … 1000 Ω, 9 steps; an odd value set over SCPI snaps to the next step | stock Threshold, default 50 |
| SPEED | ULO / VLO / LOW / MID / HIGH | stock Speed; LOW/MID/HIGH are SCPI `RATE S/M/F`. VLO and ULO (ours, issue #70) convert at LOW's rate and show the mean of each 1 s / 2 s window (`app_window_ms`: the display tick becomes the window; a restart, REL or an overloaded conversion starts a new one). Stored as codes 3 and 4 in settings byte 20, which older builds ignore (they keep LOW). AC volts and current (issue #77) keep R22 0x1b at every speed, so SPEED averages their RMS sums (~240 ms each): `app_window_ms` gives them 750 ms at LOW, 500 at MID, 1000 / 2000 at VLO / ULO, none at HIGH (the 200 ms tick). Their first reading after a restart shows at once (the coupling discards have already cost ~1 s); the dual's secondary is not windowed |
| TEMP UNIT | C / F / K | |
| DBM REFERENCE | the 17 stock references | |
| THEME | the 4 themes | ours |
| BAUD | 9600 … 115200 | stock Serial menu |
| LOAD DEFAULTS | press RIGHT twice; moving away cancels | stock Default |
| VERSION, SERIAL NUM | read-only | stock |
| CALIBRATION | FACTORY, or UNITY n BAD when the record was rejected | ours |
| BATTERY | NOT FITTED on a stock board (`platform_t.battery_mv`) | ours |

Not carried over from stock: Language (English only), Clock (no RTC use
found yet), Model, CheckSum, Lcd Test, Key Test, Data Bits / Parity / Stop
Bits (8N1 only).

## Recording

`lib/datalog` keeps one session of readings in free application flash,
0x08030000-0x0803A7FF: 21 pages of 508 float32 readings, 10,668 in all (the two pages above hold the user calibration, B31)
(stock: 1,000, in its own page we never touch). On the record screen:

| Key | Action |
| --- | --- |
| F1 | start / stop. Starting discards the previous session |
| F2 | mode: AUTO (one reading per interval) or MANUAL (one per F4 press) |
| F3 | interval: 200 ms, 1, 2, 5, 10, 30 s, 1, 5 min |
| F4 | take a point (manual) |
| F6, RECORD | back to the measurement; recording carries on (REC in the status bar) |

- **What is logged:** the value `MEAS?` would report (SI, after REL; °C/°F/K,
  period, dBm or dB as shown). Overload is +Inf, sent as `1E+9` over SCPI.
  No points are taken while HOLD is on.
- **One quantity per session.** Changing function, or anything that changes
  the unit (period, temperature unit, dBm), stops the session.
- **Power loss** keeps every reading that was completely written; the session
  reopens stopped. `test_datalog` cuts power at every flash operation across
  a page boundary to check this.
- **Timing:** points are taken at display updates, so an interval is honoured
  to within 200 ms. There is no clock, so readings carry no timestamps; the
  interval is stored with the session.
- **Cost:** one word programmed per point, plus a page erase every 508 points
  (a few tens of ms on the GD32, the only stall).
- **The screen** plots the whole session, each of 256 points the mean of its
  share of the log, overloads skipped.

Over SCPI (our own `LOG` subsystem; stock's record commands are not
recovered): `docs/scpi.md`.

## Graph screen

A trend of displayed readings. The trace holds 256 points; SPAN sets how many
readings are averaged into each, so it covers 51 s, 4 min or 26 min. SCALE
RANGE fixes the axis at ± the range's full scale (0 to full scale for
unipolar functions), and the trace is clipped to the box. PAUSE freezes the
trace while the reading in the top bar keeps updating. Changing span or
function clears the trace.

## Autoranging

Stock is reported slow everywhere (`community-research.md`). Ours
(`readout_autorange`, `range_on_sample` in `app.c`):

| Situation | What happens |
| --- | --- |
| Overload (the front end saturates at about 1.38× full scale, so the size is unknown) | straight to the top range, which measures it |
| Reading below 90% of the next range down | straight to the smallest range that holds it, with a margin of 2% plus 3 counts of the current range's resolution. From a coarse range, a tiny reading may take one more hop rather than risk overloading and bouncing back |
| Above 105% of full scale, not overloaded | one range up. Readings show to 110%, and the 5% keeps noise at full scale from flapping |
| While ranging | every sample decides; the first sample that holds is shown at once, not at the next 200 ms tick |
| Steady state | only clear cases act at once: an overload, or **two** samples in a row below 80% of the next range down. Everything else waits for the averaged update |
| After leaving a range upwards (issue #32) | going back down onto it, or below, waits 2 s from the overload and from arriving on the present range, and takes **two** samples in a row under 90% of its full scale, even while hunting; meanwhile it may go down as far as the range above it. Two readings under 50% of it (a real drop, e.g. lifting the leads) let go at once. After twice the wait on one range (4 s) the guard lapses, so ordinary steps keep their speed. Leaving the same range upwards again within 10 s of the guard letting go is a hunt: the wait doubles (2, 4, 8, 16 s). Not capacitance (B60). A function change, HOLD and manual ranging forget it |
| AC down-steps (issue #32) | the reading's uncertainty is 1% of the range it was read on (issue #71's LOW floor), not 3 counts: from 750 V, 0.6 V goes to 50 V, then 5 V, never straight onto 500 mV |
| A step bigger than 10% of full scale within a range | shown at once (the filter restarts on it, as stock's does) |
| Capacitance (B60) | a reading goes straight to the range that holds it (down onto 5 µF or 50 µF only below 30% of them: a cycle at full scale takes 0.6 to 0.7 s); an overload goes up one. A range is over range when the comparator stands still for longer than a part at 110% of it would leave it (0.05, 0.05, 0.37, 0.42 and 2.1 s for 50 nF to 500 µF). It is only looked at for that without a part, or until a first value says that it fits: talking to the chip while it counts makes it read low. The first count on a range, and one that checks a value, has a gate of 2^18 SYSCLK ticks (66 ms at 4 MHz, 53 ms at 4.9152 MHz) instead of 1.07 or 0.87 s. A value unlike the one before is only shown once a second one agrees, except the first of a part whose cycles are long. A count ends with the first whole charge cycle after its gate, and on 500 µF a cycle takes ~7 ms per µF |

**Measured in the simulator** (`test/test_ranging`). Each step is repeated at
12 phases of the sample and display cycles. Since 2026-11-14 the simulator
converts at the chip's own rates: AD1 every 246 ms at R22 0x16 (DC volts,
current, ohms), 20 ms at R22 0x10 (continuity, diode, hunting), AC every
240 ms (100 ms until #61); 20 ms settle plus the discarded conversions (two,
three for ohms and AC, and AC on until two agree: below) per
reconfiguration. The old model's flat 50 ms predicted 252 ms for DC
0 → 400 V; the meter took 1.5 s (`results/dcv-step-20261114.md`), and the
new model gives 1.69 s, so it now tracks the meter.

**Hunting with fast conversions (B10d).** While autoranging looks for a
range, DC volts, DC current and ohms convert at R22 0x10 (OSR 256, ~4 ms)
instead of 0x16 (OSR 16384, ~246 ms). The sample that settles the range
is shown at once; the meter then reconfigures at full resolution, and the
display keeps that first value until the full-resolution reading
replaces it ~0.7 s later. Every set-up of the front end, here or after a
key, also reads INTF: only a read clears it, and a done flag from before
would count as one of the discards, so that the first reading came from the
still-filling filter, at about a quarter of the input. **Ohms** settles over a time on its high ranges
(on the meter: the reading decays from above, tau ~20 ms on 500 kΩ), so
while hunting it acts only on a fast sample that agrees with one taken at
least 40 ms earlier (0.5% + 0.2% of full scale).

| Step (worst of 12 phases) | 50 ms model | Chip rates | **Chip rates + fast hunt** |
| --- | --- | --- | --- |
| DCV 1 V → 2 V (same range) | 50 ms | 244 ms | 244 ms |
| DCV 300 mV → 3 V (up 1) | 252 ms | 1691 ms | **297 ms** |
| DCV 3 V → 300 mV (down 1) | 151 ms | 983 ms | **272 ms** |
| DCV 10 mV → 400 V (up 4) | 252 ms | 1691 ms | **297 ms** |
| DCV 400 V → 10 mV (down 4) | 151 ms | 985 ms | **236 ms** |
| DCI 100 µA ↔ 300 mA | 252 / 151 ms | 952 / 984 ms | **269 / 267 ms** |
| Ω 100 Ω → 4 MΩ | 252 ms | 2213 ms | **543 ms** |
| Ω 4 MΩ → 100 Ω | 151 ms | 1231 ms | **282 ms** |
| Ω open → 1 kΩ (touch the leads) | 151 ms | 1230 ms | **296 ms** |
| Ω 1 kΩ → open (lift the leads) | 151 ms | 1229 ms | **316 ms** |
| ACV 100 mV ↔ 300 V | 502 / 287 ms | 701 / 387 ms | 700 / 399 ms |

With AC at the meter's 240 ms (#61) the ACV row is 1675 / 944 ms, and with
#61's settling below **2149 / 1184 ms**: one more RMS sum per range tried.

**Issue #32's costs** (the same table, worst of 12 phases): ACV 300 V →
100 mV takes **4544 ms** (was 1184): 500 V → 50 V → 5 V → 500 mV, three
hops of about 1.1 s each, since a reading under 1% of a range no longer
picks a range far below. Every other row is unchanged. Ohms paid too in
0.2.5-rc2 and rc3 (EEVblog #394, issue #40): in ohms an overload is lifted
leads, so every lift armed the guard; 4 MΩ → 100 Ω took 703 ms (303
before), and probing parts one after another with the leads lifted between
counted as hunting (a 220 Ω touch 1577 ms, 577 before). The guard now
leaves ohms out, as it does capacitance: ohms has its own settle check
(above) and overshoot rule. `test_ranging` checks both cases.

**EEVblog #388** (issue #32): in AC volts, auto, a source stepped from
0.5 V to 0.6 V set the relays clicking for good; at 0.7 V it settled. The
simulator's AC is ideal unless a scenario asks for imperfections
(`lib/sim/sim_hy3131.c`, `set acfloor` / `set acrise`): an RMS floor (a
fraction of the range's full scale, taken off in quadrature) and an RMS rise
after every reconfiguration (first order, tau in ms). With `acfloor 0.005`
and `acrise 1000` the old ranging hunted at 0.6 V (500 mV → 750 V → 500 mV
→ 5 V → 500 mV …, five changes in 10 s, the display `-----`) and settled at
0.7 V; the rise alone (from about 900 ms) does it too, the floor alone
doesn't (the overshoot rule catches it). Now 500 mV → 750 V → 50 V → 5 V and
it stays (`scenarios/autorange-hunt.sim`); with a 3 s rise, far slower
than the wait, one more round trip and then the doubled wait holds it.
What the meter really does is not known yet: `DIAG:RANGE?` is for that.

**AC with DC on the input (#61).** AC volts and current block DC with a
capacitor, which recharges after any reconfiguration with DC present: the
dual's DC ↔ AC switch, or an AC range change (other taps). On the meter
(2026-12-11, an AA cell, `MEAS?` polled through the Link) the RMS sums
read near the whole DC for ~0.7 s (the dual's third sum 98% of it, every
time), then fall to 0 by ~1.2 s; the low ranges overload meanwhile. Until
then, dual AC read the cell as 1.33 V AC and AC auto-range cycled for
good. So `acquire.c` drops three RMS sums after configuring AC (the first
three agree with each other while the step holds), then any that doesn't
agree with the one before within 1% of full scale, or is over full scale,
for up to 2.5 s (`ACQ_AC_SETTLE_MS`); after that everything passes. The app
never sees the step, so ranging never acts on it. Costs: one RMS sum
(0.24 s) per reconfiguration without DC; with DC ~1.4 s to the first
reading, and in dual DC + AC a secondary every ~3.2 s (5 DC readings,
then the AC), the DC reading pausing meanwhile: the front end does one at
a time. An input above full scale after a reconfiguration waits the 2.5 s
before ranging up (on 500 mV the step itself overloads). The simulator
models the step (`lib/sim/sim_hy3131.c`): held 800 ms, then a first-order
decay with tau 50 ms, a fit to the traces in issue #61, which are not
first order from the switch.

On the meter: DC 0 → 25 V took 1.5 s before, 0.4–0.6 s after (with the
4 µs bus, B5). Ohms is the simulator's model: the 500 kΩ settling is
measured, the 5 and 50 MΩ ranges are modelled the same until measured.

The fast setting is provisional on the DC V rows until checked on the meter
(`lib/hal/afe_table.h`, `AFE_R22_FAST`). In the simulator a fast conversion
is as quiet as a slow one; on the chip it is noisier, so the value shown
while ranging may wander in its last digits until the full-resolution
reading arrives.

The same test holds noisy inputs at every threshold for 30 s:
- At 18 display counts rms, no range changes.
- At 500 counts rms, far worse than any working meter, at most one.

**Stock, for comparison**, measured on the owner's meter (V4.3.0, Slow,
`RANGE?`/`MEAS?` logged at 35 polls/s, 2026-11-08):

| Change | Stock | Ours (simulator, chip rates) |
| --- | --- | --- |
| Ω leads lifted, 500 Ω → 50 MΩ (5 ranges) | 7–9 s: one range at a time, ~1.75 s each | 0.32 s |
| Ω probes touched, 50 MΩ → 500 Ω | ~3.5 s, in two jumps | 0.30 s |
| Ω probes touched while on 5 MΩ | ~11 s before dropping to 500 Ω | 0.3 s |
| DCV 0 → 1.9 V, same range | ~4 s, through in-between values | 0.25 s |
| DCV 1.9 → 0 V | ~1 s | 0.25 s |

Stock's times run from the first visible change, so they slightly
understate it. Its new-reading period is ~1.05 s at Slow, ~620 ms at Mid and
~300 ms at Fast (`scpi.md`).

**Still to do on the meter:** ohms lifts and touches (T-RANGE); the 5 and
50 MΩ ranges' settling with a 1 MΩ and a 10 MΩ resistor; the noise of the
fast reading.

## Decisions that are ours, not stock's

| What | Choice | Why |
| --- | --- | --- |
| Autoranging | at most two hops: overload → top range; down straight to the right range; decided per sample while ranging (see "Autoranging" below) | stock is slow (#36: "slow autoranging on all functions") |
| Settle after reconfigure | 20 ms, plus the first sample dropped | to be tuned on the bench |
| Cold-junction refresh | every 10 s | stock's cadence unknown |
| Display rate | 5 Hz | |
| Power-on | DCV auto, starting on 5 V | |

## Assumptions the bench must confirm

The simulator embodies these. Each is wrong in a way the tests would expose
once real captures exist.

- **Reading INTF clears it.** Stock never writes INTF, which suggests this,
  and the datasheet says so (10.2). A flag raised during a read is wiped
  unseen: on an XDM1241 at rest, reading INTF on every pass of the main loop
  lost 288 of 8,804 conversions, and reading it only once the chip's
  interrupt line showed the flag lost 2 (counted by the clock, to about one
  in each of five runs). So `acquire.c` (`ready`) waits
  for the line (DO with CS high, INTE set to the function's flag). It trusts
  the line once it has shown a conversion. If no flag shows for 0.3 s, INTF
  is read on every pass again, until the line shows the next one. The
  simulator models a line that is always low or high (`irq`) and the races
  (`sim_hy3131_set_intf_race`, `sim_hy3131_set_line_race`).
- **Which ready flag per function.** AD1F for DC/Ω/diode/temperature, AD2F
  for AC (stock checks the AD2 flag for RMS), CTF for counters.
- **Counter semantics.** CTA + 2²⁰ is the gate in SYSCLK ticks (4 MHz, or
  4.9152 MHz when factory record +0x86 is 1; `world.sysclk_hz` in the
  sim). CTC/CTB is the capacitance ratio. The simulator's choice of CTB
  magnitude is arbitrary.
- **`afe_configure()`**, the HY3131 register and relay settings per (function,
  range), is the big unknown. The simulator does not need it; the meter does.
  It is captured from stock by driving SCPI while logging register writes
  (`CLAUDE.md`, bench plan).

## Settings persistence

The plain-language version of this section is
[settings-record.md](settings-record.md): what a settings record is, why it
grew from 56 to 232 bytes, and what it costs.

`lib/store` keeps power-on settings (function, ranges per function,
autorange, period mode, dBm reference, continuity threshold, beeper,
backlight, theme, every Utility menu row, and the recording mode and interval) in two 2 KB pages at 0x0803B800, with append-only 256-byte
records (the record itself is 232 bytes; it grew for the functions' own
settings, `app_t.pset`). Each record has a sequence number and CRC32, and
the magic word is
written last.

- **Power cuts.** `test_store` cuts power at every operation of a save, at
  every fill level including the page-erase case: 1,600 cases. After each
  reboot the meter holds exactly the old or the new settings, and the next
  save works.
- **Wear.** Saves wait until settings have been stable for 3 s
  (`SETTINGS_SAVE_DELAY_MS`), and one page erase serves 8 saves - it was 16
  with the old 128-byte records, because half as many fit on a 2 KB page.
  A failed save is retried 3 s later. An erase stops the CPU for about 30 ms;
  serial bytes that arrive meanwhile are kept (DMA, `lib/hal/hal.c`).
- **Two address guards.** `lib/store` touches only its own two pages; the HAL
  rechecks independently and never goes near 0x0803D800.
- **On the meter it is off** until `HAL_STORE_ENABLED` is set
  (`lib/hal/hal_pins.h`), after the v3 dump shows those pages are unused.

The record only ever grows (`settings.c` lists the layout). An older, shorter
record loads, and fields it lacks keep their defaults. The length is what
tells the layouts apart, not the version number, so the record can grow
again without a migration: a record one field shorter is still the newest
one and still wins.

A record written by the firmware before this change sits in a 128-byte
slot, so the boot reads that layout first and the 256-byte layout after
it - reading the old one first matters, because the new layout's scan can
still see an old record that happens to sit on a 256-byte boundary, and
that one is not the newest. Going back to an older firmware does lose the
settings: its 128-byte scan does not find a 256-byte record. The
calibration is in a different part of the flash and is not touched.

## Not yet built

- Capacitance ranges 5–6 (5 mF, 50 mF). The charge-slope arithmetic exists
  (`meas_cap_slope`), but where stock gets the charge count on range 5 is not
  recovered.
- Dual display.
- More than one recording session, and wrap-around (oldest page reused).
- Wiring SPEED to the AFE. It is recorded and saved; which HY3131 register it
  changes (AD1OSR, 0x22, is the guess) is shown by `capture-afe.py`, whose
  default plan now steps RATE S/M/F on DCV and ACV.
