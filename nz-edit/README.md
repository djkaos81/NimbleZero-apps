# Text Editor (nz-edit)

Text viewer and editor for [NimbleZero](https://github.com/djkaos81/NimbleZero) on the
M5Stack Cardputer Zero. Licence: GPL-2.0, like NimbleZero.

Version 0.2.0, 2026-11-28, for the development images of the next NimbleZero version
(package set `0.2`). **It has not run on a device yet** - see "What has been tested".
NimbleZero v0.1.0 keeps version 0.1.0 (package set `0.1.0`).

New in 0.2.0: the kit of the NimbleZero SDK and the system font. Text is Unicode and
drawn as it is (Chinese, Japanese, Korean, accents); one text size, the system font's (39
columns; the "Text size" option is gone); key symbols in the footers; a held key repeats
for moving and typing only.

## Install

    sudo dpkg -i nz-edit_0.2.0_arm64.deb

On the development images: Store > NimbleZero apps > Text Editor.

It appears in the launcher as **Text Editor**. NimbleCommander (0.2.0 and later) uses it for View (3)
and Edit (4) once it is installed. Remove with `sudo dpkg -r nz-edit`. The package needs
nothing but the C library.

    nz-edit                 choose a file (N: a new one), edit it
    nz-edit FILE            edit FILE; it is made on saving if it does not exist
    nz-edit --view FILE     read FILE
    nz-edit +LINE FILE      start at that line

## Reading (`--view`, or 3 in NimbleCommander)

| Key | Does |
|---|---|
| F / X | one row up / down |
| Z / C | one page up / down |
| T / B | top / bottom of the file |
| S, N | find, find next (capitals and small letters count as the same) |
| G | go to a line |
| E (or 4) | edit this file |
| A / D | sideways, when long lines are not folded |
| O | options |
| H | key overview |
| Esc, Backspace or Q | back |

A file that is not text is shown as bytes in hexadecimal. Of a file larger than 8M the
first 8M are shown, and it cannot be edited.

## Editing

Every letter is text here, so moving needs the real arrow keys (Fn + F X Z C) and the
commands are Ctrl+letter. **Esc opens a menu with all of them.**

| Key | Does |
|---|---|
| Fn+K / Fn+N | start / end of the line (Home / End) |
| Fn+L / Fn+M | page up / down |
| Fn+Backspace | delete to the right |
| Ctrl+S | save |
| Ctrl+Q | leave; asks if there are changes (Enter: save, D: don't) |
| Ctrl+F, Ctrl+G | find, find next |
| Ctrl+L | go to a line |
| Ctrl+B | start a selection: move, then Ctrl+C / Ctrl+X. Ctrl+B again drops it |
| Ctrl+A | select everything |
| Ctrl+C / Ctrl+X / Ctrl+V | copy / cut / paste. Without a selection: the whole line |
| Ctrl+Z / Ctrl+Y | undo / redo |
| Ctrl+O | options |
| Ctrl+H | key overview |

- The title shows the file name (with `*` while there are unsaved changes) and
  line:column.
- Copied text is also written to `$XDG_RUNTIME_DIR/nz-clipboard`; NimbleTerm can paste it.
- Saving writes a new file and puts it in place of the old one, so a power cut in the
  middle leaves the old file whole. Rights and owner are kept; a link stays a link.
- Kept as they are: DOS line ends, a byte order mark, and whether the last line ends with
  a line feed. Every character takes the cells the system font gives it; one the font does
  not have is shown as `?` but stays in the file unchanged. Only ASCII can be typed.
- A held key repeats for moving and for typing (letters, digits, Backspace, Delete); Enter,
  Tab, Esc and the Ctrl commands act once per press.
- If the system tells the editor to stop while there are changes (power switch, the
  launcher's Ctrl+Alt+Backspace), they are written to `FILE.unsaved` next to the file; the
  file itself is not touched.

Options: long lines (fold / scroll sideways), tab width (2 / 4 / 8), keep the indent on a
new line. Kept in `~/.config/nz-edit/config`.

## What has been tested, and what has not

Tested (2026-11-28, version 0.2.0), without a device:

- `tests/run-tests.sh`, 35 checks: typing, saving, leaving with and without saving, line
  ends and byte order mark kept, joining lines, undo and redo, cut / copy / paste, the
  selection, find, go to line, indent, folded long lines, the menu, a new file, rights and
  links kept, view mode, a file that is not text, options saved, changes kept when told to
  stop, a Japanese character deleted and stepped over whole. They pass for the desktop
  build under AddressSanitizer and UndefinedBehaviorSanitizer, and for **the arm64 program
  built with the Bootlin toolchain** under user-mode emulation (qemu-aarch64, glibc 2.41),
  in both cases without screen or keyboard (scripted keys, screenshots).
- The screens, with Japanese, Chinese and Korean text, were looked at as screenshots of
  the desktop simulator with the system font.

**Not tested anywhere:** the program on a Cardputer Zero. In particular: whether Ctrl+S,
Ctrl+Q, Ctrl+C and Ctrl+Z reach the editor (it switches the console to raw keys for that;
this code only runs on the device), the Fn and Sym layers while typing, Caps Lock, key
repeat (the simulator's scripted keys are single presses), speed with large files, being started from NimbleCommander and handing the screen back.

## Building

    make sim && NZUI_FONT=.../nz-8.nzf ./nz-edit-sim FILE   # desktop window, needs libsdl2-dev (letters and digits only)
    make check
    make                                     # Bootlin toolchain's bin/ in PATH, or CROSS_COMPILE=...
    make deb

Built with the Bootlin toolchain aarch64--glibc--bleeding-edge-2025.08-1 (gcc 15.1,
glibc 2.41), as package set 0.2; `nzui/` is the NimbleZero SDK's kit (commit 497e289),
unchanged. The simulator draws the system font with `NZUI_FONT=.../nz-8.nzf` (built by the
SDK's `fonts/build-system-font.sh`); without it only ASCII.

Test hooks, any build: `NZE_HEADLESS=1`, `NZE_KEYS="end,enter,text:hello,C-s,shot:/tmp/a.ppm"`,
`NZE_CONFIG_DIR` (see `nzui/nzui_app.h`).

## Not in this version

Replace, several files at once, colours for program code, word-wise folding (lines fold
at the column, also inside a word), typing characters that are not on the keyboard, a
smaller text size (proposed for the SDK as a second system font).
