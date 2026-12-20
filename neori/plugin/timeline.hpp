#pragma once

#include "../protocol/frames.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <vector>

namespace neori {
using Frame = int64_t;
constexpr int delay = 57600, hold = 2400;
constexpr int maxHold = 135 * rate / 1000;
constexpr int history = 512, capacity = history * hop;
constexpr int64_t tickNs = 5000000;
enum Lane { Voice, Music };

struct Stats {
    uint64_t count = 0, missed = 0, resets = 0, timeouts = 0, lateReplies = 0;
    uint64_t gaps[2]{}, lateSamples[2]{}, unavailable[2]{}, tabSkipped = 0;
    uint64_t recoveredMusic = 0;
    double total = 0, peak = 0, slack = 0, minimum = 0;
    std::array<uint64_t, 2001> hist{};
    double p99() const {
        uint64_t cumulative = 0;
        for (size_t i = 0; i < hist.size(); ++i) {
            cumulative += hist[i];
            if (cumulative * 100 >= count * 99) return double(i) / 10;
        }
        return 0;
    }
    void record(double ms, double left) {
        if (left < 0) ++lateReplies;
        total += ms;
        peak = std::max(peak, ms);
        slack = left;
        minimum = count ? std::min(minimum, left) : left;
        ++count;
        ++hist[std::min(2000, int(std::ceil(ms * 10)))];
    }
};

// OBS timestamps are in ns. Work relative to a fixed whole-hop origin to
// avoid overflow, including on machines which have been up for months.
inline Frame frames(uint64_t ns) {
    return Frame(ns / 1000000) * 48 + Frame(ns % 1000000) * 48 / 1000000;
}
inline uint64_t nanos(Frame sample) {
    return sample / 48 * 1000000 + (sample % 48 * 1000000 + 47) / 48;
}

// A device providing 480 samples every 10.001 ms drifts by 360 ms/hour.
// Keep a continuous sample cursor and correct slow errors. Do not chase
// packet jitter, and do not smear a genuine seek across a long interval.
struct SourceClock {
    Frame cursor = 0, nextStamp = 0;
    int deferred = 0;
    double drift = 0, fraction = 0;
    struct Span {
        Frame start;
        int size;
        bool cut;
    };
    Span align(Frame target, int samples) {
        const bool cut = cursor && std::abs(target - cursor) > rate / 25;
        if (!cursor || cut) {
            cursor = target;
            drift = fraction = 0;
        }
        drift += std::min(1., samples / double(rate)) * (target - cursor - drift);
        fraction += std::clamp(drift / (2 * rate), -.001, .001) * samples;
        const int size = samples + int(fraction);
        fraction -= int(fraction);
        cursor += size;
        return {cursor - size, size, cut};
    }
    Span capture(Frame wall, Frame stamp, int samples, bool scheduled) {
        // Media packets are scheduled at the start of their PTS. Subtracting
        // their length creates two artificial jumps around a short final packet.
        // Keep the packet clock independent of the file's PTS origin.
        const bool direct = stamp >= wall - hold && stamp < wall + hop;
        Frame estimate = scheduled ? wall : direct ? stamp : wall - samples;
        // A delayed callback followed by a burst is not a seek. Trust
        // consecutive PTS for at most 100 ms of packets, then re-anchor
        // if the discrepancy persists. Never move the DSP read deadline.
        const auto error = std::abs(estimate - cursor);
        if (cursor && nextStamp && std::abs(stamp - nextStamp) <= 2 && error > rate / 25 &&
            error <= rate / 8 && deferred + samples <= rate / 10) {
            deferred += samples;
            estimate = cursor;
        } else {
            deferred = 0;
        }
        nextStamp = stamp + samples;
        return align(estimate, samples);
    }
};

inline void convert(const float *src, int n, float *dst, int size) {
    for (int j = 0; j < size; ++j) {
        const double pos = double(j) * (n - 1) / std::max(1, size - 1);
        const int a = int(pos), b = std::min(a + 1, n - 1);
        dst[j] = float(src[a] + (src[b] - src[a]) * (pos - a));
    }
}

class Timeline {
    struct Sample {
        Frame at = -1;
        Word epoch = 0;
        float l = 0, r = 0;
        bool late = false;
    };
    struct Track {
        std::vector<Sample> data = std::vector<Sample>(capacity);
        const void *owner = nullptr;
        const void *source = nullptr;
        Frame after = 0, end = 0;
        Word epoch = 1;
        bool muted = false;
        void cut(Frame now) {
            ++epoch;
            after = now;
            end = 0;
        }
        bool open() const { return owner && !muted; }
        Sample get(Frame time) const {
            const auto &v = data[time % capacity];
            return open() && v.epoch == epoch && v.at == time ? v : Sample{};
        }
    };
    // All operations inside lock are bounded sample copies or counters. No
    // allocation, I/O, OBS calls or DSP under this lock, even on reset.
    mutable std::mutex mutex;
    Track tracks[2];
    std::vector<Output> replies = std::vector<Output>(history);
    Word run = 1;
    Frame first = 0, consumed = 0, outputEnd = 0;
    bool draining = false;
    struct Miss {
        Word run = 0, id = 0, lanes = 0;
    };
    std::array<Miss, history> misses{};
    Stats metrics;

    void read(Track &t, Lane lane, Frame at, float &l, float &r) {
        l = r = 0;
        const Frame time = at - delay;
        if (time < first || time < t.after || !t.open()) return;
        const auto id = Word((time - origin) / hop);
        const auto &o = replies[id % history];
        const auto j = time % hop;
        // A tab packet may miss analysis but still have more than a second
        // until playout. Recover only the actual matching sample from this
        // epoch. Never do this for microphone audio, including on failure.
        if (lane == Music && o.run == run && o.id == id && o.music == t.epoch) {
            const auto v = t.get(time);
            if (v.late) {
                ++metrics.recoveredMusic;
                l = std::clamp(v.l * .446684f, -.84f, .84f);
                r = std::clamp(v.r * .446684f, -.84f, .84f);
                return;
            }
        }
        if (o.run == run && o.id == id) {
            if ((lane == Voice ? o.voice : o.music) == t.epoch) {
                l = (lane == Voice ? o.voiceL : o.left)[j];
                r = (lane == Voice ? o.voiceR : o.right)[j];
            }
        } else {
            auto &miss = misses[id % history];
            if (miss.run != run || miss.id != id) {
                miss = {run, id, 0};
                ++metrics.missed;
            }
            if (!(miss.lanes & (1u << lane))) {
                miss.lanes |= 1u << lane;
                ++metrics.unavailable[lane];
            }
            // Late DSP never replays older voice. Keep only time-aligned
            // backing, at a conservative -7 dB, if the worker misses a slot.
            if (lane == Music) {
                const auto v = t.get(time);
                l = std::clamp(v.l * .446684f, -.84f, .84f);
                r = std::clamp(v.r * .446684f, -.84f, .84f);
            }
        }
    }

  public:
    const Frame origin;
    explicit Timeline(Frame now) : first(now), origin(std::max<Frame>(0, now / hop - 1000) * hop) {}
    bool attach(Lane lane, const void *owner, Frame now, bool muted, const void *source = nullptr) {
        std::lock_guard lock(mutex);
        auto &t = tracks[lane];
        const auto &other = tracks[lane == Voice ? Music : Voice];
        if (t.owner || (source && source == other.source)) return false;
        t.owner = owner;
        t.source = source;
        t.muted = muted;
        t.cut(now);
        return true;
    }
    bool owns(Lane lane, const void *owner) const {
        std::lock_guard lock(mutex);
        return tracks[lane].owner == owner;
    }
    bool present(Lane lane) const {
        std::lock_guard lock(mutex);
        return tracks[lane].owner != nullptr;
    }
    bool waitingForTab(const void *owner, Frame until) const {
        std::lock_guard lock(mutex);
        const auto &t = tracks[Music];
        return !draining && t.open() && t.owner == owner && until > t.after && t.end < until;
    }
    Frame inputStart(Frame now) const {
        std::lock_guard lock(mutex);
        // A Windows child may take longer than the input hold to start.
        // Replay the beginning of the current capture from the ring, never
        // an older generation. Bound the burst below the pipe watchdog.
        Frame start = now - hold;
        for (const auto &track : tracks)
            if (track.open()) start = std::min(start, track.after);
        return std::max({origin, now - rate / 4, start}) / hop * hop;
    }
    void detach(Lane lane, const void *owner, Frame now) {
        std::lock_guard lock(mutex);
        auto &t = tracks[lane];
        if (t.owner != owner) return;
        t.owner = nullptr;
        t.source = nullptr;
        t.cut(now);
    }
    void gate(Lane lane, const void *owner, Frame now, bool muted, bool force = false) {
        std::lock_guard lock(mutex);
        auto &t = tracks[lane];
        if (t.owner == owner && (force || muted != t.muted)) {
            t.muted = muted;
            t.cut(now);
        }
    }
    void cut(Lane lane, const void *owner, Frame now) {
        std::lock_guard lock(mutex);
        if (tracks[lane].owner == owner) tracks[lane].cut(now);
    }
    Frame beginDrain() {
        std::lock_guard lock(mutex);
        draining = true;
        return outputEnd;
    }
    void reset(Frame now, bool finishDrain = false, bool timedOut = false) {
        std::lock_guard lock(mutex);
        if (finishDrain) draining = false;
        if (timedOut) ++metrics.timeouts;
        ++run;
        first = now;
        consumed = 0;
        ++metrics.resets;
        for (auto &t : tracks)
            t.cut(now);
    }
    void gap(Lane lane) {
        std::lock_guard lock(mutex);
        ++metrics.gaps[lane];
    }
    void skipTab(uint64_t frames) {
        std::lock_guard lock(mutex);
        metrics.tabSkipped += frames;
    }
    Stats stats() const {
        std::lock_guard lock(mutex);
        return metrics;
    }
    // Input and output can alias, as required by an OBS filter. Tab capture
    // and the tab source instead call the two halves on separate clocks.
    void transfer(Lane lane, const void *owner, Frame at, size_t n, const float *inL, const float *inR,
                  float *outL, float *outR, Frame obsEnd = 0) {
        std::lock_guard lock(mutex);
        auto &t = tracks[lane];
        const bool active = !draining && owner == t.owner && t.open();
        if (active && outL) outputEnd = std::max(outputEnd, obsEnd);
        if (active && inL && at + Frame(n) > t.after) t.end = std::max(t.end, at + Frame(n));
        if (active && inL && at < consumed)
            metrics.lateSamples[lane] +=
                std::max<Frame>(0, std::min(at + Frame(n), consumed) - std::max(at, t.after));
        for (size_t j = 0; j < n; ++j, ++at) {
            if (active && inL && at >= t.after) {
                const float a = inL[j], b = inR ? inR[j] : a;
                if (std::isfinite(a) && std::isfinite(b) && std::abs(a) <= 16 && std::abs(b) <= 16)
                    t.data[at % capacity] = {at, t.epoch, a, b, at < consumed};
            }
            if (outL) {
                if (active)
                    read(t, lane, at, outL[j], outR[j]);
                else
                    outL[j] = outR[j] = 0;
            }
        }
    }
    Input input(Frame at, bool song, Controls c) {
        std::lock_guard lock(mutex);
        consumed = at + hop;
        auto &v = tracks[Voice], &b = tracks[Music];
        Input p{Word((at - origin) / hop),
                run,
                v.epoch,
                b.epoch,
                Word(song) | (v.open() ? 2u : 0u),
                c,
                {},
                {},
                {}};
        for (int j = 0; j < hop; ++j) {
            const auto m = v.get(at + j), a = b.get(at + j);
            p.mic[j] = .5f * (m.l + m.r);
            p.left[j] = a.l;
            p.right[j] = a.r;
        }
        return p;
    }
    bool receive(const Output &o, Frame now) {
        std::lock_guard lock(mutex);
        if (o.run != run || draining) return false;
        const Frame at = origin + Frame(o.id) * hop;
        metrics.record(o.ms, (at + delay - now) / 48.);
        if (at + delay + rate / 2 >= now) replies[o.id % history] = o;
        return true;
    }
};
} // namespace neori
