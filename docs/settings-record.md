# The settings record, in plain terms

*What the meter remembers, where it keeps it, and why it got bigger.*

This is the explanation for someone who knows the meter's screens but not
the code. It answers three questions:

1. What is a "settings record"?
2. What is different now that it grew from 56 to 144 bytes?
3. What does that mean for the dozen new features on the list?

## 1. What a settings record is

The meter has three kinds of memory, and they live in three different
places in the chip's flash:

| What it remembers | Where | Size |
| --- | --- | --- |
| Your settings: the function you were on, the backlight, the theme, the beep | the **settings record** | one blob, 144 bytes |
| Your recorded readings (the data log) | its own pages | 10,668 points |
| The factory calibration (the accuracy) | a page we never touch | 1,392 bytes |

The **settings record** is the meter's memory of *your* preferences. Think
of it as a small note card. It holds one number per thing you can change:
the function you were measuring, the range you were on, how bright the
backlight is, which theme, how fast the meter reads, how it beeps, how
often it records, and so on.

Two things about it matter more than they look:

**It is written whole, every time.** The meter does not reach in and change
one byte. When you change something, it writes out a **complete new copy**
of the note card, and the newest copy is the one that counts. The old
copies stay where they are until the flash page they are on is full, and
then that page is erased and reused. This is how a power cut in the middle
of a save cannot leave you with half a note card: a copy that was not
finished carries a checksum that does not match, so it is thrown away and
the previous complete copy is used instead.

**It is not the calibration.** The calibration lives at a different address
(0x0803F800) and this firmware never writes there. That is deliberate and
absolute: overwriting the calibration would cost the meter its accuracy and
cannot be undone. So a settings problem can cost you your preferences; it
can never cost you your accuracy.

### Where it sits

```
0x08002800 +-------------------+
            |  the firmware    |   <- this is what "flash size" means
0x08030000 +-------------------+
            |  your recorded   |
            |  data            |
0x0803B800 +-------------------+
            |  YOUR SETTINGS   |   <- the note card lives here
0x0803C800 +-------------------+
            |  saved readings  |
0x0803D800 +-------------------+
            |  stock's records |   <- NEVER written. The factory
            |  and the factory |      calibration is at 0x0803F800,
0x08040000 +-------------------+      at the very top of this block.
```

The settings area is **4 KB of flash that was reserved from the start** -
two 2 KB pages. Nothing about the record growing has used up any of it;
the pages were already there, empty, waiting. This is worth being clear
about, because "the record got 88 bytes bigger" sounds like it should
have cost something. **It cost nothing.** The record is data the meter
writes at runtime; the flash *size* that the project's budget watches is
the firmware in the top block, and that is a different thing entirely.

## 2. What was different before

### The old record: 56 bytes, one value for the whole meter

Before this work, the note card was **56 bytes**, and it held one value for
each setting - **one value for the entire meter**, no matter which screen
you were on.

Concretely, from the old card:

| Byte | What it held |
| --- | --- |
| 0 | which function you were on |
| 1-11 | the range for each of the 11 functions |
| 12 | auto-ranging on or off |
| 13 | frequency shown as period or as Hz |
| 14 | which dB reference impedance |
| 15-16 | the continuity beep threshold, in ohms |
| 17 | the beeper on or off |
| 18 | the backlight brightness, % |
| 19 | the theme |
| 20 | the reading speed |
| 21 | C / F / K |
| 22-55 | the rest: dim timeout, baud rate, graph span, recording interval and mode, diode beep threshold, bar graph, beep pitch / volume / style / attack / release / glide, key click length, PT100 lead resistance, cold-junction offset, what to do when the recording fills, the SCPI terminal mode, the beep pattern, the battery gauge, Wi-Fi, the click volume, the F5 shortcut, fixed-width digits, auto power-off, power off on an empty cell, the serial number shown, HI-RES, and the dB reference |

So the old card had **one** backlight setting, **one** beep pitch, **one**
continuity threshold, **one** dB reference - for all eleven functions at
once.

There was exactly one exception, and it is worth knowing because it is
easy to confuse with the new thing. **The range was already per-function**
(bytes 1-11, one per function). So "volts is on the 20 V range, amps is on
the 500 mA range" already worked. What the old card could *not* do was
give a function a **setting** of its own.

### The new record: 144 bytes, and a shelf for each function

The new card is **144 bytes**, in two parts (with room left over):

| Part | Bytes | What |
| --- | --- | --- |
| The old preferences | 0-55 | **byte for byte unchanged** - the same 56 values in the same places |
| The per-function shelves | 56-143 | 88 bytes = **11 functions x 4 shelves x 2 bytes** |
| Free for the next settings | 144-239 | 96 bytes, appended after the shelves |

Each of the 11 functions gets **4 shelves**. Each shelf holds one signed
16-bit number (-32,768 to 32,767). That is the whole mechanism: a function
has somewhere to put four numbers of its own. The shelves were eight per
function in the first version (176 bytes); they were halved on 2026-12-29 so
the card has room for shared settings too - the next feature appends its
bytes after the shelves (issue #74).

Nothing about the old 56 bytes moved, which is why an older card can still
be read - see section 4.

### What a shelf is *for*

The new menu system (the panel framework) draws every menu as a **list of
rows**. A row is one line: a name and a value. There are three kinds that
matter here:

| Kind of row | Whose value is it? |
| --- | --- |
| **A setting** (BACKLIGHT, THEME, the dB reference...) | **Yours, shared by the whole meter** - one value, exactly as before |
| **A shelf** (a number or a list of choices, belonging to a function) | **The function's own** - DC volts has one, capacitance has another, and they do not interfere |
| **A hook** (the meter's own state: which jack, which range) | The meter's, read-only or one step at a time |

So a row of the second kind costs **nothing but a line in a table**: the
menu engine already knows how to read a number out of a shelf, write a new
one back, and show it. Adding a new per-function setting is adding a line
to a list - no new code, no new byte in the card, nothing to remember to do
later.

### What that looks like on the device

You already know the old behaviour. Change the backlight on the volts
screen and the capacitance screen changes with it. Change the beep pitch
and the ohm screen beeps differently too. That is the "one value for the
whole meter" rule, and it is unchanged: those rows are still shared.

The new thing is that a row can now belong to a function. On the volts
screen you could have a **threshold row** that says "beep above 4.5 V", and
on the capacitance screen the same row could say "beep above 2.0 nF" - and
each screen would remember its own number across a power cycle, because
each has its own shelf.

That is exactly what the new features want. From the upstream list
(issues 58-72):

| Feature | What it wants | What the new card gives it |
| --- | --- | --- |
| A chime when the reading settles | a switch and a tolerance | a shelf for the switch, a shelf for the tolerance |
| A different tone for a negative reading | a switch | a shelf |
| A live circuit warning | a switch | a shelf |
| Component binning (target, tolerance) | two numbers | two shelves |
| Peak detect | a mode and a time | a shelf for the time |
| A configurable filter | a kind, a window, a sample count | three shelves |
| Your own scaling and unit | a multiplier, an offset, a unit | two shelves and a choice row |

Eleven functions times four shelves is **44 shelves** available. The list
above wants perhaps twelve. There is room, and the room is already paid
for - and the 96 bytes after the shelves are free for settings shared by
the whole meter, which is where the alarm's thresholds go.

## 3. What it cost

Being honest about the three real costs:

**No flash.** The record lives in flash that was already reserved, and it
grew inside it. The firmware image - the thing the project's size budget
watches - was not affected by the record growing at all.

**Twice as often page erases.** The card is written whole, so a bigger card
means fewer copies fit on a page. The old 56-byte card went into 128-byte
slots, 16 to a page; the new 144-byte card goes into 256-byte slots, 8 to a
page. When a page fills it is erased. Measured over 20 saves: **one page
erase with the old layout, two with the new.** Flash pages have a finite
number of erase cycles in them, so this is real, and it is the price of
the bigger card. It is not alarming in practice - saves are held back
until you have stopped changing things for three seconds, so a page erase
takes a session's worth of changes, not one - but it is a genuine trade,
not a free lunch.

**204 bytes of RAM.** The meter's RAM use went from 34,096 to 34,300 bytes,
out of 48 KB. Two things grew: the shelves are 88 bytes (11 x 4 x 2), and
the working copy of the card in memory is 240 bytes instead of 112. Some of
that came back, because the framework dropped the old F5-shortcut setting
and the save-key flag. RAM is the tighter resource here, and it is worth
knowing that this feature spent some of it.

## 4. Getting the settings across

**Every install clears your settings and recordings**, whichever version you
install ([install.md](install.md)): OWON's bootloader erases the area they
are in before it writes the new firmware ([bootloader.md](bootloader.md),
"What an update erases"). The calibration is untouched. The rest of this
section is what the code does with a card from another version, if one is
still there.

**An older card, read by this firmware: its settings are used.**
The boot reads the old layout first, then the new one, and applies each
field it finds. The 56 preference bytes are in the same places in both, so
your backlight, theme, beep and the rest are read straight across. The
shelves are new, so they start at their defaults - a feature that uses
them will fill them in as you use it.

**This card, read by an older firmware:** the firmware before the
shelves (0.2.5 and earlier) looks for a note card in 128-byte slots and does
not find one there, so it starts from defaults. (Verified by a test that
reads a new-format card with the old layout and gets nothing.) The 0.2.6-rc1
firmware with the eight-shelf card can read the preferences: it uses the
same 256-byte slots and reads the same 56 preference bytes, and only the
shelves (empty) differ.

**The card can grow again.** The version number stayed at 1; what tells the
layouts apart is the card's *length*, and every field is checked for length
before it is read. So a card one field longer simply adds a field, and a
card one field shorter still wins and leaves the missing fields at their
defaults. The next feature that needs a new preference does not need a
migration.

### The ceiling

The store's biggest slot is 512 bytes, which holds a 496-byte payload. So
the shelves could grow from 4 per function to **20 per function** before
anything has to change shape - and even then it is only a matter of moving
to a 512-byte slot.

There is one wrinkle to know about if that day comes: a bigger slot does
not see a smaller card's records, except by luck. A card written in
256-byte slots is invisible to a scan looking for 512-byte slots unless it
happens to land on a 512-byte boundary. The same wrinkle is already
handled for the 128-byte layout - that is exactly why the boot reads the
old layout first, so the newer card always wins - so the fix is known and
the pattern is in place.

## 5. The short version

- A settings record is one small note card in flash holding everything you
  have changed. It is rewritten whole each time, so a power cut cannot
  corrupt it.
- It grew from 56 to 144 bytes because the meter now has eleven functions
  and each needs somewhere to keep settings of its own. The old 56 bytes
  did not move; 88 new bytes were added on top, and 96 bytes are still free
  for settings shared by the whole meter.
- The old card gave **one** value per setting for the whole meter. The new
  card keeps that, and adds four shelves per function for settings that
  belong to one screen only.
- It cost no flash space (the pages were reserved already), 204 bytes of
  RAM, and one extra page erase every twenty saves.
- Every install clears your settings and recordings, so download any
  recordings you want to keep first. The calibration is untouched.
- The dozen new features are the reason: a feature that wants a threshold,
  a tolerance or a mode is now a line in a table rather than a new byte, a
  new field and new code - and the space for its numbers is already there.

## Where the details are

| File | What |
| --- | --- |
| `lib/app/settings.h` | the sizes: 144 bytes, a 256-byte slot, 96 bytes free |
| `lib/app/settings.c` | the layout, byte by byte, and the pack/unpack |
| `lib/app/app.c` | the boot: the old layout first, then the new one |
| `lib/store/store.c` | how a card is written, checksummed and found |
| `docs/ui-panel-framework.md` | the menu system the shelves serve |
| `test/test_settings/` | the tests for all of the above |
