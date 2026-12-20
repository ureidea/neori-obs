#pragma once
#include "encoder.hpp"
#include "avc.hpp"
namespace neori::live {
class Outputs {
    struct Video {
        Packet data;
        Word generation{};
        Frame time{};
        obs_encoder_t *encoder{};
    };
    struct VideoAudit {
        struct Sample {
            int64_t pts{}, dts{};
            bool key{};
        };
        std::array<Sample, 11> window{};
        int64_t frames{}, previous{}, errors{}, first = -1;
        void observe(const encoder_packet &, bool content);
        void report(const char *route) const;
    };
    struct Return {
        // Two pictures from the delayed ring, then up to two live
        // pictures plus the incoming one. Only the packet callback writes.
        Packet tail[2], live[3];
        avc::CatchUp::Picture pictures[3]{};
        avc::CatchUp catchUp;
        int remaining{}, count{};
        bool resync{};
        void clear();
        void push(encoder_packet &, bool disposable);
        void emit(encoder_packet &, int lead);
        bool empty() const { return !remaining && !count && !resync; }
    };
    struct Route {
        Outputs *owner{};
        Encoder::Audit audit;
        VideoAudit videoAudit;
        obs_output_t *handle{};
        Word generation{};
        bool nv{}, grayReady{};
        avc::Format format;
        avc::Order order, sent;
        Return back;
        std::array<Packet, 16> gray;
        uint64_t bframes{}, frames{}, keys{};
        bool audioOK{}, videoOK{}, checkedAudio{}, checkedVideo{};
        bool joined{}, decoded{}, waiting{}, switched{}, audioBack{};
        Frame lastVideo{}, firstVideo{}, resume{}, audioResume{}, lastAudio{}, minTime{};
        int frameNo{}, before{}, held{};
        std::array<Frame, 12> arrivals{};
        unsigned count{};
        std::atomic<Word> started{};
        std::atomic<bool> invalidate{};
        std::atomic<Frame> floor{};
        std::atomic<Frame> allowance{};
        std::atomic<bool> restoring{}, linked{}, aligned{}, pending{}, recovering{};
    };
    Route routes[2];
    Mix &mix;
    Encoder &encoder;
    Word serial{};
    std::atomic<Frame> stopAt{};
    enum class Phase { Waiting, Committed, Cancelled };
    std::atomic<Phase> phase{Phase::Committed};
    bool nvProfile{};
    Mode previous = Mode::Off;
    static constexpr int limit = 196;
    std::array<Video, 2 * limit> video;
    size_t bytes{};
    std::mutex videoLock;
    Packet holdFrames[2][16];
    static void packet(obs_output_t *, encoder_packet *, encoder_packet_time *, void *);
    void process(Route &, encoder_packet &);
    void image(Route &, encoder_packet &, Frame);
    bool finishTail(Route &, encoder_packet &, Frame);
    void audio(Route &, encoder_packet &, Frame);
    bool checkVideo(Route &, encoder_packet &);
    void blank(Route &, encoder_packet &);
    void buildHold();
    void begin(bool midOutput = false);

  public:
    Outputs(Mix &m, Encoder &e) : mix(m), encoder(e) {}
    ~Outputs() {
        detach(false);
        detach(true);
    }
    std::atomic<bool> unsupported{};
    std::atomic<Mode> mode{Mode::Off};
    bool attached() const { return routes[0].linked || routes[1].linked; }
    bool preparing(bool stream) const { return routes[stream].linked && !routes[stream].aligned; }
    bool restoring() const { return routes[0].restoring || routes[1].restoring; }
    void prepare() { buildHold(); }
    enum class Activation { Idle, Waiting, Preparing };
    Activation activation() const;
    bool select(Mode, bool cancelWaiting);
    bool recovering() const { return routes[0].recovering || routes[1].recovering; }
    bool cancelling() const { return restoring() && previous == Mode::Off; }
    Mode displayed() const { return restoring() ? previous : mode.load(); }
    void attach(bool stream, obs_output_t *, bool nv);
    void detach(bool stream);
    void resetRoute(bool stream);
    void poll();
};
} // namespace neori::live
