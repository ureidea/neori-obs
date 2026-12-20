#pragma once
#include <QBoxLayout>
#include <QButtonGroup>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QTimer>
#include <QWheelEvent>

namespace neori::appearance {
const QString mint = "#78e0bf", iris = "#c1b1ff";
class Brand final : public QWidget {
  public:
    Brand() { setFixedSize(100, 28); }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const int heights[] = {6, 14, 20, 10, 16, 6};
        for (int j = 0; j < 6; ++j) {
            p.setPen(QPen(QColor(j < 3 ? mint : iris), 3, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(3 + j * 4, 14 - heights[j] / 2, 3 + j * 4, 14 + heights[j] / 2);
        }
        auto f = font();
        f.setPixelSize(20);
        f.setWeight(QFont::DemiBold);
        f.setLetterSpacing(QFont::AbsoluteSpacing, .6);
        p.setFont(f);
        p.setPen(QColor("#f4f5fb"));
        p.drawText(32, 0, 68, 28, Qt::AlignVCenter | Qt::AlignLeft, "neori");
    }
};
class Mode final : public QPushButton {
    bool song;

  public:
    explicit Mode(bool isSong) : song(isSong) {
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setAccessibleName(song ? "歌唱" : "雑談");
        setObjectName("mode");
        setFixedHeight(46);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QColor accent(song ? iris : mint);
        const bool on = isChecked();
        const auto fg = on ? QColor("#181828") : QColor("#c6c6d5");
        p.setPen(QPen(hasFocus() ? QColor("#fff") : on ? accent : QColor("#454553"), 1.5));
        p.setBrush(on ? accent : underMouse() ? QColor("#393948") : QColor("#2b2b37"));
        p.drawRoundedRect(rect().adjusted(2, 2, -2, -2), 10, 10);
        p.translate(width() / 2 - 31, height() / 2);
        p.setPen(QPen(fg, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        if (song) {
            p.drawLine(7, 4, 7, -6);
            p.drawLine(7, -6, 16, -8);
            p.drawLine(16, -8, 16, 2);
            p.setBrush(fg);
            p.drawEllipse(QPointF(4.5, 5), 2.6, 2);
            p.drawEllipse(QPointF(13.5, 3), 2.6, 2);
        } else {
            p.drawRoundedRect(0, -7, 17, 12, 4, 4);
            p.drawLine(4, 5, 3, 8);
            p.drawLine(3, 8, 9, 5);
            p.drawLine(5, -1, 12, -1);
        }
        auto f = font();
        f.setPixelSize(16);
        f.setBold(on);
        p.setFont(f);
        p.drawText(26, -15, 44, 30, Qt::AlignLeft | Qt::AlignVCenter, accessibleName());
    }
};
class Fader final : public QSlider {
    int standard = 100;

  public:
    Fader() : QSlider(Qt::Horizontal) { setCursor(Qt::PointingHandCursor); }
    void setStandardValue(int value) { standard = value; }
    void mouseDoubleClickEvent(QMouseEvent *) override { setValue(standard); }
    void wheelEvent(QWheelEvent *event) override { event->ignore(); }
};
inline QLabel *paragraph(const QString &text) {
    auto l = new QLabel(text);
    l->setWordWrap(true);
    l->setObjectName("sub");
    l->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    return l;
}
} // namespace neori::appearance
