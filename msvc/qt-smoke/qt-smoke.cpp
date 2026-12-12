// SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
#include "qt-smoke.hpp"
#include <QLabel>
#include <QVBoxLayout>
AivcQtSmoke::AivcQtSmoke(QWidget *parent) : QWidget(parent)
{
	auto *l = new QVBoxLayout(this);
	l->addWidget(new QLabel(QStringLiteral("PRO Vertical — prueba Qt")));
	emit pinged(1);
}
extern "C" __declspec(dllexport) const char *aivc_qt_smoke_version(void)
{
	return QT_VERSION_STR;
}
