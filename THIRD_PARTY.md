# Third-party software

This project includes source code from the following projects. Each keeps its own licence,
found in its folder.

| Project | Folder | Licence |
|-|-|-|
| XenonRecomp (hedge-dev, commit ddd128b) | `tools/XenonRecomp/` | MIT (`LICENSE.md`); its `thirdparty/` libraries keep their own licences |
| Xenia Canary (commit 2da2519) | `tools/xenia-canary/` | BSD 3-Clause (`LICENSE`) |
| FFmpeg (Xenia's fork; only libavcodec/libavutil are built, for XMA audio) | `tools/xenia-canary/third_party/FFmpeg/` | LGPL 2.1 or later (`COPYING.LGPLv2.1`, `LICENSE.md`) |
| AMD FidelityFX CAS / FSR | `tools/xenia-canary/third_party/FidelityFX-CAS/`, `FidelityFX-FSR/` | MIT |
| SMAA (Jorge Jimenez et al.; anti-aliasing shader and lookup tables) | `tools/xenia-canary/third_party/smaa/` | MIT (`LICENSE.txt`) |
| Dear ImGui | `tools/xenia-canary/third_party/imgui/` | MIT |
| fmt, xxHash, snappy, toml++, date, cxxopts, utfcpp, xbyak, DirectX-Headers, disruptorplus | `tools/xenia-canary/third_party/` | their own licences (see each folder) |

This project's changes to XenonRecomp and Xenia are already applied in those folders and are
also kept as diffs in `patches/`. To leave out bulk, FFmpeg's `tests/` and `doc/` folders,
FidelityFX-CAS's `sample/` folder, Xenia's `android/` and `docs/` folders and all `.git`
folders were left out of the release.
