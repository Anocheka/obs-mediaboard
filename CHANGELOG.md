# Changelog

Versions follow MAJOR.MINOR.PATCH. Minimum version of OBS Studio: 31.

## 5.0.0 - 2027-01-01

Going back to 4.0.1 after using tabs keeps every media, but loses which tab each one is in and the loop of the groups.
**Export your scene collection before installing it** (Scene Collection > Export).

### New
- Tabs: each tab is a small Mediaboard, with its own settings, monitoring outputs and strip in the Audio Mixer (rename, color, reorder, mute)
- Drag a tab to another Mediaboard, or to a side of the dock to split it; drag it back to join
- Play a whole group, one media after the other, with loop, pause and time left; double click on the group
- Filmstrip view: pictures of the media at regular intervals, waveform, and a larger picture under the mouse
- Display button in the toolbar: list, grid or filmstrip, and their size (also with the handles of the scroll bar, or Ctrl (Cmd) + wheel)
- Filmstrip of a picture with transparent parts: only the part that can be seen
- Missing files: listed in the "missing files" window of OBS, and marked in the list
- A message when an added video has too few key frames to move the playhead in it
- Settings for new Mediaboards: filmstrip, sizes, fades, sending to the stream
- Drag sources from the Sources list of OBS into a board or a group
- Play / pause and stop buttons next to the time, for the selected media or group
- Hotkey "Stop all media", for all the Mediaboards
- Transition menu of each media: its volume on each scene (Volume on the scenes), reached during the transition of OBS (or the duration you choose)
- When the scene changes: keep the picture and the sound, the sound only, the picture only, or leave. For a tab (gear > Playback), or for one media
- Volume line on the waveforms: drag it, the peaks follow. It moves with the transitions
- Volumes in decibels, or in percent (settings of the plugin)
- Hide the file extensions
- Export / import: choose the tabs

### Changed
- One strip per tab in the Audio Mixer, named "Mediaboard 1 - Tab 1"
- A click on a media never moves the playhead, in any display: it is moved with the seek bar only. In a video, it goes to the closest keyframe, the only places OBS can go to
- Filmstrip on the full height of the row, with the name and the buttons on it (Display > Full height filmstrips); without it, they are on a line under each filmstrip
- Display > Show the file names: to hide them on the filmstrips, which then always have the full height
- Trim is now in the Media submenu
- Stop can always be pressed, on a media and in the toolbar, even when nothing plays
- Text, sizes and tabs follow the appearance settings of OBS (font size, density); contrast of the texts of at least 4:1 with the default theme
- Scroll bar: round ends, and a round handle at each end to change the size
- A still picture is shown once in its filmstrip
- No more red line under the mouse on the filmstrips
- Filmstrip with its line: one frame around both when selected, and both light up under the mouse
- New Mediaboards: filmstrip, and no file extensions
- Better contrast for the buttons that are off and the volume line
- Message about keyframes: shorter, with an encoding guide for DaVinci Resolve and Shutter Encoder, that opens without the internet
- Videos and pictures of two tabs: choose which tab is in front, the first one (as before) or the last one
- The tabs are always shown
- Filmstrip at its smallest: still a filmstrip, no longer a list
- Long press on a media (list, grid): a thin volume line under its name, which stays readable
- "Elsewhere, volume" lowers the sound only; videos no longer become transparent
- Number of media playing in the toolbar, from two: under the mouse it turns into stop, and a click stops them all
- Stop on a media that doesn't play, or in the toolbar: its playhead goes back to the start
- Volume of a media: up to +18 dB
- The strip of a new Mediaboard with a single tab has its name, without "Mediaboard - " twice; the strips that exist keep theirs
- No strip in the Audio Mixer for a scene collection that doesn't use Mediaboard
- Yes / No of the questions in the language of OBS
- No volume for the pictures and the videos without sound
- Linked folders, searches and the reading of the files no longer hold the interface
- Technical terms: the same words as in OBS, in each of the 16 languages; the texts that were still in English are translated

### Fixed
- OBS 33: thousands of lines about monitoring in the log
- "Missing files" window opened twice when OBS starts
- The buttons moved down when a picture that plays was selected
- Undo after joining a tab: the Mediaboard comes back at its place
- The scene showed for one or two frames between two videos
- Short burst of sound at the end of a fade out
- The monitoring button of the Audio Mixer erased the outputs chosen in Mediaboard
- Pads of the grid overlapping after a change of size
- After moving the playhead, 0:00 was shown until the media played again (heavy videos: up to two seconds)

### Tested
- Linux: OBS 30.2.3 (all the features), 31.0.0, 32.2.2 and 33.0.3 (start, filmstrip, playhead, missing files, monitoring, volume line, closing without memory leak)
- macOS 27.3.1, Apple silicon, OBS 33.1.0: a build made before the last fixes

### Not tested
- Windows: built, but nobody has tried this version on it yet
- macOS: the last fixes. Intel: built, but not tried
- A real MIDI controller
- Export of several boards that have tabs

## 4.0.1 - 2026-12-31

### Fixed
- No sound on Linux with OBS 31 and 32

## 4.0.0 - 2026-12-31

See the [release notes](https://github.com/Anocheka/obs-mediaboard/releases/tag/4.0.0). Older versions: [Releases](https://github.com/Anocheka/obs-mediaboard/releases).
