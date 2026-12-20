#pragma once
#if defined(__clang__) && defined(_MSC_VER) && defined(_M_X64) && __clang_major__ <= 20
extern "C" unsigned __int64 __cdecl _udiv128(unsigned __int64, unsigned __int64, unsigned __int64,
                                             unsigned __int64 *);
#endif
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <obs-avc.h>
#include <util/platform.h>
#include "mix.hpp"

namespace neori::live {
inline Frame now() {
    return frames(os_gettime_ns());
}
inline Frame stamp(const encoder_packet &p) {
    return (p.sys_dts_usec * 48 + 500) / 1000;
}
struct Packet {
    encoder_packet payload{};
    Packet() = default;
    Packet(const Packet &) = delete;
    Packet &operator=(const Packet &) = delete;
    ~Packet() { clear(); }
    void clear() {
        if (payload.data) obs_encoder_packet_release(&payload);
    }
    void keep(encoder_packet &p) {
        clear();
        obs_encoder_packet_ref(&payload, &p);
    }
    void apply(encoder_packet &p) {
        encoder_packet q{};
        obs_encoder_packet_ref(&q, &payload);
        auto h = p;
        obs_encoder_packet_release(&p);
        h.data = q.data;
        h.size = q.size;
        h.keyframe = q.keyframe;
        h.priority = q.priority;
        h.drop_priority = q.drop_priority;
        p = h;
    }
};
inline bool compatible(obs_encoder_t *a, obs_encoder_t *b) {
    uint8_t *p = nullptr, *q = nullptr;
    size_t n = 0, m = 0;
    return a && b && obs_encoder_get_extra_data(a, &p, &n) && obs_encoder_get_extra_data(b, &q, &m) && n &&
           n == m && !memcmp(p, q, n);
}
} // namespace neori::live
