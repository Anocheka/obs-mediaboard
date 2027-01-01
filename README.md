# Mediaboard

*A third-party plugin for OBS Studio. Not affiliated with or endorsed by the OBS Project.*

Mediaboard adds docks to OBS Studio where you keep the sounds, videos and pictures of your show, and play each one with a click, a hotkey or a remote command.

![Mediaboard in OBS Studio: scenes on the left, the Mediaboard dock with its tabs and groups, a lower third and a video playing in the program](docs/images/overview.png)

Created by Anocheka, modified by AI. Mediaboard is a fork of [obs-soundboard](https://github.com/cg2121/obs-soundboard) by **cg2121**, with many new features. It uses the same license, GPL-2.0.

## Contents

- [Play your media](#play-your-media)
- [Three displays](#three-displays)
- [Tabs and groups](#tabs-and-groups)
- [Sound](#sound)
- [Scenes and transitions](#scenes-and-transitions)
- [Boards, settings and files](#boards-settings-and-files)
- [Remote control](#remote-control)
- [Install](#install)
- [Compatible versions of OBS](#compatible-versions-of-obs)
- [Prepare your videos](#prepare-your-videos)
- [How it was made (AI disclosure)](#how-it-was-made-ai-disclosure)
- [Credits](#credits)

## Play your media

![A lower third is started from the board, then the scene changes: the lower third stays on screen](docs/images/play-and-switch-scene.gif)

- Sounds, videos and pictures: mp3, wav, flac, ogg, mp4, mov, mkv, webm, png, jpg, webp and more.
- Videos and pictures are shown over the program output. Pictures with transparent parts, and videos with an alpha channel, stay transparent.
- Play several media at once (the top of the list is in front), or one at a time, with an optional crossfade.
- Each row has its own play, pause, stop and loop buttons, and shows the time left.
- The toolbar shows the number of media playing. Move the mouse over it and it turns into a stop button for all of them.
- The seek bar under the board works before a media starts: place the playhead, then start from there.
- Per media: volume (up to +18 dB), fade in, fade out, trim (start and end points), loop, position and size on the screen.
- Select several media to change them together: volume, fades, loop, scenes, group.
- Add many files at once or a whole folder, by the menu or by drag and drop. You can also drag sources from the Sources list of OBS.
- Undo and redo go through the ones of OBS.

## Three displays

| List | Grid | Filmstrip |
| --- | --- | --- |
| ![List display](docs/images/view-list.png) | ![Grid display](docs/images/view-grid.png) | ![Filmstrip display](docs/images/view-filmstrip.png) |

- Choose the display of each tab with the Display button in the toolbar: list, grid or filmstrip, and their size.
- The size also changes with the handles at both ends of the scroll bar, or with Ctrl (Cmd on macOS) and the mouse wheel.
- Filmstrip: pictures of each video at regular intervals, with its waveform. A still picture is shown once.
- File names (on the filmstrips), album art and file extensions can be hidden.

![The Display menu of a tab](docs/images/display-menu.png)

Move the mouse over a filmstrip to look through the video: a larger picture and its time follow the mouse.

![A larger picture and its time appear above the filmstrip under the mouse](docs/images/hover-preview.png)

## Tabs and groups

![Colored tabs at the top of the board, and a group playing with its time left](docs/images/tabs-and-groups.png)

- Tabs at the top of the board: add one with +, rename it with a double click, give it a color, reorder the tabs.
- Each tab is a small Mediaboard of its own: playback, display, sorting, scenes, monitoring outputs, and its own strip in the Audio Mixer.
- Move media to another tab. Drag a tab to another Mediaboard, or to a side of the dock to split it; drag it back to join them.
- Groups can be collapsed and placed anywhere in the list. Fades and scene rules can be set for a whole group.
- Play a whole group: its media one after the other, in the order of the list, with loop, pause and time left. A double click on the group starts it. The next video is opened ahead, so the scene does not show between two videos.
- Groups can be linked to a folder, and refreshed by hand or when files are added.
- Sort by name, length or type: the whole board or one group.

## Sound

![The volume line of a waveform is pulled down to -10 dB; the peaks follow](docs/images/volume-line.png)

- Pull the volume line on a waveform to change the volume: the peaks follow. A double click puts it back to 0 dB.
- Volumes in decibels or in percent, as you choose in the settings of the plugin.
- One strip per tab in the Audio Mixer of OBS: fader, mute, filters, tracks.
- Monitoring: listen on the monitoring device of OBS, or on one or several audio outputs of the computer, with or without sending the board to the stream.
- A Mediaboard can be the sidechain (ducking) source of the OBS compressor.

## Scenes and transitions

![Right click on a media, Transition, Volume on the scenes: a volume for each scene](docs/images/transition-menu.png)

- Right click on a media, then *Transition > Volume on the scenes*: choose its volume on each scene. It is reached during the transition of OBS, or during the duration you choose.
- When the scene changes, a media can keep its picture and its sound, keep the sound only, keep the picture only, or leave. Set it for a tab (gear > Playback) or for one media.
- Scene rules for a media or a tab: exclude scenes, include only some scenes, play quieter elsewhere, start automatically when a scene comes on.
- On a scene where the board is excluded, nothing shows in the program, and the dock says so.

## Boards, settings and files

![The settings of the plugin](docs/images/plugin-settings.png)

- Several Mediaboards, each in its own dock: *Tools > Mediaboard plugin > Add a new Mediaboard*.
- Export and import `.mediaboard` files, with the tabs you choose. An import can create a new board, replace one or be added to one, with or without its settings. Media are relinked automatically.
- Deleted boards go to a trash shared by all scene collections (*Show trash*).
- *Tools > Mediaboard plugin > Settings*: your own default settings for new Mediaboards.
- Files that are not found are listed in the "Missing files" window of OBS and marked in the board.
- When you add a video with too few keyframes to move the playhead in it, a message says so, with a link to the encoding guide.
- Settings from the original obs-soundboard are picked up automatically.
- 16 languages.

## Remote control

- Hotkeys for each media (play, pause, stop), set with a right click or in the OBS settings, and a hotkey "Mediaboard: Stop all media" for all the boards.
- MIDI controllers: keys, pads and faders, assigned with a "Learn" button (*Tools > Mediaboard plugin > MIDI control*).
- obs-websocket, vendor `mediaboard` (for Bitfocus Companion, Stream Deck and other tools): `GetMediaBoards`, `PlayMedia`, `ToggleMedia`, `StopMedia`, `PauseMedia`, `LoopMedia`, `StopAll`.

Send `CallVendorRequest` with:

```json
{ "vendorName": "mediaboard", "requestType": "ToggleMedia", "requestData": { "media": "Applause" } }
```

Add `"board": "Mediaboard 2"` to target a specific board.

## Install

Download the package for your system from the [Releases](../../releases) page and install it like any OBS plugin.

- **macOS:** copy `obs-mediaboard.plugin` to `~/Library/Application Support/obs-studio/plugins/`, then restart OBS.
- **Windows and Linux:** the packages are built automatically by GitHub Actions.

Before you install a new version, export your scene collection (*Scene Collection > Export*).

## Compatible versions of OBS

Mediaboard needs **OBS Studio 31 or later**.

Version 5.0.0 was tested on:

| System | OBS Studio | What was tested |
| --- | --- | --- |
| macOS 27, Apple silicon | 33.1.0 | Playback, seek bar, tabs, groups, displays, excluding a scene, mixer strips, missing files, closing without memory leak (with a build made before the last fixes) |
| Linux | 33.0.3, 32.2.2 and 31.0.0 | Start, filmstrip, playhead, missing files, monitoring, volume line, closing without memory leak |

Not tested yet: Windows, macOS on Intel, the last fixes on macOS, a real MIDI controller, and the export of several boards that have tabs.

## Prepare your videos

OBS can only move the playhead of a video to a keyframe. To place it wherever you want, a video needs enough keyframes: one per second is enough.

| Media | Recommended encoding |
| --- | --- |
| Full screen video | MP4, H.264, one keyframe per second |
| Video with transparency | MOV, Apple ProRes 4444 with alpha channel |
| Short video, when size doesn't matter | MOV, Apple ProRes 422 |

- [DaVinci Resolve](https://www.blackmagicdesign.com/products/davinciresolve): *Deliver > Custom Export*, H.264, then *Key Frames: Every 25* (the frame rate of the video).
- [Shutter Encoder](https://www.shutterencoder.com/): function *H.264*, then *Advanced features > Set GOP: 25*; or function *Apple ProRes*.

The whole guide is in the plugin, and opens without the internet: *Tools > Mediaboard plugin > Settings > Encoding guide*.

## Building

Built like any OBS plugin from the [obs-plugintemplate](https://github.com/obsproject/obs-plugintemplate) (CMake, see `.github/workflows`).

## How it was made (AI disclosure)

Mediaboard is a fork of [obs-soundboard](https://github.com/cg2121/obs-soundboard) by cg2121, which provides the base (project structure, build system, the dock, playback and hotkeys).

Everything added in this fork was vibe coded: the code was written by Claude (Anthropic), an AI coding assistant. My part was the one of a product designer: I'm a professional live streamer, I came up with every feature from real shows, decided how each one should behave and feel, and tested each change in OBS 32 and 33 until it was right. The icon was made with Gemini (Google). The screenshots are real captures of OBS, with demo media.

The starting point is cg2121's original code; most of the current source was written with Claude.

Bugs and ideas: please open an issue on GitHub.

## Credits

- Audio device playback: [miniaudio](https://github.com/mackron/miniaudio) by David Reid (public domain / MIT-0).
- MIDI: [RtMidi](https://github.com/thestk/rtmidi) by Gary P. Scavone.
- Original plugin: [obs-soundboard](https://github.com/cg2121/obs-soundboard) by cg2121.
- Mediaboard: created by Anocheka, modified by AI.

Free to use, share and modify under the GPL-2.0 license (see `LICENSE`).
