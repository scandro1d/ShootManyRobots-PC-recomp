# Shoot Many Robots Recomp (v0.1)

An unofficial PC port of the Xbox 360 (XBLA) game **Shoot Many Robots**, made by static
recompilation: the game's PowerPC code is translated to C++ and compiled into a native
Windows program, with the Xbox 360 system, graphics (through Xenia's Direct3D 12 backend) and
sound reimplemented for PC.

**No game files are included.** You need your own copy of the Xbox 360 game. The Builder
turns it into `ShootManyRobots.exe` on your own PC.

## Features
- Native Windows 10/11 executable (Direct3D 12)
- Widescreen, render resolutions up to 4K, FXAA or SMAA anti-aliasing, FSR/CAS scaling, anisotropic filtering
- Windowed, borderless and exclusive fullscreen; VSync; 30 or 60 fps
- Xbox controllers (XInput) and keyboard + mouse, both rebindable in game
- Skip the intro logos with Start / Enter
- Settings menu in game: **F2** (or L3 + R3 on a controller), with a Quit game button.
  Fullscreen: **F11** or **Alt+Enter**

## What you need
1. **Windows 10 or 11, 64-bit**, a Direct3D 12 graphics card, 16 GB of RAM recommended
   (the build uses a lot of memory), and about 3 GB of free disk space.
2. **Your copy of Shoot Many Robots for Xbox 360 (XBLA), extracted.** The XBLA package is a
   single file (a "LIVE"/"CON" container); extract its contents with a tool such as Velocity
   or wxPirs. You need the folder that contains `default.xex` and the `Data` folder.
   The Builder checks that `default.xex` is the version this port was made for.
3. **Visual Studio 2022 Build Tools** (free) from https://visualstudio.microsoft.com/downloads/
   (under "Tools for Visual Studio"). In the installer, select the
   **Desktop development with C++** workload and make sure these are ticked on the right:
   - MSVC v143 build tools
   - Windows 11 SDK (any version)
   - C++ CMake tools for Windows
   - **C++ Clang tools for Windows**

   A full Visual Studio 2022 with the same components works too.
4. **Python 3** from https://www.python.org/downloads/ - tick **"Add python.exe to PATH"**
   during setup.

## Download
Get **ShootManyRobots-Recomp-v0.1.zip** from the [Releases](../../releases) page. It contains
Builder.exe and all the source needed to build the game (no game files).

## Building the game
1. Extract the zip to a short path, for example `C:\Games\ShootManyRobots-Recomp`
   (very long folder paths can break the build).
2. Run **Builder.exe**.
3. **Game folder:** choose your extracted game folder (the one with `default.xex`).
4. **Output folder:** where `ShootManyRobots.exe` should go (default: `ShootManyRobots` next
   to Builder.exe).
5. Click **Build**. It takes roughly 15-45 minutes depending on your PC; most of that is
   compiling the recompiled game code. The log is also saved to `builder_log.txt`.
6. When it is done, click **Play**, or start `ShootManyRobots.exe` from the output folder.

The game keeps reading its data from your game folder (the path is stored in
`smr_game_path.txt` next to the exe), so do not move or delete that folder. Settings
(`smr_settings.toml`), saves (`userdata\`) and a log (`smr.log`) are written next to
`ShootManyRobots.exe`.

You can also build without the Builder, from a command prompt:
```
source\build_game.bat "C:\path\to\game" "C:\path\to\output"
```

## Troubleshooting
- **"Visual Studio ... not installed" / "clang-cl was not found" / "CMake was not found":**
  open the Visual Studio Installer, choose *Modify* on Build Tools 2022, and add the
  components listed above.
- **"Python 3 was not found":** install Python 3 with "Add python.exe to PATH", then start
  the Builder again.
- **"This default.xex is not the version..."**: only one version of the game is supported.
- **The build stops with an out-of-memory error:** run the script by hand with fewer jobs,
  e.g. `source\build_game.bat "<game>" "<output>" 4`.
- If something else goes wrong, `builder_log.txt` has the full output.

## Building from this repository
This repository holds the same source as the `source` folder in the release zip. Instead of
the zip you can clone it (or use *Code > Download ZIP*), install the same requirements, and run:
```
build_game.bat "C:\path\to\game" "C:\path\to\output"
```
To build the Builder itself, run `builder\build_builder.bat` (it uses the C# compiler that
comes with Windows); it puts `Builder.exe` in the `builder` folder. For development,
`build_runtime.bat` rebuilds only the runtime after `build_game.bat` has run once.

The build writes `build\` and `ppc\` (the game's recompiled code). They are made from your
copy of the game, so they are ignored by git: never commit or share them.

## Repository layout
In the release zip these are inside the `source` folder, with `Builder.exe` next to it.

| Path | What |
|-|-|
| `build_game.bat` | The build script the Builder runs |
| `builder\` | The Builder (Windows Forms, C#) |
| `runtime\` | The PC runtime: Xbox 360 kernel/system reimplementation, input, sound, settings, patches |
| `config\` | Recompiler configuration for this game |
| `tools\XenonRecomp\` | The recompiler ([hedge-dev/XenonRecomp](https://github.com/hedge-dev/XenonRecomp), with this project's changes) |
| `tools\xenia-canary\` | Graphics and XMA audio code from [Xenia Canary](https://github.com/xenia-canary/xenia-canary) (with small changes) |
| `patches\` | This project's changes to XenonRecomp and Xenia, as diffs |

This project's own code is under the MIT licence ([LICENSE](LICENSE)). See
[THIRD_PARTY.md](THIRD_PARTY.md) for the third-party licences.
The licence does not cover Shoot Many Robots or any of its assets.

## Disclaimer
This is a fan project, not affiliated with or endorsed by Demiurge Studios, Ubisoft or
Microsoft. Shoot Many Robots and its assets belong to their owners. Do not ask for or share
game files.
