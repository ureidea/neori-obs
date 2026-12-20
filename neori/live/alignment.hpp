#pragma once
#include "../protocol/frames.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>

namespace neori::live {
constexpr int packetSize = 1024;
struct Receipt {
    uint64_t serial{}, stamp{}, arrival{};
    int64_t end{}, since{};
    unsigned frames{};
    bool busy{};
};

// libobs serializes capture notifications per source. They follow the queue
// write, not necessarily the discard. Keep time/count evidence and short
// stereo fingerprints only. Never copy audio out of the capture callback.
class Deliveries {
    static constexpr int stride = 32, history = 65536;
    std::atomic<uint64_t> marks[history / stride]{};
    std::atomic<uint64_t> version{}, stamp{}, arrival{};
    std::atomic<int64_t> total{}, since{};
    std::atomic<unsigned> count{};
    uint64_t next{}, hash{};

    static uint64_t add(uint64_t h, float l, float r) {
        return ((h ^ std::bit_cast<Word>(l)) * 1099511628211ULL ^ std::bit_cast<Word>(r)) *
               1099511628211ULL;
    }

  public:
    void push(uint64_t ns, uint64_t clock, unsigned n, const float *l, const float *r, float gain) {
        ++version;
        const int64_t start = total.load();
        if (!next || !ns || (ns > next ? ns - next : next - ns) > 1000000) since = start;
        next = ns + n * 1000000000ULL / rate;
        if (!ns || !n || !l || !r || !(gain > 0) || n > history) {
            since = start + n;
        } else {
            for (unsigned i = 0; i < n; ++i) {
                const auto pos = start + i;
                if (pos % stride == 0) hash = 14695981039346656037ULL;
                hash = add(hash, l[i] * gain, r[i] * gain);
                if ((pos + 1) % stride == 0)
                    marks[pos % history / stride] = hash;
            }
        }
        total = start + n;
        count = n;
        stamp = ns;
        arrival = clock;
        ++version;
    }
    Receipt read() const {
        const auto v = version.load();
        Receipt result{v / 2, stamp.load(), arrival.load(), total.load(), since.load(), count.load()};
        if (v % 2 || v != version.load()) return {.busy = true};
        return result;
    }
    bool unchanged(const Receipt &r) const { return r.serial && version == 2 * r.serial; }
    bool matches(const Receipt &r, int64_t pos, const float *l, const float *right) const {
        if (pos < r.since || pos < r.end - history || pos + packetSize > r.end) return false;
        // At any phase at least 31 complete groups must agree. Use a match
        // only as timing evidence, never as permission to output a sample.
        for (int i = int((stride - pos % stride) % stride); i + stride <= packetSize; i += stride) {
            uint64_t h = 14695981039346656037ULL;
            for (int j = i; j < i + stride; ++j) h = add(h, l[j], right[j]);
            if (marks[(pos + i) % history / stride] != h) return false;
        }
        return true;
    }
};

enum class Alignment { Direct, Hold, Recovered, Consumed, Uncertain };

enum class Proof { None, NoPrevious, NoReceipt, Concurrent, Discontinuity, NoMatch, Multiple,
                   Located, Late, Discarded, Boundary, Incomplete };
inline constexpr const char *proofNames[]{"-", "no-prior", "no-receipt", "race", "discontinuity",
                                         "no-match", "multiple", "located", "late", "discarded", "boundary", "incomplete"};
struct Evidence {
    uint64_t priorSerial{};
    int64_t priorEnd{};
    unsigned candidates{}; // saturated at two
    Proof proof{};
};

// Only the selected OBS backing in an unchanged, permitted song route may
// borrow one render tick. Never infer consumption from the pending flag,
// notification order or the source timestamp alone.
class BedClock {
    std::array<float, packetSize> lastL{}, lastR{};
    Receipt prior{};
    bool haveLast{};
    int64_t expected = -1;

  public:
    // A missing proof must never turn the next delayed packet into a
    // direct pass. Keep only a candidate position, not audio or permission.
    void skip() {
        haveLast = false;
        if (expected >= 0) expected += packetSize;
    }
    void reset() {
        prior = {};
        haveLast = false;
        expected = -1;
    }
    Evidence evidence{};
    Alignment observe(const Deliveries &input, Receipt before, Receipt after, bool pending,
                      const float *l, const float *r) {
        evidence = {prior.serial, prior.end};
        auto &why = evidence.proof;
        if (pending) {
            // The queue was short when OBS rendered. A whole new delivery
            // can already be visible in BOTH reads by the time we run.
            // Only the last normal render bounds its own trailing residue.
            int64_t found = -1;
            if (!haveLast)
                why = Proof::NoPrevious;
            else if (prior.busy || before.busy || after.busy)
                why = Proof::Concurrent;
            else if (!prior.serial || !before.serial || !after.serial)
                why = Proof::NoReceipt;
            else if (prior.serial > before.serial || before.serial > after.serial ||
                     prior.end > before.end || before.end > after.end ||
                     prior.end - packetSize < after.since)
                why = Proof::Discontinuity;
            else {
                for (int i = 0; i < packetSize; ++i) {
                    const auto end = prior.end - i;
                    if (!input.matches(after, end - packetSize, lastL.data(), lastR.data())) continue;
                    if (++evidence.candidates == 2) break;
                    found = end;
                }
                why = !input.unchanged(after) ? Proof::Concurrent
                      : evidence.candidates == 1 ? Proof::Located
                      : evidence.candidates ? Proof::Multiple : Proof::NoMatch;
            }
            haveLast = false;
            expected = why == Proof::Located ? found : -1;
            return expected >= 0 ? Alignment::Hold : Alignment::Uncertain;
        }
        auto result = Alignment::Direct;
        if (expected >= 0) {
            const bool late = input.matches(after, expected, l, r);
            const bool current = input.matches(after, expected + packetSize, l, r);
            evidence.candidates = unsigned(late) + unsigned(current);
            if (before.busy || after.busy || (after.serial && !input.unchanged(after)))
                why = Proof::Concurrent;
            else if (!before.serial || !after.serial)
                why = Proof::NoReceipt;
            else if (expected < after.since || expected > after.end || expected + rate < after.end ||
                     before.serial > after.serial)
                why = Proof::Discontinuity;
            else if (expected + 2 * packetSize > after.end)
                why = Proof::Incomplete;
            else if (late == current)
                why = late ? Proof::Multiple : Proof::NoMatch;
            else
                why = late ? Proof::Late : Proof::Discarded;
            if (why != Proof::Late && why != Proof::Discarded) {
                if (why == Proof::Discontinuity)
                    reset();
                else
                    skip();
                return Alignment::Uncertain;
            }
            if (late) {
                expected += packetSize;
                return Alignment::Recovered;
            }
            expected = -1;
            result = Alignment::Consumed;
        }
        prior = before.serial ? after : before;
        std::copy_n(l, packetSize, lastL.begin());
        std::copy_n(r, packetSize, lastR.begin());
        haveLast = true;
        return result;
    }
};
} // namespace neori::live
