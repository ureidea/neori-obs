#include "studio.hpp"
#include "settings.hpp"
#include "../plugin/appearance.hpp"
#include <QComboBox>
#include <QCheckBox>
#include <QSignalBlocker>

namespace neori::live {
namespace ui = neori::appearance;
// clang-cl embeds a source-path hash in the RTTI of anonymous-namespace classes.
namespace dock_detail {
class Picker final : public QComboBox {
  public:
    std::function<void()> refill;
    void showPopup() override {
        refill();
        QComboBox::showPopup();
    }
    void paintEvent(QPaintEvent *e) override {
        QComboBox::paintEvent(e);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.translate(width() - 15, height() / 2);
        p.setPen(QPen(isEnabled() ? QColor("#d6cef9") : QColor("#89899c"), 1.6));
        p.drawLine(-4, -2, 0, 2);
        p.drawLine(0, 2, 4, -2);
    }
    void wheelEvent(QWheelEvent *e) override { e->ignore(); }
};
} // namespace dock_detail

using dock_detail::Picker;
namespace {
void fill(Picker *box, const Settings &settings, bool mic) {
    QSignalBlocker guard(box);
    box->clear();
    if (mic)
        box->addItem("マイクを選ぶ", "");
    else {
        box->addItem("未指定  ·  OBS で切替", "");
        box->addItem("Chrome  ·  指定タブ", "tab");
    }
    obs_enum_sources(
        [](void *ptr, obs_source_t *s) {
            if (obs_source_get_type(s) == OBS_SOURCE_TYPE_INPUT &&
                (obs_source_get_output_flags(s) & OBS_SOURCE_AUDIO) && !obs_source_removed(s) &&
                strcmp(obs_source_get_id(s), "neori_tab"))
                static_cast<Picker *>(ptr)->addItem(QString::fromUtf8(obs_source_get_name(s)),
                                                    QString::fromUtf8(obs_source_get_uuid(s)));
            return true;
        },
        box);
    QString key = QString::fromStdString(mic                           ? settings.microphone
                                         : settings.bed == Bed::Tab    ? "tab"
                                         : settings.bed == Bed::Manual ? ""
                                                                       : settings.backing);
    if (box->findData(key) < 0) box->addItem("見つからない入力", key);
    box->setCurrentIndex(box->findData(key));
}
} // namespace
QWidget *makePanel(Studio &s) {
    auto area = new QScrollArea;
    area->setObjectName("neori");
    area->setWidgetResizable(true);
    area->setFrameShape(QFrame::NoFrame);
    area->setMinimumSize(218, 148);
    auto body = new QWidget;
    body->setObjectName("body");
    area->setWidget(body);
    area->setStyleSheet(R"(
        #neori, #body { background:#20202b; color:#f1f1f7; }
        #neori QLabel { color:#ececf5; background:transparent; font-size:13px; }
        #neori QLabel#sub { color:#b6b6cb; font-size:12px; }
        #neori QLabel#status { color:#cecde0; font-size:12px; padding:2px 1px; }
        #neori QLabel#number { color:#d7ceff; font-size:12px; font-weight:600; }
        #neori QPushButton { background:#30303e; border:1px solid #444453;
                            border-radius:7px; color:#d1d1e0; padding:4px 9px; font-size:12px; }
        #neori QPushButton:hover, #neori QPushButton:checked { color:white; background:#424258; }
        #neori QPushButton#mode { min-height:44px; max-height:44px; padding:0; }
        #neori QSlider { background:transparent; min-height:22px; }
        #neori QSlider::groove:horizontal { height:5px; background:#494958; border-radius:2px; }
        #neori QSlider::sub-page:horizontal { background:#a497e8; border-radius:2px; }
        #neori QSlider::handle:horizontal { margin:-5px 0; width:15px; background:#e5deff; border-radius:7px; }
        #neori QSlider::handle:horizontal:hover, #neori QSlider::handle:horizontal:focus { background:white; }
        #neori QComboBox { background:#30303e; color:#ececf5; border-radius:6px; padding:6px 24px 6px 8px; }
        #neori QComboBox::drop-down { width:0; border:0; }
        #neori QComboBox:disabled { color:#aaaabb; }
        #neori QComboBox:hover { background:#3e3e51; }
        #neori QPushButton#off:checked { background:#d4d5e0; color:#20202b; }
        #neori QPushButton:disabled { color:#858595; }
    )");
    auto layout = new QVBoxLayout(body);
    layout->setContentsMargins(12, 10, 12, 12);
    layout->setSpacing(6);
    auto header = new QHBoxLayout;
    header->addWidget(new ui::Brand);
    header->addStretch();
    auto off = new QPushButton("無効");
    off->setObjectName("off");
    off->setCheckable(true);
    auto settings = new QPushButton("入力");
    settings->setCheckable(true);
    settings->setObjectName("inputs");
    header->addWidget(off);
    header->addWidget(settings);
    layout->addLayout(header);
    auto choices = new QHBoxLayout;
    auto talk = new ui::Mode(false), song = new ui::Mode(true);
    auto modes = new QButtonGroup(body);
    modes->addButton(off);
    modes->addButton(talk);
    modes->addButton(song);
    choices->addWidget(talk);
    choices->addWidget(song);
    layout->addLayout(choices);
    auto status = ui::paragraph("");
    status->setObjectName("status");
    status->setAlignment(Qt::AlignCenter);
    status->ensurePolished();
    status->setMinimumHeight(2 * status->fontMetrics().lineSpacing() + 4);
    layout->addWidget(status);
    auto panel = new QWidget;
    auto inputs = new QVBoxLayout(panel);
    inputs->setContentsMargins(0, 0, 0, 2);
    auto voice = new Picker, bed = new Picker;
    for (auto box : {voice, bed}) {
        bool mic = box == voice;
        box->setObjectName(mic ? "microphone" : "backing");
        box->setAccessibleName(mic ? "マイク" : "伴奏");
        box->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        box->refill = [box, &s, mic] { fill(box, s.settings, mic); };
        inputs->addWidget(new QLabel(box->accessibleName()));
        inputs->addWidget(box);
        QObject::connect(box, &QComboBox::activated, body, [box, &s, mic](int) {
            auto key = box->currentData().toString().toStdString();
            if (mic)
                s.settings.microphone = key;
            else {
                s.settings.bed = key.empty() ? Bed::Manual : key == "tab" ? Bed::Tab : Bed::Source;
                s.settings.backing = s.settings.bed == Bed::Source ? key : "";
            }
            s.apply();
        });
    }
    auto help = ui::paragraph("");
    inputs->addWidget(help);
    auto numbers = ui::paragraph("");
    inputs->addWidget(numbers);
    auto reference = new QCheckBox("動作確認用の簡易エンジン");
    reference->setToolTip("今回の起動中のみ使用。補正・ハモリ・響き・エコーは使えません。");
    inputs->addWidget(reference);
    QObject::connect(reference, &QCheckBox::clicked, body, [&s](bool checked) {
        if (s.worker && s.outputs.mode == Mode::Off && !s.outputs.attached())
            s.worker->chooseReference(checked);
    });
    layout->addWidget(panel);
    QObject::connect(settings, &QPushButton::toggled, panel, &QWidget::setVisible);
    auto adjust = makeEffects(s.settings.effects, [&s] { s.apply(); });
    layout->addWidget(adjust);
    layout->addStretch();
    QObject::connect(off, &QPushButton::clicked, body, [&s, off] {
        s.select(Mode::Off, off->property("cancelWaiting").toBool());
    });
    QObject::connect(talk, &QPushButton::clicked, body, [&s] { s.select(Mode::Talk); });
    QObject::connect(song, &QPushButton::clicked, body, [&s] { s.select(Mode::Song); });
    auto refresh = new QTimer(body);
    auto render = [=, &s, rev = unsigned(-1)]() mutable {
        const Mode mode = s.outputs.mode;
        bool can = s.profileOK && s.sources && s.sources->hasMic && !s.sources->legacy && s.encoder.ready() &&
                   !s.outputs.unsupported && !s.outputs.restoring() &&
                   (s.settings.bed != Bed::Source || s.settings.backing != s.settings.microphone);
        can = can && s.worker && s.worker->available();
        const auto activation = s.outputs.activation();
        const bool waiting = !s.outputs.unsupported && activation == Outputs::Activation::Waiting;
        const bool preparing = activation == Outputs::Activation::Preparing;
        const bool restoring = s.outputs.restoring();
        const Mode shown = s.outputs.displayed();
        off->setEnabled(!preparing && !restoring && !(s.outputs.unsupported && s.outputs.attached()));
        off->setProperty("cancelWaiting", waiting);
        off->setText(waiting ? "取消" : "無効");
        off->setToolTip(waiting ? "切り替えを取り消します"
                        : preparing ? "準備が終わると無効にできます"
                        : s.outputs.attached() && mode != Mode::Off
                            ? "通常の OBS に戻ると、音と映像が約 1.5 秒分飛びます"
                            : "OBS の音と映像をそのまま使います");
        talk->setEnabled(can);
        song->setEnabled(can);
        const bool clear = waiting || preparing || s.outputs.cancelling() ||
                           ((s.outputs.unsupported || !s.profileOK) && mode != Mode::Off);
        modes->setExclusive(false);
        off->setChecked(!clear && shown == Mode::Off);
        talk->setChecked(!clear && shown == Mode::Talk);
        song->setChecked(!clear && shown == Mode::Song);
        modes->setExclusive(true);
        status->setText(s.status(activation));
        const bool manual = s.settings.bed == Bed::Manual;
        if (rev != s.revision) {
            rev = s.revision;
            voice->refill();
            bed->refill();
            if (s.settings.microphone.empty()) settings->setChecked(true);
        }
        panel->setVisible(settings->isChecked());
        adjust->setVisible(!settings->isChecked());
        voice->setEnabled(mode == Mode::Off && !s.outputs.restoring());
        bed->setEnabled(voice->isEnabled());
        reference->setEnabled(s.worker && voice->isEnabled() && !s.outputs.attached());
        reference->setChecked(s.worker && s.worker->reference());
        adjust->setEnabled(!reference->isChecked());
        help->setText(!voice->isEnabled() ? "入力の変更は無効にしてから行えます。"
                      : manual            ? "伴奏と BGM は OBS で切り替えます。"
                      : s.settings.bed == Bed::Tab
                          ? "「neori ・ 伴奏（Chrome）」を追加し、拡張機能でタブを選びます。"
                          : "雑談では伴奏を除き、歌唱ではマイクと伴奏だけを使います。デスクトップ音声の重複に"
                            "ご注意ください。");
        const auto stat = s.mix.timing();
        numbers->setText(QString("処理 %1 ms  ·  p99 %2 ms\n音の欠落 %3  ·  代替無音 %4")
                             .arg(stat.count ? stat.total / stat.count : 0, 0, 'f', 2)
                             .arg(stat.p99(), 0, 'f', 1)
                             .arg(qulonglong(s.mix.stats.missing.load()))
                             .arg(qulonglong(s.mix.stats.substituted.load())));
    };
    QObject::connect(refresh, &QTimer::timeout, body, render);
    QObject::connect(modes, &QButtonGroup::buttonClicked, body, render);
    QObject::connect(settings, &QPushButton::clicked, body, render);
    render();
    refresh->start(150);
    return area;
}
} // namespace neori::live
