# Coal Core

Coal Core is the open-source part of [Coal](https://coalstudio.gg), a Windows streaming app. It is a
modified version of [OBS Studio](https://github.com/obsproject/obs-studio) 33.0.3 and is licensed under
the GNU General Public License, version 2 or (at your option) any later version. See `COPYING`.

Coal is based on OBS Studio. It is not made, endorsed or supported by the OBS Project.

## What's in here

- OBS Studio 33.0.3 (engine, plugins, UI) with Coal's changes. `NOTICE` lists every file Coal changed or added.
- Coal's Molten theme and layout, the mixer, the vertical (9:16) canvas, captions drawing, the chat panel,
  the Go Live window, the updater, and the generic connector Coal uses to talk to Coal Hub.
- The build and installer scripts (`Build Coal.ps1`, `installer/`).

## What's not in here

- **Coal Hub** and the **CoalStudio.gg** service. Coal's own features (AI clips, Coaly, overlays and themes,
  the HUD, the importer, Heat, the App Store and its apps) run in Coal Hub, a separate program that talks to
  Coal Core over a pipe, or on CoalStudio.gg. They are not part of this repository or this license.
- **The Coal name, logos and mascot.** They are trademarks of Coal and are replaced here with plain
  placeholders. See `TRADEMARKS.md`.

## Building (Windows)

1. Install Visual Studio 2022 or 2026 with "Desktop development with C++" and "C++ CMake tools for Windows".
2. Double-click `Build Coal.bat`. The first run downloads OBS's prebuilt dependencies (Qt, CEF, FFmpeg),
   about 1 GB, then compiles. The app lands in the `Coal` folder.

The installer script is `installer/Coal.iss` (Inno Setup). `installer/Release-Coal.ps1` builds and signs
official releases; signing needs Coal's private release key, which is not public. Builds you make yourself
work without it, but they can't use Coal's update channel.

## Source for each release

Each Coal release is tagged in this repository (`v0.5.6`, ...). The tag is the complete source for the
`obs64.exe` and plugins in that release's installer.

## License

GPL-2.0-or-later, like OBS Studio. Third-party components keep their own licenses (see the license files
in `deps/`, `plugins/` and `frontend/data/fonts/`).
