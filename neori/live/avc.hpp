#pragma once
#include <cstdint>
#include <span>
#include <vector>

namespace neori::live::avc {
using Bytes = std::span<const uint8_t>;
struct Format {
    unsigned profile{}, sps{}, pps{}, frameBits{}, pocType{}, pocBits{}, refs{}, blocks{};
    bool cabac{};
    std::vector<uint8_t> sequence, picture;
    bool read(Bytes extra, unsigned width, unsigned height);
    bool accessUnit(Bytes packet, bool key, bool &b, bool &disposable) const;
    // A closed, 16-picture waiting sequence using an independent PPS.
    std::vector<uint8_t> gray(unsigned index) const;
};

// OBS subtracts the initial PTS from both clocks, independently for each output.
// Decode order is monotone; a future P may be followed by two earlier B pictures.
struct Order {
    int lead = -1;
    int64_t dts{}, next{};
    unsigned seen{};
    bool accept(int64_t decode, int64_t display, bool idr);
    // Pictures still due before the last reference already sent can be displayed.
    int tail() const;
};

// A live IDR can arrive while a delayed P is already queued for presentation.
// Finish those old pictures first. Recover one slot per mini-GOP, only by
// omitting a non-reference B. Never discard an unseen or referenced picture.
struct CatchUp {
    struct Picture {
        int64_t pts{};
        bool disposable{};
    };
    struct Step {
        int64_t pts{};
        int omit{}; // index after the head, zero to retain all
        bool resync{};
    };
    bool lastB{};
    Step plan(std::span<const Picture> queue, int64_t clock);
};
} // namespace neori::live::avc
