// Standalone example for PCM v1. Uses only the public wire types and the C++ library.
#include "../protocol/frames.hpp"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string_view>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

using namespace neori;

static bool valid(const Input &p) {
    if (!(p.flags & 4) || (p.flags & ~0xff07u) || (p.flags >> 8) > 100 ||
        p.controls.correction > 100 || p.controls.harmony > 150 || p.controls.width > 150)
        return false;
    for (const auto *plane : {&p.mic, &p.left, &p.right})
        for (float x : *plane)
            if (!std::isfinite(x)) return false;
    return true;
}

int main(int argc, char **argv) {
    using namespace std::literals;
    using Clock = std::chrono::steady_clock;
    if (argc == 2 && argv[1] == "describe"sv) {
        puts(R"({"name":"neori reference","version":"1.0.0","protocols":[1],"sampleRate":48000,"blockSize":240,"lookahead":48000,"effects":{}})");
        return 0;
    }
    if (argc != 4 || argv[1] != "stream"sv || argv[2] != "--protocol"sv || argv[3] != "1"sv) return 2;
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (fputs(readyLine, stdout) < 0 || fflush(stdout)) return 1;
    static std::array<Output, windowBlocks> queue;
    size_t pos = 0, fill = 0;
    Word run = 0, expected = 0, voice = 0;
    float previous = 0;
    for (;;) {
        Input p;
        const auto n = fread(&p, 1, sizeof p, stdin);
        if (!n && feof(stdin)) return 0;
        if (n != sizeof p || !valid(p)) return 1;
        auto start = Clock::now();
        if (run != p.run || p.id != expected) {
            pos = fill = 0;
            previous = 0;
        }
        run = p.run;
        expected = p.id + 1;
        if (p.voice != voice || !(p.flags & 2)) previous = 0;
        voice = p.voice;
        auto &o = queue[pos];
        o.id = p.id;
        o.run = p.run;
        o.voice = p.voice;
        o.music = p.music;
        for (int i = 0; i < hop; ++i) {
            // Gentle smoothing and soft limiting, no pitch or harmony features.
            const float sample = (p.flags & 2) ? p.mic[i] : 0;
            const float x = .75f * sample + .25f * previous;
            previous = sample;
            o.voiceL[i] = o.voiceR[i] = .6f * std::tanh(x);
            o.left[i] = .4f * std::tanh(p.left[i]);
            o.right[i] = .4f * std::tanh(p.right[i]);
        }
        pos = (pos + 1) % queue.size();
        if (fill < queue.size()) ++fill;
        if (fill < queue.size()) continue;
        auto &result = queue[pos];
        result.ms = std::chrono::duration<float, std::milli>(Clock::now() - start).count();
        if (fwrite(&result, 1, sizeof result, stdout) != sizeof result || fflush(stdout)) return 1;
    }
}
