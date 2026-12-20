#pragma once
#include "mix.hpp"
#include "../plugin/appearance.hpp"
#include <obs-data.h>
#include <functional>

namespace neori::live {
// Keep the dock, scene collection and reset action on the same ranges and
// defaults. Echo has no pre-0.2 key. An explicit zero is a saved preference.
struct Effect {
    Word Effects::*value;
    const char *key, *legacy;
    int high;
    const char *title, *tip;
};
inline constexpr Effect effects[] = {
    {&Effects::correction, "neori020.correction", "neori.correction", 100, "歌声補正",
     "歌い出しのタイミングと音程を整えます。"},
    {&Effects::harmony, "neori020.harmony", "neori.harmony", 150, "自動ハモリ",
     "歌を支える上下の声の大きさです。0%で主旋律だけになります。"},
    {&Effects::width, "neori020.width", "neori.width", 150, "響き",
     "主旋律の左右に広がる短い反射音の強さです。"},
    {&Effects::echo, "neori020.echo", nullptr, 100, "エコー", "歌唱時に、主旋律の語尾に残る余韻の強さです。"},
};

inline void syncEffects(obs_data_t *data, bool saving, Effects &values) {
    for (const auto &e : effects) {
        auto &value = values.*e.value;
        if (saving) {
            obs_data_set_int(data, e.key, value);
            continue;
        }
        const char *key = e.legacy && !obs_data_has_user_value(data, e.key) ? e.legacy : e.key;
        value = obs_data_has_user_value(data, key)
                    ? Word(std::clamp<long long>(obs_data_get_int(data, key), 0, e.high))
                    : Effects{}.*e.value;
    }
}

inline QWidget *makeEffects(Effects &values, const std::function<void()> &apply) {
    auto adjust = new QWidget;
    auto sliders = new QVBoxLayout(adjust);
    sliders->setContentsMargins(0, 2, 0, 0);
    sliders->setSpacing(3);
    auto reset = new QPushButton("標準に戻す");
    for (const auto &e : effects) {
        auto &param = values.*e.value;
        const int standard = int(Effects{}.*e.value);
        if (sliders->count()) sliders->addSpacing(5);
        auto row = new QHBoxLayout;
        row->addWidget(new QLabel(e.title));
        row->addStretch();
        auto number = new QLabel;
        number->setObjectName("number");
        row->addWidget(number);
        sliders->addLayout(row);
        auto bar = new appearance::Fader;
        bar->setAccessibleName(e.title);
        bar->setAccessibleDescription(e.tip);
        bar->setToolTip(e.tip);
        bar->setRange(0, e.high);
        bar->setStandardValue(standard);
        sliders->addWidget(bar);
        auto display = [number, standard](int n) {
            QString text = QString::number(n) + "%";
            if (n == standard) text = standard == 100 ? "標準" : QString("標準（%1）").arg(text);
            number->setText(text);
        };
        bar->setValue(int(param));
        display(int(param));
        QObject::connect(bar, &QSlider::valueChanged, adjust, [&param, apply, display](int n) {
            display(n);
            if (int(param) != n) {
                param = Word(n);
                apply();
            }
        });
        QObject::connect(reset, &QPushButton::clicked, bar, [bar, standard] { bar->setValue(standard); });
        auto sync = new QTimer(bar);
        QObject::connect(sync, &QTimer::timeout, bar, [bar, &param] {
            if (!bar->isSliderDown()) bar->setValue(int(param));
        });
        sync->start(250);
    }
    sliders->addSpacing(6);
    sliders->addWidget(reset, 0, Qt::AlignRight);
    return adjust;
}
} // namespace neori::live
