# Developer guide

How to build, test and extend OpenOWON. For what it does, see
[`features.md`](features.md). For the hardware, see [`hardware.md`](hardware.md)
and the bench runbook, [`bench.md`](bench.md).

## How it was made

- **Stock's settings recovered by emulation.** No schematic and no
  working stock meter to probe: OWON's v2.1.2 firmware runs in an emulator
  and reports every front-end register and relay setting it would use for
  each range. Each one is then checked on the meter against reference parts.
- **The whole meter runs on a laptop.** A bit-level model of the front-end
  chip, the panel and the flash lets the real firmware be tested end to
  end, including power cuts at every flash write, before it goes on the
  meter.
- **Fast autoranging:** quick, low-resolution conversions find the range,
  then one full-resolution reading is taken there, jumping straight to
  the right range instead of stepping one at a time.
- **A 300 KB screen from 48 KB of RAM:** each frame is drawn in strips,
  and only the rows that changed are sent to the panel.
- **Volts and amps at once from one ADC:** power mode alternates the chip
  between two settings that need no relay to move, and corrects a leak
  found in the volts input.
- **Installed through OWON's own bootloader**, using the protocol the
  community worked out. The calibration area is never sent.

## The idea that makes this work

The application never touches hardware directly. Everything it needs from
the board goes through one struct, `platform_t` (`lib/app/platform.h`):
- the front-end and panel buses;
- the clock, keys, beeper and backlight;
- the serial port;
- the calibration record;
- two flash regions.

On the meter, `lib/hal/` fills it in with GD32 registers. On your computer,
`lib/sim/` fills it in with models: a bit-level HY3131 that speaks the real
SPI protocol, a panel decoder that rebuilds the screen from the 8080 bus
traffic, a NOR-flash model that can cut power at any write, a virtual clock,
and a key queue.

So the same code, unchanged, runs in three places:
- the unit tests;
- the simulator, which runs the whole meter, takes screenshots and runs
  scripted scenarios;
- the meter.

Almost all feature work happens and is proven on the host.

```
  lib/app      application: functions, ranging, math, screens, menus, recording, SCPI
     |
  platform_t   the only way out of the application
     |
  +--------------------------+------------------------------+
  lib/hal (meter)                     lib/sim (host)
  GD32 registers, gated by            HY3131 model, panel decoder,
  hal_pins.h                          flash model, virtual clock

  shared by both: lib/measure  lib/afe  lib/display  lib/ui  lib/store  lib/datalog  lib/scpi  lib/fmt  lib/math
```

| Library | What it does | Tested by |
| --- | --- | --- |
| `lib/measure` | every function's arithmetic, calibration record, filter, temperature, dB | `test_meas`, `test_temp` (against the stock image) |
| `lib/afe` | HY3131 driver | `test_afe` |
| `lib/display` | panel driver, 8-bit 8080 bus | `test_display` |
| `lib/ui` | framebuffer, fonts, themes, screens | `test_ui` |
| `lib/store` | power-safe settings records | `test_store` (power cut at every write) |
| `lib/datalog` | the 10,668-point log | `test_datalog` (power cut at every write) |
| `lib/scpi` | SCPI parser | `test_scpi` |
| `lib/fmt` | decimal printing without the C library's float printf | `test_fmt` (against `snprintf`) |
| `lib/math` | the square root and the exponential, without the C library's libm | `test_math` (against `sqrt` and `exp`) |
| `lib/app` | the application | `test_app` (end to end), `test_ranging` (timing) |
| `lib/hal` | GD32 board support, RTT console | on the meter |

## Setting up

You need:
- [PlatformIO](https://platformio.org) Core (`pip install platformio`), which
  fetches the ARM toolchain and the GD32 framework itself;
- Python 3;
- `make`;
- `pyserial`, but only for the bench scripts.

```sh
git clone <repo> && cd <repo>
# OWON's v2.1.2 image is already in firmware/ (firmware/README.md)
make setup      # checks the image, generates lib/ui/stock_fonts.h from it
make check      # should end with both target builds SUCCESS
```

`make` on its own lists every target.

## The everyday loop

| Command | What it runs | Time |
| --- | --- | --- |
| `make test` | all host unit tests (Unity, `pio test -e native`) | about 30 s |
| `pio test -e native -f test_app` | one suite | seconds |
| `make sim` | every scenario in `scenarios/`; screenshots in `build/sim-*.png` | seconds |
| `make screens` | `make sim`, then copies its shots to `docs/screens/`, and `scripts/readme-media.py` renders the hero shots, histograms and the two GIFs (the README's pictures). Run it when the UI changes | seconds |
| `make ui` | every screen in every theme, to `build/ui-*.png` | seconds |
| `make portable` | the on-meter layers built for Cortex-M4 with `-Werror` | seconds |
| `make check` | all of the above plus script tests and both firmware images | about a minute |

Run `make check` before every commit.

### Scenarios

A scenario is a script for the simulated meter, and each `expect` is a
check:

```
set dcv 0.0123          # the physical input: dcv acv dci aci ohm diode cap freq duty temp cj noise
set acrise 1000         # AC imperfections, 0 = ideal: acfloor (fraction of full scale), acrise (ms)
key V                   # front-panel keys: V I OHM CAP FREQ TEMP UP DOWN LEFT RIGHT RUNSTOP MATH RECORD UTILITY F1..F6
run 2000                # advance virtual time, ms
expect reading 12.300   # reading unit range func status sub key1..key6 menu reply
send MEAS?              # a line into the serial port
expect replynear 0.0123 1e-3
mark                    # start counting range changes ...
expect moves 0          # ... and check how many there were
shot build/sim-x.bmp    # save the panel
```

`./build/meter-sim scenarios/tour.sim` runs one scenario. The command exits
non-zero if any check fails.

## Adding a feature

A worked example: backlog item **B18, a diode beep threshold**. Today the
diode beep is fixed at 0.7 V (`sample()` in `lib/app/app.c`); stock lets you
set it, and an owner asked for it to be remembered. The same steps apply to
almost any feature.

### 1. Find it in the backlog

[`backlog.md`](backlog.md) gives each item its type (firmware, bench,
hardware mod), value, effort and priority. If the feature isn't there, add
it. When it's done, mark it done in the same commit.

### 2. State lives in `app_t`, defaults in one place

Add the field to `app_t` in `lib/app/app.h`, next to its neighbours:

```c
uint16_t  diode_threshold_mv;     /* beep at or below, default 700 */
```

Then give it its default in `prefs_defaults()` in `app.c`. That function is
the single source of defaults, and Load Defaults uses it too.

### 3. Behaviour

Change the logic where it lives. Here, one line in `sample()`:

```c
if (a->beeper && a->fn == MEAS_DIODE)
    want = s->value >= 0.0 && s->value * 1000.0 <= a->diode_threshold_mv;
```

Rules that keep the code portable:
- **No hardware access in `lib/app`.** If the feature needs something from
  the board, add a field to `platform_t`, give it a NULL-safe default, and
  implement it in `lib/hal` and `lib/sim`.
- **No floating-point surprises on the meter.** It has an FPU for floats;
  doubles are fine but slower.
- **Watch memory.** The chip has 48 KB of RAM, and `make fw-all` prints the
  RAM use; we are around 27 KB. Never hold a whole frame: draw through `fb_t`
  and let `app_render` band it.

### 4. Remember it across power cycles

Append it to the settings record in `lib/app/settings.c`. The record grows
by appending, and its fixed parts keep their positions:
1. Add the byte(s) at the end.
2. Raise the length in `settings_pack`.
3. In `settings_apply`, read them only `if (len >= N)` and validate them.

```c
b[27] = (uint8_t)(a->diode_threshold_mv / 10);          /* 10 mV steps */
...
if (len >= 28 && b[27] >= 10 && b[27] <= 300) a->diode_threshold_mv = b[27] * 10u;
```

An older, shorter record then still loads, and the new field keeps its
default. Saving is debounced and power-safe; you don't call anything.

The record lives in a **256 byte** store record (`SETTINGS_RECORD_SIZE`),
because it now carries the **functions' own settings** - the panel's
per-function slots, `app_t.pset[fn][slot]`, four int16 each, so a
function's own page settings survive a power cycle. The card is 144 bytes
(56 + 11 x 4 x 2) and bytes 144..239 are free for new shared settings:
append them after the shelves and gate the read on `if (len >= N)` as
above (issue #74). The store's records
come in 128, 256 or 512 bytes (`lib/store`), so this is a change of the
record size, not of the page: the settings pages are 2 KB each and hold
eight records.

**A record written before the shelves (0.2.5 and earlier) is a 128 byte
slot.** `app_init` reads the old layout first and carries it over; only the
new fields (the functions' own settings) start at their defaults.

The other way round, 0.2.5 and earlier can't read this record: their
128-byte scan does not find a 256-byte record, so they start from defaults.
0.2.6-rc1 can read its preferences: the 256-byte slot is the same, and the
older reader skips the shelves because the card is shorter than its shelf
gate.

**All of this only matters if the record is still there.** Every install
clears the settings, the log and the saved readings
([bootloader.md](bootloader.md), "What an update erases"). The calibration
is untouched.
[settings-record.md](settings-record.md) is the same ground in plain
language, for anyone who does not read the code.

**A record shorter than the current one is still applied**, field by field:
`settings_apply` reads a field only if the record is long enough, and the
missing ones keep their defaults. That is what lets the record grow again
later without a migration - a record one byte shorter is still the newest
one, and still wins. The test that checks it is
`test_the_newest_record_wins_even_when_it_is_short` in `test/test_settings`:
it puts an old 128 byte record *and* a short new-format record in flash, and
the newer one has to win.

### 5. Put it on the screen

For a preference, add a row to the settings table (`lib/app/uivalue.c`):
1. a `MI_` entry in the enum in `menu.h`, and the label in `menu_labels`;
2. a row in `uivalues[]` saying where the value lives (`off` - an offset
   into `app_t`), its range, how it prints (`fmt`) and how a press changes
   it (`mode`);
3. nothing else. The Utility menu, the per-function pages and SCPI all read
   that row, so a plain setting needs **no code at all** beyond the row.

A setting whose value needs real behaviour (the beeper's envelope, the
speed's own order, a read-only text from the board) keeps one hook
function, and one case in one switch - not a case in four.

Labels are UTF-8 in the anti-aliased label font: write units in their real
case ("min", "mA", "°C"; `docs/ui-development.md`). Changes made
there apply immediately through `app_apply_prefs`.

A setting that belongs to one function only - a per-function threshold, say
- goes in the settings record too (step 4 above) and in the function's own
page rows (`lib/app/panel.c`).

Putting it on the **menu** - the F5 **More** page, a row that is not a
setting, a function's own page, and the keys the engine already owns - is
step 5b just below.

### 5b. Put it on the menu (the panel framework)

F5 is **More** on every screen: it opens a *page* of rows drawn by one engine
(`lib/app/panel.c`). A row on the common page names a *setting* from the
settings table (`lib/app/uivalue.c`), so the usual feature needs no menu code
at all: the table row from step 5 **is** its menu entry. The design is
[ui-panel-framework.md](ui-panel-framework.md); the rules a row must keep are
[decisions.md](decisions.md).

**a. A setting on the common page.** Add a `panel_row_t` to `common_rows[]`
in `lib/app/panel.c`:

```c
{ NULL, NULL, PANEL_SETTING, MI_DIODE_THRESHOLD, 0, 0, 0, 0, 0 },
```

- `label` NULL takes the Utility menu's label (`menu_labels[]`, `menu.c`);
  a label of its own replaces it on the page.
- `need` is what the row needs of the board to mean anything:
  `PANEL_NEED_VOLTS` for the dBm reference (not drawn elsewhere, and the
  cursor steps over it), `PANEL_NEED_NONE` otherwise. `PANEL_NEED_AJACK` is
  the same idea at the page level (the current functions' own page).
- The rail holds five keys and **BACK** takes the last, so there are four
  rows and BACK. A long list of settings belongs on a full page
  (`default_pages[]`, `PANEL_VIEW_FULL`, up to `PANEL_MAXROWS` = 12 rows).

**b. A row that is not a setting.** `panel_row_t.kind`:

| kind | what it is | what it needs |
| --- | --- | --- |
| `PANEL_SETTING` | a setting from `uivalue.c` (`slot` = the `MI_` item) | nothing beyond the table row |
| `PANEL_CHOICE` | one of the row's `choices[]` (name + value) | the choice table |
| `PANEL_NUM` | min..max, a step per press | the row's `pset[fn]` slot |
| `PANEL_HOOK` | the meter's own state (the input jack) | three cases: `panel_hook_choices/value/set` |
| `PANEL_PAGE`, `PANEL_BACK`, `PANEL_EXIT`, `PANEL_INFO` | navigation, read-only | nothing |

`PANEL_CHOICE` and `PANEL_NUM` keep their value in the function's own slot
(`app.pset[a->fn][slot]`, `PANEL_NSLOT` = 4), which the settings record
carries; a `PANEL_HOOK` costs code, so prefer a setting.

**c. A list of choices.** A setting that prints a list (`UVF_NAMES`,
`UVF_THEME`, `UVF_OHM16`) gets its box from `uivalue_choices()`, which knows
only those formats - a setting whose value is printed another way has no
choices and no box until it is added there. The name of a choice is the
text the row's own value would show (`uivalue_text_of`), so there is no
second table of names. If the display order is not the value order (the
speed is shown HIGH..ULO), the row supplies `uivalue_choice_value()` /
`uivalue_choice_index()`; the stored value does not change.

**d. The keys are the engine's** - do not add a key handler for a row:

| Where | Key | Does |
| --- | --- | --- |
| Rail | F1..F5 | the row on that soft key, as its own key: a list opens its box, a row without one steps |
| Rail | UP / DOWN | the cursor, along the soft keys (empty and non-applicable rows skipped) |
| Rail | LEFT (Range) / RIGHT | the row under the cursor, as its own key |
| Full page | UP / DOWN (or F1/F2) | the cursor |
| Full page | RIGHT / F3 / LEFT (Range) | the row's own key; F4 steps down |
| Any | F5 | back a level, out at the first |
| Box | the key that opened it, UP / DOWN / RIGHT | cycle the choices |
| Box | LEFT (Range), F5 | take the choice (it is already the value) and close |
| Box | any other soft key | close it and do nothing else |

The box draws six choices at a time and scrolls (`ui_modal_first()`); the
engine hands it exactly that window, so never hand it a shortened list.

**e. A function's own page.** Add its rows and a `panel_page_t` to
`default_pages[]` with `owner` = the `MEAS_*` function and
`view = PANEL_VIEW_RAIL`; `panel_page_for()` finds it before falling back to
the common page. One row table can serve several functions - the current
functions' `current_rows[]` is DC and AC current both.

**f. Test it.**
- `test/test_panel/test_panel.c`: the engine's own tests drive the real keys
  (`app_key`); a test page goes in through the `panel_pages` pointer, so a
  new row kind or key rule is tested without the meter shipping a page for
  the test.
- `test/test_app/test_app.c`: the pages that ship, end to end - F5 opens
  the page, the key changes the setting, the value survives `reboot()`.
- `scenarios/*.sim`: every `expect` is a check, so a scenario step
  (`scenarios/panel-keys.sim`) is a test of the screen; `make sim` runs them.
- `test/test_ui/test_ui.c` holds the themes to their rule: the accent - the
  highlight - must stand clear of the theme's own text, so a new theme is
  tested, not eyeballed.
- `make size` and `make flash-budget` (`docs/flash-budget.md`).

### 6. Make it controllable remotely

A setting in the table is already in the SCPI registry: give the row a
`name` (the SCPI name) and add its menu item to `order[]` in
`lib/app/setreg.c`. That order is part of the wire format
(`SYST:SETT:LIST?`), so it is fixed there rather than taken from the
menu's order.

A **command** - something the meter does, not a setting - needs a handler
and one line to the `cmds[]` table in `lib/app/app_scpi.c`. Follow the
nearest existing command. `CONTinuity:THREshold` is the model here:

```c
{ "DIODe:THREshold", h_diode_thr },
```

Long form in capitals marks the short form (`DIOD:THRE`). Queries get the
same pattern with `?`. Reply in stock's formats where stock has the command;
document it in [`scpi.md`](scpi.md) either way.

### 7. Test it on the host

In `test/test_app/test_app.c`, the sim board gives you real end-to-end
tests:

```c
static void test_diode_threshold(void)
{
    app_key(&app, KEY_OHM); app_key(&app, KEY_OHM); app_key(&app, KEY_OHM);   /* diode */
    w->diode = 0.55;
    app.diode_threshold_mv = 500;
    sim_board_run(&app, 500);
    TEST_ASSERT_FALSE(sim_board_beeping());
    menu_goto(MI_DIODE_THRESHOLD);
    app_key(&app, KEY_RIGHT);                      /* 600 mV */
    sim_board_run(&app, 500);
    TEST_ASSERT_TRUE(sim_board_beeping());
}
```

Add it to `main()` with `RUN_TEST`.

**Also cover:**
- a reboot: the `reboot()` helper keeps flash and restarts the app;
- an old record without the field;
- the SCPI command.

**Then check the tests catch something.** Break the feature on purpose and
confirm a test fails. Several bugs in this project were found only that way.

If it changes what's on screen, add a step to a scenario with a `shot`, and
look at the picture.

### 8. Document it

| Where | What |
| --- | --- |
| [`features.md`](features.md) | how to use it |
| [`scpi.md`](scpi.md) | any new command |
| [`backlog.md`](backlog.md) | mark it done |
| [`app.md`](app.md) | design notes, if the reasoning isn't obvious |
| `README.md` | only if it belongs in the feature list or the comparison with stock |

### 9. Check and commit

Run `make check`, then commit with a message that says what changed and
why. Commits end with any `Co-Authored-By` lines that apply.

## Features that need the meter

Some work can't be finished on the host:
- the front end's per-range register values (`afe_configure`);
- the key matrix;
- power hold;
- anything timing-related.

The pattern:
1. **Build it on the host** against the model, behind a `platform_t` field.
2. **Write down what the bench must confirm**, as a backlog item and in
   `app.md` ("Assumptions the bench must confirm").
3. **On the meter, gate it.** `lib/hal/hal_pins.h` has a flag per
   subsystem, off until confirmed on the v3 board.
   - The `xdm1241` build drives no pins at all, which makes it the safe
     first flash.
   - `xdm1241-bench` drives what is confirmed.

Hardware rules, which the scripts enforce:
- Never write the chip without a verified backup.
- Nothing may erase at or above 0x0803D800, where the stock log,
  preferences and calibration live.
- Flash with `scripts/flash.sh`, never with `pio run -t upload`.

[`bench.md`](bench.md) is the runbook.

## The installer app

The app that installs OpenOWON on a meter is `scripts/openowon-installer.py`
(a Tk window over the scripts in `scripts/`). CI builds it for a release
(`.github/workflows/installer.yml`); to build it on your own machine:

```sh
make installer      # build/installer/dist: the app, a zip and its .sha256
```

It needs a Python with **Tk 8.6 or newer**. The app's window is blank on
Apple's old Tk 8.5, and the app says so and refuses to start; macOS's own
Python has no Tk at all. `brew install python-tk@3.13` or python.org's
installer both give you one.

What it does: builds the meter image (`pio run -e xdm1241-ui`), takes the
Link image from `build/link/` or from the latest release, and packs
everything with PyInstaller, exactly as CI does. The app then opens and
closes itself once (`--smoke`); the build fails if it does not, or if the
app is missing its image, esptool or its certificates.

| Option | |
| --- | --- |
| `--dry-run` | print the plan, build nothing |
| `--image PATH` | bundle that meter image instead of building one |
| `--link-image PATH` | bundle that Link image |
| `--no-link` | bundle no Link image, so the app has no **Flash Link** |
| `--python PATH` | the Python to build with |

The app is built for the machine it is built on: CI builds one per system,
and a build on your own machine is for that machine only.

## Releasing

Work lands on `main` through pull requests (CI runs `make check` on each).
Releases are tagged from `main`.

**A release candidate** is a GitHub pre-release, for testers who choose
it: set the version strings to `<version>-rcN` (step 1, no notes file
needed), `make check`, commit to `main`, then `gh release create
v<version>-rcN --prerelease --target main` with the notes (what changed,
what to check, how to install and go back) and the `.bin`, `.hex` and
`SHA256SUMS`. CI attaches the rest as for a release (step 4). No manifest:
pre-releases are never offered. Add the RC's section to
`docs/releases/next-rc-test.md`.

**A release**, the checklist:

1. **Version.** Set it in `lib/app/app.h` (`APP_VERSION`),
   `esp32/src/board.h` (`LINK_FW_VERSION`) and `scenarios/scpi.sim`, and
   write `docs/releases/<version>.md`; `scripts/test_versions.py` fails
   until all four agree. Its **Files** table (as in
   [`0.2.1.md`](releases/0.2.1.md)) ends with a row for the manifest:
   `` | `openowon-release.json` | what the installer app and the Link read to find this release (names, sizes, SHA-256) | ``.
2. **Check.** `make check`.
3. **Publish** the release with the notes as its body, and attach
   `OpenOWON-<version>-xdm1241.bin`, its `.hex` and `SHA256SUMS`.
4. **Wait for CI.** `.github/workflows/installer.yml` attaches the Link
   images, the holder's STL and the four installer apps (about 20
   minutes).
5. **The manifest, last**, once every file is attached:

   ```sh
   gh release download v<version> -R halucinatedhex/OpenOWON -D rel
   scripts/release-manifest.py rel --version <version>
   gh release upload v<version> -R halucinatedhex/OpenOWON rel/openowon-release.json
   ```

   It lists each file's name, size and SHA-256. Look over what it
   printed: six files, none left out that should be in. It refuses
   without a meter image, or if a file name has another version.

The manifest is how the installer app and the Link find updates: they
read `https://github.com/halucinatedhex/OpenOWON/releases/latest/download/openowon-release.json`,
compare its version with what's running, and offer what it lists. Until
step 5 is done the newest release has no manifest, so nothing is offered,
and a manifest attached before CI finishes would offer no apps. A
pre-release is never "latest", so release candidates aren't offered.
To try a candidate, generate its manifest the same way (`--version
0.2.2-rc1`), serve that directory from a computer, and point the client's
manifest URL at it (`http://` is allowed there); files are then fetched
from beside the manifest. The format and the version rules are in
`scripts/openowon_release.py`, which the installer imports.

## Conventions

- **Validate against something independent.** Recovered data and
  arithmetic are tested against the stock image or other owners' data,
  never only by inspection.
- **Don't ship unverified data.** A wrong table is worse than a missing one.
  When unsure, gate it off and say so.
- **Write down dead ends,** so they aren't retried.
- **Keep it honest in the docs.** Say what is proven on the meter and what
  only in the simulator.

## Where things are written up

[`docs/README.md`](README.md) indexes every document in three groups:
- **using** the firmware;
- **developing** it;
- **reference:** how the stock firmware and hardware were reverse-engineered.
