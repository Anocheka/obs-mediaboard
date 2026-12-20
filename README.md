<p align="center"><img src="assets/icon-256.png" width="128" alt="Mediaboard icon"></p>

# Mediaboard

*A third-party plugin for OBS Studio. Not affiliated with or endorsed by the OBS Project.*

An OBS Studio plugin that adds **Mediaboard** docks: play sounds, videos and pictures from a list, with one click, a hotkey or a remote command.

Mediaboard is a fork of [obs-soundboard](https://github.com/cg2121/obs-soundboard) by **cg2121**, extended with many new features. It is released under the same license, GPL-2.0.

## Features

- Sounds, videos and pictures (mp3, wav, flac, ogg, mp4, mov, mkv, webm, png, jpg, webp…)
- Several media at once, or one at a time (with crossfade)
- Per-media volume, fade in / fade out, trim (start / end points), loop
- Row controls: play, pause, stop and loop on each line, progress shown in the row
- Groups: collapsible, can be placed anywhere, fades and scene rules for a whole group
- Scene rules per media or per board: exclude scenes, include only some scenes, play quieter elsewhere, start automatically when a scene comes on
- Videos and pictures are shown over the program output (hidden private scene on its own output channel)
- Seek bar for videos, elapsed / total time next to the gear button
- Several Mediaboards, each in its own dock, with export / import (`.mediaboard` files, media relinked automatically)
- Per-media hotkeys (play, pause, stop)
- obs-websocket vendor `mediaboard` (Bitfocus Companion, Stream Deck…): `GetMediaBoards`, `PlayMedia`, `ToggleMedia`, `StopMedia`, `PauseMedia`, `LoopMedia`, `StopAll`
- 16 languages

## Screenshots

![Live playback status](assets/slide-status.jpg)

![Advanced playback controls](assets/slide-playback.jpg)

## Install

Works with OBS Studio 31 and later (tested on 32.2 and 33.0).

Download the package for your system from the [Releases](../../releases) page and install it like any OBS plugin. On macOS, copy `obs-mediaboard.plugin` to `~/Library/Application Support/obs-studio/plugins/`.

Settings from the original obs-soundboard are picked up automatically.

## Remote control (obs-websocket)

Send `CallVendorRequest` with:

```json
{ "vendorName": "mediaboard", "requestType": "ToggleMedia", "requestData": { "media": "Applause" } }
```

Add `"board": "Mediaboard 2"` to target a specific board.

## Building

Built like any OBS plugin from the [obs-plugintemplate](https://github.com/obsproject/obs-plugintemplate) (CMake, see `.github/workflows`).

## How it was made (AI disclosure)

Mediaboard is a fork of [obs-soundboard](https://github.com/cg2121/obs-soundboard) by cg2121, which provides the base (project structure, build system, the dock, playback and hotkeys).

Everything added in this fork was vibe coded: the code was written by Claude (Anthropic), an AI coding assistant. My part was the one of a product designer: I'm a professional live streamer, I came up with every feature from real shows, decided how each one should behave and feel, and tested each change in OBS 32 and 33 until it was right. The icon and the screenshot slides were made with Gemini (Google).

About 30% of the current source is cg2121's original code; the rest was written with Claude.

Bugs and ideas: please open an issue on GitHub.

## Credits

- Original plugin: [obs-soundboard](https://github.com/cg2121/obs-soundboard) by cg2121.
- The Mediaboard changes were developed with the help of [Claude](https://claude.ai) (Anthropic).

Free to use, share and modify under the GPL-2.0 license (see `LICENSE`).
