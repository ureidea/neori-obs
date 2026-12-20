#include "tab.hpp"
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtEndian>
#include <cstring>

namespace neori {
TabServer::TabServer(Session &s, std::function<Frame()> time) : session(s), now(time) {
    server.setSocketOptions(QLocalServer::UserAccessOption);
    server.setMaxPendingConnections(1);
    connect(&server, &QLocalServer::newConnection, this, [this] {
        while (auto *socket = server.nextPendingConnection()) {
            auto tab = session.tab.load();
            if (peer || !tab || !session.timeline.owns(Music, tab)) {
                socket->abort();
                socket->deleteLater();
                continue;
            }
            owner = tab;
            peer = socket;
            last = now();
            socket->setReadBufferSize(65536);
            connect(socket, &QLocalSocket::disconnected, this, [this, socket] {
                if (peer == socket) close();
            });
            connect(socket, &QLocalSocket::readyRead, this, [this, socket] {
                if (peer == socket) read();
            });
            socket->write("N", 1); // no tab audio until OBS confirms an active input
            read();
        }
    });
#ifdef _WIN32
    server.listen("neori-tab-v1");
#else
    server.listen("neori-tab-v1-" + qEnvironmentVariable("USER"));
#endif
}
void TabServer::check(Frame at) {
    if (!peer) return;
    // The pipe now opens in parallel with getUserMedia. Before the very
    // first packet there is no pending audio; allow the startup timeout.
    if (owner != session.tab.load() || at - last > (expected ? rate * 3 / 2 : 6 * rate)) {
        close();
    } else if (session.tabConnected && at - last > rate / 3) {
        // Invalidate queued audio as before. Keep just the existing transport
        // alive briefly so a browser UI stall need not end tab capture.
        session.diag.note(Diagnostics::TabCut, at, (at - last) / 48., expected);
        session.timeline.cut(Music, owner, at);
        session.tabConnected = session.playing = false;
        clock = {};
    }
}
void TabServer::close() {
    const auto socket = peer.data();
    peer.clear();
    if (owner) session.timeline.cut(Music, owner, now());
    owner = nullptr;
    session.tabConnected = session.playing = false;
    pending.clear();
    expected = 0;
    clock = {};
    if (socket) {
        socket->abort();
        socket->deleteLater();
    }
}
void TabServer::read() {
    // A blocked Qt event loop can deliver readyRead before its overdue
    // watchdog timer. Enforce the same generation boundary in either order.
    check(now());
    if (!peer) return;
    pending += peer->readAll();
    while (peer && pending.size() >= 4) {
        const auto n = qFromLittleEndian<quint32>(pending.constData());
        if (!n || n > 8192) {
            close();
            return;
        }
        if (pending.size() < qsizetype(n) + 4) return;
        if (!packet(pending.mid(4, n))) {
            close();
            return;
        }
        pending.remove(0, n + 4);
        peer->write("N", 1);
    }
}
bool TabServer::packet(const QByteArray &json) {
    constexpr int count = 480;
    const auto message = QJsonDocument::fromJson(json).object();
    const auto obj = message.contains("payload") ? message["payload"].toObject() : message;
    const auto index = obj["frame"].toInteger(-1);
    const auto stamp = obj["at"].toInteger();
    const auto skipped = obj.contains("skipped") ? obj["skipped"].toInteger(-1) : 0;
    if (stamp <= 0 || skipped < 0 || skipped > rate * 3 / 2 || skipped % count || index != expected + skipped)
        return false;
    const auto received = QDateTime::currentMSecsSinceEpoch();
    const auto elapsed = received - stamp;
    auto bytes =
        QByteArray::fromBase64(obj["pcm"].toString().toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
    if (elapsed < -25 || elapsed > 1500 || bytes.size() != 2 * count * 4 || !obj["playing"].isBool() ||
        owner != session.tab.load())
        return false;
    float in[2 * count], l[count], r[count];
    std::memcpy(in, bytes.constData(), sizeof(in));
    for (float x : in)
        if (!std::isfinite(x) || std::abs(x) > 16) return false;
    const Frame at = now();
    if (at - last > (expected ? rate * 3 / 2 : 6 * rate)) return false;
    expected = index + count;
    const auto sent = obj["sent"].toInteger();
    const auto relayed = obj["relayed"].toInteger();
    const auto host = message["hostAt"].toInteger();
    // Stage timings are diagnostics only. A wall-clock correction must
    // never extend a deadline or affect the sample index.
    if (elapsed >= 25) {
        session.diag.note(Diagnostics::TabAge, at, elapsed, index);
        if (stamp <= sent && sent <= relayed && relayed <= host && host <= received) {
            session.diag.note(Diagnostics::TabQueue, at, sent - stamp, index);
            session.diag.note(Diagnostics::TabRelay, at, relayed - sent, index);
            session.diag.note(Diagnostics::TabHost, at, host - relayed, index);
            session.diag.note(Diagnostics::TabPipe, at, received - host, index);
        }
    }
    if (at - last > rate / 25) session.diag.note(Diagnostics::TabGap, at, (at - last) / 48., index);
    if (skipped) session.diag.note(Diagnostics::TabLost, at, skipped / 48., index - skipped);
    // Omitted or stale packets leave a hole at their original time. Do
    // not feed them to the DSP, concatenate across the hole, or open a
    // new stream. Stale packets cannot keep a dead session alive.
    const bool stale = elapsed > 240;
    const Frame lost = skipped + (stale ? count : 0);
    if (lost) {
        session.timeline.skipTab(lost);
        if (clock.cursor) clock.cursor += lost;
    }
    if (stale) {
        session.diag.note(Diagnostics::TabStale, at, elapsed, index);
        return true;
    }
    last = at;
    // at = end of this packet on Chrome's clock. Track sustained hardware
    // drift, not individual IPC wakeups. Re-anchor on a real discontinuity.
    const Frame target = last - count - std::max<int64_t>(0, elapsed) * 48;
    // During window moves the delivery clock can jump forward and back
    // despite a contiguous stream. Allow 15 packets for it to settle.
    const auto delta = target - clock.cursor;
    const bool jitter = clock.cursor && std::abs(delta) > rate / 25 && std::abs(delta) <= rate / 4 &&
                        clock.deferred < rate * 15 / 100;
    clock.deferred = jitter ? clock.deferred + count : 0;
    const auto span = clock.align(jitter ? clock.cursor : target, count);
    if (span.cut) {
        session.diag.note(Diagnostics::TabCut, at, std::abs(delta) / 48., index);
        session.timeline.gap(Music);
        session.timeline.cut(Music, owner, last);
    }
    for (int i = 0; i < count; ++i) {
        l[i] = in[2 * i];
        r[i] = in[2 * i + 1];
    }
    if (span.size == count) {
        session.timeline.transfer(Music, owner, span.start, count, l, r, nullptr, nullptr);
    } else {
        float a[count + 1], b[count + 1];
        convert(l, count, a, span.size);
        convert(r, count, b, span.size);
        session.timeline.transfer(Music, owner, span.start, span.size, a, b, nullptr, nullptr);
    }
    session.tabConnected = true;
    session.playing = obj["playing"].toBool();
    return true;
}
} // namespace neori
