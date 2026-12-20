#include "avc.hpp"
#include <algorithm>
#include <cstring>

namespace neori::live::avc {
namespace {
struct Reader {
    Bytes data;
    unsigned byte{}, bits{}, zeros{};
    bool valid = true;
    unsigned get(int n = 1) {
        unsigned value = 0;
        while (n-- && valid) {
            if (!bits) {
                if (zeros == 2 && byte < data.size() && data[byte] == 3) {
                    ++byte;
                    zeros = 0;
                }
                if (byte >= data.size()) {
                    valid = false;
                    return 0;
                }
                zeros = data[byte] ? 0 : zeros + 1;
                bits = 8;
            }
            value = (value << 1) | ((data[byte] >> --bits) & 1);
            if (!bits) ++byte;
        }
        return value;
    }
    unsigned ue() {
        int n = 0;
        while (!get()) {
            if (!valid || ++n > 16) {
                valid = false;
                return 0;
            }
        }
        return (1u << n) - 1 + get(n);
    }
};

struct Writer {
    std::vector<uint8_t> data;
    unsigned bits{}, byte{};
    void put(unsigned value, int n = 1) {
        while (n) {
            byte = (byte << 1) | ((value >> --n) & 1);
            if (++bits == 8) {
                auto pos = data.size();
                if (byte <= 3 && pos >= 2 && !data[pos - 1] && !data[pos - 2]) data.push_back(3);
                data.push_back(uint8_t(byte));
                bits = byte = 0;
            }
        }
    }
    void ue(unsigned value) {
        int n = 0;
        for (unsigned i = ++value; i > 1; i >>= 1)
            ++n;
        put(0, n);
        put(value, n + 1);
    }
    void nal(uint8_t header) { data.insert(data.end(), {0, 0, 0, 1, header}); }
    void finish() {
        put(1);
        if (bits) put(0, 8 - bits);
    }
};

template <class F> bool annexB(Bytes packet, F visit) {
    // Accept three- and four-byte start codes, including trailing_zero_8bits.
    size_t start = 0, i = 2;
    while (i < packet.size()) {
        auto one = static_cast<const uint8_t *>(std::memchr(packet.data() + i, 1, packet.size() - i));
        if (!one) break;
        i = size_t(one - packet.data()) + 1;
        if (one[-1] || one[-2]) continue;
        size_t end = i - 3;
        while (end > start && !packet[end - 1])
            --end;
        if ((!start && end) || (start && (end <= start || !visit(packet.subspan(start, end - start)))))
            return false;
        start = i;
    }
    while (packet.size() > start && !packet.back())
        packet = packet.first(packet.size() - 1);
    return start && start < packet.size() && visit(packet.subspan(start));
}
} // namespace

bool Format::read(Bytes extra, unsigned width, unsigned height) {
    *this = {};
    if (extra.empty() || extra.size() > 4096 || !width || !height || width > 1920 || height > 1080)
        return false;
    if (!annexB(extra,
                [&](Bytes nal) {
                    const int type = nal[0] & 31;
                    if (nal[0] == 6 || nal[0] == 9 || nal[0] == 12) return true;
                    if ((nal[0] & 0x80) || !(nal[0] & 0x60) || (type != 7 && type != 8)) return false;
                    auto &dst = type == 7 ? sequence : picture;
                    if (!dst.empty()) return false;
                    dst.assign(nal.begin(), nal.end());
                    return true;
                }) ||
        sequence.empty() || picture.empty())
        return false;
    Reader r{Bytes(sequence).subspan(1)};
    profile = r.get(8);
    r.get(16); // constraints, level_idc
    sps = r.ue();
    if (sps > 31) return false;
    if (profile == 100) {
        if (r.ue() != 1 || r.ue() || r.ue() || r.get() || r.get()) return false;
    } else if (profile != 77 && profile != 66)
        return false;
    frameBits = 4 + r.ue();
    pocType = r.ue();
    if (!pocType) pocBits = 4 + r.ue();
    if (frameBits > 16 || pocBits > 16 || (pocType != 0 && pocType != 2)) return false;
    refs = r.ue();
    if (!refs || refs > 16) return false;
    r.get();
    unsigned x = r.ue() + 1, y = r.ue() + 1;
    if (!r.get() || x != (width + 15) / 16 || y != (height + 15) / 16) return false;
    blocks = x * y;
    r.get();
    unsigned cropX = 0, cropY = 0;
    if (r.get()) {
        if (r.ue()) return false;
        cropX = 2 * r.ue();
        if (r.ue()) return false;
        cropY = 2 * r.ue();
    }
    r.get(); // VUI does not change the slice syntax we generate
    if (!r.valid || x * 16 != width + cropX || y * 16 != height + cropY) return false;
    Reader p{Bytes(picture).subspan(1)};
    pps = p.ue();
    if (pps > 255 || p.ue() != sps) return false;
    cabac = p.get();
    p.get();
    if (p.ue()) return false; // slice groups
    p.ue();
    p.ue();
    p.get(3);
    p.ue();
    p.ue();
    p.ue();
    p.get(3);
    return p.valid;
}

bool Format::accessUnit(Bytes packet, bool key, bool &b, bool &disposable) const {
    bool slice = false;
    disposable = b = false;
    if (packet.size() > 8 * 1024 * 1024) return false;
    return annexB(packet,
                  [&](Bytes nal) {
                      if (nal[0] & 0x80) return false;
                      auto type = nal[0] & 31;
                      if (type == 7 || type == 8) {
                          auto &expected = type == 7 ? sequence : picture;
                          return std::equal(nal.begin(), nal.end(), expected.begin(), expected.end());
                      }
                      if (type == 6 || type == 9 || type == 12) return true; // SEI, AUD, filler
                      if ((type != 1 && type != 5) || key != (type == 5) || slice) return false;
                      Reader r{nal.subspan(1)};
                      if (r.ue()) return false;
                      const auto kind = r.ue();
                      if (kind > 9 || kind % 5 > 2 || (key && (kind % 5 != 2 || !(nal[0] & 0x60))) ||
                          r.ue() != pps)
                          return false;
                      if (r.get(frameBits) && key) return false;
                      if (key) r.ue();
                      if (!pocType) r.get(pocBits);
                      b = kind % 5 == 1;
                      disposable = b && !(nal[0] & 0x60);
                      slice = true;
                      return r.valid;
                  }) &&
           slice;
}

std::vector<uint8_t> Format::gray(unsigned index) const {
    Writer w;
    const unsigned alt = pps ? 0 : 1;
    const bool idr = index == 0;
    if (idr) {
        // Keep the stream's SPS and original PPS intact. The new PPS selects
        // CAVLC, one reference, no weights, no FMO and default QP.
        w.nal(0x68);
        w.ue(alt);
        w.ue(sps);
        w.put(0, 2);
        w.ue(0);
        w.ue(0);
        w.ue(0);
        w.put(0, 3);
        w.ue(0);
        w.ue(0);
        w.ue(0);
        w.put(0, 3);
        w.finish();
    }
    w.nal(idr ? 0x65 : 0x41);
    w.ue(0);
    w.ue(idr ? 7 : 5);
    w.ue(alt);
    w.put(index, frameBits);
    if (idr) w.ue(1);
    w.put(index * 2, pocBits);
    if (idr) {
        w.put(0, 2); // retain earlier pictures, short-term reference
        w.ue(0);
        // I_16x16 DC, chroma DC, QP delta 0, empty luma DC coeff_token.
        for (unsigned i = 0; i < blocks; ++i)
            w.put(0x27, 8);
    } else {
        w.put(0, 3); // no reference override, reordering or adaptive marking
        w.ue(0);
        w.ue(blocks);
    }
    w.finish();
    return std::move(w.data);
}

bool Order::accept(int64_t decode, int64_t display, bool idr) {
    if (decode < -2 || display > INT64_MAX - 8 || display < 0 || display < decode || display - decode > 4)
        return false;
    if (lead < 0) {
        if (!idr || display || decode > 0) return false;
        lead = int(-decode);
        dts = decode;
        next = 0;
    }
    if (decode != dts || display < next || display - next > 2 || (idr && (seen || display != next)) ||
        (!lead && display != decode))
        return false;
    const auto bit = 1u << (display - next);
    if (seen & bit) return false;
    seen |= bit;
    while (seen & 1) {
        ++next;
        seen >>= 1;
    }
    ++dts;
    return dts <= next;
}

int Order::tail() const {
    // next is the first missing PTS. seen has at most two bits above it.
    if (!seen) return 0;
    return seen == 4 ? 2 : 1;
}

CatchUp::Step CatchUp::plan(std::span<const Picture> q, int64_t clock) {
    const int lag = int(q.size()) - 1;
    const auto pts = q[0].pts + lag;
    if (lastB) {
        lastB = false;
        // The previous P moved one slot earlier. In either B order,
        // the first B fills the one open presentation slot before P.
        const auto last = clock - lag;
        const auto expected = q[0].pts == last ? last - 1 : last;
        if (q[1].pts != expected || !q[1].disposable) return {clock - 1, 0, true};
        return {clock - 1, 1};
    }
    const auto ahead = pts - clock;
    if ((ahead == 1 || ahead == 2) && q[1].pts == q[0].pts - ahead && q[1].disposable)
        return {pts - 1, 1};
    if (ahead == 2 && (q[1].pts == q[0].pts - 2 || q[1].pts == q[0].pts - 1)) {
        if (lag == 2 && (!q[2].disposable || q[2].pts != q[0].pts - (q[1].pts == q[0].pts - 2 ? 1 : 2)))
            return {pts};
        lastB = true;
        return {pts - 1};
    }
    return {pts};
}
} // namespace neori::live::avc
