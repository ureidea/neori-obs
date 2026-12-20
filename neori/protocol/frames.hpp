#pragma once
#include <array>
#include <bit>
#include <cstdint>
#include <limits>

namespace neori {
using Word = uint32_t;
constexpr int rate = 48000, hop = 240, windowBlocks = rate / hop;
constexpr char readyLine[] = "NEORI-PCM 1 48000 240 48000 2912 3860\n";
using Plane = std::array<float, hop>;
static_assert(std::endian::native == std::endian::little && std::numeric_limits<float>::is_iec559);
struct Controls {
    Word correction = 100, harmony = 100, width = 100;
};
struct Input {
    Word id, run, voice, music, flags;
    Controls controls;
    Plane mic, left, right;
};
struct Output {
    Word id, run, voice, music;
    float ms;
    Plane voiceL, voiceR, left, right;
};
static_assert(sizeof(Input) == 2912 && sizeof(Output) == 3860);
} // namespace neori
