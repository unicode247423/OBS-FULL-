// AI Game Booster — componentes visuales: paneles, insignias de estado, tarjetas de sensores, indicadores circulares,
// gráficas de históricos, rejilla adaptable y mosaicos de ventiladores/discos.
// Copyright (C) 2026 Nathanael Diaz. Todos los derechos reservados.
//
// Ningún componente lee sensores: reciben lecturas (Reading) o piden puntos al histórico del núcleo (agb::History).
#pragma once
#include "../core/history.h"
#include "../core/model.h"

#include <QFrame>
#include <QLabel>
#include <QLayout>
#include <QList>
#include <QPointer>
#include <QVariantAnimation>
#include <QWidget>

#include <functional>
#include <vector>

class QGridLayout;
class QVBoxLayout;
class QButtonGroup;
class QTimer;

namespace ui {

QString qs(const std::string &s);
QString num(double v, int dec);
QString fmt(const agb::Reading &r, int dec = 0);          // «47 °C», o el estado si no hay lectura real
QString clockText(uint64_t t_ms);                          // «20:41:07»
QString tip(const agb::Reading &r, uint64_t now);           // estado, fuente, calidad, hora y nota
QString bytesRate(double bps);

// panel con profundidad: degradado, borde fino, brillo superior y un halo muy suave del color de acento
class Panel : public QFrame {
public:
	explicit Panel(QWidget *p = nullptr, QColor glow = QColor());
	void setGlow(QColor c);

protected:
	void paintEvent(QPaintEvent *) override;
	QColor glow_;
};

// insignia de estado: REAL / NO DISPONIBLE / NO SOPORTADO / ERROR / OBSOLETO (o texto libre)
class Badge : public QWidget {
public:
	explicit Badge(QWidget *p = nullptr);
	void set(const QString &text, QColor c);
	void setStatus(agb::Status s);
	QSize sizeHint() const override;

protected:
	void paintEvent(QPaintEvent *) override;

private:
	QString t_;
	QColor c_;
};

// icono SVG nítido a cualquier escala
class SvgIcon : public QWidget {
public:
	SvgIcon(const QString &name, QColor c, int size, QWidget *p = nullptr);
	void set(const QString &name, QColor c);
	void setAngle(double deg); // para el ventilador animado

protected:
	void paintEvent(QPaintEvent *) override;

private:
	QString n_;
	QColor c_;
	double a_ = 0;
};

// indicador circular animado (0..1); NaN = sin lectura (anillo vacío y guion)
class Ring : public QWidget {
public:
	Ring(QColor c, int size, QWidget *p = nullptr);
	void setValue(double frac, const QString &center = {});

protected:
	void paintEvent(QPaintEvent *) override;

private:
	QColor c_;
	double v_ = NAN, shown_ = 0;
	QString center_;
	QVariantAnimation anim_;
};

// --------------------------------------------------------------- gráfica de históricos
struct Series {
	std::string key;   // clave del histórico (agb::History)
	QString name;
	QColor color;
};

class TimeChart : public QWidget {
public:
	TimeChart(const agb::History *h, QWidget *p = nullptr);
	void setSeries(const std::vector<Series> &s, const QString &unit, double fixed_min = 0, double fixed_max = NAN);
	void setWindow(uint64_t ms);
	uint64_t window() const { return window_; }
	void setCompact(bool c); // minigráfica: sin ejes ni leyenda
	void setEmptyText(const QString &t) { empty_ = t; }
	void setAnimated(bool a) { animated_ = a; }
	void refresh(uint64_t now); // vuelve a pedir los puntos al histórico (solo si está visible)
	const std::vector<Series> &series() const { return series_; }
	bool hasRealData() const;  // ¿hay al menos un punto real en la ventana?
	bool seriesHasData(size_t i) const;

protected:
	void paintEvent(QPaintEvent *) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void leaveEvent(QEvent *) override;

private:
	const agb::History *h_;
	std::vector<Series> series_;
	std::vector<std::vector<agb::Point>> data_;
	QString unit_, empty_ = "Sin lecturas reales en esta ventana";
	double fmin_ = 0, fmax_ = NAN;
	uint64_t window_ = 60000, now_ = 0, shown_now_ = 0, from_now_ = 0;
	bool compact_ = false, animated_ = false;
	int hover_x_ = -1;
	QVariantAnimation scroll_;
};

// panel con selector de magnitud y de ventana (1 min, 5 min, 15 min, 1 h)
class ChartPanel : public Panel {
public:
	struct Category {
		QString name, icon, unit;
		std::function<std::vector<Series>()> series; // claves actuales (dependen de las GPU/discos presentes)
		QString note;     // aclaración fija (p. ej. «la temperatura del CPU no está disponible…»)
		bool enabled = true;
		double fixed_max = NAN;
	};
	ChartPanel(const agb::History *h, const QString &title, QWidget *p = nullptr);
	void addCategory(const Category &c);
	void refresh(uint64_t now);
	void rebuildSeries(); // cuando cambian los dispositivos
	void setWindow(uint64_t ms);

private:
	const agb::History *h_;
	std::vector<Category> cats_;
	int cur_ = 0;
	QWidget *catBar_, *legend_;
	QButtonGroup *catGroup_, *winGroup_;
	TimeChart *chart_;
	QLabel *note_;
	void select(int i);
	void updateLegend(uint64_t now);
};

// --------------------------------------------------------------- tarjeta de sensor
struct Row {
	QString label, value, tip;
	agb::Status st = agb::Status::Real;
};

class SensorCard : public Panel {
public:
	SensorCard(const QString &icon, const QString &title, QColor accent, const agb::History *h, QWidget *p = nullptr);
	// valor principal: número animado si es REAL; si no, el estado en su color
	void setMain(const agb::Reading &r, int dec, uint64_t now, const QString &unit_override = {});
	void setMainText(const QString &big, const QString &unit, agb::Status st, const QString &tooltip);
	void setRing(double frac, const QString &center = {});
	void hideRing();
	void setRows(const QList<Row> &rows);
	void setFooter(const QString &html);
	TimeChart *chart() { return chart_; }

private:
	QColor accent_;
	QLabel *big_, *unit_, *footer_;
	Badge *badge_;
	Ring *ring_;
	QGridLayout *rows_;
	QList<QPair<QLabel *, QLabel *>> rowW_;
	TimeChart *chart_;
	QVariantAnimation tween_;
	double shown_ = NAN;
	int dec_ = 0;
};

// --------------------------------------------------------------- distribución en filas que se ajusta al ancho
class FlowLayout : public QLayout {
public:
	explicit FlowLayout(QWidget *p = nullptr, int hspace = 6, int vspace = 6);
	~FlowLayout() override;
	void addItem(QLayoutItem *it) override { items_.append(it); }
	int count() const override { return items_.size(); }
	QLayoutItem *itemAt(int i) const override { return items_.value(i); }
	QLayoutItem *takeAt(int i) override { return i >= 0 && i < items_.size() ? items_.takeAt(i) : nullptr; }
	Qt::Orientations expandingDirections() const override { return {}; }
	bool hasHeightForWidth() const override { return true; }
	int heightForWidth(int w) const override { return arrange(QRect(0, 0, w, 0), true); }
	void setGeometry(const QRect &r) override
	{
		QLayout::setGeometry(r);
		arrange(r, false);
	}
	QSize sizeHint() const override { return minimumSize(); }
	QSize minimumSize() const override;

private:
	QList<QLayoutItem *> items_;
	int hs_, vs_;
	int arrange(const QRect &r, bool test) const;
};

// --------------------------------------------------------------- rejilla adaptable
class CardGrid : public QWidget {
public:
	CardGrid(int min_col_width, QWidget *p = nullptr, int max_cols = 4);
	void add(QWidget *w, int span = 1);

protected:
	void resizeEvent(QResizeEvent *) override;

private:
	QGridLayout *g_;
	struct Item {
		QWidget *w;
		int span;
	};
	QList<Item> items_;
	int minw_, maxc_, cols_ = 0;
	void relayout(int cols);
};

// --------------------------------------------------------------- ventiladores
class FanTile : public Panel {
public:
	FanTile(const agb::History *h, QWidget *p = nullptr);
	void set(const agb::FanInfo &f, const QString &device_name, uint64_t now);
	std::string key() const { return key_; }

protected:
	void showEvent(QShowEvent *) override;
	void hideEvent(QHideEvent *) override;

private:
	SvgIcon *icon_;
	QLabel *name_, *dev_, *rpm_, *pct_, *src_;
	Badge *read_, *ctrl_;
	QWidget *bar_;
	double frac_ = NAN, rpm_v_ = NAN, angle_ = 0;
	QTimer *spin_;
	TimeChart *chart_;
	std::string key_;
};

class InfoTile : public Panel { // categoría sin lectura (no se inventan ventiladores)
public:
	InfoTile(const QString &icon, const QString &title, QWidget *p = nullptr);
	void set(agb::Status st, const QString &text, const QString &badge_text = {});

private:
	Badge *badge_;
	QLabel *text_;
};

// --------------------------------------------------------------- discos
class DiskList : public QWidget {
public:
	explicit DiskList(QWidget *p = nullptr);
	void set(const std::vector<agb::DiskInfo> &d, uint64_t now);

private:
	QVBoxLayout *v_;
	struct RowW {
		QWidget *row;
		SvgIcon *ic;
		QLabel *model, *info, *temp;
		Badge *health;
	};
	QList<RowW> rows_;
};

QString diskIcon(const agb::DiskInfo &d);

} // namespace ui
