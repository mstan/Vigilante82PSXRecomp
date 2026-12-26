# Building and releasing Vigilante 8: 2nd Offense

Clone the title with its pinned framework and launcher:

```
git clone --recurse-submodules git@github.com:mstan/Vigilante82PSXRecomp.git
```

For an existing clone, run `git submodule sync --recursive` and
`git submodule update --init --recursive`.

## Prepare your own media

Use Python 3.12+ with PyInstaller, NumPy and Pillow, CMake, Ninja and a native
C/C++ compiler. Windows releases use MinGW64. Run the package command with the
same Python interpreter that CMake uses to build the media worker. Install
psxavenc 0.3.1, pinned
source revision `bdc24e897ed09d2fd3d64cdbadc625b0673c76db`, or set its matching
executable through `V82_PSXAVENC` in the CMake cache. The usual Windows location
under `%LOCALAPPDATA%/psxrecomp/tools` is detected automatically.

```powershell
python tools/prepare.py --cue "<complete sequel.cue>" --output "<external media directory>"
```

This extracts the verified USA executable and creates ignored `game.local.toml`.
Its expected SHA-256 is
`9ecfd0a7986cee816ef79284a6635eaadba435183362f8b796f667b8fb5a3eb6`.
The release pipeline generates game/BIOS sources and uses bundled OpenBIOS.

## Cut a release

```powershell
psxrecomp-v4/tools/package_title_release.ps1 --channel public --platform windows --jobs 2
```

```sh
python3 psxrecomp-v4/tools/package_title_release.py package --channel public --platform linux --jobs 2
```

`tools/package_release.py` and `.ps1` are thin aliases. The required channel is
`public` or `playtest`. Playtest artifacts include `-playtest` in the name.
Input Recording defaults to on and Input Display defaults to off in both
channels. The launcher preserves explicit player choices.

The shared pipeline and `packaging/release.toml` own provenance, regeneration,
production compilation, staging and artifact verification. This recipe retains
the qualified portable, unprofiled runtime build; packaging does not launch a
training game. See the framework's
[release documentation](../psxrecomp-v4/docs/RELEASING_A_TITLE.md).

The small V82 post-stage hook first requires the built program to be the one
netplay was qualified for (see below), then adds its verified conversion worker
and notices.
The worker's source/encoder/environment revision must match; game/donor media,
saves and personal settings must not enter a ZIP.

### Netplay qualification

The framework starts netplay only when the title names the exact build its
two-peer runs were made on. `src/mods/v82_host_profile.cpp` pins the execution
identity, the compiler and the OpenBIOS image, and
`cmake/v82_build_manifest.cmake` stamps the declared build inputs into the
program. A moved framework or compiler makes the pin stale, and the packager
then stops with the differing value; so does

```
python tools/check_release_config.py --build-dir <build>
```

To move the pin, first run two peers of the new optimized package in delay and
rollback mode into a **2 PLAYER > VERSUS** match with different inputs, with no
differing state digest. Then update the pins and raise `V82_HOST_REVISION`.

### Native overlays

The package build compiles the game's overlay code from your own disc, as
described by `aot/overlays.json` and the framework's
[AOT guide](../psxrecomp-v4/docs/AOT_SHARDING.md). No earlier cache, capture or
playthrough is an input, and the package contains no compiler.

The profile covers `SHELL/SHELL.DLL`: the title, the menus and the movie player.
The movie player is the one overlay that needs native code to keep full speed.
Its four addresses are the original 2 MB game and the 8 MB content mods, each at
boot and after a match. `tools/overlay_profile.py` derives them from the disc
and explains how. After changing the content menus or the framework, run:

```
python tools/overlay_profile.py --cue "<complete sequel.cue>" --check
```

`--write` rebuilds the profile. It holds addresses, sizes, hashes and loader
words, never module bytes.

The interpreter runs the rest: the arena, vehicle and `LOAD.DLL` modules, whose
addresses depend on the random opponents, and the menu functions the content
menus change.

The Windows ZIP and Linux AppImage are written to `dist` with SHA-256
checksums. Verify each on its target platform and keep one current Windows
ZIP in the shared delivery folder.

## Validation

Run CTest after building. `V82_ORIGINAL_CARS_PACKAGE` selects the original-car
fixture; `V82_DISC` enables the actual-disc checks of the Resident Loading
catalog and the overlay profile.
Distinguish skipped fixtures from passed checks. Actual packaged gameplay,
save/load and netplay results remain in [PLAYTEST.md](PLAYTEST.md).

Use isolated profiles for automated QA, mute background launches and preserve
desktop focus. Product screenshots use `present_shot` and a completed
`present_shot_seq`, which capture final aspect-fitted presentation. A raw VRAM
or pre-fit image does not demonstrate the presented 21:9 view.
