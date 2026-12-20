#pragma once
#include "timeline.hpp"
#include <QThread>
#include <atomic>
#include <functional>

namespace neori {
// Keep only counts and the worst event of each kind until the UI logs them.
// Neither the audio callbacks nor the transport threads write to the log.
struct Diagnostics {
    enum Kind {
        Tick,
        Reply,
        RoundTrip,
        Write,
        SkippedOutput,
        CallbackVoice,
        CallbackMusic,
        Reset,
        Worker,
        TabAge,
        TabQueue,
        TabRelay,
        TabHost,
        TabPipe,
        TabLost,
        TabStale,
        TabGap,
        TabCut,
        Count
    };
    struct Event {
        Frame time = 0;
        double peak = 0;
        int64_t position = 0;
        uint64_t count = 0;
    };
    std::mutex mutex;
    std::array<Event, Count> values{};
    void note(Kind kind, Frame at, double ms, int64_t position = 0) {
        std::lock_guard guard(mutex);
        auto &e = values[kind];
        if (!e.count || ms >= e.peak) e = {at, ms, position, e.count};
        ++e.count;
    }
    auto take() {
        std::lock_guard guard(mutex);
        auto events = values;
        values = {};
        return events;
    }
};

struct Session {
    Timeline timeline;
    Diagnostics diag;
    std::atomic<int64_t> workerPid{0};
    std::atomic<int> faults{0};
    std::atomic<bool> song{false}, online{false}, tabConnected{false}, playing{false};
    std::atomic<int> correction{100}, harmony{100}, width{100}, conflicts{0};
    std::atomic<bool> rateOK{true}, failed{false};
    std::atomic<const void *> tab{nullptr};
    explicit Session(Frame now) : timeline(now) {}
    Controls settings() const { return {Word(correction), Word(harmony), Word(width)}; }
};

class Bridge final : public QThread {
  public:
    Session &session;
    QString program, script;
    std::function<Frame()> now;
    std::function<void(Frame)> output;
    explicit Bridge(Session &s) : session(s) {}
    ~Bridge() override {
        quit();
        wait();
    }
    void run() override;
};
} // namespace neori
