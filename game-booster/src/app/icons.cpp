// AI Game Booster — iconos SVG originales (dibujados para este proyecto; sin bibliotecas de terceros).
// Copyright (C) 2026 Nathanael Diaz. Todos los derechos reservados.
//
// Cuadrícula de 24×24, trazo de 1,6 px con extremos redondeados. «CUR» se sustituye por el color pedido, así un
// mismo SVG sirve para el estado normal, el seleccionado y los acentos. Se dibujan con QSvgRenderer a la resolución
// exacta de la pantalla (devicePixelRatio), por eso conservan la nitidez en cualquier escala.
#include "icons.h"

#include <QHash>
#include <QPainter>
#include <QSvgRenderer>

namespace icons {

#define S(body) "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24' fill='none' stroke='CUR' stroke-width='1.6' " \
		"stroke-linecap='round' stroke-linejoin='round'>" body "</svg>"

static const QHash<QString, const char *> &table()
{
	static const QHash<QString, const char *> t = {
		// ---- hardware
		{"cpu", S("<rect x='6' y='6' width='12' height='12' rx='2'/><rect x='9.5' y='9.5' width='5' height='5' rx='1' fill='CUR' fill-opacity='.25'/>"
			  "<path d='M9 3v3M12 3v3M15 3v3M9 18v3M12 18v3M15 18v3M3 9h3M3 12h3M3 15h3M18 9h3M18 12h3M18 15h3'/>")},
		{"gpu", S("<path d='M2.5 6.5h18a1 1 0 0 1 1 1v8a1 1 0 0 1-1 1h-18'/><path d='M2.5 4.5v15'/><circle cx='9' cy='11.5' r='3'/>"
			  "<circle cx='16.5' cy='11.5' r='3'/><path d='M6 16.5v2.5h9v-2.5'/>")},
		{"ram", S("<rect x='2' y='7' width='20' height='9' rx='1.2'/><path d='M5.5 10h2.5v3H5.5zM10.75 10h2.5v3h-2.5zM16 10h2.5v3H16z' fill='CUR' fill-opacity='.25'/>"
			  "<path d='M4.5 16v2.5M7.5 16v2.5M10.5 16v2.5M13.5 16v2.5M16.5 16v2.5M19.5 16v2.5'/>")},
		{"vram", S("<rect x='4' y='4' width='16' height='16' rx='2.5'/><path d='M8 9l4 7 4-7'/><path d='M4 2.5v1.5M20 2.5v1.5M4 20v1.5M20 20v1.5'/>")},
		{"fan", S("<circle cx='12' cy='12' r='9.5'/><circle cx='12' cy='12' r='1.6' fill='CUR'/>"
			  "<path d='M12 10.4C11 7.5 11.6 4.6 14 4.4c2.2-.2 2.4 2.6.6 4.4-.9.9-1.8 1.3-2.6 1.6z'/>"
			  "<path d='M13.4 12.8c3 .6 5.2 2.6 4.2 4.8-.9 2-3.4.8-4-1.6-.3-1.2-.3-2.2-.2-3.2z'/>"
			  "<path d='M10.6 12.8c-2 2.3-4.8 3.3-6.2 1.3-1.3-1.8 1-3.4 3.5-2.8 1.2.3 2 .8 2.7 1.5z'/>")},
		{"temp", S("<path d='M14 14.8V5a2 2 0 0 0-4 0v9.8a4 4 0 1 0 4 0z'/><circle cx='12' cy='17.8' r='1.6' fill='CUR'/><path d='M12 16.2V9'/>"
			   "<path d='M17 6h2.5M17 9h2.5M17 12h2.5'/>")},
		{"voltage", S("<circle cx='12' cy='12' r='9.5'/><path d='M13 5.5l-4.5 7.2h4l-1 5.8 4.5-7.2h-4z'/>")},
		{"power", S("<path d='M9 3v5M15 3v5'/><path d='M6.5 8h11v3.5a5.5 5.5 0 0 1-11 0z'/><path d='M12 17v4'/>")},
		{"clock", S("<path d='M2 12h2.5l2-6 3 12 3-12 3 12 2-6H22'/>")},
		{"ssd", S("<rect x='3' y='5' width='18' height='14' rx='2'/><path d='M7 9h10M7 12h10M7 15h5'/><circle cx='17.5' cy='15.5' r='.9' fill='CUR'/>")},
		{"nvme", S("<rect x='2' y='8.5' width='20' height='7' rx='1'/><path d='M5 8.5v7M19 15.5v-3.5h3'/><rect x='7' y='10.5' width='4' height='3' fill='CUR' fill-opacity='.25'/>"
			   "<rect x='12.5' y='10.5' width='4' height='3' fill='CUR' fill-opacity='.25'/>")},
		{"hdd", S("<rect x='3.5' y='3' width='17' height='18' rx='2'/><circle cx='12' cy='10.5' r='5'/><circle cx='12' cy='10.5' r='1.2' fill='CUR'/>"
			  "<path d='M12 10.5l4.5 6.5'/><path d='M7 18.5h3'/>")},
		{"smart", S("<path d='M12 2.8l7.5 3v6c0 4.5-3.2 8-7.5 9.4-4.3-1.4-7.5-4.9-7.5-9.4v-6z'/><path d='M8.5 12.2l2.5 2.5 4.5-5'/>")},
		{"fps", S("<rect x='2.5' y='4' width='19' height='12.5' rx='1.6'/><path d='M8.5 20.5h7M12 16.5v4'/><path d='M6 13l3-3.5 2.5 2 4-5 2.5 2.5'/>")},
		{"frametime", S("<circle cx='12' cy='13.5' r='7.5'/><path d='M12 13.5V9.5M10 2.5h4M12 2.5v3.5M18.5 6l1.5-1.5'/>")},
		{"network", S("<circle cx='12' cy='5' r='2.2'/><circle cx='5' cy='18.5' r='2.2'/><circle cx='19' cy='18.5' r='2.2'/>"
			      "<path d='M12 7.2v4.3M12 11.5l-5.6 5.3M12 11.5l5.6 5.3'/>")},
		{"process", S("<path d='M12 3l9 4.5-9 4.5-9-4.5z'/><path d='M3 12l9 4.5 9-4.5'/><path d='M3 16.5l9 4.5 9-4.5'/>")},
		{"games", S("<path d='M7.5 7h9a5 5 0 0 1 4.9 4l.9 4.8a2.2 2.2 0 0 1-3.8 1.8L16 15H8l-2.5 2.6a2.2 2.2 0 0 1-3.8-1.8l.9-4.8A5 5 0 0 1 7.5 7z'/>"
			    "<path d='M7.5 9.5v3M6 11h3'/><circle cx='15.5' cy='10' r='.9' fill='CUR'/><circle cx='17.5' cy='12' r='.9' fill='CUR'/>")},
		{"optimize", S("<path d='M14.5 3.5c3 0 5.5.5 6 1-.5.5-1 3-1 6l-6.5 6.5-6-6z'/><circle cx='15' cy='9' r='1.6'/>"
			       "<path d='M7 11l-3.5.5L2 14l4 .5M13 17l-.5 3.5L10 22l-.5-4'/><path d='M5.5 18.5L3.5 20.5'/>")},
		{"diagnose", S("<path d='M20.4 5.6a5 5 0 0 0-7.1 0L12 6.9l-1.3-1.3a5 5 0 0 0-7.1 7.1L12 21l8.4-8.3a5 5 0 0 0 0-7.1z'/>"
			       "<path d='M4.5 12.5h4l1.5-3 2.5 6 1.5-3h5.5'/>")},
		{"jarvis", S("<circle cx='12' cy='12' r='9.5'/><circle cx='12' cy='12' r='5.5'/><circle cx='12' cy='12' r='2' fill='CUR'/>"
			     "<path d='M12 2.5v3.5M12 18v3.5M2.5 12H6M18 12h3.5'/>")},
		// ---- navegación
		{"dashboard", S("<rect x='3' y='3' width='8' height='10' rx='1.6'/><rect x='13' y='3' width='8' height='6' rx='1.6'/>"
				"<rect x='3' y='15' width='8' height='6' rx='1.6'/><rect x='13' y='11' width='8' height='10' rx='1.6'/>")},
		{"booster", S("<path d='M12 2.5l8.2 4.75v9.5L12 21.5l-8.2-4.75v-9.5z'/><path d='M13 7l-3.5 5.5h3l-1 4.5 3.5-5.5h-3z'/>")},
		{"graphics", S("<path d='M12 3l1.8 5.2L19 10l-5.2 1.8L12 17l-1.8-5.2L5 10l5.2-1.8z'/><path d='M19 16l.7 2 2 .7-2 .7-.7 2-.7-2-2-.7 2-.7z'/>")},
		{"cleaner", S("<path d='M14.5 3l-3.5 8'/><path d='M7.5 11h8l1.5 3H6z'/><path d='M6 14l-1.5 7h13L16 14M9 17.5V21M12.5 17.5V21'/>")},
		{"services", S("<circle cx='12' cy='12' r='3'/><path d='M12 2.5v2.6M12 18.9v2.6M2.5 12h2.6M18.9 12h2.6M5.3 5.3l1.8 1.8M16.9 16.9l1.8 1.8M5.3 18.7l1.8-1.8M16.9 7.1l1.8-1.8'/>"
			       "<circle cx='12' cy='12' r='6.5'/>")},
		{"profiles", S("<path d='M4 6h9M17 6h3M4 12h3M11 12h9M4 18h11M19 18h1'/><circle cx='15' cy='6' r='2'/><circle cx='9' cy='12' r='2'/><circle cx='17' cy='18' r='2'/>")},
		{"history", S("<path d='M3.5 12a8.5 8.5 0 1 0 2.5-6'/><path d='M3 3.5V8h4.5'/><path d='M12 7.5V12l3 2'/>")},
		{"settings", S("<path d='M12 8.5a3.5 3.5 0 1 0 0 7 3.5 3.5 0 0 0 0-7z'/>"
			       "<path d='M19.4 13.5l1.6 1.2-1.9 3.3-1.9-.7a7 7 0 0 1-2 1.2L15 20.5h-3.8l-.3-2a7 7 0 0 1-2-1.2l-1.9.7-1.9-3.3 1.6-1.2a7 7 0 0 1 0-2.4L5.1 9.9 7 6.6l1.9.7a7 7 0 0 1 2-1.2l.3-2H15l.3 2a7 7 0 0 1 2 1.2l1.9-.7 1.9 3.3-1.6 1.2a7 7 0 0 1 0 2.4z'/>")},
		{"sensors", S("<path d='M2 12h3.5l2.5-6 4 12 3-8 2 4H22'/>")},
		{"status", S("<circle cx='12' cy='12' r='9.5'/><path d='M12 12l6-6'/><path d='M12 6.5A5.5 5.5 0 1 0 17.5 12'/><circle cx='12' cy='12' r='1.3' fill='CUR'/>")},
		{"chart", S("<path d='M3 3v18h18'/><path d='M6.5 15l4-4.5 3 3 6-7'/>")},
		{"warning", S("<path d='M12 3.5L2.5 20h19z'/><path d='M12 10v4.5'/><circle cx='12' cy='17.3' r='.9' fill='CUR'/>")},
		{"lock", S("<rect x='5' y='10.5' width='14' height='10' rx='2'/><path d='M8 10.5V7.5a4 4 0 0 1 8 0v3'/><circle cx='12' cy='15.5' r='1.3' fill='CUR'/>")},
	};
	return t;
}

bool has(const QString &name) { return table().contains(name); }

QByteArray svg(const QString &name, const QColor &c)
{
	auto it = table().find(name);
	QByteArray s = it == table().end() ? QByteArray(S("<circle cx='12' cy='12' r='9'/>")) : QByteArray(it.value());
	return s.replace("CUR", c.name(QColor::HexRgb).toLatin1());
}

QPixmap pixmap(const QString &name, const QColor &c, int size, qreal dpr)
{
	static QHash<QString, QPixmap> cache;
	const QString k = name + c.name(QColor::HexArgb) + QString::number(size) + "@" + QString::number(dpr);
	auto it = cache.find(k);
	if (it != cache.end())
		return it.value();
	QPixmap pm(QSize(size, size) * dpr);
	pm.setDevicePixelRatio(dpr);
	pm.fill(Qt::transparent);
	QSvgRenderer r(svg(name, c));
	QPainter p(&pm);
	p.setRenderHint(QPainter::Antialiasing);
	r.render(&p, QRectF(0, 0, size, size));
	p.end();
	cache.insert(k, pm);
	return pm;
}

QIcon icon(const QString &name, const QColor &normal, const QColor &selected, int size)
{
	QIcon ic;
	for (qreal dpr : {1.0, 1.25, 1.5, 2.0, 3.0}) {
		ic.addPixmap(pixmap(name, normal, size, dpr), QIcon::Normal);
		ic.addPixmap(pixmap(name, selected, size, dpr), QIcon::Selected);
		ic.addPixmap(pixmap(name, selected, size, dpr), QIcon::Active);
	}
	return ic;
}

void paint(QPainter &p, const QString &name, const QColor &c, const QRectF &r)
{
	QSvgRenderer rd(svg(name, c));
	rd.render(&p, r);
}

} // namespace icons
