"""Reject drift in the player config and in the native overlay recipe.

The player config must equal the developer one, netplay and renderer hook
metadata included. The overlay recipe must stay original-disc facts: addresses,
sizes, hashes and loader words, with no private cache and no shipped compiler.

With --build-dir, also require the built program to be the one the netplay
catalog (src/mods/v82_host_profile.cpp) was qualified for. A moved engine or
compiler would otherwise build cleanly and refuse netplay on the player's PC.
"""
import argparse
import json
from pathlib import Path
import re
import struct
import sys
import tomllib

ROOT = Path(__file__).resolve().parent.parent


def check_overlays():
    release = tomllib.loads((ROOT / 'packaging/release.toml').read_text(encoding='utf-8'))
    if release['aot'] != dict(mode='cache', profile='aot/overlays.json', cps=False) or \
            release['overlay_toolchain'] != dict(ship=False):
        raise SystemExit('Release overlays must be compiled from aot/overlays.json, with no compiler in the package')
    profile = json.loads((ROOT / release['aot']['profile']).read_text(encoding='utf-8'))
    menu = [image for image in profile['images'] if image['files'] == ['SHELL/SHELL.DLL']]
    if not menu or not menu[0]['placements']:
        raise SystemExit('The overlay profile lost the menu and movie module')

    def longest(value):
        if isinstance(value, dict):
            return max(map(longest, value.values()), default=0)
        if isinstance(value, list):
            return max(map(longest, value), default=0)
        return len(value) if isinstance(value, str) else 0
    if longest(profile) > 128:
        raise SystemExit('The overlay profile holds more than facts; never commit module bytes')
    print('Overlay profile holds original-disc facts only')


def check():
    dev = tomllib.loads((ROOT / 'game.toml').read_text(encoding='utf-8'))
    player = tomllib.loads((ROOT / 'packaging/release/game.toml').read_text(encoding='utf-8'))
    dev.pop('audit', None)
    dev.get('runtime', {}).pop('debug_port', None)
    if player != dev:
        raise SystemExit('Player config differs beyond the permitted audit/debug removal')
    print('Player config matches all gameplay, codegen, controller and netplay settings')


def netplay_pins(source, platform=sys.platform):
    """The execution, compiler and BIOS the netplay catalog accepts on this platform."""
    def one(pattern):
        found = re.findall(pattern, source)
        if len(found) != 1:
            raise SystemExit(f'The netplay catalog must state exactly one {pattern}')
        return found[0]
    pins = dict(execution=one(r'#define V82_HOST_EXECUTION "([0-9a-f]{64})"'),
                compiler=one(rf'#define V82_HOST_ABI "{"win64-mingw" if platform == "win32" else "linux-gnu"}-gcc([0-9.]+)"'),
                bios=one(r'#define V82_HOST_BIOS_WORDSUM 0x([0-9a-f]{8})u'))
    major, minor, patch = pins['compiler'].split('.')
    if f'__GNUC__ == {major} && __GNUC_MINOR__ == {minor} && __GNUC_PATCHLEVEL__ == {patch})' not in source:
        raise SystemExit('The netplay catalog names a compiler that it does not accept')
    revision = one(r'#define V82_HOST_REVISION (\d+)')
    if f'"/v{revision};abi=' not in source or f';bios=OPENBIOS:{pins["bios"]};' not in source:
        raise SystemExit('The netplay policy text does not name its own revision and BIOS')
    return pins


def check_netplay_build(build, source=None):
    pins = netplay_pins(source or (ROOT / 'src/mods/v82_host_profile.cpp').read_text(encoding='utf-8'))
    release = tomllib.loads((ROOT / 'packaging/release.toml').read_text(encoding='utf-8'))
    program = release['product']['exe_name']
    execution = json.loads((build / f'{program}.execution.json').read_text(encoding='utf-8'))
    toolchain = '\n'.join(path.read_text(encoding='utf-8')
                          for path in build.glob('CMakeFiles/*/CMakeCXXCompiler.cmake'))
    compilers = set(re.findall(r'set\(CMAKE_CXX_COMPILER_VERSION "([0-9.]+)"\)', toolchain))
    image = (build / 'bios/openbios.bin').read_bytes()
    words = sum(struct.unpack(f'<{len(image) // 4}I', image)) & 0xffffffff
    built = dict(execution=execution['identity'], bios=f'{words:08x}',
                 compiler=compilers.pop() if len(compilers) == 1 else f'one of {sorted(compilers)}')
    stale = [f'{name}: qualified {pins[name]}, built {built[name]}' for name in pins if pins[name] != built[name]]
    if execution['profile'] != 'ENHANCED' or 'set(CMAKE_CXX_COMPILER_ID "GNU")' not in toolchain:
        stale.append('the build is not the enhanced GCC one')
    if stale:
        raise SystemExit('This build would refuse netplay. ' + '; '.join(stale) +
                         '. Repeat the two-peer runs, then update src/mods/v82_host_profile.cpp')
    manifests = list(build.glob('psx_build_manifest/psx-runtime/**/manifest.json'))
    binary = [path for path in (build / program, build / f'{program}.exe') if path.is_file()]
    digest = json.loads(manifests[0].read_text(encoding='utf-8'))['sha256'] if len(manifests) == 1 else ''
    if not digest or len(binary) != 1 or digest.encode() not in binary[0].read_bytes():
        raise SystemExit('The program does not carry its declared build manifest; netplay would be refused')
    print('The built program is the one qualified for netplay')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-dir', type=Path)
    build_dir = parser.parse_args().build_dir
    check()
    check_overlays()
    if build_dir:
        check_netplay_build(build_dir)
