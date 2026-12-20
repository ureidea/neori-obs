#include "sources.hpp"
#include <cmath>
#include <utility>

namespace neori::live {
struct Gate {
    obs_source_t *source;
    Events<bool> permitted;
    Deliveries deliveries;
    std::atomic<bool> track{};
    // Only the mix callback accesses these microphone diagnostics.
    Receipt previous{};
    Frame next{};
    Word generation{};
    static void mute(void *p, calldata_t *data) {
        static_cast<Gate *>(p)->permitted.push(now(), !calldata_bool(data, "muted"));
    }
    static void captured(void *p, obs_source_t *s, const audio_data *data, bool muted) {
        // Includes push-to-talk and push-to-mute. No PCM retained here.
        auto &gate = *static_cast<Gate *>(p);
        const auto at = os_gettime_ns();
        const bool allowed = !muted && !obs_source_muted(s);
        gate.permitted.push(frames(at), allowed);
        const bool watch = allowed && data && gate.track.load();
        gate.deliveries.push(data ? data->timestamp : 0, at, data ? data->frames : 0,
                             watch ? reinterpret_cast<const float *>(data->data[0]) : nullptr,
                             watch ? reinterpret_cast<const float *>(data->data[1]) : nullptr,
                             watch ? obs_source_get_volume(s) : 0);
    }
    explicit Gate(obs_source_t *s) : source(s) {
        permitted.push(now(), !obs_source_muted(s));
        signal_handler_connect(obs_source_get_signal_handler(s), "mute", mute, this);
        obs_source_add_audio_capture_callback(s, captured, this);
    }
    ~Gate() {
        obs_source_remove_audio_capture_callback(source, captured, this);
        signal_handler_disconnect(obs_source_get_signal_handler(source), "mute", mute, this);
    }
};
namespace {
struct Link {
    obs_source_t *parent;
    obs_sceneitem_t *item;
};
struct Source {
    enum Role { Microphone, Backing, Other, Chrome };
    obs_source_t *source;
    Role role;
    std::shared_ptr<Gate> gate;
    std::vector<Link> links;
    bool global = false, valid = false;
    bool seenA{}, seenB{}, confirmed{};
    uint64_t time{};
    Receipt before{};
    bool in(obs_source_t *scene) const {
        for (auto &link : links)
            if (link.parent == scene && obs_sceneitem_get_scene(link.item) &&
                obs_sceneitem_visible(link.item))
                return true;
        return false;
    }
};
bool isTab(obs_source_t *s) {
    return !strcmp(obs_source_get_id(s), "neori_tab");
}
bool usable(obs_source_t *s) {
    return s && !obs_source_removed(s) && obs_source_active(s) && obs_source_enabled(s) &&
           (obs_source_get_audio_mixers(s) & 1) &&
           obs_source_get_monitoring_type(s) != OBS_MONITORING_TYPE_MONITOR_ONLY;
}
void filterCheck(obs_source_t *, obs_source_t *filter, void *data) {
    const char *id = obs_source_get_id(filter);
    if (!strcmp(id, "neori_voice") || !strcmp(id, "neori_music")) *static_cast<bool *>(data) = true;
}
} // namespace

struct Graph {
    Settings cfg;
    std::vector<Source> nodes;
    obs_source_t *a{}, *b{};
    uint64_t ta{}, tb{}, fadeAt{}, duration{}, observed{};
    bool valid{}, oldFilter{}, mic{}, bed{}, changed{}, fading{};
    ~Graph() {
        for (auto &n : nodes) {
            for (auto &l : n.links) {
                obs_sceneitem_release(l.item);
                obs_source_release(l.parent);
            }
            n.gate.reset();
            obs_source_release(n.source);
        }
    }
    void add(obs_source_t *s, obs_source_t *parent = nullptr, obs_sceneitem_t *item = nullptr) {
        if (!s || !(obs_source_get_output_flags(s) & OBS_SOURCE_AUDIO) ||
            obs_source_get_type(s) != OBS_SOURCE_TYPE_INPUT || obs_source_removed(s))
            return;
        auto i = std::find_if(nodes.begin(), nodes.end(), [&](auto &x) { return x.source == s; });
        if (i == nodes.end()) {
            auto id = obs_source_get_uuid(s);
            if (!id) return;
            auto role = isTab(s)                                      ? Source::Chrome
                        : cfg.microphone == id                        ? Source::Microphone
                        : cfg.bed == Bed::Source && cfg.backing == id ? Source::Backing
                                                                      : Source::Other;
            if (role == Source::Microphone) mic = true;
            if (role == Source::Backing || (role == Source::Chrome && cfg.bed == Bed::Tab)) bed = true;
            obs_source_enum_filters(s, filterCheck, &oldFilter);
            nodes.push_back({obs_source_get_ref(s), role, {}, {}});
            i = nodes.end() - 1;
        }
        if (parent) {
            obs_sceneitem_addref(item);
            i->links.push_back({obs_source_get_ref(parent), item});
        } else
            i->global = true;
    }
    void build() {
        for (int ch = 1; ch < MAX_CHANNELS; ch++) {
            auto s = obs_get_output_source(ch);
            if (s) {
                add(s);
                obs_source_release(s);
            }
        }
        obs_enum_scenes(
            [](void *ctx, obs_source_t *s) {
                auto sc = obs_scene_from_source(s);
                if (sc)
                    obs_scene_enum_items(
                        sc,
                        [](obs_scene_t *parent, obs_sceneitem_t *item, void *ctx) {
                            static_cast<Graph *>(ctx)->add(obs_sceneitem_get_source(item),
                                                           obs_scene_get_source(parent), item);
                            return true;
                        },
                        ctx);
                return true;
            },
            this);
    }
    // The observer runs on the mix clock before libobs advances source queues.
    // The raw callback subsequently reads PCM only for the same time interval.
    void snapshot(obs_source_t *program, uint64_t fadeDuration) {
        observed = os_gettime_ns();
        changed = false;
        duration = fadeDuration;
        valid = true;
        a = program;
        b = nullptr;
        fadeAt = 0;
        fading = false;
        bool transition = program && obs_source_get_type(program) == OBS_SOURCE_TYPE_TRANSITION;
        if (transition) {
            a = obs_transition_get_source(program, OBS_TRANSITION_SOURCE_A);
            b = obs_transition_get_source(program, OBS_TRANSITION_SOURCE_B);
            if (b && duration && obs_transition_is_active(program)) {
                const auto t = obs_get_video_frame_time();
                const double f = obs_transition_get_time(program);
                // Video can reach 1 while OBS still retains the old A.
                // An unavailable fade origin must never turn it back up.
                fading = f > 0;
                if (fading && f < 1 && t == obs_get_video_frame_time())
                    fadeAt = t - uint64_t(std::llround(f * duration));
            }
        }
        auto parentTime = [](obs_source_t *s) -> uint64_t {
            return s && obs_source_active(s) && !obs_source_audio_pending(s)
                       ? obs_source_get_audio_timestamp(s)
                       : 0;
        };
        ta = parentTime(a);
        tb = parentTime(b);
        for (auto &n : nodes) {
            n.before = n.gate->deliveries.read();
            n.seenA = n.in(a);
            n.seenB = n.in(b);
            n.confirmed = true;
            n.valid = !obs_source_audio_pending(n.source);
            n.time = obs_source_get_audio_timestamp(n.source);
        }
        if (transition) {
            obs_source_release(a);
            obs_source_release(b);
        }
    }
    // A swap can straddle render and raw. Never render a new input from
    // this older mix. Keep only routes common to both program views and
    // retain the original render timestamps, gain and permission checks.
    void recheck(obs_source_t *program) {
        const bool transition = program && obs_source_get_type(program) == OBS_SOURCE_TYPE_TRANSITION;
        auto left = transition ? obs_transition_get_source(program, OBS_TRANSITION_SOURCE_A) : program;
        auto right = transition ? obs_transition_get_source(program, OBS_TRANSITION_SOURCE_B) : nullptr;
        changed = left != a || right != b;
        for (auto &n : nodes)
            n.confirmed = n.global || (n.in(left) && (!right || n.in(right)));
        if (transition) {
            obs_source_release(left);
            obs_source_release(right);
        }
    }
    void collect(Capture &out, uint64_t ts, Mode mode, Session &session, Trace &trace, Frame origin,
                 BedRoute &route, Entry &selected) {
        out.control = {mode, cfg.bed, cfg.effects};
        const bool solo = mode == Mode::Song && cfg.bed != Bed::Manual;
        if (!valid) return;
        valid = false;
        if (oldFilter || !mic) {
            trace.both(out.generation, out.at - origin, Inactive, packetSize);
            return;
        }
        const auto collected = os_gettime_ns();
        auto delta = [ts](uint64_t t) { return t ? Frame(t) - Frame(ts) : INT64_MIN; };
        for (auto &n : nodes) {
            // A mode boundary can straddle a mixer block. Keep the shared
            // microphone, while withholding ambiguous music for this block.
            if (mode == Mode::Off && n.role != Source::Microphone) continue;
            if (n.role == Source::Other && solo) continue;
            if (n.role == Source::Backing && !solo) continue;
            const bool voice = n.role == Source::Microphone;
            if (n.role == Source::Backing) {
                route.identity = n.gate.get();
                route.pending = !n.valid;
            }
            const auto after = n.gate->deliveries.read();
            const auto post = obs_source_get_audio_timestamp(n.source);
            auto eligibility = Eligibility::Other;
            const bool visibleA = n.seenA && n.in(a), visibleB = n.seenB && n.in(b);
            auto report = [&](Cause why, unsigned prefix = 0) {
                Entry e{out.generation, out.at - origin, why, voice ? 0 : 1, packetSize,
                        delta(n.time), delta(ta), delta(tb), after.frames, prefix, n.before.serial,
                        after.serial, delta(after.stamp), delta(after.arrival), delta(post), after.end,
                        delta(n.before.stamp), delta(n.before.arrival), n.before.end, n.before.frames};
                e.route = eligibility;
                e.pending = !n.valid;
                e.race = unsigned(n.before.busy) | (unsigned(after.busy) << 1);
                if (voice) {
                    auto &g = *n.gate;
                    if (g.generation == out.generation && g.next == out.at)
                        e.evidence = {g.previous.serial, g.previous.end};
                    g.previous = after;
                    g.generation = out.generation;
                    g.next = out.at + packetSize;
                }
                e.observeNs = delta(observed);
                e.collectNs = delta(collected);
                if (voice || n.role == Source::Backing)
                    e.view = visibleA | (visibleB << 1) | (n.global << 2) | ((b != nullptr) << 3) |
                             (changed << 4) | (!n.confirmed << 5);
                if (n.role == Source::Backing)
                    selected = e;
                else
                    trace.add(e);
            };
            bool busy{};
            const auto allowed = n.gate->permitted.interval(out.at, out.at + packetSize, &busy);
            if (!allowed.value_or(false)) {
                if (n.role == Source::Backing) eligibility = Eligibility::Permission;
                report(busy ? Locked : allowed ? Denied : Unknown);
                continue;
            }
            if (!n.confirmed) {
                if (n.role == Source::Backing) eligibility = Eligibility::Transition;
                report(ProgramChanged);
                continue;
            }
            const bool tab = n.role == Source::Chrome;
            auto parentOK = [&](uint64_t time) {
                return tab || (placement(time, ts) >= 0 && placement(n.time, time) >= 0);
            };
            const bool left = visibleA && parentOK(ta), right = visibleB && parentOK(tb);
            const int offset = placement(n.time, ts);
            // Recovery is limited to a single, stationary program route.
            // A scene fade has its own gain clock and cannot be retimed.
            if (n.role == Source::Backing) {
                const float volume = obs_source_get_volume(n.source);
                if (offset != 0) eligibility = Eligibility::Placement;
                else if (!usable(n.source)) eligibility = Eligibility::Inactive;
                else if (b || changed) eligibility = Eligibility::Transition;
                else if (!n.global && !visibleA) eligibility = Eligibility::Invisible;
                else if (!n.global && !left) eligibility = Eligibility::ParentTime;
                else if (!post || std::abs(delta(post) - Frame(nanos(packetSize))) > 2)
                    eligibility = Eligibility::PostTime;
                else if (!n.gate->permitted.interval(out.at - packetSize, out.at + packetSize).value_or(false))
                    eligibility = Eligibility::History;
                else if (!(volume > 0)) eligibility = Eligibility::Fader;
                else {
                    eligibility = Eligibility::Eligible;
                    route = {&n.gate->deliveries, a, volume, obs_source_get_sync_offset(n.source),
                             n.before, after, !n.valid, n.gate.get()};
                }
            }
            if (!tab && (!n.valid || !usable(n.source) || offset < 0)) {
                report(!n.valid ? PendingInput : offset < 0 ? Outside : Inactive);
                continue;
            }
            if (!n.global && !left && !right) {
                report(visibleA || visibleB ? Parent : Hidden);
                continue;
            }
            if (n.role == Source::Chrome) {
                if (solo && cfg.bed == Bed::Tab && session.tab == n.source && usable(n.source)) {
                    out.bed = true;
                    out.tabGain = obs_source_get_volume(n.source);
                }
                continue;
            }

            obs_source_audio_mix audio{};
            obs_source_get_audio_mix(n.source, &audio);
            auto l = audio.output[0].data[0], r = audio.output[0].data[1];
            if (!l || !r) {
                if (n.role == Source::Backing) {
                    route.input = nullptr;
                    eligibility = Eligibility::Data;
                }
                report(NoData);
                continue;
            }
            bool audible = false;
            if (voice)
                out.voice = true;
            else
                out.bed = true;
            for (int j = offset; j < packetSize; ++j) {
                const int i = j - offset;
                audible |= l[i] != 0 || r[i] != 0;
                float gain = 1;
                if (!n.global && left != right) {
                    if (fadeAt) {
                        const auto f =
                            std::clamp(double(int64_t(ts + nanos(j)) - int64_t(fadeAt)) / duration, 0., 1.);
                        gain = float(right ? f : 1 - f);
                    } else if (!left || fading)
                        gain = 0;
                }
                if (voice)
                    out.mic[j] = .5f * (l[i] + r[i]) * gain;
                else {
                    out.left[j] += l[i] * gain;
                    out.right[j] += r[i] * gain;
                }
            }
            report(!audible ? Silent : offset ? Partial : Passed, offset);
        }
    }
};

static thread_local Sources *creating;
void Sources::install() {
    obs_source_info info{};
    info.id = "neori_clock_observer";
    info.type = OBS_SOURCE_TYPE_INPUT;
    info.output_flags = OBS_SOURCE_AUDIO | OBS_SOURCE_CAP_DISABLED;
    info.get_name = [](void *) { return "neori clock"; };
    info.create = [](obs_data_t *, obs_source_t *) -> void * { return creating; };
    info.destroy = [](void *) {};
    info.audio_render = [](void *p, uint64_t *, obs_source_audio_mix *, uint32_t, size_t, size_t) {
        if (p) static_cast<Sources *>(p)->snapshot();
        return false;
    };
    obs_register_source(&info);
    info.id = "neori_tab";
    info.output_flags = OBS_SOURCE_AUDIO;
    info.get_name = [](void *) { return "neori ・ 伴奏（Chrome）"; };
    info.create = [](obs_data_t *, obs_source_t *s) -> void * { return s; };
    // The extension never adds a second, unprocessed copy to the normal mix.
    info.audio_render = [](void *, uint64_t *, obs_source_audio_mix *, uint32_t, size_t, size_t) {
        return false;
    };
    obs_register_source(&info);
}
Sources::Sources(Mix &m) : mix(m) {
    creating = this;
    tap = obs_source_create_private("neori_clock_observer", "neori observer", nullptr);
    creating = nullptr;
    audio_convert_info fmt{rate, AUDIO_FORMAT_FLOAT_PLANAR, SPEAKERS_STEREO, true};
    obs_add_raw_audio_callback(0, &fmt, collect, this);
}
Sources::~Sources() {
    obs_remove_raw_audio_callback(0, collect, this);
    if (auto tab = mix.tabSession.tab.exchange(nullptr)) mix.tabSession.timeline.detach(Music, tab, now());
    obs_source_release(tap);
    obs_wait_for_destroy_queue();
    obs_source_release(program);
    delete pending.exchange(nullptr);
    delete retired.exchange(nullptr);
}
// SetTransition clears the old transition's A/B before the frontend event.
// Read the committed channel on the UI thread, never take the OBS view lock
// (also held during video rendering) on the audio thread.
void Sources::refreshProgram() {
    auto source = obs_get_output_source(0);
    uint64_t fade = 0;
    if (source && obs_source_get_type(source) == OBS_SOURCE_TYPE_TRANSITION &&
        !strcmp(obs_source_get_id(source), "fade_transition"))
        fade = uint64_t(std::max(0, obs_frontend_get_transition_duration())) * 1000000;
    {
        std::lock_guard lock(programMutex);
        if (program != source || duration != fade) {
            std::swap(program, source);
            duration = fade;
            ++revision;
        }
    }
    obs_source_release(source);
}
void Sources::refresh(const Settings &s) {
    refreshProgram();
    auto next = std::make_unique<Graph>();
    next->cfg = s;
    next->build();
    std::erase_if(gates, [](const auto &entry) { return entry.second.expired(); });
    for (auto &node : next->nodes) {
        auto &gate = gates[node.source];
        node.gate = gate.lock();
        if (!node.gate) {
            node.gate = std::make_shared<Gate>(node.source);
            gate = node.gate;
        }
        node.gate->track = node.role == Source::Backing;
    }
    hasMic = next->mic && tap;
    hasBed = next->bed;
    legacy = next->oldFilter;
    auto &session = mix.tabSession;
    const void *tab = nullptr;
    if (s.bed == Bed::Tab)
        for (auto &n : next->nodes) {
            if (n.role != Source::Chrome || !obs_source_active(n.source)) continue;
            if (tab) {
                tab = nullptr;
                break;
            }
            tab = n.source;
        }
    if (tab != session.tab) {
        if (auto old = session.tab.exchange(nullptr)) session.timeline.detach(Music, old, now());
        if (tab && session.timeline.attach(Music, tab, now(), false, tab)) session.tab = tab;
    }
    // UI owns reclamation. Publish before draining: a second handoff waits
    // until the retired slot is clear, never blocking the audio thread.
    delete pending.exchange(next.release());
    delete retired.exchange(nullptr);
}
void Sources::snapshot() {
    snapshotGen = 0;
    const Word gen = mix.active;
    if (!gen) return;
    if (!retired.load()) {
        if (auto next = pending.exchange(nullptr)) {
            retired.store(graph.release());
            graph.reset(next);
        }
    } else if (pending.load()) {
        mix.captureTrace.both(gen, now() - mix.armed, SkippedRefresh, 0);
        return;
    }
    if (graph && readProgram(false)) snapshotGen = gen;
}
bool Sources::readProgram(bool recheck) {
    std::unique_lock lock(programMutex, std::try_to_lock);
    if (!lock) return false;
    auto current = obs_source_get_ref(program);
    const auto fade = duration;
    snapshotRevision = revision.load();
    lock.unlock();
    if (recheck)
        graph->recheck(current);
    else
        graph->snapshot(current, fade);
    obs_source_release(current);
    return !recheck || snapshotRevision == revision;
}
void Sources::collect(void *ptr, size_t, audio_data *a) {
    auto &self = *static_cast<Sources *>(ptr);
    auto &m = self.mix;
    const Word snap = std::exchange(self.snapshotGen, 0u);
    auto gen = m.active.load();
    if (!gen || frames(a->timestamp) < m.armed) return;
    const Frame relative = frames(a->timestamp) - m.armed;
    if (a->frames != packetSize) {
        m.captureTrace.both(gen, relative, ShortBlock, a->frames);
        return;
    }
    auto c = &self.scratch;
    *c = {};
    BedRoute route;
    Entry selected{};
    c->generation = gen;
    c->at = frames(a->timestamp);
    if (std::abs(c->at - self.cursor) <= 1) c->at = self.cursor;
    self.cursor = c->at + packetSize;
    if (snap == gen && self.graph &&
        (self.snapshotRevision == self.revision || self.readProgram(true))) {
        const auto state = self.changes.interval(c->at, c->at + packetSize);
        self.graph->collect(*c, a->timestamp, state.value_or(Mode::Off), m.tabSession,
                             m.captureTrace, m.armed, route, selected);
    } else {
        m.captureTrace.both(gen, relative, snap == gen ? ProgramChanged : NoSnapshot, a->frames);
        ++m.stats.gaps;
    }
    auto result = self.backing.submit(*c, route, [&](const Capture &packet) {
        if (auto slot = m.inbox.reserve()) {
            *slot = packet;
            m.inbox.publish();
        } else {
            m.captureTrace.both(gen, packet.at - m.armed, FullQueue, packetSize);
            ++m.stats.overflow;
        }
    });
    if (selected.gen) {
        selected.evidence = self.backing.evidence;
        if (selected.evidence.proof == Proof::Concurrent && !selected.race)
            selected.race = selected.evidence.priorSerial ? 4 : 8;
        switch (result) {
        case Alignment::Hold: selected.why = Holding; break;
        case Alignment::Recovered: selected.why = Recovered; break;
        case Alignment::Consumed: selected.why = Consumed; break;
        case Alignment::Uncertain:
            if (selected.why == Passed || selected.why == Silent) selected.why = Uncertain;
            break;
        default: break;
        }
        m.captureTrace.add(selected);
    }
}
} // namespace neori::live
