#include "studio.hpp"
#include "settings.hpp"
#include <util/config-file.h>
#include <string_view>
#ifdef _WIN32
#include <QSettings>
#include <windows.h>
#endif

OBS_DECLARE_MODULE()
MODULE_EXPORT const char *obs_module_name(void) {
    return "neori";
}
MODULE_EXPORT const char *obs_module_description(void) {
    return "neori " NEORI_VERSION;
}

namespace neori::live {
namespace {
std::unique_ptr<Studio> studio;
void reportInputs(Mix &mix, bool totals) {
    for (auto trace : {&mix.captureTrace, &mix.hopTrace, &mix.resultTrace}) {
        const char *stage = trace == &mix.captureTrace ? "capture" : trace == &mix.hopTrace ? "hop" : "result";
        trace->drain([&](Entry e) {
            if (trace == &mix.resultTrace) {
                blog(LOG_INFO, "[neori] result lane=%d gen=%u sample=%.0f cause=%s submitNs=%.0f replyNs=%.0f",
                     e.lane, e.gen, double(e.at), causes[e.why], double(e.observeNs), double(e.collectNs));
                return;
            }
            blog(LOG_INFO, "[neori] %s lane=%d gen=%u sample=%.0f anchor=%.0f cause=%s frames=%u "
                 "sourceNs=%.0f aNs=%.0f bNs=%.0f received=%u prefix=%u "
                 "before=%.0f after=%.0f inputNs=%.0f arrivalNs=%.0f postNs=%.0f delivered=%.0f "
                 "preInputNs=%.0f preArrivalNs=%.0f preDelivered=%.0f preFrames=%u "
                 "route=%s prior=%.0f priorEnd=%.0f matches=%u proof=%s race=%u pending=%d view=%u "
                 "observeNs=%.0f collectNs=%.0f",
                 stage, e.lane, e.gen, double(e.at), mix.anchor ? double(mix.anchor - mix.armed) : -1.,
                 causes[e.why], e.frames, double(e.source), double(e.a), double(e.b), e.captured, e.prefix,
                 double(e.before), double(e.after), double(e.inputNs), double(e.arrivalNs),
                 double(e.postNs), double(e.delivered), double(e.preInputNs), double(e.preArrivalNs),
                 double(e.preDelivered), e.preFrames, routeNames[int(e.route)],
                 double(e.evidence.priorSerial), double(e.evidence.priorEnd), e.evidence.candidates,
                 proofNames[int(e.evidence.proof)], e.race, int(e.pending), e.view,
                 double(e.observeNs), double(e.collectNs));
        });
        if (!totals) continue;
        for (int lane : {0, 1})
            for (int i = 0; i < CauseCount; ++i)
                if (auto n = trace->counts[lane][i].load())
                    blog(LOG_INFO, "[neori] total %s lane=%d %s=%u lost=%u", stage, lane,
                         causes[i], n, trace->lost.load());
    }
}
QString path(const char *relative) {
    char *p = obs_module_file(relative);
    auto value = QString::fromUtf8(p);
    bfree(p);
    return value;
}
// Only the Simple, single-track path has been verified to call our
// packet callback before the first packet. Do not change the user's profile.
bool nvProfile() {
    auto c = obs_frontend_get_profile_config();
    auto name = c ? config_get_string(c, "SimpleOutput", "StreamEncoder") : nullptr;
    return name && !strcmp(name, "nvenc");
}
bool nativeAvailable() {
    const char *id;
    for (size_t i = 0; obs_enum_encoder_types(i, &id); ++i)
        if (!strcmp(id, "obs_nvenc_h264_tex")) return true;
    return false;
}
bool supportedProfile() {
    auto c = obs_frontend_get_profile_config();
    if (!c) return false;
    auto get = [&](const char *key, const char *section = "SimpleOutput") -> std::string_view {
        auto v = config_get_string(c, section, key);
        return v ? v : "";
    };
    const auto audio = get("StreamAudioEncoder");
    const bool nv = nvProfile() && nativeAvailable();
    const bool x264 = get("StreamEncoder") == "x264" && get("Preset") == "ultrafast";
    return get("Mode", "Output") == "Simple" && get("RecQuality") == "Stream" &&
           (get("RecFormat2") == "mkv" || (nv && get("RecFormat2") == "hybrid_mp4")) && (nv || x264) &&
           !config_get_bool(c, "Stream1", "EnableMultitrackVideo") &&
           !config_get_bool(c, "SimpleOutput", "RecRB") && (audio.empty() || audio == "aac") &&
           config_get_int(c, "SimpleOutput", "ABitrate") == 160 &&
           !config_get_bool(c, "Output", "DelayEnable") &&
           !config_get_bool(c, "SimpleOutput", "VodTrackEnabled");
}
void save(obs_data_t *data, bool saving, void *) {
    if (!studio) return;
    auto &s = studio->settings;
    auto text = [&](const char *key, std::string &v) {
        if (saving)
            obs_data_set_string(data, key, v.c_str());
        else
            v = obs_data_get_string(data, key);
    };
    text("neori020.mic", s.microphone);
    text("neori020.music", s.backing);
    if (saving)
        obs_data_set_int(data, "neori020.input", int(s.bed));
    else {
        const auto n = obs_data_get_int(data, "neori020.input");
        s.bed = n == 0 ? Bed::Manual : n == 2 ? Bed::Tab : Bed::Source;
    }
    syncEffects(data, saving, s.effects);
    if (!saving) ++studio->revision;
}
void event(obs_frontend_event e, void *) {
    if (!studio) return;
    auto &s = *studio;
    switch (e) {
    case OBS_FRONTEND_EVENT_FINISHED_LOADING:
        s.initialize();
        break;
    case OBS_FRONTEND_EVENT_TRANSITION_CHANGED:
    case OBS_FRONTEND_EVENT_TRANSITION_DURATION_CHANGED:
        if (s.sources) s.sources->refreshProgram();
        break;
    case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
    case OBS_FRONTEND_EVENT_PROFILE_CHANGING:
        s.select(Mode::Off, s.outputs.activation() == Outputs::Activation::Waiting);
        s.sources.reset();
        break;
    case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
    case OBS_FRONTEND_EVENT_PROFILE_CHANGED:
        if (s.started) s.initialize();
        break;
    case OBS_FRONTEND_EVENT_STREAMING_STARTING:
    case OBS_FRONTEND_EVENT_RECORDING_STARTING: {
        const bool stream = e == OBS_FRONTEND_EVENT_STREAMING_STARTING;
        auto out = stream ? obs_frontend_get_streaming_output() : obs_frontend_get_recording_output();
        s.outputs.attach(stream, out, nvProfile());
        obs_output_release(out);
        break;
    }
    case OBS_FRONTEND_EVENT_STREAMING_STOPPED:
    case OBS_FRONTEND_EVENT_RECORDING_STOPPED: {
        const bool unsupported = s.outputs.unsupported;
        reportInputs(s.mix, true);
        s.outputs.detach(e == OBS_FRONTEND_EVENT_STREAMING_STOPPED);
        auto &c = s.mix.stats;
        auto t = s.mix.timing();
        blog(LOG_INFO,
             "[neori] PCM retries %.0f missingBusy %.0f generation %.0f absent %.0f pending %.0f "
             "missingZeroBlocks %.0f",
             double(c.retries), double(c.readBusy), double(c.wrongGeneration), double(c.absent),
             double(c.pending), double(c.missingZero));
        blog(LOG_INFO,
             "[neori] blocks %.0f mean %.2f p99 %.2f max %.2f slack %.2f ms, "
             "AAC %.0f missing %.0f late %.0f silence %.0f busy %.0f min margin %.2f ms, "
             "input gaps %.0f overflow %.0f video gaps %.0f join wait %.0f restarts %.0f unsupported %d",
             double(t.count), t.total / std::max<double>(1, t.count), t.p99(), t.peak, t.minimum,
             double(c.packets), double(c.missing), double(c.late), double(c.substituted), double(c.contended),
             c.minDemand == INT64_MAX ? 0 : c.minDemand / 48., double(c.gaps), double(c.overflow),
             double(c.videoGaps), double(c.joinWait), double(c.resets), int(unsupported));
        break;
    }
    case OBS_FRONTEND_EVENT_RECORDING_PAUSED:
    case OBS_FRONTEND_EVENT_RECORDING_UNPAUSED:
        s.outputs.resetRoute(false);
        break;
    case OBS_FRONTEND_EVENT_EXIT:
    case OBS_FRONTEND_EVENT_SCRIPTING_SHUTDOWN:
        studio.reset();
        break;
    default:
        break;
    }
}
} // namespace
void Studio::initialize() {
    sources = std::make_unique<Sources>(mix);
    sources->refresh(settings);
    ++revision;
    if (started) return;
    started = true;
#ifdef _WIN32
    QSettings machine("HKEY_LOCAL_MACHINE\\SOFTWARE\\neori\\AudioEngine", QSettings::Registry64Format);
    machine.setFallbacksEnabled(false);
    auto program = machine.value("Executable").toString();
    if (program.size() < 4 || !program[0].isLetter() || program[1] != ':' ||
        (program[2] != '/' && program[2] != '\\')) program.clear();
    // Use the loaded image as the trust anchor even with a relative OBS module path.
    HMODULE module{};
    wchar_t dll[32768]{};
    DWORD length = 0;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&studio), &module))
        length = GetModuleFileNameW(module, dll, DWORD(std::size(dll)));
    const auto reference = bundledReference(
        length && length < std::size(dll) ? QString::fromWCharArray(dll, int(length)) : QString{},
        path("neori-reference.exe"));
#else
    auto program = path("neori-engine");
    Program reference{path("neori-reference")};
#endif
    worker = std::make_unique<Worker>(mix, program, reference, now, [](bool test, Stage stage) {
        blog(stage == Stage::Ready ? LOG_INFO : LOG_WARNING, "[neori] engine=%s stage=%s",
             test ? "reference" : "official", stageName(stage));
    });
    worker->start();
    QObject::connect(&timer, &QTimer::timeout, &timer, [this] { update(); });
    timer.start(60);
}
void Studio::update() {
    reportInputs(mix, false);
    outputs.poll();
    if (!sources) return;
    static unsigned tick = 0;
    if (!(tick++ % 5)) {
        sources->refresh(settings);
        profileOK = supportedProfile();
    }
    if (!preparing && profileOK && sources->hasMic && !outputs.attached()) {
        preparing = true;
        if (!encoder.prepare())
            encoder.failed = true;
        else
            outputs.prepare();
    }
}
void Studio::apply() {
    ++revision;
    if (sources) sources->refresh(settings);
    obs_frontend_save();
}
void Studio::select(Mode m, bool cancelWaiting) {
    if (m != Mode::Off && (!worker || !worker->available() || !supportedProfile() || !sources || !sources->hasMic || sources->legacy ||
                           (settings.bed == Bed::Source && settings.microphone == settings.backing)))
        return;
    const auto at = now();
    if (outputs.select(m, cancelWaiting) && sources) sources->select(m, at);
}
QString Studio::status(Outputs::Activation activation) const {
    if (!sources) return "入力を確認中…";
    if (outputs.unsupported && outputs.attached() && (outputs.mode != Mode::Off || outputs.restoring()))
        return "未対応の出力です。録画・配信を止めて設定を確認してください";
    if (outputs.unsupported || !profileOK)
        return outputs.mode == Mode::Off
                   ? "設定を確認してください。基本 · NVENC H.264 または x264 ultrafast · AAC 160"
                   : "未対応の設定です。OBS の元の音が出る可能性があります";
    if (outputs.recovering()) return "映像を待っています。音声も一時停止中です";
    if (outputs.cancelling()) return "切り替えを取り消しています…";
    if (outputs.restoring()) return "通常の OBS に戻しています…\n音と映像が約 1.5 秒分飛びます";
    if (activation == Outputs::Activation::Waiting)
        return outputs.mode == Mode::Song ? "歌唱への切り替え待ち\n今は OBS の音がそのまま流れます"
                                          : "雑談への切り替え待ち\n今は OBS の音がそのまま流れます";
    if (sources->legacy) return "旧版のフィルターがあります。別のシーンコレクションでお試しください";
    if (!sources->hasMic)
        return settings.microphone.empty() ? "最初にマイクを選んでください" : "マイクが見つかりません";
    if (settings.bed == Bed::Source && settings.microphone == settings.backing)
        return "伴奏には別の音源を選んでください";
    if (encoder.failed) return "圧縮を準備できません。映像と音声の設定を確認してください";
    if (!encoder.ready())
        return outputs.attached() && !preparing ? "配信・録画を終了すると準備を始めます" : "音声と映像を準備中…";
    if (outputs.mode == Mode::Off) {
        if (worker && (worker->available() ||
                       (outputs.attached() && !mix.fault && worker->diagnostic() == Stage::Ready)))
            return "OBS の音と映像をそのまま使用";
        return mix.fault ? "エンジンを確認できません。OBS の元の音が出ます。セットアップ後に OBS を再起動してください"
                         : "音声エンジンを確認中…";
    }
    if (!worker || !worker->available()) return "歌声を停止中です。処理の復旧を待っています";
    if (mix.stats.lastSilence && now() - mix.stats.lastSilence < rate * 3)
        return "音声の一部を無音にしました。録画で確認してください";
    if (activation == Outputs::Activation::Preparing)
        return outputs.mode == Mode::Song ? "歌唱を準備中…\n音と映像を合わせています"
                                          : "雑談を準備中…\n音と映像を合わせています";
    if (outputs.preparing(true)) return "配信の映像と音を合わせています…";
    if (outputs.preparing(false)) return "録画の映像と音を合わせています…";
    if (mix.fault) return "歌声を停止中です。処理の復旧を待っています";
    if (settings.bed != Bed::Manual && !sources->hasBed) return "指定した伴奏が見つかりません";
    if (settings.bed == Bed::Tab && !mix.tabSession.tabConnected) return "Chrome で伴奏タブを選んでください";
    if (worker->reference()) return "簡易エンジン · 動作確認用（歌声補正・ハモリなし）";
    if (settings.bed == Bed::Manual) return "1.5 秒遅延  ·  伴奏は OBS で切替";
    return outputs.mode == Mode::Song ? "1.5 秒遅延  ·  マイクと伴奏" : "1.5 秒遅延  ·  伴奏なし";
}
Studio::~Studio() {
    timer.stop();
    if (dock) obs_frontend_remove_dock("neori.controls");
    outputs.detach(false);
    outputs.detach(true);
    sources.reset();
    worker.reset();
}
} // namespace neori::live
bool obs_module_load() {
    using namespace neori::live;
    Encoder::install();
    Sources::install();
    studio = std::make_unique<Studio>();
    obs_frontend_add_save_callback(save, nullptr);
    obs_frontend_add_event_callback(event, nullptr);
    studio->dock = makePanel(*studio);
    if (!obs_frontend_add_dock_by_id("neori.controls", "neori", studio->dock.data()))
        delete studio->dock.data();
    return true;
}
void obs_module_unload() {
    using namespace neori::live;
    if (studio) {
        obs_frontend_remove_event_callback(event, nullptr);
        obs_frontend_remove_save_callback(save, nullptr);
    }
    studio.reset();
}
