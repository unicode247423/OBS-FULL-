// AI Game Booster — vistas de monitorización reutilizables. Copyright (C) 2026 Nathanael Diaz. Todos los derechos reservados.
#include "monitor_views.h"
#include "icons.h"
#include "theme.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTableWidget>
#include <QToolTip>
#include <QVBoxLayout>

#include <algorithm>
#include <chrono>
#include <cmath>

using namespace agb;

namespace ui {

// =================================================================== Sampler
Sampler::Sampler(int period_ms)
{
	th_ = std::thread([this, period_ms] {
		Telemetry tel; // se crea y se destruye en este hilo (COM, PDH, NVML)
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
			for (int i = 0; i < period_ms / 100 && !stop_; i++)
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
	});
}
Sampler::~Sampler() { stop(); }
void Sampler::stop()
{
	stop_ = true;
	if (th_.joinable())
		th_.join();
}
bool Sampler::get(Snapshot &s, std::vector<AdapterStatus> &a, uint64_t &seq)
{
	std::lock_guard<std::mutex> lk(mx_);
	if (seq_ == seq)
		return false;
	seq = seq_;
	s = last_;
	a = adapters_;
	return true;
}

// =================================================================== utilidades
QTableWidget *make_table(const QStringList &headers, QWidget *p)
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

void set_row(QTableWidget *t, int r, const QStringList &cells, const QString &tooltip, int status_col, Status st)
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

std::vector<NamedReading> all_readings(const Snapshot &s)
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

const GpuInfo *main_gpu(const Snapshot &s)
{
	for (auto &g : s.gpus)
		if (g.adapter.find("NVML") != std::string::npos)
			return &g;
	return s.gpus.empty() ? nullptr : &s.gpus.front();
}

std::vector<Series> gpu_series(const Snapshot &s, const char *what, const QString &suffix)
{
	std::vector<Series> v;
	int i = 0;
	for (auto &g : s.gpus)
		v.push_back({key_gpu(g, what), "GPU " + qs(g.name) + suffix, i++ ? theme::series(i + 3) : theme::gpu});
	return v;
}

void add_standard_categories(ChartPanel *c, SnapFn snap)
{
	c->addCategory({"Temperatura", "temp", "°C",
			[snap] {
				const Snapshot &s = snap();
				std::vector<Series> v;
				if (s.cpu.temp.ok())
					v.push_back({"cpu:temp", "CPU", theme::cpu});
				for (auto &x : gpu_series(s, "temp"))
					v.push_back(x);
				int i = 0;
				for (auto &d : s.disks)
					v.push_back({key_disk(d, "temp"), "Disco " + qs(d.model), theme::series(2 + i++)});
				return v;
			},
			"La temperatura del procesador no se dibuja: Windows no la expone sin un controlador de núcleo (no autorizado). "
			"No se rellena con ceros ni se estima."});
	c->addCategory({"CPU y GPU", "cpu", "%",
			[snap] {
				std::vector<Series> v{{"cpu:util", "CPU", theme::cpu}};
				for (auto &x : gpu_series(snap(), "util"))
					v.push_back(x);
				return v;
			},
			"Uso total del procesador (PDH, como el Administrador de tareas) y de la GPU (NVML).", true, 100});
	c->addCategory({"RAM y VRAM", "ram", "%",
			[snap] {
				std::vector<Series> v{{"ram:pct", "RAM", theme::ram}};
				for (auto &x : gpu_series(snap(), "vram_pct", " · VRAM"))
					v.push_back({x.key, x.name, theme::vram});
				return v;
			},
			"Porcentaje de la memoria total en uso.", true, 100});
	c->addCategory({"Consumo", "power", "W",
			[snap] {
				std::vector<Series> v;
				for (auto &x : gpu_series(snap(), "power"))
					v.push_back({x.key, x.name, theme::power});
				return v;
			},
			"Consumo eléctrico de la tarjeta gráfica (NVML). El consumo del procesador no está disponible sin controlador de núcleo."});
	c->addCategory({"Frecuencias", "clock", "MHz",
			[snap] {
				std::vector<Series> v{{"cpu:mhz", "CPU (efectiva)", theme::cpu}};
				for (auto &x : gpu_series(snap(), "core_mhz", " · núcleo"))
					v.push_back(x);
				for (auto &x : gpu_series(snap(), "mem_mhz", " · memoria"))
					v.push_back({x.key, x.name, theme::clock});
				return v;
			},
			"Frecuencia efectiva media del procesador y relojes actuales de la GPU."});
	c->addCategory({"RPM", "fan", "RPM",
			[snap] {
				std::vector<Series> v;
				int i = 0;
				for (auto &f : snap().fans)
					if (f.rpm.ok() || f.rpm.status == Status::Stale)
						v.push_back({key_fan(f, "rpm"), qs(f.name), theme::series(3 + i++)});
				return v;
			},
			"Solo ventiladores con lectura real (los de la GPU). Los de la placa base no se pueden leer sin controlador."});
	c->addCategory({"FPS / Frame time", "fps", "FPS", [] { return std::vector<Series>{}; },
			"FPS y tiempo de fotograma: PresentMon todavía no está integrado (Fase 6). No se dibuja ningún valor hasta que lo esté.",
			false});
}

static Row row(const QString &label, const Reading &r, int dec, uint64_t now)
{
	const Reading e = effective(r, now);
	return {label, fmt(e, dec), tip(r, now), e.status};
}

// =================================================================== DashboardView
DashboardView::DashboardView(const History *h, SnapFn snap, int max_cols, int min_card, QWidget *p) : QWidget(p)
{
	auto *v = new QVBoxLayout(this);
	v->setContentsMargins(0, 0, 0, 0);
	v->setSpacing(14);
	auto *grid = new CardGrid(min_card, this, max_cols);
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
	auto *dp = new Panel(this, theme::disk);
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
	auto *sp = new Panel(this, theme::accent);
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
	auto *bw = new QWidget(sp);
	auto *bb = new FlowLayout(bw, 6, 6);
	for (int i = 0; i < 5; i++) {
		auto *b = new Badge(bw);
		statusBadges_.append(b);
		bb->addWidget(b);
	}
	sv->addWidget(bw);
	statusText_ = new QLabel(sp);
	statusText_->setTextFormat(Qt::RichText);
	statusText_->setWordWrap(true);
	sv->addWidget(statusText_);
	sv->addStretch();
	statusFoot_ = new QLabel(sp);
	statusFoot_->setObjectName("faint");
	statusFoot_->setWordWrap(true);
	sv->addWidget(statusFoot_);
	grid->add(sp, 4);
	v->addWidget(grid);

	chart_ = new ChartPanel(h, "Rendimiento en tiempo real", this);
	add_standard_categories(chart_, snap);
	v->addWidget(chart_);
}

void DashboardView::render(const Frame &f)
{
	const Snapshot &s = *f.s;
	const uint64_t now = f.now;
	const GpuInfo *g0 = main_gpu(s);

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

		QList<Row> fr;
		std::vector<Series> fs;
		QStringList rpms;
		double pct_sum = 0;
		int pct_n = 0, i = 0;
		Status best = Status::Unavailable;
		for (auto &fan : s.fans) {
			if (fan.location != FanLocation::Gpu || fan.device_id != g0->id)
				continue;
			const Reading r = effective(fan.rpm, now), pc = effective(fan.pct, now);
			if (r.ok()) {
				rpms << num(r.value, 0);
				best = Status::Real;
			} else if (best != Status::Real)
				best = r.status;
			if (pc.ok()) {
				pct_sum += pc.value;
				pct_n++;
			}
			fr.append({qs(fan.name), fmt(r, 0) + (pc.ok() ? " · " + num(pc.value, 0) + " %" : QString()), tip(fan.rpm, now), r.status});
			fs.push_back({key_fan(fan, "rpm"), qs(fan.name), theme::series(3 + i++)});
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
			   s.mem.total_mb ? Status::Real : Status::Error, "Fuente: estado de la memoria de Windows (GlobalMemoryStatusEx)");
	cRam_->setRing(s.mem.total_mb ? (double)s.mem.used_mb / s.mem.total_mb : NAN, QString("%1%").arg(s.mem.load_pct));
	cRam_->setRows({{"Disponible", num(s.mem.available_mb / 1024.0, 1) + " GB", "Memoria que un programa puede usar ya", Status::Real},
			{"En caché", num(s.mem.cache_mb / 1024.0, 1) + " GB", "Caché del sistema (se libera sola)", Status::Real},
			{"Comprometida", QString("%1 / %2 GB").arg(num(s.mem.commit_mb / 1024.0, 1), num(s.mem.commit_limit_mb / 1024.0, 0)),
			 "Memoria comprometida / límite (RAM + archivo de paginación)", Status::Real}});
	for (auto *c : {cCpu_, cGpu_, cVram_, cRam_, cGtemp_, cPower_, cFans_})
		c->chart()->refresh(now);

	disks_->set(s.disks, now);
	diskBadge_->set(QString("%1 DISCO%2").arg(s.disks.size()).arg(s.disks.size() == 1 ? "" : "S"), theme::disk);
	{
		std::vector<Series> ds;
		int i = 0;
		for (auto &d : s.disks)
			ds.push_back({key_disk(d, "temp"), qs(d.model), theme::series(i++ ? 6 : 0)});
		diskChart_->setSeries(ds, "°C");
		diskChart_->refresh(now);
	}

	// estado de los sensores
	auto all = all_readings(s);
	int cnt[5] = {0, 0, 0, 0, 0};
	for (auto &n : all)
		cnt[(int)effective(*n.r, now).status]++;
	const Status order[5] = {Status::Real, Status::Unavailable, Status::Unsupported, Status::Error, Status::Stale};
	for (int i = 0; i < 5; i++)
		statusBadges_[i]->set(QString("%1 %2").arg(cnt[(int)order[i]]).arg(status_label(order[i])), theme::state(order[i]));
	QString html;
	auto line = [&](const QString &color, const QString &what, const QString &state) {
		html += QString("<div><span style='color:%1'>●</span> <b>%2</b> <span style='color:#8b93a7'>— %3</span></div>").arg(color, what, state);
	};
	line(theme::state(effective(s.cpu.util, now).status).name(), "Procesador (PDH)",
	     "uso y frecuencia reales · temperatura y consumo NO DISPONIBLES (requieren controlador de núcleo)");
	if (f.ad)
		for (auto &a : *f.ad)
			if (a.available || a.name.find("Generic") == std::string::npos)
				line(a.available ? theme::sReal.name() : theme::sUnsupported.name(), qs(a.name).toHtmlEscaped(), qs(a.status).toHtmlEscaped());
	int dt = 0;
	for (auto &d : s.disks)
		dt += effective(d.temp, now).ok();
	line(s.disks.empty() ? theme::sUnavail.name() : theme::sReal.name(), "Discos",
	     QString("%1 detectados · %2 con temperatura real · SMART completo NO DISPONIBLE (requiere administrador)").arg(s.disks.size()).arg(dt));
	line(theme::sUnavail.name(), "Ventiladores de la placa base",
	     "NO DISPONIBLE: los mide el chip Super I/O; leerlo exige un controlador de núcleo (no autorizado)");
	line(theme::sUnsupported.name(), "FPS y frame time", "NO SOPORTADO todavía: PresentMon llega en la Fase 6");
	for (auto &w : s.warnings)
		html += "<div style='color:#f87171'>ERROR: " + qs(w).toHtmlEscaped() + "</div>";
	statusText_->setText(html);
	statusFoot_->setText(QString("Última muestra %1 · %2: %3 % de CPU y %4 MB · retraso máx. de la interfaz %5 ms (1 min)")
				     .arg(clockText(s.t_ms), self_label_, num(s.booster_cpu_pct, 2))
				     .arg(s.booster_mem_mb)
				     .arg(f.lag_ms));
	chart_->refresh(now);
}

// =================================================================== FansView
FansView::FansView(const History *h, int min_tile, QWidget *p) : QWidget(p), h_(h), min_tile_(min_tile)
{
	auto *v = new QVBoxLayout(this);
	v->setContentsMargins(0, 0, 0, 0);
	v->setSpacing(14);
	auto *legend = new Panel(this);
	auto *lh = new FlowLayout(legend, 10, 6);
	lh->setContentsMargins(16, 10, 16, 10);
	auto add_b = [&](const QString &t, QColor c, const QString &d) {
		auto *w = new QWidget(legend);
		auto *h = new QHBoxLayout(w);
		h->setContentsMargins(0, 0, 0, 0);
		h->setSpacing(6);
		auto *b = new Badge(w);
		b->set(t, c);
		h->addWidget(b);
		auto *l = new QLabel(d, w);
		l->setObjectName("dim");
		h->addWidget(l);
		lh->addWidget(w);
	};
	add_b("LECTURA REAL", theme::sReal, "RPM o % leídos del hardware");
	add_b("CONTROL DISPONIBLE", theme::accent, "se puede cambiar la velocidad (ninguno en esta fase)");
	add_b("NO SOPORTADO", theme::sUnsupported, "ni lectura ni control posibles");
	v->addWidget(legend);
	box_ = new QWidget(this);
	auto *fv = new QVBoxLayout(box_);
	fv->setContentsMargins(0, 0, 0, 0);
	grid_ = new CardGrid(min_tile_, box_);
	fv->addWidget(grid_);
	v->addWidget(box_);
	v->addStretch();
}

void FansView::render(const Frame &f)
{
	const Snapshot &s = *f.s;
	const int nf = (int)s.fans.size(), ni = (int)s.fan_categories.size();
	if (tiles_.size() != nf || info_.size() != ni) {
		delete grid_;
		tiles_.clear();
		info_.clear();
		grid_ = new CardGrid(min_tile_, box_);
		box_->layout()->addWidget(grid_);
		for (int i = 0; i < nf; i++) {
			auto *t = new FanTile(h_);
			tiles_.append(t);
			grid_->add(t);
		}
		for (auto &c : s.fan_categories) {
			auto *t = new InfoTile(c.location == FanLocation::Cpu ? "cpu" : c.location == FanLocation::Gpu ? "gpu" : "fan",
					       QString::fromUtf8(fan_location_name(c.location)));
			info_.append(t);
			grid_->add(t);
		}
	}
	for (int i = 0; i < nf; i++) {
		auto &fan = s.fans[i];
		QString dev = qs(fan.device_id);
		for (auto &g : s.gpus)
			if (g.id == fan.device_id)
				dev = qs(g.name) + " · " + QString::fromUtf8(fan_location_name(fan.location));
		tiles_[i]->set(fan, dev, f.now);
	}
	for (int i = 0; i < ni; i++)
		info_[i]->set(s.fan_categories[i].status, qs(s.fan_categories[i].why) + "\n\nControl: NO SOPORTADO en esta fase.");
}

// =================================================================== SensorsView
SensorsView::SensorsView(QWidget *p) : QWidget(p)
{
	auto *v = new QVBoxLayout(this);
	v->setContentsMargins(0, 0, 0, 0);
	v->addWidget(new QLabel("<b>Discos</b>", this));
	disks_ = new DiskList(this);
	v->addWidget(disks_);
	t_ = make_table({"Componente", "Sensor", "Valor", "Estado", "Calidad", "Fuente", "Hora", "Nota"}, this);
	t_->setMinimumHeight(600);
	v->addWidget(t_);
}

void SensorsView::render(const Frame &f)
{
	const Snapshot &s = *f.s;
	const uint64_t now = f.now;
	disks_->set(s.disks, now);
	int r = 0;
	for (auto &n : all_readings(s)) {
		const Reading e = effective(*n.r, now);
		QString val = fmt(e, n.dec);
		if (n.name == "Salud (Windows)" && e.ok())
			for (auto &d : s.disks)
				if (&d.health == n.r)
					val = qs(d.health_text);
		set_row(t_, r++,
			{n.comp, n.name, val, status_label(e.status), e.ok() || e.status == Status::Stale ? quality_name(e.quality) : "—", qs(e.source),
			 clockText(e.t_ms), qs(e.note)},
			tip(*n.r, now), 3, e.status);
	}
	for (auto &c : s.fan_categories)
		set_row(t_, r++, {fan_location_name(c.location), "RPM / %", status_label(c.status), status_label(c.status), "—", "—", "—", qs(c.why)}, qs(c.why), 3,
			c.status);
	set_row(t_, r++, {"Placa base", "Voltajes", "NO DISPONIBLE", "NO DISPONIBLE", "—", "—", "—",
			  "Los voltajes los mide el chip Super I/O de la placa: requieren controlador de núcleo (no autorizado)"},
		{}, 3, Status::Unavailable);
	set_row(t_, r++, {"Juego en curso", "FPS / frame time", "NO SOPORTADO", "NO SOPORTADO", "—", "—", "—", "PresentMon se integra en la Fase 6"}, {}, 3,
		Status::Unsupported);
	t_->setRowCount(r);
}

// =================================================================== StripView
StripView::StripView(Side side, const History *h, QWidget *p) : QWidget(p), side_(side), h_(h)
{
	setMouseTracking(true);
	setAttribute(Qt::WA_Hover, true);
	setMinimumWidth(64);
	anim_.setDuration(420);
	anim_.setEasingCurve(QEasingCurve::OutCubic);
	anim_.setStartValue(0.0);
	anim_.setEndValue(1.0);
	QObject::connect(&anim_, &QVariantAnimation::valueChanged, this, [this](const QVariant &v) {
		const double t = v.toDouble();
		for (size_t i = 0; i < tiles_.size() && i < from_.size(); i++)
			tiles_[i].shown = std::isnan(tiles_[i].frac) ? 0 : from_[i] + (tiles_[i].frac - from_[i]) * t;
		update();
	});
}

static QString short_state(Status s)
{
	switch (s) {
	case Status::Unavailable: return "N/D";
	case Status::Unsupported: return "N/S";
	case Status::Error: return "ERROR";
	case Status::Stale: return "OBS.";
	default: return "";
	}
}

void StripView::render(const Frame &f)
{
	const Snapshot &s = *f.s;
	const uint64_t now = f.now;
	std::vector<Tile> t;
	auto status_tip = [&](const Reading &r) { return tip(r, now); };
	const GpuInfo *g = main_gpu(s);
	if (side_ == Left) {
		{
			const Reading u = effective(s.cpu.util, now), mhz = effective(s.cpu.effective_mhz, now);
			t.push_back({"cpu", "CPU", u.ok() ? num(u.value, 0) + "%" : short_state(u.status),
				     mhz.ok() ? num(mhz.value / 1000, 2) + " GHz" : QString(), "Procesador · " + qs(s.cpu.brand) + "\n" + status_tip(s.cpu.util),
				     "resumen", theme::cpu, u.status, u.ok() ? u.value / 100 : NAN});
		}
		if (g) {
			const Reading u = effective(g->util, now), c = effective(g->core_mhz, now);
			t.push_back({"gpu", "GPU", u.ok() ? num(u.value, 0) + "%" : short_state(u.status), c.ok() ? num(c.value, 0) + " MHz" : QString(),
				     qs(g->name) + "\n" + status_tip(g->util), "resumen", theme::gpu, u.status, u.ok() ? u.value / 100 : NAN});
			const Reading v = effective(g->vram_used_mb, now);
			const bool vo = v.ok() && g->vram_total_mb;
			t.push_back({"vram", "VRAM", vo ? num(100 * v.value / g->vram_total_mb, 0) + "%" : short_state(v.status),
				     vo ? num(v.value / 1024, 1) + "/" + num(g->vram_total_mb / 1024.0, 0) + " GB" : QString(),
				     "VRAM · " + qs(g->name) + "\n" + status_tip(g->vram_used_mb), "resumen", theme::vram, vo ? Status::Real : v.status,
				     vo ? v.value / g->vram_total_mb : NAN});
		} else {
			t.push_back({"gpu", "GPU", "N/D", {}, "No se detectó ninguna GPU", "resumen", theme::gpu, Status::Unavailable, NAN});
		}
		const bool ro = s.mem.total_mb > 0;
		t.push_back({"ram", "RAM", ro ? QString("%1%").arg(s.mem.load_pct) : QString("ERROR"),
			     ro ? num(s.mem.used_mb / 1024.0, 1) + "/" + num(s.mem.total_mb / 1024.0, 0) + " GB" : QString(),
			     QString("Memoria RAM: %1 de %2 MB en uso · %3 MB disponibles").arg(s.mem.used_mb).arg(s.mem.total_mb).arg(s.mem.available_mb),
			     "resumen", theme::ram, ro ? Status::Real : Status::Error, ro ? (double)s.mem.used_mb / s.mem.total_mb : NAN});
	} else {
		if (g) {
			const Reading te = effective(g->temp, now), sl = effective(g->slowdown_temp, now);
			t.push_back({"temp", "GPU", te.ok() ? num(te.value, 0) + "°" : short_state(te.status), sl.ok() ? "límite " + num(sl.value, 0) + "°" : QString(),
				     "Temperatura de " + qs(g->name) + "\n" + status_tip(g->temp) + (sl.ok() ? "\nRalentiza a " + num(sl.value, 0) + " °C" : QString()),
				     "graficas", theme::temp, te.status, te.ok() && sl.ok() ? te.value / sl.value : NAN});
			const Reading p = effective(g->power_w, now), pl = effective(g->power_limit_w, now);
			t.push_back({"power", "WATTS", p.ok() ? num(p.value, 0) + " W" : short_state(p.status), pl.ok() ? "de " + num(pl.value, 0) + " W" : QString(),
				     "Consumo de " + qs(g->name) + "\n" + status_tip(g->power_w) + "\nEl consumo del procesador no está disponible sin controlador.",
				     "graficas", theme::power, p.status, p.ok() && pl.ok() && pl.value > 0 ? p.value / pl.value : NAN});
		}
		{
			QStringList rpm;
			double pct = 0;
			int n = 0;
			Status st = Status::Unavailable;
			QString tipx = "Ventiladores";
			for (auto &fan : s.fans) {
				const Reading r = effective(fan.rpm, now), pc = effective(fan.pct, now);
				if (r.ok()) {
					rpm << num(r.value, 0);
					st = Status::Real;
				}
				if (pc.ok()) {
					pct += pc.value;
					n++;
				}
				tipx += "\n· " + qs(fan.name) + ": " + fmt(r, 0) + (pc.ok() ? " · " + num(pc.value, 0) + " %" : QString()) + " (" + qs(fan.rpm.source) + ")";
			}
			tipx += "\nVentiladores de la placa base (CPU, gabinete): NO DISPONIBLES sin controlador de núcleo.\nControl: no habilitado (solo lectura).";
			t.push_back({"fan", "FANS", rpm.isEmpty() ? short_state(st) : rpm.first(), n ? "RPM · " + num(pct / n, 0) + "%" : QString(), tipx,
				     "ventiladores", theme::fan, st, n ? pct / n / 100 : NAN});
		}
		{
			double worst = NAN, warn = NAN;
			int real = 0;
			QString tipx = "Discos";
			for (auto &d : s.disks) {
				const Reading te = effective(d.temp, now);
				tipx += "\n· " + qs(d.model) + " (" + qs(d.kind) + "): " + fmt(te, 0) + (d.health.ok() ? " · salud " + qs(d.health_text) : QString());
				if (te.ok()) {
					real++;
					if (std::isnan(worst) || te.value > worst) {
						worst = te.value;
						warn = d.temp_warning.ok() ? d.temp_warning.value : NAN;
					}
				}
			}
			t.push_back({"nvme", "DISCOS", real ? num(worst, 0) + "°" : (s.disks.empty() ? QString("N/D") : QString("N/D")),
				     QString("%1 disco%2").arg(s.disks.size()).arg(s.disks.size() == 1 ? "" : "s"), tipx, "sensores", theme::disk,
				     real ? Status::Real : Status::Unavailable, real && !std::isnan(warn) ? worst / warn : NAN});
		}
	}
	// minigráficas: claves del histórico y escala de cada indicador
	auto setk = [&](size_t i, const std::string &k, double lo, double hi) {
		if (i < t.size()) {
			t[i].key = k;
			t[i].lo = lo;
			t[i].hi = hi;
		}
	};
	if (side_ == Left) {
		setk(0, "cpu:util", 0, 100);
		if (g) {
			setk(1, key_gpu(*g, "util"), 0, 100);
			setk(2, key_gpu(*g, "vram_pct"), 0, 100);
			setk(3, "ram:pct", 0, 100);
		} else
			setk(2, "ram:pct", 0, 100);
	} else {
		size_t i = 0;
		if (g) {
			setk(i++, key_gpu(*g, "temp"), 20, g->slowdown_temp.ok() ? g->slowdown_temp.value : 100);
			setk(i++, key_gpu(*g, "power"), 0, g->power_limit_w.ok() ? g->power_limit_w.value : NAN);
		}
		for (auto &fan : s.fans)
			if (fan.rpm.ok()) {
				setk(i, key_fan(fan, "rpm"), 0, NAN);
				break;
			}
		i++;
		const DiskInfo *hot = nullptr;
		for (auto &d : s.disks)
			if (d.temp.ok() && (!hot || d.temp.value > hot->temp.value))
				hot = &d;
		if (hot)
			setk(i, key_disk(*hot, "temp"), 20, hot->temp_warning.ok() ? hot->temp_warning.value : 90);
	}
	for (auto &x : t)
		if (h_ && !x.key.empty())
			x.pts = h_->range(x.key, now > 60000 ? now - 60000 : 0);
	// animar solo si cambian los anillos
	from_.assign(t.size(), 0);
	for (size_t i = 0; i < t.size(); i++)
		from_[i] = i < tiles_.size() ? tiles_[i].shown : 0;
	for (size_t i = 0; i < t.size(); i++)
		t[i].shown = from_[i];
	tiles_ = std::move(t);
	anim_.stop();
	anim_.start();
}

QRectF StripView::tileRect(int i) const
{
	const int n = std::max<int>(1, (int)tiles_.size());
	const double gap = 6, top = 4;
	const double h = (height() - top * 2 - gap * (n - 1)) / n;
	return QRectF(3, top + i * (h + gap), width() - 6, h);
}

int StripView::tileAt(const QPointF &p) const
{
	for (int i = 0; i < (int)tiles_.size(); i++)
		if (tileRect(i).contains(p))
			return i;
	return -1;
}

void StripView::paintEvent(QPaintEvent *)
{
	QPainter g(this);
	g.setRenderHint(QPainter::Antialiasing);
	for (int i = 0; i < (int)tiles_.size(); i++) {
		const Tile &t = tiles_[i];
		QRectF r = tileRect(i);
		// panel
		QPainterPath path;
		path.addRoundedRect(r, 10, 10);
		QLinearGradient bg(r.topLeft(), r.bottomLeft());
		bg.setColorAt(0, QColor(0x17, 0x1b, 0x24, 235));
		bg.setColorAt(1, QColor(0x10, 0x13, 0x1a, 235));
		g.fillPath(path, bg);
		QColor glow = t.color;
		glow.setAlpha(i == hover_ ? 46 : 20);
		QRadialGradient rg(QPointF(r.center().x(), r.top()), r.width());
		rg.setColorAt(0, glow);
		glow.setAlpha(0);
		rg.setColorAt(1, glow);
		g.fillPath(path, rg);
		QColor br = i == hover_ ? t.color : theme::border;
		if (i == hover_)
			br.setAlpha(160);
		g.setPen(QPen(br, 1));
		g.drawPath(path);

		const bool wide = r.width() >= 140;
		const double d = std::max(30.0, std::min({wide ? r.height() - 16 : r.width() - 18, wide ? 72.0 : r.height() * 0.52, 72.0}));
		QRectF ring = wide ? QRectF(r.left() + 10, r.center().y() - d / 2, d, d) : QRectF(r.center().x() - d / 2, r.top() + 10, d, d);
		const double w = std::max(4.0, d * 0.09);
		QRectF rr = ring.adjusted(w / 2, w / 2, -w / 2, -w / 2);
		g.setPen(QPen(theme::grid, w, Qt::SolidLine, Qt::RoundCap));
		g.drawArc(rr, 225 * 16, -270 * 16);
		if (t.st == Status::Real && !std::isnan(t.frac) && t.shown > 0.003) {
			g.setPen(QPen(t.color, w, Qt::SolidLine, Qt::RoundCap));
			g.drawArc(rr, 225 * 16, -(int)(270 * 16 * std::min(1.0, t.shown)));
		}
		// icono pequeño en el centro inferior del anillo
		const double is = d * 0.24;
		icons::paint(g, t.icon, t.st == Status::Real ? t.color : theme::faint, QRectF(ring.center().x() - is / 2, ring.bottom() - is - w * 0.2, is, is));
		// valor dentro del anillo
		QFont f = font();
		f.setBold(true);
		f.setPixelSize(std::max(10, (int)(d * (t.value.size() > 4 ? 0.2 : 0.26))));
		g.setFont(f);
		g.setPen(t.st == Status::Real ? theme::text : theme::state(t.st));
		g.drawText(ring.adjusted(0, -d * 0.12, 0, -d * 0.12), Qt::AlignCenter, t.value);
		// rótulo y dato secundario
		QFont lf = font();
		lf.setPixelSize(10);
		lf.setBold(true);
		lf.setLetterSpacing(QFont::AbsoluteSpacing, 0.8);
		QFont sf = font();
		sf.setPixelSize(10);
		if (wide) {
			QRectF tr(ring.right() + 10, r.top(), r.right() - ring.right() - 14, r.height());
			g.setFont(lf);
			g.setPen(theme::dim);
			g.drawText(tr.adjusted(0, 0, 0, -r.height() / 2 + 2), Qt::AlignLeft | Qt::AlignBottom, t.label);
			g.setFont(sf);
			g.setPen(theme::faint);
			g.drawText(tr.adjusted(0, r.height() / 2 + 2, 0, 0), Qt::AlignLeft | Qt::AlignTop, t.sub);
		} else {
			const double y = ring.bottom() + 4;
			g.setFont(lf);
			g.setPen(theme::dim);
			g.drawText(QRectF(r.left() + 2, y, r.width() - 4, 14), Qt::AlignHCenter | Qt::AlignTop, t.label);
			if (!t.sub.isEmpty() && y + 30 < r.bottom()) {
				g.setFont(sf);
				g.setPen(theme::faint);
				g.drawText(QRectF(r.left() + 2, y + 14, r.width() - 4, 14), Qt::AlignHCenter | Qt::AlignTop,
					   QFontMetrics(sf).elidedText(t.sub, Qt::ElideRight, (int)r.width() - 4));
			}
			// minigráfica del último minuto en el espacio libre de abajo (solo puntos reales; los huecos se cortan)
			const double free_top = y + 34, free_h = r.bottom() - 6 - free_top;
			if (free_h >= 26 && t.pts.size() >= 2) {
				QRectF sp(r.left() + 6, r.bottom() - 6 - std::min(56.0, free_h), r.width() - 12, std::min(56.0, free_h));
				double lo = t.lo, hi = t.hi;
				if (std::isnan(hi)) {
					hi = lo + 1;
					for (auto &p : t.pts)
						if (!std::isnan(p.v))
							hi = std::max(hi, p.v * 1.15);
				}
				const uint64_t to = t.pts.back().t_ms, from = to > 60000 ? to - 60000 : 0;
				auto X = [&](uint64_t tt) { return sp.left() + (double)(tt - std::min(tt, from)) / 60000.0 * sp.width(); };
				auto Y = [&](double v) { return sp.bottom() - (std::max(lo, std::min(hi, v)) - lo) / (hi - lo) * sp.height(); };
				g.setPen(QPen(theme::grid, 1, Qt::DotLine));
				g.drawLine(QPointF(sp.left(), sp.bottom()), QPointF(sp.right(), sp.bottom()));
				for (auto &seg : History::segments(t.pts, 3500)) {
					QPainterPath line, fill;
					for (size_t k = 0; k < seg.size(); k++) {
						QPointF pt(X(seg[k].t_ms), Y(seg[k].v));
						if (!k) {
							line.moveTo(pt);
							fill.moveTo(pt.x(), sp.bottom());
							fill.lineTo(pt);
						} else {
							line.lineTo(pt);
							fill.lineTo(pt);
						}
					}
					fill.lineTo(line.currentPosition().x(), sp.bottom());
					QLinearGradient fg(0, sp.top(), 0, sp.bottom());
					QColor c = t.color;
					c.setAlpha(60);
					fg.setColorAt(0, c);
					c.setAlpha(0);
					fg.setColorAt(1, c);
					g.fillPath(fill, fg);
					g.setPen(QPen(t.color, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
					g.drawPath(line);
				}
			}
		}
	}
}

bool StripView::event(QEvent *e)
{
	if (e->type() == QEvent::ToolTip) {
		auto *he = static_cast<QHelpEvent *>(e);
		const int i = tileAt(he->pos());
		if (i >= 0)
			QToolTip::showText(he->globalPos(), tiles_[i].tip + "\n\nClic: abrir Monitor PRO", this, tileRect(i).toRect());
		else
			QToolTip::hideText();
		return true;
	}
	return QWidget::event(e);
}

void StripView::mousePressEvent(QMouseEvent *e)
{
	const int i = tileAt(e->position());
	if (i >= 0 && onClick)
		onClick(tiles_[i].section);
}
void StripView::mouseMoveEvent(QMouseEvent *e)
{
	const int i = tileAt(e->position());
	if (i != hover_) {
		hover_ = i;
		setCursor(i >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
		update();
	}
}
void StripView::leaveEvent(QEvent *)
{
	hover_ = -1;
	update();
}

} // namespace ui
