// AI Game Booster — vistas de monitorización reutilizables (la app independiente y el panel de OBS usan las mismas).
// Copyright (C) 2026 Nathanael Diaz. Todos los derechos reservados.
//
// Sampler:      hilo de telemetría (1 muestra/s) que alimenta el histórico; la interfaz nunca espera.
// DashboardView: tarjetas de sensores, discos, estado de sensores y gráfica de rendimiento.
// FansView:     ventiladores con lectura real y categorías sin lectura (explicadas, no inventadas).
// SensorsView:  discos + tabla completa de sensores (valor, estado, calidad, fuente, hora).
// StripView:    barra vertical estrecha de indicadores (para los costados de la vista previa de OBS).
#pragma once
#include "../core/history.h"
#include "../core/telemetry.h"
#include "widgets.h"

#include <QWidget>

#include <atomic>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

class QTableWidget;

namespace ui {

// ------------------------------------------------------------------ hilo de telemetría
class Sampler {
public:
	explicit Sampler(int period_ms = 1000);
	~Sampler();
	void stop(); // detiene y espera al hilo (idempotente)
	bool get(agb::Snapshot &s, std::vector<agb::AdapterStatus> &a, uint64_t &seq);
	const agb::History *history() const { return &hist_; }

private:
	std::thread th_;
	std::atomic<bool> stop_{false};
	std::mutex mx_;
	agb::Snapshot last_;
	std::vector<agb::AdapterStatus> adapters_;
	uint64_t seq_ = 0;
	agb::History hist_;
};

// lo que recibe cada vista en cada ciclo
struct Frame {
	const agb::Snapshot *s = nullptr;
	const std::vector<agb::AdapterStatus> *ad = nullptr;
	uint64_t now = 0;
	int lag_ms = 0;
};
using SnapFn = std::function<const agb::Snapshot &()>;

// ------------------------------------------------------------------ utilidades
struct NamedReading {
	QString comp, name;
	const agb::Reading *r;
	int dec;
};
std::vector<NamedReading> all_readings(const agb::Snapshot &s);
const agb::GpuInfo *main_gpu(const agb::Snapshot &s);
QTableWidget *make_table(const QStringList &headers, QWidget *p);
void set_row(QTableWidget *t, int r, const QStringList &cells, const QString &tooltip = {}, int status_col = -1,
	     agb::Status st = agb::Status::Real);
std::vector<Series> gpu_series(const agb::Snapshot &s, const char *what, const QString &suffix = {});
void add_standard_categories(ChartPanel *c, SnapFn snap); // temperatura, CPU y GPU, RAM y VRAM, consumo, frecuencias, RPM, FPS

// ------------------------------------------------------------------ vistas
class DashboardView : public QWidget {
public:
	DashboardView(const agb::History *h, SnapFn snap, int max_cols = 3, int min_card = 300, QWidget *p = nullptr);
	void render(const Frame &f);
	ChartPanel *chart() { return chart_; }
	// cómo se llama el proceso que se mide a sí mismo (la app: «el booster»; en OBS: «OBS completo, con el monitor»)
	void setSelfLabel(const QString &s) { self_label_ = s; }

private:
	QString self_label_ = "el booster usa";
	SensorCard *cCpu_, *cGpu_, *cVram_, *cRam_, *cGtemp_, *cPower_, *cFans_;
	DiskList *disks_;
	Badge *diskBadge_;
	TimeChart *diskChart_;
	QLabel *statusText_, *statusFoot_;
	QList<Badge *> statusBadges_;
	ChartPanel *chart_;
};

class FansView : public QWidget {
public:
	FansView(const agb::History *h, int min_tile = 320, QWidget *p = nullptr);
	void render(const Frame &f);

private:
	const agb::History *h_;
	int min_tile_;
	QWidget *box_;
	CardGrid *grid_;
	QList<FanTile *> tiles_;
	QList<InfoTile *> info_;
};

class SensorsView : public QWidget {
public:
	explicit SensorsView(QWidget *p = nullptr);
	void render(const Frame &f);

private:
	DiskList *disks_;
	QTableWidget *t_;
};

// barra vertical de indicadores circulares; se adapta al ancho (estrecha: anillo + texto debajo; ancha: en fila)
class StripView : public QWidget {
public:
	enum Side { Left, Right };
	StripView(Side side, const agb::History *h, QWidget *p = nullptr);
	void render(const Frame &f);
	std::function<void(const QString &section)> onClick; // «resumen», «ventiladores», «sensores»…
	QSize sizeHint() const override { return {84, 400}; }

protected:
	void paintEvent(QPaintEvent *) override;
	bool event(QEvent *e) override; // tooltips
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void leaveEvent(QEvent *) override;

private:
	struct Tile {
		QString icon, label, value, sub, tip, section;
		QColor color;
		agb::Status st = agb::Status::Unavailable;
		double frac = NAN, shown = 0;
		std::string key;          // serie del histórico para la minigráfica (último minuto)
		double lo = 0, hi = NAN;  // escala de la minigráfica (NaN = automática)
		std::vector<agb::Point> pts;
	};
	Side side_;
	const agb::History *h_;
	std::vector<Tile> tiles_;
	int hover_ = -1;
	QVariantAnimation anim_;
	std::vector<double> from_;
	QRectF tileRect(int i) const;
	int tileAt(const QPointF &p) const;
};

} // namespace ui
