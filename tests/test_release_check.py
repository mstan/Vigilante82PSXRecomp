"""A build that would refuse netplay must fail the release check, pin by pin."""
import json
from pathlib import Path
import struct
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
from check_release_config import check_netplay_build, netplay_pins  # noqa: E402

SOURCE = (ROOT / 'src/mods/v82_host_profile.cpp').read_text(encoding='utf-8')
PINS = netplay_pins(SOURCE)
MANIFEST = 'ab' * 32


def build(root, execution=PINS['execution'], compiler=PINS['compiler'], family='GNU', bios=PINS['bios'],
          carried=MANIFEST):
    name = 'Vigilante82PSXRecomp'
    for directory in ('CMakeFiles/4.2', 'bios', 'psx_build_manifest/psx-runtime/Release'):
        (root / directory).mkdir(parents=True)
    (root / f'{name}.execution.json').write_text(json.dumps(dict(profile='ENHANCED', identity=execution)))
    (root / 'CMakeFiles/4.2/CMakeCXXCompiler.cmake').write_text(
        f'set(CMAKE_CXX_COMPILER_ID "{family}")\nset(CMAKE_CXX_COMPILER_VERSION "{compiler}")\n')
    (root / 'bios/openbios.bin').write_bytes(struct.pack('<2I', 1, (int(bios, 16) - 1) & 0xffffffff))
    (root / 'psx_build_manifest/psx-runtime/Release/manifest.json').write_text(json.dumps(dict(sha256=MANIFEST)))
    (root / f'{name}.exe').write_bytes(b'\0' + carried.encode() + b'\0')
    return root


def refusal(source=SOURCE, **changes):
    with tempfile.TemporaryDirectory() as directory:
        try:
            check_netplay_build(build(Path(directory), **changes), source)
        except SystemExit as error:
            return str(error)
    return ''


assert refusal() == ''
assert 'execution: qualified' in refusal(execution='0' * 64)
assert 'compiler: qualified' in refusal(compiler='99.1.0')
assert 'not the enhanced GCC one' in refusal(family='Clang')
assert 'bios: qualified' in refusal(bios='00000002')
assert 'build manifest' in refusal(carried='')
assert 'does not accept' in refusal(SOURCE.replace('-gcc' + PINS['compiler'], '-gcc99.1.0'))
assert {netplay_pins(SOURCE, name)['compiler'] for name in ('win32', 'linux')} == {'15.2.0', '13.3.0'}
assert 'revision and BIOS' in refusal(SOURCE.replace(f';bios=OPENBIOS:{PINS["bios"]};', ';bios=OPENBIOS:0;'))
print('Release check refuses every build that would refuse netplay')
