// SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
// Etapa 0: prueba de que la cadena Qt6 de OBS 32.2.2 (cabeceras, moc, enlace) funciona con MSVC.
// NO forma parte del plugin ni se instala.
#pragma once
#include <QWidget>
class AivcQtSmoke : public QWidget {
	Q_OBJECT
public:
	explicit AivcQtSmoke(QWidget *parent = nullptr);
signals:
	void pinged(int n);
};
