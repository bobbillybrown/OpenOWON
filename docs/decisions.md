# Decision record

Decisions worth keeping, with the reason. One entry each: what was decided,
why, and what it costs. The code is the truth; this is the why.

## 2026-12-29: four shelves a function, so the settings record has room

**Decision.** Each function's own settings array is four int16 slots, not
eight (`PANEL_NSLOT` = 4 in `lib/app/panel.h`). The settings record is 144
bytes (56 preferences + 11 x 4 x 2 shelves), still in a 256-byte store
record, still version 1. Bytes 144..239 (96 bytes) are free for the next
shared settings: append them after the shelves and read them only when the
record is long enough. This is the first step on issue #74.

**Why.** The eight shelves a function were 176 of the record's 240 payload
bytes and no shipped row uses any of them; only 8 bytes were left for a new
shared setting, and the threshold alarm needs about 48. Halving the shelves
keeps 44 shelves, more than the planned per-function features ask for, and
leaves 96 bytes for shared settings. Growing the store record to 512 bytes
was rejected for now: a 512-byte scan does not see 256-byte records, so
every meter's existing preferences would need a migration and the boot would
carry a third layout. Shrinking the card in place needs neither: an older
232-byte record still loads, and the previous 0.2.6-rc1 firmware can still
read this card's 56 preference bytes (its shelf read is gated on a length
this card does not reach). An install clears the card, though (`install.md`).

**Cost.** A function has four own numbers rather than eight (88 bytes less
RAM). An older 232-byte card's bytes 56..143 are read as the new shelves and
are zero in every field build; its bytes past 144 are ignored.

## 2026-12-28: the panel framework's keys, after the first hands-on run

Six defects came out of using the meter on `feature/experimental-table-system`
(the panel framework branch): the modal's keys, the Range key, the themes'
highlight, the dBm reference's box and the speed's order. All six were
defects in code that had never shipped - the framework was new on the branch
- so the write-ups of them are gone and what survives is the decisions
below. The framework's own description is
[ui-panel-framework.md](ui-panel-framework.md); the code is in
`lib/app/panel.c`, `lib/app/uivalue.c` and `lib/ui/ui.c`.

### A modal belongs to the key that opened it

**Decision.** The key that opened the modal cycles its choices. Any other
soft key closes the modal and does nothing else, the way F5 does. The arrows
(UP/DOWN) cycle the choices: they are the modal's cursor.

**Why.** The modal remembered the key that opened it (`app_t.panel_owner`)
and never read it, so F1..F4 all cycled whatever modal was open. A modal
that belongs to one key is the only way the user can tell which key will
change the value under the cursor.

**Cost.** One comparison in the picker's key branch (`panel_key()`).

### The Range key is the row's own key

**Decision.** The Range key (LEFT; this meter has no separate Left and
Right key) acts on the row under the cursor exactly as that row's own key
would: it opens the row's box, or steps a row that has no list, and it
carries out BACK. With a modal open it closes it. In a full page F4 still
steps down.

**Why.** It was a stepper - "the row under the cursor, one step down" -
which meant it never opened a row's box and never carried out BACK. There is
no other key on this meter that could do the row's own job.

**Cost.** The row's own action is one function now (`row_activate()`), and
the arrows in a rail are the cursor.

### A choice's number is not the setting's value

**Decision.** A row says which value a choice stands for, and which choice
a value is (`uivalue_choice_value()`, `uivalue_choice_index()`). The picker
never assumes that the value is the index.

**Why.** The picker indexed the choices with the value, so a list could only
be shown in value order. The speed's list is shown **HIGH, MID, LOW, VLO,
ULO**, which is not the value order (the values run LOW, MID, HIGH, VLO,
ULO). The stored value and the settings record do not change.

**Cost.** Two small functions in `lib/app/uivalue.c`.

**SCPI keeps the value order.** The option list SCPI prints for SPEED is the
value order, not the display order: a script reads that list to set values,
and the values are what it sets.

### A row says what it needs of the board

**Decision.** A row can need something of the board to mean anything
(`PANEL_NEED_VOLTS`, `PANEL_NEED_AJACK`). A row that does not apply is not
drawn, and the cursor steps over it, as it steps over an empty row.

**Why.** The dBm reference is the volts' business - the dBm maths is volts
only - but it was on the common page of every screen. On the other screens
its key is blank and BACK keeps its own.

**Cost.** One byte in the row descriptor.

### The theme's accent is the highlight

**Decision.** The current item - the selected row of a menu, the chosen
choice in a modal, the soft key under the cursor in a rail - is drawn in
`theme_t.accent`. Every theme's accent must stand clear of that theme's own
text. The five themes where it was the same colour as the soft key labels
or the chrome text (dark, amber, synthwave, studio, phosphor) have a new
accent; stock, paper and bench keep theirs.

**Why.** The theme had no colour of its own for the current item, so it
borrowed the accent - the units' and the values' colour - and in five themes
that was one of the ordinary texts, so the current item did not stand out.

**Cost.** No flash. The consequence is that in those five themes the units
and the values are recoloured with it: the accent is one colour, and it is
the current item's.

### A row whose list is a table of numbers has a box of its own

**Decision.** A row whose list is a table of numbers (`UVF_OHM16`) has
choices like the others: the count is the table's length, and the name of a
choice is the text the row's own value shows ("600 Ω"). There is no second
table of names to keep.

**Why.** The dBm reference had seventeen impedances and no modal at all,
because `uivalue_choices()` only knew the two list formats it was written
for.

**Cost.** A case in `uivalue_choices()`.

### The box is given exactly the window it draws

**Decision.** The modal draws six choices at once and scrolls a longer list
so the choice under the cursor is always in it. The rule is one function
(`ui_modal_first()`), used by the box itself and by the panel when it builds
the names; the panel hands the box exactly the window the box will draw.

**Why.** The panel used to hand the box the first `PANEL_MAXROWS` (twelve)
names and the full count, so a list longer than twelve stopped at the end of
what it was given: the dBm reference's 800 to 8000 ohms cycled round and
showed on the soft key, but were never drawn in the box. Found on the meter
on 2026-12-29, in the first run of the fixed build. Handing over a window
instead of a truncated list means no length can be cut short, and the two
places cannot drift apart.

**Cost.** Six name buffers on the stack instead of twelve, and one small
function.

## The rule of thumb behind them

The app reaches the panel only through `panel_key()`, and every one of
these decisions is a rule about *what a key means* rather than a new key or
a new screen. The same key means the same thing everywhere, and a key that
does not belong to what is on screen closes it rather than changing it.