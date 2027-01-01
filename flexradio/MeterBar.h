#ifndef METERBAR_H
#define METERBAR_H

// A QProgressBar with tick marks, for the radio panel's meters. The .ui forms
// promote their bars to it and give the step in bar units as the dynamic
// property "tickStep" (e.g. 500 on a 0-1500 W bar: marks at 500 and 1000 W).
// No property or 0: a plain progress bar.

#include <QColor>
#include <QPainter>
#include <QPaintEvent>
#include <QPen>
#include <QProgressBar>
#include <QVariant>
#include <QWidget>

class MeterBar : public QProgressBar
{
public:
  explicit MeterBar(QWidget* parent = nullptr) : QProgressBar(parent) {}

protected:
  void paintEvent(QPaintEvent* event) override
  {
    QProgressBar::paintEvent(event);
    int const step = property("tickStep").toInt();
    int const span = maximum() - minimum();
    if (step <= 0 || span <= 0 || orientation() != Qt::Horizontal) return;
    QPainter p(this);
    QColor c = palette().color(QPalette::WindowText);
    c.setAlpha(140);
    p.setPen(QPen(c, 1));
    QRect const r = rect().adjusted(1, 1, -1, -1);
    for (int v = minimum() + step; v < maximum(); v += step) {
      int const x = r.left() + qRound(double(v - minimum()) * r.width() / span);
      p.drawLine(x, r.top(), x, r.bottom());
    }
  }
};

#endif // METERBAR_H
