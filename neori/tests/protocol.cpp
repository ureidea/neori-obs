#include "../live/worker.hpp"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <cassert>
#include <chrono>
#include <cstdio>
using namespace neori;
using namespace neori::live;
static Frame clockFrame() {
    using namespace std::chrono;
    return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count() * 48 / 1000;
}
template <class Predicate> void eventually(Predicate check) {
    const auto deadline = clockFrame() + 8 * rate;
    while (!check()) {
        assert(clockFrame() < deadline);
        QThread::msleep(3);
    }
}
static void paths(const QString &reference) {
    const QString exe = "neori-reference.exe";
    const QString cwd = QDir::currentPath();
    QTemporaryDir sandbox;
    assert(sandbox.isValid() && QDir::setCurrent(sandbox.path()));
    const auto root = QDir::currentPath();
    const auto normal = root + "/neori/bin/64bit/neori.dll";
    const auto portable = root + "/obs-plugins/64bit/neori.dll";
    const auto direct = root + "/neori/data/" + exe;
    const auto relative = "../../data/obs-plugins/neori/" + exe;
    for (auto path : {normal, portable, direct, root + "/data/obs-plugins/neori/" + exe}) {
        assert(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile src(reference), dest(path);
        assert(src.open(QIODevice::ReadOnly) && dest.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        assert(dest.write(src.readAll()) == src.size());
        assert(dest.setPermissions(src.permissions()));
    }
    assert(QDir().mkpath("bin/64bit") && QDir::setCurrent("bin/64bit"));
    assert(bundledReference(normal, direct).file == direct);
    assert(bundledReference(portable, relative).file == QFileInfo(relative).canonicalFilePath());
    assert(bundledReference(portable, "").issue == Stage::Missing);
    assert(bundledReference(portable, exe).issue == Stage::Rejected);
    assert(bundledReference(portable, "./" + relative).issue == Stage::Rejected);
    assert(bundledReference(portable, direct).issue == Stage::Rejected);
    assert(bundledReference(normal, relative).issue == Stage::Rejected);
    assert(bundledReference(direct, direct).issue == Stage::Rejected);
    assert(QFile::rename(relative, relative + ".old"));
    assert(bundledReference(portable, relative).issue == Stage::Missing);
    assert(QFile::link(direct, relative));
    assert(bundledReference(portable, relative).issue == Stage::Rejected);
    assert(QDir::setCurrent(cwd));
}
static void failures(const QString &reference) {
    QTemporaryDir sandbox;
    assert(sandbox.isValid());
    const auto invalid = sandbox.filePath("invalid");
    QFile f(invalid);
    assert(f.open(QIODevice::WriteOnly));
    f.write("#!/missing/neori-test-interpreter\n");
    f.close();
    assert(f.setPermissions(QFileDevice::ReadOwner | QFileDevice::ExeOwner));
    const auto app = QCoreApplication::applicationFilePath();
    for (auto [file, issue] : {std::pair{sandbox.filePath("absent"), Stage::Missing},
                               std::pair{QString("neori-reference"), Stage::Rejected},
                               std::pair{invalid, Stage::Start}, std::pair{app, Stage::Mismatch},
                               std::pair{app, Stage::Timeout}}) {
        if (issue == Stage::Timeout) qputenv("NEORI_TEST_STALL", "1");
        auto mix = std::make_unique<Mix>(0);
        // Exercise the same worker in both directions. Use the known-good
        // protocol peer in the official slot so this test works in the public kit.
        Worker w(*mix, reference, {file}, clockFrame);
        w.start();
        eventually([&] { return w.available(); });
        w.chooseReference(true);
        eventually([&] { return mix->fault.load(); });
        assert(!w.available() && w.reference() && w.diagnostic() == issue && !mix->timing().count);
        w.chooseReference(false);
        eventually([&] { return w.available(); });
        assert(!w.reference() && w.diagnostic() == Stage::Ready);
    }
    qunsetenv("NEORI_TEST_STALL");
}
static void example(const QString &file) {
    QProcess process;
    process.start(file, {"stream", "--protocol", "1"});
    assert(process.waitForStarted());
    assert(process.waitForReadyRead() && process.readLine() == readyLine);
    for (Word id = 0; id < 404; ++id) {
        Input p{};
        p.run = 4 + id / 202;
        p.id = id % 202;
        p.voice = p.id == 1 ? 2 : 1;
        p.flags = p.id == 1 ? 5 : 7;
        p.music = 8;
        p.left.fill(.15f);
        if (id < 202) p.mic.fill(.1f);
        const char *bytes = reinterpret_cast<const char *>(&p);
        assert(process.write(bytes, 3) == 3);
        assert(process.write(bytes + 3, sizeof p - 3) == sizeof p - 3);
    }
    process.closeWriteChannel();
    assert(process.waitForFinished() && process.exitCode() == 0);
    const auto data = process.readAllStandardOutput();
    assert(data.size() == 6 * sizeof(Output));
    for (Word i = 0; i < 6; ++i) {
        Output o;
        memcpy(&o, data.constData() + i * sizeof o, sizeof o);
        assert(o.run == 4 + i / 3 && o.id == i % 3 && o.music == 8);
        assert(o.voice == (i % 3 == 1 ? 2u : 1u));
        assert(o.left[0] > 0 && o.right[0] == 0);
        assert((o.voiceL[0] > 0) == (i == 0 || i == 2));
    }
}
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    if (argc == 4) {
        // Wrong protocol. The client must not send this process any PCM.
        if (!qEnvironmentVariableIsSet("NEORI_TEST_STALL")) puts("NEORI-PCM 2");
        fflush(stdout);
        QThread::msleep(6000);
        return 1;
    }
    assert(argc == 2);
    qputenv("USER", "neori-test-" + QByteArray::number(app.applicationPid()));
    const auto reference = QString::fromLocal8Bit(argv[1]);
    paths(reference);
    failures(reference);
    example(reference);
    auto mix = std::make_unique<Mix>(0);
    Worker w(*mix, app.applicationFilePath(), {reference}, clockFrame);
    w.start();
    eventually([&] { return mix->fault.load(); });
    assert(!w.available() && !w.reference() && !mix->timing().count);
    w.chooseReference(true);
    eventually([&] { return w.available(); });
    mix->begin(1, 0);
    w.chooseReference(false);
    assert(w.reference());
    for (int i = 0; i < 60; ++i) {
        auto c = mix->inbox.reserve();
        assert(c);
        c->at = i * packetSize;
        c->generation = 1;
        c->voice = c->bed = true;
        c->control = {Mode::Song, Bed::Source, {}};
        std::fill_n(c->mic, packetSize, .2f);
        mix->inbox.publish();
    }
    eventually([&] { return mix->timing().count == 57; });
    assert(mix->stats.resets == 0);
    mix->end();
    w.chooseReference(false);
    eventually([&] { return mix->fault.load(); });
    assert(!w.available());
}
