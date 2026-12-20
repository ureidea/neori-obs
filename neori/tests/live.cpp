#include "../live/events.hpp"
#include <cassert>
#include <future>
#include <thread>
using namespace neori;
using namespace neori::live;

namespace neori::live {
struct MixTest {
    static void concurrent(Events<bool> &events) {
        std::unique_lock guard(events.mutex);
        auto repeat = std::async(std::launch::async, [&] { events.push(100, true); });
        assert(repeat.wait_for(std::chrono::seconds(1)) == std::future_status::ready);
        auto read = std::async(std::launch::async, [&] {
            bool busy{};
            assert(!events.interval(0, 1024, &busy) && busy);
        });
        read.get();
    }
    template <class F> static void whileWriting(Mix &mix, Frame at, F check) {
        std::promise<void> held, done;
        std::thread writer([&] {
            std::lock_guard guard(mix.slotLock(at));
            held.set_value();
            done.get_future().wait();
        });
        held.get_future().wait();
        check();
        done.set_value();
        writer.join();
    }
};
} // namespace neori::live

static void wrap() {
    // Run 30 minutes of sample positions without wall-clock sleeps. The
    // 240-sample producer and 1024-sample AAC grid align every 15 packets.
    auto m = std::make_unique<Mix>(0);
    constexpr Frame start = 1234567890;
    constexpr int packets = 30 * 60 * rate / packetSize;
    m->begin(4, start);
    Mix::Read info;
    float l[packetSize], r[packetSize];
    Frame first = (start + hop - 1) / hop * hop;
    auto value = [](Frame id) { return float((id % 101) + 1) / 128; };
    for (int k = 0; k < packets + 64; ++k) {
        auto c = m->inbox.reserve();
        assert(c);
        c->generation = 4;
        c->at = start + Frame(k) * packetSize;
        c->control.mode = Mode::Song;
        c->voice = true;
        m->inbox.publish();
        while (auto p = m->next(c->at)) {
            Output o{p->id, p->run, p->voice, p->music, 1, {}, {}, {}, {}};
            o.voiceL.fill(value(p->id));
            o.voiceR.fill(-value(p->id));
            assert(m->receive(o, first + Frame(p->id) * hop + rate));
        }
        if (k < 64) continue;
        Frame at = start + Frame(k - 64) * packetSize;
        assert(m->read(4, at, l, r, false, info) == Mix::Complete);
        assert(!info.reasons && info.arrived == (at + packetSize - 1) / hop * hop + rate);
        for (int i = 0; i < packetSize; ++i) {
            float v = at + i < first ? 0 : value((at + i - first) / hop);
            assert(l[i] == v && r[i] == -v);
        }
    }
    // Overwritten slots must not alias the same positions on an earlier lap.
    assert(m->read(4, first, l, r, false, info) == Mix::Missing && info.reasons == Mix::Absent);
    assert(std::all_of(l, l + packetSize, [](float x) { return x == 0; }));
}

static void separation() {
    const auto t = nanos(rate);
    assert(placement(t - 3, t) == -1 && placement(0, t) == -1);
    assert(placement(t + nanos(packetSize), t) == -1);
    for (int i = 0; i < packetSize; ++i) assert(placement(t + nanos(i), t) == i);
    Events<bool> gate;
    assert(!gate.interval(0, 1));
    gate.push(0, true);
    MixTest::concurrent(gate);
    for (int lane : {0,1}) for (int k = 1; k <= 15; ++k) for (int missing : {0,1}) {
        auto m = std::make_unique<Mix>(0);
        m->begin(1, 0);
        for (int i = 0; i < 18; ++i) {
            auto c = m->inbox.reserve();
            c->generation = 1;
            c->control.mode = Mode::Song;
            c->at = i * packetSize;
            gate.push(c->at, true);
            const bool ok = gate.interval(c->at,c->at+packetSize).value_or(false) && !(missing && i == k);
            c->voice = lane || ok;
            c->bed = !lane || ok;
            std::fill_n(c->mic, packetSize, .2f);
            std::fill_n(c->left, packetSize, .4f);
            m->inbox.publish();
        }
        int zeros = 0;
        while (auto p = m->next(rate)) {
            for (int i = 0; i < hop; ++i) {
                assert((lane ? p->mic[i] : p->left[i]) == (lane ? .2f : .4f));
                zeros += (lane ? p->left[i] : p->mic[i]) == 0;
            }
        }
        assert(missing ? (zeros == 1200 || zeros == 1440) : zeros == 0);
    }
    gate.push(500, false);
    assert(!gate.interval(0,1024) && !gate.interval(501,1024).value());
}
// A nonperiodic, non-unity source. The previous render ends partway
// through a notification and does not line up with a fingerprint boundary.
static void recovery() {
    for (int boundary = 0; boundary < 12; ++boundary) {
        Deliveries input;
        BedBuffer buffer;
        constexpr int prefix = 19, residue = 311;
        float signal[packetSize * 6]{};
        for (int i = 0; i < packetSize * 6; ++i) signal[i] = float(i + 1) / 65536;
        auto supply = [&](int n, int count) {
            input.push(nanos(rate + n), nanos(rate + n + 10), count, signal + n, signal + n, .5f);
        };
        supply(0, prefix + packetSize + residue);
        auto render = [&](int k, int start) {
            Capture c{};
            c.generation = 1;
            c.control = {Mode::Song, Bed::Source, {}};
            c.at = rate + packetSize * k;
            c.voice = true;
            c.bed = start >= 0;
            for (int i = 0; i < packetSize; ++i) {
                c.mic[i] = float(k + 1);
                if (c.bed) c.left[i] = c.right[i] = signal[prefix + start + i] * .5f;
            }
            return c;
        };
        std::vector<Capture> packets;
        auto publish = [&](const Capture &c) { packets.push_back(c); };
        BedRoute route{&input, &buffer, .5f, 0, input.read(), input.read(), false, &input};
        auto c = render(0, 0);
        assert(buffer.submit(c, route, publish) == Alignment::Direct);
        route.pending = true;
        c = render(1, -1);
        assert(buffer.submit(c, route, publish) == Alignment::Hold);
        assert(packets.size() == 1);
        const int end = prefix + packetSize + residue;
        supply(end, 4 * packetSize);
        route.pending = false;
        route.before = route.after = input.read();
        c = render(2, packetSize);
        switch (boundary) {
        case 1: // mute, unknown permission or hidden scene
            route.input = nullptr;
            c.bed = false;
            break;
        case 2: route.parent = nullptr; break;
        case 3: route.volume = .25f; break;
        case 4: route.offset = 1; break;
        case 5: ++c.generation; break;
        case 6: c.left[400] = 1; break; // mismatched render
        case 7: route.after = {}; break; // notification being written
        case 8: // no selected input
            route.identity = nullptr;
            route.input = nullptr;
            break;
        case 9: // switching to talk cannot restore the previous music
            c.control.mode = Mode::Talk;
            c.bed = false;
            route = {};
            break;
        case 10: // the input timestamp jumped before this observation
            input.push(nanos(rate * 4), 0, 32, signal, signal, .5f);
            route.after = input.read();
            break;
        case 11: // different, freshly authorized source with its own clock
            route.identity = &packets;
            route.input = nullptr;
            break;
        }
        const auto result = buffer.submit(c, route, publish);
        if (!boundary) {
            assert(result == Alignment::Recovered && packets.size() == 2);
            assert(packets[1].mic[1] == 2 && packets[1].bed);
            for (int i = 0; i < packetSize; ++i)
                assert(packets[1].left[i] == .5f * signal[prefix + packetSize + i]);
            c = render(3, 2 * packetSize);
            assert(buffer.submit(c, route, publish) == Alignment::Recovered);
            assert(packets[2].mic[0] == 3 && packets[2].left[0] == .5f * signal[prefix + 2 * packetSize]);
        } else if (boundary == 11) {
            assert(result == Alignment::Direct && packets.size() == 3);
            assert(!packets[1].bed && packets[2].bed);
        } else {
            assert(result != Alignment::Recovered && packets.size() == (boundary == 5 ? 2 : 3));
            for (size_t i = 1; i < packets.size(); ++i) assert(!packets[i].bed);
            assert(packets.back().mic[0] == 3);
            if (boundary == 1) {
                // The first post-mute render may be the excluded interval.
                route.input = &input;
                c = render(3, 2 * packetSize);
                assert(buffer.submit(c, route, publish) == Alignment::Uncertain);
                assert(!packets.back().bed);
            }
        }
    }
    // Identical adjacent blocks cannot identify whether discard occurred.
    Deliveries evidence;
    BedClock clock;
    float pcm[2 * packetSize]{};
    evidence.push(1, 1, packetSize, pcm, pcm, 1);
    auto r = evidence.read();
    clock.observe(evidence, r, r, false, pcm, pcm);
    assert(clock.observe(evidence, r, r, true, nullptr, nullptr) == Alignment::Hold);
    evidence.push(1 + nanos(packetSize), 1, 2 * packetSize, pcm, pcm, 1);
    assert(clock.observe(evidence, r, evidence.read(), false, pcm, pcm) == Alignment::Uncertain);
}

// The normal receipt and a later (but pre-observer) notification are
// independent. A failed read must not silently select the earlier receipt.
static void priorPosition() {
    for (int trial = 0; trial < 10; ++trial) {
        Deliveries d;
        BedClock clock;
        float x[8192];
        for (int i = 0; i < 8192; ++i) x[i] = float(i + 1) / 32768;
        auto feed = [&](int start, int n) {
            d.push(nanos(rate + start + (trial == 5 && start ? 200 : 0)), 1, n,
                   x + start, x + start, 1);
        };
        feed(0, 3072);
        auto first = d.read();
        auto normal = trial == 3 ? Receipt{.busy = true} : first;
        clock.observe(d, normal, normal, false, x + 2048, x + 2048);
        feed(3072, trial == 8 ? 1024 : 4096);
        auto before = d.read(), after = before;
        if (trial == 1) before = {.busy = true};
        if (trial == 2) after = {.busy = true};
        if (trial == 4) feed(7168, 32); // overwrites the observed version
        if (trial == 6) before = {};
        auto result = clock.observe(d, before, after, true, nullptr, nullptr);
        if (trial >= 1 && trial <= 6) {
            assert(result == Alignment::Uncertain);
            assert(clock.evidence.proof == (trial == 5 ? Proof::Discontinuity :
                                           trial == 6 ? Proof::NoReceipt : Proof::Concurrent));
            continue;
        }
        assert(result == Alignment::Hold && clock.evidence.candidates == 1);
        assert(clock.evidence.priorEnd == 3072 && clock.evidence.priorSerial == first.serial);
        if (trial == 7) feed(7168, 32);
        auto p = x + (trial == 8 || trial == 9 ? 3072 : 4096);
        result = clock.observe(d, before, after, false, p, p);
        if (trial == 7 || trial == 8) {
            assert(result == Alignment::Uncertain);
            assert(clock.evidence.proof == (trial == 7 ? Proof::Concurrent : Proof::Incomplete));
        } else {
            assert(result == (trial == 9 ? Alignment::Recovered : Alignment::Consumed));
        }
    }
}

// Even if a processor produces a filter tail, the exact missing interval
// must be silent on the music plane. Neither adjacent hop loses its prefix.
static void discarded() {
    for (int gap = 1; gap <= 15; ++gap) {
        auto m = std::make_unique<Mix>(0);
        m->begin(1, 0);
        for (int k = 0; k < 18; ++k) {
            auto c = m->inbox.reserve();
            c->generation = 1;
            c->at = k * packetSize;
            c->control = {Mode::Song, Bed::Source, {}};
            c->bed = c->voice = true;
            c->lostBed = k == gap;
            std::fill_n(c->left, packetSize, .5f);
            m->inbox.publish();
        }
        while (auto p = m->next(rate)) {
            assert(p->music == 1 && p->voice == 1);
            for (int j = 0; j < hop; ++j)
                assert(p->left[j] == (int(p->id * hop + j) / packetSize == gap ? 0.f : .5f));
            Output o{p->id, p->run, p->voice, p->music, 1, {}, {}, {}, {}};
            o.left.fill(.5f);
            o.voiceL.fill(.25f);
            assert(m->receive(o, rate));
        }
        for (int k = gap - 1; k <= gap + 1; ++k) {
            float l[packetSize], r[packetSize];
            Mix::Read info;
            assert(m->read(1, k * packetSize, l, r, false, info) == Mix::Complete);
            for (float x : l) assert(x == (k == gap ? .25f : .75f));
        }
    }
}

int main() {
    priorPosition();
    recovery();
    discarded();
    separation();
    wrap();
    Events<bool> gate;
    gate.push(0, true);
    gate.push(1080, false);
    gate.push(1090, true);
    assert(gate.interval(0, 1024).value());
    assert(!gate.interval(1024, 2048));
    assert(!gate.interval(1081, 1089).value());
    assert(gate.interval(1100, 2048).value());
    for (int i = 0; i < 140; i++)
        gate.push(3000 + i, i % 2 == 0);
    assert(!gate.interval(0, 1));
    auto m = std::make_unique<Mix>(0);
    m->begin(1, 0);
    for (int i = 0; i < 12; i++) {
        auto c = m->inbox.reserve();
        assert(c);
        c->at = i * packetSize;
        c->generation = 1;
        c->control.mode = i < 3 ? Mode::Talk : Mode::Song;
        c->control.bed = i < 6 ? Bed::Manual : Bed::Source;
        if (i == 4) c->control.effects.echo = 0;
        if (i == 5) c->control.effects.echo = 100;
        c->bed = true;
        c->voice = i != 8;
        std::fill_n(c->mic, packetSize, .2f);
        std::fill_n(c->left, packetSize, .1f);
        m->inbox.publish();
    }
    int count = 0;
    while (auto p = m->next(0)) {
        assert(p->id == unsigned(count) && p->run == 1);
        const auto block = count * hop / packetSize;
        assert((p->flags >> 8) == (block == 4 ? 0u : block == 5 ? 100u : 35u));
        if (count == 2) assert(p->left[0] == 0);
        if (count == 20) assert(p->left[0] == .1f);
        if (count == 35) assert(p->mic[0] == 0 && !(p->flags & 2));
        Output o{p->id, p->run, p->voice, p->music, 2, {}, {}, {}, {}};
        o.left.fill(.3f);
        o.voiceL.fill(.1f);
        if (count != 44) assert(m->receive(o, 50000 + count * hop));
        assert(!m->receive(Output{}, 0));
        count++;
    }
    assert(count == 51);
    Mix::Read info;
    float l[packetSize]{}, r[packetSize]{};
    assert(m->read(1, 0, l, r, false, info) == Mix::Complete && l[0] == .2f);
    assert(m->read(1, 20 * hop, l, r, false, info) == Mix::Complete && l[0] == .2f);
    assert(m->read(1, 30 * hop, l, r, false, info) == Mix::Complete && l[0] == .4f);
    assert(m->read(1, 35 * hop, l, r, false, info) == Mix::Complete && l[0] == .3f);
    assert(m->read(1, 44 * hop, l, r, true, info) == Mix::Wait);
    assert(m->read(1, 44 * hop, l, r, false, info) == Mix::Missing && l[0] > .04f && l[0] < .05f);
    assert(info.reasons == Mix::Pending && info.arrived == 50000 + 48 * hop);
    MixTest::whileWriting(*m, 50 * hop, [&] {
        for (bool canWait : {true, false}) {
            assert(m->read(1, 0, l, r, canWait, info) == Mix::Complete);
            assert(!info.reasons && info.arrived == 50000 + 4 * hop);
            assert(std::all_of(l, l + packetSize, [](float x) { return x == .2f; }));
        }
    });
    MixTest::whileWriting(*m, hop, [&] {
        assert(m->read(1, 0, l, r, true, info) == Mix::Wait && info.reasons == Mix::Busy);
        assert(m->read(1, 0, l, r, false, info) == Mix::Missing && info.reasons == Mix::Busy);
        for (int i = 0; i < packetSize; ++i)
            assert(l[i] == (i >= hop && i < 2 * hop ? 0.f : .2f));
    });
    assert(m->read(1, 0, l, r, false, info) == Mix::Complete);
    m->end();
    assert(m->read(1, 0, l, r, true, info) == Mix::Missing && info.reasons == Mix::Generation);
    assert(std::all_of(l, l + packetSize, [](float x) { return x == 0; }));
    m->begin(2, 0);
    std::fill_n(l, packetSize, .9f);
    assert(m->read(2, 0, l, r, false, info) == Mix::Missing && l[0] == 0);
}
