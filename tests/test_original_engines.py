"""The importer puts each original car's engine loop first, without the disc."""
from dataclasses import dataclass
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import import_original_cars as cars


@dataclass(frozen=True)
class Car:
    sounds: tuple


def main():
    exe = bytearray(0x800 + cars.V8_PHRASES - 0x80010000 + 13)
    struct.pack_into("<I", exe, 0x18, 0x80010000)
    exe[-13:] = bytes(cars.ORIGINAL_PHRASES)
    engines = [(dict(pitch=0x2E7 if i == 12 else 0x400, adpcm_base64="engine%d" % i),) for i in range(13)]
    cars.upstream.V8_COCKPITS = None
    cars.upstream.decode_sounds = lambda path, index: engines[index]
    source = tuple(Car(tuple("car%d sound%d" % (i, n) for n in range(4))) for i in range(13))
    result = cars.connect_engines(source, bytes(exe))
    for i, car in enumerate(result):
        assert car.sounds[0] == dict(pitch=0x400, adpcm_base64="engine%d" % i)
        assert car.sounds[1:] == source[i].sounds
    exe[-1] ^= 1
    for broken in (lambda: cars.connect_engines(source, bytes(exe)),
                   lambda: cars.connect_engines((Car(("only one",)),), bytes(exe[:-1] + b"\1"))):
        try:
            broken()
        except ValueError:
            continue
        raise AssertionError("changed original data accepted")


main()
