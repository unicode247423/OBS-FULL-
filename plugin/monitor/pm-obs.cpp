// SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
// Monitor PRO · la monitorización de AI Game Booster integrada en la interfaz de OBS (solo lectura).
//
// Dónde aparece:
//   · Dos barras estrechas a los costados de la vista previa (el espacio que la vista 16:9 deja libre):
//       izquierda  → CPU, GPU, VRAM y RAM;   derecha → temperatura GPU, consumo, ventiladores y discos.
//     Se insertan en el contenedor de la vista previa de OBS («canvasEditor» / previewLayout). En el modo estudio,
//     OBS añade el programa a la derecha: la barra derecha se recoloca al final para no quedar en medio.
//     Herramientas › «Monitor PRO a los costados de la vista previa» las oculta o muestra (se recuerda).
//   · Un panel acoplable «Monitor PRO» (Resumen, Gráficas, Ventiladores, Sensores). La primera vez se coloca como
//     pestaña junto al panel «PRO para OBS Studio»; después OBS recuerda dónde lo deja el usuario.
//     Un clic en cualquier indicador de las barras abre el panel en la sección correspondiente.
//
// Los datos vienen del núcleo de AI Game Booster (game-booster/src): un hilo propio toma 1 muestra por segundo y
// alimenta el histórico; barras, tarjetas y gráficas solo leen. Nada escribe en el hardware ni en Windows.
extern "C" {
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/config-file.h>
}

#include "../../game-booster/src/app/icons.h"
#include "../../game-booster/src/app/monitor_views.h"
#include "../../game-booster/src/app/theme.h"

#include <QAction>
#include <QButtonGroup>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QLabel>
#include <QMainWindow>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <deque>

using namespace agb;
using namespace ui;

#define PM_DOCK_ID "pro-monitor"
#define PM_DOCK_TITLE "Monitor PRO"
#define PM_CFG "PROMonitor"

namespace {

ui::Sampler *g_sampler = nullptr; // vive hasta el final del proceso: las vistas leen su histórico
bool g_exit = false;

class MonitorPanel;
QPointer<MonitorPanel> g_panel;
QPointer<StripView> g_left, g_right;
QPointer<QAction> g_toggle;

// ------------------------------------------------------------------ panel acoplable
class MonitorPanel : public QWidget {
public:
	MonitorPanel()
	{
		setObjectName("root");
		setAttribute(Qt::WA_StyledBackground, true);
		setStyleSheet(theme::styleSheet()); // tema propio solo dentro del panel
		setMinimumWidth(360);
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);

		auto *bar = new QWidget(this);
		auto *bh = new QHBoxLayout(bar);
		bh->setContentsMargins(14, 10, 14, 8);
		bh->setSpacing(6);
		bh->addWidget(new SvgIcon("booster", theme::accent, 22, bar));
		auto *t = new QLabel("<b>MONITOR PRO</b> <span style='color:#5b6376'>· solo lectura</span>", bar);
		bh->addWidget(t);
		bh->addStretch();
		group_ = new QButtonGroup(this);
		const char *names[] = {"Resumen", "Gráficas", "Ventiladores", "Sensores"};
		const char *ics[] = {"dashboard", "chart", "fan", "sensors"};
		for (int i = 0; i < 4; i++) {
			auto *b = new QPushButton(names[i], bar);
			b->setObjectName("seg");
			b->setCheckable(true);
			b->setCursor(Qt::PointingHandCursor);
			b->setIcon(icons::icon(ics[i], theme::dim, theme::accent, 16));
			group_->addButton(b, i);
			bh->addWidget(b);
		}
		group_->button(0)->setChecked(true);
		v->addWidget(bar);

		stack_ = new QStackedWidget(this);
		const History *h = g_sampler->history();
		SnapFn snap = [this]() -> const Snapshot & { return s_; };
		dash_ = new DashboardView(h, snap, 3, 235);
		dash_->setSelfLabel("OBS completo (incluye el monitor) usa");
		charts_ = new ChartPanel(h, "Rendimiento");
		add_standard_categories(charts_, snap);
		charts_->setMinimumHeight(420);
		fans_ = new FansView(h, 260);
		sensors_ = new SensorsView();
		for (QWidget *w : {(QWidget *)dash_, (QWidget *)charts_, (QWidget *)fans_, (QWidget *)sensors_})
			stack_->addWidget(wrap(w));
		v->addWidget(stack_, 1);
		QObject::connect(group_, &QButtonGroup::idClicked, this, [this](int i) {
			stack_->setCurrentIndex(i);
			render(true);
		});
	}
	void show_section(const QString &sec)
	{
		const int i = sec == "graficas" ? 1 : sec == "ventiladores" ? 2 : sec == "sensores" ? 3 : 0;
		if (auto *b = group_->button(i))
			b->setChecked(true);
		stack_->setCurrentIndex(i);
		render(true);
	}
	void set(const Snapshot &s, const std::vector<AdapterStatus> &ad, int lag)
	{
		s_ = s;
		ad_ = ad;
		lag_ = lag;
		have_ = true;
	}
	void render(bool)
	{
		if (!have_ || !isVisible())
			return; // panel oculto o en otra pestaña: no hay trabajo
		Frame f{&s_, &ad_, now_ms(), lag_};
		switch (stack_->currentIndex()) {
		case 0: dash_->render(f); break;
		case 1: charts_->refresh(f.now); break;
		case 2: fans_->render(f); break;
		default: sensors_->render(f); break;
		}
	}

private:
	QButtonGroup *group_;
	QStackedWidget *stack_;
	DashboardView *dash_;
	ChartPanel *charts_;
	FansView *fans_;
	SensorsView *sensors_;
	Snapshot s_;
	std::vector<AdapterStatus> ad_;
	int lag_ = 0;
	bool have_ = false;

	QWidget *wrap(QWidget *w)
	{
		auto *sc = new QScrollArea(this);
		sc->setWidgetResizable(true);
		sc->setFrameShape(QFrame::NoFrame);
		auto *body = new QWidget(sc);
		body->setObjectName("pageBody");
		body->setAttribute(Qt::WA_StyledBackground, true);
		auto *l = new QVBoxLayout(body);
		l->setContentsMargins(12, 6, 12, 12);
		l->addWidget(w);
		l->addStretch();
		sc->setWidget(body);
		return sc;
	}
};

// ------------------------------------------------------------------ controlador (hilo de la interfaz)
class Controller : public QObject {
public:
	Controller()
	{
		timer_.setInterval(250);
		QObject::connect(&timer_, &QTimer::timeout, this, [this] { tick(); });
		timer_.start();
		beat_.start();
	}
	void stop() { timer_.stop(); }

private:
	QTimer timer_;
	QElapsedTimer beat_;
	uint64_t seq_ = 0, last_ = 0;
	Snapshot s_;
	std::vector<AdapterStatus> ad_;
	bool have_ = false;
	std::deque<std::pair<uint64_t, int>> lag_;

	void tick()
	{
		if (g_exit || !g_sampler)
			return;
		const int late = (int)std::max<qint64>(0, beat_.restart() - 250);
		const uint64_t now = now_ms();
		lag_.push_back({now, late});
		while (!lag_.empty() && lag_.front().first + 60000 < now)
			lag_.pop_front();
		int lag = 0;
		for (auto &l : lag_)
			lag = std::max(lag, l.second);
		const bool fresh = g_sampler->get(s_, ad_, seq_);
		have_ |= fresh;
		// sin muestra nueva, una vez por segundo igualmente: así una lectura congelada pasa a OBSOLETO
		if (!have_ || (!fresh && now - last_ < 1000))
			return;
		last_ = now;
		Frame f{&s_, &ad_, now, lag};
		if (g_left && g_left->isVisible())
			g_left->render(f);
		if (g_right && g_right->isVisible())
			g_right->render(f);
		if (g_panel) {
			g_panel->set(s_, ad_, lag);
			g_panel->render(fresh);
		}
	}
};
Controller *g_ctl = nullptr;

// ------------------------------------------------------------------ integración en la ventana de OBS
QMainWindow *main_window() { return static_cast<QMainWindow *>(obs_frontend_get_main_window()); }

QDockWidget *find_dock(const char *object_name, const char *title)
{
	auto *mw = main_window();
	if (!mw)
		return nullptr;
	for (auto *d : mw->findChildren<QDockWidget *>())
		if ((object_name && d->objectName() == object_name) || (title && d->windowTitle() == QString::fromUtf8(title)))
			return d;
	return nullptr;
}

void open_panel(const QString &section)
{
	if (auto *d = find_dock(PM_DOCK_ID, nullptr)) {
		d->show();
		d->raise();
	}
	if (g_panel)
		g_panel->show_section(section);
}

QHBoxLayout *preview_layout()
{
	auto *mw = main_window();
	auto *canvas = mw ? mw->findChild<QWidget *>("canvasEditor") : nullptr;
	return canvas ? qobject_cast<QHBoxLayout *>(canvas->layout()) : nullptr;
}

config_t *cfg() { return obs_frontend_get_user_config(); }

void set_strips_visible(bool on)
{
	if (g_left)
		g_left->setVisible(on);
	if (g_right)
		g_right->setVisible(on);
	if (auto *c = cfg()) {
		config_set_bool(c, PM_CFG, "Strips", on);
		config_save_safe(c, "tmp", nullptr);
	}
}

void install_strips()
{
	auto *hl = preview_layout();
	if (!hl) {
		blog(LOG_WARNING, "[ai-viral-clips] Monitor PRO: no se encontró el contenedor de la vista previa; solo queda el panel acoplable");
		return;
	}
	QWidget *canvas = hl->parentWidget();
	g_left = new StripView(StripView::Left, g_sampler->history(), canvas);
	g_right = new StripView(StripView::Right, g_sampler->history(), canvas);
	for (StripView *s : {g_left.data(), g_right.data()}) {
		s->setFixedWidth(80);
		s->setToolTip(QString());
		s->onClick = [](const QString &sec) { open_panel(sec); };
	}
	hl->insertWidget(0, g_left);
	hl->addWidget(g_right);
	bool on = true;
	if (auto *c = cfg()) {
		config_set_default_bool(c, PM_CFG, "Strips", true);
		on = config_get_bool(c, PM_CFG, "Strips");
	}
	g_left->setVisible(on);
	g_right->setVisible(on);
	if (g_toggle)
		g_toggle->setChecked(on);
	blog(LOG_INFO, "[ai-viral-clips] Monitor PRO: barras laterales en la vista previa (%s)", on ? "visibles" : "ocultas");
}

// el modo estudio añade «programa» al final de previewLayout: la barra derecha vuelve al último lugar
void fix_right_strip()
{
	auto *hl = preview_layout();
	if (!hl || !g_right)
		return;
	hl->removeWidget(g_right);
	hl->addWidget(g_right);
}

// primera vez: el panel como pestaña junto a «PRO para OBS Studio» (si existe y está acoplado), si no a la derecha
void place_dock_first_time()
{
	auto *c = cfg();
	if (c && config_get_bool(c, PM_CFG, "Placed"))
		return;
	auto *mw = main_window();
	auto *mon = find_dock(PM_DOCK_ID, nullptr);
	if (!mw || !mon)
		return;
	auto *pro = find_dock(nullptr, "PRO para OBS Studio");
	mon->setFloating(false);
	if (pro && !pro->isFloating() && pro->isVisible())
		mw->tabifyDockWidget(pro, mon);
	else
		mw->addDockWidget(Qt::RightDockWidgetArea, mon);
	mon->show();
	mon->raise();
	if (c) {
		config_set_bool(c, PM_CFG, "Placed", true);
		config_save_safe(c, "tmp", nullptr);
	}
	blog(LOG_INFO, "[ai-viral-clips] Monitor PRO: panel colocado %s", pro ? "como pestaña junto a PRO para OBS Studio" : "a la derecha");
}

} // namespace

// ================================================================== ciclo de vida
extern "C" void pm_init(void)
{
	g_sampler = new ui::Sampler(1000);
	g_panel = new MonitorPanel();
	obs_frontend_add_dock_by_id(PM_DOCK_ID, PM_DOCK_TITLE, g_panel.data());
	g_toggle = static_cast<QAction *>(obs_frontend_add_tools_menu_qaction("Monitor PRO a los costados de la vista previa"));
	if (g_toggle) {
		g_toggle->setCheckable(true);
		g_toggle->setChecked(true);
		QObject::connect(g_toggle, &QAction::toggled, [](bool on) { set_strips_visible(on); });
	}
	g_ctl = new Controller();
	blog(LOG_INFO, "[ai-viral-clips] Monitor PRO: telemetría de solo lectura iniciada (1 muestra/s)");
}

extern "C" void pm_event(enum obs_frontend_event event)
{
	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
		install_strips();
		place_dock_first_time();
		break;
	case OBS_FRONTEND_EVENT_STUDIO_MODE_ENABLED:
		fix_right_strip();
		break;
	case OBS_FRONTEND_EVENT_SCRIPTING_SHUTDOWN:
	case OBS_FRONTEND_EVENT_EXIT:
		if (!g_exit) {
			g_exit = true;
			if (g_ctl)
				g_ctl->stop();
			if (g_sampler)
				g_sampler->stop(); // el hilo de telemetría termina aquí (cierra NVML, PDH y COM en su propio hilo)
			blog(LOG_INFO, "[ai-viral-clips] Monitor PRO: telemetría detenida");
		}
		break;
	default:
		break;
	}
}

extern "C" void pm_unload(void)
{
	g_exit = true;
	if (g_sampler)
		g_sampler->stop();
	// g_sampler no se libera: las vistas que OBS todavía no destruyó leen su histórico (memoria del proceso que termina)
}
