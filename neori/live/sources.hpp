#pragma once
#include "obs.hpp"
#include "events.hpp"
#include <string>
#include <unordered_map>

namespace neori::live {
struct Settings {
    std::string microphone, backing;
    Bed bed = Bed::Manual;
    Effects effects;
};
struct Graph;
struct Gate;
class Sources {
    Mix &mix;
    std::unordered_map<obs_source_t *, std::weak_ptr<Gate>> gates;
    Events<Mode> changes;
    std::unique_ptr<Graph> graph;
    std::atomic<Graph *> pending{}, retired{};
    // Refresh the program independently of the much slower scene inventory.
    std::mutex programMutex;
    obs_source_t *program{};
    uint64_t duration{};
    std::atomic<unsigned> revision{};
    unsigned snapshotRevision{};
    Word snapshotGen{};
    obs_source_t *tap{};
    Frame cursor{};
    BedBuffer backing;
    Capture scratch;
    bool readProgram(bool recheck);
    static void collect(void *, size_t, audio_data *);

  public:
    std::atomic<bool> hasMic{}, hasBed{}, legacy{};
    explicit Sources(Mix &);
    void select(Mode mode, Frame at) {
        if (mode != Mode::Off) changes.push(at, mode);
    }
    ~Sources();
    void refresh(const Settings &);
    void refreshProgram();
    void snapshot();
    static void install();
};
} // namespace neori::live
