/*
 * AI Viral Clips — herramientas de captura (GPL-2.0-or-later)
 *
 * 1) Ocultar OBS de la captura: marca las ventanas de OBS con WDA_EXCLUDEFROMCAPTURE (Windows 10 2004+)
 *    para que "Captura de pantalla" no muestre OBS dentro de OBS (efecto espejo infinito).
 * 2) Filtro "Encuadre automático de vídeo": sobre una captura de ventana o de pantalla, detecta la zona
 *    donde se reproduce el vídeo (YouTube, Twitch, Kick, un reproductor...) por su movimiento y recorta
 *    solo esa zona, a 16:9 y a tamaño fijo para que la escena no salte.
 * 3) Vídeo de YouTube por enlace: crea una fuente de navegador con el reproductor oficial incrustado
 *    (servido por el Panel del Creador), sin la interfaz de la página.
 */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include "compat/mingw-msvc-intrin.h"
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <util/dstr.h>
#include <util/platform.h>
#include <math.h>
#include <string.h>

#include "aivc-capture.h"

#define T(s) obs_module_text(s)

/* ------------------------------------------------------------------ */
/* 1) Ocultar OBS de la captura                                         */
/* ------------------------------------------------------------------ */

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif
#ifndef WDA_NONE
#define WDA_NONE 0x00000000
#endif

static bool hide_enabled = true;
static bool hide_applied = false;
static float hide_timer = 0.0f;

#ifdef _WIN32
static BOOL CALLBACK hide_enum_cb(HWND hwnd, LPARAM lp)
{
	DWORD pid = 0;
	GetWindowThreadProcessId(hwnd, &pid);
	if (pid != GetCurrentProcessId() || !IsWindowVisible(hwnd))
		return TRUE;
	DWORD want = (DWORD)lp, cur = 0;
	if (GetWindowDisplayAffinity(hwnd, &cur) && cur != want)
		SetWindowDisplayAffinity(hwnd, want);
	return TRUE;
}
#endif

static void hide_apply(bool on)
{
#ifdef _WIN32
	EnumWindows(hide_enum_cb, (LPARAM)(on ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE));
#endif
	hide_applied = on;
}

void aivc_capture_set_hide(bool on)
{
	if (hide_enabled != on || hide_applied != on) {
		hide_enabled = on;
		hide_apply(on);
		blog(LOG_INFO, "[ai-viral-clips] Ocultar OBS de la captura: %s", on ? "activado" : "desactivado");
	}
}

void aivc_capture_tick(float seconds)
{
	/* ventanas nuevas (diálogos, paneles flotantes, proyectores) cada 1,5 s */
	hide_timer += seconds;
	if (hide_timer < 1.5f)
		return;
	hide_timer = 0.0f;
	if (hide_enabled)
		hide_apply(true);
}

/* ------------------------------------------------------------------ */
/* 2) Filtro de encuadre automático                                     */
/* ------------------------------------------------------------------ */

#define SW 192
#define SH 108

struct scrop {
	obs_source_t *ctx;
	gs_effect_t *effect;
	gs_eparam_t *p_mul, *p_add;
	gs_texrender_t *small;
	gs_stagesurf_t *stage;
	bool staged;
	uint8_t prev[SW * SH];
	float act[SW * SH];
	bool have_prev;
	int samples;
	float t_sample;

	uint32_t cx, cy;      /* tamaño de la fuente */
	float x, y, w, h;     /* encuadre actual (px de la fuente, suavizado) */
	float tx, ty, tw, th; /* encuadre objetivo */
	float ctx_, cty, ctw, cth; /* candidato pendiente de confirmar */
	int stable;
	bool initialized;

	/* ajustes */
	bool automatic, lock, fixed_out, force169;
	int out_w, out_h;
	int trim_l, trim_t, trim_r, trim_b;
	int threshold;
	char status[160];
};

static const char *scrop_name(void *u)
{
	UNUSED_PARAMETER(u);
	return T("SmartCrop.Name");
}

static void scrop_update(void *data, obs_data_t *s)
{
	struct scrop *f = data;
	f->automatic = strcmp(obs_data_get_string(s, "mode"), "manual") != 0;
	f->lock = obs_data_get_bool(s, "lock");
	f->fixed_out = obs_data_get_bool(s, "fixed_out");
	f->force169 = obs_data_get_bool(s, "force169");
	f->out_w = (int)obs_data_get_int(s, "out_w");
	f->out_h = (int)obs_data_get_int(s, "out_h");
	f->trim_l = (int)obs_data_get_int(s, "trim_l");
	f->trim_t = (int)obs_data_get_int(s, "trim_t");
	f->trim_r = (int)obs_data_get_int(s, "trim_r");
	f->trim_b = (int)obs_data_get_int(s, "trim_b");
	f->threshold = (int)obs_data_get_int(s, "sensitivity");
	if (f->out_w < 64)
		f->out_w = 1920;
	if (f->out_h < 64)
		f->out_h = 1080;
	if (!f->automatic) {
		f->initialized = false; /* se recalcula con los márgenes manuales */
	}
}

static void scrop_defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, "mode", "auto");
	obs_data_set_default_bool(s, "lock", false);
	obs_data_set_default_bool(s, "fixed_out", true);
	obs_data_set_default_bool(s, "force169", true);
	obs_data_set_default_int(s, "out_w", 1920);
	obs_data_set_default_int(s, "out_h", 1080);
	obs_data_set_default_int(s, "sensitivity", 50);
}

static void *scrop_create(obs_data_t *s, obs_source_t *ctx)
{
	struct scrop *f = bzalloc(sizeof(*f));
	f->ctx = ctx;
	char *path = obs_module_file("aivc_crop.effect");
	obs_enter_graphics();
	if (path)
		f->effect = gs_effect_create_from_file(path, NULL);
	f->small = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->stage = gs_stagesurface_create(SW, SH, GS_RGBA);
	obs_leave_graphics();
	bfree(path);
	if (!f->effect) {
		blog(LOG_ERROR, "[ai-viral-clips] No se pudo cargar aivc_crop.effect");
	} else {
		f->p_mul = gs_effect_get_param_by_name(f->effect, "mul_val");
		f->p_add = gs_effect_get_param_by_name(f->effect, "add_val");
	}
	snprintf(f->status, sizeof(f->status), "%s", T("SmartCrop.Searching"));
	scrop_update(f, s);
	return f;
}

static void scrop_destroy(void *data)
{
	struct scrop *f = data;
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	gs_texrender_destroy(f->small);
	gs_stagesurface_destroy(f->stage);
	obs_leave_graphics();
	bfree(f);
}

static uint32_t scrop_width(void *data)
{
	struct scrop *f = data;
	if (f->fixed_out)
		return (uint32_t)f->out_w;
	return f->initialized ? (uint32_t)(f->w + 0.5f) : f->cx;
}

static uint32_t scrop_height(void *data)
{
	struct scrop *f = data;
	if (f->fixed_out)
		return (uint32_t)f->out_h;
	return f->initialized ? (uint32_t)(f->h + 0.5f) : f->cy;
}

/* Ajusta un rectángulo a 16:9 (crece hacia el lado corto) y lo mantiene dentro de la fuente */
static void fit_aspect(float *x, float *y, float *w, float *h, float cx, float cy, float aspect)
{
	float cxm = *x + *w / 2, cym = *y + *h / 2;
	if (*w / *h > aspect)
		*h = *w / aspect;
	else
		*w = *h * aspect;
	if (*w > cx) {
		*w = cx;
		*h = *w / aspect;
	}
	if (*h > cy) {
		*h = cy;
		*w = *h * aspect;
	}
	*x = cxm - *w / 2;
	*y = cym - *h / 2;
	if (*x < 0)
		*x = 0;
	if (*y < 0)
		*y = 0;
	if (*x + *w > cx)
		*x = cx - *w;
	if (*y + *h > cy)
		*y = cy - *h;
}

/* Componente conexa más grande de celdas activas → caja */
static bool detect_box(struct scrop *f, int *bx0, int *by0, int *bx1, int *by1)
{
	static uint8_t mask[SW * SH];
	static int label[SW * SH];
	static int queue[SW * SH];
	float thr = 0.06f + (100 - f->threshold) * 0.002f; /* sensibilidad 0..100 */
	int active = 0;
	for (int i = 0; i < SW * SH; i++) {
		mask[i] = f->act[i] > thr;
		active += mask[i];
		label[i] = 0;
	}
	if (active < SW * SH / 60)
		return false;
	int best = 0, best_lab = 0, nl = 0;
	int bb[4] = {0};
	for (int i = 0; i < SW * SH; i++) {
		if (!mask[i] || label[i])
			continue;
		nl++;
		int qh = 0, qt = 0, area = 0;
		int x0 = SW, y0 = SH, x1 = -1, y1 = -1;
		queue[qt++] = i;
		label[i] = nl;
		while (qh < qt) {
			int p = queue[qh++];
			int px = p % SW, py = p / SW;
			area++;
			if (px < x0)
				x0 = px;
			if (px > x1)
				x1 = px;
			if (py < y0)
				y0 = py;
			if (py > y1)
				y1 = py;
			/* vecindad 8 con un salto de 1 celda para unir zonas del mismo vídeo */
			for (int dy = -2; dy <= 2; dy++)
				for (int dx = -2; dx <= 2; dx++) {
					int nx = px + dx, ny = py + dy;
					if (nx < 0 || ny < 0 || nx >= SW || ny >= SH)
						continue;
					int q = ny * SW + nx;
					if (mask[q] && !label[q]) {
						label[q] = nl;
						queue[qt++] = q;
					}
				}
		}
		/* puntuar por área de la caja ponderada por densidad (el chat es estrecho y disperso) */
		int boxa = (x1 - x0 + 1) * (y1 - y0 + 1);
		float dens = (float)area / (float)boxa;
		int score = (int)(boxa * (0.3f + dens));
		if (score > best) {
			best = score;
			best_lab = nl;
			bb[0] = x0;
			bb[1] = y0;
			bb[2] = x1;
			bb[3] = y1;
		}
	}
	if (!best_lab)
		return false;
	/* recortar bordes poco densos (barras de la página que rozan el vídeo) */
	int x0 = bb[0], y0 = bb[1], x1 = bb[2], y1 = bb[3];
	for (int pass = 0; pass < 2; pass++) {
		while (x1 - x0 > 8) {
			int c = 0;
			for (int y = y0; y <= y1; y++)
				c += label[y * SW + x0] == best_lab;
			if (c > (y1 - y0 + 1) * 0.25f)
				break;
			x0++;
		}
		while (x1 - x0 > 8) {
			int c = 0;
			for (int y = y0; y <= y1; y++)
				c += label[y * SW + x1] == best_lab;
			if (c > (y1 - y0 + 1) * 0.25f)
				break;
			x1--;
		}
		while (y1 - y0 > 6) {
			int c = 0;
			for (int x = x0; x <= x1; x++)
				c += label[y0 * SW + x] == best_lab;
			if (c > (x1 - x0 + 1) * 0.25f)
				break;
			y0++;
		}
		while (y1 - y0 > 6) {
			int c = 0;
			for (int x = x0; x <= x1; x++)
				c += label[y1 * SW + x] == best_lab;
			if (c > (x1 - x0 + 1) * 0.25f)
				break;
			y1--;
		}
	}
	if ((x1 - x0 + 1) < SW / 8 || (y1 - y0 + 1) < SH / 8)
		return false;
	*bx0 = x0;
	*by0 = y0;
	*bx1 = x1;
	*by1 = y1;
	return true;
}

static void analyze(struct scrop *f, const uint8_t *data, uint32_t linesize)
{
	uint8_t cur[SW * SH];
	for (int y = 0; y < SH; y++) {
		const uint8_t *row = data + (size_t)y * linesize;
		for (int x = 0; x < SW; x++) {
			const uint8_t *p = row + x * 4;
			cur[y * SW + x] = (uint8_t)((p[0] * 77 + p[1] * 150 + p[2] * 29) >> 8);
		}
	}
	if (f->have_prev) {
		for (int i = 0; i < SW * SH; i++) {
			int d = abs((int)cur[i] - (int)f->prev[i]);
			f->act[i] = f->act[i] * 0.92f + (d > 5 ? 0.08f : 0.0f);
		}
	}
	memcpy(f->prev, cur, sizeof(cur));
	f->have_prev = true;
	f->samples++;
	if (f->samples % 5 || f->lock)
		return;

	int x0, y0, x1, y1;
	if (!detect_box(f, &x0, &y0, &x1, &y1)) {
		if (!f->initialized)
			snprintf(f->status, sizeof(f->status), "%s", T("SmartCrop.NoMotion"));
		return;
	}
	float sx = (float)f->cx / SW, sy = (float)f->cy / SH;
	float nx = x0 * sx, ny = y0 * sy, nw = (x1 - x0 + 1) * sx, nh = (y1 - y0 + 1) * sy;
	if (f->force169)
		fit_aspect(&nx, &ny, &nw, &nh, (float)f->cx, (float)f->cy, 16.0f / 9.0f);
	/* confirmar el candidato en dos evaluaciones seguidas antes de moverse */
	float tol_x = f->cx * 0.03f, tol_y = f->cy * 0.03f;
	bool same_cand = fabsf(nx - f->ctx_) < tol_x && fabsf(ny - f->cty) < tol_y && fabsf(nw - f->ctw) < tol_x &&
			 fabsf(nh - f->cth) < tol_y;
	f->ctx_ = nx;
	f->cty = ny;
	f->ctw = nw;
	f->cth = nh;
	f->stable = same_cand ? f->stable + 1 : 0;
	bool differs = fabsf(nx - f->tx) > tol_x || fabsf(ny - f->ty) > tol_y || fabsf(nw - f->tw) > tol_x ||
		       fabsf(nh - f->th) > tol_y;
	if ((f->stable >= 1 && differs) || !f->initialized) {
		f->tx = nx;
		f->ty = ny;
		f->tw = nw;
		f->th = nh;
		if (!f->initialized) {
			f->x = nx;
			f->y = ny;
			f->w = nw;
			f->h = nh;
			f->initialized = true;
		}
		snprintf(f->status, sizeof(f->status), "%s %dx%d (%d,%d)", T("SmartCrop.Found"), (int)nw, (int)nh, (int)nx,
			 (int)ny);
	}
}

static void scrop_tick(void *data, float seconds)
{
	struct scrop *f = data;
	f->t_sample += seconds;
	/* suavizado hacia el objetivo */
	if (f->initialized) {
		float k = fminf(1.0f, seconds * 6.0f);
		f->x += (f->tx - f->x) * k;
		f->y += (f->ty - f->y) * k;
		f->w += (f->tw - f->w) * k;
		f->h += (f->th - f->h) * k;
	}
}

static void scrop_render(void *data, gs_effect_t *unused)
{
	UNUSED_PARAMETER(unused);
	struct scrop *f = data;
	obs_source_t *target = obs_filter_get_target(f->ctx);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	uint32_t cy = target ? obs_source_get_base_height(target) : 0;
	if (!f->effect || !cx || !cy) {
		obs_source_skip_video_filter(f->ctx);
		return;
	}
	if (cx != f->cx || cy != f->cy) {
		f->cx = cx;
		f->cy = cy;
		f->initialized = false;
		f->have_prev = false;
		memset(f->act, 0, sizeof(f->act));
	}

	if (!f->automatic) {
		f->x = f->tx = (float)f->trim_l;
		f->y = f->ty = (float)f->trim_t;
		f->w = f->tw = (float)((int)cx - f->trim_l - f->trim_r);
		f->h = f->th = (float)((int)cy - f->trim_t - f->trim_b);
		if (f->w < 16)
			f->w = f->tw = (float)cx, f->x = f->tx = 0;
		if (f->h < 16)
			f->h = f->th = (float)cy, f->y = f->ty = 0;
		f->initialized = true;
		snprintf(f->status, sizeof(f->status), "%s", T("SmartCrop.Manual"));
	} else if (f->t_sample >= 0.2f) {
		/* 5 muestras por segundo: leer la anterior (sin bloquear la GPU) y preparar la siguiente */
		f->t_sample = 0;
		if (f->staged) {
			uint8_t *d = NULL;
			uint32_t ls = 0;
			if (gs_stagesurface_map(f->stage, &d, &ls)) {
				analyze(f, d, ls);
				gs_stagesurface_unmap(f->stage);
			}
			f->staged = false;
		}
		gs_texrender_reset(f->small);
		if (gs_texrender_begin(f->small, SW, SH)) {
			struct vec4 clear;
			vec4_zero(&clear);
			gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
			gs_ortho(0.0f, (float)SW, 0.0f, (float)SH, -100.0f, 100.0f);
			if (obs_source_process_filter_begin(f->ctx, GS_RGBA, OBS_NO_DIRECT_RENDERING)) {
				struct vec2 mul = {1.0f, 1.0f}, add = {0.0f, 0.0f};
				gs_effect_set_vec2(f->p_mul, &mul);
				gs_effect_set_vec2(f->p_add, &add);
				obs_source_process_filter_end(f->ctx, f->effect, SW, SH);
			}
			gs_texrender_end(f->small);
			gs_stage_texture(f->stage, gs_texrender_get_texture(f->small));
			f->staged = true;
		}
	}

	float x = 0, y = 0, w = (float)cx, h = (float)cy;
	if (f->initialized) {
		x = f->x;
		y = f->y;
		w = f->w;
		h = f->h;
		if (f->automatic) { /* recortes extra opcionales (p. ej. barra de controles) */
			x += f->trim_l;
			y += f->trim_t;
			w -= f->trim_l + f->trim_r;
			h -= f->trim_t + f->trim_b;
			if (w < 16 || h < 16)
				x = f->x, y = f->y, w = f->w, h = f->h;
		}
	} else if (f->fixed_out && f->force169) {
		fit_aspect(&x, &y, &w, &h, (float)cx, (float)cy, (float)f->out_w / (float)f->out_h);
	}
	uint32_t ow = scrop_width(f), oh = scrop_height(f);
	if (!obs_source_process_filter_begin(f->ctx, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;
	struct vec2 mul = {w / (float)cx, h / (float)cy};
	struct vec2 add = {x / (float)cx, y / (float)cy};
	gs_effect_set_vec2(f->p_mul, &mul);
	gs_effect_set_vec2(f->p_add, &add);
	obs_source_process_filter_end(f->ctx, f->effect, ow, oh);
}

static bool btn_redetect(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	struct scrop *f = data;
	memset(f->act, 0, sizeof(f->act));
	f->have_prev = false;
	f->initialized = false;
	f->stable = 0;
	snprintf(f->status, sizeof(f->status), "%s", T("SmartCrop.Searching"));
	return false;
}

static obs_properties_t *scrop_props(void *data)
{
	struct scrop *f = data;
	obs_properties_t *pp = obs_properties_create();
	obs_properties_add_text(pp, "help", T("SmartCrop.Help"), OBS_TEXT_INFO);
	if (f)
		obs_properties_add_text(pp, "status_txt", f->status, OBS_TEXT_INFO);
	obs_property_t *m = obs_properties_add_list(pp, "mode", T("SmartCrop.Mode"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(m, T("SmartCrop.Mode.Auto"), "auto");
	obs_property_list_add_string(m, T("SmartCrop.Mode.Manual"), "manual");
	obs_properties_add_button(pp, "redetect", T("SmartCrop.Redetect"), btn_redetect);
	obs_properties_add_bool(pp, "lock", T("SmartCrop.Lock"));
	obs_properties_add_bool(pp, "force169", T("SmartCrop.Force169"));
	obs_properties_add_bool(pp, "fixed_out", T("SmartCrop.FixedOut"));
	obs_properties_add_int(pp, "out_w", T("SmartCrop.OutW"), 256, 7680, 2);
	obs_properties_add_int(pp, "out_h", T("SmartCrop.OutH"), 144, 4320, 2);
	obs_properties_add_int_slider(pp, "sensitivity", T("SmartCrop.Sensitivity"), 0, 100, 1);
	obs_properties_add_int(pp, "trim_l", T("SmartCrop.TrimL"), 0, 4000, 1);
	obs_properties_add_int(pp, "trim_t", T("SmartCrop.TrimT"), 0, 4000, 1);
	obs_properties_add_int(pp, "trim_r", T("SmartCrop.TrimR"), 0, 4000, 1);
	obs_properties_add_int(pp, "trim_b", T("SmartCrop.TrimB"), 0, 4000, 1);
	return pp;
}

static struct obs_source_info scrop_info = {
	.id = "aivc_smart_crop",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = scrop_name,
	.create = scrop_create,
	.destroy = scrop_destroy,
	.update = scrop_update,
	.get_defaults = scrop_defaults,
	.get_properties = scrop_props,
	.video_tick = scrop_tick,
	.video_render = scrop_render,
	.get_width = scrop_width,
	.get_height = scrop_height,
};

/* ------------------------------------------------------------------ */
/* 3) Vídeo de YouTube por enlace (fuente de navegador)                  */
/* ------------------------------------------------------------------ */

bool aivc_add_youtube(const char *url)
{
	if (!url || !*url)
		return false;
	obs_source_t *scene_src = obs_frontend_get_current_scene();
	if (!scene_src)
		return false;
	obs_scene_t *scene = obs_scene_from_source(scene_src);

	struct dstr enc = {0};
	for (const char *p = url; *p; p++) {
		unsigned char c = (unsigned char)*p;
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')
			dstr_ncat(&enc, p, 1);
		else
			dstr_catf(&enc, "%%%02X", c);
	}
	struct dstr player = {0};
	dstr_printf(&player, "http://127.0.0.1:17860/player?u=%s", enc.array);

	struct obs_video_info ovi;
	int cw = 1920, ch = 1080;
	if (obs_get_video_info(&ovi)) {
		cw = (int)ovi.base_width;
		ch = (int)ovi.base_height;
	}
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "url", player.array);
	obs_data_set_int(s, "width", 1920);
	obs_data_set_int(s, "height", 1080);
	obs_data_set_bool(s, "reroute_audio", true);
	obs_data_set_bool(s, "shutdown", false);
	obs_data_set_int(s, "fps", 30);

	struct dstr name = {0};
	dstr_copy(&name, T("YouTube.SourceName"));
	int n = 1;
	obs_source_t *exists;
	while ((exists = obs_get_source_by_name(name.array)) != NULL) {
		obs_source_release(exists);
		dstr_printf(&name, "%s %d", T("YouTube.SourceName"), ++n);
	}
	obs_source_t *src = obs_source_create("browser_source", name.array, s, NULL);
	bool ok = false;
	if (src && scene) {
		obs_sceneitem_t *item = obs_scene_add(scene, src);
		if (item) {
			struct vec2 b = {(float)cw, (float)ch};
			obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_SCALE_INNER);
			obs_sceneitem_set_bounds(item, &b);
			struct vec2 pos = {0, 0};
			obs_sceneitem_set_pos(item, &pos);
			ok = true;
		}
	}
	if (!src)
		blog(LOG_WARNING, "[ai-viral-clips] No se pudo crear la fuente de navegador (¿obs-browser instalado?)");
	else
		blog(LOG_INFO, "[ai-viral-clips] Vídeo de YouTube añadido: %s", url);
	obs_source_release(src);
	obs_data_release(s);
	obs_source_release(scene_src);
	dstr_free(&name);
	dstr_free(&player);
	dstr_free(&enc);
	return ok;
}

/* ------------------------------------------------------------------ */
/* 4) Cámara redonda (para reacciones en vertical)                       */
/* ------------------------------------------------------------------ */

struct rcam {
	obs_source_t *ctx;
	gs_effect_t *effect;
	gs_eparam_t *p_mul, *p_add, *p_corner, *p_border, *p_bcolor, *p_aa;
	int shape; /* 0 círculo, 1 redondeado, 2 cuadrado */
	float zoom, offx, offy;
	int border_px;
	uint32_t bcolor;
};

static const char *rcam_name(void *u)
{
	UNUSED_PARAMETER(u);
	return T("SmartCam.Name");
}

static void rcam_update(void *data, obs_data_t *s)
{
	struct rcam *f = data;
	const char *sh = obs_data_get_string(s, "shape");
	f->shape = strcmp(sh, "rounded") == 0 ? 1 : strcmp(sh, "square") == 0 ? 2 : 0;
	f->zoom = (float)obs_data_get_double(s, "zoom");
	if (f->zoom < 1.0f)
		f->zoom = 1.0f;
	f->offx = (float)obs_data_get_double(s, "offx");
	f->offy = (float)obs_data_get_double(s, "offy");
	f->border_px = (int)obs_data_get_int(s, "border");
	f->bcolor = (uint32_t)obs_data_get_int(s, "border_color");
}

static void rcam_defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, "shape", "circle");
	obs_data_set_default_double(s, "zoom", 1.0);
	obs_data_set_default_double(s, "offx", 0.0);
	obs_data_set_default_double(s, "offy", 0.0);
	obs_data_set_default_int(s, "border", 8);
	obs_data_set_default_int(s, "border_color", 0xFFFFFFFF);
}

static void *rcam_create(obs_data_t *s, obs_source_t *ctx)
{
	struct rcam *f = bzalloc(sizeof(*f));
	f->ctx = ctx;
	char *path = obs_module_file("aivc_cam.effect");
	obs_enter_graphics();
	if (path)
		f->effect = gs_effect_create_from_file(path, NULL);
	obs_leave_graphics();
	bfree(path);
	if (f->effect) {
		f->p_mul = gs_effect_get_param_by_name(f->effect, "uv_mul");
		f->p_add = gs_effect_get_param_by_name(f->effect, "uv_add");
		f->p_corner = gs_effect_get_param_by_name(f->effect, "corner");
		f->p_border = gs_effect_get_param_by_name(f->effect, "border");
		f->p_bcolor = gs_effect_get_param_by_name(f->effect, "border_color");
		f->p_aa = gs_effect_get_param_by_name(f->effect, "aa");
	} else
		blog(LOG_ERROR, "[ai-viral-clips] No se pudo cargar aivc_cam.effect");
	rcam_update(f, s);
	return f;
}

static void rcam_destroy(void *data)
{
	struct rcam *f = data;
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	obs_leave_graphics();
	bfree(f);
}

static uint32_t rcam_size(struct rcam *f)
{
	obs_source_t *t = obs_filter_get_target(f->ctx);
	uint32_t cx = t ? obs_source_get_base_width(t) : 0, cy = t ? obs_source_get_base_height(t) : 0;
	return cx < cy ? cx : cy;
}

static uint32_t rcam_width(void *data)
{
	return rcam_size(data);
}

static void rcam_render(void *data, gs_effect_t *unused)
{
	UNUSED_PARAMETER(unused);
	struct rcam *f = data;
	obs_source_t *t = obs_filter_get_target(f->ctx);
	uint32_t cx = t ? obs_source_get_base_width(t) : 0, cy = t ? obs_source_get_base_height(t) : 0;
	uint32_t side = cx < cy ? cx : cy;
	if (!f->effect || !side) {
		obs_source_skip_video_filter(f->ctx);
		return;
	}
	float sw = (float)side / f->zoom;
	float mx = sw / cx, my = sw / cy;
	float freex = 1.0f - mx, freey = 1.0f - my;
	float ax = freex * (0.5f + 0.5f * f->offx), ay = freey * (0.5f + 0.5f * f->offy);
	if (!obs_source_process_filter_begin(f->ctx, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;
	struct vec2 mul, add;
	vec2_set(&mul, mx, my);
	vec2_set(&add, ax, ay);
	struct vec4 col;
	vec4_from_rgba(&col, f->bcolor);
	gs_effect_set_vec2(f->p_mul, &mul);
	gs_effect_set_vec2(f->p_add, &add);
	gs_effect_set_float(f->p_corner, f->shape == 0 ? 0.5f : f->shape == 1 ? 0.12f : 0.0f);
	gs_effect_set_float(f->p_border, (float)f->border_px / (float)side);
	gs_effect_set_vec4(f->p_bcolor, &col);
	gs_effect_set_float(f->p_aa, 1.5f / (float)side);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA);
	obs_source_process_filter_end(f->ctx, f->effect, side, side);
	gs_blend_state_pop();
}

static obs_properties_t *rcam_props(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *pp = obs_properties_create();
	obs_properties_add_text(pp, "help", T("SmartCam.Help"), OBS_TEXT_INFO);
	obs_property_t *l = obs_properties_add_list(pp, "shape", T("SmartCam.Shape"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(l, T("SmartCam.Circle"), "circle");
	obs_property_list_add_string(l, T("SmartCam.Rounded"), "rounded");
	obs_property_list_add_string(l, T("SmartCam.Square"), "square");
	obs_properties_add_float_slider(pp, "zoom", T("SmartCam.Zoom"), 1.0, 3.0, 0.05);
	obs_properties_add_float_slider(pp, "offx", T("SmartCam.OffX"), -1.0, 1.0, 0.01);
	obs_properties_add_float_slider(pp, "offy", T("SmartCam.OffY"), -1.0, 1.0, 0.01);
	obs_properties_add_int_slider(pp, "border", T("SmartCam.Border"), 0, 60, 1);
	obs_properties_add_color_alpha(pp, "border_color", T("SmartCam.BorderColor"));
	return pp;
}

static struct obs_source_info rcam_info = {
	.id = "aivc_round_cam",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = rcam_name,
	.create = rcam_create,
	.destroy = rcam_destroy,
	.update = rcam_update,
	.get_defaults = rcam_defaults,
	.get_properties = rcam_props,
	.video_render = rcam_render,
	.get_width = rcam_width,
	.get_height = rcam_width,
};

void aivc_capture_register(void)
{
	obs_register_source(&scrop_info);
	obs_register_source(&rcam_info);
}

void aivc_capture_unload(void)
{
	if (hide_applied)
		hide_apply(false);
}
