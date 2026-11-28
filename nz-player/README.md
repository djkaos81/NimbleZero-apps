# nz-player

Movie and IPTV player for [NimbleZero](https://github.com/djkaos81/NimbleZero) on the
M5Stack Cardputer Zero (320x170 screen). It uses the FFmpeg libraries that are already in
the regular NimbleZero image. Licence: GPL-2.0, like NimbleZero.

Version 0.3.10, 2026-11-27, for the development images of the next NimbleZero version
(package set `0.2`). Tried on one Cardputer Zero step by step - see "What has been tested"
for how far that goes. For NimbleZero v0.1.0 the package is still 0.1.1.

## Install

**Development images of the next version** (image dev10 and later, package set `0.2`):
Store > NimbleZero apps > Media Player. The Store first downloads what the player needs
(ffmpeg and its libraries, and the DejaVu fonts for subtitles). For sound through a sound
service install PipeWire or PulseAudio from the Store's Dependencies as well; without one
the player uses the sound card directly.

It appears in the launcher as **Media Player**. GPU decoding needs more GPU memory than
the development images set: with `gpu_mem=32` the firmware cannot create the decoder and
the player decodes in software. `gpu_mem=64` is enough (owner's report, 2026-11-25, with a 1080p video at 60
pictures a second); the tests before that were made with 128. The line is in `config.txt` of the running system
slot's start partition (partition 2 or 3 of the card), not on `NZBOOT`, and a system
update puts the image's value back.

**NimbleZero v0.1.0** (version 0.1.1: no GPU decoding, no subtitles). On the device
(Terminal app or SSH), with Wi-Fi connected:

    wget https://github.com/djkaos81/NimbleZero-apps/raw/packages/0.1.0/nz-player_0.1.1_arm64.deb
    sudo dpkg -i nz-player_0.1.1_arm64.deb

Remove with `sudo dpkg -r nz-player`.

Copy movies and channel lists to the device, for example
`scp film.mp4 channels.m3u zero@<device>:` (that is `/home/zero`, on the data partition,
where the player starts).

## Using it

The player opens with three tabs; **Tab** goes to the next (Shift+Tab: the one before).

- **Browse** - folders, every file the player plays (video and sound), and `.m3u` /
  `.m3u8` lists, in name order: sorting your media is up to you. Enter plays a file (N / P:
  the next / previous file of the folder); **Space** adds it to the queue (on a folder:
  every playable file in it and in its sub-folders; on a list: its entries). Enter on a
  list asks: **Enter** view its entries, **P** play it (it replaces the queue), **A** add
  it to the queue.
- **Stream** - the lists in `~/streams` (`/home/<user>/streams`). Enter opens one: its
  groups (if it has `group-title`s), then its entries. Enter plays an entry, Space adds
  it (or a whole group) to the queue.
- **Playlist** - the queue (its length is shown on the tab). Enter plays from the selected
  entry to the end; the next entry follows when one ends or cannot be played. **D** removes
  an entry, **Shift+D** empties the queue, **Shift+F / Shift+X** move an entry up / down,
  **S** saves the queue as `~/playlists/<name>.m3u`. The queue is kept between runs
  (`~/.config/nz-player/queue.m3u`).

Every new sound stream begins with a quarter second of silence (since 0.5.2): the sound
chain of the Cardputer lost the first moment of a stream, which cut off the first note.

**Now Playing.** Sound without a picture (music files, internet radio) shows the Now Playing
screen. A song starts in the view set in Options > Audio > Now Playing view (Cover unless
changed); **V** goes through the views for that song:

- **Cover**: the cover art at the left, the title, artist, album, year, track number and
  format beside it; without cover art, the same titles across the screen. Under the titles,
  the small visualizer chosen in Options > Audio > Cover view visualizer (Voices unless
  changed; Off, Spectrum, Oscilloscope, VU meters, Voices, Pattern). Voices and Pattern
  show only for music that has them; other sound files get the spectrum there.
- **Spectrum** (bars from 40 Hz to 16 kHz on a logarithmic scale, levels in dB, with peaks
  that fall back slowly), **Oscilloscope** (the wave, held still at a rising zero crossing),
  **VU meters** (level and peak of each channel, -48 to 0 dB; yellow from -6, red from
  -1 dB), each under two lines of titles.
- **Voices** (since 0.5.6; tracker, console and C64 music): a meter for each voice of the
  chip, or each channel of a tracker module, with its name ("Square 1", "Triangle", "FM 3",
  "DSP 5", "Ch 12"); columns instead of rows when there are too many for the screen.
- **Pattern** (since 0.5.6; tracker modules): the pattern playing, the row being heard in
  the middle, nine channels at a time (with the instrument numbers when the module has five
  channels or fewer); the channel numbers light up while a channel sounds.

V skips Voices and Pattern for music that has none. **Muting voices**: while voices are on
the screen (the Voices or Pattern view, or the voice meters under the titles), **1 - 9**
mute and unmute a voice, **Shift+1 - 9** play it alone (the same again: all voices on), and
**G** moves the digit keys to the next nine voices of a module with more. The change is
heard after about half a second (the music computed ahead). Where the voices are not on the
screen, the digits jump to 10 - 90 % as before.

Where the levels come from: libopenmpt for tracker channels; for NSF, NSFE, GBS, AY, HES,
KSS and SAP a second copy of the emulator that renders each voice apart (libgme's
multi-channel mode; these chips cost little); for SPC, VGM and GYM the chips' own state
(`gme_voice_levels`, NimbleZero's patch of libgme, nz-lib-libgme 0.2.4: with an older
libgme these show their voices without levels); for SID tunes an estimate from each
voice's gate and ADSR registers (the chip does not tell its envelopes).

Cover art is, in this order: a JPEG or PNG with the file's own name (`Song.mp3` ->
`Song.jpg` / `Song.png`), the picture inside the file, an image of the folder (`cover`,
`folder`, `front`, `album` .jpg/.jpeg/.png, any case). The visualizers follow the sound
being heard (what was written to the sound output minus what it still holds), at about 30
pictures a second, and nothing is drawn while the screen is off. The title bar shows the
position in the queue or folder ("3/12").

**Music goes on in the lists** (since 0.5.5). Esc in Now Playing goes back to the lists and
**Tab** to the Playlist tab while the music plays on; the queue (or the folder) moves on
there too, and Options can be opened without stopping it. The title bar of the lists says
"Playing 01:23" (or "Paused"); **N** goes back to Now Playing, and so does Enter on the entry
playing in the Playlist. **Backspace** in Now Playing stops the music. Videos stop when their
screen is left; a video that comes next in the queue while the lists are shown waits, paused,
until N shows it.

**Tracker, console and C64 music** (since 0.5.0). Browse shows these files beside the
others, and they play, queue, seek and visualize like any sound file:

| Kind | Formats | Library |
|---|---|---|
| Tracker modules | MOD, XM, IT, S3M, MPTM, MED, OKT, 669, ULT, UMX and about 40 more | libopenmpt 0.7.13 |
| Game consoles | NSF, NSFE (NES), SPC (SNES), VGM, VGZ, GYM (Sega and others), GBS (Game Boy), HES (PC Engine), KSS (MSX), AY (ZX Spectrum), SAP (Atari) | libgme 0.6.5 |
| Commodore 64 | SID (PSID, RSID) | libsidplayfp 2.16.1 (reSID) |
| PlayStation 1 and 2, Nintendo DS, Game Boy Advance, Nintendo 64 | PSF, PSF2, 2SF, GSF, USF and their mini files (`.minipsf` with `.psflib` and so on) | nz-lib-xsf 1.0.0 (`../nz-lib-xsf`) |

The music is computed while it plays (48 kHz stereo). A file with several songs (an NSF
holds a whole game's music, a SID often has sub-tunes) plays them one after another; **N**
and **P** go to the next and previous song of the file before moving on to the next file,
and Now Playing shows "Track 3 of 12". Music that would repeat forever gets a length: the
one the file gives, else two loops or 2:30 for console music (libgme) and xSF, 3:00 for SID,
and fades out at the end. A PSF or 2SF that follows another of the same kind in the queue
starts after a short pause (their emulators exist once per program). PSF2 support is the Audio Overload
engine's: some sets do not run in it (Final Fantasy X's does not); such a file is refused
with "The emulated sound program stopped" instead of playing silence. SID lengths come from the High Voltage SID Collection's
`Songlengths.md5` if it is found (`~/.config/nz-player/`, or beside the tune or in a folder
above it, as in an unpacked HVSC). Seeking in a SID tune works by playing it through
silently and can take a moment. The pattern view for modules and the voice view for chip
music are planned.

Streams can be queued too. A live stream from the queue plays until you move on (N, or Z / C)
or until the time set in "Queued streams move on" has passed; when it ends or fails (after
the reconnect attempts), the queue goes on. On a live stream played from a list or the
queue, **Z / C** change channel (previous / next entry); on a file they seek.

| Where | Key | Does |
|---|---|---|
| Lists | F / X (or Up / Down) | move |
| | Z / C (or Left / Right) | page up / down |
| | Enter | open / play |
| | Space | add to the queue |
| | Backspace | folder above |
| | Tab | next tab |
| Playlist | D, Shift+D | remove the entry, empty the queue |
| | Shift+F / Shift+X | move the entry up / down |
| | S | save the queue as an .m3u |
| | O | options |
| | H | key overview |
| | R | read the folder again |
| | Esc twice, or Q | leave the player |
| Playing | Z / C (or Left / Right) | seek back / forward (files; step in Options); live stream from a list: previous / next channel |
| | F / X (or Up / Down) | volume |
| | Space | pause |
| | Esc, Q | back to the list (music goes on; a video stops) |
| | Backspace | stop, back to the list |
| | Tab | music: to the Playlist tab (it goes on) |
| | A | picture shape: fit, fill, stretch |
| | N / P | next / previous channel or file |
| | T | next sound track (shows its language) |
| | S | next subtitle track, then off |
| | M | mute |
| | V | Now Playing: cover art, spectrum, oscilloscope, VU meters, voices, pattern |
| | J / K | sound 25 ms earlier / later against the picture |
| | 1 - 9 | jump to 10 % - 90 %; 0: start. With voices on the screen: mute / unmute voice 1 - 9 |
| | Shift+1 - 9 | with voices on the screen: that voice alone, again: all voices |
| | G | with voices on the screen: the digits reach the next nine voices |
| | I | technical overlay (see below) |
| | Enter | keep the bar at the bottom on screen / hide it |
| | O | options (playback pauses meanwhile) |

F, X, Z and C carry the arrow legends on the Cardputer keyboard and work without Fn, as in
the NimbleZero launcher. Since 0.3.11 a list stops at its first and last entry (it used to
wrap around), as everywhere in NimbleZero.

The screens follow the NimbleZero style guide (`STYLE.md` of the
[NimbleZero SDK](https://github.com/djkaos81/NimbleZero-SDK)) and are drawn with its kit
(`nzui/nzui_kit.h`): title bar with Bluetooth, Wi-Fi, battery and clock; the tabs in a
row under it; the help for the selected setting above the footer; key
symbols in the footers; UTF-8 text in the system font.

### Options

Options has three tabs: **General** (Seek step, Stream buffer, Reconnect live streams, Queued
streams move on, Screen off while playing, Gapless playback, Technical overlay), **Audio**
(Volume, Sound timing, Resume music, Now Playing view, Cover view visualizer) and **Video**
(Resume videos, GPU decoding, Decoding, Scaling filter, Picture shape, Subtitles at start,
Subtitle size). Tab goes to the next.

| Option | Values | Meaning |
|---|---|---|
| Queued streams move on | **Off**, 15, 30, 60, 120 min | A live stream played from the queue gives way to the next entry after this time. |
| Gapless playback | **On**, Off | Sound files from the queue follow each other without a pause: while one plays to its end, the next is opened and read on, and the sound output stays open, so the last sample of one file is followed directly by the first of the next (encoder delay and padding of MP3, AAC and Opus files are left out as the files declare them). Applies to files on the Cardputer with sound and no picture (cover art is fine); a video or a stream in the queue starts the usual way. Files of a different sample rate need the sound output opened again, which costs a few milliseconds. |
| Screen off while playing | **Sound only**, Never | While sound without a picture plays, the screen switches off after the time set in the launcher's Options (any key wakes it). A video keeps it on. |
| Stream buffer | Off, 0.5 - 30 s (3 s) | How much of a network stream is collected before it starts, and again whenever it runs dry. Larger: fewer stalls on a weak connection, slower channel change. The bar at the bottom shows the level. Local files are not affected. |
| Reconnect live streams | On / Off | Open a live stream again when it ends or fails (up to five times in a row). |
| GPU decoding | **Automatic**, Off | H.264 up to 1920x1080 (8 bit) is decoded and shrunk by the GPU instead of the processor; see "GPU decoding" below. Takes effect with the next video. |
| Scaling filter | Fast, Bilinear, Bicubic, **Lanczos** | Software decoding only (the GPU has its own scaler). How the picture is shrunk to 320x170. All but "Fast" average over the source pixels that fall on one screen pixel, so fine detail and text do not shimmer; Bicubic and Lanczos are a little sharper and cost a little more. `screenshots/scaling-filters.png` shows the four on a 1080p test picture (top left: Fast). |
| Picture shape | **Fit**, Fill, Stretch | Fit shows the whole picture with black bars; Fill crops the edges; Stretch distorts. Non-square pixels (DVB, DVD) are taken into account. |
| Decoding | **Automatic**, Full quality, Fast, Fastest | Short cuts for when the processor cannot keep up. Automatic leaves out the deblocking filter for video higher than 360 lines (not visible at this screen size), goes from Lanczos to bilinear scaling, then leaves out frames no other frame depends on; short cuts are taken back when the processor keeps up again. If the picture still falls more than 1.5 s behind, nothing is decoded until the next key frame ahead of the sound, and playback continues from there in step. |
| Seek step | 5 - 120 s (10 s) | Per key press. |
| Resume videos | **On** / Off | Continue a video where it was stopped (files longer than a minute). |
| Resume music | On / **Off** | The same for sound files (since 0.5.5; it used to follow Resume movies). |
| Now Playing view | **Cover**, Spectrum, Oscilloscope, VU meters, Voices, Pattern | The view a song starts in; V changes it for that song. |
| Cover view visualizer | Off, Spectrum, Oscilloscope, VU meters, **Voices**, Pattern | The small visualizer under the titles in the cover view (since 0.5.6 Voices; saved as a new setting, so it is Voices again after updating from an earlier test build). |
| Sound timing | -1000 ... +1000 ms | Moves the sound against the picture, if lips and voice do not match. |
| Volume | 0 - 100 % | Of this player only. The system volume is in the launcher's Options. |
| Technical overlay | On / Off | Same as key I. |
| Subtitles at start | On / **Off** | With On, a subtitle file next to the video is shown from the start, else the first track inside it. Key S works either way. |
| Subtitle size | Small, **Normal**, Large | 14, 18 or 23 pixels high on the 170-line screen, for text subtitles of every format. |

The technical overlay (key I), line by line: picture codec, size and frame rate of the
source; sound codec and output; pictures shown and decoded per second; pictures skipped
so far - "late" came out of the decoder after their time, "screen" were ready but the
screen loop came too late for them; the decoding short cut in use; "draw a/b ms" - average
and longest time to hand a picture to the screen in the last second, and "loop" - the
longest gap between two screen updates in that second; seconds of stream waiting, and the
screen output in use.

Settings are kept in `~/.config/nz-player/config`, resume positions in
`~/.config/nz-player/resume`. One setting has no menu entry: `user_agent=` in the config
file (what the player calls itself towards stream servers; some providers want a specific
one).

### Channel lists

The usual extended M3U:

    #EXTM3U
    #EXTINF:-1 tvg-name="News 1" group-title="News",News 1 HD
    http://example.org/stream/news1.ts
    #EXTINF:-1 group-title="Films",A film
    #EXTVLCOPT:http-user-agent=SomeAgent/1.0
    http://example.org/films/a.mp4

Also understood: `#EXTGRP:`, `#EXTVLCOPT:http-referrer=`, and
`url|User-Agent=...&Referer=...`. An entry that is not a URL is a file name relative to
the list, so a list of local files works too. A `.m3u8` file that describes a single HLS
stream is played directly. Streams: anything the image's FFmpeg reads - MPEG-TS over HTTP,
HLS, HTTP(S) files, RTMP, UDP/RTP. Names are shown in the system font of NimbleZero (Latin
with accents, Greek, Cyrillic, Chinese, Japanese, Korean); on an image without that font
file, only ASCII is drawn and other characters appear as `?`.

## GPU decoding (0.2.0)

The Cardputer Zero's chip decodes H.264 (and nothing newer: HEVC stays software) in
hardware, and the same firmware can scale and convert pictures. `src/hwdec.c` drives both
through the kernel driver `bcm2835-codec`: the decoder `/dev/video10` and the scaler
`/dev/video12`. A decoded picture is handed to the scaler by reference; only its
screen-sized result is read by the processor, which converts it to the screen's RGB565
with dithering (the scaler's own RGB565 shows bands in smooth areas).

Measured on a Cardputer Zero with two test programs (in the project's working folder,
not in this repository), 1080p H.264 at 24 pictures a second, 2026-11-21:

| | Processor time at normal speed |
|---|---|
| FFmpeg software decoder (decoding only) | about 175 % of one core |
| GPU decoder, each full picture copied to the processor | 57 % |
| GPU decoder + GPU scaler, small result copied | 9 % |

The first 48 pictures from the GPU were identical to the software decoder's. The scaler's
picture of a 1080p frame is closest to an area-averaging filter (it is filtered, not
point-sampled).

What it needs:

- The kernel module `bcm2835-codec` (NimbleZero v0.1.0 and the development images load it).
- GPU memory: `gpu_mem=64` or more in `config.txt` (64 reported as enough on 2026-11-25
  with 1080p at 60 pictures a second; most tests were made with 128). NimbleZero ships `gpu_mem=32`, with which the firmware
  does not create the decoder (kernel log: "failed to create component
  ril.video_decode").
- About 20 MB of the kernel's 64 MB contiguous-memory pool while a 1080p video plays.

FFmpeg's own wrapper for this kind of decoder (`h264_v4l2m2m`) is not used: on this system
it asks for 20 picture buffers (more than the pool holds) and then hangs.

If the GPU decoder cannot be opened or stops answering, the player says so in its log
(`gpu: ...`) and goes on with the software decoder. "Scaling filter" and "Decoding" in the
options apply to the software decoder only.

## Changes from 0.2.0 to 0.3.8

- **Colour and banding.** The GPU scaler delivers full-colour RGB; the player turns it into
  the screen's 16-bit colour with ordered dithering. The scaler's buffer is uncached
  memory: it is copied once before it is touched (reading it byte by byte cost 19 ms a
  picture, the copy costs 1 to 2 ms).
- **1080p at 60 pictures a second** is the limit of the GPU decoder (rated for 1080p30).
  Measured on one live channel: about 3 % short. The player shows every decoded picture;
  when the picture falls behind the sound it leaves out single frames that no other frame
  depends on before decoding (every 0.5 s at 0.04 s behind, every 0.1 s at 0.12 s), and
  all such frames for at least half a second from 0.2 s behind.
- Nothing is sent to the GPU decoder before the first key frame of a stream.
- The next picture goes to the scaler before the previous one is converted.
- **Picture widths the scaler does not take from the decoder** (720, 1440, 848 and others:
  the driver gives the decoder's lines a multiple of 32 bytes and wants a multiple of 64
  for the scaler's input): such pictures are copied into input buffers of the scaler's
  own. Measured for 720x480: 4.1 ms a picture. 1440x1080 is not measured.
- **Scaler buffer sizes.** For an RGB result whose width is not a multiple of 32 the
  driver's buffer was smaller than the firmware demands and the scaler did not start
  (0.2.7 to 0.3.1); the player now asks for the firmware's line length. If a scaler
  set-up is refused, two others are tried (RGB with the colour space left to the driver,
  then YU12).
- **A message on the screen** when the GPU decoder gives up and the software decoder
  takes over ("GPU decoder failed: software"). It used to happen silently.
- **0.3.9: too little GPU memory is named.** The player reads how much memory the GPU
  has from the device tree. Below 64 MB it does not try the GPU decoder (with 32 the
  firmware fails after seconds of black screen and can stay stuck) and says so once per
  start: "Need 64MB VRAM for HW decode: Using SW". A GPU decoder that cannot be started
  for another reason gets the "GPU decoder failed" message.
- Overlay: data rate of the picture stream in the first line.
- **Subtitles.** `S` steps through the subtitle tracks and off. Text formats (SRT,
  ASS/SSA, WebVTT, MP4 text and what else FFmpeg decodes) are drawn by libass with the
  DejaVu Sans font; files with the video's name next to it (`film.srt`, `film.en.srt`;
  .srt .ass .ssa .vtt .smi .sub) are offered after the tracks inside the file, and files
  that are not UTF-8 are read as Windows-1252. Plain text formats use a style of the
  player's own (white, black outline); ASS keeps its styles, scaled so that the file's
  main style has the chosen size. Picture formats (DVB, Blu-ray PGS, DVD) are shrunk with
  the video. libass is loaded at run time; without it or the font, text subtitles are not
  offered. Teletext subtitles are not supported (FFmpeg is built without libzvbi).
  Limitation: after a seek, or after choosing a track inside the file, a subtitle line that
  began before that point is not shown; the next one is.
- **Software decoder that cannot keep up** (HEVC above all; there is no GPU decoder for
  it): see "Decoding" under Options. Before 0.3.8 short cuts only ever increased, ending
  in "key frames only" for good.
- **HEVC above 720 lines** starts with frames nothing depends on left out and bilinear
  scaling. All four cores are in use (FFmpeg frame threads).
- **Defaults**: scaling filter Lanczos. Saved settings are not changed by an update: an
  existing `~/.config/nz-player/config` keeps its values.
- The source builds against FFmpeg 6.1.5 and 7.1.5; a package works only with the set it
  was built for.

## How it works (short)

- `src/player.c` - the engine: a reader thread (demuxing, seeking), a sound thread whose
  progress is the clock, a picture thread (decoding, scaling with libswscale to RGB565),
  and `pl_refresh()` for the user interface to fetch the picture that is due.
- `src/hwdec.c` - H.264 decoding and scaling on the GPU (see above); `src/yuv565.c` - the
  small picture to RGB565 with dithering.
- `nzui/` - a copy of the SDK's `nzui/` (the commit is in `nzui/SDK-VERSION`); update it
  from the SDK, not here. `src/main.c` builds its screens with `nzui_kit.h`.
- `src/plat.c` - screen and keys through `nzui.h`, and the kit's output and key hooks; on the device each finished picture goes
  to the panel's DRM device with one DIRTYFB call (the tear-free path of NimbleZero v0.1.0,
  as in nz-doom), with `/dev/fb0` as fallback.
- `src/audio.c` - sound through the sound service (libpulse-simple, loaded at run time),
  else ALSA directly, else none.
- `src/m3u.c`, `src/config.c`, `src/main.c` - channel lists, settings, screens.

The launcher sends the player's messages to `/tmp/nz-app.log`. An empty file
`~/.config/nz-player/debug` adds a line per second about the sound device.

## What has been tested, and what has not

Tested (2026-11-20) by running **the packaged arm64 program** under user-mode emulation
(qemu-aarch64) against the root file system of `nimblezero-v0.1.0.img`, i.e. with the
image's own FFmpeg 6.1.5, alsa-lib and PulseAudio 17 libraries, without screen or keyboard
(scripted keys, screenshots):

- Files: H.264+AAC (MP4), H.264 720p + AC-3 5.1 and AAC (MKV, two sound tracks), MPEG-2
  576i 16:9 + MP2 (TS), MP3, a file without sound. Seek, pause, resume position, track
  change, picture shapes, the four scaling filters, end of file.
- Streams from a local test server: live MPEG-TS over HTTP (buffering, level display,
  reconnect, channel change), HLS over HTTP, MP4 over HTTP with seeking, a dead server, a
  missing file, a 12 000-channel list with 40 groups.
- Sound through the image's own PulseAudio daemon (run under the same emulation, with a
  sink that goes nowhere): the program connects and the clock follows the device.
- Installing the package with the image's `dpkg` against the image's package database;
  the image's launcher lists it.
- `tests/run-tests.sh`: 9 checks, pass for the desktop build and for the arm64 program.
- Desktop build under AddressSanitizer, UndefinedBehaviorSanitizer and ThreadSanitizer: no
  findings in the player's code (ThreadSanitizer reports remain inside FFmpeg's own
  threads).

**On hardware** (project owner's reports, 2026-11-20, one Cardputer Zero with NimbleZero
v0.1.0):

- The player starts from the launcher, draws on the panel and takes keys; local files and
  IPTV streams play; sound is in step with the picture.
- Version 0.1.0 showed about 27 pictures a second with H.264 1080p at 29.97 and 59.94
  frames a second and with MPEG-2 720x480 at 29.97, although the overlay said 30 were
  decoded. Cause: keys were read with `nzui_poll()`, which closes and reopens every input
  device on each fourth time-out; a player's waits time out many times a second, and each
  reopening held the screen loop up.
- Version 0.1.1 reads the input devices itself and reopens them only when a keyboard is
  plugged in or removed: "a solid 30" where 0.1.0 gave 27, and 60 a second with a 720p
  video at 60 frames a second. Since 0.3.12 this is the SDK's own `nzui_poll()` (fixed in
  SDK commit 95e49ba the same way), so the player has no key reading of its own.
- A comparable player on the stock firmware reached single-digit frame rates (owner's
  comparison).

**Package for the next version's Store** (set `0.2.0~dev1`, 2026-11-20; emulation only):
built against that set's libraries the program is byte for byte the one tested on the
device. Checked: the Store's own dependency planning finds the 13 packages to download
first; they and the player install in that order with the development image's `dpkg`;
the image's launcher lists the player; `tests/run-tests.sh` passes on the result. Not
checked: the Store's screens with this entry, the package layer on the data partition, and
sound through PipeWire or without any sound service - none of it has run on a device.

**GPU decoding on hardware** (owner's report, 2026-11-21, version 0.2.0, `gpu_mem=128`):
local files played fine. IPTV channels were mixed: several fine, also 1080p at 60 pictures
a second; several showed a black screen until restarted, or dropped to "decoded 60, shown
6" after a while; and smooth areas showed bands, most of all in animation.

**Test builds 0.2.1 to 0.3.8 on hardware** (owner's reports, 2026-11-21 to -25, one
Cardputer Zero, kernel 6.18.60, `gpu_mem=128`; from 0.3.0 on with FFmpeg 7.1.5):

- 0.2.1: banding gone; 0.2.6: late pictures shown, short catch-ups - "a big improvement";
  0.2.7: "only dropping a few frames now" on a 1080p channel at 59.94 pictures a second.
  Whether 0.2.7 was on the GPU in that test is not known: it had the scaler buffer fault
  described above and fell back to software without a sign.
- 0.3.2 (log): 1080p live, 302x170 RGB, 3547 pictures from the GPU, none left out.
- 0.3.5 (log): 720x480 file on the GPU with copied pictures, 718 shown, none left out,
  "the picture looked fine"; 1080p live 320x180, 1300 shown, none left out.
- 0.3.7: text subtitles "looked good at the normal size"; ASS, too large before, "looks
  better".
- 0.3.8: HEVC "much better" (before: 720p stuck at 15 pictures a second after a few
  minutes, 1080p at one a second and then out of step). No log of 0.3.8 was sent.
- Sound went to ALSA directly in these tests (no sound service installed).

Emulation (2026-11-25): the program built against package set `0.2` is byte for byte the
0.3.8 that ran on the device; `tests/run-tests.sh` (11 checks, among them subtitles drawn
with the set's own libass and font) passes on it.

**Not reported from a device yet:** picture subtitles (DVB, PGS, DVD) and 1440x1080 video;
resume and
track change one by one; which sound output is in use ("out:" in the overlay); a USB keyboard plugged
in while the player runs; HTTPS streams; Wi-Fi drop-outs; long runs; battery use; the
screen-off timer while paused; 1080p at 59.94 frames a second with 0.1.1.

## Building

Desktop simulator (Debian/Ubuntu: `libsdl2-dev libavformat-dev libavcodec-dev
libswscale-dev libswresample-dev libasound2-dev libopenmpt-dev libgme-dev libsidplayfp-dev`):

    make sim && ./nz-player-sim            # 3x window, PC keyboard
    make check                             # also builds nz-player-fake (stand-in GPU decoder)

For the device. The v0.1.0 SDK has the compiler but neither the FFmpeg headers nor the
libraries, so the build takes them from elsewhere:

    make CROSS_COMPILE=~/nz-sdk/bin/aarch64-linux- \
         ROOTFS=/path/to/rootfs-of-nimblezero-v0.1.0 \
         FFMPEG_SRC=/path/to/ffmpeg-7.1.5 MUSIC=/path/to/music
    make deb CROSS_COMPILE=... ROOTFS=... FFMPEG_SRC=... MUSIC=...

- `ROOTFS`: the second partition of the image, unpacked
  (`debugfs -R "rdump / rootfs" root.ext`); only its libraries are used, for linking.
- `FFMPEG_SRC`: the FFmpeg source of the package set (7.1.5 for set 0.2), unpacked; only
  its header files are used.
- `MUSIC`: `include/` with the headers of libopenmpt 0.7.13 (`libopenmpt/libopenmpt.h`,
  `libopenmpt_config.h`, `libopenmpt_version.h` from its source), libgme 0.6.5 (`gme/gme.h`)
  and libsidplayfp 2.16.1 (`sidplayfp/`), and `lib/` with `libgme.so*` and
  `libsidplayfp.so*` from the packages `nz-lib-libgme` and `nz-lib-libsidplayfp` (or built
  with `source-info/sources-added/nimblezero-music-libs/` of package set 0.2 in
  NimbleZero-dependencies, which makes those packages); `nzxsf.h` and `libnzxsf.so*` from
  `../nz-lib-xsf` (`make CROSS=aarch64-linux-`).

`nz-mkdeb` here is a copy of the SDK's `tools/nz-mkdeb` (since SDK commit 95e49ba it
writes the Store's fields `NZ-Title`, `Section` and `Description`).

Test hooks, any build: `NZP_HEADLESS=1` (no screen or keyboard),
`NZP_KEYS="down,enter,wait:2000,shot:/tmp/a.ppm,esc"` (scripted keys, pauses,
screenshots), `NZP_AUDIO=pulse|alsa|none`, `NZP_CONFIG_DIR`, `NZP_DEBUG=1`,
`NZP_STREAMS_DIR` (folder of tab Stream), `NZP_AUDIO_DUMP=file` (every sample written to
the sound output, with silence wherever the output would have run dry: the gapless test
checks its length). Script key names include `shift` (pressed and held) and `unshift`.
`tests/run-tests.sh` has 21 checks since 0.5.6 (`tests/media/`: a small MOD, a two-song SID,
a GSF and two VGM files, Genesis FM and YM2413, all made for the tests). `make sim
SIM_GME=dir` builds the desktop version with NimbleZero's libgme (`dir/include/gme/gme.h`,
`dir/lib/libgme.a`) instead of the system's, for the voice levels of SPC, VGM and GYM.

## Not in this version

Hardware decoding of HEVC (the chip decodes H.264 and MPEG-4 only), teletext subtitles,
a way to type in a stream address on the device, favourites, programme guide (EPG),
playlists that repeat or shuffle. pattern view and chip voice view (planned).
