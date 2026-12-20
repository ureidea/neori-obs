// Standalone libobs test. The private source runs after rendering and before
// discard_audio. The raw callback runs after discard_audio. No OBS frontend.
#if defined(__clang__) && defined(_MSC_VER)
extern "C" unsigned __int64 __cdecl _udiv128(unsigned __int64, unsigned __int64, unsigned __int64,
                                             unsigned __int64 *);
#endif
#include <obs.h>
#include "../../live/alignment.hpp"
#include <util/platform.h>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace neori::live;
namespace {
// A/C feed on time. B/F arrive after discard, D/E after the render
// decision but before discard. Vary waveform, delivery size and residue.
int shape, block = 4096, residue, copies = 1;
float sample(int n) {
    if (shape == 0) return float(n + 1) / 262144;
    if (shape == 1 || shape == 2)
        return float(.15 * std::sin((n * (shape == 1 ? 997 : 220) % 48000) * (6.283185307179586 / 48000)));
    if (shape == 3) {
        unsigned x = unsigned(n) * 2654435761U;
        x ^= x >> 13;
        x *= 0x85ebca6bU;
        return float(x >> 8) / 33554432;
    }
    if (shape == 4) return float(1 + n % 48) / 256;
    if (shape == 5) return float(1 + n % 1024) / 4096;
    return 0;
}
Deliveries evidence[6];
BedClock clocks[6];
Receipt before[6];
Alignment results[27][6]{};
void delivered(void *p, obs_source_t *, const audio_data *a, bool muted) {
    static_cast<Deliveries *>(p)->push(a->timestamp, os_gettime_ns(), a->frames,
                                      reinterpret_cast<const float *>(a->data[0]),
                                      reinterpret_cast<const float *>(a->data[1]), muted ? 0.f : 1.f);
}
obs_source_t *inputs[6]{};
int sent[6]{};
uint64_t origin{};
struct Render {
    uint64_t time;
    bool pending;
    int first, last, mismatches;
    Receipt pre, post;
};
Render renders[27][6]{};
uint64_t clockNs[27]{};
std::atomic<int> tick{-1};
void sendBlock(int lane, int count) {
    float pcm[4096];
    obs_source_audio in{};
    in.frames = count;
    in.samples_per_sec = 48000;
    in.speakers = SPEAKERS_STEREO;
    in.format = AUDIO_FORMAT_FLOAT_PLANAR;
    in.timestamp = origin + sent[lane] * 1000000000ULL / 48000;
    in.data[0] = in.data[1] = reinterpret_cast<uint8_t *>(pcm);
    for (int i = 0; i < count; ++i) pcm[i] = sample(sent[lane]++);
    obs_source_output_audio(inputs[lane], &in);
}
void supply(int lane) {
    for (int i = 0; i < copies; ++i) sendBlock(lane, block);
}
bool shifted(int lane) {
    return lane == 1 || lane == 5 || residue + copies * block < 1024;
}
bool observe(void *, uint64_t *, obs_source_audio_mix *, uint32_t, size_t, size_t) {
    const int k = tick;
    if (k < 1 || k > 26) return false;
    // E: already pending, then supply BEFORE the observer's first read.
    if (k == 9) supply(4);
    for (int i = 0; i < 6; ++i) {
        before[i] = evidence[i].read();
        auto &r = renders[k][i];
        r.time = obs_source_get_audio_timestamp(inputs[i]);
        r.pending = obs_source_audio_pending(inputs[i]);
        if (r.pending) continue;
        obs_source_audio_mix mix{};
        obs_source_get_audio_mix(inputs[i], &mix);
        auto x = mix.output[0].data[0];
        const int start = (k - 1 - (shifted(i) && k >= 10)) * 1024;
        for (int j = 0; j < 1024; ++j) r.mismatches += x[j] != sample(start + j);
        if (!shape) {
            r.first = int(std::lround(x[0] * 262144)) - 1;
            r.last = int(std::lround(x[1023] * 262144)) - 1;
        }
    }
    if (k == 9) supply(3);
    return false;
}
void raw(void *, size_t, audio_data *a) {
    const int k = tick;
    if (k < 0 || k > 26) return;
    clockNs[k] = a->timestamp;
    if (!k) origin = a->timestamp + 21333334;
    // F: discard has finished, but the second read has not.
    if (k == 9) supply(5);
    if (k > 0) {
        for (int i = 0; i < 6; ++i) {
            auto &r = renders[k][i];
            r.pre = before[i];
            r.post = evidence[i].read();
            obs_source_audio_mix mix{};
            if (!r.pending) obs_source_get_audio_mix(inputs[i], &mix);
            results[k][i] = clocks[i].observe(evidence[i], r.pre, r.post, r.pending,
                                              mix.output[0].data[0], mix.output[0].data[1]);
        }
    }
    if (k == 9) supply(1);
    for (int i = 0; i < 6; ++i) {
        // At tick 8 each non-early lane has exactly 8192 + residue deliveries.
        if (!k && (8192 + residue) % block) sendBlock(i, (8192 + residue) % block);
        if (k < 8)
            while (sent[i] < (k + 1) * 1024 || (k == 7 && sent[i] < 8192 + residue)) sendBlock(i, block);
        if ((k == 7 && i == 2) || (k == 8 && i == 0)) supply(i);
        if (k >= 9)
            while (sent[i] < (k + 1) * 1024) sendBlock(i, block);
    }
    ++tick;
}
} // namespace
int main(int argc, char **argv) {
    if (argc == 5) {
        shape = std::atoi(argv[1]);
        block = std::atoi(argv[2]);
        residue = std::atoi(argv[3]);
        copies = std::atoi(argv[4]);
        if (shape < 0 || shape > 6 || block < 480 || block > 4096 ||
            residue < 0 || residue >= 1024 || copies < 1 || copies > 2) return 2;
    } else if (argc != 1) return 2;
    if (!obs_startup("en-US", nullptr, nullptr)) return 2;
    obs_audio_info audio{48000, SPEAKERS_STEREO};
    if (!obs_reset_audio(&audio)) return 2;
    obs_source_info info{};
    info.id = "clock_observer";
    info.type = OBS_SOURCE_TYPE_INPUT;
    info.output_flags = OBS_SOURCE_AUDIO;
    info.create = [](obs_data_t *, obs_source_t *s) -> void * { return s; };
    info.destroy = [](void *) {};
    info.get_name = [](void *) { return "clock test"; };
    info.audio_render = observe;
    obs_register_source(&info);
    auto tap = obs_source_create_private(info.id, "tap", nullptr);
    info.id = "clock_input";
    info.audio_render = nullptr;
    obs_register_source(&info);
    for (int i = 0; i < 6; ++i)
        inputs[i] = obs_source_create(info.id, std::array{"A", "B", "C", "D", "E", "F"}[i], nullptr, nullptr);
    for (int i = 0; i < 6; ++i)
        obs_source_add_audio_capture_callback(inputs[i], delivered, &evidence[i]);
    obs_add_raw_audio_callback(0, nullptr, raw, nullptr);
    tick = 0;
    for (int i = 0; i < 500 && tick < 27; ++i) os_sleep_ms(10);
    obs_remove_raw_audio_callback(0, raw, nullptr);
    for (int i = 0; i < 6; ++i)
        obs_source_remove_audio_capture_callback(inputs[i], delivered, &evidence[i]);
    obs_source_release(tap);
    for (auto s : inputs) obs_source_release(s);
    obs_wait_for_destroy_queue();
    int errors = tick != 27;
    for (int k = 1; k <= 26; ++k) {
        for (int i = 0; i < 6; ++i) {
            const auto &r = renders[k][i];
            const bool late = shifted(i) && k >= 10;
            const bool affected = i == 3 || i == 4 || shifted(i);
            const bool missing = k == 9 && affected;
            const auto delta = int64_t(r.time) - int64_t(clockNs[k]);
            auto expect = missing ? Alignment::Hold : late ? Alignment::Recovered
                        : affected && k == 10 ? Alignment::Consumed : Alignment::Direct;
            if (affected && k >= 9 && (shape == 4 || shape == 6))
                expect = k == 9 ? Alignment::Uncertain : Alignment::Direct;
            if (affected && k >= 10 && shape == 5) expect = Alignment::Uncertain;
            const bool order = k != 9 ||
                ((i != 4 || (r.pre.end == 8192 + residue + copies * block && r.pre.serial == r.post.serial)) &&
                 ((i != 3 && i != 5) || r.post.serial == r.pre.serial + copies));
            const bool bad = results[k][i] != expect || r.pending != missing || (k >= 9 && delta != 0) ||
                             !order || r.mismatches;
            errors += bad;
            if ((!shape && (k == 9 || k == 10 || k == 26)) || bad)
                std::printf("tick=%d %c start=%d end=%d delta=%lld alignment=%d bad=%d\n", k, 'A' + i,
                            r.pending ? -1 : r.first, r.last, (long long)delta, int(results[k][i]), bad);
        }
    }
    std::printf("OBS %s mismatches=%d\n", obs_get_version_string(), errors);
    obs_shutdown();
    return errors != 0;
}
