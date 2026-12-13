// AI Game Booster — aplicación principal (Qt 6, Windows). Copyright (C) 2026 Nathanael Diaz. Todos los derechos reservados.
//
// Fase 1: Dashboard y monitorización de SOLO LECTURA. Los controles de hardware (ventiladores, frecuencias, procesos,
// servicios) no se activan en esta fase: sus secciones dicen en qué fase llegan y qué autorización necesitan.
#include "../core/telemetry.h"

#include <QApplication>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QPainter>
#include <QPainterPath>
#include <QScrollArea>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <atomic>
#include <cmath>
#include <deque>
#include <mutex>
#include <thread>

using namespace agb;

static const QColor kBg(0x0e, 0x10, 0x14), kCard(0x17, 0x1a, 0x21), kLine(0x26, 0x2b, 0x36), kText(0xe6, 0xe8, 0xee),
	kDim(0x8a, 0x93, 0xa6), kAccent(0x00, 0xd8, 0x8c), kWarn(0xff, 0xb0, 0x20), kHot(0xff, 0x4d, 0x4f);

static QString qs(const std::string &s)
{
	return QString::fromUtf8(s.c_str());
}
static QString val(const Reading &r, int dec = 0)
{
	if (!r.ok())
		return "—";
	if (r.unit == "P") // estado de rendimiento: P0, P2, P8…
		return "P" + QString::number((int)r.value);
	return QString::number(r.value, 'f', dec) + " " + qs(r.unit);
}
static QString tip(const Reading &r)
{
	QString t = "Estado: " + QString::fromUtf8(status_name(r.status));
	if (!r.source.empty())
		t += "\nOrigen: " + qs(r.source);
	if (!r.note.empty())
		t += "\n" + qs(r.note);
	return t;
}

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
				{
					std::lock_guard<std::mutex> lk(mx_);
					last_ = s;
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

private:
	std::thread th_;
	std::atomic<bool> stop_{false};
	std::mutex mx_;
	Snapshot last_;
	std::vector<AdapterStatus> adapters_;
	uint64_t seq_ = 0;
};

// ------------------------------------------------------------------ gráfica en tiempo real
class Spark : public QWidget {
public:
	explicit Spark(QColor c, double maxv, QWidget *p = nullptr) : QWidget(p), c_(c), max_(maxv) { setMinimumHeight(46); }
	void push(double v, bool valid)
	{
		h_.push_back(valid ? v : NAN);
		if (h_.size() > 120)
			h_.pop_front();
		update();
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter g(this);
		g.setRenderHint(QPainter::Antialiasing);
		QRectF r = rect().adjusted(1, 1, -1, -1);
		g.setPen(QPen(kLine, 1));
		for (int i = 1; i < 4; i++)
			g.drawLine(QPointF(r.left(), r.top() + r.height() * i / 4), QPointF(r.right(), r.top() + r.height() * i / 4));
		if (h_.size() < 2)
			return;
		QPainterPath path, fill;
		bool started = false;
		const double dx = r.width() / 119.0;
		double x0 = r.right() - dx * (h_.size() - 1);
		for (size_t i = 0; i < h_.size(); i++) {
			if (std::isnan(h_[i]))
				continue;
			double y = r.bottom() - std::min(1.0, std::max(0.0, h_[i] / max_)) * r.height();
			QPointF p(x0 + dx * i, y);
			if (!started) {
				path.moveTo(p);
				fill.moveTo(p.x(), r.bottom());
				fill.lineTo(p);
				started = true;
			} else {
				path.lineTo(p);
				fill.lineTo(p);
			}
		}
		if (!started)
			return;
		fill.lineTo(r.right(), r.bottom());
		QColor f = c_;
		f.setAlpha(40);
		g.fillPath(fill, f);
		g.setPen(QPen(c_, 2));
		g.drawPath(path);
	}

private:
	QColor c_;
	double max_;
	std::deque<double> h_;
};

// ------------------------------------------------------------------ tarjeta del dashboard
class Card : public QFrame {
public:
	QLabel *title, *big, *sub;
	Spark *spark;
	Card(const QString &t, QColor c, double maxv, QWidget *p) : QFrame(p)
	{
		setObjectName("card");
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(14, 12, 14, 12);
		title = new QLabel(t, this);
		title->setObjectName("cardTitle");
		big = new QLabel("—", this);
		big->setObjectName("big");
		sub = new QLabel(this);
		sub->setObjectName("dim");
		sub->setWordWrap(true);
		spark = new Spark(c, maxv, this);
		v->addWidget(title);
		v->addWidget(big);
		v->addWidget(sub);
		v->addWidget(spark, 1);
	}
};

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
	return t;
}
static void set_row(QTableWidget *t, int r, const QStringList &cells, const QString &tooltip = {})
{
	if (t->rowCount() <= r)
		t->setRowCount(r + 1);
	for (int c = 0; c < cells.size(); c++) {
		auto *it = t->item(r, c);
		if (!it) {
			it = new QTableWidgetItem;
			t->setItem(r, c, it);
		}
		it->setText(cells[c]);
		if (!tooltip.isEmpty())
			it->setToolTip(tooltip);
	}
}

static QWidget *page(const QString &title, const QString &intro, QWidget *body, QWidget *parent)
{
	auto *w = new QWidget(parent);
	auto *v = new QVBoxLayout(w);
	v->setContentsMargins(22, 18, 22, 18);
	auto *h = new QLabel(title, w);
	h->setObjectName("h1");
	v->addWidget(h);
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
	return w;
}

// ------------------------------------------------------------------ ventana principal
class Main : public QWidget {
public:
	Main()
	{
		setWindowTitle("AI Game Booster");
		resize(1360, 860);
		auto *h = new QHBoxLayout(this);
		h->setContentsMargins(0, 0, 0, 0);
		h->setSpacing(0);
		nav_ = new QListWidget(this);
		nav_->setObjectName("nav");
		nav_->setFixedWidth(220);
		stack_ = new QStackedWidget(this);
		h->addWidget(nav_);
		h->addWidget(stack_, 1);

		add("Dashboard", buildDashboard());
		add("Mis juegos", pending("Mis juegos", "Fase 4", "Detección de Steam, Epic, EA, Ubisoft, Battle.net, Xbox, GOG y Riot por sus manifiestos y registros documentados; lanzador sin duplicar procesos."));
		add("Game Booster", pending("Game Booster", "Fase 5", "Optimización temporal con registro del estado anterior y restauración al terminar. Ningún cambio sin tu autorización."));
		add("GPU Control", buildGpu());
		add("CPU Monitor", buildCpu());
		add("RAM Manager", buildRam());
		add("Hardware Monitor", buildSensors());
		add("Temperaturas", buildTemps());
		add("Ventiladores", buildFans());
		add("FPS Monitor", pending("FPS Monitor", "Fase 6", "Intel PresentMon (licencia MIT): FPS, 1 % y 0,1 % bajos, tiempos de fotograma de CPU y GPU, sin inyectar código en los juegos."));
		add("AI Graphics", pending("AI Graphics", "Fase 7", "Perfiles por juego basados en sus opciones reales y documentadas, con copia de seguridad y restauración."));
		add("Gaming Doctor", pending("Gaming Doctor", "Fase 9", "Diagnóstico con evidencia: cuello de botella, límites térmicos o de energía, VRAM, procesos y estabilidad de FPS."));
		add("System Cleaner", pending("System Cleaner", "Fase 9", "Limpieza segura y seleccionable de temporales y cachés, mostrando ubicación, tamaño y riesgo. Sin limpieza masiva del registro."));
		add("Procesos", buildProcs());
		add("Servicios de Windows", pending("Servicios de Windows", "Fase 5", "Lista con estado, tipo de inicio y dependencias. Los servicios esenciales quedan protegidos; cualquier cambio es reversible y requiere autorización."));
		add("Perfiles", pending("Perfiles", "Fases 3 y 5", "Gaming, Competitivo, Máximo rendimiento, Equilibrado, Silencioso, Streaming, Grabación y Predeterminado; solo con parámetros soportados por tu hardware."));
		add("Historial", pending("Historial", "Fase 6", "Estadísticas por sesión, gráficas, comparación antes/después y exportación CSV."));
		add("JARVIS", pending("JARVIS", "Fase 8", "JARVIS usará las herramientas tipadas del booster (estado del sistema, GPU, temperaturas, juegos…) desde su motor de voz actual, sin crear un segundo asistente."));
		add("Configuración", buildSettings());
		nav_->setCurrentRow(0);
		connect(nav_, &QListWidget::currentRowChanged, stack_, &QStackedWidget::setCurrentIndex);

		timer_ = new QTimer(this);
		connect(timer_, &QTimer::timeout, this, [this] { refresh(); });
		timer_->start(250);
	}

private:
	Sampler sampler_;
	uint64_t seq_ = 0;
	QListWidget *nav_;
	QStackedWidget *stack_;
	QTimer *timer_;
	// dashboard
	Card *cCpu_, *cGpu_, *cRam_, *cTemp_;
	QLabel *dashInfo_;
	// tablas
	QTableWidget *tCores_, *tGpu_, *tCaps_, *tRam_, *tRamProcs_, *tSensors_, *tTemps_, *tFans_, *tProcCpu_, *tProcMem_, *tAdapters_;
	QLabel *cpuHead_, *gpuHead_, *ramHead_, *setInfo_;

	void add(const QString &name, QWidget *w)
	{
		nav_->addItem(name);
		stack_->addWidget(w);
	}
	QWidget *pending(const QString &title, const QString &phase, const QString &what)
	{
		auto *box = new QLabel("<p style='font-size:15px'><b>Pendiente — " + phase + "</b></p><p>" + what +
					       "</p><p style='color:#8a93a6'>Esta sección todavía no está construida. No muestra datos simulados.</p>",
				       this);
		box->setWordWrap(true);
		box->setTextFormat(Qt::RichText);
		box->setAlignment(Qt::AlignTop | Qt::AlignLeft);
		return page(title, {}, box, this);
	}
	QWidget *buildDashboard()
	{
		auto *body = new QWidget(this);
		auto *g = new QGridLayout(body);
		g->setSpacing(14);
		cCpu_ = new Card("PROCESADOR", kAccent, 100, body);
		cGpu_ = new Card("TARJETA GRÁFICA", QColor(0x4d, 0x9c, 0xff), 100, body);
		cRam_ = new Card("MEMORIA RAM", QColor(0xb4, 0x7c, 0xff), 100, body);
		cTemp_ = new Card("TEMPERATURA GPU", kWarn, 100, body);
		g->addWidget(cCpu_, 0, 0);
		g->addWidget(cGpu_, 0, 1);
		g->addWidget(cRam_, 1, 0);
		g->addWidget(cTemp_, 1, 1);
		dashInfo_ = new QLabel(body);
		dashInfo_->setObjectName("dim");
		dashInfo_->setWordWrap(true);
		g->addWidget(dashInfo_, 2, 0, 1, 2);
		return page("Dashboard", "Visión general de tu PC en tiempo real. Pasa el ratón por un valor para ver su origen.", body, this);
	}
	QWidget *buildCpu()
	{
		auto *body = new QWidget(this);
		auto *v = new QVBoxLayout(body);
		cpuHead_ = new QLabel(body);
		cpuHead_->setWordWrap(true);
		cpuHead_->setTextFormat(Qt::RichText);
		v->addWidget(cpuHead_);
		tCores_ = table({"Núcleo lógico", "Uso", "Frecuencia efectiva"}, body);
		v->addWidget(tCores_, 1);
		return page("CPU Monitor", "Uso y frecuencia efectiva por núcleo (contadores de Windows).", body, this);
	}
	QWidget *buildGpu()
	{
		auto *body = new QWidget(this);
		auto *v = new QVBoxLayout(body);
		gpuHead_ = new QLabel(body);
		gpuHead_->setWordWrap(true);
		gpuHead_->setTextFormat(Qt::RichText);
		v->addWidget(gpuHead_);
		tGpu_ = table({"Lectura", "Valor", "Estado", "Origen"}, body);
		v->addWidget(tGpu_, 2);
		auto *l = new QLabel("<b>Capacidades reales de cada GPU en este equipo</b> — los controles no soportados no se muestran. "
				     "El control de ventiladores, frecuencias y potencia llega en la Fase 3 y no se aplica sin tu autorización.",
				     body);
		l->setWordWrap(true);
		v->addWidget(l);
		tCaps_ = table({"GPU", "Capacidad", "Soporte"}, body);
		v->addWidget(tCaps_, 1);
		return page("GPU Control", {}, body, this);
	}
	QWidget *buildRam()
	{
		auto *body = new QWidget(this);
		auto *v = new QVBoxLayout(body);
		ramHead_ = new QLabel(body);
		ramHead_->setWordWrap(true);
		ramHead_->setTextFormat(Qt::RichText);
		v->addWidget(ramHead_);
		tRam_ = table({"Concepto", "MB"}, body);
		v->addWidget(tRam_, 1);
		tRamProcs_ = table({"Aplicación", "PID", "Memoria privada (MB)", "Working set (MB)", "Categoría"}, body);
		v->addWidget(tRamProcs_, 2);
		return page("RAM Manager", "La memoria en caché no es memoria desperdiciada: Windows la libera al instante cuando un programa la necesita.", body, this);
	}
	QWidget *buildSensors()
	{
		tSensors_ = table({"Componente", "Sensor", "Valor", "Estado", "Origen", "Nota"}, this);
		return page("Hardware Monitor", "Todos los sensores con su origen y disponibilidad. Lo que tu hardware o las APIs no exponen aparece como «no disponible».", tSensors_, this);
	}
	QWidget *buildTemps()
	{
		tTemps_ = table({"Sensor", "Valor", "Umbral de ralentización", "Umbral de apagado", "Estado"}, this);
		return page("Temperaturas", "Los umbrales vienen del fabricante, no de un límite universal.", tTemps_, this);
	}
	QWidget *buildFans()
	{
		tFans_ = table({"GPU", "Ventilador", "Velocidad (%)", "RPM"}, this);
		return page("Ventiladores", "Lectura en tiempo real. Cambiar curvas o velocidades no está activado en esta fase.", tFans_, this);
	}
	QWidget *buildProcs()
	{
		auto *body = new QWidget(this);
		auto *v = new QVBoxLayout(body);
		v->addWidget(new QLabel("<b>Más CPU</b>", body));
		tProcCpu_ = table({"Proceso", "PID", "CPU", "Memoria privada (MB)", "Lectura", "Escritura", "Categoría", "Protegido"}, body);
		v->addWidget(tProcCpu_, 1);
		v->addWidget(new QLabel("<b>Más memoria</b>", body));
		tProcMem_ = table({"Proceso", "PID", "Memoria privada (MB)", "CPU", "Categoría", "Protegido"}, body);
		v->addWidget(tProcMem_, 1);
		return page("Procesos", "Solo lectura en esta fase. Cerrar o suspender llega en la Fase 5, con protección de procesos esenciales y tu autorización.", body, this);
	}
	QWidget *buildSettings()
	{
		auto *body = new QWidget(this);
		auto *v = new QVBoxLayout(body);
		setInfo_ = new QLabel(body);
		setInfo_->setWordWrap(true);
		setInfo_->setTextFormat(Qt::RichText);
		setInfo_->setTextInteractionFlags(Qt::TextSelectableByMouse);
		v->addWidget(setInfo_);
		tAdapters_ = table({"Adaptador", "Disponible", "Estado"}, body);
		v->addWidget(tAdapters_, 1);
		return page("Configuración", "Adaptadores de hardware, registro y consumo del propio booster.", body, this);
	}

	static QString mb(uint64_t v) { return QString::number((qulonglong)v); }
	static QString rate(uint64_t bps)
	{
		if (bps < 1024)
			return bps ? QString("%1 B/s").arg(bps) : "—";
		if (bps < 1048576)
			return QString("%1 KB/s").arg(bps / 1024.0, 0, 'f', 0);
		return QString("%1 MB/s").arg(bps / 1048576.0, 0, 'f', 1);
	}

	void refresh()
	{
		Snapshot s;
		std::vector<AdapterStatus> ad;
		if (!sampler_.get(s, ad, seq_))
			return;
		const GpuInfo *g0 = s.gpus.empty() ? nullptr : &s.gpus.front();
		// ---- dashboard
		cCpu_->big->setText(val(s.cpu.util));
		cCpu_->big->setToolTip(tip(s.cpu.util));
		cCpu_->sub->setText(qs(s.cpu.brand) + QString(" · %1 núcleos / %2 hilos · %3").arg(s.cpu.cores).arg(s.cpu.threads).arg(val(s.cpu.effective_mhz)));
		cCpu_->spark->push(s.cpu.util.value, s.cpu.util.ok());
		if (g0) {
			cGpu_->big->setText(val(g0->util));
			cGpu_->big->setToolTip(tip(g0->util));
			cGpu_->sub->setText(qs(g0->name) + " · " + val(g0->core_mhz) + " · " + val(g0->power_w, 0) + " · VRAM " + val(g0->vram_used_mb) +
					    QString(" de %1 MB").arg(g0->vram_total_mb));
			cGpu_->spark->push(g0->util.value, g0->util.ok());
			cTemp_->big->setText(val(g0->temp));
			cTemp_->big->setToolTip(tip(g0->temp));
			QString fans;
			for (size_t i = 0; i < g0->fan_pct.size(); i++)
				fans += QString("%1 %2 %").arg(i ? " ·" : "Ventiladores").arg(g0->fan_pct[i].value, 0, 'f', 0);
			cTemp_->sub->setText((g0->slowdown_temp.ok() ? "Ralentiza a " + val(g0->slowdown_temp) + " · " : QString()) + fans +
					     (g0->throttle.empty() ? "" : " · Limitación: " + qs(g0->throttle.front())));
			cTemp_->spark->push(g0->temp.value, g0->temp.ok());
			const double t = g0->temp.value, sl = g0->slowdown_temp.ok() ? g0->slowdown_temp.value : 0;
			cTemp_->big->setStyleSheet(QString("color:%1").arg(!g0->temp.ok() ? "#8a93a6" : sl > 0 && t >= sl - 5 ? "#ff4d4f" : sl > 0 && t >= sl - 15 ? "#ffb020" : "#00d88c"));
		} else {
			cGpu_->big->setText("—");
			cGpu_->sub->setText("No se detectó ninguna GPU");
		}
		cRam_->big->setText(QString("%1 %").arg(s.mem.load_pct));
		cRam_->sub->setText(QString("%1 de %2 MB en uso · %3 MB disponibles · caché %4 MB").arg(s.mem.used_mb).arg(s.mem.total_mb).arg(s.mem.available_mb).arg(s.mem.cache_mb));
		cRam_->spark->push(s.mem.load_pct, s.mem.total_mb > 0);
		QString warn;
		for (auto &w : s.warnings)
			warn += "<br><span style='color:#ffb020'>Aviso: " + qs(w).toHtmlEscaped() + "</span>";
		dashInfo_->setText(QString("Consumo del propio booster: %1 % CPU · %2 MB").arg(s.booster_cpu_pct, 0, 'f', 2).arg(s.booster_mem_mb) + warn);

		// ---- CPU
		cpuHead_->setText(QString("<b>%1</b> (%2) · %3 núcleos / %4 hilos · frecuencia nominal %5 MHz<br>Uso %6 · frecuencia efectiva %7 · "
					  "límite de rendimiento %8<br><span style='color:#8a93a6'>Temperatura y consumo del procesador: %9</span>")
					  .arg(qs(s.cpu.brand), qs(s.cpu.vendor))
					  .arg(s.cpu.cores)
					  .arg(s.cpu.threads)
					  .arg(s.cpu.nominal_mhz)
					  .arg(val(s.cpu.util), val(s.cpu.effective_mhz), val(s.cpu.perf_limit_pct), qs(s.cpu.temp.note)));
		for (size_t i = 0; i < s.cpu.per_core.size(); i++)
			set_row(tCores_, (int)i, {QString::number(i), val(s.cpu.per_core[i].util), val(s.cpu.per_core[i].mhz)});
		tCores_->setRowCount((int)s.cpu.per_core.size());

		// ---- GPU
		if (g0) {
			gpuHead_->setText(QString("<b>%1</b> · %2%3 · VRAM %4 MB · controlador %5<br><span style='color:#8a93a6'>%6 · id %7</span>")
						  .arg(qs(g0->name), qs(g0->vendor), g0->architecture.empty() ? QString() : " " + qs(g0->architecture))
						  .arg(g0->vram_total_mb)
						  .arg(g0->driver.empty() ? "—" : qs(g0->driver), qs(g0->adapter), qs(g0->id)));
			struct R {
				const char *n;
				const Reading *r;
				int dec;
			} rows[] = {{"Temperatura del núcleo", &g0->temp, 0}, {"Temperatura de memoria", &g0->temp_mem, 0},
				    {"Temperatura hotspot", &g0->temp_hotspot, 0}, {"Uso", &g0->util, 0}, {"Frecuencia del núcleo", &g0->core_mhz, 0},
				    {"Frecuencia de memoria", &g0->mem_mhz, 0}, {"VRAM usada", &g0->vram_used_mb, 0}, {"Consumo", &g0->power_w, 1},
				    {"Límite de potencia", &g0->power_limit_w, 0}, {"Límite de fábrica", &g0->power_limit_default_w, 0},
				    {"Estado de rendimiento", &g0->perf_state, 0}, {"Umbral de ralentización", &g0->slowdown_temp, 0},
				    {"Umbral de apagado", &g0->shutdown_temp, 0}};
			int r = 0;
			for (auto &x : rows)
				set_row(tGpu_, r++, {x.n, val(*x.r, x.dec), status_name(x.r->status), qs(x.r->source)}, tip(*x.r));
			set_row(tGpu_, r++, {"Limitaciones activas", !g0->throttle_known ? "—" : g0->throttle.empty() ? "ninguna" : qs(g0->throttle.front()),
					     g0->throttle_known ? "real" : "no disponible", g0->throttle_known ? "NVML" : ""});
			tGpu_->setRowCount(r);
		}
		int cr = 0;
		for (auto &g : s.gpus)
			for (auto &c : g.caps)
				set_row(tCaps_, cr++, {qs(g.name), cap_name(c.first), support_name(c.second)});
		tCaps_->setRowCount(cr);

		// ---- RAM
		ramHead_->setText(QString("<b>%1 %</b> en uso · %2 MB de %3 MB · disponibles %4 MB").arg(s.mem.load_pct).arg(s.mem.used_mb).arg(s.mem.total_mb).arg(s.mem.available_mb));
		QList<QPair<QString, uint64_t>> rr = {{"RAM física total", s.mem.total_mb}, {"En uso", s.mem.used_mb}, {"Disponible", s.mem.available_mb},
						      {"Caché del sistema", s.mem.cache_mb}, {"Comprometida", s.mem.commit_mb},
						      {"Límite de memoria comprometida", s.mem.commit_limit_mb}, {"Bloque paginado del kernel", s.mem.paged_pool_mb},
						      {"Bloque no paginado del kernel", s.mem.nonpaged_pool_mb}};
		for (int i = 0; i < rr.size(); i++)
			set_row(tRam_, i, {rr[i].first, mb(rr[i].second)});
		for (size_t i = 0; i < s.top_mem.size(); i++) {
			auto &p = s.top_mem[i];
			set_row(tRamProcs_, (int)i, {qs(p.name), QString::number(p.pid), mb(p.private_mb), mb(p.working_mb), qs(p.category)}, qs(p.path));
		}
		tRamProcs_->setRowCount((int)s.top_mem.size());

		// ---- sensores
		int sr = 0;
		auto sensor = [&](const QString &comp, const QString &n, const Reading &r, int dec = 0) {
			set_row(tSensors_, sr++, {comp, n, val(r, dec), status_name(r.status), qs(r.source), qs(r.note)}, tip(r));
		};
		sensor("CPU", "Uso total", s.cpu.util);
		sensor("CPU", "Frecuencia efectiva", s.cpu.effective_mhz);
		sensor("CPU", "Límite de rendimiento", s.cpu.perf_limit_pct);
		sensor("CPU", "Temperatura", s.cpu.temp);
		sensor("CPU", "Consumo", s.cpu.power_w);
		for (auto &z : s.cpu.thermal_zones)
			sensor("Placa (ACPI)", "Zona térmica", z, 1);
		for (auto &g : s.gpus) {
			QString c = qs(g.name);
			sensor(c, "Temperatura", g.temp);
			sensor(c, "Temperatura de memoria", g.temp_mem);
			sensor(c, "Hotspot", g.temp_hotspot);
			sensor(c, "Uso", g.util);
			sensor(c, "Núcleo", g.core_mhz);
			sensor(c, "Memoria", g.mem_mhz);
			sensor(c, "Consumo", g.power_w, 1);
			for (size_t i = 0; i < g.fan_pct.size(); i++)
				sensor(c, QString("Ventilador %1").arg(i + 1), g.fan_pct[i]);
			for (size_t i = 0; i < g.fan_rpm.size(); i++)
				sensor(c, QString("Ventilador %1 (RPM)").arg(i + 1), g.fan_rpm[i]);
		}
		set_row(tSensors_, sr++, {"Placa base y discos", "Temperaturas, ventiladores, voltajes, SMART", "—", "pendiente", "", "Fase 2"});
		tSensors_->setRowCount(sr);

		// ---- temperaturas
		int tr = 0;
		auto state = [](const Reading &t, const Reading &slow) {
			if (!t.ok())
				return QString("sensor no disponible");
			if (!slow.ok())
				return QString("sin umbral del fabricante");
			if (t.value >= slow.value)
				return QString("crítica (ralentizando)");
			if (t.value >= slow.value - 10)
				return QString("elevada");
			return QString("normal");
		};
		for (auto &g : s.gpus)
			set_row(tTemps_, tr++, {"GPU " + qs(g.name), val(g.temp), val(g.slowdown_temp), val(g.shutdown_temp), state(g.temp, g.slowdown_temp)}, tip(g.temp));
		set_row(tTemps_, tr++, {"CPU " + qs(s.cpu.brand), "—", "—", "—", "sensor no disponible"}, qs(s.cpu.temp.note));
		for (auto &z : s.cpu.thermal_zones)
			set_row(tTemps_, tr++, {"Zona térmica ACPI (placa)", val(z, 1), "—", "—", "no es la temperatura del CPU"}, qs(z.note));
		tTemps_->setRowCount(tr);

		// ---- ventiladores
		int fr = 0;
		for (auto &g : s.gpus)
			for (size_t i = 0; i < std::max(g.fan_pct.size(), g.fan_rpm.size()); i++)
				set_row(tFans_, fr++, {qs(g.name), QString::number(i + 1), i < g.fan_pct.size() ? val(g.fan_pct[i]) : "—",
						       i < g.fan_rpm.size() ? val(g.fan_rpm[i]) : "no expuesto"});
		if (!fr)
			set_row(tFans_, fr++, {"—", "—", "no disponible", "no disponible"});
		tFans_->setRowCount(fr);

		// ---- procesos
		for (size_t i = 0; i < s.top_cpu.size(); i++) {
			auto &p = s.top_cpu[i];
			set_row(tProcCpu_, (int)i, {qs(p.name), QString::number(p.pid), QString::number(p.cpu_pct, 'f', 1) + " %", mb(p.private_mb), rate(p.io_read_bps),
						    rate(p.io_write_bps), qs(p.category), p.protected_proc ? "sí" : ""}, qs(p.path));
		}
		tProcCpu_->setRowCount((int)s.top_cpu.size());
		for (size_t i = 0; i < s.top_mem.size(); i++) {
			auto &p = s.top_mem[i];
			set_row(tProcMem_, (int)i, {qs(p.name), QString::number(p.pid), mb(p.private_mb), QString::number(p.cpu_pct, 'f', 1) + " %", qs(p.category),
						    p.protected_proc ? "sí" : ""}, qs(p.path));
		}
		tProcMem_->setRowCount((int)s.top_mem.size());

		// ---- configuración
		setInfo_->setText(QString("Registro: <code>%1</code><br>Consumo del booster: %2 % CPU · %3 MB · muestreo cada 1 s en un hilo propio")
					  .arg(qs(log_dir()).toHtmlEscaped())
					  .arg(s.booster_cpu_pct, 0, 'f', 2)
					  .arg(s.booster_mem_mb));
		for (size_t i = 0; i < ad.size(); i++)
			set_row(tAdapters_, (int)i, {qs(ad[i].name), ad[i].available ? "sí" : "no", qs(ad[i].status)});
		tAdapters_->setRowCount((int)ad.size());
	}
};

static const char *kStyle = R"(
QWidget { background:#0e1014; color:#e6e8ee; font-family:'Segoe UI'; font-size:13px; }
#nav { background:#0a0c10; border:none; border-right:1px solid #262b36; padding-top:10px; }
#nav::item { padding:9px 16px; border-left:3px solid transparent; }
#nav::item:selected { background:#151a22; color:#00d88c; border-left:3px solid #00d88c; }
#nav::item:hover { background:#12161d; }
#card { background:#171a21; border:1px solid #262b36; border-radius:12px; }
#card QLabel { background:transparent; }
#cardTitle { color:#8a93a6; font-size:11px; font-weight:600; letter-spacing:1px; }
#big { font-size:30px; font-weight:700; }
#dim { color:#8a93a6; }
#h1 { font-size:22px; font-weight:700; padding-bottom:4px; }
QTableWidget { background:#141820; alternate-background-color:#171c25; gridline-color:#262b36; border:1px solid #262b36; border-radius:8px; }
QHeaderView::section { background:#1b2029; color:#8a93a6; border:none; padding:6px; font-weight:600; }
QTableWidget::item:selected { background:#1f3a31; color:#e6e8ee; }
QScrollBar:vertical { background:#0e1014; width:10px; } QScrollBar::handle:vertical { background:#2b3240; border-radius:5px; }
QToolTip { background:#1b2029; color:#e6e8ee; border:1px solid #262b36; }
)";

int main(int argc, char **argv)
{
	QApplication app(argc, argv);
	app.setApplicationName("AI Game Booster");
	app.setStyleSheet(kStyle);
	log_line("INFO", "AI Game Booster iniciado (fase 1, solo lectura)");
	Main w;
	w.show();
	int r = app.exec();
	log_line("INFO", "AI Game Booster cerrado");
	return r;
}
