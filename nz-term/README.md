# NimbleTerm (nz-term)

Terminal for [NimbleZero](https://github.com/djkaos81/NimbleZero) on the M5Stack
Cardputer Zero. Licence: GPL-2.0, like NimbleZero.

Version 0.2.0, 2026-11-28, for the development images of the next NimbleZero version
(package set `0.2`). **It has not run on a device yet** - see "What has been tested".
NimbleZero v0.1.0 keeps version 0.1.0 (package set `0.1.0`).

New in 0.2.0: the kit of the NimbleZero SDK and the system font. Text is Unicode;
Chinese, Japanese and Korean are drawn (two columns each, as programs count them); one
text size, the system font's (40 columns); lines, corners, shades and braille dots are
drawn as shapes; a held key repeats for moving and typing only.

What it adds to the launcher's "Terminal" (the Linux text console):

- lines that scrolled off the top can be read again (the last 1500),
- the system font: Unicode text, including Chinese, Japanese and Korean,
- battery and clock in a title bar (it can be switched off for two more rows),
- paste of what was copied in Text Editor,
- 256 colours.

## Install

    sudo dpkg -i nz-term_0.2.0_arm64.deb

On the development images: Store > NimbleZero apps > NimbleTerm.

It appears in the launcher as **NimbleTerm**; the system's "Terminal" entry stays.
NimbleCommander (0.2.0 and later) opens it in the folder of the pane with T. Remove with
`sudo dpkg -r nz-term`. The package needs nothing but the C library.

    nz-term                       a login shell, in the home folder
    nz-term -d FOLDER             ... in FOLDER
    nz-term -e PROGRAM [ARGS]     PROGRAM instead of a shell; the terminal closes with it

## Using it

Every key goes to the program in the terminal. The terminal's own functions are in a menu:

| Key | Does |
|---|---|
| **Fn+H**, or Ctrl+Alt+H | menu: scroll back, paste, title bar, keys, close |
| Shift+Fn+L / Shift+Fn+M | scroll back / forward one page |
| while scrolled back | F / X one line, Z / C one page; any other key returns to the end |

The screen holds 40 columns and 19 rows (21 without the title bar): the cell of the system
font (8x8 today). With a larger system font there are fewer.

A held key repeats for moving (arrows, Home/End, PgUp/PgDn) and for typing (letters,
digits, Backspace, Delete); Enter, Tab, Esc and Ctrl/Alt combinations act once per press.

Keys of the Cardputer in a terminal: Fn + F X Z C are the arrow keys, Fn + K N L M are
Home, End, PgUp, PgDn, Fn + 1...0 are F1...F10, Fn+Backspace is Delete, the key at the top
left is `` ` `` and with Fn it is Esc. Ctrl, Alt and Tab are keys of their own.

Closing the terminal from the menu ends what runs in it (after asking). When the shell
ends (`exit`, Ctrl+D), the terminal closes.

Settings are kept in `~/.config/nz-term/config`.

## For programs

`TERM` is `xterm-256color` (or `xterm` if the system has no such entry); `NZ_TERM` is set
to the version. Understood: cursor movement and the scrolling region, insert and delete of
characters and lines, the second screen that full-screen programs use, colours (16, 256
and direct), bold (shown brighter), underline, reverse, line drawing (both the VT100 set
and Unicode), application cursor keys, bracketed paste, the cursor position report.
Not there: the mouse, blinking, italics, window titles (read and dropped).
Characters: whatever the system font has (Latin with accents, Greek, Cyrillic, symbols,
Chinese, Japanese, Korean); others are shown as `?`. Chinese, Japanese and Korean
characters and emoji take two columns, as programs count them (wcwidth); the font draws
them in one cell, centred. Box drawing (U+2500-257F), blocks and shades (U+2580-259F),
braille dots (U+2800-28FF), the VT100 line-drawing set and its scan lines are drawn as
shapes sized from the cell, because the system font has no such characters.

## What has been tested, and what has not

Tested (2026-11-28, version 0.2.0), without a device:

- `tests/run-tests.sh`, 17 checks with real programs running in the terminal: screen sizes
  as the program sees them, typing, the bytes sent for arrows, function keys, Ctrl and Alt
  combinations, the cursor position report, two columns for a Japanese character, paste,
  closing (the program gets a hang-up), scrolling back, switching the title bar off while a
  program runs, and nano editing and saving a file. They pass for the desktop build
  under AddressSanitizer and UndefinedBehaviorSanitizer, and for **the arm64 program built
  with the Bootlin toolchain** under user-mode emulation (qemu-aarch64, glibc 2.41).
- `ls --color`, htop, mc, dialog, nano and a test of colours, line drawing, shades,
  braille and Japanese text were run in the desktop simulator with the system font and
  looked at as screenshots.
- 3M of random bytes, 60000 random escape sequences and 200000 random box, braille,
  kana, CJK and combining characters mixed with insert/delete sequences: no error under the
  sanitizers.

**Not tested anywhere:** the program on a Cardputer Zero. In particular:

- whether **Fn+H** arrives as the key code the vendor's key table says (KEY_HELP). If it
  does not, Ctrl+Alt+H opens the menu;
- that Ctrl+C, Ctrl+Z and Ctrl+S only reach the program in the terminal (the terminal
  switches the console underneath to raw keys; this code only runs on the device);
- the Sym layer and Caps Lock; how lines and shades look on the real panel;
- key repeat (the simulator's scripted keys are single presses);
- battery use next to the text console.

## Building

    make sim && NZUI_FONT=.../nz-8.nzf ./nz-term-sim   # desktop window, needs libsdl2-dev (letters and digits only)
    make check
    make                                     # Bootlin toolchain's bin/ in PATH, or CROSS_COMPILE=...
    make deb

Built with the Bootlin toolchain aarch64--glibc--bleeding-edge-2025.08-1 (gcc 15.1,
glibc 2.41), as package set 0.2; `nzui/` is the NimbleZero SDK's kit (commit 497e289),
unchanged. The simulator draws the system font with `NZUI_FONT=.../nz-8.nzf` (built by the
SDK's `fonts/build-system-font.sh`); without it only ASCII.

Test hooks, any build: `NZT_HEADLESS=1`, `NZT_KEYS="wait:300,text:ls,enter,wait:300,shot:/tmp/a.ppm"`,
`NZT_CONFIG_DIR` (see `nzui/nzui_app.h`).

## Not in this version

Copying text out of the terminal, several terminals at once, searching the scrollback,
smaller text sizes (the system font has one size; a smaller font is proposed for the SDK).
