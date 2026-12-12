/* SPDX-License-Identifier: GPL-2.0-or-later — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
/*
 * PRO para OBS Studio — herramientas de captura (GPL-2.0-or-later)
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
#include <mmsystem.h>
#endif
#include "compat/mingw-msvc-intrin.h"
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <util/dstr.h>
#include <util/platform.h>
#include <util/threading.h>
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
static float hide_refresh = 0.0f; /* >0: reiniciar las capturas de pantalla dentro de N s */

/*
 * Solo se oculta la VENTANA PRINCIPAL de OBS (la que provoca el efecto espejo al capturar el monitor).
 * Los proyectores, el lienzo vertical (Aitum Vertical) y los paneles flotantes NO se tocan: suelen capturarse a
 * propósito (TikTok LIVE Studio, otra app) y marcarlos los dejaba en negro. Si alguno quedó marcado por una versión
 * anterior, se le quita la marca.
 */
#ifdef _WIN32
static BOOL CALLBACK unhide_others_cb(HWND hwnd, LPARAM main)
{
	DWORD pid = 0, cur = 0;
	GetWindowThreadProcessId(hwnd, &pid);
	if (pid != GetCurrentProcessId() || hwnd == (HWND)main)
		return TRUE;
	if (GetWindowDisplayAffinity(hwnd, &cur) && cur != WDA_NONE)
		SetWindowDisplayAffinity(hwnd, WDA_NONE);
	return TRUE;
}
#endif

static void hide_apply(bool on)
{
#ifdef _WIN32
	HWND main = (HWND)obs_frontend_get_main_window_handle();
	DWORD cur = 0, want = on ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE;
	if (main && IsWindowVisible(main) && GetWindowDisplayAffinity(main, &cur) && cur != want)
		SetWindowDisplayAffinity(main, want);
	EnumWindows(unhide_others_cb, (LPARAM)main);
#endif
	if (on != hide_applied)
		hide_refresh = 0.6f; /* la captura de pantalla puede conservar la última imagen con OBS dentro: se reinicia */
	hide_applied = on;
}

/* Reinicia las «Captura de pantalla» (monitor_capture) para que no quede el «reflejo» de OBS de antes de ocultarlo */
static bool refresh_monitor_cb(void *param, obs_source_t *src)
{
	(void)param;
	const char *id = obs_source_get_unversioned_id(src);
	if (id && strcmp(id, "monitor_capture") == 0) {
		obs_data_t *st = obs_source_get_settings(src);
		obs_source_update(src, st);
		obs_data_release(st);
	}
	return true;
}

/* Windows 11 frena (EcoQoS) los programas minimizados o en segundo plano: OBS debe seguir capturando igual */
void aivc_keep_awake(void)
{
#ifdef _WIN32
	typedef BOOL(WINAPI * SetProcInfo_t)(HANDLE, int, LPVOID, DWORD);
	struct {
		ULONG Version, ControlMask, StateMask;
	} pt = {1, 0x1 | 0x4, 0}; /* EXECUTION_SPEED | IGNORE_TIMER_RESOLUTION, estado 0 = sin limitar */
	HMODULE k = GetModuleHandleW(L"kernel32.dll");
	SetProcInfo_t fn = k ? (SetProcInfo_t)(void *)GetProcAddress(k, "SetProcessInformation") : NULL;
	bool ok = fn && fn(GetCurrentProcess(), 4 /* ProcessPowerThrottling */, &pt, sizeof(pt));
	SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED); /* que el PC no se duerma con el búfer activo */
	blog(LOG_INFO, "[ai-viral-clips] Ahorro de energía de Windows desactivado para OBS: %s", ok ? "sí" : "no disponible");
#endif
}

bool aivc_capture_get_hide(void)
{
	return hide_enabled;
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
	/* cada 1,5 s: la ventana principal marcada y las demás sin marcar */
	if (hide_refresh > 0.0f) {
		hide_refresh -= seconds;
		if (hide_refresh <= 0.0f) {
			obs_enum_sources(refresh_monitor_cb, NULL);
			blog(LOG_INFO, "[ai-viral-clips] Captura de pantalla reiniciada tras %s OBS", hide_applied ? "ocultar" : "mostrar");
		}
	}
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
	gs_eparam_t *p_mul, *p_add, *p_corner, *p_border, *p_bcolor, *p_aa, *p_opacity, *p_aspect;
	int shape; /* 0 círculo, 1 redondeado, 2 cuadrado */
	bool keep_aspect; /* AI Reaction Studio: rectángulo redondeado con la proporción de la cámara */
	float opacity;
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
	f->keep_aspect = obs_data_get_bool(s, "keep_aspect") && f->shape != 0;
	f->opacity = (float)obs_data_get_double(s, "opacity");
}

static void rcam_defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, "shape", "circle");
	obs_data_set_default_double(s, "zoom", 1.0);
	obs_data_set_default_double(s, "offx", 0.0);
	obs_data_set_default_double(s, "offy", 0.0);
	obs_data_set_default_int(s, "border", 8);
	obs_data_set_default_int(s, "border_color", 0xFFFFFFFF);
	obs_data_set_default_double(s, "opacity", 1.0);
	obs_data_set_default_bool(s, "keep_aspect", false);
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
		f->p_opacity = gs_effect_get_param_by_name(f->effect, "opacity"); /* efecto ≥ 0.5 */
		f->p_aspect = gs_effect_get_param_by_name(f->effect, "aspect");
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
	struct rcam *f = data;
	if (f->keep_aspect) {
		obs_source_t *t = obs_filter_get_target(f->ctx);
		return t ? obs_source_get_base_width(t) : 0;
	}
	return rcam_size(data);
}

static uint32_t rcam_height(void *data)
{
	struct rcam *f = data;
	if (f->keep_aspect) {
		obs_source_t *t = obs_filter_get_target(f->ctx);
		return t ? obs_source_get_base_height(t) : 0;
	}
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
	uint32_t ow = f->keep_aspect ? cx : side, oh = f->keep_aspect ? cy : side;
	float sw = (float)ow / f->zoom, sh = (float)oh / f->zoom;
	float mx = sw / cx, my = sh / cy;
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
	if (f->p_opacity)
		gs_effect_set_float(f->p_opacity, f->opacity);
	if (f->p_aspect)
		gs_effect_set_float(f->p_aspect, (float)ow / (float)oh);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA);
	obs_source_process_filter_end(f->ctx, f->effect, ow, oh);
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
	obs_properties_add_bool(pp, "keep_aspect", "Mantener la proporción de la cámara (rectángulo redondeado)");
	obs_properties_add_float_slider(pp, "opacity", "Opacidad", 0.1, 1.0, 0.01);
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
	.get_height = rcam_height,
};


/* ------------------------------------------------------------------ */
/* 5) Cámara HD (nitidez adaptativa CAS + viveza)                        */
/* ------------------------------------------------------------------ */

struct hdcam {
	obs_source_t *ctx;
	gs_effect_t *effect;
	gs_eparam_t *p_texel, *p_sharp, *p_vib;
	float sharp, vib;
};

static const char *hdcam_name(void *u)
{
	UNUSED_PARAMETER(u);
	return T("HdCam.Name");
}

static void hdcam_update(void *data, obs_data_t *s)
{
	struct hdcam *f = data;
	f->sharp = (float)obs_data_get_double(s, "sharpness");
	f->vib = (float)obs_data_get_double(s, "vibrance");
}

static void hdcam_defaults(obs_data_t *s)
{
	obs_data_set_default_double(s, "sharpness", 0.55);
	obs_data_set_default_double(s, "vibrance", 0.15);
}

static void *hdcam_create(obs_data_t *s, obs_source_t *ctx)
{
	struct hdcam *f = bzalloc(sizeof(*f));
	f->ctx = ctx;
	char *path = obs_module_file("aivc_cas.effect");
	obs_enter_graphics();
	if (path)
		f->effect = gs_effect_create_from_file(path, NULL);
	obs_leave_graphics();
	bfree(path);
	if (f->effect) {
		f->p_texel = gs_effect_get_param_by_name(f->effect, "texel");
		f->p_sharp = gs_effect_get_param_by_name(f->effect, "sharpness");
		f->p_vib = gs_effect_get_param_by_name(f->effect, "vibrance");
	} else
		blog(LOG_ERROR, "[ai-viral-clips] No se pudo cargar aivc_cas.effect");
	hdcam_update(f, s);
	return f;
}

static void hdcam_destroy(void *data)
{
	struct hdcam *f = data;
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	obs_leave_graphics();
	bfree(f);
}

static void hdcam_render(void *data, gs_effect_t *unused)
{
	UNUSED_PARAMETER(unused);
	struct hdcam *f = data;
	obs_source_t *t = obs_filter_get_target(f->ctx);
	uint32_t cx = t ? obs_source_get_base_width(t) : 0, cy = t ? obs_source_get_base_height(t) : 0;
	if (!f->effect || !cx || !cy) {
		obs_source_skip_video_filter(f->ctx);
		return;
	}
	if (!obs_source_process_filter_begin(f->ctx, GS_RGBA, OBS_ALLOW_DIRECT_RENDERING))
		return;
	struct vec2 tx;
	vec2_set(&tx, 1.0f / cx, 1.0f / cy);
	gs_effect_set_vec2(f->p_texel, &tx);
	gs_effect_set_float(f->p_sharp, f->sharp);
	gs_effect_set_float(f->p_vib, f->vib);
	obs_source_process_filter_end(f->ctx, f->effect, cx, cy);
}

static obs_properties_t *hdcam_props(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *pp = obs_properties_create();
	obs_properties_add_text(pp, "help", T("HdCam.Help"), OBS_TEXT_INFO);
	obs_properties_add_float_slider(pp, "sharpness", T("HdCam.Sharpness"), 0.0, 1.0, 0.01);
	obs_properties_add_float_slider(pp, "vibrance", T("HdCam.Vibrance"), 0.0, 0.5, 0.01);
	return pp;
}

static struct obs_source_info hdcam_info = {
	.id = "aivc_hd_cam",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = hdcam_name,
	.create = hdcam_create,
	.destroy = hdcam_destroy,
	.update = hdcam_update,
	.get_defaults = hdcam_defaults,
	.get_properties = hdcam_props,
	.video_render = hdcam_render,
};

/* ------------------------------------------------------------------ */
/* 6) Optimizar cámaras y micrófono con un clic                          */
/* ------------------------------------------------------------------ */

struct cam_list {
	obs_source_t *items[16];
	int n;
};

static bool collect_by_id(void *param, obs_source_t *src)
{
	struct cam_list *l = param;
	const char *id = obs_source_get_unversioned_id(src);
	if (id && strcmp(id, "dshow_input") == 0 && l->n < 15)
		l->items[l->n++] = obs_source_get_ref(src);
	return true;
}

struct item_ctx {
	obs_source_t *target;
	int changed;
};

static bool set_lanczos_cb(obs_scene_t *scene, obs_sceneitem_t *item, void *param)
{
	UNUSED_PARAMETER(scene);
	struct item_ctx *c = param;
	if (obs_sceneitem_get_source(item) == c->target) {
		obs_sceneitem_set_scale_filter(item, OBS_SCALE_LANCZOS);
		c->changed++;
	}
	return true;
}

static void add_filter_once(obs_source_t *src, const char *id, const char *name, obs_data_t *settings)
{
	obs_source_t *f = obs_source_get_filter_by_name(src, name);
	if (f) {
		obs_source_release(f);
		return;
	}
	f = obs_source_create_private(id, name, settings);
	if (f) {
		obs_source_filter_add(src, f);
		obs_source_release(f);
	}
}

void aivc_optimize_cameras(char *report, size_t len)
{
	struct cam_list l = {0};
	obs_enum_sources(collect_by_id, &l);
	struct dstr r = {0};
	if (!l.n)
		dstr_copy(&r, T("Quality.NoCam"));
	for (int i = 0; i < l.n; i++) {
		obs_source_t *src = l.items[i];
		/* 1) la resolución más alta hasta 1920x1080 que ofrezca la cámara, a 30 fps */
		obs_data_t *s = obs_source_get_settings(src);
		obs_data_set_int(s, "res_type", 1);
		obs_source_update(src, s);
		obs_properties_t *pp = obs_source_properties(src);
		obs_property_t *rp = pp ? obs_properties_get(pp, "resolution") : NULL;
		long best_area = 0;
		char best[32] = "";
		size_t cnt = rp ? obs_property_list_item_count(rp) : 0;
		for (size_t k = 0; k < cnt; k++) {
			const char *v = obs_property_list_item_string(rp, k);
			int w = 0, h = 0;
			if (v && sscanf(v, "%dx%d", &w, &h) == 2 && w <= 1920 && h <= 1080 && (long)w * h > best_area) {
				best_area = (long)w * h;
				snprintf(best, sizeof(best), "%s", v);
			}
		}
		obs_properties_destroy(pp);
		if (*best) {
			obs_data_set_string(s, "resolution", best);
			obs_data_set_int(s, "frame_interval", 333333); /* 30 fps */
			obs_source_update(src, s);
		}
		obs_data_release(s);

		/* 2) nitidez adaptativa */
		obs_data_t *fs = obs_data_create();
		add_filter_once(src, "aivc_hd_cam", T("HdCam.Name"), fs);
		obs_data_release(fs);

		/* 3) escalado Lanczos en todas las escenas */
		struct item_ctx c = {src, 0};
		struct obs_frontend_source_list scenes = {0};
		obs_frontend_get_scenes(&scenes);
		for (size_t k = 0; k < scenes.sources.num; k++)
			obs_scene_enum_items(obs_scene_from_source(scenes.sources.array[k]), set_lanczos_cb, &c);
		obs_frontend_source_list_free(&scenes);

		dstr_catf(&r, "%s%s: %s, %s, Lanczos (%d)", r.len ? "\n" : "", obs_source_get_name(src),
			  *best ? best : T("Quality.ResKeep"), T("HdCam.Name"), c.changed);
		blog(LOG_INFO, "[ai-viral-clips] Cámara optimizada: %s → %s", obs_source_get_name(src), *best ? best : "(sin cambio)");
		obs_source_release(src);
	}
	snprintf(report, len, "%s", r.array ? r.array : "");
	dstr_free(&r);
}

static bool find_mic_cb(void *param, obs_source_t *src)
{
	obs_source_t **out = param;
	const char *id = obs_source_get_unversioned_id(src);
	if (id && strcmp(id, "wasapi_input_capture") == 0) {
		*out = obs_source_get_ref(src);
		return false;
	}
	return true;
}

void aivc_enhance_mic(char *report, size_t len)
{
	obs_source_t *mic = NULL;
	for (uint32_t ch = 1; ch < 7 && !mic; ch++) {
		obs_source_t *s = obs_get_output_source(ch);
		if (s) {
			find_mic_cb(&mic, s);
			obs_source_release(s);
		}
	}
	if (!mic)
		obs_enum_sources(find_mic_cb, &mic);
	if (!mic) {
		snprintf(report, len, "%s", T("Quality.NoMic"));
		return;
	}
	/* cadena de voz profesional: supresión de ruido (RNNoise) → puerta → compresor → limitador */
	obs_data_t *a = obs_data_create();
	obs_data_set_string(a, "method", "rnnoise");
	add_filter_once(mic, "noise_suppress_filter_v2", "AIVC Supresión de ruido", a);
	obs_data_release(a);
	obs_data_t *b = obs_data_create();
	obs_data_set_double(b, "ratio", 4.0);
	obs_data_set_double(b, "threshold", -45.0);
	obs_data_set_int(b, "attack_time", 10);
	obs_data_set_int(b, "release_time", 120);
	add_filter_once(mic, "expander_filter", "AIVC Puerta de ruido", b);
	obs_data_release(b);
	obs_data_t *c = obs_data_create();
	obs_data_set_double(c, "ratio", 4.0);
	obs_data_set_double(c, "threshold", -20.0);
	obs_data_set_int(c, "attack_time", 6);
	obs_data_set_int(c, "release_time", 80);
	obs_data_set_double(c, "output_gain", 4.0);
	add_filter_once(mic, "compressor_filter", "AIVC Compresor", c);
	obs_data_release(c);
	obs_data_t *d = obs_data_create();
	obs_data_set_double(d, "threshold", -1.5);
	obs_data_set_int(d, "release_time", 60);
	add_filter_once(mic, "limiter_filter", "AIVC Limitador", d);
	obs_data_release(d);
	snprintf(report, len, "%s: %s", obs_source_get_name(mic), T("Quality.MicDone"));
	blog(LOG_INFO, "[ai-viral-clips] Micrófono mejorado: %s", obs_source_get_name(mic));
	obs_source_release(mic);
}

/* ------------------------------------------------------------------ */
/* 7) Sonidos de aviso                                                   */
/* ------------------------------------------------------------------ */

void aivc_play_sound(const char *name)
{
#ifdef _WIN32
	struct dstr rel = {0};
	dstr_printf(&rel, "sounds/%s", name);
	char *path = obs_module_file(rel.array);
	dstr_free(&rel);
	if (!path)
		return;
	wchar_t *w = NULL;
	os_utf8_to_wcs_ptr(path, 0, &w);
	if (w)
		PlaySoundW(w, NULL, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
	bfree(w);
	bfree(path);
#else
	UNUSED_PARAMETER(name);
#endif
}

/* ------------------------------------------------------------------ */
/* 8) Control por gestos: "zonas mágicas" en la cámara                   */
/*    Tocar una zona con la mano dispara una acción (zoom, sacudida,    */
/*    destello, súper impacto, guardar clip, cambiar de escena).        */
/* ------------------------------------------------------------------ */

#define GW 64
#define GH 36
#define NZ 4

enum { ACT_NONE, ACT_ZOOM, ACT_SHAKE, ACT_FLASH, ACT_SUPER, ACT_SAVE, ACT_NEXT, ACT_PREV };
static const char *ACT_IDS[] = {"none", "zoom", "shake", "flash", "super", "save", "next", "prev"};
static const char *ZONE_KEYS[NZ] = {"z_tl", "z_tr", "z_bl", "z_br"};

struct gest {
	obs_source_t *ctx;
	gs_effect_t *crop;
	gs_eparam_t *p_mul, *p_add;
	gs_texrender_t *small;
	gs_stagesurf_t *stage;
	bool staged;
	float t_sample;
	float bg[GW * GH];
	bool have_bg;
	int hits[NZ];
	bool armed[NZ];
	float cooldown[NZ];
	float flash_zone[NZ]; /* resaltar la zona tocada */
	int action[NZ];
	bool show_zones, sound;
	int sensitivity;
	float zoom_amt;
	/* efectos en curso (segundos desde que empezaron; <0 = inactivo) */
	float t_zoom, t_shake, t_flash;
	volatile long pending_save;
	volatile long pending_scene; /* +1 siguiente, -1 anterior */
};

static int act_from(const char *s)
{
	for (int i = 0; i < 8; i++)
		if (strcmp(s, ACT_IDS[i]) == 0)
			return i;
	return ACT_NONE;
}

static const char *gest_name(void *u)
{
	UNUSED_PARAMETER(u);
	return T("Gest.Name");
}

static void gest_update(void *data, obs_data_t *s)
{
	struct gest *f = data;
	for (int z = 0; z < NZ; z++)
		f->action[z] = act_from(obs_data_get_string(s, ZONE_KEYS[z]));
	f->show_zones = obs_data_get_bool(s, "show_zones");
	f->sound = obs_data_get_bool(s, "sound");
	f->sensitivity = (int)obs_data_get_int(s, "sensitivity");
	f->zoom_amt = (float)obs_data_get_double(s, "zoom_amt");
}

static void gest_defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, "z_tl", "zoom");
	obs_data_set_default_string(s, "z_tr", "flash");
	obs_data_set_default_string(s, "z_bl", "shake");
	obs_data_set_default_string(s, "z_br", "super");
	obs_data_set_default_bool(s, "show_zones", true);
	obs_data_set_default_bool(s, "sound", false);
	obs_data_set_default_int(s, "sensitivity", 55);
	obs_data_set_default_double(s, "zoom_amt", 0.35);
}

static void *gest_create(obs_data_t *s, obs_source_t *ctx)
{
	struct gest *f = bzalloc(sizeof(*f));
	f->ctx = ctx;
	f->t_zoom = f->t_shake = f->t_flash = -1;
	for (int z = 0; z < NZ; z++)
		f->armed[z] = true;
	char *path = obs_module_file("aivc_crop.effect");
	obs_enter_graphics();
	if (path)
		f->crop = gs_effect_create_from_file(path, NULL);
	f->small = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->stage = gs_stagesurface_create(GW, GH, GS_RGBA);
	obs_leave_graphics();
	bfree(path);
	if (f->crop) {
		f->p_mul = gs_effect_get_param_by_name(f->crop, "mul_val");
		f->p_add = gs_effect_get_param_by_name(f->crop, "add_val");
	}
	gest_update(f, s);
	return f;
}

static void gest_destroy(void *data)
{
	struct gest *f = data;
	obs_enter_graphics();
	gs_effect_destroy(f->crop);
	gs_texrender_destroy(f->small);
	gs_stagesurface_destroy(f->stage);
	obs_leave_graphics();
	bfree(f);
}

/* zona z en la rejilla pequeña: esquinas de 24 % x 34 % */
static void zone_rect(int z, int *x0, int *y0, int *x1, int *y1)
{
	int zw = GW * 24 / 100, zh = GH * 34 / 100;
	*x0 = (z % 2) ? GW - zw : 0;
	*y0 = (z / 2) ? GH - zh : 0;
	*x1 = *x0 + zw;
	*y1 = *y0 + zh;
}

static void fire(struct gest *f, int z)
{
	int a = f->action[z];
	f->flash_zone[z] = 0.5f;
	switch (a) {
	case ACT_ZOOM:
		f->t_zoom = 0;
		break;
	case ACT_SHAKE:
		f->t_shake = 0;
		break;
	case ACT_FLASH:
		f->t_flash = 0;
		break;
	case ACT_SUPER:
		f->t_zoom = f->t_shake = f->t_flash = 0;
		break;
	case ACT_SAVE:
		os_atomic_set_long(&f->pending_save, 1);
		break;
	case ACT_NEXT:
		os_atomic_set_long(&f->pending_scene, 1);
		break;
	case ACT_PREV:
		os_atomic_set_long(&f->pending_scene, -1);
		break;
	default:
		return;
	}
	if (f->sound)
		aivc_play_sound("gesture.wav");
	blog(LOG_INFO, "[ai-viral-clips] Gesto en zona %d → %s", z, ACT_IDS[a]);
}

static void gest_analyze(struct gest *f, const uint8_t *d, uint32_t ls)
{
	float cur[GW * GH];
	for (int y = 0; y < GH; y++)
		for (int x = 0; x < GW; x++) {
			const uint8_t *p = d + (size_t)y * ls + x * 4;
			cur[y * GW + x] = (p[0] * 77 + p[1] * 150 + p[2] * 29) / 256.0f;
		}
	if (!f->have_bg) {
		memcpy(f->bg, cur, sizeof(cur));
		f->have_bg = true;
		return;
	}
	/* movimiento global (cambio de luz, cámara movida): no disparar y reaprender el fondo */
	int changed = 0;
	for (int i = 0; i < GW * GH; i++)
		changed += fabsf(cur[i] - f->bg[i]) > 22.0f;
	bool global = changed > GW * GH * 0.55f;
	float thr = 0.55f - f->sensitivity * 0.004f; /* fracción de la zona cubierta por la mano */
	bool inzone[GW * GH];
	memset(inzone, 0, sizeof(inzone));
	for (int z = 0; z < NZ; z++) {
		int x0, y0, x1, y1;
		zone_rect(z, &x0, &y0, &x1, &y1);
		int n = 0, hit = 0;
		for (int y = y0; y < y1; y++)
			for (int x = x0; x < x1; x++) {
				int i = y * GW + x;
				inzone[i] = true;
				n++;
				hit += fabsf(cur[i] - f->bg[i]) > 22.0f;
			}
		float frac = n ? (float)hit / n : 0;
		if (global || f->action[z] == ACT_NONE) {
			f->hits[z] = 0;
			continue;
		}
		if (frac > thr) {
			f->hits[z]++;
			if (f->hits[z] >= 2 && f->armed[z] && f->cooldown[z] <= 0) {
				fire(f, z);
				f->armed[z] = false;
				f->cooldown[z] = 1.2f;
			}
		} else {
			f->hits[z] = 0;
			if (frac < thr * 0.5f)
				f->armed[z] = true; /* la mano salió: listo para el siguiente gesto */
		}
		/* fondo: solo se actualiza donde no hay mano */
		for (int y = y0; y < y1; y++)
			for (int x = x0; x < x1; x++) {
				int i = y * GW + x;
				float k = (frac > thr * 0.5f && !global) ? 0.0f : 0.08f;
				f->bg[i] += (cur[i] - f->bg[i]) * k;
			}
	}
	for (int i = 0; i < GW * GH; i++)
		if (!inzone[i])
			f->bg[i] += (cur[i] - f->bg[i]) * (global ? 0.5f : 0.08f);
}

static void switch_scene_task(void *param)
{
	int dir = (int)(intptr_t)param;
	struct obs_frontend_source_list scenes = {0};
	obs_frontend_get_scenes(&scenes);
	obs_source_t *cur = obs_frontend_get_current_scene();
	size_t n = scenes.sources.num, idx = 0;
	for (size_t i = 0; i < n; i++)
		if (scenes.sources.array[i] == cur)
			idx = i;
	if (n > 1)
		obs_frontend_set_current_scene(scenes.sources.array[(idx + n + dir) % n]);
	obs_source_release(cur);
	obs_frontend_source_list_free(&scenes);
}

static void gest_tick(void *data, float sec)
{
	struct gest *f = data;
	f->t_sample += sec;
	for (int z = 0; z < NZ; z++) {
		if (f->cooldown[z] > 0)
			f->cooldown[z] -= sec;
		if (f->flash_zone[z] > 0)
			f->flash_zone[z] -= sec;
	}
	if (f->t_zoom >= 0 && (f->t_zoom += sec) > 1.6f)
		f->t_zoom = -1;
	if (f->t_shake >= 0 && (f->t_shake += sec) > 0.6f)
		f->t_shake = -1;
	if (f->t_flash >= 0 && (f->t_flash += sec) > 0.5f)
		f->t_flash = -1;
	if (os_atomic_set_long(&f->pending_save, 0))
		aivc_request_save("gesto");
	long sc = os_atomic_set_long(&f->pending_scene, 0);
	if (sc)
		obs_queue_task(OBS_TASK_UI, switch_scene_task, (void *)(intptr_t)sc, false);
}

static void draw_rect(float x, float y, float w, float h, float r, float g, float b, float a)
{
	gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
	gs_eparam_t *col = gs_effect_get_param_by_name(solid, "color");
	struct vec4 c;
	vec4_set(&c, r, g, b, a);
	gs_effect_set_vec4(col, &c);
	gs_technique_t *tech = gs_effect_get_technique(solid, "Solid");
	gs_technique_begin(tech);
	gs_technique_begin_pass(tech, 0);
	gs_matrix_push();
	gs_matrix_translate3f(x, y, 0.0f);
	gs_draw_sprite(NULL, 0, (uint32_t)w, (uint32_t)h);
	gs_matrix_pop();
	gs_technique_end_pass(tech);
	gs_technique_end(tech);
}

static void gest_render(void *data, gs_effect_t *unused)
{
	UNUSED_PARAMETER(unused);
	struct gest *f = data;
	obs_source_t *t = obs_filter_get_target(f->ctx);
	uint32_t cx = t ? obs_source_get_base_width(t) : 0, cy = t ? obs_source_get_base_height(t) : 0;
	if (!f->crop || !cx || !cy) {
		obs_source_skip_video_filter(f->ctx);
		return;
	}
	/* 10 muestras por segundo para detectar las manos */
	if (f->t_sample >= 0.1f) {
		f->t_sample = 0;
		if (f->staged) {
			uint8_t *d = NULL;
			uint32_t ls = 0;
			if (gs_stagesurface_map(f->stage, &d, &ls)) {
				gest_analyze(f, d, ls);
				gs_stagesurface_unmap(f->stage);
			}
			f->staged = false;
		}
		gs_texrender_reset(f->small);
		if (gs_texrender_begin(f->small, GW, GH)) {
			struct vec4 clear;
			vec4_zero(&clear);
			gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
			gs_ortho(0.0f, (float)GW, 0.0f, (float)GH, -100.0f, 100.0f);
			if (obs_source_process_filter_begin(f->ctx, GS_RGBA, OBS_NO_DIRECT_RENDERING)) {
				struct vec2 m1, a0;
				vec2_set(&m1, 1.0f, 1.0f);
				vec2_set(&a0, 0.0f, 0.0f);
				gs_effect_set_vec2(f->p_mul, &m1);
				gs_effect_set_vec2(f->p_add, &a0);
				obs_source_process_filter_end(f->ctx, f->crop, GW, GH);
			}
			gs_texrender_end(f->small);
			gs_stage_texture(f->stage, gs_texrender_get_texture(f->small));
			f->staged = true;
		}
	}

	/* efectos: zoom con rebote, sacudida, destello */
	float z = 1.0f;
	if (f->t_zoom >= 0) {
		float tt = f->t_zoom;
		float env = tt < 0.12f ? tt / 0.12f : (tt < 0.9f ? 1.0f : expf(-(tt - 0.9f) * 6.0f));
		float overshoot = tt < 0.25f ? sinf(tt / 0.25f * 3.14159f) * 0.08f : 0.0f;
		z += f->zoom_amt * env + overshoot;
	}
	float sx = 0, sy = 0;
	if (f->t_shake >= 0) {
		float a = expf(-f->t_shake * 6.0f) * 0.025f;
		sx = sinf(f->t_shake * 70.0f) * a;
		sy = cosf(f->t_shake * 53.0f) * a;
		z += 0.05f;
	}
	struct vec2 mul, add;
	vec2_set(&mul, 1.0f / z, 1.0f / z);
	vec2_set(&add, (1.0f - 1.0f / z) * 0.5f + sx, (1.0f - 1.0f / z) * 0.5f + sy);
	if (!obs_source_process_filter_begin(f->ctx, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;
	gs_effect_set_vec2(f->p_mul, &mul);
	gs_effect_set_vec2(f->p_add, &add);
	obs_source_process_filter_end(f->ctx, f->crop, cx, cy);

	gs_blend_state_push();
	gs_blend_function(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA);
	if (f->t_flash >= 0)
		draw_rect(0, 0, (float)cx, (float)cy, 1, 1, 1, 0.85f * expf(-f->t_flash * 7.0f));
	if (f->show_zones)
		for (int k = 0; k < NZ; k++) {
			if (f->action[k] == ACT_NONE)
				continue;
			int x0, y0, x1, y1;
			zone_rect(k, &x0, &y0, &x1, &y1);
			float fx = (float)cx / GW, fy = (float)cy / GH;
			bool lit = f->flash_zone[k] > 0;
			draw_rect(x0 * fx, y0 * fy, (x1 - x0) * fx, (y1 - y0) * fy, lit ? 0.2f : 0.49f, lit ? 1.0f : 0.36f,
				  lit ? 0.5f : 1.0f, lit ? 0.35f : 0.12f);
		}
	gs_blend_state_pop();
}

static void add_actions(obs_property_t *l)
{
	const char *keys[] = {"Gest.None", "Gest.Zoom", "Gest.Shake", "Gest.Flash", "Gest.Super", "Gest.Save", "Gest.Next", "Gest.Prev"};
	for (int i = 0; i < 8; i++)
		obs_property_list_add_string(l, T(keys[i]), ACT_IDS[i]);
}

static obs_properties_t *gest_props(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *pp = obs_properties_create();
	obs_properties_add_text(pp, "help", T("Gest.Help"), OBS_TEXT_INFO);
	const char *names[NZ] = {"Gest.TL", "Gest.TR", "Gest.BL", "Gest.BR"};
	for (int z = 0; z < NZ; z++)
		add_actions(obs_properties_add_list(pp, ZONE_KEYS[z], T(names[z]), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING));
	obs_properties_add_float_slider(pp, "zoom_amt", T("Gest.ZoomAmt"), 0.1, 1.0, 0.05);
	obs_properties_add_int_slider(pp, "sensitivity", T("SmartCrop.Sensitivity"), 0, 100, 1);
	obs_properties_add_bool(pp, "show_zones", T("Gest.ShowZones"));
	obs_properties_add_bool(pp, "sound", T("Gest.Sound"));
	return pp;
}

static struct obs_source_info gest_info = {
	.id = "aivc_gestures",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = gest_name,
	.create = gest_create,
	.destroy = gest_destroy,
	.update = gest_update,
	.get_defaults = gest_defaults,
	.get_properties = gest_props,
	.video_tick = gest_tick,
	.video_render = gest_render,
};

void aivc_capture_register(void)
{
	obs_register_source(&scrop_info);
	obs_register_source(&rcam_info);
	obs_register_source(&hdcam_info);
	obs_register_source(&gest_info);
}

void aivc_capture_unload(void)
{
	if (hide_applied)
		hide_apply(false);
}
