#include "encoder.hpp"
#include <media-io/video-frame.h>
namespace neori::live {
thread_local Encoder *Encoder::creating = nullptr;

void Encoder::install() {
    obs_output_info info{};
    info.id = "neori_internal_av";
    info.flags = OBS_OUTPUT_AV | OBS_OUTPUT_ENCODED;
    info.get_name = [](void *) { return "neori internal"; };
    info.create = [](obs_data_t *, obs_output_t *) -> void * { return creating; };
    info.destroy = [](void *) {};
    info.start = [](void *ptr) {
        auto o = static_cast<Encoder *>(ptr)->sink;
        return obs_output_can_begin_data_capture(o, 0) && obs_output_initialize_encoders(o, 0) &&
               obs_output_begin_data_capture(o, 0);
    };
    info.stop = [](void *ptr, uint64_t) { obs_output_end_data_capture(static_cast<Encoder *>(ptr)->sink); };
    info.encoded_packet = [](void *ptr, encoder_packet *p) { static_cast<Encoder *>(ptr)->receive(p); };
    info.encoded_audio_codecs = "aac";
    info.encoded_video_codecs = "h264";
    obs_register_output(&info);
}

bool Encoder::prepare() {
    obs_video_info vi{};
    obs_audio_info ai{};
    if (!obs_get_video_info(&vi) || !obs_get_audio_info(&ai) || ai.samples_per_sec != rate ||
        ai.speakers != SPEAKERS_STEREO || !vi.fps_den || vi.fps_num % vi.fps_den ||
        vi.output_format != VIDEO_FORMAT_NV12 || vi.colorspace != VIDEO_CS_709 ||
        vi.range != VIDEO_RANGE_PARTIAL)
        return false;
    width = vi.output_width;
    height = vi.output_height;
    fps = vi.fps_num / vi.fps_den;
    if ((fps != 30 && fps != 60) || width < 16 || height < 16 || width > 1920 || height > 1080) return false;
    audio_output_info ao{
        "neori pcm",
        rate,
        AUDIO_FORMAT_FLOAT_PLANAR,
        SPEAKERS_STEREO,
        [](void *p, uint64_t, uint64_t, uint64_t *out, uint32_t active, audio_output_data *d) {
            return (active & 1) && static_cast<Encoder *>(p)->pump(out, d);
        },
        this};
    video_output_info vo{"neori waiting", VIDEO_FORMAT_NV12, vi.fps_num, vi.fps_den,
                         vi.output_width, vi.output_height,  12,         vi.colorspace,
                         vi.range};
    if (audio_output_open(&audio, &ao) != AUDIO_OUTPUT_SUCCESS ||
        video_output_open(&video, &vo) != VIDEO_OUTPUT_SUCCESS)
        return false;
    auto cfg = obs_data_create();
    obs_data_set_string(cfg, "preset", "ultrafast");
    obs_data_set_string(cfg, "rate_control", "CBR");
    obs_data_set_string(cfg, "x264opts", "bframes=0 threads=1 sync-lookahead=0");
    obs_data_set_int(cfg, "bitrate", 3000);
    obs_data_set_int(cfg, "keyint_sec", 1);
    gray = obs_video_encoder_create("obs_x264", "neori waiting", cfg, nullptr);
    obs_data_release(cfg);
    cfg = obs_data_create();
    obs_data_set_int(cfg, "bitrate", 160);
    aac = obs_audio_encoder_create("ffmpeg_aac", "neori audio", cfg, 0, nullptr);
    obs_data_release(cfg);
    if (!aac || !gray) return false;
    obs_encoder_set_video(gray, video);
    obs_encoder_set_audio(aac, audio);
    creating = this;
    sink = obs_output_create("neori_internal_av", "neori private", nullptr, nullptr);
    creating = nullptr;
    if (!sink) return false;
    obs_output_set_video_encoder(sink, gray);
    obs_output_set_audio_encoder(sink, aac, 0);
    live = true;
    return obs_output_start(sink) && obs_encoder_get_frame_size(aac) == packetSize;
}

Encoder::~Encoder() {
    live = false;
    if (sink) {
        obs_output_force_stop(sink);
        obs_output_release(sink);
    }
    if (aac) obs_encoder_release(aac);
    if (gray) obs_encoder_release(gray);
    obs_wait_for_destroy_queue();
    if (audio) audio_output_close(audio);
    if (video) video_output_close(video);
}

bool Encoder::pump(uint64_t *out, audio_output_data *data) {
    if (!live || failed) return false;
    const auto gen = mix.active.load();
    if (!gen && !current && !drain && ready()) return false;
    const auto origin = mix.anchor.load();
    const auto at = now();
    if (gen != current) {
        current = gen;
        next = base = 0;
        drain = 6; // flush overlap from the previous generation through untagged silence
    }
    Tag tag{0, 0, tick};
    if (drain)
        --drain;
    else if (gen && origin && soundReady && at >= origin + 1220 * 48) {
        if (!base) next = base = origin;
        const Frame deadline = next + delayPackets * packetSize + mix.guard.load() - 200 * 48;
        const bool wait = at + packetSize < deadline && !mix.fault;
        auto l = reinterpret_cast<float *>(data[0].data[0]);
        auto r = reinterpret_cast<float *>(data[0].data[1]);
        tag = {gen, next, tick};
        auto res = mix.read(gen, next, l, r, wait, tag.input);
        if (res == Mix::Wait) {
            ++mix.stats.retries;
            return false;
        }
        tag.read = now();
        if (res == Mix::Missing) {
            auto &c = mix.stats;
            ++c.missing;
            if (tag.input.reasons & Mix::Busy) ++c.readBusy;
            if (tag.input.reasons & Mix::Generation) ++c.wrongGeneration;
            if (tag.input.reasons & Mix::Absent) ++c.absent;
            if (tag.input.reasons & Mix::Pending) ++c.pending;
            for (int i = 0; i < packetSize; ++i)
                tag.zeros += l[i] == 0 && r[i] == 0;
            if (tag.zeros == packetSize) ++c.missingZero;
        }
        next += packetSize;
    }
    if (!tick) clockStart = os_gettime_ns();
    *out = clockStart + nanos(tick * packetSize);
    // Delay publishing the first image until the paired encoder has seen PCM.
    // Its original timestamp must be preserved even when the producer yields.
    while (tick >= 2 && picture * (rate / fps) <= tick * packetSize) {
        video_frame f{};
        if (!video_output_lock_frame(video, &f, 1, clockStart + nanos(picture * (rate / fps)))) {
            failed = true;
            return false;
        }
        memset(f.data[0], 67, f.linesize[0] * height);
        memset(f.data[1], 128, f.linesize[1] * height / 2);
        video_output_unlock_frame(video);
        ++picture;
    }
    {
        std::lock_guard g(audioLock);
        tags[tick % size] = tag;
    }
    ++tick;
    return true;
}

void Encoder::receive(encoder_packet *p) {
    if (!live) return;
    if (!p || !p->data || !p->size) {
        failed = true;
        return;
    }
    if (p->type == OBS_ENCODER_VIDEO) {
        if (!imageReady) {
            if (!p->keyframe || std::abs(p->sys_dts_usec - int64_t(clockStart / 1000)) > 1) {
                failed = true;
                return;
            }
            waiting.keep(*p);
            imageReady = true;
        }
        return;
    }
    if (p->pts < 0) return;
    const Frame k = p->pts / packetSize;
    if (k == 20 && !soundReady) {
        silence.keep(*p);
        soundReady = true;
    }
    Tag tag;
    {
        std::lock_guard g(audioLock);
        tag = tags[k % size];
    }
    if (tag.tick != k || !tag.generation || tag.generation != mix.active) return;
    auto &e = encoded[(tag.position / packetSize) % size];
    std::lock_guard write(e.lock);
    e.packet.keep(*p);
    e.tag = tag;
    e.completed = now();
    const Frame left = tag.position + delayPackets * packetSize - e.completed;
    Counters::minimum(mix.stats.minEncode, left);
    if (left < 0) ++mix.stats.late;
}
void Encoder::play(encoder_packet &p, Word gen, Frame source, Audit &audit) {
    const Frame origin = mix.anchor.load();
    if (!origin || source < origin - packetSize / 2) return quiet(p);
    const Frame pos = origin + (source - origin + packetSize / 2) / packetSize * packetSize;
    // A producer for a *different* instant must not make us drop this
    // packet. Recording and streaming can read the same slot concurrently.
    const Frame demand = now();
    auto &e = encoded[(pos / packetSize) % size];
    std::shared_lock g(e.lock, std::try_to_lock);
    if (!g) ++mix.stats.contended;
    if (g && e.tag.generation == gen && e.tag.position == pos && e.packet.payload.data) {
        Counters::minimum(mix.stats.minDemand, demand - e.completed);
        e.packet.apply(p);
        auto &tag = e.tag;
        audit.last = {p.pts, pos - origin, tag.input.arrived ? tag.input.arrived - origin : -1,
                      tag.read - origin, e.completed - origin, demand - origin, now() - origin,
                      tag.input.reasons, tag.zeros};
        if (!audit.count++) audit.first = audit.last;
        if (tag.input.reasons && audit.issues++ < audit.problems.size())
            audit.problems[audit.issues - 1] = audit.last;
    } else {
        mix.stats.lastSilence = now();
        ++mix.stats.substituted;
        quiet(p);
    }
}

void Encoder::Audit::report(const char *route) const {
    if (!count) return;
    auto log = [&](const char *label, const Event &e) {
        blog(LOG_INFO,
             "[neori] AAC %s %s pts %lld src %lld arrived %lld read %lld encoded %lld demand %lld "
             "applied %lld reason %u missingZeros %d",
             route, label, (long long)e.pts, (long long)e.source, (long long)e.arrival, (long long)e.read,
             (long long)e.encoded, (long long)e.demand, (long long)e.applied, e.reasons, e.zeros);
    };
    log("first", first);
    for (size_t i = 0; i < issues && i < problems.size(); ++i)
        log("partial", problems[i]);
    log("last", last);
}
} // namespace neori::live
