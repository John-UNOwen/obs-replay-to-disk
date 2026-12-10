# Replay to Disk

A disk-backed rolling replay buffer for OBS Studio. It keeps the last 30 seconds to 30 minutes of video and audio in small files on disk, then writes them out as one MP4 when you press a hotkey. It works like OBS's built-in Replay Buffer, except the buffer lives on disk instead of RAM, so a long buffer costs disk space rather than memory.

The buffer runs on its own encoder and its own output. It does not start while OBS is recording, and while it runs, OBS's own Start buttons are grayed (see [OBS recording, streaming and Replay Buffer](#obs-recording-streaming-and-replay-buffer)). When the buffer stops, or OBS exits, the buffered files are deleted.

This plugin was built with AI assistance.

![The Replay to Disk settings dialog](docs/images/settings-dialog.png)

## Requirements

- Windows x64 with OBS Studio 33.0 or newer. The plugin is built against OBS 33.0.1. An OBS plugin that reports an older libobs API also loads on future OBS versions, so newer OBS releases need no special build of this plugin. OBS 32 and older refuse to load it (OBS logs a failed-to-load-plugin line).
- Nothing else. The zip carries the FFmpeg DLLs the plugin needs inside the plugin folder, so it does not depend on the FFmpeg that ships with your OBS.

## Install

1. Close OBS.
2. Download `obs-replay-to-disk-<version>-windows-x64.zip` from the [releases page](https://github.com/John-UNOwen/obs-replay-to-disk/releases). Each release carries one such zip, built by GitHub Actions from a version tag, with SHA-256 checksums listed in the release notes.
3. Unzip, and copy the whole `obs-replay-to-disk` folder into `%ProgramData%\obs-studio\plugins\` (create the `plugins` folder if it does not exist). You should end up with `%ProgramData%\obs-studio\plugins\obs-replay-to-disk\obs-replay-to-disk.dll`, the FFmpeg DLLs next to it, and `obs-replay-to-disk\data\locale\en-US.ini`. The DLL sits directly in the plugin's folder. OBS 33 flags the older `bin\64bit` nesting and `C:\Program Files\obs-studio\obs-plugins\64bit` as "Legacy" in its Plugin Manager, and plugins there stop loading in OBS 34.
4. Start OBS. To check that it loaded, open Help > Log Files > View Log Files and look for `[obs-replay-to-disk] plugin loaded successfully (version 0.4.0)` and `[obs-replay-to-disk] avformat 62.12.102`.

To uninstall, remove the `%ProgramData%\obs-studio\plugins\obs-replay-to-disk` folder and restart OBS. Your saved clips and recordings are not touched.

## Save your first clip

1. Open Tools > Replay to Disk and click Start Buffer. The dot next to the state turns green.
2. In Settings > Hotkeys, bind "Replay to Disk: Save" (filter for "Replay to Disk").
3. Press the hotkey, or click Save Replay in the dialog. The clip is written to the output folder as `Replay_<date>_<time>.mp4`. With the default settings that is your OBS recording folder.

## Controls

- Two hotkeys in Settings > Hotkeys: "Replay to Disk: Save" and "Replay to Disk: Start/Stop Buffer". Bindings are saved per OBS profile.
- The settings dialog at Tools > Replay to Disk. Its top row has a state dot (grey off, green buffering, blue saving, amber starting or stopping), the state with buffered time and disk use, and the Start Buffer (or Stop Buffer) and Save Replay buttons. Lines for the last saved file and the last error appear under it when there is something to show.
- An optional dock with the same status and buttons: Docks > Replay to Disk.

### When Save can run

Save Replay is disabled until the first segment has closed, a few seconds after Start Buffer. Until then the dialog says "Nothing buffered yet: Save is available once the first segment closes."

A Save that cannot run plays the error beep (the Save sound setting) and writes the reason to the Last error line, so the hotkey never fails silently. The reasons are:

- the buffer is off or starting,
- a save is already running,
- no readable segment is ready yet,
- with "Each save covers" set to "Since last save", nothing new is buffered since the last save ("nothing new buffered since the last save").

Pressing the Save hotkey in the first seconds still runs the save. It forces a split and writes the short segment when one closes within 3 s, or reports why it could not: a split before the first keyframe fails with "no video keyframe found", and no closed segment within 3 s gives "nothing buffered yet".

### OBS recording, streaming and Replay Buffer

The buffer and OBS's own recording do not overlap. While an OBS recording runs, the buffer refuses to start:

- In the dialog, the reason shows in the error line for 8 s.
- From the Start/Stop Buffer hotkey with the dialog closed, the same text appears as a Windows notification from the OBS tray icon (the tray icon is on by default, Settings > General).
- The dock shows the text for 8 s while the buffer stays off, and clears it as soon as a start succeeds.

While the buffer runs, OBS's Start Streaming, Start Recording and Start Replay Buffer buttons are grayed, so outputs cannot stack up by accident. A button stays live when its output is already running (for example a stream started before the buffer), so you can always stop it. OBS hotkeys and the tray menu bypass this: recording or streaming started by hotkey still runs alongside the buffer.

## Settings

Everything is set in the dialog (Tools > Replay to Disk). Below the status row it has four sections: Buffer, Files, Video and audio, and Process watcher. Click a section title to collapse or expand it. A collapsed section shows a one-line summary of its values. OBS remembers which sections are open (in its `user.ini`, section `[ReplayToDisk]`), and Process watcher starts collapsed. When Apply refuses a value, it opens that value's section first.

The values are stored in `settings.json` under `plugin_config/obs-replay-to-disk/` in OBS's config folder (normally `%APPDATA%\obs-studio\plugin_config\obs-replay-to-disk\settings.json`). These are the settings, in dialog order:

| Setting | Default | Notes |
|---|---|---|
| **Buffer** | | |
| Length | 30 min | 30 s to 30 min. The disk estimate is shown next to it, and its tooltip adds the extra space a full-window save needs |
| Each save covers | Full window | or only the footage since the previous save |
| Autostart | off | start the buffer when OBS finishes loading |
| Save sound | on | system beep when a save finishes, or when a Save request cannot run |
| **Files** | | |
| Buffer folder | OBS recording folder + `/.rolling-replay-buffer` | the plugin only ever deletes its own `rrseg_*.mkv` files here |
| Output folder | OBS recording folder | where `Replay_*.mp4` files are written. It is created at buffer start if missing, and it cannot be a drive root |
| File name | `Replay_%CCYY-%MM-%DD_%hh-%mm-%ss` | OBS's filename format codes, with no `/`, `\` or `:` (spaces are kept). A hand-edited format that still produces such a name falls back to this default |
| **Video and audio** | | |
| Settings from | Manual | or OBS's recording or streaming settings instead of the rows below (see [Settings from OBS](#settings-from-obs)) |
| Video encoder | Automatic | first available of NVENC H.264, AMD HW H.264, Quick Sync H.264 and x264, or any available H.264, HEVC or AV1 encoder you pick |
| Rate control | CBR | CBR or constant quality (VBR is not offered on purpose, OBS's x264 ignores it) |
| Bitrate | 30000 kbps | 1000 to 150000, shown with CBR |
| Quality level | 20 | CQ level, 1 to 51, shown with constant quality |
| Audio tracks | track 1 | any of tracks 1 to 6, at least one |
| Audio bitrate | 160 kbps | 64 to 320, per track (AAC) |
| Extra encoder settings | `{}` | folded by default, and open when it holds something. One JSON object merged into the encoder settings. With Settings from on Manual, Apply refuses text that is not one JSON object OBS can parse. A hand-edited value that fails to parse is logged and ignored at buffer start |
| **Process watcher** | | |
| Apps | empty | watched exe names, comma separated, for example `eldenring.exe, Discord`. `.exe` is optional, and case does not matter |
| Start the buffer when one of these apps starts | off | see [Process watcher](#process-watcher) |
| Point this capture at the app in front | off, none | the window or game capture source the watcher retargets, picked in the dropdown next to the checkbox |

With constant quality, the disk estimate assumes about 50 Mbps. Its tooltip names the selected settings source. With an OBS source it uses the values the buffer will use, not the hidden manual rows.

### Default folders

An empty Buffer folder or Output folder means the OBS recording folder, resolved from the current profile the way OBS resolves it:

- simple output uses `SimpleOutput/FilePath`,
- advanced output uses `AdvOut/RecFilePath`, or `AdvOut/FFFilePath` when the advanced recording type is FFmpeg.

Changing OBS's output mode or recording path takes effect at the next buffer start. After a profile switch, Autostart restarts the buffer with the folders it was last started with.

### Settings from OBS

Settings from is one of OBS recording settings, OBS streaming settings, or Manual. With an OBS source, the video encoder, rate control, bitrate or quality, extra encoder settings, audio tracks and audio bitrate come from OBS's own Output settings, read again every time the buffer starts. The dialog hides the manual rows and shows one grey line with what OBS's settings resolve to (encoder, rate control, audio tracks and bitrate), the same values the next start uses. Everything else always comes from the plugin. Changing OBS's output settings while the buffer runs takes effect at the next buffer start.

OBS's settings map like this:

- Bitrate-based rate controls (CBR, VBR and the like) become CBR at OBS's bitrate.
- CRF, CQP, ICQ and the quality modes NVENC CQVBR and AMD QVBR become constant quality at OBS's level. CQVBR and QVBR hide the bitrate row in OBS and their encoders ignore the stored bitrate, so the buffer follows the quality value.
- Simple-mode recording qualities Small and HQ become quality level 23 and 16.
- Recording set to "same as stream" follows the streaming settings.
- In advanced mode, the x264 options box is inherited as raw x264 options. OBS stores its text in the encoder JSON under the key `x264opts`, and the buffer passes it to the encoder unchanged. OBS's simple-mode x264 options box holds a raw options string, not JSON, so it is not inherited.

These are not inherited:

- Lossless recording. A warning is logged and the encoder is picked automatically.
- An advanced-mode encoder set to NVENC lossless. A warning is logged and the buffer keeps the plugin's own encoder and rate control.
- An advanced-mode recording type of FFmpeg. That output has FFmpeg's own encoder and audio mix, so the buffer logs a warning and keeps the plugin's own encoder, rate control, bitrate, audio tracks and audio bitrate.

### Process watcher

The process watcher is one 2-second scan that runs while OBS is open. Its two options work independently and share the Apps list:

- **Start the buffer when one of these apps starts** fires when an exe from the list first appears while OBS runs and the buffer is off. It only ever starts the buffer. When the app exits the buffer keeps running, and if you stop the buffer while the app runs, it stays stopped until that process starts again. An app that was already running when OBS started does not count as a start.
- **Point this capture at the app in front** needs one window capture or game capture source in your scenes (groups included), picked once in the dropdown next to the checkbox. The dropdown is grayed until the box is ticked. When an app from the list owns the foreground window, the watcher writes that exact window into the source, the same string the source's own window picker writes, with Match priority set to Process so a changing title does not lose the window. Only the foreground moves the source: a listed app that starts in the background never steals the capture, and switching away to Discord or the desktop keeps the last followed app. Alt-tabbing to another listed app moves the source, and moving back moves it back. You can still edit the source by hand. The next switch to a listed app overwrites your pick.

Apply refuses the settings while either option is on and the Apps list is empty, or while Follow is on and no capture source is picked, so an enabled option is never saved doing nothing.

Things to know when following:

- A game started as administrator cannot be followed from a normal OBS (OBS itself shows it as "unknown" too).
- An exclusive-fullscreen game needs a game capture source. Window capture cannot see it.
- Retargeting changes your scene, so a running stream or recording shows the switch too.
- If the followed source is deleted or turned into something other than a capture, the watcher keeps trying. While a listed app is in the foreground, the OBS log repeats the warning (the first few tries every 2 s, then about every 30 s). The follow resumes by itself as soon as a source with the saved id is back in your scenes, or right after you pick a source again in the dialog.

## Side effects

- The buffer keeps OBS's video output busy, so OBS grays out the Video page when you open its Settings during buffering, the same lock a running recording causes. OBS applies that gray-out only when the page opens, and the AutoConfig Wizard and the scene-collection remigrate do not check it at all, so some changes can still reach OBS while the buffer runs. See the matching entry under [Known limits](#known-limits).
- If you record or stream at the same time, the GPU or CPU encodes twice.
- A saved clip can start up to 1 s early, because cuts land on keyframes.
- A saved clip has a constant audio/video offset of a few milliseconds up to about 40 ms. It does not grow over time.

## Disk use

| CBR video bitrate | 30-minute buffer | Peak during a full save |
|---|---|---|
| 20 Mbps | ≈ 4.2 GiB | ≈ 8.4 GiB |
| 30 Mbps (default) | ≈ 6.3 GiB | ≈ 12.6 GiB |
| 50 Mbps | ≈ 10.5 GiB | ≈ 21.0 GiB |

Values are GiB (1024 × 1024 × 1024 bytes). The dialog estimate and the status line in the dialog and the dock use the same unit.

A full save reads and writes the whole buffer once. In rig tests a full-window save on the development machine's SSD took 0.05 s for a 30 s window and 1.5 s for a 7-minute window. A 30-minute save on slower media has not been measured: expect tens of seconds on an SSD and a few minutes on a hard disk.

## Known limits

- Only Quick Sync (Intel) has been machine-tested for the encoder path. NVENC and AMD AMF are supported in the settings and follow the same code path, but are untested. See [docs/manual-tests.md](docs/manual-tests.md).
- HDR is best-effort and untested.
- A/V sync, long saves, low-disk behavior and player compatibility still need a human run through [docs/manual-tests.md](docs/manual-tests.md). Everything that was checked on the development rig is recorded in [docs/STATUS.md](docs/STATUS.md).
- OBS cannot change its video settings while the buffer runs. The video reset OBS needs fails against the buffer, and OBS gives up quietly: it keeps running at the old resolution and frame rate while storing the new values for the next start, and the log gets a "Tried to reset when already active" line. A change can land during buffering through a Settings window opened before the buffer started, the Advanced tab, the AutoConfig Wizard, or a scene-collection remigrate (the remigrate refuses with a "Reset not possible" box). Stop the buffer, change the setting, then start the buffer again.
- Switching profiles is the one change OBS does make while the buffer runs, and the plugin steps aside for it. It stops the buffer before the new profile is applied, bounded at 33 s (a stop, then cancelling a running save, then a forced stop). A save still running when you switch profiles is cancelled: the log gets a "save failed: cancelled" line, with no MP4 and no part file. After the switch the buffer stays stopped unless you turned Autostart on (off by default), so start it again yourself.

## Building

Windows x64 only. Requires Visual Studio Build Tools (2026) with the Desktop C++ workload, CMake 3.28+, and network access on first configure (the build downloads OBS sources and prebuilt dependencies).

```shell
cmake --preset windows-x64
cmake --build --preset windows-x64 --config RelWithDebInfo
cmake --install build_x64 --prefix release/RelWithDebInfo --config RelWithDebInfo
```

The installed plugin lands in `release/RelWithDebInfo/obs-replay-to-disk/`: the DLL, PDB and bundled FFmpeg DLLs at the folder root (the flat OBS 33 plugin layout), and locale files in `data/locale/`.

For the unit tests, configure with `-D ENABLE_TESTS=ON`, build the `test_core`, `test_rename` and `test_ffmpeg_load` targets in the same config, and run `ctest --test-dir build_x64 -C RelWithDebInfo`. CI runs the same three tests on every build.

## License

GPL-2.0-or-later. The release zip redistributes the FFmpeg shared libraries from OBS's build dependencies ([obs-deps](https://github.com/obsproject/obs-deps), FFmpeg source at [ffmpeg.org](https://ffmpeg.org)), which are LGPL- or GPL-licensed. Their sources come from the same two places.
