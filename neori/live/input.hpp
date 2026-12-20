#pragma once
#include "../plugin/timeline.hpp"
#include "alignment.hpp"

namespace neori::live {
// libobs mix_audio consumes exactly the part falling in this interval.
// An early source may have been discarded or rebuffered: never replay it.
inline int placement(uint64_t source, uint64_t start) {
    if (!source || !start) return -1;
    if (source < start) return start - source <= 2 ? 0 : -1;
    const auto delta = source - start;
    if (delta >= nanos(1024)) return -1;
    return int(delta * rate / 1000000000);
}
enum Cause { Passed, Silent, Partial, PendingInput, Outside, Parent, Hidden, Inactive,
             Denied, Unknown, Locked, NoData, NoSnapshot, SkippedRefresh, ShortBlock,
             FullQueue, Discard, Align, Gap, Boundary, ZeroHop, Forwarded, Holding, Recovered, Consumed,
             Uncertain, Processed, Overdue, ProgramChanged, CauseCount };
inline constexpr const char *causes[CauseCount]{
    "pass","zero-input","prefix","pending","timestamp","parent","hidden","inactive",
    "mute","unknown","lock","no-data","snapshot","refresh","short","full","discard",
    "align","gap","switch","zero-hop","forward","hold","recovered","consumed","uncertain",
    "processed","overdue","program-change"};
enum class Eligibility { Other, Eligible, Permission, Placement, Inactive, Transition, Invisible,
                         ParentTime, PostTime, History, Fader, Data };
inline constexpr const char *routeNames[]{"-", "eligible", "permission", "placement", "inactive",
                                          "transition", "hidden", "parent", "post", "history",
                                          "fader", "data"};
struct Entry {
    Word gen;
    Frame at;
    Cause why;
    int lane;
    unsigned frames;
    Frame source = INT64_MIN, a = INT64_MIN, b = INT64_MIN;
    unsigned captured = 0, prefix = 0;
    uint64_t before{}, after{};
    Frame inputNs = INT64_MIN, arrivalNs = INT64_MIN, postNs = INT64_MIN;
    Frame delivered{};
    Frame preInputNs = INT64_MIN, preArrivalNs = INT64_MIN, preDelivered{};
    unsigned preFrames{};
    Eligibility route{};
    Evidence evidence{};
    unsigned view{}, race{};
    bool pending{};
    Frame observeNs = INT64_MIN, collectNs = INT64_MIN;
};
// Each queue has exactly one producer (OBS mix or IPC) and one UI consumer.
// Count every observation, enqueue transitions only. Never stall the producer.
class Trace {
    std::array<Entry,256> entries{};
    std::atomic<unsigned> head{}, tail{};
    Entry last[2]{};
  public:
    std::atomic<unsigned> counts[2][CauseCount]{}, lost{};
    void add(Entry e) {
        ++counts[e.lane][e.why];
        auto &prev = last[e.lane];
        if (prev.gen == e.gen && prev.why == e.why && prev.prefix == e.prefix &&
            prev.frames == e.frames && prev.route == e.route && prev.view == e.view &&
            prev.pending == e.pending && prev.race == e.race &&
            prev.evidence.proof == e.evidence.proof && prev.evidence.candidates == e.evidence.candidates)
            return;
        prev = e;
        auto h = head.load();
        if (h - tail.load() >= entries.size()) { ++lost; return; }
        entries[h % entries.size()] = e;
        ++head;
    }
    void both(Word gen, Frame at, Cause cause, unsigned frames) {
        for (int i : {0,1}) add({gen,at,cause,i,frames});
    }
    template<class F> void drain(F print) {
        const auto end = head.load();
        while (tail != end) {
            print(entries[tail.load() % entries.size()]);
            ++tail;
        }
    }
};
}
