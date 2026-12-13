// AI Game Booster — iconos SVG originales. Copyright (C) 2026 Nathanael Diaz.
#pragma once
#include <QColor>
#include <QIcon>
#include <QPixmap>
#include <QString>
class QPainter;
class QRectF;

namespace icons {
bool has(const QString &name);
QByteArray svg(const QString &name, const QColor &c);
QPixmap pixmap(const QString &name, const QColor &c, int size, qreal dpr);
QIcon icon(const QString &name, const QColor &normal, const QColor &selected, int size = 20);
void paint(QPainter &p, const QString &name, const QColor &c, const QRectF &r); // vectorial, a cualquier tamaño
} // namespace icons
