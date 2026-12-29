# Defeatist for the CardputerZero

The player for M5Stack's CardputerZero: the Tab5's decoder and playlist,
unchanged, with an engine, an output and a screen of its own. It plays
folders, podcasts and internet radio. Not yet tried on a board.

![Playing](screenshot/playing.png) ![A station](screenshot/listening.png) ![Files](screenshot/files.png) ![Names that start alike](screenshot/alike.png) ![Recording](screenshot/record.png) ![Settings](screenshot/settings.png) ![Radio](screenshot/stations.png) ![Podcast](screenshot/podcast.png) ![Speed and effects](screenshot/fx.png) ![Bluetooth](screenshot/bluetooth.png) ![Hotspot](screenshot/hotspot.png) ![In Japanese](screenshot/japanese.png)

*Pictures from the PC build, whose battery and network are made up.*

| Key | |
| --- | --- |
| 4 5 6 7 8 | files, podcast, radio, record, settings |
| 3 | a star for what plays, or no longer |
| 9 | speed and effects, and again, back |
| F X Z C, or Fn and an arrow | up, down, left, right: those that do something are shown after the title, in the red they are printed in |
| Enter | play, open, change; start and end a recording |
| Tab, V | what is playing, and back |
| Q, Space | play, pause |
| W, E | 10 s back, 10 s on |
| A, S, D | mute, quieter, louder |
| P, N | the track's start, and again soon, the one before; next |
| L, M | a page of rows up, down |
| K | on a station or a podcast: keep it, or no longer; on a favorite, the same |
| Fn and Del | on an episode: stop its download; pressed twice, delete it |
| Esc | out of a folder, and from the top of a list to what is playing. Held 3 s on any screen, exit; half a second in, it says so |
| Fn and U, Fn and I | the screen dimmer, brighter |
| H, Help | the keys |

A USB headset's remote and a keyboard's media keys work too, on any page:
play and pause, next, previous, the volume and mute. They and a USB keyboard
may be plugged in at any time, with the Host/Slave switch at Host.

Q W E, A S D, F X Z C, L and M are where the keyboard has those marks in
red, and work with Fn or without.

Starting something opens its page: the cover, the Tab5's bar, the times and the
title. Up and down are the volume there, shown while it changes, left and right
10 s, and Enter pauses. The bar is a file's wave, red as far as it has played,
and a grey block until it has been measured. For a station it is LIVE and the
levels of the last 40 s, the white mark, and what has come ahead. The cover
is the file's own, else the episode's or the folder's (`cover.jpg`,
`folder.png` and so on, as on the Tab5). Dots under files, podcast or radio say
which it is from; in the lists a line is under the one that is open.

While a file plays its cover turns slowly, as a record's label does: faster or
slower with the speed on 9, and paused it stays as it stopped. Its corners go
under the words beside it. Settings, *Turning cover*, has it still.

A film or a concert in an MP4 plays its sound. If it has several audio tracks,
Settings, *Audio track*, has them by language: *auto* is the file's own choice,
and not a commentary. Another is for that file alone, and is kept beside it in
its `.rgcache`, so the Tab5 has it too. AC-3, DTS and surround are not played.

An audiobook or podcast with chapters (`.m4b`, `.mp3`) names the one it is in, `n` and `p` go by
chapter, and the bar has a gap where each starts.

MIDI files (`.mid`, `.midi`, `.kar`, `.smf`) play on an FM synth, with General MIDI's
instruments and drums as a 90s sound card had them. A karaoke file has its title
and artist; its words are not shown.

Files are measured ahead: the one that plays, the next, and one the cursor has
been on for a second. That gives each its ReplayGain too, up or down to
-18 LUFS, from its first sample if it was measured in time, and gradually if
not; Settings turns it off. What was measured is kept beside the file, as
`.<file>.rgcache`: the file the Tab5 writes, with all that is in it, so a drive
can go between the two and neither measures it again. Each save adds a
line, and the last one counts; at 64 KB it is started again, by way of
`.<file>.rgcache.bak`, which is read only if the other does not parse.

Settings, *Crossfade*, is up to 12 s of one track going into the next, as on
the Tab5: less if less of the first is left, and none under half a second.
Two from one folder are an album and join as they are, unless *Same album*
is on. Not for a station, Next or a seek. Between two rates it is not a mix:
the first goes down over half of it and the next comes up over the other half.
With ReplayGain off, the louder of two measured tracks is turned down to the
other while both are heard, by 6 dB at most, and is itself again after.

Sound goes to a USB sound card if there is one (with the Host/Slave switch
at Host), else a Bluetooth headset, else the speaker or the jack; Settings
has the next one. Unplugging USB pauses.

When the names in a folder, or a podcast's episodes, all start alike, that start
is left out of the rows and is in a line above them instead, as on the Tab5.

A USB drive is listed as soon as it is plugged in, by its maker's name until
it has been mounted. Enter on it asks the system to do that, if it has not.

Titles and names may be in Persian, Arabic, Urdu or Hebrew too: joined, from
right to left, and against the right margin. Vowel signs are left out.

In English, 简体中文, 日本語, Español, Português, Français and Italiano: the
system's, or Settings' choice. The words are in `i18n`; `src/ui/tr.h` says
how to change them.

In Settings and on 9, the arrows on either side of the chosen value are left and
right; at an end of what there is, that side's is gone. Enter goes round in
Settings, from the last to the first.

## Favorites

3, on any page, gives what plays a star, at the left edge over the key: filled
if it has one. A station is kept by it, as K does in its list. A file goes into
the playlist `~/Music/Playlists/Favorites.m3u`, which an MPD app has too; in
Files it is *favorites*, after the music, and plays in its own order. Only files
in `~/Music`, `~/Podcasts` or the first USB drive can have one.

## Speed and effects

9 is the Tab5's turntable and its Fx sheet, a row each: left and right change
it, and Enter puts it back. The last row puts all of them back. While any is on,
*fx* at the right edge is gold.

*Played at* and *Made for* are a record's speeds: a 33⅓ played at 45 is ×1.35,
and higher. A station has none. Then bass and treble, the voice (less of it or
more), an echo and the time between its repeats, what is cut below and above,
dust, the width between left and right, wow and flutter. The effects are kept for
the next time, and the speed is not. With all of it off, what is heard is the
file, bit for bit.

## In a browser

Settings, *Web browser*, turns on the Tab5's page: what plays, the queue, the
files, the stations, podcasts and their downloads, the volume and the sleep
timer, from a phone or a computer on the same network. *Address* is what to
open, as `https://192.168.1.50:8443`. *Port* is 8443 until Enter and another number;
below 1024 the system keeps them for itself.

The browser warns once that it does not know the certificate, which the player
has made for itself. The start of its SHA-256 is under *Certificate*, to compare.
Then *Ask the player*: the player shows where the browser is and the number that
it shows, Enter lets it in, and from then on it need not ask. Enter on *Browsers
allowed*, twice, forgets them all; there is room for eight.

Only browsers on the player's own network are answered. They see the folders
and the music in `~/Music`, `~/Podcasts`, the home folder and the drives. A
recording can be ended there and not begun. There is no Wi-Fi page, which is the
system's.

## MPD

Settings, *MPD*, turns on the Tab5's MPD server, for an app such as MALP,
Cantata or `mpc` on the same network: *Address* is what to give it. *Port* is
6600, MPD's own, and may be another. The first time an app connects, the player
asks whether its address may; until Enter, it is kept waiting. There is no
password. Enter on *Addresses allowed*, twice, forgets them all.

Its library has two folders, as on the Tab5: `sd` is `~/Music`, with
`~/Podcasts` in it, and `usb` the first USB drive. They are gone through ten
seconds after the server is turned on or a drive comes, and after that only what
has changed is read again; *Library* says how many tracks, and Enter there looks
again. The index is in files of its own, `.defeatist.*`, in those folders, and a
drive's is good on either player. Playlists saved from an app are in
`~/Music/Playlists`.

An app's *consume* is the order *each once, then out of the list*, which is
also in Settings, *Play*. *Stop* is a pause.

## Bluetooth

Settings, *Bluetooth*. For a car: put it in its "add a device" mode, then either
*search* and Enter on it, or *let others find this* and have the car look for
the player. If both show a number, Enter says that they are the same. The car
then asks by itself to use the player for music, and for the phone if it was told
to; both are let in, and from then on without asking. Enter on one that is
paired turns its music on or off, or forgets it. That is also what to do with one
that was paired in the launcher and got no further.

Some systems have bluez-alsa running beside PipeWire, and a device connects to
either. The app plays to the one that has it, and nothing need be turned off. If
it says that the bluealsa service keeps the sound, the app may not talk to it:
`sudo adduser $USER audio`, and log in again.

## Hotspot

Settings, *Hotspot*, makes the player a Wi-Fi network of its own, for a phone
to open the page in a browser or an MPD app where there is no other network: a
car, a field. Its name is the Tab5's, `Defeatist-` and four of its own; its
password is under it, made once and kept, and Enter twice on it makes another.
Then *Address*, `10.42.0.1`, is where the phone finds the player, and the page
and MPD ask about it as on any network.

It is NetworkManager's, which most systems have (`nmcli general` answers). While
it is on, the network the player was on is left, as most Wi-Fi cannot be both:
files play, radio and podcasts have no internet. It lasts only while the player
runs. However it ends, NetworkManager forgets it and goes back to that network
by itself, and nothing of it is left for the next start of the system. On at
the player's exit, it comes back on at its next start.

If it says *not started* with "Not authorized", the system's polkit does not let
the player change the network; a user at the device usually may.

## Podcasts

Enter on an episode fetches it to `~/Podcasts`, and plays it when it has
come, if nothing else plays by then. After that it needs no network, and is
gone on with from where it was left. At its end comes the next by date.

*Add by address* takes the address of a podcast's feed, and needs no
account. The search and *most listened* are [Podcast
Index](https://podcastindex.org)'s, which asks for a key of your own: free,
from api.podcastindex.org. While there is none that works, *Podcast Index key* is
the last row of the podcast list: Enter there, type the key and the secret,
capitals with Shift and the blue marks with Sym, and *check and keep*. It is
kept once Podcast Index has accepted it. Or put the two on two lines in
`~/.config/defeatist/podcastindex`.

The folder is laid out as the Tab5's `Podcasts` is, and may be copied
between the two.

## Music server

*Music server*, after Music in Files' places, is one of your own that speaks
Subsonic's language, as [Navidrome](https://www.navidrome.org) does. Type its
address, the user and the password; it is kept once the server has accepted
them. Without `http://` or `https://` an address on the home network
(`192.168.1.5:4533`, `nas.local`) is `http://` and any other `https://`, whose
certificate must be a valid one. The password is not kept, only the token
the protocol makes from it, in `~/.config/defeatist/musicserver`; whoever has
that file can use the server as you until you change the password.

There are its artists, the hundred newest albums, and a search. Songs are
fetched as they are on the server, not converted, to
`~/Music/<artist>/<album>`, and are then files like any other: they need no
network, and are in the Files page, a browser's and MPD's. *Fetch all* is
the first row of an album. Enter on a song fetches it, and plays it when it
has come, if nothing else plays by then; those of the same album that come
later go on after it. Fn and Del stops one. A song with a cross is of a kind
this does not play.

Playlists, stars and what was played are not exchanged with the server.

    DEFEATIST_PASSWORD=... build/pc/music_check 192.168.1.5:4533 <user>

says what a server answers.

## Recording

7, then Enter, records a microphone or a line in, and Enter ends it. It is a
FLAC file in `~/Music/Recordings`, named by the date and time, with what the
input gives: 16 or 24 bits, one channel or two. Left and right choose the
input: a USB sound card or microphone, which is taken by itself if there is
one, the jack's microphone, or the board's. The jack has a headset's
microphone and no line in; for a line, a USB card that has one.

The page is a station's, as on the Tab5: REC for LIVE, and the levels of the
last 40 s, grey until they are recorded. MUTED, and a line through the
microphone, is an input that gives nothing at all.

What was playing is paused, and nothing plays meanwhile. The other pages can be
used; 7's word is red there, and the time. The sleep timer does not end a
recording. It ends by itself, and is kept, if the input is unplugged or the
card has less than 200 MB left. If the power goes, all but the last ten
seconds or so is in the file.

## Radio

Stations come from [radio-browser.info](https://www.radio-browser.info): by
name, by kind, the most voted, the most listened. MP3, AAC, Ogg (Vorbis,
Opus, FLAC) and HLS of the first two play. Pausing lets go of the station;
going on is what is on then. P and N are the stations beside it in its list.

*Add by address* takes a stream's address, then a name for it, or none for
the address's host, and keeps it as K would. Without `http://` it is
`https://`; other kinds are not taken.

The ones kept with K are in `~/Music/stations.m3u`, the Tab5's file, which
may be edited or copied between the two.

## Build and check on a PC

Needs CMake 3.25, Ninja, a C++ compiler, and on Debian and Ubuntu
`libavcodec-dev libavformat-dev libavutil-dev libswscale-dev libcurl4-openssl-dev
libsdl2-dev libfreetype-dev libpng-dev zlib1g-dev libssl-dev libsystemd-dev`. `build/pc/defeatist` is then the app in a window.

    cmake -S . -B build/pc -G Ninja
    cmake --build build/pc
    ctest --test-dir build/pc --output-on-failure

Add `-DDEFEATIST_SANITIZE=ON` for ASan and UBSan, `-DDEFEATIST_TSAN=ON`
for ThreadSanitizer. With `libasound2-dev`, `tools/unplug-test.sh` plays
to a made-up USB card and pulls it out, `tools/mpd-test.sh` has the Tab5's
`mpdcheck.py` try every verb of MPD's, and `tools/screenshots.sh` takes
the pictures.

## Build for the board

Needs `gcc-aarch64-linux-gnu` and `g++-aarch64-linux-gnu`. The first
configure downloads M5Stack's sysroot (435 MB) into `.cache/`;
`-DCM0_SDK_ROOT=<folder>` uses one you have.

    cmake -S . -B build/cp0 -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/toolchains/cp0-aarch64-linux-gnu.cmake
    cmake --build build/cp0

The package is made by GitHub: a pushed `v*` tag tests, builds, installs it
once on a Debian 13, and adds it to the tag's release, as a prerelease if
the tag has a suffix (`v0.9.0-pre1`). The workflow can also be run by hand,
on any branch.

On the board, `sudo apt install ./defeatist-music-player_*_arm64.deb`, by
which apt also fetches libavcodec. `defeatist-music-player-play <folder or
station's URL>` is the player without its screen, for a terminal
(`defeatist_play` in a PC build).

To put it in the CardputerZero's store, with `czdev` of
[AppBuilder](https://github.com/CardputerZero/CardputerZero-AppBuilder), from
this folder, where `app-builder.json` has the store's page:

    czdev login
    czdev publish --deb <the .deb of a release>
    czdev publish --meta-only       # later, the page alone

`czdev` pushes with git over SSH, so GitHub needs a key of yours. The first
time, the store asks for a video of the app on a device, in the pull request.
AppBuilder's *Build DEB Package* does not build this: it knows only SCons, and
its package would name none of the libraries and start the player at boot.

To check the decoder there, copy `build/cp0/decode_check` and `../m5tab5/test_audio_files` to the
board, then:

    ./decode_check test_audio_files             # every format, and seeking
    ./decode_check -f test_audio_files/*.ape    # how fast, as a multiple of real time

`DEFEATIST_LOG=3` before either prints the decoder's log.

If the sound skips, start the player in a terminal: *likely a skip* there says
when, where in the track and for how long the device was not given any. With
`DEFEATIST_LOG=3` it says too whether its thread is realtime, for which the
package recommends `rtkit`.

## What is whose

- `../m5tab5/main`: the decoder and its seeking, shared with the Tab5.
- `src/codec`: `esp_audio_codec`'s calls, on libavcodec.
- `src/engine`: playback. `src/net`: stations,
  podcasts and their directories, on libcurl. `src/platform`: the sound card, keys, status.
- `src/app`, `src/ui`: the screen.
- `src/web`: the page for a browser and its server, on OpenSSL. The page is
  the Tab5's: after a change to its `remote.html`, run `tools/web_page.py`.
- `src/mpd`: what the Tab5's MPD server and library stand on here.
- `src/idf`: what the Tab5's files use of ESP-IDF, on Linux.
- M5Stack's, MIT (`LICENSE.template`): `cmake/toolchains`, with one addition
  marked in it; and by way of lothesome-audio-analyzer, `src/config`,
  `src/ui/store_assets`, and `linux_input`, `device_status` and
  `screenshot_service` in `src/platform`.
- errant-moving-map's: `backlight` in `src/platform`.

libcurl is the system's. So are libavcodec, libavformat and libswscale, linked and
not included: Debian's build is
GPL, so it is never part of our package.
