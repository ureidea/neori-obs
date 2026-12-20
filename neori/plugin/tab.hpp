#pragma once
#include "bridge.hpp"
#include <QLocalServer>
#include <QLocalSocket>
#include <QPointer>

namespace neori {
class TabServer final : public QObject {
    Session &session;
    std::function<Frame()> now;
    QLocalServer server;
    QPointer<QLocalSocket> peer;
    const void *owner = nullptr;
    QByteArray pending;
    Frame last = 0;
    int64_t expected = 0;
    SourceClock clock;
    void close();
    void read();
    bool packet(const QByteArray &json);

  public:
    TabServer(Session &s, std::function<Frame()> time);
    ~TabServer() override {
        close();
        server.close();
    }
    void check(Frame at);
};
} // namespace neori
