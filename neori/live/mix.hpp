#pragma once
#include "../plugin/bridge.hpp"
#include "input.hpp"
#include <cstring>
#include <memory>
#include <optional>

namespace neori::live {
constexpr int delayPackets = 70;
constexpr Frame mediaDelay = rate * 3 / 2;
enum class Mode { Off, Talk, Song };
enum class Bed { Manual, Source, Tab };
struct Effects : Controls {
    Word echo = 35;
};
struct Control {
    Mode mode = Mode::Off;
    Bed bed = Bed::Manual;
    Effects effects{};
};
struct Capture {
    Frame at = 0;
    Word generation = 0;
    Control control;
    bool voice = false, bed = false;
    // A proved discard keeps the same allowed music epoch but has no PCM.
    bool lostBed = false;
    float tabGain = 0;
    float mic[packetSize]{}, left[packetSize]{}, right[packetSize]{};
};

// Set only by Graph after checking source, parent, placement and both gates.
// No pointers into a retired graph are dereferenced on the following tick.
struct BedRoute {
    const Deliveries *input{};
    const void *parent{};
    float volume{};
    int64_t offset{};
    Receipt before{}, after{};
    bool pending{};
    const void *identity{};
    bool continues(const BedRoute &old) const {
        return input && input == old.input && identity == old.identity && parent == old.parent &&
               volume == old.volume && offset == old.offset;
    }
};

// Single OBS producer. A held interval is private until publication, so
// neither the IPC thread nor the AAC reader can see a partially repaired bed.
class BedBuffer {
    BedClock clock;
    Capture held{};
    bool waiting{};
    const void *suspect{};
    BedRoute last{};
    Frame next{};
    Word gen{};

  public:
    Evidence evidence{};
    template<class Publish> Alignment submit(Capture &c, const BedRoute &route, Publish publish) {
        evidence = {last.after.serial, last.after.end};
        const bool adjacent = gen == c.generation && next == c.at;
        const bool same = adjacent && route.continues(last);
        const bool selected = c.control.mode == Mode::Song && c.control.bed == Bed::Source;
        const bool sameSource = adjacent && route.identity == last.identity;
        if (!sameSource) clock.reset();
        if (route.identity && route.identity != suspect) suspect = nullptr;
        auto result = Alignment::Direct;
        if (!same && suspect && selected) {
            // A fader, mute, scene or session boundary: discard both sides.
            // Keep testing the sample position only within the same source.
            clock.skip();
            evidence.proof = Proof::Boundary;
            result = Alignment::Uncertain;
        } else if (selected && route.input) {
            if (!same) clock.reset();
            result = clock.observe(*route.input, route.before, route.after, route.pending, c.left, c.right);
            evidence = clock.evidence;
            if (route.pending && !same) evidence.proof = Proof::Boundary;
        } else {
            clock.reset();
        }
        if (waiting && gen == c.generation) {
            if (result == Alignment::Recovered && same) {
                held.bed = true;
                std::copy_n(c.left, packetSize, held.left);
                std::copy_n(c.right, packetSize, held.right);
            } else if (result == Alignment::Consumed && same) {
                held.bed = held.lostBed = true;
            }
            publish(held);
        }
        if (result == Alignment::Hold || result == Alignment::Recovered ||
            (route.pending && last.input && adjacent))
            suspect = route.identity;
        if (result == Alignment::Consumed) suspect = nullptr;
        if (result == Alignment::Uncertain || result == Alignment::Recovered) {
            c.bed = false;
            std::fill_n(c.left, packetSize, 0.f);
            std::fill_n(c.right, packetSize, 0.f);
        }
        // After an ambiguous render there may be no unpublished interval
        // left to repair. Resume holding without claiming it was recovered.
        if (!waiting && result == Alignment::Recovered) result = Alignment::Hold;
        waiting = result == Alignment::Hold || result == Alignment::Recovered;
        if (waiting)
            held = c;
        else
            publish(c);
        last = route;
        next = c.at + packetSize;
        gen = c.generation;
        return result;
    }
};

// The OBS audio callback has a single producer. It never waits on IPC.
// Gaps are represented by sample positions, not by shifting later audio.
class Inbox {
    static constexpr unsigned size = 192;
    std::unique_ptr<Capture[]> data{new Capture[size]};
    std::atomic<unsigned> head{}, tail{};

  public:
    Capture *reserve() {
        auto i = head.load();
        if (i - tail.load() >= size) return nullptr;
        auto &c = data[i % size];
        c = {};
        return &c;
    }
    void publish() { ++head; }
    const Capture *front() const { return tail == head ? nullptr : &data[tail % size]; }
    bool hasNext(Word gen) const {
        auto i = tail.load();
        return head.load() - i > 1 && data[(i + 1) % size].generation == gen;
    }
    void pop() { ++tail; }
};

struct Slot {
    Frame start = -1;
    Word generation{}, run{}, id{}, voice{}, music{};
    bool ready = false;
    bool allowVoice{}, allowBed{}, processedBed{};
    Plane l{}, r{};
    int lostBegin = hop, lostEnd = 0;
    Frame arrived{}, submitted{};
};
struct Counters {
    std::atomic<uint64_t> gaps{}, overflow{}, missing{}, late{}, substituted{}, videoGaps{}, joinWait{},
        resets{}, packets{};
    std::atomic<uint64_t> contended{}, retries{}, readBusy{}, wrongGeneration{}, absent{}, pending{},
        missingZero{};
    std::atomic<Frame> lastSilence{};
    std::atomic<Frame> minEncode{INT64_MAX}, minDemand{INT64_MAX};
    static void minimum(std::atomic<Frame> &metric, Frame v) {
        auto old = metric.load();
        while (v < old && !metric.compare_exchange_weak(old, v)) {
        }
    }
};

class Mix {
    friend struct MixTest; // deterministic contention in the isolated mixer test
    static constexpr int slots = 1024;
    std::unique_ptr<Slot[]> ring{new Slot[slots]};
    // One IPC writer, one private AAC reader. Never lose a complete AAC
    // block because the writer is working on another 5 ms interval.
    std::array<std::mutex, slots> locks;
    std::mutex &slotLock(Frame f) { return locks[(f / hop) % slots]; }
    std::mutex perfLock;
    std::atomic<Word> generation{};
    std::atomic<Frame> first{};
    Word run{}, seq{}, voice{}, music{};
    Frame cursor{};
    bool wasVoice{}, wasBed{}, wasSong{};
    Stats perf;
    Slot &get(Frame f) { return ring[(f / hop) % slots]; }

  public:
    Session tabSession;
    Inbox inbox;
    Counters stats;
    Trace captureTrace, hopTrace, resultTrace;
    std::atomic<Word> active{};
    std::atomic<Frame> armed{}, anchor{}, guard{};
    std::atomic<bool> fault{};
    explicit Mix(Frame at) : tabSession(at) {}
    void begin(Word g, Frame at) {
        active = 0;
        armed = at;
        anchor = 0;
        guard = 0;
        active = g;
    }
    void end() { active = 0; }
    void restart(bool error = true) {
        generation = 0;
        if (error) ++stats.resets;
    }
    Stats timing() {
        std::lock_guard g(perfLock);
        return perf;
    }
    // Called only from the IPC thread. Source samples are never read past
    // the current 5 ms interval, even when the encoder has extra time.
    std::optional<Input> next(Frame now) {
        const Capture *c;
        const Word gen = active;
        while ((c = inbox.front()) &&
               (!gen || c->generation != gen || (generation == gen && c->at + packetSize <= cursor))) {
            hopTrace.both(c->generation, c->at - armed, Discard, packetSize);
            inbox.pop();
        }
        if (!c) return {};
        if (generation != gen || c->at > cursor + rate / 2) {
            first = cursor = (std::max(c->at, armed.load()) + hop - 1) / hop * hop;
            hopTrace.both(gen, c->at - armed, Align, unsigned(cursor - c->at));
            generation = gen;
            ++run;
            seq = 0;
            wasVoice = wasBed = wasSong = false;
        }
        if (c->at + packetSize < cursor + hop && !inbox.hasNext(gen)) return {};
        const auto cfg = c->control;
        const bool song = cfg.mode == Mode::Song, manual = cfg.bed == Bed::Manual;
        bool v = c->voice, b = c->bed;
        const bool tab = song && cfg.bed == Bed::Tab;
        if (tab && cursor + hop + maxHold > now && tabSession.tabConnected &&
            tabSession.timeline.waitingForTab(tabSession.tab.load(), cursor + hop))
            return {};
        Input p{};
        p.id = seq++;
        p.run = run;
        p.controls = cfg.effects;
        Cause why = Forwarded;
        int lostBegin = hop, lostEnd = 0;
        for (int j = 0; j < hop; j++) {
            const Frame at = cursor + j;
            if (c && c->generation == gen && at >= c->at + packetSize) {
                inbox.pop();
                c = inbox.front();
            }
            if (!c || c->generation != gen || at < c->at || at >= c->at + packetSize ||
                c->control.mode != cfg.mode || c->control.bed != cfg.bed) {
                why = !c || c->generation != gen || at < c->at || at >= c->at + packetSize
                          ? Gap : Boundary;
                v = b = false;
                continue;
            }
            const auto i = at - c->at;
            v = v && c->voice;
            b = b && c->bed;
            p.mic[j] = c->mic[i];
            if (c->lostBed) {
                lostBegin = std::min(lostBegin, j);
                lostEnd = j + 1;
                continue;
            }
            p.left[j] = c->left[i];
            p.right[j] = c->right[i];
        }
        if (tab && b) {
            auto packet = tabSession.timeline.input(cursor, true, {});
            b = tabSession.tabConnected && c && c->tabGain > 0;
            for (int j = 0; j < hop && b; ++j) {
                p.left[j] = packet.left[j] * c->tabGain;
                p.right[j] = packet.right[j] * c->tabGain;
            }
        }
        hopTrace.add({gen, cursor - armed, v || why != Forwarded ? why : ZeroHop, 0, hop});
        if (b && lostBegin < lostEnd)
            hopTrace.add({gen, cursor - armed, Consumed, 1, unsigned(lostEnd - lostBegin),
                          INT64_MIN, INT64_MIN, INT64_MIN, 0, unsigned(lostBegin)});
        else
            hopTrace.add({gen, cursor - armed, b || why != Forwarded ? why : ZeroHop, 1, hop});
        if (!v) p.mic.fill(0);
        if (!b) {
            p.left.fill(0);
            p.right.fill(0);
        }
        if (wasVoice != v) ++voice;
        if (wasBed != b || song != wasSong) ++music;
        wasVoice = v;
        wasBed = b;
        wasSong = song;
        // Keep the 2912-byte IPC frame. Bits 8..15 carry the echo return
        // in percent. Earlier senders leave this byte at zero (dry RT-4).
        p.flags = 4u | (song ? 1u : 0u) | (v ? 2u : 0u) | (cfg.effects.echo << 8);
        p.voice = voice;
        p.music = music;
        {
            std::lock_guard g(slotLock(cursor));
            auto &s = get(cursor);
            s = {cursor, gen, p.run, p.id, voice, music, false, v, b, song && !manual, p.left, p.right,
                 lostBegin, lostEnd};
            s.submitted = now;
            if (s.processedBed) {
                for (auto *plane : {&s.l, &s.r})
                    for (float &x : *plane)
                        x *= .446684f;
            }
        }
        if (!song) {
            p.left.fill(0);
            p.right.fill(0);
        }
        cursor += hop;
        return p;
    }
    bool receive(const Output &o, Frame now) {
        if (o.run != run || generation != active || !generation || !std::isfinite(o.ms) || o.ms < 0)
            return false;
        Frame start = first + Frame(o.id) * hop;
        std::unique_lock writer(slotLock(start));
        auto &s = get(start);
        if (s.start != start || s.run != run || s.voice != o.voice || s.music != o.music || s.ready)
            return false;
        for (int i = 0; i < hop; i++) {
            auto compose = [&](float original, float vocal, float bed) {
                float x = s.allowVoice ? vocal : 0;
                if (s.allowBed && (i < s.lostBegin || i >= s.lostEnd))
                    x += s.processedBed ? bed : original;
                return std::isfinite(x) ? std::clamp(x, -1.f, 1.f) : 0.f;
            };
            s.l[i] = compose(s.l[i], o.voiceL[i], o.left[i]);
            s.r[i] = compose(s.r[i], o.voiceR[i], o.right[i]);
        }
        // Same IPC producer as next(). Keep only state changes, associated
        // with the original sample, so the UI can correlate stalls and gaps.
        for (int lane = 0; lane < 2; ++lane) {
            const bool allowed = lane ? s.allowBed : s.allowVoice;
            const auto cause = !allowed ? ZeroHop : lane && s.lostBegin < s.lostEnd ? Consumed
                               : now > start + mediaDelay ? Overdue : Processed;
            Entry e{generation.load(), start - armed, cause, lane, hop};
            e.observeNs = (s.submitted - start) * 1000000 / 48;
            e.collectNs = (now - start) * 1000000 / 48;
            resultTrace.add(e);
        }
        s.arrived = now;
        s.ready = true;
        writer.unlock();
        std::lock_guard g(perfLock);
        perf.record(o.ms, (start + mediaDelay - now) / 48.);
        return true;
    }
    enum Result { Wait, Complete, Missing };
    enum Reason : unsigned { Busy = 1, Generation = 2, Absent = 4, Pending = 8 };
    struct Read {
        Frame arrived{}; // latest worker result used, on the 48 kHz OBS clock
        unsigned reasons{};
    };
    Result read(Word gen, Frame at, float *l, float *r, bool canWait, Read &info) {
        info = {};
        std::fill_n(l, packetSize, 0.f);
        std::fill_n(r, packetSize, 0.f);
        const bool started = generation == gen;
        const Frame begin = first;
        for (int i = 0; i < packetSize && active == gen && gen;) {
            const Frame pos = at + i;
            const int off = int(pos % hop), n = std::min(hop - off, packetSize - i);
            std::unique_lock reader(slotLock(pos), std::try_to_lock);
            if (!reader) {
                info.reasons |= Busy;
            } else {
                const auto &s = get(pos);
                if (s.start != pos - off || s.generation != gen) {
                    // OBS and the 5 ms grid may have different origins.
                    // The prefix before the first capture stays silent.
                    if (!started || pos >= begin)
                        info.reasons |= s.start == pos - off ? Generation : Absent;
                } else {
                    // Until the worker replies this slot contains only
                    // the already selected bed, never an unprocessed mic.
                    if (!s.ready) info.reasons |= Pending;
                    info.arrived = std::max(info.arrived, s.arrived);
                    std::copy_n(s.l.data() + off, n, l + i);
                    std::copy_n(s.r.data() + off, n, r + i);
                }
            }
            i += n;
        }
        if (!gen || active != gen) {
            std::fill_n(l, packetSize, 0.f);
            std::fill_n(r, packetSize, 0.f);
            info = {0, Generation};
            return Missing;
        }
        if (!info.reasons) return Complete;
        return canWait ? Wait : Missing;
    }
};
} // namespace neori::live
