"""Derive aot/overlays.json: which disc modules the release compiles, and where.

    python tools/overlay_profile.py --cue "<complete sequel.cue>" --write
    python tools/overlay_profile.py --cue "<complete sequel.cue>" --check

The game's 38 .DLL files are relocatable. 80014E50 reads one with 80018384,
applies its trailing relocation list at the address the heap returned and
shrinks the block, so a module's address is a fact about the heap, not about
the file. SHELL.DLL (title, menus and the MDEC movie player) is always the
third heap block, which fixes its addresses from disc data alone:

    heap top     80200000 - *(gp+61C) - 8 (end mark of 80052020), or 80800000
                 for the heap src/mods/v82_combined_plugin.cpp gives content mods
    block 1      the disc directory, 20 bytes per file and folder (80018AA0)
    block 2      QUEST.BIN in whole sectors at boot (800324FC, 80018384); only
                 its first section once that size is known, so after every
                 match (8003265C, 800324B4)
    block 3      the menu module, in whole sectors

Both allocators cut from the end of a free block and round up with an 8-byte
header, so each address is plain subtraction. The content menus are larger
than the original menu but use the same number of sectors, so one address
serves both. Functions they change are excluded and stay interpreted.

The other 37 modules (arenas, vehicles, LOAD.DLL) load for a match. Their
addresses follow from the random set of opponents and everything allocated
before them, so no address is a fact of the disc. They are listed as checks
only and stay interpreted.

The output holds addresses, sizes, hashes and instruction words that identify
the loader. It never holds module bytes.
"""
import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import struct
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'tools'), str(ROOT / 'tools/third_party'),
                str(ROOT / 'tools/third_party/combined'), str(ROOT / 'psxrecomp-v4/tools')]
import dreamland_menu  # noqa: E402
import vehicle_menu  # noqa: E402
from media_inputs import read_file, verified_volume  # noqa: E402
from mips_tagged_relocations import parse, relocate  # noqa: E402

PROFILE = ROOT / 'aot/overlays.json'
CONTENT_HEAP = ROOT / 'src/mods/v82_combined_plugin.cpp'
EXE = 'SLUS_008.68'
SHELL = 'SHELL/SHELL.DLL'
TEXT = 0x80010000
GP = 0x8006A7F0
DATA_TRACK_SHA256 = '3d566e609c6f3917a33c1c432bcad760b4aee5afd87f734430e48ba467d4d3ba'
RETAIL_TOP, CONTENT_TOP = 0x80200000, 0x80800000

# The instructions the model above rests on.
LOADER_WORDS = (
    0x80011568, 0x8001156C,              # gp
    0x80014FFC, 0x80015000, 0x80015018, 0x80052034,  # heap top, reserve, end mark
    0x8005206C, 0x80052084, 0x800520B0, 0x800520B4, 0x800520C4,  # cut from the block's end
    0x80018AC4, 0x80018AE4, 0x8001895C, 0x80018960, 0x80018968,  # block 1
    0x80032500, 0x80032658, 0x8003265C, 0x80032664, 0x80032668, 0x8003266C,  # block 2
    0x800324B4, 0x800324C4,
    0x800183A8, 0x800183AC, 0x800183B0,  # whole sectors
    0x800183D0,                          # shrink to the file size
    0x800135F0, 0x800135F4, 0x800135FC, 0x80013604,  # load the menu, call its export
    0x80014E58, 0x80014EE4, 0x80014EF0, 0x80014F0C, 0x80014F20,  # relocation kinds
    0x80014F38, 0x80014F3C,              # keep the image, drop the list
    0x800331F4, 0x80033578,              # vehicles and LOAD.DLL use 80014E50 too
)
CONTENT_REASON = 'Changed by the content menus (tools/vehicle_menu.py, tools/dreamland_menu.py)'
CONTENT_FUNCTIONS = ((0x458C, 0x57C), (0x4B08, 0x864), (0x5440, 0xACC), (0x669C, 0x1438),
                     (0x7AD4, 0x1074), (0xEDB0, 0xE18), (0x105D4, 0x428))
CARD_REASON = 'Memory-card library patch of the BIOS; the BIOS may rewrite it before it runs'
CARD_FUNCTIONS = ((0x12110, 0x44), (0x12280, 0x70))


def sectors(size):
    return (size + 2047) & ~2047


def block(size):
    """Bytes one allocation takes from the heap, header included."""
    return (size + 15) & ~7


def word(data, address):
    return struct.unpack_from('<I', data, 0x800 + address - TEXT)[0]


def excluded(image, base, functions, reason):
    return [dict(start=hex(base + at), end=hex(base + at + size), reason=reason,
                 sha256=hashlib.sha256(image[at:at + size]).hexdigest()) for at, size in functions]


def function_edge(image, at):
    """A function starts here: what precedes it is a jump, its slot and padding."""
    jump = lambda i: struct.unpack_from('<I', image, i)[0] & 0xFC1FFFFF == 8
    while at >= 12 and not jump(at - 8) and not any(image[at - 4:at]):
        at -= 4
    return jump(at - 8)


def directory_size(entries):
    folders = {str(parent) for name in entries for parent in PurePosixPath(name).parents}
    return 20 * (len(entries) + len(folders))


def blocks_before_menu(entries, quest):
    """Bytes taken above the menu module: at boot, and after a match."""
    section, = struct.unpack_from('<I', quest, struct.unpack_from('<I', quest, 4)[0] + 0x14)
    directory = block(directory_size(entries))
    return directory + block(sectors(len(quest))), directory + block(section)


def shell_placements(exe, entries, shell, quest):
    if 'HeapHi = 0x80800000u' not in CONTENT_HEAP.read_text(encoding='utf-8'):
        raise SystemExit(f'{CONTENT_HEAP.name} moved its heap; CONTENT_TOP is stale')
    menus = (vehicle_menu.convert(shell), dreamland_menu.convert(shell)[0])
    if len({sectors(len(menu)) for menu in menus}) != 1:
        raise SystemExit('Content menus no longer share one size, so not one address either')
    retail_top = RETAIL_TOP - word(exe, GP + 0x61C) - 8
    before = blocks_before_menu(entries, quest)
    places = [(menu_base(top, first, menu), functions) for top, menu, functions in
              ((retail_top, shell, ()), (CONTENT_TOP, menus[0], CONTENT_FUNCTIONS)) for first in before]
    original = relocate(shell, places[-1][0])[0]
    for menu in menus:
        changed = relocate(menu, places[-1][0])[0]
        for at in range(4, len(original), 4):
            if original[at:at + 4] != changed[at:at + 4] and at < TEXT_END and \
                    not any(lo <= at < lo + size for lo, size in CONTENT_FUNCTIONS):
                raise SystemExit(f'Content menu change at {at:#x} is not in CONTENT_FUNCTIONS')
    for at, size in CONTENT_FUNCTIONS + CARD_FUNCTIONS:
        if not function_edge(original, at) or not function_edge(original, at + size):
            raise SystemExit(f'{at:#x}+{size:#x} is not a whole function')
    result = []
    for base, functions in places:
        image = relocate(shell, base)[0]
        ranges = excluded(image, base, functions, CONTENT_REASON) + \
            excluded(image, base, CARD_FUNCTIONS, CARD_REASON)
        # The content menus change the exported function itself.
        exports = {} if functions else dict(entry_pointer_offsets=[4])
        result.append(dict(load_addr=hex(base), **exports,
                           excluded_ranges=sorted(ranges, key=lambda r: r['start'])))
    return result


TEXT_END = 0x15000  # SHELL.DLL: code before, tables and scratch after


def menu_base(top, first, menu):
    return top - first - block(sectors(len(menu))) + 8


def build(cue):
    volume, entries = verified_volume(cue, 'v82')
    exe = read_file(volume, entries, EXE)
    modules = {name: read_file(volume, entries, name) for name in sorted(entries) if name.endswith('.DLL')}
    checks = [dict(method='words', file=EXE, base=hex(TEXT), file_offset=2048,
                   values={hex(at): hex(word(exe, at)) for at in (*LOADER_WORDS, GP + 0x61C)})]
    for name, data in modules.items():
        image, relocations = parse(data)
        checks.append(dict(method='tagged_relocations', file=name, image_size=len(image),
                           relocation_count=len(relocations)))
    placements = {SHELL: shell_placements(exe, entries, modules[SHELL],
                                           read_file(volume, entries, 'QUEST.BIN'))}
    images = [dict(method='tagged_relocated_files', files=[name], placements=places, allow_missing=True)
              for name, places in placements.items()]
    return dict(schema='psxrecomp AOT methods v1', game_id='SLUS-00868',
                disc_hashes=dict(sha256=DATA_TRACK_SHA256), main_ram_bytes='0x800000',
                expected_records=sum(map(len, placements.values())), strict_bounds=True,
                bios_resident=False, checks=checks, images=images)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--cue', type=Path, required=True)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument('--write', action='store_true')
    action.add_argument('--check', action='store_true')
    args = parser.parse_args()
    text = json.dumps(build(args.cue), indent=1) + '\n'
    if args.write:
        PROFILE.parent.mkdir(exist_ok=True)
        PROFILE.write_text(text, encoding='utf-8', newline='\n')
    elif PROFILE.read_text(encoding='utf-8') != text:
        raise SystemExit(f'{PROFILE.name} is stale; run tools/overlay_profile.py --write')
    print('Overlay profile matches the original disc')


if __name__ == '__main__':
    main()
