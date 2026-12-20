#pragma once
#include "mix.hpp"

namespace neori::live {
// The OBS mix callback can arrive much later than the input timestamp.
// Reject unknown history and the one block straddling a switch.
template <class V> class Events {
    struct Change {
        Frame at{};
        V value{};
    };
    std::array<Change, 128> log{};
    size_t count{};
    mutable std::mutex mutex;
    friend struct MixTest;
    std::atomic<int> published{-1};

  public:
    void push(Frame pos, V value) {
        // Only skip redundant notifications. Readers always consult dated history.
        if (published.load() == int(value)) return;
        std::lock_guard g(mutex);
        if (count) {
            const auto &last = log[(count - 1) % log.size()];
            if (value == last.value) return;
            published.store(-1);
            pos = std::max(last.at, pos);
        }
        log[count++ % log.size()] = {pos, value};
        published.store(int(value));
    }
    std::optional<V> interval(Frame begin, Frame end, bool *busy = nullptr) const {
        std::unique_lock g(mutex, std::try_to_lock);
        if (busy) *busy = !g;
        if (!g) return {};
        for (size_t i = 0; i < std::min(count, log.size()); i++) {
            const auto &event = log[(count - i - 1) % log.size()];
            if (event.at <= begin) return event.value;
            if (event.at < end) return {};
        }
        return {};
    }
};
} // namespace neori::live
