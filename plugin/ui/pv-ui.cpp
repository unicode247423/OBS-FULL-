// SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
//
// PRO Vertical · paneles nativos de OBS (Qt6): vista previa vertical editable con sus controles, escenas verticales,
// fuentes verticales y transiciones verticales. Diseño propio; el lienzo lo maneja el motor en C (pv-core.c).
// Dibujo de la vista previa tomado como referencia de Aitum Vertical Canvas 1.6.9 (GPL-2.0): obs_canvas_render
// con sRGB lineal dentro de un obs_display.

#include "pv-ui.h"
extern "C" {
#include "../src/pv-core.h"
#include "../src/pv-outputs.h"
#include <obs-module.h>
#include <graphics/matrix4.h>
#include <graphics/vec4.h>
}
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QContextMenuEvent>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QSplitter>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWindow>
#include <algorithm>
#include <atomic>
#include <functional>
#include <QSignalBlocker>
#include <cmath>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static std::atomic<bool> g_exiting{false};

// ---------------------------------------------------------------- utilidades

static QString qs(const char *s)
{
	return QString::fromUtf8(s ? s : "");
}

static obs_scene_t *curScene()
{
	obs_source_t *s = pv_scene_source(pv_current_scene());
	return s ? obs_scene_from_source(s) : nullptr;
}

struct ItemRef {
	int64_t id = 0;
	std::string scene;
};

// esquinas de la caja de un elemento en coordenadas del lienzo
static void itemCorners(obs_sceneitem_t *it, vec3 out[4])
{
	matrix4 m;
	obs_sceneitem_get_box_transform(it, &m);
	const float pts[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
	for (int i = 0; i < 4; i++) {
		vec3 p;
		vec3_set(&p, pts[i][0], pts[i][1], 0.0f);
		vec3_transform(&out[i], &p, &m);
	}
}

static void itemAabb(obs_sceneitem_t *it, float &x0, float &y0, float &x1, float &y1)
{
	vec3 c[4];
	itemCorners(it, c);
	x0 = x1 = c[0].x;
	y0 = y1 = c[0].y;
	for (int i = 1; i < 4; i++) {
		x0 = std::min(x0, c[i].x);
		x1 = std::max(x1, c[i].x);
		y0 = std::min(y0, c[i].y);
		y1 = std::max(y1, c[i].y);
	}
}

// ---------------------------------------------------------------- vista previa editable

class PvDisplay : public QWidget {
public:
	explicit PvDisplay(QWidget *parent) : QWidget(parent)
	{
		setAttribute(Qt::WA_PaintOnScreen);
		setAttribute(Qt::WA_StaticContents);
		setAttribute(Qt::WA_NoSystemBackground);
		setAttribute(Qt::WA_OpaquePaintEvent);
		setAttribute(Qt::WA_DontCreateNativeAncestors);
		setAttribute(Qt::WA_NativeWindow);
		setMouseTracking(true);
		setMinimumSize(120, 200);
		setFocusPolicy(Qt::ClickFocus);
	}
	~PvDisplay() override { destroyDisplay(); }

	QPaintEngine *paintEngine() const override { return nullptr; }

	void destroyDisplay()
	{
		if (disp) {
			obs_display_remove_draw_callback(disp, draw, this);
			obs_display_destroy(disp);
			disp = nullptr;
		}
	}

	ItemRef selected()
	{
		std::lock_guard<std::mutex> g(selMx);
		return sel;
	}
	void select(int64_t id)
	{
		std::lock_guard<std::mutex> g(selMx);
		sel.id = id;
		sel.scene = pv_current_scene();
	}
	std::function<void(int64_t)> onSelect;

protected:
	void showEvent(QShowEvent *e) override
	{
		QWidget::showEvent(e);
		createDisplay();
	}
	void hideEvent(QHideEvent *e) override
	{
		destroyDisplay(); // sin GPU mientras el panel está oculto
		QWidget::hideEvent(e);
	}
	void resizeEvent(QResizeEvent *e) override
	{
		QWidget::resizeEvent(e);
		if (disp) {
			QSize s = pixelSize();
			obs_display_resize(disp, (uint32_t)s.width(), (uint32_t)s.height());
		} else {
			createDisplay();
		}
	}
	bool event(QEvent *e) override
	{
		if (e->type() == QEvent::WinIdChange || e->type() == QEvent::ParentChange) {
			destroyDisplay();
			QTimer::singleShot(0, this, [this] { createDisplay(); });
		}
		return QWidget::event(e);
	}

	// ---- edición con el ratón: seleccionar, mover, cambiar tamaño (esquina) con ajuste a bordes y centro
	void mousePressEvent(QMouseEvent *e) override
	{
		if (e->button() == Qt::MiddleButton) { // arrastrar con la rueda pulsada = mover la vista
			mode = Pan;
			panStart = e->position();
			panX0 = panX;
			panY0 = panY;
			return;
		}
		if (e->button() != Qt::LeftButton || !pv_ready())
			return;
		float cx, cy;
		toCanvas(e->position(), cx, cy);
		obs_scene_t *sc = curScene();
		if (!sc)
			return;
		ItemRef s = selected();
		obs_sceneitem_t *it = s.id ? obs_scene_find_sceneitem_by_id(sc, s.id) : nullptr;
		int corner = it && !obs_sceneitem_locked(it) ? cornerAt(it, e->position()) : -1;
		if (corner >= 0) {
			mode = Resize;
			grabCorner = corner;
		} else {
			// primero la ya seleccionada si el clic cae dentro (aunque otra esté encima), luego la de encima
			float x0, y0, x1, y1;
			if (it)
				itemAabb(it, x0, y0, x1, y1);
			if (!(it && cx >= x0 && cx <= x1 && cy >= y0 && cy <= y1))
				it = hitTest(sc, cx, cy);
			select(it ? obs_sceneitem_get_id(it) : 0);
			if (onSelect)
				onSelect(it ? obs_sceneitem_get_id(it) : 0);
			mode = it && !obs_sceneitem_locked(it) ? Move : None;
		}
		if (it) {
			obs_sceneitem_get_pos(it, &startPos);
			obs_sceneitem_get_bounds(it, &startBounds);
			obs_sceneitem_get_scale(it, &startScale);
			itemAabb(it, bx0, by0, bx1, by1);
		}
		startX = cx;
		startY = cy;
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		if (mode == Pan) {
			qreal r = devicePixelRatioF();
			panX = panX0 + (float)((e->position().x() - panStart.x()) * r);
			panY = panY0 + (float)((e->position().y() - panStart.y()) * r);
			return;
		}
		obs_scene_t *sc = curScene();
		ItemRef s = selected();
		obs_sceneitem_t *it = sc && s.id ? obs_scene_find_sceneitem_by_id(sc, s.id) : nullptr;
		if (mode == None) {
			int c = it && !obs_sceneitem_locked(it) ? cornerAt(it, e->position()) : -1;
			setCursor(c == 0 || c == 2 ? Qt::SizeFDiagCursor : c == 1 || c == 3 ? Qt::SizeBDiagCursor : Qt::ArrowCursor);
			return;
		}
		if (!it)
			return;
		float cx, cy;
		toCanvas(e->position(), cx, cy);
		float dx = cx - startX, dy = cy - startY;
		uint32_t W, H;
		pv_canvas_size(&W, &H);
		const float snap = 7.0f / std::max(scaleK.load(), 0.01f);
		if (mode == Move) {
			float nx0 = bx0 + dx, nx1 = bx1 + dx, ny0 = by0 + dy, ny1 = by1 + dy;
			auto snapAxis = [&](float a0, float a1, float lim) -> float {
				float c = (a0 + a1) / 2;
				const float targets[3] = {0.0f, lim / 2, lim};
				for (float t : targets) {
					if (std::fabs(a0 - t) < snap)
						return t - a0;
					if (std::fabs(a1 - t) < snap)
						return t - a1;
					if (std::fabs(c - t) < snap)
						return t - c;
				}
				return 0.0f;
			};
			if (!(e->modifiers() & Qt::ControlModifier)) {
				dx += snapAxis(nx0, nx1, (float)W);
				dy += snapAxis(ny0, ny1, (float)H);
			}
			vec2 p;
			vec2_set(&p, startPos.x + dx, startPos.y + dy);
			obs_sceneitem_set_pos(it, &p);
		} else if (mode == Resize) {
			// esquina agarrada: 0 ↖ 1 ↗ 2 ↘ 3 ↙ ; la opuesta queda fija
			float w0 = bx1 - bx0, h0 = by1 - by0;
			if (w0 < 1 || h0 < 1)
				return;
			bool left = grabCorner == 0 || grabCorner == 3, top = grabCorner == 0 || grabCorner == 1;
			float ax = left ? bx1 : bx0, ay = top ? by1 : by0; // ancla
			float nw = std::max(8.0f, left ? ax - cx : cx - ax), nh = std::max(8.0f, top ? ay - cy : cy - ay);
			if (!(e->modifiers() & Qt::ShiftModifier)) { // proporcional salvo con Mayús
				float k = std::max(nw / w0, nh / h0);
				nw = w0 * k;
				nh = h0 * k;
			}
			obs_sceneitem_defer_update_begin(it);
			if (obs_sceneitem_get_bounds_type(it) != OBS_BOUNDS_NONE) {
				vec2 b;
				vec2_set(&b, startBounds.x * nw / w0, startBounds.y * nh / h0);
				obs_sceneitem_set_bounds(it, &b);
			} else {
				vec2 sc2;
				vec2_set(&sc2, startScale.x * nw / w0, startScale.y * nh / h0);
				obs_sceneitem_set_scale(it, &sc2);
			}
			obs_sceneitem_defer_update_end(it);
			obs_sceneitem_force_update_transform(it);
			// recolocar para que la esquina opuesta no se mueva
			float x0, y0, x1, y1;
			itemAabb(it, x0, y0, x1, y1);
			float curAx = left ? x1 : x0, curAy = top ? y1 : y0;
			vec2 p;
			obs_sceneitem_get_pos(it, &p);
			vec2_set(&p, p.x + (ax - curAx), p.y + (ay - curAy));
			obs_sceneitem_set_pos(it, &p);
		}
		pv_touch();
	}
	void mouseReleaseEvent(QMouseEvent *) override { mode = None; }
	void mouseDoubleClickEvent(QMouseEvent *e) override
	{
		if (e->button() == Qt::LeftButton && selected().id == 0)
			resetView(); // doble clic en vacío: volver a ver todo el lienzo
	}
	void wheelEvent(QWheelEvent *e) override
	{
		float f = e->angleDelta().y() > 0 ? 1.12f : 1.0f / 1.12f;
		zoom = std::clamp(zoom * f, 0.2f, 5.0f);
		e->accept();
	}
	void contextMenuEvent(QContextMenuEvent *e) override
	{
		QMenu m(this);
		ItemRef s = selected();
		obs_scene_t *sc = curScene();
		obs_sceneitem_t *it = sc && s.id ? obs_scene_find_sceneitem_by_id(sc, s.id) : nullptr;
		if (it) {
			const char *lays[][2] = {{"fit", "Ajustar al lienzo"}, {"fill", "Llenar 9:16"}, {"top3", "Arriba ⅓"},
						 {"bottom23", "Abajo ⅔"}, {"center", "Franja 16:9 centrada"}, {"reset", "Tamaño original"}};
			for (auto &l : lays) {
				int64_t id = s.id;
				std::string how = l[0];
				m.addAction(qs(l[1]), [id, how] {
					obs_scene_t *sc2 = curScene();
					if (obs_sceneitem_t *i2 = sc2 ? obs_scene_find_sceneitem_by_id(sc2, id) : nullptr)
						pv_layout(i2, how.c_str());
				});
			}
			m.addSeparator();
		}
		m.addAction(QStringLiteral("Ver todo el lienzo"), [this] { resetView(); });
		m.addAction(QStringLiteral("Acercar"), [this] { zoom = std::min(5.0f, zoom * 1.25f); });
		m.addAction(QStringLiteral("Alejar"), [this] { zoom = std::max(0.2f, zoom / 1.25f); });
		m.exec(e->globalPos());
	}

private:
	enum Mode { None, Move, Resize, Pan } mode = None;
	int grabCorner = 2;
	std::atomic<float> zoom{1.0f}, panX{0}, panY{0};
	float panX0 = 0, panY0 = 0;
	QPointF panStart;
	void resetView()
	{
		zoom = 1.0f;
		panX = 0;
		panY = 0;
	}
	obs_display_t *disp = nullptr;
	std::mutex selMx;
	ItemRef sel;
	vec2 startPos{}, startBounds{}, startScale{};
	float startX = 0, startY = 0, bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
	// geometría de la última vista (hilo de gráficos -> interfaz)
	std::atomic<float> offX{0}, offY{0}, scaleK{1};

	QSize pixelSize() const
	{
		qreal r = devicePixelRatioF();
		return QSize(std::max(1, (int)(width() * r)), std::max(1, (int)(height() * r)));
	}

	void createDisplay()
	{
		if (disp || g_exiting || !isVisible() || !windowHandle() || width() < 2 || height() < 2)
			return;
		QSize s = pixelSize();
		gs_init_data info = {};
		info.cx = (uint32_t)s.width();
		info.cy = (uint32_t)s.height();
		info.format = GS_BGRA;
		info.zsformat = GS_ZS_NONE;
#ifdef _WIN32
		info.window.hwnd = (HWND)winId();
#endif
		disp = obs_display_create(&info, 0x1a1414);
		if (disp)
			obs_display_add_draw_callback(disp, draw, this);
	}

	void toCanvas(QPointF p, float &cx, float &cy) const
	{
		qreal r = devicePixelRatioF();
		float k = scaleK.load();
		cx = (float)((p.x() * r - offX.load()) / k);
		cy = (float)((p.y() * r - offY.load()) / k);
	}

	int cornerAt(obs_sceneitem_t *it, QPointF p) const
	{
		float x0, y0, x1, y1;
		itemAabb(it, x0, y0, x1, y1);
		qreal r = devicePixelRatioF();
		float k = scaleK.load(), ox = offX.load(), oy = offY.load();
		const float cxs[4] = {x0, x1, x1, x0}, cys[4] = {y0, y0, y1, y1};
		for (int i = 0; i < 4; i++) {
			float sx = (cxs[i] * k + ox) / (float)r, sy = (cys[i] * k + oy) / (float)r;
			if (std::fabs((float)p.x() - sx) < 10 && std::fabs((float)p.y() - sy) < 10)
				return i;
		}
		return -1;
	}

	static obs_sceneitem_t *hitTest(obs_scene_t *sc, float x, float y)
	{
		struct H {
			float x, y;
			obs_sceneitem_t *hit;
		} h{x, y, nullptr};
		// recorre de abajo arriba: el último que contiene el punto es el de encima
		obs_scene_enum_items(
			sc,
			[](obs_scene_t *, obs_sceneitem_t *it, void *p) {
				H *h = static_cast<H *>(p);
				if (!obs_sceneitem_visible(it))
					return true;
				float x0, y0, x1, y1;
				itemAabb(it, x0, y0, x1, y1);
				if (h->x >= x0 && h->x <= x1 && h->y >= y0 && h->y <= y1 && (x1 - x0) > 1)
					h->hit = it;
				return true;
			},
			&h);
		return h.hit;
	}

	static void drawRect(float x, float y, float w, float h)
	{
		gs_render_start(true);
		gs_vertex2f(x, y);
		gs_vertex2f(x + w, y);
		gs_vertex2f(x, y + h);
		gs_vertex2f(x + w, y);
		gs_vertex2f(x + w, y + h);
		gs_vertex2f(x, y + h);
		gs_render_stop(GS_TRIS);
	}

	static void solid(uint32_t rgba, float x, float y, float w, float h)
	{
		gs_effect_t *e = obs_get_base_effect(OBS_EFFECT_SOLID);
		gs_eparam_t *c = gs_effect_get_param_by_name(e, "color");
		vec4 col;
		vec4_set(&col, ((rgba >> 24) & 0xff) / 255.0f, ((rgba >> 16) & 0xff) / 255.0f, ((rgba >> 8) & 0xff) / 255.0f,
			 (rgba & 0xff) / 255.0f);
		gs_effect_set_vec4(c, &col);
		while (gs_effect_loop(e, "Solid"))
			drawRect(x, y, w, h);
	}

	static void draw(void *data, uint32_t cx, uint32_t cy)
	{
		PvDisplay *self = static_cast<PvDisplay *>(data);
		obs_canvas_t *c = pv_canvas();
		if (!c || g_exiting || !obs_canvas_has_video(c))
			return;
		obs_video_info ovi;
		if (!obs_canvas_get_video_info(c, &ovi) || !ovi.base_width || !ovi.base_height)
			return;
		float W = (float)ovi.base_width, H = (float)ovi.base_height;
		// margen alrededor del lienzo (como OBS): lo que sobresale y sus asas siguen a la vista
		const float pad = 0.12f;
		float k = std::min((float)cx / (W * (1 + 2 * pad)), (float)cy / (H * (1 + 2 * pad))) * self->zoom.load();
		float x = ((float)cx - W * k) / 2 + self->panX.load(), y = ((float)cy - H * k) / 2 + self->panY.load();
		self->offX = x;
		self->offY = y;
		self->scaleK = k;

		gs_viewport_push();
		gs_projection_push();
		gs_set_viewport(0, 0, (int)cx, (int)cy);
		gs_ortho(-x / k, ((float)cx - x) / k, -y / k, ((float)cy - y) / k, -100.0f, 100.0f);
		solid(0x000000ff, 0, 0, W, H); // fondo del lienzo
		gs_rect clip = {(int)std::floor(x), (int)std::floor(y), (int)std::ceil(W * k), (int)std::ceil(H * k)};
		gs_set_scissor_rect(&clip); // el contenido se ve recortado al lienzo, como saldrá en el vídeo
		const bool prev = gs_set_linear_srgb(true);
		obs_canvas_render(c);
		gs_set_linear_srgb(prev);
		gs_set_scissor_rect(nullptr);
		float t1 = 1.0f / std::max(k, 0.01f);
		uint32_t edge = 0x5f6368ff; // borde del lienzo
		solid(edge, -t1, -t1, W + 2 * t1, t1);
		solid(edge, -t1, H, W + 2 * t1, t1);
		solid(edge, -t1, 0, t1, H);
		solid(edge, W, 0, t1, H);

		// caja de la fuente seleccionada: se dibuja aunque salga del lienzo
		ItemRef s = self->selected();
		obs_scene_t *sc = s.id ? curScene() : nullptr;
		obs_sceneitem_t *it = sc ? obs_scene_find_sceneitem_by_id(sc, s.id) : nullptr;
		if (it && obs_sceneitem_visible(it)) {
			float x0, y0, x1, y1;
			itemAabb(it, x0, y0, x1, y1);
			float t = 2.0f / std::max(k, 0.01f), hs = 12.0f / std::max(k, 0.01f);
			uint32_t col = obs_sceneitem_locked(it) ? 0x9aa0a6ff : 0xff7a1aff; // naranja de la marca
			solid(col, x0, y0, x1 - x0, t);
			solid(col, x0, y1 - t, x1 - x0, t);
			solid(col, x0, y0, t, y1 - y0);
			solid(col, x1 - t, y0, t, y1 - y0);
			if (!obs_sceneitem_locked(it)) { // asas en las 4 esquinas
				const float hx[4] = {x0, x1, x1, x0}, hy[4] = {y0, y0, y1, y1};
				for (int i = 0; i < 4; i++)
					solid(col, hx[i] - hs / 2, hy[i] - hs / 2, hs, hs);
			}
		}
		gs_projection_pop();
		gs_viewport_pop();
	}
};

// ---------------------------------------------------------------- ajustes de salidas

static void openSettings(QWidget *parent)
{
	pv_out_settings s;
	pv_out_get(&s);
	QDialog d(parent);
	d.setWindowTitle(QStringLiteral("PRO Vertical · ajustes"));
	auto *f = new QFormLayout(&d);
	auto *recK = new QSpinBox(&d);
	recK->setRange(0, 100000);
	recK->setSuffix(QStringLiteral(" kbps"));
	recK->setSpecialValueText(QStringLiteral("Calidad constante (recomendado)"));
	recK->setValue(s.rec_kbps);
	auto *strK = new QSpinBox(&d);
	strK->setRange(500, 50000);
	strK->setSuffix(QStringLiteral(" kbps"));
	strK->setValue(s.str_kbps);
	auto *server = new QLineEdit(qs(s.server), &d);
	server->setPlaceholderText(QStringLiteral("rtmp://… (servidor de la transmisión vertical)"));
	auto *key = new QLineEdit(&d);
	key->setEchoMode(QLineEdit::Password);
	key->setPlaceholderText(s.has_key ? QStringLiteral("(guardada; escribe para cambiarla)") : QStringLiteral("clave de transmisión"));
	auto *dir = new QLineEdit(qs(s.rec_dir), &d);
	dir->setPlaceholderText(QStringLiteral("(la carpeta de grabación de OBS)"));
	auto *browse = new QPushButton(QStringLiteral("…"), &d);
	QObject::connect(browse, &QPushButton::clicked, &d, [&] {
		QString p = QFileDialog::getExistingDirectory(&d, QStringLiteral("Carpeta de las grabaciones verticales"), dir->text());
		if (!p.isEmpty())
			dir->setText(p);
	});
	auto *dirRow = new QHBoxLayout;
	dirRow->addWidget(dir);
	dirRow->addWidget(browse);
	auto *withRec = new QCheckBox(QStringLiteral("Grabar también en vertical al iniciar la grabación de OBS"), &d);
	withRec->setChecked(s.with_main_rec);
	auto *withStr = new QCheckBox(QStringLiteral("Transmitir también en vertical al iniciar la transmisión de OBS"), &d);
	withStr->setChecked(s.with_main_str);
	auto *follow = new QCheckBox(QStringLiteral("Seguir a la escena principal cuando haya una vertical con el mismo nombre"), &d);
	follow->setChecked(pv_follow_names());
	f->addRow(QStringLiteral("Grabación"), recK);
	f->addRow(QStringLiteral("Carpeta"), dirRow);
	f->addRow(QStringLiteral("Transmisión"), strK);
	f->addRow(QStringLiteral("Servidor"), server);
	f->addRow(QStringLiteral("Clave"), key);
	f->addRow(withRec);
	f->addRow(withStr);
	f->addRow(follow);
	auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
	QObject::connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
	QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
	f->addRow(bb);
	if (d.exec() != QDialog::Accepted)
		return;
	s.rec_kbps = recK->value();
	s.str_kbps = strK->value();
	snprintf(s.server, sizeof(s.server), "%s", server->text().trimmed().toUtf8().constData());
	snprintf(s.rec_dir, sizeof(s.rec_dir), "%s", dir->text().trimmed().toUtf8().constData());
	s.with_main_rec = withRec->isChecked();
	s.with_main_str = withStr->isChecked();
	pv_out_set(&s);
	pv_set_follow_names(follow->isChecked());
	if (!key->text().isEmpty()) {
		QByteArray k = key->text().toUtf8();
		pv_out_set_key(k.constData());
		k.fill('\0');
		key->clear();
	}
}

// ---------------------------------------------------------------- panel «PRO Vertical» (vista previa + controles)

static QPointer<PvDisplay> g_display;

static QString fmtTime(uint64_t ns)
{
	uint64_t s = ns / 1000000000ULL;
	return QString::asprintf("%02llu:%02llu:%02llu", (unsigned long long)(s / 3600), (unsigned long long)(s / 60 % 60),
				 (unsigned long long)(s % 60));
}

class PvPreviewPane : public QWidget {
public:
	PvPreviewPane()
	{
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(4, 4, 4, 4);
		v->setSpacing(4);
		display = new PvDisplay(this);
		g_display = display;
		v->addWidget(display, 1);
		info = new QLabel(this);
		info->setWordWrap(true);
		info->setStyleSheet(QStringLiteral("color:#9aa0a6;font-size:11px"));
		v->addWidget(info);
		auto *bar = new QHBoxLayout;
		bar->setSpacing(4);
		power = new QPushButton(this);
		rec = new QPushButton(this);
		str = new QPushButton(this);
		auto *cfg = new QToolButton(this);
		cfg->setText(QStringLiteral("⚙"));
		cfg->setToolTip(QStringLiteral("Ajustes de grabación y transmisión vertical"));
		for (QPushButton *b : {power, rec, str})
			b->setMinimumHeight(28);
		bar->addWidget(power);
		bar->addWidget(rec);
		bar->addWidget(str);
		bar->addStretch(1);
		bar->addWidget(cfg);
		v->addLayout(bar);
		connect(power, &QPushButton::clicked, this, [] { pv_set_enabled(!pv_enabled()); });
		connect(rec, &QPushButton::clicked, this, [] { pv_rec_active() ? pv_rec_stop() : (void)pv_rec_start(); });
		connect(str, &QPushButton::clicked, this, [] { pv_str_active() ? pv_str_stop() : (void)pv_str_start(); });
		connect(cfg, &QToolButton::clicked, this, [this] { openSettings(this); });
		auto *t = new QTimer(this);
		connect(t, &QTimer::timeout, this, [this] { refresh(); });
		t->start(500);
		refresh();
	}

private:
	PvDisplay *display;
	QLabel *info;
	QPushButton *power, *rec, *str;

	void refresh()
	{
		bool on = pv_enabled(), ready = pv_ready();
		power->setText(on ? QStringLiteral("⏻ Activo") : QStringLiteral("⏻ Activar vertical"));
		power->setStyleSheet(on ? QStringLiteral("QPushButton{background:#2e7d32;color:white;border-radius:4px;padding:0 10px}")
				       : QStringLiteral("QPushButton{background:#ff7a1a;color:white;border-radius:4px;padding:0 10px}"));
		rec->setEnabled(ready);
		str->setEnabled(ready);
		bool r = pv_rec_active(), s = pv_str_active();
		rec->setText(r ? QStringLiteral("■ ") + fmtTime(pv_rec_elapsed_ns()) : QStringLiteral("● Grabar"));
		str->setText(s ? QStringLiteral("■ ") + fmtTime(pv_str_elapsed_ns()) : QStringLiteral("▶ Directo"));
		rec->setStyleSheet(r ? QStringLiteral("QPushButton{background:#c62828;color:white;border-radius:4px;padding:0 10px}") : QString());
		str->setStyleSheet(s ? QStringLiteral("QPushButton{background:#c62828;color:white;border-radius:4px;padding:0 10px}") : QString());
		uint32_t w, h;
		pv_canvas_size(&w, &h);
		QString line = on ? QStringLiteral("%1×%2 · %3 · %4").arg(w).arg(h).arg(qs(pv_current_scene()), qs(pv_status_text()))
				  : QStringLiteral("PRO Vertical está apagado. Actívalo para tener un lienzo 9:16 a la vez que el horizontal.");
		const char *m = pv_out_message();
		if (m && *m)
			line += QStringLiteral("\n") + qs(m);
		if (info->text() != line)
			info->setText(line);
	}
};

// ---------------------------------------------------------------- panel «Escenas verticales»

class PvScenesPane : public QWidget {
public:
	PvScenesPane()
	{
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(4, 4, 4, 4);
		list = new QListWidget(this);
		v->addWidget(list, 1);
		auto *bar = new QHBoxLayout;
		auto mk = [&](const QString &t, const QString &tip) {
			auto *b = new QToolButton(this);
			b->setText(t);
			b->setToolTip(tip);
			bar->addWidget(b);
			return b;
		};
		auto *add = mk(QStringLiteral("+"), QStringLiteral("Nueva escena vertical"));
		auto *del = mk(QStringLiteral("−"), QStringLiteral("Quitar la escena vertical"));
		auto *ren = mk(QStringLiteral("✎"), QStringLiteral("Renombrar"));
		auto *link = mk(QStringLiteral("🔗"), QStringLiteral("Enlazar con la escena principal actual: al cambiar la principal (a mano, el Director o JARVIS) el vertical cambia a esta"));
		auto *from = mk(QStringLiteral("⇩"), QStringLiteral("Crear una escena vertical desde la escena principal actual, con sus mismas fuentes, y enlazarla"));
		bar->addStretch(1);
		v->addLayout(bar);
		connect(list, &QListWidget::itemClicked, this, [](QListWidgetItem *it) {
			pv_switch_scene(it->data(Qt::UserRole).toString().toUtf8().constData(), true);
		});
		connect(add, &QToolButton::clicked, this, [this] {
			bool ok = false;
			QString n = QInputDialog::getText(this, QStringLiteral("Nueva escena vertical"), QStringLiteral("Nombre"),
							  QLineEdit::Normal, QStringLiteral("Vertical"), &ok);
			if (ok && !n.trimmed().isEmpty())
				pv_add_scene(n.trimmed().toUtf8().constData());
		});
		connect(del, &QToolButton::clicked, this, [this] {
			auto *it = list->currentItem();
			if (!it)
				return;
			QString n = it->data(Qt::UserRole).toString();
			if (QMessageBox::question(this, QStringLiteral("Quitar escena"),
						  QStringLiteral("¿Quitar la escena vertical «%1»? Las fuentes no se borran.").arg(n)) ==
			    QMessageBox::Yes)
				pv_remove_scene(n.toUtf8().constData());
		});
		connect(ren, &QToolButton::clicked, this, [this] {
			auto *it = list->currentItem();
			if (!it)
				return;
			QString old = it->data(Qt::UserRole).toString();
			bool ok = false;
			QString n = QInputDialog::getText(this, QStringLiteral("Renombrar"), QStringLiteral("Nombre"), QLineEdit::Normal, old, &ok);
			if (ok && !n.trimmed().isEmpty() && n != old)
				pv_rename_scene(old.toUtf8().constData(), n.trimmed().toUtf8().constData());
		});
		connect(link, &QToolButton::clicked, this, [this] { linkCurrent(); });
		connect(from, &QToolButton::clicked, this, [this] { fromMain(); });
		auto *t = new QTimer(this);
		connect(t, &QTimer::timeout, this, [this] { refresh(); });
		t->start(400);
		refresh();
	}

private:
	QListWidget *list;
	std::string sig;

	static std::string mainScene()
	{
		obs_source_t *m = obs_frontend_get_current_scene();
		std::string n = m ? obs_source_get_name(m) : "";
		obs_source_release(m);
		return n;
	}

	void linkCurrent()
	{
		auto *it = list->currentItem();
		std::string m = mainScene();
		if (!it || m.empty())
			return;
		QString v = it->data(Qt::UserRole).toString();
		pv_link_set(m.c_str(), v.toUtf8().constData());
		QMessageBox::information(this, QStringLiteral("Escena enlazada"),
					 QStringLiteral("Cuando la escena principal sea «%1», el vertical mostrará «%2».").arg(qs(m.c_str()), v));
	}

	void fromMain()
	{
		if (!pv_ready())
			return;
		obs_source_t *m = obs_frontend_get_current_scene();
		if (!m)
			return;
		std::string name = obs_source_get_name(m);
		pv_add_scene(name.c_str()); // crea (con nombre único) y cambia a ella
		std::string vname = pv_current_scene();
		obs_scene_t *ms = obs_scene_from_source(m);
		struct Ctx {
			std::vector<obs_source_t *> srcs;
		} ctx;
		obs_scene_enum_items(
			ms,
			[](obs_scene_t *, obs_sceneitem_t *it, void *p) {
				if (obs_sceneitem_visible(it))
					static_cast<Ctx *>(p)->srcs.push_back(obs_source_get_ref(obs_sceneitem_get_source(it)));
				return true;
			},
			&ctx);
		for (obs_source_t *s : ctx.srcs) {
			const char *id = obs_source_get_unversioned_id(s);
			bool cam = id && (strcmp(id, "dshow_input") == 0 || strcmp(id, "av_capture_input") == 0);
			pv_add_source(vname.c_str(), s, cam ? "top3" : "fit"); // las mismas fuentes: no se abren capturas nuevas
			obs_source_release(s);
		}
		pv_link_set(name.c_str(), vname.c_str());
		obs_source_release(m);
	}

	void refresh()
	{
		std::string s = std::to_string(pv_revision()) + "|" + pv_current_scene();
		std::vector<std::string> names;
		pv_enum_scenes(
			[](void *p, obs_source_t *src) {
				static_cast<std::vector<std::string> *>(p)->push_back(obs_source_get_name(src));
				return true;
			},
			&names);
		for (auto &n : names)
			s += "|" + n;
		std::string m = mainScene();
		s += "#" + m;
		if (s == sig)
			return;
		sig = s;
		QSignalBlocker b(list);
		list->clear();
		std::string linked = pv_link_get(m.c_str());
		for (auto &n : names) {
			QString label = qs(n.c_str());
			if (!linked.empty() && linked == n)
				label += QStringLiteral("   🔗 ") + qs(m.c_str());
			auto *it = new QListWidgetItem(label, list);
			it->setData(Qt::UserRole, qs(n.c_str()));
			if (n == pv_current_scene())
				list->setCurrentItem(it);
		}
		setEnabled(pv_ready());
	}
};

// ---------------------------------------------------------------- panel «Fuentes verticales»

class PvSourcesPane : public QWidget {
public:
	PvSourcesPane()
	{
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(4, 4, 4, 4);
		list = new QListWidget(this);
		v->addWidget(list, 1);
		auto *bar = new QHBoxLayout;
		auto mk = [&](const QString &t, const QString &tip) {
			auto *b = new QToolButton(this);
			b->setText(t);
			b->setToolTip(tip);
			bar->addWidget(b);
			return b;
		};
		add = mk(QStringLiteral("+"), QStringLiteral("Añadir fuente (las existentes se comparten sin abrir otra captura)"));
		auto *del = mk(QStringLiteral("−"), QStringLiteral("Quitar de esta escena vertical (la fuente no se borra)"));
		auto *props = mk(QStringLiteral("⚙"), QStringLiteral("Propiedades"));
		auto *filt = mk(QStringLiteral("⧉"), QStringLiteral("Filtros"));
		auto *up = mk(QStringLiteral("▲"), QStringLiteral("Subir"));
		auto *down = mk(QStringLiteral("▼"), QStringLiteral("Bajar"));
		auto *lay = mk(QStringLiteral("▦"), QStringLiteral("Colocar"));
		lay->setPopupMode(QToolButton::InstantPopup);
		auto *crop = mk(QStringLiteral("✂"), QStringLiteral("Recortar"));
		bar->addStretch(1);
		v->addLayout(bar);

		connect(add, &QToolButton::clicked, this, [this] { addDialog(); });
		auto *layMenu = new QMenu(lay);
		const char *ids[][2] = {{"fill", "Llenar 9:16"}, {"fit", "Ajustar"}, {"top3", "Cámara arriba (⅓)"},
					{"bottom23", "Juego abajo (⅔)"}, {"top", "Mitad de arriba"}, {"bottom", "Mitad de abajo"},
					{"center", "Franja 16:9 centrada"}, {"pip_tl", "Esquina ↖"}, {"pip_tr", "Esquina ↗"},
					{"pip_bl", "Esquina ↙"}, {"pip_br", "Esquina ↘"}, {"reset", "Tamaño original"}};
		for (auto &l : ids) {
			std::string how = l[0];
			layMenu->addAction(qs(l[1]), this, [this, how] {
				if (obs_sceneitem_t *it = selectedItem())
					pv_layout(it, how.c_str());
			});
		}
		lay->setMenu(layMenu);

		connect(list, &QListWidget::currentRowChanged, this, [this] {
			if (g_display)
				g_display->select(currentId());
		});
		connect(list, &QListWidget::itemChanged, this, [this](QListWidgetItem *li) {
			if (obs_sceneitem_t *it = findItem(li->data(Qt::UserRole).toLongLong()))
				obs_sceneitem_set_visible(it, li->checkState() == Qt::Checked);
		});
		connect(list, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *) { openProps(); });
		connect(del, &QToolButton::clicked, this, [this] {
			if (obs_sceneitem_t *it = selectedItem()) {
				obs_sceneitem_remove(it);
				pv_touch();
			}
		});
		connect(props, &QToolButton::clicked, this, [this] { openProps(); });
		connect(filt, &QToolButton::clicked, this, [this] {
			if (obs_sceneitem_t *it = selectedItem())
				obs_frontend_open_source_filters(obs_sceneitem_get_source(it));
		});
		connect(up, &QToolButton::clicked, this, [this] { move(OBS_ORDER_MOVE_UP); });
		connect(down, &QToolButton::clicked, this, [this] { move(OBS_ORDER_MOVE_DOWN); });
		connect(crop, &QToolButton::clicked, this, [this] { cropDialog(); });
		if (g_display)
			g_display->onSelect = [this](int64_t id) { selectRow(id); };
		auto *t = new QTimer(this);
		connect(t, &QTimer::timeout, this, [this] { refresh(); });
		t->start(300);
		refresh();
	}

private:
	QListWidget *list;
	QToolButton *add;
	std::string sig;

	int64_t currentId() const
	{
		auto *li = list->currentItem();
		return li ? li->data(Qt::UserRole).toLongLong() : 0;
	}
	static obs_sceneitem_t *findItem(int64_t id)
	{
		obs_scene_t *sc = curScene();
		return sc && id ? obs_scene_find_sceneitem_by_id(sc, id) : nullptr;
	}
	obs_sceneitem_t *selectedItem() const { return findItem(currentId()); }

	void selectRow(int64_t id)
	{
		for (int i = 0; i < list->count(); i++)
			if (list->item(i)->data(Qt::UserRole).toLongLong() == id) {
				QSignalBlocker b(list);
				list->setCurrentRow(i);
				return;
			}
		list->setCurrentRow(-1);
	}

	void openProps()
	{
		if (obs_sceneitem_t *it = selectedItem())
			obs_frontend_open_source_properties(obs_sceneitem_get_source(it));
	}

	void move(enum obs_order_movement m)
	{
		if (obs_sceneitem_t *it = selectedItem()) {
			obs_sceneitem_set_order(it, m);
			pv_touch();
		}
	}

	void cropDialog()
	{
		obs_sceneitem_t *it = selectedItem();
		if (!it)
			return;
		obs_sceneitem_crop c;
		obs_sceneitem_get_crop(it, &c);
		QDialog d(this);
		d.setWindowTitle(QStringLiteral("Recortar fuente"));
		auto *f = new QFormLayout(&d);
		QSpinBox *sb[4];
		const char *lab[4] = {"Izquierda", "Arriba", "Derecha", "Abajo"};
		int val[4] = {c.left, c.top, c.right, c.bottom};
		for (int i = 0; i < 4; i++) {
			sb[i] = new QSpinBox(&d);
			sb[i]->setRange(0, 8192);
			sb[i]->setSuffix(QStringLiteral(" px"));
			sb[i]->setValue(val[i]);
			f->addRow(qs(lab[i]), sb[i]);
			connect(sb[i], qOverload<int>(&QSpinBox::valueChanged), &d, [it, &sb] {
				obs_sceneitem_crop n{sb[0]->value(), sb[1]->value(), sb[2]->value(), sb[3]->value()};
				obs_sceneitem_set_crop(it, &n); // se ve al momento en la vista previa
			});
		}
		auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
		connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
		connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
		f->addRow(bb);
		if (d.exec() != QDialog::Accepted)
			obs_sceneitem_set_crop(it, &c); // cancelar = como estaba
		pv_touch();
	}

	// Ventana para añadir: buscador + lista (cámaras primero). Las existentes se COMPARTEN (no se abre otra captura).
	void addDialog()
	{
		if (!pv_ready())
			return;
		struct Src {
			std::string name, id;
			bool cam;
		};
		std::vector<Src> srcs;
		obs_enum_sources(
			[](void *p, obs_source_t *src) {
				uint32_t f = obs_source_get_output_flags(src);
				if (!(f & OBS_SOURCE_VIDEO) && !(f & OBS_SOURCE_AUDIO))
					return true;
				const char *id = obs_source_get_unversioned_id(src);
				bool cam = id && (strcmp(id, "dshow_input") == 0 || strcmp(id, "av_capture_input") == 0 ||
						  strcmp(id, "v4l2_input") == 0);
				static_cast<std::vector<Src> *>(p)->push_back({obs_source_get_name(src), id ? id : "", cam});
				return true;
			},
			&srcs);
		std::stable_sort(srcs.begin(), srcs.end(), [](const Src &a, const Src &b) {
			if (a.cam != b.cam)
				return a.cam;
			return QString::localeAwareCompare(qs(a.name.c_str()), qs(b.name.c_str())) < 0;
		});
		QDialog d(this);
		d.setWindowTitle(QStringLiteral("Añadir fuente al vertical"));
		d.resize(420, 460);
		auto *v = new QVBoxLayout(&d);
		auto *hint = new QLabel(QStringLiteral("Las fuentes que ya tienes se comparten: la cámara o el juego no se abren dos veces."), &d);
		hint->setWordWrap(true);
		hint->setStyleSheet(QStringLiteral("color:#9aa0a6"));
		v->addWidget(hint);
		auto *search = new QLineEdit(&d);
		search->setPlaceholderText(QStringLiteral("Buscar…"));
		search->setClearButtonEnabled(true);
		v->addWidget(search);
		auto *lst = new QListWidget(&d);
		for (auto &sr : srcs) {
			const char *disp = obs_source_get_display_name(sr.id.c_str());
			auto *li = new QListWidgetItem((sr.cam ? QStringLiteral("📷  ") : QStringLiteral("      ")) + qs(sr.name.c_str()) +
							       QStringLiteral("   —   ") + qs(disp ? disp : sr.id.c_str()),
						       lst);
			li->setData(Qt::UserRole, qs(sr.name.c_str()));
		}
		if (lst->count())
			lst->setCurrentRow(0);
		v->addWidget(lst, 1);
		auto *where = new QComboBox(&d);
		const char *lays[][2] = {{"auto", "Colocación automática (cámara arriba ⅓, lo demás ajustado)"}, {"fill", "Llenar 9:16"},
					 {"fit", "Ajustar"}, {"top3", "Arriba ⅓"}, {"bottom23", "Abajo ⅔"}, {"top", "Mitad de arriba"},
					 {"bottom", "Mitad de abajo"}, {"pip_tr", "Esquina ↗"}, {"pip_br", "Esquina ↘"}};
		for (auto &l : lays)
			where->addItem(qs(l[1]), qs(l[0]));
		v->addWidget(where);
		auto *row = new QHBoxLayout;
		auto *nw = new QPushButton(QStringLiteral("Nueva fuente…"), &d);
		auto *ok = new QPushButton(QStringLiteral("Añadir"), &d);
		auto *cancel = new QPushButton(QStringLiteral("Cancelar"), &d);
		ok->setDefault(true);
		row->addWidget(nw);
		row->addStretch(1);
		row->addWidget(cancel);
		row->addWidget(ok);
		v->addLayout(row);
		connect(search, &QLineEdit::textChanged, &d, [lst](const QString &t) {
			for (int i = 0; i < lst->count(); i++)
				lst->item(i)->setHidden(!t.isEmpty() && !lst->item(i)->text().contains(t, Qt::CaseInsensitive));
		});
		connect(cancel, &QPushButton::clicked, &d, &QDialog::reject);
		connect(ok, &QPushButton::clicked, &d, &QDialog::accept);
		connect(lst, &QListWidget::itemDoubleClicked, &d, &QDialog::accept);
		bool wantNew = false;
		connect(nw, &QPushButton::clicked, &d, [&] {
			wantNew = true;
			d.reject();
		});
		int r = d.exec();
		if (wantNew) {
			newSourceDialog();
			return;
		}
		auto *li = lst->currentItem();
		if (r != QDialog::Accepted || !li || li->isHidden())
			return;
		std::string name = li->data(Qt::UserRole).toString().toUtf8().constData();
		std::string how = where->currentData().toString().toUtf8().constData();
		obs_source_t *src = obs_get_source_by_name(name.c_str());
		if (!src)
			return;
		if (how == "auto") {
			const char *id = obs_source_get_unversioned_id(src);
			how = id && strcmp(id, "dshow_input") == 0 ? "top3" : "fit";
		}
		obs_sceneitem_t *it = pv_add_source(pv_current_scene(), src, how.c_str());
		obs_source_release(src);
		if (it) {
			pv_touch();
			if (g_display)
				g_display->select(obs_sceneitem_get_id(it));
		}
	}

	void newSourceDialog()
	{
		QDialog d(this);
		d.setWindowTitle(QStringLiteral("Nueva fuente vertical"));
		auto *f = new QFormLayout(&d);
		auto *type = new QComboBox(&d);
		const char *id = nullptr;
		std::vector<std::pair<QString, QString>> types;
		for (size_t i = 0; obs_enum_input_types(i, &id); i++) {
			uint32_t caps = obs_get_source_output_flags(id);
			if (caps & OBS_SOURCE_CAP_DISABLED || caps & OBS_SOURCE_DEPRECATED)
				continue;
			const char *disp = obs_source_get_display_name(id);
			types.push_back({qs(disp ? disp : id), qs(id)});
		}
		std::sort(types.begin(), types.end(), [](auto &a, auto &b) { return QString::localeAwareCompare(a.first, b.first) < 0; });
		for (auto &t : types)
			type->addItem(t.first, t.second);
		auto *name = new QLineEdit(&d);
		auto syncName = [type, name] { name->setText(type->currentText()); };
		connect(type, qOverload<int>(&QComboBox::currentIndexChanged), &d, syncName);
		syncName();
		f->addRow(QStringLiteral("Tipo"), type);
		f->addRow(QStringLiteral("Nombre"), name);
		auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
		connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
		connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
		f->addRow(bb);
		if (d.exec() != QDialog::Accepted || name->text().trimmed().isEmpty())
			return;
		QString base = name->text().trimmed(), nm = base;
		for (int k = 2; true; k++) {
			obs_source_t *ex = obs_get_source_by_name(nm.toUtf8().constData());
			if (!ex)
				break;
			obs_source_release(ex);
			nm = QStringLiteral("%1 %2").arg(base).arg(k);
		}
		std::string tid = type->currentData().toString().toUtf8().constData();
		obs_source_t *src = obs_source_create(tid.c_str(), nm.toUtf8().constData(), nullptr, nullptr);
		if (!src)
			return;
		obs_sceneitem_t *it = pv_add_source(pv_current_scene(), src, tid == "dshow_input" ? "top3" : "fit");
		obs_source_release(src);
		if (it)
			obs_frontend_open_source_properties(obs_sceneitem_get_source(it));
	}

	void refresh()
	{
		obs_scene_t *sc = curScene();
		struct Row {
			int64_t id;
			std::string name;
			bool vis, lock;
		};
		std::vector<Row> rows;
		if (sc)
			obs_scene_enum_items(
				sc,
				[](obs_scene_t *, obs_sceneitem_t *it, void *p) {
					static_cast<std::vector<Row> *>(p)->push_back(
						{obs_sceneitem_get_id(it), obs_source_get_name(obs_sceneitem_get_source(it)),
						 obs_sceneitem_visible(it), obs_sceneitem_locked(it)});
					return true;
				},
				&rows);
		std::string s = pv_current_scene();
		for (auto &r : rows)
			s += "|" + std::to_string(r.id) + r.name + (r.vis ? "v" : "h") + (r.lock ? "l" : "u");
		if (s == sig)
			return;
		sig = s;
		int64_t keep = currentId();
		QSignalBlocker b(list);
		list->clear();
		for (auto it = rows.rbegin(); it != rows.rend(); ++it) { // arriba = encima, como en OBS
			auto *li = new QListWidgetItem(qs(it->name.c_str()) + (it->lock ? QStringLiteral("  🔒") : QString()), list);
			li->setData(Qt::UserRole, (qlonglong)it->id);
			li->setFlags(li->flags() | Qt::ItemIsUserCheckable);
			li->setCheckState(it->vis ? Qt::Checked : Qt::Unchecked);
			if (it->id == keep)
				list->setCurrentItem(li);
		}
		setEnabled(pv_ready());
	}
};

// ---------------------------------------------------------------- panel «Transiciones verticales»

class PvTransitionsPane : public QWidget {
public:
	PvTransitionsPane()
	{
		auto *f = new QFormLayout(this);
		f->setContentsMargins(6, 6, 6, 6);
		combo = new QComboBox(this);
		fill(); /* puede estar vacía: OBS carga sus transiciones después de nuestro plugin; se rellena luego */
		dur = new QSpinBox(this);
		dur->setRange(0, 10000);
		dur->setSingleStep(50);
		dur->setSuffix(QStringLiteral(" ms"));
		auto *props = new QPushButton(QStringLiteral("Propiedades de la transición"), this);
		f->addRow(QStringLiteral("Transición"), combo);
		f->addRow(QStringLiteral("Duración"), dur);
		f->addRow(props);
		sync();
		connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { apply(); });
		connect(dur, qOverload<int>(&QSpinBox::valueChanged), this, [this] { apply(); });
		connect(props, &QPushButton::clicked, this, [] {
			if (obs_source_t *t = pv_transition())
				if (obs_source_configurable(t))
					obs_frontend_open_source_properties(t);
		});
		auto *t = new QTimer(this);
		connect(t, &QTimer::timeout, this, [this] {
			setEnabled(pv_ready());
			if (combo->count() == 0) {
				fill();
				sync();
			}
		});
		t->start(1000);
	}
	void fill()
	{
		QSignalBlocker b(combo);
		combo->clear();
		const char *id = nullptr;
		for (size_t i = 0; obs_enum_transition_types(i, &id); i++) {
			uint32_t caps = obs_get_source_output_flags(id);
			if (caps & OBS_SOURCE_CAP_DISABLED || caps & OBS_SOURCE_DEPRECATED)
				continue;
			const char *disp = obs_source_get_display_name(id);
			combo->addItem(qs(disp ? disp : id), qs(id));
		}
	}

private:
	QComboBox *combo;
	QSpinBox *dur;
	void sync()
	{
		QSignalBlocker a(combo), b(dur);
		int i = combo->findData(qs(pv_transition_id()));
		if (i >= 0)
			combo->setCurrentIndex(i);
		dur->setValue(pv_transition_ms());
	}
	void apply() { pv_set_transition(combo->currentData().toString().toUtf8().constData(), dur->value()); }
};

// ---------------------------------------------------------------- registro

// Un solo panel de OBS («PRO Vertical») con todo dentro: vista previa y controles arriba; escenas, fuentes y
// transiciones verticales abajo. Se puede acoplar donde quieras o dejar flotando, como cualquier panel de OBS.
static QWidget *column(const QString &title, QWidget *body, QWidget *parent)
{
	auto *w = new QWidget(parent);
	auto *v = new QVBoxLayout(w);
	v->setContentsMargins(0, 0, 0, 0);
	v->setSpacing(2);
	auto *t = new QLabel(title, w);
	t->setStyleSheet(QStringLiteral("font-weight:600;padding:2px 4px;border-bottom:2px solid #ff7a1a"));
	v->addWidget(t);
	v->addWidget(body, 1);
	return w;
}

class PvMainPanel : public QWidget {
public:
	PvMainPanel()
	{
		setObjectName(QStringLiteral("proVertical"));
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(0, 0, 0, 0);
		auto *split = new QSplitter(Qt::Vertical, this);
		split->addWidget(new PvPreviewPane());
		auto *bottom = new QSplitter(Qt::Horizontal, split);
		bottom->addWidget(column(QStringLiteral("Escenas verticales"), new PvScenesPane(), bottom));
		bottom->addWidget(column(QStringLiteral("Fuentes verticales"), new PvSourcesPane(), bottom));
		bottom->addWidget(column(QStringLiteral("Transiciones"), new PvTransitionsPane(), bottom));
		bottom->setStretchFactor(0, 1);
		bottom->setStretchFactor(1, 2);
		bottom->setStretchFactor(2, 1);
		split->addWidget(bottom);
		split->setStretchFactor(0, 3);
		split->setStretchFactor(1, 1);
		v->addWidget(split);
		setMinimumWidth(360);
	}
};

extern "C" void pv_ui_init(void)
{
	obs_frontend_add_dock_by_id("pro-vertical", "PRO Vertical", new PvMainPanel());
	blog(LOG_INFO, "[ai-viral-clips] PRO Vertical: panel único registrado (vista previa, escenas, fuentes, transiciones)");
}

extern "C" void pv_ui_event(enum obs_frontend_event event)
{
	/* SCRIPTING_SHUTDOWN llega al empezar el cierre, antes de que OBS borre escenas y lienzos (ClearSceneData):
	 * la vista previa deja de dibujar ya. Los fallos al cerrar del 2026-12-12 ocurrían dentro de ClearSceneData. */
	if (event == OBS_FRONTEND_EVENT_SCRIPTING_SHUTDOWN || event == OBS_FRONTEND_EVENT_EXIT) {
		g_exiting = true;
		if (g_display)
			g_display->destroyDisplay(); // antes de soltar el lienzo y de que OBS cierre los gráficos
	}
}
