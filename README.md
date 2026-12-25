# Defeatist Music Player

A music player for small M5Stack hardware that plays your files as they
are. Don't convert them first.

![](screenshots/IMG_20261001_151110_126.jpg)

## The players

| | [M5Stack Tab5](m5tab5/README.md) | [CardputerZero](cardputerzero/README.md) |
| --- | --- | --- |
| Runs on | ESP32-P4, ESP-IDF 6.1 | Linux, on the board's own system |
| Controls | Touch screen, on-screen keyboard | Its keyboard |
| Status | Runs on the board | Builds and runs on a PC; not yet tried on a board |
| Folder | [`m5tab5/`](m5tab5/) | [`cardputerzero/`](cardputerzero/) |

Both players share the same decoders, playlist, MPD server, web page,
podcasts and internet radio. The CardputerZero builds the Tab5's own source
files from `m5tab5/main`, so a change there reaches both.

Each player's README covers what it does, what it can't do, and how to
build it:

- **[m5tab5/README.md](m5tab5/README.md)**, also in
  [简体中文](m5tab5/README.zh-CN.md) · [日本語](m5tab5/README.ja.md) ·
  [Español](m5tab5/README.es.md) · [Português](m5tab5/README.pt.md) ·
  [Français](m5tab5/README.fr.md) · [Italiano](m5tab5/README.it.md)
- **[cardputerzero/README.md](cardputerzero/README.md)**

## What they have in common

- Many formats, with fallbacks: MP3, FLAC, Ogg Vorbis and Opus, WAV, AIFF,
  MP2, AAC and MP3 in MP4 (audiobooks with their chapters,
  and a film's sound), WavPack, APE, DSD (DSF and DFF), MIDI on an FM synth,
  and cue sheets
- Album art, from the file or a `cover.jpg` / `folder.png` beside it
- ReplayGain, measured on the player, with a seek-bar waveform from the same pass
- Gapless playback, crossfade, speed and a set of filters
- Internet radio from [radio-browser.info](https://www.radio-browser.info)
  or by address, kept in `stations.m3u`
- Podcasts, by feed address or through [Podcast Index](https://podcastindex.org)
- Recording to FLAC
- A [Music Player Daemon](https://mpd.readthedocs.io/) server, and an HTTPS
  page for a phone or computer on the same network
- An interface in English, 简体中文, 日本語, Español, Português, Français and
  Italiano

The two players use the same files on the card or drive: `stations.m3u`,
favorites, the `Podcasts` folder and the ReplayGain caches. A card can
move between them.

## Documents

- [m5tab5/ABBREVIATIONS.md](m5tab5/ABBREVIATIONS.md): the short labels on the Tab5's
  screen, and every setting
- [stations.m3u.example](stations.m3u.example): a station list to start from
- [MPD.md](MPD.md) and [MEDIA-INDEX.md](MEDIA-INDEX.md): how the MPD
  server and the media library were planned
- [ARCHITECTURE.md](ARCHITECTURE.md): what the code is, and the history
  of how it got that way

## Contributing

Please open a [GitHub issue](https://github.com/Sudrien/defeatist-music-player/issues)
to comment on features or translations. To contribute code, read
[CONTRIBUTING.md](CONTRIBUTING.md) and [CLAUDE.md](CLAUDE.md).

## Licence

The code is MIT ([LICENSE](LICENSE)). Some libraries and fonts it uses are
under other licences. Each player's README lists them.
