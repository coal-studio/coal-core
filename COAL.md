# Coal

Coal is a Windows streaming and recording app built on the OBS Studio engine
(fork of OBS Studio 33.0.3). It keeps everything OBS does under the hood
(capture, encoding, streaming, recording, replay buffer, scenes, audio) and
adds its own look, branding and creator features on top.

Website: https://coalstudio.gg

## What is different from OBS so far

| Area | Change |
| --- | --- |
| Name | App, window title, installer metadata and user-facing text say "Coal" |
| Layout | Streamlabs-style: left navigation bar (Editor, Clips, Overlays, Alerts, Settings), big preview, Scenes, Sources and Audio Mixer along the bottom, full-height Chat panel on the right, footer with Record and Go Live (`frontend/widgets/OBSBasic_Coal.cpp`). OBS's Controls and Transitions docks are hidden by default and can be shown from the Docks menu |
| Theme | New default theme **Molten** (`frontend/data/themes/Coal_Molten.ovt`): charcoal black with molten orange accents |
| Icon | Coal icon set (`branding/`), wired into the Windows `.ico`, tray and window icons |
| Settings folder | Coal stores its settings in `%APPDATA%\coal\` instead of `%APPDATA%\obs-studio\`, so it never touches an existing OBS install |
| Plugins | Third-party plugins load from Coal's own plugin folder (`%ProgramData%\coal\plugins`), not OBS's |
| Updates | OBS's auto-updater and "What's New" are switched off (they would download OBS builds). Coal will get its own updater later |
| Help menu | OBS website, Discord, log upload, release notes, repair and update entries removed |
| About | Shows Coal, version 0.1, and credits the OBS Studio engine |

Everything else (scenes, sources, filters, settings) is stock OBS and works the
same. Clips, Overlays and Alerts in the left bar show a "coming soon" message
for now; the Chat panel shows your Twitch, Kick or YouTube live chat: pick the platform,
enter your channel (or paste your YouTube live link) and press Show chat. It
remembers your choice. Chat needs the built-in browser (CEF), which the Windows
build includes.

![Coal layout](branding/screenshot-layout.png)

## Building on Windows

Requirements (one time):

1. **Visual Studio 2026** (Community is fine) with the "Desktop development with C++" workload
   and the Windows 11 SDK. OBS 33's Windows preset uses the Visual Studio 2026 generator.
2. **CMake 4.2 or newer** (https://cmake.org/download/), added to PATH. Older CMake versions
   don't know the Visual Studio 2026 generator.
3. **Git for Windows**.

Build:

```powershell
cd path\to\coal
cmake --preset windows-x64
cmake --build --preset windows-x64 --config RelWithDebInfo
```

The first configure downloads OBS's prebuilt Windows dependencies (FFmpeg, Qt6,
x264 and so on) automatically, which takes a few minutes. The built app ends up in:

```
build_x64\rundir\RelWithDebInfo\bin\64bit\obs64.exe
```

Run that `obs64.exe`. It opens as Coal with the Molten theme.

### Browser sources (needed later for overlays and alerts)

Coal's overlays and alerts will run as browser sources, which need the
Chromium Embedded Framework. OBS's Windows preset pulls CEF automatically; if
browser sources are missing, check the CMake output for `ENABLE_BROWSER`.

### Tip: let Claude Code do it

Open this folder in Claude Code on your PC and say:

> Read COAL.md and CLAUDE.md, install anything missing, then build Coal for
> Windows and run it.

## Submodules

This source already contains the `obs-websocket`, `obs-browser` and
`libdshowcapture` submodules. If you clone from git instead of using the zip:

```
git submodule update --init --recursive
```

## License

Coal is a fork of OBS Studio and is licensed under the GNU GPL v2 or later
(see `COPYING`). If you distribute Coal, you must also make its full source
code available under the same license. Charge for cloud services and content
(AI clipping, overlay packs), not for the app itself. "OBS" and "OBS Studio"
are trademarks of the OBS Project; Coal must not use them as its name.
