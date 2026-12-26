#include "mod_test_runtime.h"

// The sequel plays sound 0 of a car's bank as its looping engine and sound 1 as
// the driver's phrase. Original banks are stored engine first, then the
// original sounds; the specials keep asking for the original numbers.
namespace {
constexpr uint32_t Object = 0x80100000, Runtime = 0x80108000, Stack = 0x801F0000, Spu = 0x22000;
uint32_t transfer = 0x1234, uploaded = 0;
void require(bool condition, const char* why) { if (!condition) throw std::runtime_error(why); }
void engine(CPUState* c, uint32_t pc, uint32_t) {
    if (pc == Build) c->gpr[2] = Runtime;
    else if (pc == 0x80052F9C) c->gpr[2] = Spu;
    else throw std::runtime_error("unexpected engine call");
}
void half_at(std::vector<uint8_t>& b, unsigned at, unsigned v) { b[at] = uint8_t(v); b[at + 1] = uint8_t(v >> 8); }
}
int main() {
    test_dispatch = engine; enabled = true;
    test_spu_read = [](uint32_t) { return transfer; };
    test_spu_write = [](uint32_t, uint32_t v) { transfer = v; };
    test_spu_dma = [](uint32_t) { uploaded += 4; };
    // Sounds in each original bank, and the phrase the original game plays.
    constexpr unsigned Sounds[13] = {2, 3, 3, 4, 4, 3, 2, 3, 3, 3, 2, 2, 3};
    constexpr unsigned Phrase[13] = {1, 2, 2, 3, 3, 2, 1, 2, 2, 2, 1, 1, 1};
    for (unsigned kind = 0; kind < 13; ++kind) {
        memory.fill(0); init(); uploaded = 0;
        const unsigned stored = Sounds[kind] + 1;           // engine + original sounds
        std::vector<uint8_t> sound(4 + stored * 4 + stored * 32), bin(32);
        half_at(sound, 0, stored); half_at(sound, 2, stored * 4);
        for (unsigned i = 0; i < stored; ++i) { half_at(sound, 4 + i * 4, i * 4); half_at(sound, 6 + i * 4, 0x400 + i); }
        package.vehicles.assign(1, {}); package.banks.assign(1, {});
        package.vehicles[0].body = 0; package.vehicles[0].flags = (1u << 23) | (kind << 17);
        package.banks[0].bin = {bin.data(), uint32_t(bin.size())};
        package.banks[0].sound = {sound.data(), uint32_t(sound.size())};
        CPUState c{}; c.gpr[29] = Stack;
        require(build_bank(&c, 0) == Runtime, "bank not built");
        const uint32_t handle = rd(Runtime + 12);
        const auto entry = [](uint32_t bank, unsigned i) {
            return std::pair<unsigned, unsigned>{psx_mod_read_half(bank + 4 + i * 4), psx_mod_read_half(bank + 6 + i * 4)};
        };
        const auto stored_at = [](unsigned i) { return std::pair<unsigned, unsigned>{(Spu >> 3) + i * 4, 0x400 + i}; };
        require(psx_mod_read_half(handle) == stored + 1 && psx_mod_read_half(handle + 2) == (Spu >> 3), "sound header");
        require(entry(handle, 0) == stored_at(0), "sound 0 is not the engine loop");
        require(entry(handle, 1) == stored_at(1 + Phrase[kind]), "sound 1 is not the driver's phrase");
        wr(Object + 0x5C, Runtime);
        for (unsigned i = 0; i < Sounds[kind]; ++i)
            require(entry(original_specials::sound(Object), i) == stored_at(1 + i), "a special lost its original sound");
        require(uploaded == stored * 32 && transfer == 0x1234, "sample upload");
    }
    std::cout << "original car banks: engine loop, phrase and special sounds passed\n";
}
