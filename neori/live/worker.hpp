#pragma once
#include "mix.hpp"
#include "../plugin/tab.hpp"
#include "program.hpp"
#include <QProcess>
#include <QTimer>

namespace neori::live {
// Only two installer-owned programs can be selected. The selection is never
// serialized into a profile, scene collection, extension message or preset.
class Worker final : public QThread {
    Mix &mix;
    const Program programs[2];
    std::function<void(bool, Stage)> report;
    std::atomic<Stage> stage{Stage::Stopped};
    std::function<Frame()> now;
    std::atomic<int> requested{0}, confirmed{-1};

    void run() override {
        QProcess process;
        auto env = QProcessEnvironment::systemEnvironment();
        for (auto &k : env.keys())
            if (k.startsWith("NODE_", Qt::CaseInsensitive)) env.remove(k);
        process.setProcessEnvironment(env);
        process.setStandardErrorFile(QProcess::nullDevice());
        process.setArguments({"stream", "--protocol", "1"});
        TabServer tab(mix.tabSession, now);
        QTimer timer;
        timer.setTimerType(Qt::PreciseTimer);
        QByteArray partial;
        Frame retry = 0, last = 0, handshake = 0;
        bool stopping = false, used = false;
        int selected = -1;
        Word runId = 0, nextReply = 0, sent = 0;
        auto status = [&](Stage why) {
            stage = why;
            if (report) report(selected == 1, why);
        };
        auto stop = [&](bool error, Stage why = Stage::Protocol) {
            if (stopping) return;
            stopping = true;
            confirmed = -1;
            if (error) status(why);
            mix.restart(error && used);
            used = false;
            partial.clear();
            mix.fault = error;
            retry = error ? now() + (mix.active ? rate / 4 : 5 * rate) : 0;
            last = handshake = 0;
            if (process.state() != QProcess::NotRunning) process.kill();
        };
        connect(&process, &QProcess::errorOccurred, &timer, [&](QProcess::ProcessError error) {
            stop(true, error == QProcess::FailedToStart ? Stage::Start : Stage::Stopped);
        });
        connect(&process, &QProcess::finished, &timer, [&] { stop(true, Stage::Stopped); });
        connect(&process, &QProcess::readyReadStandardOutput, &timer, [&] {
            auto bytes = process.readAllStandardOutput();
            if (stopping) return;
            partial += bytes;
            if (handshake) {
                if (now() >= handshake) return stop(true, Stage::Timeout);
                if (!QByteArray(readyLine).startsWith(partial)) return stop(true, Stage::Mismatch);
                if (partial.size() != qsizetype(sizeof(readyLine) - 1)) return;
                partial.clear();
                handshake = 0;
                status(Stage::Ready);
                confirmed = selected;
                if (!mix.active) mix.fault = false;
                return;
            }
            qsizetype n = 0;
            while (partial.size() - n >= qsizetype(sizeof(Output))) {
                Output o;
                memcpy(&o, partial.constData() + n, sizeof o);
                n += sizeof o;
                if (!used || !std::isfinite(o.ms) || o.ms < 0 || o.ms > 60000) return stop(true);
                // A clock discontinuity can leave replies to a prior run in the pipe.
                if (o.run != runId) continue;
                if (o.id != nextReply || sent - nextReply < windowBlocks) return stop(true);
                ++nextReply;
                for (const auto *plane : {&o.voiceL, &o.voiceR, &o.left, &o.right})
                    for (float f : *plane)
                        if (!std::isfinite(f)) return stop(true);
                if (mix.receive(o, now())) {
                    last = now();
                    mix.fault = false;
                }
            }
            partial.remove(0, n);
        });
        connect(&timer, &QTimer::timeout, &timer, [&] {
            const Frame at = now();
            tab.check(at);
            if (selected != requested.load()) {
                stop(false);
                selected = requested;
                retry = 0;
            }
            if (used && !mix.active) return stop(false);
            if (process.state() == QProcess::NotRunning) {
                if (at < retry) return;
                stopping = false;
                const auto &program = programs[selected];
                if (program.issue != Stage::Ready) return stop(true, program.issue);
                const QFileInfo file(program.file);
                if (program.file.isEmpty()) return stop(true, Stage::Missing);
                if (!file.isAbsolute()) return stop(true, Stage::Rejected);
                if (!file.exists()) return stop(true, Stage::Missing);
                if (!file.isFile() || !file.isExecutable()) return stop(true, Stage::Rejected);
#ifdef _WIN32
                if (selected && (file.isSymLink() || file.canonicalFilePath().compare(
                                    program.file, Qt::CaseInsensitive)))
                    return stop(true, Stage::Rejected);
#endif
                process.setProgram(program.file);
                handshake = at + 5 * rate;
                process.start();
                return;
            }
            if (stopping) return;
            if (handshake) {
                if (at >= handshake) stop(true, Stage::Timeout);
                return;
            }
            if (process.state() != QProcess::Running || !mix.active) return;
            if ((last && at - last > 2 * rate) || process.bytesToWrite() > qint64(200 * sizeof(Input)))
                return stop(true);
            for (int i = 0; i < 24; i++) {
                auto p = mix.next(at);
                if (!p) break;
                if (!p->id) {
                    runId = p->run;
                    nextReply = sent = 0;
                    last = at + rate;
                }
                used = true;
                ++sent;
                if (process.write(reinterpret_cast<const char *>(&*p), sizeof(Input)) != sizeof(Input))
                    return stop(true);
            }
        });
        timer.start(2);
        if (!isInterruptionRequested()) exec();
        timer.stop();
        stopping = true;
        if (process.state() != QProcess::NotRunning) {
            process.kill();
            process.waitForFinished(2000);
        }
    }

  public:
    Worker(Mix &m, QString program, Program reference, std::function<Frame()> clock,
           std::function<void(bool, Stage)> log = {})
        : mix(m), programs{{program}, reference}, report(log), now(clock) {}
    Stage diagnostic() const { return stage.load(); }
    bool available() const { return confirmed.load() == requested.load(); }
    bool reference() const { return requested == 1; }
    void chooseReference(bool test) {
        if (!mix.active) requested = test ? 1 : 0;
    }
    ~Worker() override {
        requestInterruption();
        quit();
        wait();
    }
};
} // namespace neori::live
