#pragma once
#include "obs.hpp"
#include <shared_mutex>

namespace neori::live {
// Separate in-memory AV output. Audio-only outputs receive borrowed packets
// without the lifetime guarantee of OBS's AV interleaver.
class Encoder {
    struct Tag {
        Word generation{};
        Frame position{}, tick = -1;
        Mix::Read input{};
        Frame read{};
        int zeros{};
    };
    struct Encoded {
        std::shared_mutex lock;
        Tag tag;
        Packet packet;
        Frame completed{};
    };
    static constexpr int size = 256;
    Mix &mix;
    std::array<Tag, size> tags;
    std::array<Encoded, size> encoded;
    std::mutex audioLock;
    audio_t *audio{};
    video_t *video{};
    obs_output_t *sink{};
    obs_encoder_t *aac{}, *gray{};
    std::atomic<bool> live{}, soundReady{}, imageReady{};
    Packet silence, waiting;
    std::atomic<uint64_t> clockStart{};
    Frame tick{}, picture{}, next{}, base{};
    Word current{};
    int drain = 0;
    static thread_local Encoder *creating;
    bool pump(uint64_t *out, audio_output_data *data);
    void receive(encoder_packet *p);

  public:
    int fps = 0, width = 0, height = 0;
    std::atomic<bool> failed{};
    explicit Encoder(Mix &m) : mix(m) {}
    ~Encoder();
    static void install();
    bool prepare();
    bool ready() const { return live && !failed && soundReady && imageReady; }
    bool matches(encoder_packet &p) {
        return compatible(p.encoder, p.type == OBS_ENCODER_AUDIO ? aac : gray);
    }
    void blank(encoder_packet &p) {
        if (imageReady) waiting.apply(p);
    }
    void quiet(encoder_packet &p) {
        if (soundReady) silence.apply(p);
    }
    // Written by the output callback, reported only after detaching it.
    struct Audit {
        struct Event {
            Frame pts{}, source{}, arrival{}, read{}, encoded{}, demand{}, applied{};
            unsigned reasons{};
            int zeros{};
        };
        Event first{}, last{};
        std::array<Event, 8> problems{};
        uint64_t count{}, issues{};
        void report(const char *route) const;
    };
    void play(encoder_packet &p, Word generation, Frame source, Audit &audit);
};
} // namespace neori::live
