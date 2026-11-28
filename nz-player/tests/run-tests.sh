#!/bin/sh
# Scripted tests for nz-player: no screen, no keyboard, no sound device needed.
#
#   tests/run-tests.sh ./nz-player-sim
#   tests/run-tests.sh qemu-aarch64-static -L /path/to/rootfs ./nz-player     (the device binary)
#
# Needs the ffmpeg command (to make the test clips).  Each test drives the program with
# NZP_KEYS and checks screenshots, saved files and the log.
set -u
[ $# -ge 1 ] || { sed -n '2,8p' "$0"; exit 2; }
command -v ffmpeg >/dev/null || { echo "ffmpeg not found"; exit 2; }
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
mkdir -p "$W/home/sub" "$W/cfg"
FF="ffmpeg -hide_banner -loglevel error -y"
$FF -f lavfi -i testsrc2=s=640x360:r=25 -f lavfi -i sine=f=440:r=48000 -t 90 -c:v mpeg4 -q:v 5 -g 25 -c:a mp2 "$W/home/a-movie.mkv" || exit 2
$FF -f lavfi -i testsrc=s=320x240:r=25 -t 4 -c:v mpeg4 -q:v 5 "$W/home/b-silent.avi" || exit 2
$FF -f lavfi -i sine=f=440:r=44100 -t 5 -c:a mp2 "$W/home/c-sound.mp2" || exit 2
printf '#EXTM3U\n#EXTINF:-1 group-title="One",First, with comma\na-movie.mkv\n#EXTINF:-1 tvg-name="Second" group-title="Two",\nb-silent.avi\n#EXTINF:-1 group-title="Two",Gone\nmissing.ts\n' > "$W/home/list.m3u"
mkdir -p "$W/streams"; sed 's|^\([a-z]\)|../home/\1|' "$W/home/list.m3u" > "$W/streams/list.m3u"
export NZP_HEADLESS=1 NZP_AUDIO=none NZP_CONFIG_DIR="$W/cfg" HOME="$W/home" NZP_STREAMS_DIR="$W/streams"
fail=0; n=0
run() { NZP_KEYS="$1" timeout 60 "$@" 2>"$W/log"; }
ok() { n=$((n + 1)); if eval "$2"; then echo "ok   $n $1"; else echo "FAIL $n $1"; fail=1; sed 's/^/     | /' "$W/log" | tail -5; fi; }
# number of different colours in a screenshot (a picture has many, a list or an empty screen few)
colours() { ffmpeg -loglevel error -i "$1" -f rawvideo -pix_fmt rgb24 - 2>/dev/null | od -An -v -tx1 -w3 | sort -u | wc -l; }

K="shot:$W/1.ppm,down,enter,wait:2500,shot:$W/2.ppm,right,wait:2000,space,wait:300,shot:$W/3.ppm,esc,wait:100"
NZP_KEYS="$K" timeout 60 "$@" 2>"$W/log"; rc=$?
ok "selector, play, seek, pause, back: clean exit" "[ $rc -eq 0 ]"
ok "selector screenshot is a list" "[ $(colours "$W/1.ppm") -lt 40 ]"
ok "playing screenshot is a picture" "[ $(colours "$W/2.ppm") -gt 200 ]"
ok "position saved for resume (between 10 and 20 s)" "awk -F'\t' '\$1 > 10 && \$1 < 20 && /a-movie.mkv/ { f = 1 } END { exit !f }' '$W/cfg/resume'"
ok "last folder saved" "grep -q '^dir_movies=$W/home\$' '$W/cfg/config'"

K="down,down,enter,wait:6000,shot:$W/4.ppm,wait:100"
NZP_KEYS="$K" timeout 60 "$@" 2>"$W/log"; rc=$?
ok "silent clip plays to its end and returns to the selector" "[ $rc -eq 0 ] && [ $(colours "$W/4.ppm") -lt 40 ]"

K="down,down,down,enter,wait:1500,up,up,wait:300,backspace,o,tab,tab,down,down,down,right,esc,wait:100"
NZP_KEYS="$K" timeout 60 "$@" 2>"$W/log"; rc=$?
ok "sound-only file; volume and options are saved" "[ $rc -eq 0 ] && grep -q '^volume=90\$' '$W/cfg/config' && grep -q '^scaler=0\$' '$W/cfg/config'"

# tab Stream: list.m3u -> groups (All, One, Two) -> Two -> "Second" plays; then "Gone" gives an error screen
K="tab,enter,down,down,enter,shot:$W/5.ppm,enter,wait:2000,shot:$W/6.ppm,esc,down,enter,wait:1500,shot:$W/7.ppm,enter,esc,esc,wait:100"
NZP_KEYS="$K" timeout 60 "$@" 2>"$W/log"; rc=$?
ok "channel list: groups, play an entry, error for a missing one" "[ $rc -eq 0 ] && [ $(colours "$W/6.ppm") -gt 100 ] && [ $(colours "$W/7.ppm") -lt 40 ] && grep -q 'Cannot open' '$W/log'"

# the queue: Space adds two files, tab Playlist plays them one after the other, S saves it
mkdir -p "$W/q" "$W/cfgq"; cp "$W/home/b-silent.avi" "$W/home/c-sound.mp2" "$W/home/list.m3u" "$W/home/a-movie.mkv" "$W/q/"
printf '#EXTM3U\n#EXTINF:-1,Gone\nmissing.ts\n#EXTINF:-1,Second\nb-silent.avi\n' > "$W/q/z.m3u"
K="down,space,down,space,tab,tab,shot:$W/q1.ppm,enter,wait:12000,shot:$W/q2.ppm,s,m,y,enter,wait:100"
HOME="$W/q" NZP_CONFIG_DIR="$W/cfgq" NZP_KEYS="$K" timeout 60 "$@" 2>"$W/log"; rc=$?
ok "queue: two files added, played one after the other, saved" "[ $rc -eq 0 ] && [ \$(grep -c '^[^#]' '$W/cfgq/queue.m3u') -eq 2 ] && [ \$(grep -c 'nz-player: .*, file, ' '$W/log') -eq 2 ] && [ \$(colours $W/q2.ppm) -lt 40 ] && grep -q c-sound.mp2 '$W/q/playlists/my.m3u'"
# Enter on a list in Browse: A adds its two entries to the queue; P makes it the queue and plays it (the missing one is passed over)
K="down,down,down,down,down,enter,a,wait:100,enter,p,wait:9000,shot:$W/q3.ppm,esc,wait:100"
HOME="$W/q" NZP_CONFIG_DIR="$W/cfgq" NZP_KEYS="$K" timeout 60 "$@" 2>"$W/log"; rc=$?
ok "list in Browse: add to queue, then play it as the queue" "[ $rc -eq 0 ] && [ \$(grep -c '^[^#]' '$W/cfgq/queue.m3u') -eq 2 ] && grep -q 'the queue moves on' '$W/log' && [ \$(colours $W/q3.ppm) -lt 40 ]"

# gapless: three 2 s FLAC files from the queue; every sample written (NZP_AUDIO_DUMP, with
# silence for any time the sound output would have run dry) must be exactly 6 s
mkdir -p "$W/g" "$W/cfgg"
for i in 1 2 3; do ffmpeg -loglevel error -y -f lavfi -i "sine=f=$((300 * i)):r=44100:d=2" -c:a flac "$W/g/f$i.flac"; done
K="space,down,space,down,space,tab,tab,enter,wait:8000,esc,wait:100"
HOME="$W/g" NZP_CONFIG_DIR="$W/cfgg" NZP_AUDIO_DUMP="$W/g.pcm" NZP_KEYS="$K" timeout 60 "$@" 2>"$W/log"; rc=$?
sz=$(stat -c %s "$W/g.pcm" 2>/dev/null || echo 0)
ok "gapless: three sound files follow without a pause" "[ $rc -eq 0 ] && [ \$(grep -c 'gapless: now playing the next' '$W/log') -eq 2 ] && [ $sz -ge 1058400 ] && [ $sz -le 1058800 ]"

# Now Playing: a music file with cover art and titles; V goes on to the spectrum (saved)
mkdir -p "$W/np" "$W/cfgnp"
ffmpeg -loglevel error -y -f lavfi -i testsrc2=s=300x300 -frames:v 1 "$W/cover.png"
ffmpeg -loglevel error -y -f lavfi -i "sine=f=440:r=44100:d=8" -i "$W/cover.png" -map 0 -map 1 -c:a libmp3lame -c:v png -disposition:v attached_pic \
	-metadata title="Song" -metadata artist="Band" -metadata album="Album" -metadata track="3/12" "$W/np/song.mp3"
K="enter,wait:1500,shot:$W/np1.ppm,v,wait:1000,shot:$W/np2.ppm,esc,wait:100"
HOME="$W/np" NZP_CONFIG_DIR="$W/cfgnp" NZP_KEYS="$K" timeout 60 "$@" 2>"$W/log"; rc=$?
ok "Now Playing: cover art, then the spectrum" "[ $rc -eq 0 ] && [ \$(colours $W/np1.ppm) -gt 60 ] && [ \$(colours $W/np2.ppm) -lt 40 ]"

# music goes on in the lists: the queue of two 3 s files is started, Esc goes back to the
# lists at once, and the second file still follows there; N comes back to Now Playing
mkdir -p "$W/bg" "$W/cfgb"
ffmpeg -loglevel error -y -f lavfi -i "sine=f=440:d=3" "$W/bg/a.mp3"; cp "$W/bg/a.mp3" "$W/bg/b.mp3"
K="space,down,space,tab,tab,enter,wait:800,esc,wait:300,shot:$W/bg1.ppm,wait:3500,n,wait:500,shot:$W/bg2.ppm,esc,wait:3000,esc,esc"
HOME="$W/bg" NZP_CONFIG_DIR="$W/cfgb" NZP_KEYS="$K" timeout 60 "$@" 2>"$W/log"; rc=$?
ok "music goes on in the lists, the queue moves on there, N comes back" "[ $rc -eq 0 ] && grep -q 'gapless: now playing the next file' '$W/log' && ! cmp -s $W/bg1.ppm $W/bg2.ppm"

# cover art from image files: a folder image (any case: Folder.JPG), and an image with the
# file's own name (b.png, red) that wins over it
mkdir -p "$W/art" "$W/cfga"
ffmpeg -loglevel error -y -f lavfi -i "sine=f=440:d=6" "$W/art/a.mp3"; cp "$W/art/a.mp3" "$W/art/b.mp3"
ffmpeg -loglevel error -y -f lavfi -i testsrc2=s=300x300 -frames:v 1 "$W/art/Folder.JPG"
ffmpeg -loglevel error -y -f lavfi -i "color=c=red:s=200x100" -frames:v 1 "$W/art/b.png"
K="enter,wait:1500,shot:$W/art1.ppm,esc,down,enter,wait:1500,shot:$W/art2.ppm,esc,wait:100"
HOME="$W/art" NZP_CONFIG_DIR="$W/cfga" NZP_KEYS="$K" timeout 60 "$@" 2>"$W/log"; rc=$?
px() { ffmpeg -loglevel error -i "$1" -vf "crop=1:1:$2:$3" -f rawvideo -pix_fmt rgb24 - 2>/dev/null | od -An -tu1 | tr -s ' '; }
ok "cover art: folder image, then an image with the file's own name" "[ $rc -eq 0 ] && [ \$(colours $W/art1.ppm) -gt 60 ] && [ \"\$(px $W/art2.ppm 60 70)\" = ' 248 0 0' ]"

# computed music: a tracker module (libopenmpt) plays to its end; a SID tune with two songs
# (libsidplayfp): N goes to the second song of the file
mkdir -p "$W/mus" "$W/cfgm"; cp "$(dirname "$0")/media/scale.mod" "$(dirname "$0")/media/tone.sid" "$W/mus/"
K="enter,wait:10000,shot:$W/m1.ppm,down,enter,wait:5000,n,wait:3000,shot:$W/m2.ppm,esc,wait:100"
HOME="$W/mus" NZP_CONFIG_DIR="$W/cfgm" NZP_AUDIO_DUMP="$W/m.pcm" NZP_KEYS="$K" timeout 60 "$@" 2>"$W/log"; rc=$?
ok "tracker module to its end, SID tune: next song of the file" "[ $rc -eq 0 ] && grep -q 'ProTracker.*, file, 8 s' '$W/log' && [ \$(grep -c 'C64 SID: picture none' '$W/log') -eq 2 ] && [ \$(colours $W/m1.ppm) -lt 40 ] && [ \$(stat -c %s '$W/m.pcm') -gt 1500000 ]"

# voices: a Genesis VGM made for the tests (FM 1 from 0 to 3 s, FM 3 from 1 to 2 s); the
# voice meters are under the titles, so key 1 mutes FM 1: much less sound than without it
mkdir -p "$W/vgm" "$W/cfgv"; cp "$(dirname "$0")/media/fm.vgm" "$W/vgm/"
energy() { od -An -v -td2 -w2 "$1" | awk '{ s += $1 * $1 } END { printf "%d", s / 1e9 }'; }
HOME="$W/vgm" NZP_CONFIG_DIR="$W/cfgv" NZP_AUDIO_DUMP="$W/v0.pcm" NZP_KEYS="enter,wait:4500,esc,wait:100" timeout 60 "$@" 2>"$W/log"; rc0=$?
HOME="$W/vgm" NZP_CONFIG_DIR="$W/cfgv" NZP_AUDIO_DUMP="$W/v1.pcm" NZP_KEYS="enter,wait:400,1,wait:4500,esc,wait:100" timeout 60 "$@" 2>"$W/log"; rc=$?
ok "voices: key 1 mutes FM 1 of a Genesis VGM" "[ $rc0 -eq 0 ] && [ $rc -eq 0 ] && [ \$(energy $W/v0.pcm) -gt 0 ] && [ \$(energy $W/v1.pcm) -lt \$((\$(energy $W/v0.pcm) * 2 / 3)) ]"
# the pattern view of a tracker module (V five times: spectrum, scope, VU, voices, pattern);
# the row playing is marked with a band of its own colour
band() { ffmpeg -loglevel error -i "$1" -f rawvideo -pix_fmt rgb24 - 2>/dev/null | od -An -v -tx1 -w3 | grep -c ' 28 28 48$'; }
HOME="$W/mus" NZP_CONFIG_DIR="$W/cfgm" NZP_KEYS="enter,wait:1000,v,v,v,v,v,wait:1500,shot:$W/pv.ppm,backspace,wait:200,esc,wait:100" timeout 60 "$@" 2>"$W/log"; rc=$?
ok "pattern view of a tracker module" "[ $rc -eq 0 ] && [ \$(band $W/pv.ppm) -gt 2000 ]"

# nz-lib-xsf: a GSF made for the tests (a Game Boy Advance program that plays a tone for 4 s,
# then a 1 s fade): exactly 5 s of sound, titles from its tags
mkdir -p "$W/xsf" "$W/cfgx"; cp "$(dirname "$0")/media/tone.gsf" "$W/xsf/"
K="enter,wait:7000,shot:$W/x1.ppm,esc,wait:100"
HOME="$W/xsf" NZP_CONFIG_DIR="$W/cfgx" NZP_AUDIO_DUMP="$W/x.pcm" NZP_KEYS="$K" timeout 60 "$@" 2>"$W/log"; rc=$?
ok "GSF (nz-lib-xsf): 5 s of sound, then back to the list" "[ $rc -eq 0 ] && grep -q 'Game Boy Advance: .*, file, 5 s' '$W/log' && [ \$(stat -c %s '$W/x.pcm') -ge 960000 ] && [ \$(stat -c %s '$W/x.pcm') -le 960800 ] && [ \$(colours $W/x1.ppm) -lt 40 ]"

# The GPU code path of the player, with the stand-in decoder of tests/hwdec_fake.c ("make fake"):
#   NZP_TEST_FAKE=1 tests/run-tests.sh ./nz-player-fake
# subtitles: a file next to the video (Windows-1252, to test the conversion) and a track inside it
mkdir -p "$W/subs"
printf '1\n00:00:00,500 --> 00:00:20,000\nSubtitle from the file caf\xe9\n' > "$W/subs/s.srt"
printf '1\n00:00:00,500 --> 00:00:20,000\nTrack inside\n' > "$W/in.srt"
if $FF -f lavfi -i testsrc2=s=640x360:r=25 -f lavfi -i sine=f=440:r=48000 -i "$W/in.srt" -t 20 -c:v mpeg4 -q:v 5 -g 25 -c:a mp2 -c:s srt "$W/subs/s.mkv" 2>/dev/null; then
	region() { ffmpeg -loglevel error -i "$1" -vf crop=320:60:0:80 -f rawvideo -pix_fmt rgb24 - 2>/dev/null | cksum; }
	# the file next to the video; chosen while paused (a subtitle file is held complete)
	K="enter,wait:2500,space,wait:2500,shot:$W/s0.ppm,s,wait:300,s,wait:2500,shot:$W/s2.ppm,s,wait:2500,shot:$W/s3.ppm,esc,wait:100"
	mkdir -p "$W/cfg1"
	HOME="$W/subs" NZP_CONFIG_DIR="$W/cfg1" NZP_KEYS="$K" timeout 60 "$@" 2>"$W/log"; rc=$?
	if grep -q 'text subtitles are not available' "$W/log"; then echo "skip   subtitles (no libass or font on this machine)"
	else
		ok "subtitles from a file next to the video, and off again" "[ $rc -eq 0 ] && [ \"\$(region $W/s2.ppm)\" != \"\$(region $W/s3.ppm)\" ] && [ \"\$(region $W/s0.ppm)\" != \"\$(region $W/s2.ppm)\" ]"
		# the track inside the file, on from the start (option "Subtitles at start")
		mkdir -p "$W/subs2" "$W/cfg2"; cp "$W/subs/s.mkv" "$W/subs2/"; echo "subs=1" > "$W/cfg2/config"
		K="enter,wait:2500,space,wait:2500,shot:$W/s4.ppm,s,wait:2500,shot:$W/s5.ppm,esc,wait:100"
		HOME="$W/subs2" NZP_CONFIG_DIR="$W/cfg2" NZP_KEYS="$K" timeout 60 "$@" 2>"$W/log"; rc=$?
		ok "subtitle track inside the file, on at start" "[ $rc -eq 0 ] && [ \"\$(region $W/s4.ppm)\" != \"\$(region $W/s5.ppm)\" ]"
	fi
fi

if [ -n "${NZP_TEST_FAKE:-}" ] && $FF -f lavfi -i testsrc2=s=640x360:r=25 -f lavfi -i sine=f=440:r=48000 -t 30 -c:v libx264 -preset ultrafast -g 25 -pix_fmt yuv420p -c:a mp2 "$W/home/sub/h.mkv" 2>/dev/null; then
	K="enter,enter,wait:2000,shot:$W/8.ppm,right,wait:1500,space,wait:300,space,a,wait:500,9,wait:5000,shot:$W/9.ppm,wait:100"
	NZP_FAKE_HW=1 NZP_KEYS="$K" timeout 60 "$@" 2>"$W/log"; rc=$?
	ok "GPU path (stand-in): play, seek, pause, shape, end of file" "[ $rc -eq 0 ] && grep -q 'gpu: decoding' '$W/log' && [ $(colours "$W/8.ppm") -gt 200 ] && [ $(colours "$W/9.ppm") -lt 40 ]"
	K="enter,enter,wait:4000,shot:$W/10.ppm,esc,wait:100"
	NZP_FAKE_HW=1 NZP_FAKE_FAIL_AFTER=40 NZP_KEYS="$K" timeout 60 "$@" 2>"$W/log"; rc=$?
	ok "GPU failure after 40 pictures: playback goes on in software" "[ $rc -eq 0 ] && grep -q 'continuing with the software decoder' '$W/log' && [ $(colours "$W/10.ppm") -gt 200 ]"
fi

"$@" --version >"$W/v" 2>&1; ok "--version" "grep -q '^nz-player [0-9]' '$W/v'"
[ $fail -eq 0 ] && echo "all $n tests passed" || echo "some tests FAILED"
exit $fail
