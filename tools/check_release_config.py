"""Reject drift in the player config and in the native overlay recipe.

The player config must equal the developer one, netplay and renderer hook
metadata included. The overlay recipe must stay original-disc facts: addresses,
sizes, hashes and loader words, with no private cache and no shipped compiler.
"""
import json
from pathlib import Path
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


if __name__ == '__main__':
    check()
    check_overlays()
