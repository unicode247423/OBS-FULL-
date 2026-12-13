// AI Game Booster — aplicación principal (Qt 6, Windows). Copyright (C) 2026 Nathanael Diaz. Todos los derechos reservados.
//
// Centro de control de SOLO LECTURA. Todas las tarjetas y gráficas reciben sus datos del núcleo de telemetría
// (agb::Telemetry en un hilo propio) y de su histórico (agb::History); ningún componente consulta sensores por su cuenta.
// Los controles de hardware (ventiladores, frecuencias, procesos, servicios) no se activan en esta fase.
#include "../core/history.h"
#include "../core/telemetry.h"
#include "icons.h"
#include "theme.h"
#include "widgets.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QScrollArea>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <atomic>
#include <cmath>
#include <deque>
#include <mutex>
#include <thread>

using namespace agb;
using namespace ui;

static const char *kVersion = "0.2.0";

// ------------------------------------------------------------------ hilo de telemetría (la interfaz nunca espera)
class Sampler {
public:
	Sampler()
	{
		th_ = std::thread([this] {
			Telemetry tel;
			{
				std::lock_guard<std::mutex> lk(mx_);
				adapters_ = tel.adapters();
			}
			while (!stop_) {
				Snapshot s = tel.sample(15);
				hist_.record(s); // el histórico se alimenta aquí, una sola vez por muestra
				{
					std::lock_guard<std::mutex> lk(mx_);
					last_ = std::move(s);
					seq_++;
				}
				for (int i = 0; i < 10 && !stop_; i++)
					std::this_thread::sleep_for(std::chrono::milliseconds(100));
			}
		});
	}
	~Sampler()
	{
		stop_ = true;
		th_.join();
	}
	bool get(Snapshot &s, std::vector<AdapterStatus> &a, uint64_t &seq)
	{
		std::lock_guard<std::mutex> lk(mx_);
		if (seq_ == seq)
			return false;
		seq = seq_;
		s = last_;
		a = adapters_;
		return true;
	}
	const History *history() const { return &hist_; }

private:
	std::thread th_;
	std::atomic<bool> stop_{false};
	std::mutex mx_;
	Snapshot last_;
	std::vector<AdapterStatus> adapters_;
	uint64_t seq_ = 0;
	History hist_;
};

// ------------------------------------------------------------------ utilidades de tabla
static QTableWidget *table(QStringList headers, QWidget *p)
{
	auto *t = new QTableWidget(0, headers.size(), p);
	t->setHorizontalHeaderLabels(headers);
	t->verticalHeader()->setVisible(false);
	t->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
	t->horizontalHeader()->setStretchLastSection(true);
	t->setEditTriggers(QAbstractItemView::NoEditTriggers);
	t->setSelectionBehavior(QAbstractItemView::SelectRows);
	t->setAlternatingRowColors(true);
	t->setShowGrid(false);
	t->setFocusPolicy(Qt::NoFocus);
	return t;
}
static void set_row(QTableWidget *t, int r, const QStringList &cells, const QString &tooltip = {}, int status_col = -1, Status st = Status::Real)
{
	if (t->rowCount() <= r)
		t->setRowCount(r + 1);
	for (int c = 0; c < cells.size(); c++) {
		auto *it = t->item(r, c);
		if (!it) {
			it = new QTableWidgetItem;
			t->setItem(r, c, it);
		}
		if (it->text() != cells[c])
			it->setText(cells[c]);
		if (!tooltip.isEmpty())
			it->setToolTip(tooltip);
		if (c == status_col)
			it->setForeground(theme::state(st));
	}
}

// todas las lecturas de una instantánea, con su componente (Hardware Monitor y estado de sensores)
struct NamedReading {
	QString comp, name;
	const Reading *r;
	int dec;
};
static std::vector<NamedReading> all_readings(const Snapshot &s)
{
	std::vector<NamedReading> v;
	const QString cpu = "CPU";
	v.push_back({cpu, "Uso total", &s.cpu.util, 1});
	v.push_back({cpu, "Frecuencia efectiva", &s.cpu.effective_mhz, 0});
	v.push_back({cpu, "Límite de rendimiento", &s.cpu.perf_limit_pct, 0});
	v.push_back({cpu, "Temperatura", &s.cpu.temp, 0});
	v.push_back({cpu, "Consumo", &s.cpu.power_w, 0});
	for (auto &z : s.cpu.thermal_zones)
		v.push_back({"Placa (ACPI)", "Zona térmica", &z, 1});
	for (auto &g : s.gpus) {
		const QString c = qs(g.name);
		v.push_back({c, "Temperatura", &g.temp, 0});
		v.push_back({c, "Temperatura de memoria", &g.temp_mem, 0});
		v.push_back({c, "Hotspot", &g.temp_hotspot, 0});
		v.push_back({c, "Uso", &g.util, 0});
		v.push_back({c, "Frecuencia del núcleo", &g.core_mhz, 0});
		v.push_back({c, "Frecuencia de memoria", &g.mem_mhz, 0});
		v.push_back({c, "VRAM usada", &g.vram_used_mb, 0});
		v.push_back({c, "Consumo", &g.power_w, 1});
		v.push_back({c, "Límite de potencia", &g.power_limit_w, 0});
		v.push_back({c, "Estado de rendimiento", &g.perf_state, 0});
	}
	for (auto &f : s.fans) {
		const QString c = QString::fromUtf8(fan_location_name(f.location));
		v.push_back({c, qs(f.name) + " · RPM", &f.rpm, 0});
		v.push_back({c, qs(f.name) + " · %", &f.pct, 0});
	}
	for (auto &d : s.disks) {
		const QString c = "Disco " + qs(d.model);
		v.push_back({c, "Temperatura", &d.temp, 0});
		v.push_back({c, "Salud (Windows)", &d.health, 0});
		v.push_back({c, "SMART completo", &d.smart_detail, 0});
		v.push_back({c, "Tiempo activo", &d.active_pct, 0});
		v.push_back({c, "Lectura", &d.read_bps, 0});
		v.push_back({c, "Escritura", &d.write_bps, 0});
	}
	return v;
}

// ------------------------------------------------------------------ ventana principal
class Main : public QWidget {
public:
	Main()
	{
		setWindowTitle("AI Game Booster");
		setObjectName("root");
		setAttribute(Qt::WA_StyledBackground, true);
		resize(1440, 900);
		setMinimumSize(900, 600);
		auto *h = new QHBoxLayout(this);
		h->setContentsMargins(0, 0, 0, 0);
		h->setSpacing(0);

		auto *side = new QWidget(this);
		side->setObjectName("side");
		side->setAttribute(Qt::WA_StyledBackground, true);
		side->setFixedWidth(232);
		auto *sv = new QVBoxLayout(side);
		sv->setContentsMargins(0, 14, 0, 10);
		sv->setSpacing(6);
		auto *brand = new QHBoxLayout;
		brand->setContentsMargins(16, 0, 8, 8);
		brand->setSpacing(10);
		brand->addWidget(new SvgIcon("booster", theme::accent, 30, side));
		auto *bt = new QLabel(QString("<div style='font-size:13px; font-weight:700;'>AI GAME BOOSTER</div>"
					      "<div style='color:#5b6376; font-size:11px'>v%1 · solo lectura</div>")
					      .arg(kVersion),
				      side);
		bt->setObjectName("brand");
		brand->addWidget(bt, 1);
		sv->addLayout(brand);
		nav_ = new QListWidget(side);
		nav_->setObjectName("nav");
		nav_->setIconSize(QSize(18, 18));
		nav_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
		sv->addWidget(nav_, 1);
		stack_ = new QStackedWidget(this);
		h->addWidget(side);
		h->addWidget(stack_, 1);

		const History *hist = sampler_.history();
		add("dashboard", "Dashboard", buildDashboard(hist));
		add("games", "Mis juegos", pending("games", "Mis juegos", "Fase 4", "Detección de Steam, Epic, EA, Ubisoft, Battle.net, Xbox, GOG y Riot por sus manifiestos y registros documentados; lanzador sin duplicar procesos."));
		add("booster", "Game Booster", pending("optimize", "Game Booster", "Fase 5", "Optimización temporal con registro del estado anterior y restauración al terminar. Ningún cambio sin tu autorización."));
		add("gpu", "GPU Control", buildGpu(hist));
		add("cpu", "CPU Monitor", buildCpu(hist));
		add("ram", "RAM Manager", buildRam(hist));
		add("sensors", "Hardware Monitor", buildSensors());
		add("temp", "Temperaturas", buildTemps(hist));
		add("fan", "Ventiladores", buildFans(hist));
		add("fps", "FPS Monitor", buildFps());
		add("graphics", "AI Graphics", pending("graphics", "AI Graphics", "Fase 7", "Perfiles por juego basados en sus opciones reales y documentadas, con copia de seguridad y restauración."));
		add("diagnose", "Gaming Doctor", pending("diagnose", "Gaming Doctor", "Fase 9", "Diagnóstico con evidencia: cuello de botella, límites térmicos o de energía, VRAM, procesos y estabilidad de FPS."));
		add("cleaner", "System Cleaner", pending("cleaner", "System Cleaner", "Fase 9", "Limpieza segura y seleccionable de temporales y cachés, mostrando ubicación, tamaño y riesgo. Sin limpieza masiva del registro."));
		add("process", "Procesos", buildProcs());
		add("services", "Servicios de Windows", pending("services", "Servicios de Windows", "Fase 5", "Lista con estado, tipo de inicio y dependencias. Los servicios esenciales quedan protegidos; cualquier cambio es reversible y requiere autorización."));
		add("profiles", "Perfiles", pending("profiles", "Perfiles", "Fases 3 y 5", "Gaming, Competitivo, Máximo rendimiento, Equilibrado, Silencioso, Streaming, Grabación y Predeterminado; solo con parámetros soportados por tu hardware."));
		add("history", "Historial", buildHistory(hist));
		add("jarvis", "JARVIS", pending("jarvis", "JARVIS", "Fase 8", "JARVIS usará las herramientas tipadas del booster (estado del sistema, GPU, temperaturas, juegos…) desde su motor de voz actual, sin crear un segundo asistente."));
		add("settings", "Configuración", buildSettings());
		nav_->setCurrentRow(0);
		connect(nav_, &QListWidget::currentRowChanged, stack_, &QStackedWidget::setCurrentIndex);
		connect(stack_, &QStackedWidget::currentChanged, this, [this] { render(true); });

		// 4 veces por segundo: ¿hay muestra nueva? Además, una vez por segundo se re-evalúa la caducidad aunque
		// no llegue ninguna (así una lectura congelada pasa a OBSOLETO en vez de seguir pareciendo actual).
		timer_ = new QTimer(this);
		connect(timer_, &QTimer::timeout, this, [this] { tick(); });
		timer_->start(250);
		beat_.start();
	}

private:
	Sampler sampler_;
	uint64_t seq_ = 0, last_render_ = 0;
	Snapshot s_;
	std::vector<AdapterStatus> ad_;
	bool have_ = false;
	QListWidget *nav_;
	QStackedWidget *stack_;
	QTimer *timer_;
	QElapsedTimer beat_;
	std::deque<std::pair<uint64_t, int>> lag_; // retraso del hilo gráfico (ms) en el último minuto
	int lag_max_ = 0;

	// dashboard
	SensorCard *cCpu_, *cGpu_, *cVram_, *cRam_, *cGtemp_, *cPower_, *cFans_;
	DiskList *disks_;
	Badge *diskBadge_;
	TimeChart *diskChart_;
	QLabel *statusText_, *statusFoot_;
	QList<Badge *> statusBadges_;
	ChartPanel *dashChart_, *histChart_, *tempChart_, *cpuChart_, *ramChart_, *gpuChart_;
	// páginas
	QTableWidget *tCores_, *tGpu_, *tCaps_, *tRam_, *tRamProcs_, *tSensors_, *tTemps_, *tProcCpu_, *tProcMem_, *tAdapters_;
	QLabel *cpuHead_, *gpuHead_, *ramHead_, *setInfo_;
	DiskList *hwDisks_;
	QWidget *fanBox_;
	CardGrid *fanGrid_;
	QList<FanTile *> fanTiles_;
	QList<InfoTile *> fanInfo_;

	void add(const QString &icon, const QString &name, QWidget *w)
	{
		auto *it = new QListWidgetItem(icons::icon(icon, theme::dim, theme::accent, 18), name);
		it->setSizeHint(QSize(200, 36));
		nav_->addItem(it);
		stack_->addWidget(w);
	}
	QWidget *page(const QString &icon, const QString &title, const QString &intro, QWidget *body)
	{
		auto *scroll = new QScrollArea(this);
		scroll->setWidgetResizable(true);
		scroll->setFrameShape(QFrame::NoFrame);
		auto *w = new QWidget(scroll);
		w->setObjectName("pageBody");
		w->setAttribute(Qt::WA_StyledBackground, true);
		auto *v = new QVBoxLayout(w);
		v->setContentsMargins(26, 22, 26, 22);
		v->setSpacing(14);
		auto *hh = new QHBoxLayout;
		hh->setSpacing(12);
		hh->addWidget(new SvgIcon(icon, theme::accent, 28, w));
		auto *h = new QLabel(title, w);
		h->setObjectName("h1");
		hh->addWidget(h);
		hh->addStretch();
		v->addLayout(hh);
		if (!intro.isEmpty()) {
			auto *i = new QLabel(intro, w);
			i->setObjectName("dim");
			i->setWordWrap(true);
			v->addWidget(i);
		}
		if (body)
			v->addWidget(body, 1);
		else
			v->addStretch();
		scroll->setWidget(w);
		return scroll;
	}
	QWidget *pending(const QString &icon, const QString &title, const QString &phase, const QString &what)
	{
		auto *box = new InfoTile("lock", "Pendiente — " + phase, this);
		box->set(Status::Unsupported, what + "\n\nEsta sección todavía no está construida. No muestra datos simulados.", "NO CONSTRUIDO");
		auto *w = new QWidget(this);
		auto *v = new QVBoxLayout(w);
		v->setContentsMargins(0, 0, 0, 0);
		v->addWidget(box);
		v->addStretch();
		return page(icon, title, {}, w);
	}

	// ---------------------------------------------------------------- categorías de gráficas
	std::vector<Series> gpuSeries(const char *what, const QString &suffix = {}) const
	{
		std::vector<Series> v;
		int i = 0;
		for (auto &g : s_.gpus)
			v.push_back({key_gpu(g, what), "GPU " + qs(g.name) + suffix, i++ ? theme::series(i + 3) : theme::gpu});
		return v;
	}
	void addCategories(ChartPanel *c, bool all)
	{
		c->addCategory({"Temperatura", "temp", "°C",
				[this] {
					std::vector<Series> v;
					if (s_.cpu.temp.ok())
						v.push_back({"cpu:temp", "CPU", theme::cpu});
					for (auto &x : gpuSeries("temp"))
						v.push_back(x);
					int i = 0;
					for (auto &d : s_.disks)
						v.push_back({key_disk(d, "temp"), "Disco " + qs(d.model), theme::series(2 + i++)});
					return v;
				},
				"La temperatura del procesador no se dibuja: Windows no la expone sin un controlador de núcleo (no autorizado). "
				"No se rellena con ceros ni se estima."});
		c->addCategory({"CPU y GPU", "cpu", "%",
				[this] {
					std::vector<Series> v{{"cpu:util", "CPU", theme::cpu}};
					for (auto &x : gpuSeries("util"))
						v.push_back(x);
					return v;
				},
				"Uso total del procesador (PDH, como el Administrador de tareas) y de la GPU (NVML).", true, 100});
		c->addCategory({"RAM y VRAM", "ram", "%",
				[this] {
					std::vector<Series> v{{"ram:pct", "RAM", theme::ram}};
					for (auto &x : gpuSeries("vram_pct", " · VRAM"))
						v.push_back({x.key, x.name, theme::vram});
					return v;
				},
				"Porcentaje de la memoria total en uso.", true, 100});
		c->addCategory({"Consumo", "power", "W",
				[this] {
					std::vector<Series> v;
					for (auto &x : gpuSeries("power"))
						v.push_back({x.key, x.name, theme::power});
					return v;
				},
				"Consumo eléctrico de la tarjeta gráfica (NVML). El consumo del procesador no está disponible sin controlador de núcleo."});
		c->addCategory({"Frecuencias", "clock", "MHz",
				[this] {
					std::vector<Series> v{{"cpu:mhz", "CPU (efectiva)", theme::cpu}};
					for (auto &x : gpuSeries("core_mhz", " · núcleo"))
						v.push_back(x);
					for (auto &x : gpuSeries("mem_mhz", " · memoria"))
						v.push_back({x.key, x.name, theme::clock});
					return v;
				},
				"Frecuencia efectiva media del procesador y relojes actuales de la GPU."});
		c->addCategory({"RPM", "fan", "RPM",
				[this] {
					std::vector<Series> v;
					int i = 0;
					for (auto &f : s_.fans)
						if (f.rpm.ok() || f.rpm.status == Status::Stale)
							v.push_back({key_fan(f, "rpm"), qs(f.name), theme::series(3 + i++)});
					return v;
				},
				"Solo ventiladores con lectura real (los de la GPU). Los de la placa base no se pueden leer sin controlador."});
		c->addCategory({"FPS / Frame time", "fps", "FPS", [] { return std::vector<Series>{}; },
				"FPS y tiempo de fotograma: PresentMon todavía no está integrado (Fase 6). No se dibuja ningún valor hasta que lo esté.",
				false});
		(void)all;
	}

	// ---------------------------------------------------------------- dashboard
	QWidget *buildDashboard(const History *h)
	{
		auto *body = new QWidget(this);
		auto *v = new QVBoxLayout(body);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(14);
		auto *grid = new CardGrid(300, body, 3);
		cCpu_ = new SensorCard("cpu", "Procesador", theme::cpu, h);
		cGpu_ = new SensorCard("gpu", "Tarjeta gráfica", theme::gpu, h);
		cVram_ = new SensorCard("vram", "VRAM", theme::vram, h);
		cRam_ = new SensorCard("ram", "Memoria RAM", theme::ram, h);
		cGtemp_ = new SensorCard("temp", "Temperatura GPU", theme::temp, h);
		cPower_ = new SensorCard("power", "Consumo GPU", theme::power, h);
		cFans_ = new SensorCard("fan", "Ventiladores GPU", theme::fan, h);
		for (auto *c : {cCpu_, cGpu_, cVram_, cRam_, cGtemp_, cPower_, cFans_})
			grid->add(c);
		cCpu_->chart()->setSeries({{"cpu:util", "CPU", theme::cpu}}, "%", 0, 100);
		cRam_->chart()->setSeries({{"ram:pct", "RAM", theme::ram}}, "%", 0, 100);

		// discos
		auto *dp = new Panel(body, theme::disk);
		auto *dv = new QVBoxLayout(dp);
		dv->setContentsMargins(16, 14, 16, 12);
		dv->setSpacing(8);
		auto *dt = new QHBoxLayout;
		dt->addWidget(new SvgIcon("nvme", theme::disk, 20, dp));
		auto *dtl = new QLabel("DISCOS Y TEMPERATURAS", dp);
		dtl->setObjectName("cardTitle");
		dt->addWidget(dtl);
		dt->addStretch();
		diskBadge_ = new Badge(dp);
		dt->addWidget(diskBadge_);
		dv->addLayout(dt);
		disks_ = new DiskList(dp);
		dv->addWidget(disks_);
		diskChart_ = new TimeChart(h, dp);
		diskChart_->setCompact(true);
		diskChart_->setFixedHeight(54);
		diskChart_->setWindow(300000);
		dv->addWidget(diskChart_);
		auto *dn = new QLabel("Temperatura y salud que informan los propios discos a Windows. Los atributos SMART completos exigen "
				      "permisos de administrador y no se leen en esta fase.",
				      dp);
		dn->setObjectName("faint");
		dn->setWordWrap(true);
		dv->addWidget(dn);
		dv->addStretch();
		grid->add(dp, 2);

		// estado de los sensores
		auto *sp = new Panel(body, theme::accent);
		auto *sv = new QVBoxLayout(sp);
		sv->setContentsMargins(16, 14, 16, 12);
		sv->setSpacing(8);
		auto *st = new QHBoxLayout;
		st->addWidget(new SvgIcon("status", theme::accent, 20, sp));
		auto *stl = new QLabel("ESTADO DE LOS SENSORES", sp);
		stl->setObjectName("cardTitle");
		st->addWidget(stl);
		st->addStretch();
		sv->addLayout(st);
		auto *bb = new QHBoxLayout;
		bb->setSpacing(6);
		for (int i = 0; i < 5; i++) {
			auto *b = new Badge(sp);
			statusBadges_.append(b);
			bb->addWidget(b);
		}
		bb->addStretch();
		sv->addLayout(bb);
		statusText_ = new QLabel(sp);
		statusText_->setTextFormat(Qt::RichText);
		statusText_->setWordWrap(true);
		statusText_->setStyleSheet("background:transparent; line-height:140%;");
		sv->addWidget(statusText_);
		sv->addStretch();
		statusFoot_ = new QLabel(sp);
		statusFoot_->setObjectName("faint");
		statusFoot_->setWordWrap(true);
		sv->addWidget(statusFoot_);
		grid->add(sp, 4);
		v->addWidget(grid);

		dashChart_ = new ChartPanel(h, "Rendimiento en tiempo real", body);
		addCategories(dashChart_, true);
		v->addWidget(dashChart_);
		return page("dashboard", "Dashboard",
			    "Tu PC en tiempo real. Cada valor dice de dónde sale: pasa el ratón por encima para ver fuente, calidad, hora y "
			    "estado. Lo que el hardware o Windows no exponen aparece como NO DISPONIBLE, nunca como cero.",
			    body);
	}

	QWidget *buildGpu(const History *h)
	{
		auto *body = new QWidget(this);
		auto *v = new QVBoxLayout(body);
		v->setContentsMargins(0, 0, 0, 0);
		gpuHead_ = new QLabel(body);
		gpuHead_->setWordWrap(true);
		gpuHead_->setTextFormat(Qt::RichText);
		v->addWidget(gpuHead_);
		gpuChart_ = new ChartPanel(h, "GPU", body);
		gpuChart_->addCategory({"Uso", "gpu", "%", [this] { return gpuSeries("util"); }, "Utilización de la GPU (NVML).", true, 100});
		gpuChart_->addCategory({"Temperatura", "temp", "°C", [this] { return gpuSeries("temp"); }, "Sensor del núcleo de la GPU."});
		gpuChart_->addCategory({"Consumo", "power", "W", [this] { return gpuSeries("power"); }, "Consumo de la tarjeta."});
		gpuChart_->addCategory({"Frecuencias", "clock", "MHz",
					[this] {
						auto v = gpuSeries("core_mhz", " · núcleo");
						for (auto &x : gpuSeries("mem_mhz", " · memoria"))
							v.push_back({x.key, x.name, theme::clock});
						return v;
					},
					"Relojes actuales del núcleo y de la memoria."});
		gpuChart_->addCategory({"VRAM", "vram", "%", [this] { return gpuSeries("vram_pct"); }, "VRAM usada sobre el total.", true, 100});
		v->addWidget(gpuChart_);
		tGpu_ = table({"Lectura", "Valor", "Estado", "Calidad", "Fuente", "Hora"}, body);
		tGpu_->setMinimumHeight(420);
		v->addWidget(tGpu_);
		auto *l = new QLabel("<b>Capacidades reales de cada GPU en este equipo</b> — el control de ventiladores, frecuencias y potencia "
				     "llega en la Fase 3 y no se aplica sin tu autorización.",
				     body);
		l->setWordWrap(true);
		v->addWidget(l);
		tCaps_ = table({"GPU", "Capacidad", "Soporte"}, body);
		tCaps_->setMinimumHeight(300);
		v->addWidget(tCaps_);
		return page("gpu", "GPU Control", {}, body);
	}
	QWidget *buildCpu(const History *h)
	{
		auto *body = new QWidget(this);
		auto *v = new QVBoxLayout(body);
		v->setContentsMargins(0, 0, 0, 0);
		cpuHead_ = new QLabel(body);
		cpuHead_->setWordWrap(true);
		cpuHead_->setTextFormat(Qt::RichText);
		v->addWidget(cpuHead_);
		cpuChart_ = new ChartPanel(h, "Procesador", body);
		cpuChart_->addCategory({"Uso", "cpu", "%", [] { return std::vector<Series>{{"cpu:util", "CPU", theme::cpu}}; }, "% Processor Utility (PDH).", true, 100});
		cpuChart_->addCategory({"Frecuencia", "clock", "MHz", [] { return std::vector<Series>{{"cpu:mhz", "Frecuencia efectiva", theme::clock}}; },
					"Frecuencia efectiva media = nominal × % Processor Performance."});
		cpuChart_->addCategory({"Temperatura", "temp", "°C", [this] {
						return s_.cpu.temp.ok() ? std::vector<Series>{{"cpu:temp", "CPU", theme::temp}} : std::vector<Series>{};
					}, "Windows no expone la temperatura del procesador sin un controlador de núcleo (no autorizado): no hay nada que dibujar.",
					false});
		v->addWidget(cpuChart_);
		tCores_ = table({"Núcleo lógico", "Uso", "Frecuencia efectiva", "Estado"}, body);
		tCores_->setMinimumHeight(480);
		v->addWidget(tCores_);
		return page("cpu", "CPU Monitor", "Uso y frecuencia efectiva por núcleo (contadores de Windows).", body);
	}
	QWidget *buildRam(const History *h)
	{
		auto *body = new QWidget(this);
		auto *v = new QVBoxLayout(body);
		v->setContentsMargins(0, 0, 0, 0);
		ramHead_ = new QLabel(body);
		ramHead_->setWordWrap(true);
		ramHead_->setTextFormat(Qt::RichText);
		v->addWidget(ramHead_);
		ramChart_ = new ChartPanel(h, "Memoria", body);
		ramChart_->addCategory({"RAM y VRAM", "ram", "%",
					[this] {
						std::vector<Series> v{{"ram:pct", "RAM", theme::ram}};
						for (auto &x : gpuSeries("vram_pct", " · VRAM"))
							v.push_back({x.key, x.name, theme::vram});
						return v;
					},
					"Porcentaje en uso de la RAM del sistema y de la VRAM.", true, 100});
		v->addWidget(ramChart_);
		tRam_ = table({"Concepto", "MB"}, body);
		tRam_->setMinimumHeight(300);
		v->addWidget(tRam_);
		tRamProcs_ = table({"Aplicación", "PID", "Memoria privada (MB)", "Working set (MB)", "Categoría"}, body);
		tRamProcs_->setMinimumHeight(420);
		v->addWidget(tRamProcs_);
		return page("ram", "RAM Manager", "La memoria en caché no es memoria desperdiciada: Windows la libera al instante cuando un programa la necesita.", body);
	}
	QWidget *buildSensors()
	{
		auto *body = new QWidget(this);
		auto *v = new QVBoxLayout(body);
		v->setContentsMargins(0, 0, 0, 0);
		auto *dl = new QLabel("<b>Discos</b>", body);
		v->addWidget(dl);
		hwDisks_ = new DiskList(body);
		v->addWidget(hwDisks_);
		tSensors_ = table({"Componente", "Sensor", "Valor", "Estado", "Calidad", "Fuente", "Hora", "Nota"}, body);
		tSensors_->setMinimumHeight(700);
		v->addWidget(tSensors_);
		return page("sensors", "Hardware Monitor",
			    "Todos los sensores con valor, unidad, fuente, hora, estado y calidad. Estados: REAL (lectura correcta), NO DISPONIBLE "
			    "(el hardware o la API no lo dan), NO SOPORTADO (el adaptador no lo implementa), ERROR (la lectura falló) y OBSOLETO "
			    "(la última lectura superó su tiempo de validez).",
			    body);
	}
	QWidget *buildTemps(const History *h)
	{
		auto *body = new QWidget(this);
		auto *v = new QVBoxLayout(body);
		v->setContentsMargins(0, 0, 0, 0);
		tempChart_ = new ChartPanel(h, "Temperaturas", body);
		tempChart_->addCategory({"Todas", "temp", "°C",
					 [this] {
						 std::vector<Series> v;
						 if (s_.cpu.temp.ok())
							 v.push_back({"cpu:temp", "CPU", theme::cpu});
						 for (auto &x : gpuSeries("temp"))
							 v.push_back({x.key, x.name, theme::temp});
						 int i = 0;
						 for (auto &d : s_.disks)
							 v.push_back({key_disk(d, "temp"), "Disco " + qs(d.model), theme::series(i++ ? 6 : 0)});
						 return v;
					 },
					 "Solo sensores con lectura real. Las zonas térmicas ACPI de la placa no se dibujan: no son la temperatura de ningún componente."});
		v->addWidget(tempChart_);
		tTemps_ = table({"Sensor", "Valor", "Umbral de aviso / ralentización", "Umbral crítico / apagado", "Estado", "Fuente"}, body);
		tTemps_->setMinimumHeight(320);
		v->addWidget(tTemps_);
		return page("temp", "Temperaturas", "Los umbrales vienen de cada fabricante, no de un límite universal.", body);
	}
	QWidget *buildFans(const History *h)
	{
		(void)h;
		auto *body = new QWidget(this);
		auto *v = new QVBoxLayout(body);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(14);
		auto *legend = new Panel(body);
		auto *lh = new QHBoxLayout(legend);
		lh->setContentsMargins(16, 10, 16, 10);
		lh->setSpacing(10);
		auto add_b = [&](const QString &t, QColor c, const QString &d) {
			auto *b = new Badge(legend);
			b->set(t, c);
			lh->addWidget(b);
			auto *l = new QLabel(d, legend);
			l->setObjectName("dim");
			lh->addWidget(l);
			lh->addSpacing(8);
		};
		add_b("LECTURA REAL", theme::sReal, "RPM o % leídos del hardware");
		add_b("CONTROL DISPONIBLE", theme::accent, "se puede cambiar la velocidad (ninguno en esta fase)");
		add_b("NO SOPORTADO", theme::sUnsupported, "ni lectura ni control posibles");
		lh->addStretch();
		v->addWidget(legend);
		fanBox_ = new QWidget(body);
		auto *fv = new QVBoxLayout(fanBox_);
		fv->setContentsMargins(0, 0, 0, 0);
		fanGrid_ = new CardGrid(320, fanBox_);
		fv->addWidget(fanGrid_);
		v->addWidget(fanBox_);
		v->addStretch();
		return page("fan", "Ventiladores",
			    "Solo visualización: esta fase no permite cambiar velocidades ni curvas. No se muestran ventiladores que no se "
			    "puedan leer; cada categoría sin lectura explica por qué.",
			    body);
	}
	QWidget *buildFps()
	{
		auto *body = new QWidget(this);
		auto *g = new CardGrid(300, body);
		auto *a = new InfoTile("fps", "FPS", body);
		a->set(Status::Unsupported, "PresentMon (Intel, licencia MIT) se integra en la Fase 6. Hasta entonces no hay FPS que mostrar y no se dibuja ningún valor.");
		auto *b = new InfoTile("frametime", "Frame time (tiempo de fotograma)", body);
		b->set(Status::Unsupported, "Llegará con PresentMon: tiempos de fotograma de CPU y GPU, 1 % y 0,1 % bajos, sin inyectar código en los juegos.");
		g->add(a);
		g->add(b);
		return page("fps", "FPS Monitor", {}, g);
	}
	QWidget *buildProcs()
	{
		auto *body = new QWidget(this);
		auto *v = new QVBoxLayout(body);
		v->setContentsMargins(0, 0, 0, 0);
		v->addWidget(new QLabel("<b>Más CPU</b>", body));
		tProcCpu_ = table({"Proceso", "PID", "CPU", "Memoria privada (MB)", "Lectura", "Escritura", "Categoría", "Protegido"}, body);
		tProcCpu_->setMinimumHeight(420);
		v->addWidget(tProcCpu_);
		v->addWidget(new QLabel("<b>Más memoria</b>", body));
		tProcMem_ = table({"Proceso", "PID", "Memoria privada (MB)", "CPU", "Categoría", "Protegido"}, body);
		tProcMem_->setMinimumHeight(420);
		v->addWidget(tProcMem_);
		return page("process", "Procesos", "Solo lectura en esta fase. Cerrar o suspender llega en la Fase 5, con protección de procesos esenciales y tu autorización.", body);
	}
	QWidget *buildHistory(const History *h)
	{
		auto *body = new QWidget(this);
		auto *v = new QVBoxLayout(body);
		v->setContentsMargins(0, 0, 0, 0);
		histChart_ = new ChartPanel(h, "Históricos de esta sesión", body);
		addCategories(histChart_, true);
		histChart_->setWindow(3600000);
		histChart_->setMinimumHeight(480);
		v->addWidget(histChart_);
		auto *n = new InfoTile("history", "Sesiones guardadas, comparación y CSV — Fase 6", body);
		n->set(Status::Unsupported, "Los históricos se guardan en memoria mientras la app está abierta (hasta 1 hora). Guardar sesiones, "
					    "compararlas y exportarlas a CSV llega en la Fase 6.",
		       "PENDIENTE");
		v->addWidget(n);
		v->addStretch();
		return page("history", "Historial", "Ventanas de 1 minuto, 5 minutos, 15 minutos y 1 hora. En las ventanas largas cada columna muestra mínimo, máximo y media.", body);
	}
	QWidget *buildSettings()
	{
		auto *body = new QWidget(this);
		auto *v = new QVBoxLayout(body);
		v->setContentsMargins(0, 0, 0, 0);
		setInfo_ = new QLabel(body);
		setInfo_->setWordWrap(true);
		setInfo_->setTextFormat(Qt::RichText);
		setInfo_->setTextInteractionFlags(Qt::TextSelectableByMouse);
		v->addWidget(setInfo_);
		tAdapters_ = table({"Adaptador", "Disponible", "Estado"}, body);
		tAdapters_->setMinimumHeight(240);
		v->addWidget(tAdapters_);
		v->addStretch();
		return page("settings", "Configuración", "Adaptadores de hardware, registro y consumo del propio booster.", body);
	}

	// ---------------------------------------------------------------- ciclo
	void tick()
	{
		// latido del hilo gráfico: cuánto se retrasó este temporizador de 250 ms
		const qint64 el = beat_.restart();
		const int late = (int)std::max<qint64>(0, el - 250);
		const uint64_t now = now_ms();
		lag_.push_back({now, late});
		while (!lag_.empty() && lag_.front().first + 60000 < now)
			lag_.pop_front();
		lag_max_ = 0;
		for (auto &l : lag_)
			lag_max_ = std::max(lag_max_, l.second);
		const bool fresh = sampler_.get(s_, ad_, seq_);
		if (fresh)
			have_ = true;
		if (have_ && (fresh || now - last_render_ >= 1000))
			render(fresh);
	}

	const GpuInfo *mainGpu() const
	{
		for (auto &g : s_.gpus)
			if (g.adapter.find("NVML") != std::string::npos)
				return &g;
		return s_.gpus.empty() ? nullptr : &s_.gpus.front();
	}

	static Row row(const QString &label, const Reading &r, int dec, uint64_t now)
	{
		const Reading e = effective(r, now);
		return {label, fmt(e, dec), tip(r, now), e.status};
	}

	void render(bool)
	{
		if (!have_)
			return;
		const uint64_t now = now_ms();
		last_render_ = now;
		const Snapshot &s = s_;
		const GpuInfo *g0 = mainGpu();
		const int page_idx = stack_->currentIndex();

		// ---- tarjetas
		cCpu_->setMain(s.cpu.util, 0, now, "%");
		{
			const Reading u = effective(s.cpu.util, now);
			cCpu_->setRing(u.ok() ? u.value / 100 : NAN, u.ok() ? num(u.value, 0) + "%" : QString());
		}
		cCpu_->setRows({row("Frecuencia", s.cpu.effective_mhz, 0, now), row("Temperatura", s.cpu.temp, 0, now),
				{"Núcleos", QString("%1 / %2 hilos").arg(s.cpu.cores).arg(s.cpu.threads), qs(s.cpu.brand), Status::Real}});
		cCpu_->setFooter(qs(s.cpu.brand));
		if (g0) {
			cGpu_->setMain(g0->util, 0, now, "%");
			const Reading u = effective(g0->util, now);
			cGpu_->setRing(u.ok() ? u.value / 100 : NAN, u.ok() ? num(u.value, 0) + "%" : QString());
			cGpu_->setRows({row("Temperatura", g0->temp, 0, now), row("Núcleo", g0->core_mhz, 0, now), row("Memoria", g0->mem_mhz, 0, now),
					row("Estado", g0->perf_state, 0, now)});
			cGpu_->setFooter(qs(g0->name) + " · " + qs(g0->adapter));
			cGpu_->chart()->setSeries({{key_gpu(*g0, "util"), "GPU", theme::gpu}}, "%", 0, 100);

			const Reading vu = effective(g0->vram_used_mb, now);
			if (vu.ok() && g0->vram_total_mb) {
				cVram_->setMainText(num(vu.value / 1024.0, 1), QString("GB de %1 GB").arg(num(g0->vram_total_mb / 1024.0, 0)), Status::Real,
						    tip(g0->vram_used_mb, now));
				cVram_->setRing(vu.value / g0->vram_total_mb, num(100.0 * vu.value / g0->vram_total_mb, 0) + "%");
			} else {
				cVram_->setMain(g0->vram_used_mb, 0, now);
				cVram_->setRing(NAN);
			}
			cVram_->setRows({row("Usada", g0->vram_used_mb, 0, now),
					 {"Total", g0->vram_total_mb ? num((double)g0->vram_total_mb, 0) + " MB" : QString("NO DISPONIBLE"), qs(g0->vram_used_mb.source),
					  g0->vram_total_mb ? Status::Real : Status::Unavailable}});
			cVram_->chart()->setSeries({{key_gpu(*g0, "vram_pct"), "VRAM", theme::vram}}, "%", 0, 100);

			cGtemp_->setMain(g0->temp, 0, now);
			const Reading t = effective(g0->temp, now), sl = effective(g0->slowdown_temp, now);
			cGtemp_->setRing(t.ok() && sl.ok() ? t.value / sl.value : NAN, t.ok() ? num(t.value, 0) + "°" : QString());
			cGtemp_->setRows({row("Ralentiza a", g0->slowdown_temp, 0, now), row("Apagado a", g0->shutdown_temp, 0, now),
					  {"Limitación", !g0->throttle_known ? QString("NO DISPONIBLE") : g0->throttle.empty() ? QString("ninguna") : qs(g0->throttle.front()),
					   "Motivos de limitación de frecuencia que informa el controlador (NVML)", g0->throttle_known ? Status::Real : Status::Unavailable}});
			cGtemp_->chart()->setSeries({{key_gpu(*g0, "temp"), "GPU", theme::temp}}, "°C");

			cPower_->setMain(g0->power_w, 1, now);
			const Reading p = effective(g0->power_w, now), pl = effective(g0->power_limit_w, now);
			cPower_->setRing(p.ok() && pl.ok() && pl.value > 0 ? p.value / pl.value : NAN, p.ok() && pl.ok() ? num(100 * p.value / pl.value, 0) + "%" : QString());
			cPower_->setRows({row("Límite", g0->power_limit_w, 0, now), row("De fábrica", g0->power_limit_default_w, 0, now),
					  row("CPU", s.cpu.power_w, 0, now)});
			cPower_->chart()->setSeries({{key_gpu(*g0, "power"), "GPU", theme::power}}, "W");

			// ventiladores de la GPU principal
			QList<Row> fr;
			std::vector<Series> fs;
			QStringList rpms;
			double pct_sum = 0;
			int pct_n = 0;
			Status best = Status::Unavailable;
			int i = 0;
			for (auto &f : s.fans) {
				if (f.location != FanLocation::Gpu || f.device_id != g0->id)
					continue;
				const Reading r = effective(f.rpm, now), pc = effective(f.pct, now);
				if (r.ok()) {
					rpms << num(r.value, 0);
					best = Status::Real;
				} else if (best != Status::Real)
					best = r.status;
				if (pc.ok()) {
					pct_sum += pc.value;
					pct_n++;
				}
				fr.append({qs(f.name), fmt(r, 0) + (pc.ok() ? " · " + num(pc.value, 0) + " %" : QString()), tip(f.rpm, now), r.status});
				fs.push_back({key_fan(f, "rpm"), qs(f.name), theme::series(3 + i++)});
			}
			if (!rpms.isEmpty())
				cFans_->setMainText(rpms.join(" · "), "RPM", Status::Real, "RPM reales de cada ventilador (NVML)");
			else
				cFans_->setMainText(QString::fromUtf8(status_label(best)), {}, best, "La GPU no informa sus ventiladores");
			cFans_->setRing(pct_n ? pct_sum / pct_n / 100 : NAN, pct_n ? num(pct_sum / pct_n, 0) + "%" : QString());
			cFans_->setRows(fr);
			cFans_->chart()->setSeries(fs, "RPM");
			cFans_->setFooter("Solo lectura · el control no está habilitado en esta fase");
		} else {
			for (auto *c : {cGpu_, cVram_, cGtemp_, cPower_, cFans_}) {
				c->setMainText("SIN GPU", {}, Status::Unavailable, "No se detectó ninguna GPU");
				c->setRing(NAN);
				c->setRows({});
			}
		}
		cRam_->setMainText(num(s.mem.used_mb / 1024.0, 1), QString("GB de %1 GB").arg(num(s.mem.total_mb / 1024.0, 0)),
				   s.mem.total_mb ? Status::Real : Status::Error, "Fuente: GlobalMemoryStatusEx / rendimiento de Windows");
		cRam_->setRing(s.mem.total_mb ? (double)s.mem.used_mb / s.mem.total_mb : NAN, QString("%1%").arg(s.mem.load_pct));
		cRam_->setRows({{"Disponible", num(s.mem.available_mb / 1024.0, 1) + " GB", "Memoria que un programa puede usar ya", Status::Real},
				{"En caché", num(s.mem.cache_mb / 1024.0, 1) + " GB", "Caché del sistema (se libera sola)", Status::Real},
				{"Comprometida", QString("%1 / %2 GB").arg(num(s.mem.commit_mb / 1024.0, 1), num(s.mem.commit_limit_mb / 1024.0, 0)),
				 "Memoria comprometida / límite (RAM + archivo de paginación)", Status::Real}});
		for (auto *c : {cCpu_, cGpu_, cVram_, cRam_, cGtemp_, cPower_, cFans_})
			c->chart()->refresh(now);

		// discos
		disks_->set(s.disks, now);
		diskBadge_->set(QString("%1 DISCO%2").arg(s.disks.size()).arg(s.disks.size() == 1 ? "" : "S"), theme::disk);
		{
			std::vector<Series> ds;
			int i = 0;
			for (auto &d : s.disks)
				ds.push_back({key_disk(d, "temp"), qs(d.model), theme::series(i++ ? 6 : 0)});
			bool same = ds.size() == diskChart_->series().size();
			for (size_t k = 0; same && k < ds.size(); k++)
				same = ds[k].key == diskChart_->series()[k].key;
			if (!same)
				diskChart_->setSeries(ds, "°C");
			diskChart_->refresh(now);
		}

		// estado de los sensores
		{
			auto all = all_readings(s);
			int cnt[5] = {0, 0, 0, 0, 0};
			for (auto &n : all)
				cnt[(int)effective(*n.r, now).status]++;
			const Status order[5] = {Status::Real, Status::Unavailable, Status::Unsupported, Status::Error, Status::Stale};
			for (int i = 0; i < 5; i++)
				statusBadges_[i]->set(QString("%1 %2").arg(cnt[(int)order[i]]).arg(status_label(order[i])), theme::state(order[i]));
			QString html;
			auto line = [&](const QString &icon_color, const QString &what, const QString &state) {
				html += QString("<div><span style='color:%1'>●</span> <b>%2</b> <span style='color:#8b93a7'>— %3</span></div>")
						.arg(icon_color, what, state);
			};
			line(theme::state(effective(s.cpu.util, now).status).name(), "Procesador (PDH)",
			     "uso y frecuencia reales · temperatura y consumo NO DISPONIBLES (requieren controlador de núcleo)");
			for (auto &a : ad_)
				if (a.available || a.name.find("Generic") == std::string::npos)
					line(a.available ? theme::sReal.name() : theme::sUnsupported.name(), qs(a.name).toHtmlEscaped(), qs(a.status).toHtmlEscaped());
			int dt = 0;
			for (auto &d : s.disks)
				dt += effective(d.temp, now).ok();
			line(s.disks.empty() ? theme::sUnavail.name() : theme::sReal.name(), "Discos",
			     QString("%1 detectados · %2 con temperatura real · SMART completo NO DISPONIBLE (requiere administrador)")
				     .arg(s.disks.size())
				     .arg(dt));
			line(theme::sUnavail.name(), "Ventiladores de la placa base",
			     "NO DISPONIBLE: los mide el chip Super I/O; leerlo exige un controlador de núcleo (no autorizado)");
			line(theme::sUnsupported.name(), "FPS y frame time", "NO SOPORTADO todavía: PresentMon llega en la Fase 6");
			for (auto &w : s.warnings)
				html += "<div style='color:#f87171'>ERROR: " + qs(w).toHtmlEscaped() + "</div>";
			statusText_->setText(html);
			statusFoot_->setText(QString("Última muestra %1 · el booster usa %2 % de CPU y %3 MB · retraso máx. de la interfaz %4 ms (1 min)")
						     .arg(clockText(s.t_ms), num(s.booster_cpu_pct, 2))
						     .arg(s.booster_mem_mb)
						     .arg(lag_max_));
		}

		// gráficas (solo la visible pide datos; refresh() lo comprueba)
		for (auto *c : {dashChart_, histChart_, tempChart_, cpuChart_, ramChart_, gpuChart_})
			c->refresh(now);

		// ---- páginas con tablas: solo la visible (no hay trabajo para lo que no se ve)
		const QString pg = nav_->item(page_idx) ? nav_->item(page_idx)->text() : QString();
		if (pg == "CPU Monitor")
			renderCpu(now);
		else if (pg == "GPU Control")
			renderGpu(now);
		else if (pg == "RAM Manager")
			renderRam();
		else if (pg == "Hardware Monitor")
			renderSensors(now);
		else if (pg == "Temperaturas")
			renderTemps(now);
		else if (pg == "Ventiladores")
			renderFans(now);
		else if (pg == "Procesos")
			renderProcs();
		else if (pg == "Configuración")
			renderSettings();
	}

	void renderCpu(uint64_t now)
	{
		const auto &s = s_;
		cpuHead_->setText(QString("<b>%1</b> (%2) · %3 núcleos / %4 hilos · frecuencia nominal %5 MHz<br>Uso %6 · frecuencia efectiva %7 · "
					  "límite de rendimiento %8<br><span style='color:#7c869b'>Temperatura y consumo: NO DISPONIBLE — %9</span>")
					  .arg(qs(s.cpu.brand), qs(s.cpu.vendor))
					  .arg(s.cpu.cores)
					  .arg(s.cpu.threads)
					  .arg(s.cpu.nominal_mhz)
					  .arg(fmt(effective(s.cpu.util, now), 1), fmt(effective(s.cpu.effective_mhz, now)), fmt(effective(s.cpu.perf_limit_pct, now)),
					       qs(s.cpu.temp.note).toHtmlEscaped()));
		for (size_t i = 0; i < s.cpu.per_core.size(); i++) {
			const Reading u = effective(s.cpu.per_core[i].util, now);
			set_row(tCores_, (int)i, {QString::number(i), fmt(u, 0), fmt(effective(s.cpu.per_core[i].mhz, now)), status_label(u.status)},
				tip(s.cpu.per_core[i].util, now), 3, u.status);
		}
		tCores_->setRowCount((int)s.cpu.per_core.size());
	}
	void renderGpu(uint64_t now)
	{
		const GpuInfo *g0 = mainGpu();
		if (!g0) {
			gpuHead_->setText("<span style='color:#7c869b'>No se detectó ninguna GPU.</span>");
			tGpu_->setRowCount(0);
			return;
		}
		gpuHead_->setText(QString("<b>%1</b> · %2%3 · VRAM %4 MB · controlador %5<br><span style='color:#8b93a7'>%6 · id %7</span>")
					  .arg(qs(g0->name), qs(g0->vendor), g0->architecture.empty() ? QString() : " " + qs(g0->architecture))
					  .arg(g0->vram_total_mb)
					  .arg(g0->driver.empty() ? "—" : qs(g0->driver), qs(g0->adapter), qs(g0->id)));
		struct R {
			const char *n;
			const Reading *r;
			int dec;
		} rows[] = {{"Temperatura del núcleo", &g0->temp, 0}, {"Temperatura de memoria", &g0->temp_mem, 0}, {"Temperatura hotspot", &g0->temp_hotspot, 0},
			    {"Uso", &g0->util, 0}, {"Frecuencia del núcleo", &g0->core_mhz, 0}, {"Frecuencia de memoria", &g0->mem_mhz, 0},
			    {"VRAM usada", &g0->vram_used_mb, 0}, {"Consumo", &g0->power_w, 1}, {"Límite de potencia", &g0->power_limit_w, 0},
			    {"Límite de fábrica", &g0->power_limit_default_w, 0}, {"Estado de rendimiento", &g0->perf_state, 0},
			    {"Umbral de ralentización", &g0->slowdown_temp, 0}, {"Umbral de apagado", &g0->shutdown_temp, 0}};
		int r = 0;
		for (auto &x : rows) {
			const Reading e = effective(*x.r, now);
			set_row(tGpu_, r++, {x.n, fmt(e, x.dec), status_label(e.status), e.ok() ? quality_name(e.quality) : "—", qs(e.source), clockText(e.t_ms)},
				tip(*x.r, now), 2, e.status);
		}
		for (auto &f : s_.fans)
			if (f.device_id == g0->id) {
				const Reading e = effective(f.rpm, now), p = effective(f.pct, now);
				set_row(tGpu_, r++, {qs(f.name) + " (RPM)", fmt(e, 0), status_label(e.status), e.ok() ? quality_name(e.quality) : "—", qs(e.source), clockText(e.t_ms)},
					tip(f.rpm, now), 2, e.status);
				set_row(tGpu_, r++, {qs(f.name) + " (%)", fmt(p, 0), status_label(p.status), p.ok() ? quality_name(p.quality) : "—", qs(p.source), clockText(p.t_ms)},
					tip(f.pct, now), 2, p.status);
			}
		set_row(tGpu_, r++, {"Limitaciones activas", !g0->throttle_known ? "—" : g0->throttle.empty() ? "ninguna" : qs(g0->throttle.front()),
				     g0->throttle_known ? "REAL" : "NO DISPONIBLE", "", g0->throttle_known ? "NVML" : "", ""},
			{}, 2, g0->throttle_known ? Status::Real : Status::Unavailable);
		tGpu_->setRowCount(r);
		int cr = 0;
		for (auto &g : s_.gpus)
			for (auto &c : g.caps)
				set_row(tCaps_, cr++, {qs(g.name), cap_name(c.first), support_name(c.second)});
		tCaps_->setRowCount(cr);
	}
	void renderRam()
	{
		const auto &s = s_;
		ramHead_->setText(QString("<b>%1 %</b> en uso · %2 MB de %3 MB · disponibles %4 MB").arg(s.mem.load_pct).arg(s.mem.used_mb).arg(s.mem.total_mb).arg(s.mem.available_mb));
		QList<QPair<QString, uint64_t>> rr = {{"RAM física total", s.mem.total_mb}, {"En uso", s.mem.used_mb}, {"Disponible", s.mem.available_mb},
						      {"Caché del sistema", s.mem.cache_mb}, {"Comprometida", s.mem.commit_mb},
						      {"Límite de memoria comprometida", s.mem.commit_limit_mb}, {"Bloque paginado del kernel", s.mem.paged_pool_mb},
						      {"Bloque no paginado del kernel", s.mem.nonpaged_pool_mb}};
		for (int i = 0; i < rr.size(); i++)
			set_row(tRam_, i, {rr[i].first, QString::number((qulonglong)rr[i].second)});
		for (size_t i = 0; i < s.top_mem.size(); i++) {
			auto &p = s.top_mem[i];
			set_row(tRamProcs_, (int)i, {qs(p.name), QString::number(p.pid), QString::number((qulonglong)p.private_mb), QString::number((qulonglong)p.working_mb), qs(p.category)}, qs(p.path));
		}
		tRamProcs_->setRowCount((int)s.top_mem.size());
	}
	void renderSensors(uint64_t now)
	{
		hwDisks_->set(s_.disks, now);
		int r = 0;
		for (auto &n : all_readings(s_)) {
			const Reading e = effective(*n.r, now);
			QString val = fmt(e, n.dec);
			if (n.name == "Salud (Windows)" && e.ok())
				for (auto &d : s_.disks)
					if (&d.health == n.r)
						val = qs(d.health_text);
			set_row(tSensors_, r++,
				{n.comp, n.name, val, status_label(e.status), e.ok() || e.status == Status::Stale ? quality_name(e.quality) : "—", qs(e.source),
				 clockText(e.t_ms), qs(e.note)},
				tip(*n.r, now), 3, e.status);
		}
		for (auto &c : s_.fan_categories)
			set_row(tSensors_, r++, {fan_location_name(c.location), "RPM / %", status_label(c.status), status_label(c.status), "—", "—", "—", qs(c.why)}, qs(c.why), 3, c.status);
		set_row(tSensors_, r++, {"Placa base", "Voltajes", "NO DISPONIBLE", "NO DISPONIBLE", "—", "—", "—",
					 "Los voltajes los mide el chip Super I/O de la placa: requieren controlador de núcleo (no autorizado)"},
			{}, 3, Status::Unavailable);
		set_row(tSensors_, r++, {"Juego en curso", "FPS / frame time", "NO SOPORTADO", "NO SOPORTADO", "—", "—", "—", "PresentMon se integra en la Fase 6"}, {}, 3,
			Status::Unsupported);
		tSensors_->setRowCount(r);
	}
	void renderTemps(uint64_t now)
	{
		int tr = 0;
		auto state = [](const Reading &t, const Reading &warn) {
			if (!t.ok())
				return QString::fromUtf8(status_label(t.status));
			if (!warn.ok())
				return QString("sin umbral del fabricante");
			if (t.value >= warn.value)
				return QString("crítica");
			if (t.value >= warn.value - 10)
				return QString("elevada");
			return QString("normal");
		};
		for (auto &g : s_.gpus) {
			const Reading t = effective(g.temp, now);
			set_row(tTemps_, tr++, {"GPU " + qs(g.name), fmt(t), fmt(effective(g.slowdown_temp, now)), fmt(effective(g.shutdown_temp, now)), state(t, g.slowdown_temp), qs(t.source)},
				tip(g.temp, now), 4, t.status);
		}
		for (auto &d : s_.disks) {
			const Reading t = effective(d.temp, now);
			set_row(tTemps_, tr++, {"Disco " + qs(d.model), fmt(t), fmt(effective(d.temp_warning, now)), fmt(effective(d.temp_critical, now)), state(t, d.temp_warning), qs(t.source)},
				tip(d.temp, now), 4, t.status);
		}
		{
			const Reading t = effective(s_.cpu.temp, now);
			set_row(tTemps_, tr++, {"CPU " + qs(s_.cpu.brand), fmt(t), "—", "—", status_label(t.status), "—"}, tip(s_.cpu.temp, now), 4, t.status);
		}
		for (auto &z : s_.cpu.thermal_zones) {
			const Reading t = effective(z, now);
			set_row(tTemps_, tr++, {"Zona térmica ACPI (placa)", fmt(t, 1), "—", "—", "no es la temperatura de un componente", "ACPI"}, tip(z, now), 4, t.status);
		}
		tTemps_->setRowCount(tr);
	}
	void renderFans(uint64_t now)
	{
		// mosaicos: uno por ventilador con lectura + uno por categoría sin lectura
		int nf = 0;
		for (auto &f : s_.fans) {
			(void)f;
			nf++;
		}
		const int ni = (int)s_.fan_categories.size();
		if (fanTiles_.size() != nf || fanInfo_.size() != ni) {
			delete fanGrid_;
			fanTiles_.clear();
			fanInfo_.clear();
			fanGrid_ = new CardGrid(320, fanBox_);
			fanBox_->layout()->addWidget(fanGrid_);
			for (int i = 0; i < nf; i++) {
				auto *t = new FanTile(sampler_.history());
				fanTiles_.append(t);
				fanGrid_->add(t);
			}
			for (auto &c : s_.fan_categories) {
				auto *t = new InfoTile(c.location == FanLocation::Cpu ? "cpu" : c.location == FanLocation::Gpu ? "gpu" : "fan",
						       QString::fromUtf8(fan_location_name(c.location)));
				fanInfo_.append(t);
				fanGrid_->add(t);
			}
		}
		for (int i = 0; i < nf; i++) {
			auto &f = s_.fans[i];
			QString dev = qs(f.device_id);
			for (auto &g : s_.gpus)
				if (g.id == f.device_id)
					dev = qs(g.name) + " · " + QString::fromUtf8(fan_location_name(f.location));
			fanTiles_[i]->set(f, dev, now);
		}
		for (int i = 0; i < ni; i++)
			fanInfo_[i]->set(s_.fan_categories[i].status, qs(s_.fan_categories[i].why) + "\n\nControl: NO SOPORTADO en esta fase.");
	}
	void renderProcs()
	{
		auto rate = [](uint64_t b) { return b ? bytesRate((double)b) : QString("—"); };
		for (size_t i = 0; i < s_.top_cpu.size(); i++) {
			auto &p = s_.top_cpu[i];
			set_row(tProcCpu_, (int)i, {qs(p.name), QString::number(p.pid), num(p.cpu_pct, 1) + " %", QString::number((qulonglong)p.private_mb), rate(p.io_read_bps),
						    rate(p.io_write_bps), qs(p.category), p.protected_proc ? "sí" : ""}, qs(p.path));
		}
		tProcCpu_->setRowCount((int)s_.top_cpu.size());
		for (size_t i = 0; i < s_.top_mem.size(); i++) {
			auto &p = s_.top_mem[i];
			set_row(tProcMem_, (int)i, {qs(p.name), QString::number(p.pid), QString::number((qulonglong)p.private_mb), num(p.cpu_pct, 1) + " %", qs(p.category),
						    p.protected_proc ? "sí" : ""}, qs(p.path));
		}
		tProcMem_->setRowCount((int)s_.top_mem.size());
	}
	void renderSettings()
	{
		setInfo_->setText(QString("Versión %1 · solo lectura<br>Registro: <code>%2</code><br>Consumo del booster: %3 % CPU · %4 MB · muestreo cada 1 s en un "
					  "hilo propio · retraso máximo de la interfaz en el último minuto: %5 ms")
					  .arg(kVersion)
					  .arg(qs(log_dir()).toHtmlEscaped())
					  .arg(num(s_.booster_cpu_pct, 2))
					  .arg(s_.booster_mem_mb)
					  .arg(lag_max_));
		for (size_t i = 0; i < ad_.size(); i++)
			set_row(tAdapters_, (int)i, {qs(ad_[i].name), ad_[i].available ? "sí" : "no", qs(ad_[i].status)});
		tAdapters_->setRowCount((int)ad_.size());
	}
};

int main(int argc, char **argv)
{
	QApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
	QApplication app(argc, argv);
	app.setApplicationName("AI Game Booster");
	app.setStyleSheet(theme::styleSheet());
	app.setWindowIcon(icons::icon("booster", theme::accent, theme::accent, 32));
	log_line("INFO", std::string("AI Game Booster ") + kVersion + " iniciado (solo lectura)");
	Main w;
	w.show();
	// --capturas <carpeta>: guarda una imagen de cada sección principal (validación) y cierra. Solo escribe esos PNG.
	const QStringList args = app.arguments();
	const int ci = args.indexOf("--capturas");
	if (ci >= 0 && ci + 1 < args.size()) {
		const QString dir = args[ci + 1];
		const QList<int> pages = {0, 8, 7, 6, 3, 16, 4};
		auto *step = new int(0);
		auto *t = new QTimer(&w);
		QObject::connect(t, &QTimer::timeout, &w, [&w, dir, pages, step, t] {
			// cada sección: se muestra, se espera 6 s (gráficas con datos y animaciones terminadas) y se captura
			const int k = *step / 2;
			if (k >= pages.size()) {
				t->stop();
				QApplication::quit();
				return;
			}
			auto *nav = w.findChild<QListWidget *>("nav");
			if (*step % 2 == 0)
				nav->setCurrentRow(pages[k]);
			else
				w.grab().save(QString("%1/%2-%3.png").arg(dir).arg(k + 1, 2, 10, QChar('0')).arg(nav->item(pages[k])->text().replace(' ', '_')));
			(*step)++;
		});
		QTimer::singleShot(20000, &w, [t] { t->start(3000); }); // 20 s de datos antes de la primera
	}
	int r = app.exec();
	log_line("INFO", "AI Game Booster cerrado");
	return r;
}
