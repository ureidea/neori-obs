#pragma once
#include "output.hpp"
#include "sources.hpp"
#include "worker.hpp"
#include <QPointer>
#include <QWidget>

namespace neori::live {
struct Studio {
    Settings settings;
    Mix mix{now()};
    Encoder encoder{mix};
    Outputs outputs{mix, encoder};
    std::unique_ptr<Worker> worker;
    std::unique_ptr<Sources> sources;
    QPointer<QWidget> dock;
    QTimer timer;
    bool profileOK = false, started = false, preparing = false;
    unsigned revision{};
    void initialize();
    void update();
    void apply();
    void select(Mode, bool cancelWaiting = false);
    QString status(Outputs::Activation) const;
    ~Studio();
};
QWidget *makePanel(Studio &);
} // namespace neori::live
