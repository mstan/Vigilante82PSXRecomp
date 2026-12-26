"""Conversion checks; optional owner ROM enables the complete reference audit."""
import os
from pathlib import Path
import re
import random
import struct
import sys
import unittest

TOOLS = Path(__file__).resolve().parents[1] / "tools"
sys.path[:0] = [str(TOOLS), str(TOOLS / "third_party/combined"), str(TOOLS / "third_party")]
import dreamland_overlay as port
import port_dreamland_overlay as reference
from v8_n64_level import V8N64Rom
from translate_v8_n64_overlay_code import translate, DREAMLAND_FUNCTIONS


def reference_object_changes(source):
    """Feed actual instruction operands through the unchanged reference rules.

    This is a conversion oracle only, not executable code or another runtime.
    Calls appear after their delay instructions, matching reference emission.
    """
    gpr = reference.GPR_NAMES
    targets = port.engine_targets()
    chunks, memory = [], {}
    for name, start, end in DREAMLAND_FUNCTIONS:
        lines = []
        pending = None
        for at in range(start, end, 4):
            word = port.read32(source, at)
            op, rs, rt, rd = word >> 26, (word >> 21) & 31, (word >> 16) & 31, (word >> 11) & 31
            imm = port.signed16(word)
            addr = f"c.{gpr[rs]}" if imm == 0 else f"(c.{gpr[rs]} + 0x{imm & port.U32:X}u)"
            statement = None
            if op in (0x23, 0x2B):
                method = "LoadWord" if op == 0x23 else "StoreWord"
                statement = f"c.{method}({rt}, m, {addr});"
            elif op in (0x20, 0x21, 0x24, 0x25):
                statement = f"c.{gpr[rt]} = m.ReadU{8 if op in (0x20,0x24) else 16}({addr});"
            elif op in (0x28, 0x29):
                statement = f"m.WriteU{8 if op == 0x28 else 16}({addr}, c.{gpr[rt]});"
            elif op in (8, 9):
                statement = (f"c.CopyRegister({rt}, {rs});" if imm == 0 else
                             f"c.{gpr[rt]} = c.{gpr[rs]} + 0x{imm & port.U32:X}u;")
            elif op == 0 and (word & 63) in (0x21, 0x25) and (rs == 0 or rt == 0):
                statement = f"c.CopyRegister({rd}, {rt if rs == 0 else rs});"
            elif op in (10, 11, 12, 13, 14, 15):
                statement = f"c.{gpr[rt]} = 0u;"
            elif op == 0 and (word & 63) not in {8, 9, 0x11, 0x13, 0x18, 0x19, 0x1A, 0x1B}:
                statement = f"c.{gpr[rd]} = 0u;"
            if statement:
                lines.append(f"        {statement} // pc:{at:X}\n")
                if op in {0x20,0x21,0x23,0x24,0x25,0x28,0x29,0x2B,8,9} and not (op in (8,9) and imm == 0):
                    memory[at] = (rs, imm & 0xFFFF)
            if pending is not None:
                lines.append(f"        Vigilante82PC.func_{pending:08X}(c, m);\n")
                pending = None
            if op == 3:
                target = 0x80000000 | ((word & 0x03FFFFFF) << 2)
                pending = targets.get(target, target)
        chunks.append(f"    public static void {name}(CpuContext c, IMemory m)\n    {{\n" + "".join(lines) +
                      "    }\n    [System.Runtime.CompilerServices.MethodImpl]\n")
    converted = reference.convert_object_layout("".join(chunks) + "\n}\n")
    changes = {}
    for line in converted.splitlines():
        marker = re.search(r"// pc:([0-9A-F]+)", line)
        if marker is None:
            continue
        at = int(marker.group(1), 16)
        if at not in memory:
            continue
        rs, original = memory[at]
        match = re.search(rf"c\.{gpr[rs]} \+ 0x([0-9A-Fa-f]+)u", line)
        value = int(match.group(1), 16) & 0xFFFF if match else 0
        if value != original:
            changes[at] = value
    return changes


class Relocation(unittest.TestCase):
    def test_native_arithmetic(self):
        image = bytearray(32)
        struct.pack_into("<5I", image, 0, 32, 0x24, 0x3C020000, 0x2442FFF8, 0x08000008)
        image.extend(struct.pack("<6I", 4, 9, 0xFFF8, 14, 19, port.U32))
        result = port.relocate(image, 0x80388000)
        self.assertEqual(port.read32(result, 4), 0x80388024)
        self.assertEqual(port.read32(result, 8), 0x3C028039)
        self.assertEqual(port.read32(result, 12), 0x24427FF8)
        self.assertEqual(port.read32(result, 16), 0x080E2008)


def layout(words, **report):
    """A minimal converted overlay: code, then a one-word table, then a stub."""
    code = [0x24000000 | n for n in range((port.CODE_END - port.CODE_START) // 4)]
    code[:len(words)] = words
    table, stub = port.CODE_END, port.CODE_END + 4
    data = bytearray(port.CODE_START) + struct.pack(f"<{len(code)}I", *code)
    data += struct.pack("<3I", port.CODE_START + 8, 0x08000000 | (port.CODE_START + 8) >> 2, 0)
    port.put32(data, 0, len(data))
    data += struct.pack("<3I", table, stub | 3, port.U32)
    return bytes(data), dict(dict(water_trampoline=hex(stub), event_table=hex(table), functions=[
        dict(name="all", offset=port.CODE_START, size=port.CODE_END - port.CODE_START)], trampolines=[
        dict(name="stub", offset=stub, size=8)], continuations=[], pointer_entries=[]), **report)


class LoadDelay(unittest.TestCase):
    START = port.CODE_START

    def words(self, result, count):
        return [port.read32(result, self.START + 4 * n) for n in range(count)]

    def test_event_jump_waits_for_its_target(self):
        # lw v0,(v1); jr v0; nop - then a branch back over the added nop.
        source = [0x8C620000, 0x00400008, 0, 0x1000FFFE, 0]
        data, report = layout(source)
        self.assertEqual(port.load_hazards(data, report), [self.START])
        result, moved = port.add_load_delays(data, report)
        self.assertEqual(self.words(result, 6), [0x8C620000, 0, 0x00400008, 0, 0x1000FFFE, 0])
        self.assertEqual(port.load_hazards(result, moved), [])
        # Table and jump both follow the instruction they named.
        self.assertEqual(moved["event_table"], hex(port.CODE_END + 4))
        self.assertEqual(port.read32(result, port.CODE_END + 4), self.START + 12)
        self.assertEqual((port.read32(result, port.CODE_END + 8) & 0x03FFFFFF) << 2, self.START + 12)
        self.assertEqual(moved["functions"][0]["size"], port.CODE_END - self.START + 4)

    def test_branch_over_an_added_nop_is_longer(self):
        # beq zero,zero,+4; nop; lw v0,(v1); addiu v0,v0,1; target
        data, report = layout([0x10000003, 0, 0x8C620000, 0x24420001, 0])
        result, _ = port.add_load_delays(data, report)
        self.assertEqual(self.words(result, 5), [0x10000004, 0, 0x8C620000, 0, 0x24420001])

    def test_load_leaves_a_delay_slot(self):
        # jal; lw a0,(sp) - the callee may read a0 at once.
        data, report = layout([0x0C000000 | (self.START + 0x40) >> 2, 0x8FA40000, 0])
        result, moved = port.add_load_delays(data, report)
        self.assertEqual(self.words(result, 3)[0], 0x8FA40000)
        self.assertEqual(self.words(result, 3)[1] >> 26, 3)
        self.assertEqual(self.words(result, 3)[2], 0)
        self.assertEqual(port.load_hazards(result, moved), [])

    def test_load_that_cannot_move_is_refused(self):
        # bnez v0; lw v0,(v1) - moving it would change the branch.
        data, report = layout([0x14400002, 0x8C620000, 0, 0, 0])
        with self.assertRaises(ValueError):
            port.add_load_delays(data, report)

    def test_unaligned_pair_needs_no_wait_between_its_halves(self):
        # lwl t0,3(a0); lwr t0,0(a0); sw t0,(a1)
        data, report = layout([0x88880003, 0x98880000, 0xACA80000])
        result, _ = port.add_load_delays(data, report)
        self.assertEqual(self.words(result, 4), [0x88880003, 0x98880000, 0, 0xACA80000])


class OwnerOverlay(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        path = os.environ.get("V82_DREAMLAND_ROM")
        if not path:
            raise unittest.SkipTest("V82_DREAMLAND_ROM is not set")
        cls.source = V8N64Rom(Path(path)).decoded("DREAMLND.DLL")
        cls.intermediate = translate(cls.source, 0x2C0, 0x3208)
        cls.result, cls.report = port.convert_code(cls.source)

    def test_load_delays_change_nothing_but_the_timing(self):
        final, report = port.convert(self.source)
        moves = dict(report["load_delays"]["moves"])
        self.assertEqual(len(port.load_hazards(self.result, self.report)), report["load_delays"]["nops"])
        self.assertEqual(port.load_hazards(final, report), [])
        table = int(self.report["event_table"], 16)
        image_end = port.read32(self.result, 0)
        for base in (port.LOAD_BASE, 0x807536F8, 0x8075FF04):
            old, new = port.relocate(self.result, base), port.relocate(final, base)

            def place(address):
                return base + moves.get(address - base, address - base)
            self.assertEqual(len(new), moves[image_end])
            kept = set()
            for at in range(port.CODE_START, image_end, 4):
                before, after = port.read32(old, at), port.read32(new, moves[at])
                kept.add(moves[at])
                op = before >> 26
                code = at < port.CODE_END or at >= int(self.report["water_trampoline"], 16)
                if not code:
                    self.assertEqual(after, place(before))
                elif op in (1, 4, 5, 6, 7):
                    self.assertEqual(before >> 16, after >> 16)
                    self.assertEqual(moves[at + 4 + 4*port.signed16(before)],
                                     moves[at] + 4 + 4*port.signed16(after))
                elif op in (2, 3):
                    jump = lambda word: 0x80000000 | (word & 0x03FFFFFF) << 2
                    self.assertEqual((op, place(jump(before))), (after >> 26, jump(after)))
                elif at not in {e & ~3 for e, _ in port.relocations(self.result)}:
                    self.assertEqual(before, after)
            for at in range(port.CODE_START, len(new), 4):
                if at not in kept:
                    self.assertEqual(port.read32(new, at), 0)
            # Each relocated high half still pairs with its low half.
            for start in range(4, port.CODE_START, 4):
                if (start, None) in port.relocations(self.result):
                    self.assertEqual(port.read32(new, start), place(port.read32(old, start)))
            highs = {}
            for entry, symbol in port.relocations(self.result):
                at, kind = entry & ~3, entry & 3
                if kind == 1:
                    highs[(port.read32(old, at) >> 16) & 31] = at
                elif kind == 2:
                    low = port.read32(old, at)
                    high = highs[(low >> 21) & 31]
                    resolve = lambda image, h, l: (((port.read32(image, h) & 0xFFFF) << 16) +
                                                   port.signed16(port.read32(image, l))) & port.U32
                    self.assertEqual(place(resolve(old, high, at)), resolve(new, moves[high], moves[at]))
        self.assertEqual(int(report["event_table"], 16), moves[table])

    def test_stress_fixture_offsets(self):
        _, report = port.convert(self.source)
        moves = dict(report["load_delays"]["moves"])
        text = (TOOLS.parent / "src/mods/v82_dreamland_stress.h").read_text()
        fixture = {name: int(value, 16) for name, value in re.findall(r"(\w+)=(0x[0-9A-F]+)", text)}
        self.assertEqual([fixture[n] for n in ("ArenaCallback", "GoodMushroom", "BadMushroom",
                                               "GoodProjectile", "BadProjectile", "OverlayBytes")],
                         [moves[at] for at in (0x63C, 0x1904, 0x1E30, 0x15EC, 0x1B78, port.CODE_END)])

    def test_object_layout_matches_reference(self):
        expected = reference_object_changes(self.intermediate)
        # Locally verified factory return contracts missing from the pinned
        # reference. Keep the remaining conversion audit byte-for-byte strict.
        expected.update({0x11A8: 0x4C, 0x11B0: 0x20,
                         0x183C: 4, 0x1844: 4, 0x1860: 0x48})
        # Both mushrooms configure an object returned by the local spawner;
        # their projectiles' +84 fields refer to the selected target vehicle.
        expected.update({0x16E8: 0x4C, 0x16EC: 0x4C,
                         0x19A8: 0x34, 0x19B8: 0x1C, 0x19BC: 4,
                         0x19C0: 0x34, 0x19CC: 4, 0x19F4: 0x22,
                         0x1A10: 0x28, 0x1A38: 0x2E, 0x1A70: 0x34,
                         0x1C28: 0x4C, 0x1C2C: 0x4C,
                         0x1ED4: 0x34, 0x1EE4: 0x34, 0x1EEC: 0x1C,
                         0x1F24: 0x22, 0x1F44: 0x28, 0x1F6C: 0x2E,
                         0x1FA4: 0x34, 0x1FB8: 9})
        actual = {}
        for patch in self.report["patches"]:
            if patch["reason"] in {"object-layout", "resource-owner", "callback-field"}:
                actual[int(patch["offset"],16)] = int(patch["after"],16) & 0xFFFF
        self.assertEqual(actual, expected)

    def test_effect_fields_preserve_native_lifecycle_header(self):
        # Replay the returned-object field accesses which caused the owner's
        # crash. Ground alignment writes a MATRIX; smoke modifies flags/roll.
        obj = bytearray(0x80)
        struct.pack_into("<I", obj, 0, 0x8004E03C)
        struct.pack_into("<I", obj, 0x10, 0x80622000)
        header = obj[:0x20]
        matrix = struct.pack("<9h", 0x1000, 0, 0, 0, 0x1000, 0, 0, 0, 0x1000)
        matrix_at = port.signed16(port.read32(self.result, 0x11B0))
        obj[matrix_at:matrix_at+len(matrix)] = matrix
        self.assertEqual(obj[:0x20], header)
        self.assertEqual(obj[0x20:0x32], matrix)
        self.assertEqual(port.signed16(port.read32(self.result, 0x11A8)), 0x4C)

        struct.pack_into("<II", obj, 0, 0x8004DE1C, 0x34)
        load = port.signed16(port.read32(self.result, 0x183C))
        store = port.signed16(port.read32(self.result, 0x1844))
        port.put32(obj, store, port.read32(obj, load) | 0x400)
        rotation = port.signed16(port.read32(self.result, 0x1860))
        struct.pack_into("<h", obj, rotation, 0x600)
        self.assertEqual(port.read32(obj, 0), 0x8004DE1C)
        self.assertEqual(port.read32(obj, 4), 0x434)
        self.assertEqual(struct.unpack_from("<h", obj, 0x48)[0], 0x600)

    def test_mushroom_flags_preserve_callback_at_relocated_bases(self):
        # At the compilation probe base, OR 0x20 into the callback happens to
        # be inert. The owner's actual DLL base instead jumps into the middle
        # of the projectile prologue, then loads a bogus return address.
        rng = random.Random(0xD1EA)
        bases = [0x80380000, 0x8075E2B0, 0x8074EF00]
        bases += [0x80380000 + offset for offset in range(0, 0x100, 4)]
        bases += [rng.randrange(0x80300000, 0x807F0000, 4) for _ in range(4096)]
        for base in bases:
            obj = bytearray(0x98)
            callback = base + 0x15EC
            flags = rng.getrandbits(32)
            struct.pack_into("<II", obj, 0, callback, flags)
            load = port.signed16(port.read32(self.result, 0x19BC))
            store = port.signed16(port.read32(self.result, 0x19CC))
            port.put32(obj, store, port.read32(obj, load) | 0x20)
            self.assertEqual(port.read32(obj, 0), callback)
            self.assertEqual(port.read32(obj, 4), flags | 0x20)
        self.assertNotEqual((0x8075E2B0 + 0x15EC) | 0x20, 0x8075E2B0 + 0x15EC)

    def test_both_mushroom_projectiles_use_native_fields(self):
        for offsets in ((0x19B8, 0x19F4, 0x1A10, 0x1A38),
                        (0x1EEC, 0x1F24, 0x1F44, 0x1F6C)):
            self.assertEqual([port.signed16(port.read32(self.result, p)) for p in offsets],
                             [0x1C, 0x22, 0x28, 0x2E])
        for at in (0x19A8, 0x19C0, 0x1A70, 0x1ED4, 0x1EE4, 0x1FA4):
            self.assertEqual(port.signed16(port.read32(self.result, at)), 0x34)
        for at in (0x16E8, 0x16EC, 0x1C28, 0x1C2C):
            self.assertEqual(port.signed16(port.read32(self.result, at)), 0x4C)
        self.assertEqual(port.signed16(port.read32(self.result, 0x1FB8)), 9)

    def test_event_table_and_water(self):
        table = int(self.report["event_table"], 16)
        for base in (0x800A1838, port.LOAD_BASE):
            relocated = port.relocate(self.result, base)
            old = port.relocate(self.intermediate, base)
            expected = [port.read32(old, 0xA8+i*4) for i in range(18)]
            expected.insert(16, base+0x9C8)
            self.assertEqual([port.read32(relocated, table+i*4) for i in range(19)], expected)
            high = (port.read32(relocated, 0x660) & 0xFFFF) << 16
            self.assertEqual((high + port.signed16(port.read32(relocated, 0x664))) & port.U32, base+table)
            water = int(self.report["water_trampoline"],16)
            self.assertEqual(0x80000000 | ((port.read32(relocated, 0x984)&0x3FFFFFF)<<2), base+water)

    def test_callback_base_on_both_control_flow_paths(self):
        for earlier, delay, low in ((0x1AFC,0x1B08,0x1B0C),(0x2050,0x205C,0x2060)):
            for high in (earlier, delay):
                address = ((port.read32(self.result,high)&0xFFFF)<<16) + port.signed16(port.read32(self.result,low))
                self.assertEqual(address,port.HOST_MODEL_EVENT)

    def test_annulled_delay_both_paths(self):
        # The lowering always uses the inverse condition, an inert delay slot,
        # then the original delay followed by the original taken destination.
        lowered = [p for p in self.report["patches"] if p["reason"] == "branch-likely"]
        self.assertEqual(len(lowered), 36)
        for patch in lowered:
            at, old = int(patch["offset"],16), int(patch["before"],16)
            stub = (int(patch["after"],16) & 0x3FFFFFF) << 2
            branch = port.read32(self.result, stub)
            if old >> 26 == 1:
                self.assertEqual(branch >> 26, 1)
                self.assertEqual((branch >> 16) & 31, 3-((old >> 16) & 31))
                self.assertEqual(branch & 0x03E00000, old & 0x03E00000)
            else:
                self.assertEqual(branch >> 26, {0x14:5,0x15:4,0x16:7,0x17:6}[old>>26])
                self.assertEqual(branch & 0x03FF0000, old & 0x03FF0000)
            self.assertEqual(port.signed16(branch), 4)
            self.assertEqual(port.read32(self.result, stub+4), 0)
            self.assertEqual((port.read32(self.result, stub+12)&0x3FFFFFF)<<2, at+4+4*port.signed16(old))
            self.assertEqual((port.read32(self.result, stub+20)&0x3FFFFFF)<<2, at+8)
            self.assertEqual(port.read32(self.result, at+4), 0)


class OwnerMenu(unittest.TestCase):
    def test_relocated_records_and_consumers(self):
        path = os.environ.get("V82_DREAMLAND_SHELL")
        if not path:
            self.skipTest("V82_DREAMLAND_SHELL is not set")
        import dreamland_menu
        source = Path(path).read_bytes()
        result, report = dreamland_menu.convert(source)
        for base in (0x80100000,0x807D3828):
            old, new = port.relocate(source,base), port.relocate(result,base)
            table = report["table"]
            self.assertEqual(new[table:table+18*16],old[0x15BE8:0x15BE8+18*16])
            for high, low in ((0x47C0,0x47C4),(0x4F50,0x4F54),(0xFB7C,0xFB84)):
                resolved = (((port.read32(new,high)&0xFFFF)<<16)+port.signed16(port.read32(new,low)))&port.U32
                self.assertEqual(resolved,base+table)
            record = report["added_record"]
            path_at = port.read32(new,record+12)-base
            expected_path=b"Levels\\N64\\DreamLnd.exp\0"
            self.assertEqual(new[path_at:path_at+len(expected_path)],expected_path)
            for seam in report["vehicle_seams"]:
                at=seam["offset"]
                jump=lambda offset: 0x80000000|((port.read32(new,offset)&0x3FFFFFF)<<2)
                if "replacement" in seam:
                    self.assertEqual(port.read32(old,at),seam["expected"])
                    self.assertEqual(port.read32(new,at),seam["replacement"])
                elif "trampoline" in seam:
                    stub=seam["trampoline"]
                    self.assertEqual(jump(at),base+stub)
                    self.assertEqual(jump(stub+8),seam["callback"])
                    self.assertEqual(jump(stub+32),base+at+8)
                    self.assertEqual(new[stub+24:stub+32],old[at:at+8])
                    self.assertEqual(base+stub+16-port.read32(new,stub+40),base)
                else:
                    self.assertEqual(jump(at),seam["callback"])
        self.assertEqual(port.read32(result,0x45DC),0x24130013)
        self.assertEqual(port.read32(result,0x45A4),0x24130013)
        self.assertEqual(port.read32(result,0x4650),0x8EE40050)
        self.assertEqual(port.read32(result,0x10664),0x3C028020)
        self.assertEqual(port.read32(result,0x10668),0x24560000)


if __name__ == "__main__":
    unittest.main()
