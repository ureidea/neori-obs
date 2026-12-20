#include "output.hpp"

namespace neori::live {
namespace {
// Only for the x264 ultrafast stream whose SPS/PPS matches the private
// encoder: 4-bit frame_num, POC type 2, one reference, no CABAC/B frames.
struct Bits {
    uint8_t data[32]{};
    int length{};
    void bit(unsigned v) {
        data[length / 8] |= (v & 1) << (7 - length % 8);
        ++length;
    }
    void put(unsigned x, int n) {
        while (n)
            bit(x >> --n);
    }
    void ue(unsigned x) {
        ++x;
        int k = 0;
        while ((x >> k) > 1)
            ++k;
        put(0, k);
        put(x, k + 1);
    }
};
} // namespace
void Outputs::buildHold() {
    for (unsigned ref = 0; ref < 2; ref++)
        for (int no = 0; no < 16; no++) {
            Bits b;
            b.ue(0);
            b.ue(5);
            b.ue(0);
            b.put(no, 4);
            b.bit(0);
            b.bit(0);
            if (ref) b.bit(0);
            b.ue(0);
            b.ue(1);
            b.ue(((encoder.width + 15) / 16) * ((encoder.height + 15) / 16));
            b.bit(1);
            uint8_t bytes[64] = {0, 0, 0, 1, uint8_t(ref ? 0x41 : 1)};
            size_t n = 5;
            for (int i = 0; i < (b.length + 7) / 8; i++) {
                if (!bytes[n - 2] && !bytes[n - 1] && b.data[i] <= 3) bytes[n++] = 3;
                bytes[n++] = b.data[i];
            }
            encoder_packet raw{};
            raw.data = bytes;
            raw.size = n;
            raw.type = OBS_ENCODER_VIDEO;
            auto &q = holdFrames[ref][no].payload;
            // Create an owned packet using the public converter. Convert the
            // sole length prefix back to Annex B before sharing the new packet.
            obs_parse_avc_packet(&q, &raw);
            if (q.size != n) {
                encoder.failed = true;
                return;
            }
            memcpy(q.data, bytes, 4);
            q.priority = q.drop_priority = ref ? 2 : 0;
        }
}
// The private x264 encoder only clocks AAC for NVENC. No x264 picture,
// header or frame_num assumptions may cross into the NVENC stream.
bool Outputs::checkVideo(Route &r, encoder_packet &p) {
    r.grayReady = false;
    if (!encoder.ready() || !p.encoder || p.track_idx || !p.timebase_num ||
        p.timebase_den != p.timebase_num * encoder.fps || !p.data || !p.size)
        return false;
    const auto id = obs_encoder_get_id(p.encoder);
    if (!r.nv) return id && !strcmp(id, "obs_x264") && p.pts == p.dts && encoder.matches(p);
    if (p.timebase_num != 1 || !id || strcmp(id, "obs_nvenc_h264_tex") ||
        strcmp(obs_encoder_get_codec(p.encoder), "h264"))
        return false;
    uint8_t *extra = nullptr;
    size_t size = 0;
    if (!obs_encoder_get_extra_data(p.encoder, &extra, &size) || !extra ||
        !r.format.read({extra, size}, encoder.width, encoder.height)) {
        blog(LOG_WARNING, "[neori] NVENC unsupported SPS/PPS (%zu bytes)", size);
        return false;
    }
    const auto &f = r.format;
    blog(LOG_INFO,
         "[neori] %s profile %u SPS %u PPS %u CABAC %d frame bits %u POC %u/%u refs %u first PTS %lld DTS "
         "%lld",
         id, f.profile, f.sps, f.pps, int(f.cabac), f.frameBits, f.pocType, f.pocBits, f.refs,
         (long long)p.pts, (long long)p.dts);
    for (size_t k = 0; k < r.gray.size(); ++k) {
        auto data = f.gray(unsigned(k));
        encoder_packet raw{};
        raw.type = OBS_ENCODER_VIDEO;
        raw.data = data.data();
        raw.size = data.size();
        auto &item = r.gray[k];
        item.clear();
        // All generated NALs use four-byte start codes. Obtain libobs-owned
        // storage, then restore Annex B including the inline waiting PPS.
        obs_parse_avc_packet(&item.payload, &raw);
        if (item.payload.size != data.size() || item.payload.keyframe != (k == 0)) return false;
        memcpy(item.payload.data, raw.data, raw.size);
    }
    r.grayReady = true;
    return true;
}

void Outputs::blank(Route &r, encoder_packet &p) {
    if (!r.nv) return encoder.blank(p);
    r.gray[r.held].apply(p);
    r.held = (r.held + 1) % int(r.gray.size());
    p.pts = p.dts + std::max(0, r.order.lead);
}
void Outputs::Return::clear() {
    for (auto &p : tail) p.clear();
    for (auto &p : live) p.clear();
    remaining = count = 0;
    catchUp = {};
    resync = false;
}
void Outputs::Return::push(encoder_packet &p, bool disposable) {
    pictures[count] = {p.pts, disposable};
    live[count++].keep(p);
}
void Outputs::Return::emit(encoder_packet &p, int lead) {
    if (remaining) {
        auto &old = tail[--remaining];
        p.pts = p.dts + (old.payload.pts - old.payload.dts);
        old.apply(p);
        old.clear();
        return;
    }
    const auto step = catchUp.plan({pictures, size_t(count)}, p.dts + lead);
    live[0].apply(p);
    p.pts = step.pts;
    int keep = 0;
    for (int i = 1; i < count; ++i) {
        if (i == step.omit) continue;
        live[keep].keep(live[i].payload);
        pictures[keep++] = pictures[i];
    }
    for (int i = keep; i < count; ++i) live[i].clear();
    count = keep;
    if (step.resync || (count && live[0].payload.keyframe)) {
        // Never omit a reference and then transmit its dependants. If a
        // whole GOP had no usable slot and the next IDR is itself queued,
        // the old chain is now complete. Bound the wait for catch-up and
        // restart with the next incoming IDR instead of drifting forever.
        clear();
        resync = true;
    }
}

bool Outputs::finishTail(Route &r, encoder_packet &p, Frame at) {
    const int n = r.sent.tail();
    if (!n) return true;
    std::unique_lock lock(videoLock, std::try_to_lock);
    if (!lock) return false;
    auto check = r.sent;
    const int step = rate / encoder.fps;
    for (int i = 0; i < n; ++i) {
        const Frame t = at - mediaDelay + i * step;
        const auto slot = ((t + step / 2) / step) % limit;
        auto &v = video[slot].encoder == p.encoder ? video[slot] : video[slot + limit];
        auto &old = v.data.payload;
        if (v.encoder != p.encoder || v.generation != r.generation || std::abs(v.time - t) > 2 ||
            !old.data || old.keyframe ||
            !check.accept(p.dts + i, p.dts + i + (old.pts - old.dts), false))
            return false;
        r.back.tail[n - 1 - i].keep(old);
    }
    if (check.seen || check.next != p.pts + n) return false;
    r.back.remaining = n;
    return true;
}
void Outputs::begin(bool midOutput) {
    stopAt = 0;
    phase = midOutput && nvProfile ? Phase::Waiting : Phase::Committed;
    for (auto &r : routes)
        if (r.linked) {
            r.aligned = false;
            // Only an explicit change from Off may pass through the old
            // OBS mix. A reset of an active route must stay protected.
            r.pending = midOutput && r.nv;
        }
    mix.begin(++serial, now());
}
Outputs::Activation Outputs::activation() const {
    if (mode == Mode::Off || !attached()) return Activation::Idle;
    if (phase == Phase::Waiting) return Activation::Waiting;
    // A second output can cross its IDR later. Only the first delayed
    // picture of this generation counts, not subsequent temporary gaps.
    const Word gen = mix.active;
    for (const auto &r : routes)
        if (r.linked && r.started != gen) return Activation::Preparing;
    return Activation::Idle;
}
bool Outputs::select(Mode to, bool cancelWaiting) {
    if (to == mode) return true;
    if (to != Mode::Off && (!encoder.ready() || unsupported || restoring())) return false;
    if (cancelWaiting && (!attached() || !mix.active)) return false;
    if (to == Mode::Off && attached() && mix.active) {
        if (nvProfile && unsupported) return false;
        if (cancelWaiting) {
            // A stale Cancel must never become a normal stop, even if
            // the first delayed picture has already reached the muxer.
            auto expected = Phase::Waiting;
            if (!phase.compare_exchange_strong(expected, Phase::Cancelled)) return false;
        } else if (activation() != Activation::Idle)
            return false;
        const auto at = now();
        previous = cancelWaiting ? Mode::Off : mode.load();
        for (auto &r : routes)
            if (r.linked) r.restoring = true;
        stopAt = at;
    } else if (to != Mode::Off && mode == Mode::Off && attached())
        begin(true);
    mode = to;
    return true;
}
void Outputs::attach(bool stream, obs_output_t *o, bool nv) {
    auto &r = routes[stream];
    if (!o) {
        unsupported = true;
        return;
    }
    if (r.handle == o) return;
    if (r.handle) detach(stream);
    const bool first = !attached();
    if (first) {
        nvProfile = nv;
        phase = Phase::Committed;
        unsupported = false;
        if (mode != Mode::Off) begin();
    } else if (nv != nvProfile)
        unsupported = true;
    r.nv = nv;
    r.grayReady = false;
    r.order = r.sent = {};
    r.back.clear();
    r.pending = nv && (mode != Mode::Off || stopAt) && phase != Phase::Committed;
    r.recovering = false;
    r.frames = r.bframes = r.keys = 0;
    r.owner = this;
    r.audit = {};
    r.videoAudit = {};
    r.generation = 0;
    r.lastAudio = r.lastVideo = 0;
    r.frameNo = 0;
    r.checkedAudio = r.checkedVideo = r.audioOK = r.videoOK = false;
    r.started = 0;
    r.decoded = r.switched = r.waiting = r.audioBack = false;
    r.invalidate = false;
    r.restoring = stopAt != 0;
    r.allowance = 0;
    r.count = 0;
    r.floor = first ? now() : now() - mediaDelay;
    r.aligned = false;
    r.joined = !first;
    r.handle = obs_output_get_ref(o);
    r.linked = true;
    obs_output_add_packet_callback(o, packet, &r);
}
void Outputs::detach(bool stream) {
    auto &r = routes[stream];
    if (!r.handle) return;
    obs_output_remove_packet_callback(r.handle, packet, &r);
    r.audit.report(stream ? "stream" : "record");
    r.videoAudit.report(stream ? "stream" : "record");
    if (r.nv && r.frames)
        blog(LOG_INFO, "[neori] NVENC %s frames %llu B %llu IDR %llu", stream ? "stream" : "record",
             (unsigned long long)r.frames, (unsigned long long)r.bframes, (unsigned long long)r.keys);
    r.linked = r.restoring = false;
    r.pending = r.recovering = false;
    r.back.clear();
    obs_output_release(r.handle);
    r.handle = nullptr;
    if (!attached()) {
        mix.end();
        stopAt = 0;
        unsupported = false;
        for (auto &v : video) {
            v.data.clear();
            v.encoder = nullptr;
            v.time = 0;
        }
        bytes = 0;
    }
}
void Outputs::resetRoute(bool stream) {
    auto &r = routes[stream];
    if (!r.linked) return;
    r.floor = now();
    r.invalidate = true;
    if (!routes[!stream].linked && mode != Mode::Off) begin();
}
void Outputs::poll() {
    if (stopAt && !restoring()) {
        mix.end();
        stopAt = 0;
    }
    Frame earliest = INT64_MAX;
    for (auto &r : routes)
        if (r.linked && r.allowance > 0) earliest = std::min(earliest, r.allowance.load());
    mix.guard = earliest == INT64_MAX ? 0 : earliest;
}
void Outputs::packet(obs_output_t *, encoder_packet *p, encoder_packet_time *, void *ptr) {
    auto &r = *static_cast<Route *>(ptr);
    if (!p) return;
    r.owner->process(r, *p);
    if (r.nv && p->type == OBS_ENCODER_VIDEO) {
        if (r.videoOK && !r.sent.accept(p->dts, p->pts, p->keyframe)) {
            r.owner->unsupported = true;
            r.videoOK = false;
            blog(LOG_WARNING, "[neori] invalid output presentation order");
        }
        r.videoAudit.observe(*p, r.started || !r.owner->mix.active);
    }
}

// Inspect the final packet after replacement. No bitstream, wall-clock
// time or callback-side logging. Keep two frames before the first real IDR.
void Outputs::VideoAudit::observe(const encoder_packet &p, bool content) {
    if (frames && p.dts != previous + 1) ++errors;
    previous = p.dts;
    if (first < 0 && content && p.keyframe) first = frames;
    if (first < 0 || frames < first + 9)
        window[frames % window.size()] = {p.pts, p.dts, p.keyframe};
    ++frames;
}

void Outputs::VideoAudit::report(const char *route) const {
    if (!frames) return;
    blog(LOG_INFO, "[neori] video %s count %lld DTS errors %lld first IDR %lld", route,
         (long long)frames, (long long)errors, (long long)first);
    if (first < 0) return;
    for (auto i = std::max<int64_t>(0, first - 2); i < std::min(frames, first + 9); ++i) {
        const auto &s = window[i % window.size()];
        blog(LOG_INFO, "[neori] mux %s frame %lld pts %lld dts %lld key %d", route, (long long)i,
             (long long)s.pts, (long long)s.dts, int(s.key));
    }
}

void Outputs::process(Route &r, encoder_packet &p) {
    const bool pic = p.type == OBS_ENCODER_VIDEO;
    const Frame at = stamp(p);
    // An NVENC output started while disabled stays local to OBS. Avoid
    // parsing it or reporting a failure when no input has been set up.
    if (r.nv && !mix.active && !encoder.ready()) return;
    if (r.invalidate.exchange(false)) {
        r.generation = 0;
        r.lastAudio = r.lastVideo = 0;
        r.checkedAudio = r.checkedVideo = r.decoded = false;
        r.count = 0;
        // After a pause OBS can resume in the middle of a reference chain.
        // Do not guess the temporal or reference offset.
        if (r.nv && mix.active) unsupported = true;
    }
    if (pic && !r.checkedVideo) {
        r.checkedVideo = true;
        r.videoOK = checkVideo(r, p);
        if (!r.videoOK)
            blog(LOG_WARNING, "[neori] unsupported video id %s timebase %d/%d",
                 p.encoder ? obs_encoder_get_id(p.encoder) : "none", p.timebase_num, p.timebase_den);
    }
    if (!pic && !r.checkedAudio) {
        r.checkedAudio = true;
        r.audioOK = encoder.ready() && p.encoder && !strcmp(obs_encoder_get_id(p.encoder), "ffmpeg_aac") &&
                    !obs_encoder_get_mixer_index(p.encoder) && encoder.matches(p);
        if (!r.audioOK)
            blog(LOG_WARNING, "[neori] unsupported audio id %s track %zu",
                 p.encoder ? obs_encoder_get_id(p.encoder) : "none", p.track_idx);
    }
    bool disposable = false;
    if (pic && r.videoOK && r.nv) {
        bool b = false;
        if (!p.data || p.track_idx || !r.format.accessUnit({p.data, p.size}, p.keyframe, b, disposable) ||
            !r.order.accept(p.dts, p.pts, p.keyframe) || (b && (!r.order.lead || r.format.pocType != 0))) {
            blog(LOG_WARNING, "[neori] invalid NVENC frame %llu PTS %lld DTS %lld IDR %d size %zu",
                 (unsigned long long)r.frames, (long long)p.pts, (long long)p.dts, int(p.keyframe), p.size);
            r.videoOK = false;
        }
        ++r.frames;
        r.bframes += b;
        r.keys += p.keyframe;
    }
    if ((pic && (!r.videoOK || (!r.nv && p.pts != p.dts))) || (!pic && (!r.audioOK || p.track_idx)))
        unsupported = true;
    const Word gen = mix.active;
    const Frame off = stopAt;
    if (!gen || (r.switched && r.generation == gen)) {
        if (pic) {
            r.frameNo = p.keyframe ? 0 : (r.frameNo + 1) % 16;
            r.lastVideo = at;
            r.decoded = true;
        }
        return;
    }
    if (r.generation != gen) {
        r.generation = gen;
        r.back.clear();
        r.recovering = false;
        r.firstVideo = r.resume = r.audioResume = r.lastAudio = 0;
        r.count = 0;
        r.allowance = 0;
        r.audioBack = false;
        r.held = 0;
        r.aligned = false;
        r.started = 0;
        r.switched = false;
        r.minTime = std::max(r.floor.load(), mix.armed.load());
    }
    if (r.pending) {
        // Keep the entire original program intact until an independent
        // picture. Anchor the private AAC clock while the encoder catches up.
        if (off) {
            r.pending = false;
            r.switched = true;
            r.restoring = false;
            return;
        }
        if (!pic) {
            if (at >= mix.armed) {
                Frame unset = 0;
                mix.anchor.compare_exchange_strong(unset, at);
            }
            return;
        }
        if (!p.keyframe || at < r.minTime || !r.videoOK || unsupported) return;
        // Claim the switch before replacing any packet. If Cancel won,
        // leave this packet intact even if stopAt has not been published.
        auto expected = Phase::Waiting;
        if (!phase.compare_exchange_strong(expected, Phase::Committed) && expected == Phase::Cancelled)
            return;
        r.pending = false;
        r.minTime = at;
        r.lastVideo = 0;
        r.decoded = false;
    }
    if (off && !r.resume && pic && p.keyframe && at >= off && (!r.nv || (r.videoOK && !unsupported))) {
        if (r.nv && !finishTail(r, p, at)) {
            // Nothing has been switched yet. Keep the processed audio and
            // video together and retry at the next independent picture.
            r.back.clear();
            image(r, p, at);
            return;
        }
        r.resume = at;
        // Do not return the original mix during the outstanding old pictures.
        r.audioResume = at + r.back.remaining * (rate / encoder.fps);
        r.frameNo = 0;
        r.lastVideo = at;
    }
    if (r.resume && at >= (pic ? r.resume : r.audioResume)) {
        if (r.nv && (unsupported || r.back.resync)) {
            if (!unsupported && pic && p.keyframe) {
                r.back.clear();
                r.recovering = false;
                r.resume = r.audioResume = at;
            } else {
                if (!pic) encoder.quiet(p);
                else if (r.grayReady) blank(r, p);
                return;
            }
        } else if (pic && !r.back.empty()) {
            if (r.back.count && p.keyframe && !r.sent.seen) {
                // An all-reference run can also end cleanly at the next IDR.
                r.back.clear();
            } else {
                r.back.push(p, disposable);
                r.back.emit(p, r.order.lead);
                if (r.back.resync) {
                    r.recovering = true;
                    r.audioBack = false;
                    r.held = 0;
                }
            }
        }
        if (!pic) r.audioBack = true;
        if (r.audioBack && r.back.empty()) {
            r.switched = true;
            r.restoring = false;
        }
        return;
    }
    if (pic) {
        if (!r.videoOK || (!r.nv && p.pts != p.dts) || (r.nv && unsupported)) {
            r.aligned = r.decoded = false;
            if (r.nv && r.grayReady) blank(r, p);
            return;
        }
        image(r, p, at);
    } else {
        if (!p.encoder || strcmp(obs_encoder_get_codec(p.encoder), "aac")) {
            unsupported = true;
            return;
        }
        if (!r.audioOK || p.track_idx || unsupported || encoder.failed) {
            mix.stats.lastSilence = now();
            ++mix.stats.substituted;
            encoder.quiet(p);
            return;
        }
        audio(r, p, at);
    }
}
void Outputs::audio(Route &r, encoder_packet &p, Frame at) {

    ++mix.stats.packets;
    r.arrivals[r.count++ % r.arrivals.size()] = now() - at;
    if (r.count >= r.arrivals.size())
        r.allowance =
            std::clamp<Frame>(*std::min_element(r.arrivals.begin(), r.arrivals.end()), 0, rate * 12 / 10);
    Frame start = at + (p.pts < 0 ? -p.pts : 0);
    if (start >= mix.armed) {
        Frame unset = 0;
        mix.anchor.compare_exchange_strong(unset, start);
    }
    const Frame source = at - delayPackets * packetSize;
    const bool gap = r.lastAudio && std::abs(at - r.lastAudio - packetSize) > 2;
    r.lastAudio = at;
    if (gap) {
        r.minTime = std::max(r.minTime, at);
        ++mix.stats.gaps;
    }
    if (source < r.minTime || source < mix.armed || !mix.anchor || !r.decoded)
        return encoder.quiet(p);
    encoder.play(p, r.generation, source, r.audit);
}
void Outputs::image(Route &r, encoder_packet &p, Frame at) {
    const int step = rate / encoder.fps, count = mediaDelay / step;
    // Encoders can deliver frames already captured before the button
    // press. Finish that reference chain before freezing the picture.
    if (!r.nv && at < r.minTime && r.decoded && !r.firstVideo && r.lastVideo) {
        r.frameNo = p.keyframe ? 0 : (r.frameNo + 1) % 16;
        r.lastVideo = at;
        return;
    }
    if (!r.firstVideo) {
        r.firstVideo = at;
        r.before = r.frameNo;
        r.waiting = !r.nv && r.decoded && r.lastVideo && std::abs(at - r.lastVideo - step) <= 2;
    }
    if (at < r.minTime) {
        if (r.waiting) {
            int refs = (count / 16) * 16;
            int k = r.held++ % count;
            holdFrames[((k + 1) * refs / count) > (k * refs / count)][(r.before + k * refs / count + 1) % 16]
                .apply(p);
        } else
            blank(r, p);
        return;
    }
    std::unique_lock lock(videoLock, std::try_to_lock);
    if (!lock || p.size > 8 * 1024 * 1024) {
        ++mix.stats.videoGaps;
        r.aligned = r.decoded = false;
        blank(r, p);
        return;
    }
    auto index = [&](Frame f) { return ((f + step / 2) / step) % limit; };
    // Paired outputs normally share an encoder. Give an independent
    // encoder its own slot without overwriting the other route's chain.
    auto slotFor = [&](Frame time) -> Video & {
        auto &one = video[index(time)];
        auto &two = video[index(time) + limit];
        if (one.encoder == p.encoder) return one;
        if (two.encoder == p.encoder) return two;
        return one.time <= two.time ? one : two;
    };
    auto &slot = slotFor(at);
    if (slot.time != at || slot.encoder != p.encoder || slot.generation != r.generation) {
        bytes -= slot.data.payload.size;
        slot.data.clear();
        slot.generation = r.generation;
        slot.time = at;
        slot.encoder = p.encoder;
        if (bytes + p.size <= 64 * 1024 * 1024) {
            slot.data.keep(p);
            bytes += p.size;
        } else
            ++mix.stats.videoGaps;
    }
    if (r.lastVideo && std::abs(at - r.lastVideo - step) > 2) r.decoded = false;
    r.lastVideo = at;
    const Frame target = at - mediaDelay;
    auto &old = slotFor(target);
    if (target >= r.minTime && old.encoder == p.encoder && old.generation == r.generation &&
        old.data.payload.data && std::abs(old.time - target) <= 2 &&
        (r.decoded || old.data.payload.keyframe)) {
        if (r.nv) {
            // Keep the current muxer's DTS. Copy the *stored* composition
            // offset, even when the next GOP made a different B decision.
            p.pts = p.dts + (old.data.payload.pts - old.data.payload.dts);
            // The IDR reaches the muxer up to two slots before display.
            // Keep AAC silent through the entire pre-roll on a joined route.
            if (!r.decoded && r.joined) r.minTime = std::max(r.minTime, old.time);
            r.held = 0;
        }
        old.data.apply(p);
        r.aligned = r.decoded = true;
        if (!r.started) r.started = r.generation;
        return;
    }
    if (target < r.minTime && r.waiting && r.held < count && r.decoded) {
        // Advance by whole 16-frame cycles so delayed P frames still
        // refer to the last picture that preceded the switch.
        const int k = r.held++, refs = (count / 16) * 16;
        holdFrames[((k + 1) * refs / count) > (k * refs / count)][(r.before + k * refs / count + 1) % 16]
            .apply(p);
        return;
    }
    // Before the first captured frame, the grey pre-roll is intentional.
    if (target >= r.minTime && (r.joined || target >= r.firstVideo)) {
        if (r.joined && !r.started)
            ++mix.stats.joinWait;
        else
            ++mix.stats.videoGaps;
    }
    r.aligned = false;
    r.decoded = false;
    blank(r, p);
}
} // namespace neori::live
