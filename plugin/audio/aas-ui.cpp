// SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
// AI Audio Studio · panel nativo único dentro de OBS (Qt6) y acciones de JARVIS.
// Diseño propio (acento naranja de PRO para OBS Studio). La interfaz solo muestra y ordena: el audio lo manejan
// el motor de Windows (aas-engine-win.cpp) y el filtro DSP (aas-filter.cpp).
#include "aas-obs.h"
#include "aas-engine.h"
#include "aas-filter.h"
#include "aas-dsp.h"
extern "C" {
#include <obs-module.h>
#include <obs-frontend-api.h>
}
#include <QCheckBox>
#include <QComboBox>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QTabWidget>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstring>
#include <cmath>
#include <map>
#include <set>
#include <thread>

static std::atomic<bool> g_exit{false};
static const QColor kAccent(0xff, 0x7a, 0x1a);

static QString qs(const std::string &s)
{
	return QString::fromUtf8(s.c_str());
}
static float lin_from_db(float db)
{
	return db <= -100 ? 0.f : std::pow(10.f, db / 20.f);
}

// ================================================================== medidor
class LevelBar : public QWidget {
public:
	explicit LevelBar(bool vertical, QWidget *p = nullptr) : QWidget(p), vert_(vertical)
	{
		if (vert_)
			setMinimumSize(10, 90);
		else
			setMinimumSize(80, 10);
		setSizePolicy(vert_ ? QSizePolicy::Fixed : QSizePolicy::Expanding, vert_ ? QSizePolicy::Expanding : QSizePolicy::Fixed);
	}
	// nivel lineal 0..1 (pico). Escala del dibujo en dB de -60 a 0.
	void setLevel(float lin)
	{
		float db = lin > 1e-6f ? 20.f * std::log10(lin) : -100.f;
		float v = std::clamp((db + 60.f) / 60.f, 0.f, 1.f);
		hold_ = std::max(hold_ * 0.97f, v);
		if (std::fabs(v - v_) > 0.002f || hold_ > 0.f) {
			v_ = v;
			update();
		}
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter g(this);
		QRect r = rect().adjusted(0, 0, -1, -1);
		g.fillRect(r, QColor(30, 30, 34));
		auto colorAt = [](float t) { return t > 0.9f ? QColor(235, 64, 52) : t > 0.75f ? QColor(240, 190, 40) : QColor(60, 200, 110); };
		if (vert_) {
			int h = (int)(r.height() * v_);
			for (int y = 0; y < h; y += 3) {
				float t = (float)y / r.height();
				g.fillRect(r.left() + 1, r.bottom() - y - 2, r.width() - 1, 2, colorAt(t));
			}
			int hy = r.bottom() - (int)(r.height() * hold_);
			g.fillRect(r.left() + 1, hy, r.width() - 1, 2, kAccent);
		} else {
			int w = (int)(r.width() * v_);
			for (int x = 0; x < w; x += 3) {
				float t = (float)x / r.width();
				g.fillRect(r.left() + x + 1, r.top() + 1, 2, r.height() - 1, colorAt(t));
			}
			int hx = r.left() + (int)(r.width() * hold_);
			g.fillRect(hx, r.top() + 1, 2, r.height() - 1, kAccent);
		}
		g.setPen(QColor(70, 70, 76));
		g.drawRect(r);
	}

private:
	bool vert_;
	float v_ = 0, hold_ = 0;
};

// ================================================================== tira de una aplicación (mezclador)
class AppStrip : public QFrame {
public:
	std::string key;
	AppStrip(const aas::AppInfo &a, QWidget *p) : QFrame(p), key(a.key)
	{
		setFrameShape(QFrame::StyledPanel);
		setFixedWidth(96);
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(4, 4, 4, 4);
		v->setSpacing(3);
		icon_ = new QLabel(this);
		icon_->setAlignment(Qt::AlignCenter);
		if (!a.path.empty())
			icon_->setPixmap(QFileIconProvider().icon(QFileInfo(qs(a.path))).pixmap(24, 24));
		else
			icon_->setText(a.key == "#system" ? "🔔" : "♪");
		name_ = new QLabel(this);
		name_->setAlignment(Qt::AlignCenter);
		name_->setWordWrap(true);
		name_->setMinimumHeight(30);
		auto *mid = new QHBoxLayout();
		meter_ = new LevelBar(true, this);
		slider_ = new QSlider(Qt::Vertical, this);
		slider_->setRange(0, 100);
		slider_->setToolTip("Volumen de la aplicación (el mismo que el Mezclador de volumen de Windows)");
		mid->addStretch();
		mid->addWidget(meter_);
		mid->addWidget(slider_);
		mid->addStretch();
		pct_ = new QLabel(this);
		pct_->setAlignment(Qt::AlignCenter);
		mute_ = new QToolButton(this);
		mute_->setCheckable(true);
		mute_->setToolTip("Silenciar esta aplicación");
		mute_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		v->addWidget(icon_);
		v->addWidget(name_);
		v->addLayout(mid, 1);
		v->addWidget(pct_);
		v->addWidget(mute_);
		connect(slider_, &QSlider::valueChanged, this, [this](int val) {
			pct_->setText(QString("%1 %").arg(val));
			if (!syncing_)
				aas::engine_set_app_volume(key, val / 100.f);
		});
		connect(mute_, &QToolButton::toggled, this, [this](bool on) {
			mute_->setText(on ? "🔇 Silenciado" : "🔊");
			if (!syncing_)
				aas::engine_set_app_mute(key, on);
		});
		refresh(a);
	}
	void refresh(const aas::AppInfo &a)
	{
		syncing_ = true;
		QString nm = qs(a.name);
		name_->setText(nm.size() > 26 ? nm.left(24) + "…" : nm);
		QString tip = nm + "\n" + (a.path.empty() ? qs(a.key) : qs(a.path)) + "\nSuena en: ";
		for (size_t i = 0; i < a.devices.size(); i++)
			tip += (i ? ", " : "") + qs(a.devices[i]);
		setToolTip(tip);
		if (!slider_->isSliderDown())
			slider_->setValue((int)std::lround(a.volume * 100));
		pct_->setText(QString("%1 %").arg(slider_->value()));
		if (mute_->isChecked() != a.mute)
			mute_->setChecked(a.mute);
		mute_->setText(a.mute ? "🔇 Silenciado" : "🔊");
		meter_->setLevel(a.mute ? 0.f : a.peak);
		name_->setStyleSheet(a.active ? "font-weight:bold;" : "color:#888;");
		syncing_ = false;
	}

private:
	QLabel *icon_, *name_, *pct_;
	LevelBar *meter_;
	QSlider *slider_;
	QToolButton *mute_;
	bool syncing_ = false;
};

class MixerTab : public QWidget {
public:
	explicit MixerTab(QWidget *p) : QWidget(p)
	{
		auto *v = new QVBoxLayout(this);
		auto *top = new QHBoxLayout();
		status_ = new QLabel(this);
		showIdle_ = new QCheckBox("Mostrar aplicaciones en silencio", this);
		showIdle_->setChecked(true);
		top->addWidget(status_, 1);
		top->addWidget(showIdle_);
		v->addLayout(top);
		auto *sa = new QScrollArea(this);
		sa->setWidgetResizable(true);
		auto *host = new QWidget(sa);
		row_ = new QHBoxLayout(host);
		row_->setContentsMargins(2, 2, 2, 2);
		row_->addStretch();
		sa->setWidget(host);
		v->addWidget(sa, 1);
		auto *note = new QLabel("Cada aplicación de Windows con sesión de audio aparece como un canal. El volumen y el silencio "
					"son los de Windows (API pública de sesiones): no se cambia ningún dispositivo ni la configuración global.",
					this);
		note->setWordWrap(true);
		note->setStyleSheet("color:#999; font-size:11px;");
		v->addWidget(note);
		connect(showIdle_, &QCheckBox::toggled, this, [this] { tick(true); });
	}
	void tick(bool force = false)
	{
		auto apps = aas::engine_apps();
		auto st = aas::engine_status();
		std::vector<aas::AppInfo> shown;
		for (auto &a : apps)
			if (showIdle_->isChecked() || a.active)
				shown.push_back(a);
		int sounding = 0;
		for (auto &a : apps)
			sounding += a.active ? 1 : 0;
		status_->setText(st.running ? QString("%1 aplicaciones con audio · %2 sonando ahora").arg(apps.size()).arg(sounding)
					    : QString("Motor de audio detenido %1").arg(qs(st.error)));
		std::vector<std::string> keys;
		for (auto &a : shown)
			keys.push_back(a.key);
		if (force || keys != keys_) { // reconstruir solo si cambió el conjunto de aplicaciones
			for (auto *s : strips_)
				delete s;
			strips_.clear();
			for (auto &a : shown) {
				auto *s = new AppStrip(a, this);
				row_->insertWidget(row_->count() - 1, s);
				strips_.push_back(s);
			}
			keys_ = keys;
		} else {
			for (size_t i = 0; i < shown.size(); i++)
				strips_[i]->refresh(shown[i]);
		}
	}

private:
	QLabel *status_;
	QCheckBox *showIdle_;
	QHBoxLayout *row_;
	std::vector<AppStrip *> strips_;
	std::vector<std::string> keys_;
};

// ================================================================== canales de OBS con AI Audio Studio (micrófono y DSP)
static obs_source_t *find_aas_filter(obs_source_t *src) // referencia nueva o null
{
	obs_source_t *found = nullptr;
	obs_source_enum_filters(
		src,
		[](obs_source_t *, obs_source_t *f, void *p) {
			auto **out = static_cast<obs_source_t **>(p);
			if (!*out && strcmp(obs_source_get_unversioned_id(f), "aas_channel_filter") == 0)
				*out = obs_source_get_ref(f);
		},
		&found);
	return found;
}
static obs_source_t *ensure_aas_filter(obs_source_t *src, bool *created)
{
	*created = false;
	obs_source_t *f = find_aas_filter(src);
	if (f)
		return f;
	f = obs_source_create("aas_channel_filter", "AI Audio Studio", nullptr, nullptr);
	if (f) {
		obs_source_filter_add(src, f);
		*created = true;
	}
	return f;
}

class ChannelsTab : public QWidget {
public:
	explicit ChannelsTab(QWidget *p) : QWidget(p)
	{
		auto *v = new QVBoxLayout(this);
		auto *intro = new QLabel("Procesamiento de estudio para las fuentes de audio de OBS (micrófono, escritorio, juego…): "
					 "puerta de ruido, ecualizador paramétrico, compresor y limitador propios, con medición Peak, RMS "
					 "y LUFS (EBU R128). No es destructivo: «Escuchar original» compara con la señal sin efectos.",
					 this);
		intro->setWordWrap(true);
		v->addWidget(intro);
		tree_ = new QTreeWidget(this);
		tree_->setColumnCount(8);
		tree_->setHeaderLabels({"Fuente de OBS", "AI Audio Studio", "Entrada", "Salida", "Nivelador · compresor · limitador", "LUFS M / S / I", "Puerta",
					"Saturación"});
		tree_->setRootIsDecorated(false);
		tree_->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
		tree_->header()->setSectionResizeMode(2, QHeaderView::Stretch);
		tree_->header()->setSectionResizeMode(3, QHeaderView::Stretch);
		v->addWidget(tree_, 1);
		auto *bar = new QHBoxLayout();
		auto *add = new QPushButton("Añadir AI Audio Studio", this);
		auto *open = new QPushButton("Ajustes y ecualizador…", this);
		preset_ = new QComboBox(this);
		for (auto &ps : aas::presets())
			preset_->addItem(QString::fromUtf8(ps.name), QString::fromUtf8(ps.id));
		preset_->setCurrentIndex(preset_->findData("microfono"));
		auto *apply = new QPushButton("Aplicar preset", this);
		bar->addWidget(add);
		bar->addWidget(open);
		bar->addStretch();
		bar->addWidget(new QLabel("Preset:", this));
		bar->addWidget(preset_);
		bar->addWidget(apply);
		v->addLayout(bar);
		msg_ = new QLabel(this);
		msg_->setWordWrap(true);
		v->addWidget(msg_);
		connect(add, &QPushButton::clicked, this, [this] {
			obs_source_t *s = selectedSource();
			if (!s)
				return say("Elige una fuente de la lista.");
			bool created = false;
			obs_source_t *f = ensure_aas_filter(s, &created);
			if (f && created)
				aas_filter_apply_preset(f, preset_->currentData().toString().toUtf8().constData());
			say(f ? (created ? QString("Añadido a «%1» con el preset «%2».").arg(obs_source_get_name(s), preset_->currentText())
					 : QString("«%1» ya tenía AI Audio Studio.").arg(obs_source_get_name(s)))
			      : QString("OBS no pudo crear el filtro."));
			obs_source_release(f);
			obs_source_release(s);
			rebuild();
		});
		connect(open, &QPushButton::clicked, this, [this] {
			obs_source_t *s = selectedSource();
			if (!s)
				return say("Elige una fuente de la lista.");
			obs_frontend_open_source_filters(s);
			obs_source_release(s);
		});
		connect(apply, &QPushButton::clicked, this, [this] {
			obs_source_t *s = selectedSource();
			if (!s)
				return say("Elige una fuente de la lista.");
			obs_source_t *f = find_aas_filter(s);
			if (!f)
				say("Esa fuente todavía no tiene AI Audio Studio: pulsa «Añadir AI Audio Studio».");
			else {
				bool ok = aas_filter_apply_preset(f, preset_->currentData().toString().toUtf8().constData());
				say(ok ? QString("Preset «%1» aplicado a «%2».").arg(preset_->currentText(), obs_source_get_name(s))
				       : QString("No se pudo aplicar el preset."));
				obs_source_release(f);
			}
			obs_source_release(s);
		});
	}
	void tickLists() // cada segundo: fuentes nuevas o borradas
	{
		std::vector<std::string> names;
		obs_enum_sources(
			[](void *p, obs_source_t *s) {
				if ((obs_source_get_output_flags(s) & OBS_SOURCE_AUDIO) && obs_source_get_type(s) == OBS_SOURCE_TYPE_INPUT)
					static_cast<std::vector<std::string> *>(p)->push_back(obs_source_get_name(s));
				return true;
			},
			&names);
		if (names != names_) {
			names_ = names;
			rebuild();
		}
	}
	void tickMeters() // cada 100 ms
	{
		auto list = aas_filter_list();
		std::map<std::string, AasChannelView> by;
		for (auto &v : list) {
			by[v.source_name] = v;
			obs_weak_source_release(v.filter);
		}
		for (int i = 0; i < tree_->topLevelItemCount(); i++) {
			QTreeWidgetItem *it = tree_->topLevelItem(i);
			std::string n = it->data(0, Qt::UserRole).toString().toUtf8().constData();
			auto f = by.find(n);
			auto *in = static_cast<LevelBar *>(tree_->itemWidget(it, 2));
			auto *out = static_cast<LevelBar *>(tree_->itemWidget(it, 3));
			if (f == by.end()) {
				it->setText(1, "—");
				for (int c = 4; c < 8; c++)
					it->setText(c, "");
				if (in) in->setLevel(0);
				if (out) out->setLevel(0);
				continue;
			}
			const AasMeterSnap &m = f->second.m;
			it->setText(1, f->second.enabled ? "Activo" : "Desactivado");
			if (in) in->setLevel(lin_from_db(m.in_peak_db));
			if (out) out->setLevel(lin_from_db(m.out_peak_db));
			it->setText(4, QString("%1%2 dB · %3 · %4 dB").arg(m.agc_gain_db >= 0 ? "+" : "").arg(m.agc_gain_db, 0, 'f', 1).arg(m.comp_gr_db, 0, 'f', 1).arg(m.lim_gr_db, 0, 'f', 1));
			auto L = [](float x) { return x <= -100 ? QString("—") : QString::number(x, 'f', 1); };
			it->setText(5, L(m.lufs_m) + " / " + L(m.lufs_s) + " / " + L(m.lufs_i));
			it->setText(6, m.gate_open ? "abierta" : "cerrada");
			uint32_t &prev = clipPrev_[n];
			bool fresh = m.clip_in > prev;
			prev = m.clip_in;
			it->setText(7, m.clip_in ? QString("%1 aviso(s)%2").arg(m.clip_in).arg(fresh ? " ¡AHORA!" : "") : "ninguna");
			it->setForeground(7, m.clip_in ? QBrush(fresh ? QColor(235, 64, 52) : QColor(240, 190, 40)) : QBrush(QColor(60, 200, 110)));
		}
	}

private:
	QTreeWidget *tree_;
	QComboBox *preset_;
	QLabel *msg_;
	std::vector<std::string> names_;
	std::map<std::string, uint32_t> clipPrev_;

	void say(const QString &s) { msg_->setText(s); }
	obs_source_t *selectedSource()
	{
		auto *it = tree_->currentItem();
		if (!it)
			return nullptr;
		return obs_get_source_by_name(it->data(0, Qt::UserRole).toString().toUtf8().constData());
	}
	void rebuild()
	{
		QString cur = tree_->currentItem() ? tree_->currentItem()->data(0, Qt::UserRole).toString() : QString();
		tree_->clear();
		for (auto &n : names_) {
			auto *it = new QTreeWidgetItem(tree_);
			it->setText(0, qs(n));
			it->setData(0, Qt::UserRole, qs(n));
			tree_->setItemWidget(it, 2, new LevelBar(false, tree_));
			tree_->setItemWidget(it, 3, new LevelBar(false, tree_));
			if (qs(n) == cur)
				tree_->setCurrentItem(it);
		}
		tickMeters();
	}
};

// ================================================================== dispositivos de Windows
class DevicesTab : public QWidget {
public:
	explicit DevicesTab(QWidget *p) : QWidget(p)
	{
		auto *v = new QVBoxLayout(this);
		tree_ = new QTreeWidget(this);
		tree_->setColumnCount(6);
		tree_->setHeaderLabels({"Tipo", "Dispositivo", "Predeterminado", "Formato de mezcla", "Volumen", "Nivel"});
		tree_->setRootIsDecorated(false);
		tree_->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
		tree_->header()->setSectionResizeMode(5, QHeaderView::Stretch);
		v->addWidget(tree_, 1);
		auto *note = new QLabel("Lista en vivo de los dispositivos activos de Windows. Solo lectura: elegir el dispositivo "
					"predeterminado o la salida de cada aplicación requiere APIs no documentadas de Windows y este "
					"proyecto no las usa; se hace desde Configuración de sonido de Windows.",
					this);
		note->setWordWrap(true);
		note->setStyleSheet("color:#999; font-size:11px;");
		v->addWidget(note);
	}
	void tick()
	{
		auto devs = aas::engine_devices();
		std::vector<std::string> ids;
		for (auto &d : devs)
			ids.push_back(d.id);
		if (ids != ids_) {
			ids_ = ids;
			tree_->clear();
			for (auto &d : devs) {
				auto *it = new QTreeWidgetItem(tree_);
				it->setText(0, d.capture ? "🎙 Entrada" : "🔈 Salida");
				it->setText(1, qs(d.name));
				tree_->setItemWidget(it, 5, new LevelBar(false, tree_));
			}
		}
		for (int i = 0; i < tree_->topLevelItemCount() && i < (int)devs.size(); i++) {
			auto &d = devs[i];
			auto *it = tree_->topLevelItem(i);
			QString def = d.default_console && d.default_comms ? "Sí (general y comunicaciones)"
				      : d.default_console               ? "Sí (general)"
				      : d.default_comms                 ? "Comunicaciones"
									: "";
			it->setText(2, def);
			it->setText(3, d.sample_rate ? QString("%1 Hz · %2 canales · %3 bits").arg(d.sample_rate).arg(d.channels).arg(d.bits) : "—");
			it->setText(4, d.mute ? "silenciado" : QString("%1 %").arg((int)std::lround(d.volume * 100)));
			if (auto *b = static_cast<LevelBar *>(tree_->itemWidget(it, 5)))
				b->setLevel(d.mute ? 0.f : d.peak);
		}
	}

private:
	QTreeWidget *tree_;
	std::vector<std::string> ids_;
};

// ================================================================== cables virtuales (estado real)
class CablesTab : public QWidget {
public:
	explicit CablesTab(QWidget *p) : QWidget(p)
	{
		auto *v = new QVBoxLayout(this);
		state_ = new QLabel(this);
		state_->setWordWrap(true);
		state_->setTextFormat(Qt::RichText);
		v->addWidget(state_);
		v->addStretch();
	}
	void tick()
	{
		auto devs = aas::engine_devices();
		QStringList found;
		for (auto &d : devs)
			if (QString::fromUtf8(d.name.c_str()).contains("AI Virtual", Qt::CaseInsensitive) ||
			    QString::fromUtf8(d.name.c_str()).contains("AI Game Audio", Qt::CaseInsensitive))
				found << qs(d.name);
		QString html = "<h3>Cables virtuales de AI Audio Studio</h3>";
		if (found.isEmpty())
			html += "<p><b>Estado: no instalados.</b> Windows no tiene ningún dispositivo «AI Virtual Cable». "
				"Este panel no simula cables: solo muestra los que Windows reconoce de verdad.</p>"
				"<p>Los cables virtuales son un controlador de audio de Windows (modo kernel, WaveRT). Para que Windows 11 "
				"lo cargue con Arranque seguro activado, Microsoft tiene que firmarlo (firma por atestación en el Partner "
				"Center, que exige un certificado EV de firma de código). No se desactiva Secure Boot ni la "
				"verificación de firmas.</p><p>El controlador y su instalador se preparan en la fase 4; instalarlo "
				"necesita tu autorización expresa.</p>";
		else
			html += "<p><b>Detectados por Windows:</b> " + found.join(", ") + "</p>";
		state_->setText(html);
	}

private:
	QLabel *state_;
};

// ================================================================== JARVIS audio
class JarvisTab : public QWidget {
public:
	explicit JarvisTab(QWidget *p) : QWidget(p)
	{
		auto *v = new QVBoxLayout(this);
		auto *info = new QLabel(
			"<b>Órdenes de audio que JARVIS ejecuta y comprueba</b><br>"
			"<code>app_volume:discord=60%</code> · <code>app_volume:juego=~-10</code> (baja 10 puntos)<br>"
			"<code>app_mute:navegador=1</code> · <code>=0</code> activa · <code>=t</code> alterna<br>"
			"<code>audio_preset:Mic/Aux=microfono</code> (crea el filtro si falta)<br>"
			"<code>audio_clip_check</code> revisa la saturación de los canales<br><br>"
			"Spotify: JARVIS no lo controla por voz ni por su API (lo prohíbe la política de desarrolladores de Spotify). "
			"Solo aparece como una aplicación más del mezclador de Windows, igual que en el Mezclador de volumen.",
			this);
		info->setWordWrap(true);
		info->setTextFormat(Qt::RichText);
		v->addWidget(info);
		auto *row = new QHBoxLayout();
		edit_ = new QLineEdit(this);
		edit_->setPlaceholderText("Probar una orden, p. ej. app_mute:sistema=t");
		auto *run = new QPushButton("Ejecutar", this);
		row->addWidget(edit_, 1);
		row->addWidget(run);
		v->addLayout(row);
		out_ = new QLabel(this);
		out_->setWordWrap(true);
		v->addWidget(out_);
		v->addStretch();
		auto go = [this] {
			bool ok = false;
			char why[256] = "";
			QByteArray a = edit_->text().trimmed().toUtf8();
			if (!aas_jarvis_action(a.constData(), &ok, why, sizeof why))
				out_->setText("No es una orden de audio.");
			else
				out_->setText(QString(ok ? "✔ " : "✖ ") + QString::fromUtf8(why));
			edit_->selectAll(); // la siguiente orden sustituye a la anterior
		};
		connect(run, &QPushButton::clicked, this, go);
		connect(edit_, &QLineEdit::returnPressed, this, go);
	}

private:
	QLineEdit *edit_;
	QLabel *out_;
};

// ================================================================== resumen
class DashboardTab : public QWidget {
public:
	explicit DashboardTab(QWidget *p) : QWidget(p)
	{
		auto *g = new QGridLayout(this);
		auto mk = [&](int r, const char *t) {
			auto *l = new QLabel(QString::fromUtf8(t), this);
			l->setStyleSheet("color:#aaa;");
			g->addWidget(l, r, 0);
			auto *v = new QLabel(this);
			v->setWordWrap(true);
			g->addWidget(v, r, 1);
			return v;
		};
		out_ = mk(0, "Salida predeterminada");
		outBar_ = new LevelBar(false, this);
		g->addWidget(outBar_, 0, 2);
		in_ = mk(1, "Micrófono predeterminado");
		inBar_ = new LevelBar(false, this);
		g->addWidget(inBar_, 1, 2);
		apps_ = mk(2, "Aplicaciones");
		obs_ = mk(3, "Canales de OBS con AI Audio Studio");
		alert_ = mk(4, "Alertas");
		engine_ = mk(5, "Motor");
		g->setColumnStretch(1, 1);
		g->setColumnStretch(2, 1);
		g->setRowStretch(6, 1);
	}
	void tick()
	{
		auto devs = aas::engine_devices();
		auto apps = aas::engine_apps();
		auto st = aas::engine_status();
		const aas::DeviceInfo *o = nullptr, *i = nullptr;
		for (auto &d : devs) {
			if (!d.capture && d.default_console) o = &d;
			if (d.capture && d.default_console) i = &d;
		}
		out_->setText(o ? qs(o->name) + (o->mute ? " (silenciada)" : QString(" · %1 %").arg((int)std::lround(o->volume * 100))) : "—");
		outBar_->setLevel(o && !o->mute ? o->peak : 0.f);
		in_->setText(i ? qs(i->name) + (i->mute ? " (silenciado)" : QString(" · %1 %").arg((int)std::lround(i->volume * 100))) : "—");
		inBar_->setLevel(i && !i->mute ? i->peak : 0.f);
		QStringList playing;
		for (auto &a : apps)
			if (a.active) playing << qs(a.name);
		apps_->setText(QString("%1 con audio · sonando: %2").arg(apps.size()).arg(playing.isEmpty() ? "ninguna" : playing.join(", ")));
		auto chans = aas_filter_list();
		QStringList alerts, names;
		for (auto &c : chans) {
			names << qs(c.source_name);
			if (c.m.clip_in > clipSeen_[c.source_name])
				alerts << QString("«%1» satura en la entrada: baja su ganancia o la del micrófono.").arg(qs(c.source_name));
			clipSeen_[c.source_name] = c.m.clip_in;
			obs_weak_source_release(c.filter);
		}
		obs_->setText(names.isEmpty() ? "ninguno (pestaña «Micrófono y canales»)" : names.join(", "));
		// equilibrio voz / agentes: el fader de Mic/Aux muy por debajo de las voces de JARVIS hace que en los clips
		// la voz del creador se oiga bajita (caso real del 2026-12-12: Mic/Aux a -10,2 dB, agentes a 0 dB)
		if (++balanceTick_ % 16 == 0) {
			balanceMsg_.clear();
			float agents = -200.f;
			obs_enum_sources(
				[](void *p, obs_source_t *src) {
					if (strcmp(obs_source_get_unversioned_id(src), "aivc_jarvis_voice") == 0 && !obs_source_muted(src)) {
						float v = obs_source_get_volume(src);
						float db = v > 0 ? 20.f * std::log10(v) : -200.f;
						auto *a = static_cast<float *>(p);
						*a = std::max(*a, db);
					}
					return true;
				},
				&agents);
			obs_source_t *mic = obs_get_output_source(3); // canal global de Mic/Aux (OBS: 1 escritorio, 3 Mic/Aux)
			if (mic && agents > -100.f) {
				float v = obs_source_get_volume(mic);
				float db = v > 0 ? 20.f * std::log10(v) : -200.f;
				if (agents - db >= 6.f)
					balanceMsg_ = QString("«%1» está a %2 dB en el mezclador de OBS y las voces de los agentes a %3 dB: "
							      "en los clips tu voz sonará más baja. Sube su fader a 0 dB y activa el nivelador "
							      "automático (preset «Voz clara»).")
							      .arg(obs_source_get_name(mic))
							      .arg(db, 0, 'f', 1)
							      .arg(agents, 0, 'f', 1);
			}
			obs_source_release(mic);
		}
		if (!balanceMsg_.isEmpty())
			alerts << balanceMsg_;
		if (!alerts.isEmpty())
			lastAlert_ = alerts.join("\n"), alertAge_ = 0;
		else if (++alertAge_ > 50)
			lastAlert_.clear();
		alert_->setText(lastAlert_.isEmpty() ? "sin saturación" : lastAlert_);
		alert_->setStyleSheet(lastAlert_.isEmpty() ? "color:#3cc86e;" : "color:#eb4034; font-weight:bold;");
		engine_->setText(st.running ? QString("en marcha · enumeración %1 ms · medidores %2 ms").arg(st.last_refresh_ms, 0, 'f', 1).arg(st.meter_tick_ms, 0, 'f', 2)
					    : "detenido " + qs(st.error));
	}

private:
	QLabel *out_, *in_, *apps_, *obs_, *alert_, *engine_;
	LevelBar *outBar_, *inBar_;
	std::map<std::string, uint32_t> clipSeen_;
	QString lastAlert_, balanceMsg_;
	int alertAge_ = 0, balanceTick_ = 0;
};

// ================================================================== panel principal
class AasPanel : public QWidget {
public:
	AasPanel() : QWidget(nullptr)
	{
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(4, 4, 4, 4);
		auto *title = new QLabel("<b>AI Audio Studio</b>", this);
		title->setStyleSheet("border-bottom: 2px solid #ff7a1a; padding-bottom: 3px;");
		v->addWidget(title);
		tabs_ = new QTabWidget(this);
		dash_ = new DashboardTab(tabs_);
		mixer_ = new MixerTab(tabs_);
		chans_ = new ChannelsTab(tabs_);
		devs_ = new DevicesTab(tabs_);
		cables_ = new CablesTab(tabs_);
		tabs_->addTab(dash_, "Resumen");
		tabs_->addTab(mixer_, "Mezclador");
		tabs_->addTab(chans_, "Micrófono y canales");
		tabs_->addTab(devs_, "Dispositivos");
		tabs_->addTab(cables_, "Cables virtuales");
		tabs_->addTab(new JarvisTab(tabs_), "JARVIS");
		v->addWidget(tabs_, 1);
		fast_ = new QTimer(this);
		connect(fast_, &QTimer::timeout, this, [this] {
			if (g_exit || !isVisible())
				return;
			QWidget *w = tabs_->currentWidget();
			if (w == mixer_) mixer_->tick();
			else if (w == chans_) chans_->tickMeters();
			else if (w == devs_) devs_->tick();
			else if (w == dash_) dash_->tick();
		});
		fast_->start(60);
		slow_ = new QTimer(this);
		connect(slow_, &QTimer::timeout, this, [this] {
			if (g_exit || !isVisible())
				return;
			chans_->tickLists();
			cables_->tick();
		});
		slow_->start(1000);
		QTimer::singleShot(300, this, [this] {
			chans_->tickLists();
			cables_->tick();
		});
	}
	void stop()
	{
		fast_->stop();
		slow_->stop();
	}

private:
	QTabWidget *tabs_;
	DashboardTab *dash_;
	MixerTab *mixer_;
	ChannelsTab *chans_;
	DevicesTab *devs_;
	CablesTab *cables_;
	QTimer *fast_, *slow_;
};

static QPointer<AasPanel> g_panel;

// ================================================================== acciones de JARVIS
static void fmt(char *why, size_t n, const char *f, ...)
{
	va_list ap;
	va_start(ap, f);
	vsnprintf(why, n, f, ap);
	va_end(ap);
}

// espera a que el motor publique el cambio (lo aplica su hilo); máx. 400 ms
template <class Pred> static bool wait_engine(Pred ok)
{
	for (int i = 0; i < 20; i++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
		for (auto &a : aas::engine_apps())
			if (ok(a))
				return true;
	}
	return false;
}

extern "C" bool aas_jarvis_action(const char *act, bool *ok, char *why, size_t n)
{
	*ok = false;
	if (!act)
		return false;
	std::string a = act;
	auto split = [&](size_t pre, std::string &l, std::string &r) {
		std::string rest = a.substr(pre);
		size_t eq = rest.rfind('=');
		l = eq == std::string::npos ? rest : rest.substr(0, eq);
		r = eq == std::string::npos ? "" : rest.substr(eq + 1);
	};
	if (a.rfind("app_volume:", 0) == 0 || a.rfind("app_mute:", 0) == 0) {
		const bool vol = a[4] == 'v';
		std::string words, val;
		split(vol ? 11 : 9, words, val);
		std::string key = aas::engine_find_app(words);
		if (key.empty()) {
			std::string names;
			for (auto &x : aas::engine_apps())
				names += (names.empty() ? "" : ", ") + x.name;
			fmt(why, n, "no encuentro una aplicación con audio que coincida con «%s» (con audio ahora: %s)", words.c_str(),
			    names.empty() ? "ninguna" : names.c_str());
			return true;
		}
		aas::AppInfo cur;
		for (auto &x : aas::engine_apps())
			if (x.key == key)
				cur = x;
		if (vol) {
			float target;
			if (!val.empty() && val[0] == '~')
				target = cur.volume + (float)atof(val.c_str() + 1) / 100.f;
			else
				target = (float)atof(val.c_str()) / 100.f;
			if (val.empty()) {
				fmt(why, n, "falta el valor (=60%% o =~-10)");
				return true;
			}
			target = std::clamp(target, 0.f, 1.f);
			aas::engine_set_app_volume(key, target);
			*ok = wait_engine([&](const aas::AppInfo &x) { return x.key == key && std::fabs(x.volume - target) < 0.011f; });
			fmt(why, n, *ok ? "%s: volumen %d %% (antes %d %%)" : "%s: Windows no confirmó el volumen %d %% (antes %d %%)",
			    cur.name.c_str(), (int)std::lround(target * 100), (int)std::lround(cur.volume * 100));
		} else {
			bool want = val == "t" ? !cur.mute : val != "0";
			aas::engine_set_app_mute(key, want);
			*ok = wait_engine([&](const aas::AppInfo &x) { return x.key == key && x.mute == want; });
			fmt(why, n, *ok ? "%s: %s" : "%s: Windows no confirmó el cambio (%s)", cur.name.c_str(), want ? "silenciada" : "con sonido");
		}
		return true;
	}
	if (a.rfind("audio_preset:", 0) == 0) {
		std::string src, preset;
		split(13, src, preset);
		obs_source_t *s = obs_get_source_by_name(src.c_str());
		if (!s || !(obs_source_get_output_flags(s) & OBS_SOURCE_AUDIO)) {
			fmt(why, n, "no existe la fuente de audio «%s»", src.c_str());
			obs_source_release(s);
			return true;
		}
		bool created = false;
		obs_source_t *f = ensure_aas_filter(s, &created);
		*ok = f && aas_filter_apply_preset(f, preset.c_str());
		if (*ok) {
			obs_data_t *st = obs_source_get_settings(f);
			*ok = strcmp(obs_data_get_string(st, "preset"), preset.c_str()) == 0;
			obs_data_release(st);
		}
		fmt(why, n, *ok ? "%s: preset «%s» aplicado%s" : "%s: no se pudo aplicar «%s»%s", src.c_str(), preset.c_str(),
		    created ? " (filtro AI Audio Studio creado)" : "");
		obs_source_release(f);
		obs_source_release(s);
		return true;
	}
	if (a == "audio_clip_check") {
		auto list = aas_filter_list();
		std::string rep;
		int bad = 0;
		for (auto &c : list) {
			char b[200];
			snprintf(b, sizeof b, "%s%s: pico entrada %.1f dBFS, salida %.1f dBFS, avisos de saturación %u", rep.empty() ? "" : "; ",
				 c.source_name.c_str(), c.m.in_peak_db, c.m.out_peak_db, c.m.clip_in);
			rep += b;
			bad += c.m.clip_in > 0 || c.m.in_peak_db > -0.5f;
			obs_weak_source_release(c.filter);
		}
		*ok = true;
		if (list.empty())
			fmt(why, n, "ningún canal tiene AI Audio Studio todavía; no hay medición de saturación");
		else
			fmt(why, n, "%s. %s", rep.c_str(), bad ? "Hay saturación: baja la ganancia de entrada." : "Sin saturación.");
		return true;
	}
	return false;
}

// ================================================================== ciclo de vida
extern "C" void aas_init(void)
{
	aas_filter_register();
	aas::engine_start();
	g_panel = new AasPanel();
	obs_frontend_add_dock_by_id("ai-audio-studio", "AI Audio Studio", g_panel);
	blog(LOG_INFO, "[ai-viral-clips] AI Audio Studio: filtro de canal registrado, motor de audio iniciado, panel creado");
}

extern "C" void aas_event(enum obs_frontend_event event)
{
	if (event == OBS_FRONTEND_EVENT_SCRIPTING_SHUTDOWN || event == OBS_FRONTEND_EVENT_EXIT) {
		g_exit = true;
		if (g_panel)
			g_panel->stop();
	}
}

extern "C" void aas_unload(void)
{
	g_exit = true;
	aas::engine_stop();
	blog(LOG_INFO, "[ai-viral-clips] AI Audio Studio: motor de audio detenido");
}
