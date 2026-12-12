/* SPDX-License-Identifier: GPL-2.0-or-later — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
/*
 * PRO para OBS Studio — Lienzo vertical 9:16 (GPL-2.0-or-later)
 *
 * Un segundo lienzo de OBS (API de lienzos de OBS 31.1+) que funciona A LA VEZ que el horizontal:
 *   · sus propias escenas y fuentes (se pueden reutilizar las fuentes del lienzo principal: cámara, juego…);
 *   · transición propia (fundido) al cambiar de escena vertical;
 *   · grabación vertical (MP4 fragmentado, resistente a cortes) y transmisión vertical (RTMP propio), sueltas o
 *     sincronizadas con la grabación/transmisión principal de OBS;
 *   · vista previa ligera para el Panel del Creador (JPEG pequeño, solo mientras el panel la pide).
 *
 * La interfaz está en el Panel del Creador (también visible dentro de OBS en el panel «PRO para OBS Studio»).
 * Órdenes: texto «vc_…» que llega del panel (AIVC_C_VCANVAS) y se ejecuta en el hilo de la interfaz de OBS.
 * Estado: vcanvas_state.json (carpeta de datos compartida) cada segundo. Vista previa: vcanvas_preview.jpg.
 * La clave de transmisión la cifra el panel con DPAPI (vcanvas_stream.bin); aquí solo se descifra al transmitir
 * y nunca se escribe en registros ni en el estado.
 *
 * Las funciones de lienzos se buscan en tiempo de ejecución: con OBS 30/31.0 el plugin carga igual y esta
 * función informa de que necesita OBS 31.1 o posterior.
 */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>
#endif
#include "compat/mingw-msvc-intrin.h"
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <graphics/matrix4.h>
#include <graphics/vec4.h>
#include <media-io/video-io.h>
#include <util/darray.h>
#include <util/dstr.h>
#include <util/platform.h>
#include <util/threading.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../vision/src/stb_image_write.h"

#include "aivc-capture.h"
#include "aivc-vcanvas.h"

#define VC_NAME "AIVC Vertical"
#define VC_OVERLAY "AIVC Capa en vivo (vertical)"
#define VC_FLAGS ((1 << 1) | (1 << 3)) /* ACTIVATE | SCENE_REF: sin MIX_AUDIO (el audio ya lo mezcla el lienzo principal) */

/* ------------------------------------------------------------------ API de lienzos (resuelta en ejecución) */
struct vc_canvas_list {
	DARRAY(obs_canvas_t *) canvases;
};
static struct {
	bool ok;
	obs_canvas_t *(*add)(const char *, struct obs_video_info *, int);
	void (*list)(struct vc_canvas_list *);
	bool (*remove)(obs_canvas_t *);
	video_t *(*video)(const obs_canvas_t *);
	obs_scene_t *(*scene_create)(obs_canvas_t *, const char *);
	void (*scene_remove)(obs_scene_t *);
	void (*enum_scenes)(obs_canvas_t *, bool (*)(void *, obs_source_t *), void *);
	void (*set_channel)(obs_canvas_t *, uint32_t, obs_source_t *);
	const char *(*name)(const obs_canvas_t *);
	bool (*get_vi)(const obs_canvas_t *, struct obs_video_info *);
	bool (*reset)(obs_canvas_t *, struct obs_video_info *);
	bool (*has_video)(obs_canvas_t *);
	bool (*removed)(obs_canvas_t *);
	obs_source_t *(*get_channel)(obs_canvas_t *, uint32_t);
	obs_canvas_t *(*ref)(obs_canvas_t *);
	void (*release)(obs_canvas_t *);
	void (*bounds_crop)(obs_sceneitem_t *, bool);
	void (*render_tex)(obs_canvas_t *);
	void (*render)(obs_canvas_t *);
} CA;

static void ca_resolve(void)
{
#ifdef _WIN32
	HMODULE o = GetModuleHandleW(L"obs.dll"), f = GetModuleHandleW(L"obs-frontend-api.dll");
#define R(m, field, sym) CA.field = m ? (void *)GetProcAddress(m, sym) : NULL
	R(f, add, "obs_frontend_add_canvas");
	R(f, list, "obs_frontend_get_canvases");
	R(f, remove, "obs_frontend_remove_canvas");
	R(o, video, "obs_canvas_get_video");
	R(o, scene_create, "obs_canvas_scene_create");
	R(o, scene_remove, "obs_canvas_scene_remove");
	R(o, enum_scenes, "obs_canvas_enum_scenes");
	R(o, set_channel, "obs_canvas_set_channel");
	R(o, name, "obs_canvas_get_name");
	R(o, get_vi, "obs_canvas_get_video_info");
	R(o, reset, "obs_canvas_reset_video");
	R(o, has_video, "obs_canvas_has_video");
	R(o, removed, "obs_canvas_removed");
	R(o, get_channel, "obs_canvas_get_channel");
	R(o, ref, "obs_canvas_get_ref");
	R(o, release, "obs_canvas_release");
	R(o, bounds_crop, "obs_sceneitem_set_bounds_crop");
	R(o, render_tex, "obs_render_canvas_texture");
	R(o, render, "obs_canvas_render");
#undef R
	CA.ok = CA.add && CA.list && CA.remove && CA.video && CA.scene_create && CA.scene_remove && CA.enum_scenes &&
		CA.set_channel && CA.name && CA.get_vi && CA.reset && CA.ref && CA.release;
#endif
}

/* ------------------------------------------------------------------ estado */
static struct {
	pthread_mutex_t mx;
	obs_canvas_t *canvas; /* referencia propia */
	obs_source_t *trans;  /* fundido en el canal 0 del lienzo */
	char cur[128];        /* escena vertical en el aire */
	bool enabled;
	int w, h;
	int trans_ms;
	/* salidas */
	obs_output_t *rec, *str;
	obs_encoder_t *venc_rec, *venc_str, *aenc;
	obs_service_t *svc;
	char rec_file[512];
	uint64_t rec_t0, str_t0;
	int rec_kbps, str_kbps;
	bool rec_with_main, str_with_main;
	char server[256];
	char str_err[160];
	/* vista previa */
	volatile bool pv_stopping;
	uint64_t pv_until, pv_last;
	bool pv_on;
	/* mensajes y guardado */
	char last_msg[200];
	bool last_ok;
	uint64_t last_t;
	bool dirty;
	float t_state, t_save;
	bool loading; /* cambiando de colección de escenas */
	/* ventana flotante con la vista previa (como un proyector, dentro de OBS) */
	void *win;
	void *view, *b_rec, *b_str, *cb_sc; /* zona de imagen y barra de controles (como Aitum) */
	obs_display_t *disp;
	bool win_open;
	int win_x, win_y, win_w, win_h;
	bool exited;
	bool trans_shown;
	volatile long n_draw, n_pv; /* diagnóstico: dibujos reales de la ventana y del panel */
	float t_diag; /* inc_showing/inc_active hechos sobre la transición (como Aitum) */
} VC = {.w = 1080, .h = 1920, .trans_ms = 300, .rec_kbps = 12000, .str_kbps = 6000};

static void vc_msg(bool ok, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(VC.last_msg, sizeof(VC.last_msg), fmt, ap);
	va_end(ap);
	VC.last_ok = ok;
	VC.last_t = os_gettime_ns();
	blog(ok ? LOG_INFO : LOG_WARNING, "[ai-viral-clips] Lienzo vertical: %s", VC.last_msg);
}


/* abrir con el CRT de este plugin: os_fopen devuelve un FILE* del CRT de libobs y mezclarlos corrompe el montón */
static FILE *vc_fopen(const char *path, const wchar_t *mode)
{
	wchar_t *w = NULL;
	if (!path || !os_utf8_to_wcs_ptr(path, 0, &w) || !w)
		return NULL;
	FILE *f = _wfopen(w, mode);
	bfree(w);
	return f;
}

/* ------------------------------------------------------------------ ajustes (vcanvas.json en la config del plugin) */
static void vc_settings_save(obs_data_t *scenes_backup);
static int vc_import_into(obs_scene_t *dst);
static void vc_repair_items(void);

static obs_data_t *vc_settings_file(void)
{
	char *p = obs_module_config_path("vcanvas.json");
	obs_data_t *d = p ? obs_data_create_from_json_file_safe(p, "bak") : NULL;
	bfree(p);
	return d ? d : obs_data_create();
}

/* lee los ajustes y los APLICA (solo al arrancar) */
static obs_data_t *vc_settings_load(void)
{
	obs_data_t *d = vc_settings_file();
	obs_data_set_default_int(d, "w", 1080);
	obs_data_set_default_int(d, "h", 1920);
	obs_data_set_default_int(d, "rec_kbps", 12000);
	obs_data_set_default_int(d, "str_kbps", 6000);
	obs_data_set_default_int(d, "trans_ms", 300);
	VC.enabled = obs_data_get_bool(d, "enabled");
	VC.w = (int)obs_data_get_int(d, "w");
	VC.h = (int)obs_data_get_int(d, "h");
	VC.rec_kbps = (int)obs_data_get_int(d, "rec_kbps");
	VC.str_kbps = (int)obs_data_get_int(d, "str_kbps");
	VC.trans_ms = (int)obs_data_get_int(d, "trans_ms");
	VC.rec_with_main = obs_data_get_bool(d, "rec_with_main");
	VC.str_with_main = obs_data_get_bool(d, "str_with_main");
	snprintf(VC.server, sizeof(VC.server), "%s", obs_data_get_string(d, "server"));
	obs_data_set_default_bool(d, "win_open", false);
	VC.win_open = obs_data_get_bool(d, "win_open");
	VC.win_x = (int)obs_data_get_int(d, "win_x");
	VC.win_y = (int)obs_data_get_int(d, "win_y");
	VC.win_w = (int)obs_data_get_int(d, "win_w");
	VC.win_h = (int)obs_data_get_int(d, "win_h");
	if (VC.w < 360 || VC.w > 2160 || VC.h < 640 || VC.h > 3840) {
		VC.w = 1080;
		VC.h = 1920;
	}
	return d;
}

/* ------------------------------------------------------------------ utilidades de escenas */
struct vc_find {
	const char *name;
	obs_source_t *found;
	int count;
	obs_source_t *first;
};
static bool vc_find_cb(void *p, obs_source_t *src)
{
	struct vc_find *f = p;
	f->count++;
	if (!f->first)
		f->first = src;
	if (f->name && strcmp(obs_source_get_name(src), f->name) == 0)
		f->found = src;
	return true;
}
/* escena del lienzo vertical por nombre (sin referencia extra) */
static obs_source_t *vc_scene_src(const char *name)
{
	if (!VC.canvas)
		return NULL;
	struct vc_find f = {.name = name};
	CA.enum_scenes(VC.canvas, vc_find_cb, &f);
	return f.found;
}
static obs_scene_t *vc_scene(const char *name)
{
	obs_source_t *s = vc_scene_src(name);
	return s ? obs_scene_from_source(s) : NULL;
}

static void vc_canvas_size(float *W, float *H)
{
	struct obs_video_info ovi;
	if (VC.canvas && CA.get_vi(VC.canvas, &ovi)) {
		*W = (float)ovi.base_width;
		*H = (float)ovi.base_height;
	} else {
		*W = (float)VC.w;
		*H = (float)VC.h;
	}
}

/* capa transparente de efectos (intro, transiciones, memes) encima de una escena vertical */
static void vc_overlay_in(obs_scene_t *scene)
{
	float W, H;
	vc_canvas_size(&W, &H);
	obs_source_t *ov = obs_get_source_by_name(VC_OVERLAY);
	if (!ov) {
		obs_data_t *s = obs_data_create();
		obs_data_set_string(s, "url", "http://127.0.0.1:17860/web/live-overlay.html?v=1");
		obs_data_set_int(s, "width", (int)W);
		obs_data_set_int(s, "height", (int)H);
		obs_data_set_bool(s, "reroute_audio", true);
		obs_data_set_bool(s, "shutdown", false);
		ov = obs_source_create("browser_source", VC_OVERLAY, s, NULL);
		obs_data_release(s);
	}
	if (!ov)
		return;
	obs_sceneitem_t *it = obs_scene_find_source(scene, VC_OVERLAY); /* sin referencia extra */
	if (!it)
		it = obs_scene_add(scene, ov);
	if (it) {
		obs_sceneitem_set_locked(it, true);
		obs_sceneitem_set_order(it, OBS_ORDER_MOVE_TOP);
	}
	obs_source_release(ov);
}

/* ------------------------------------------------------------------ copia de seguridad de las escenas verticales */
/* OBS guarda los lienzos con la colección de escenas; esta copia propia permite recrearlos si una colección no los
   trae (p. ej. al activar el vertical en otra colección o con una versión de OBS que no los guarda). */
static bool vc_backup_item_cb(obs_scene_t *scene, obs_sceneitem_t *it, void *p)
{
	(void)scene;
	obs_data_array_t *arr = p;
	obs_source_t *src = obs_sceneitem_get_source(it);
	if (!src || strcmp(obs_source_get_name(src), VC_OVERLAY) == 0)
		return true;
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "source", obs_source_get_name(src));
	obs_data_set_bool(d, "visible", obs_sceneitem_visible(it));
	obs_data_set_bool(d, "locked", obs_sceneitem_locked(it));
	struct vec2 pos, sc, bo;
	obs_sceneitem_get_pos(it, &pos);
	obs_sceneitem_get_scale(it, &sc);
	obs_sceneitem_get_bounds(it, &bo);
	obs_data_set_double(d, "px", pos.x);
	obs_data_set_double(d, "py", pos.y);
	obs_data_set_double(d, "sx", sc.x);
	obs_data_set_double(d, "sy", sc.y);
	obs_data_set_double(d, "rot", obs_sceneitem_get_rot(it));
	obs_data_set_int(d, "align", obs_sceneitem_get_alignment(it));
	obs_data_set_int(d, "btype", obs_sceneitem_get_bounds_type(it));
	obs_data_set_int(d, "balign", obs_sceneitem_get_bounds_alignment(it));
	obs_data_set_double(d, "bx", bo.x);
	obs_data_set_double(d, "by", bo.y);
	obs_data_set_bool(d, "bcrop", obs_sceneitem_get_bounds_type(it) == OBS_BOUNDS_SCALE_OUTER);
	struct obs_sceneitem_crop cr;
	obs_sceneitem_get_crop(it, &cr);
	obs_data_set_int(d, "cl", cr.left);
	obs_data_set_int(d, "ct", cr.top);
	obs_data_set_int(d, "cr", cr.right);
	obs_data_set_int(d, "cb", cr.bottom);
	obs_data_array_push_back(arr, d);
	obs_data_release(d);
	return true;
}
static bool vc_backup_scene_cb(void *p, obs_source_t *src)
{
	obs_data_array_t *scenes = p;
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "name", obs_source_get_name(src));
	obs_data_array_t *items = obs_data_array_create();
	obs_scene_enum_items(obs_scene_from_source(src), vc_backup_item_cb, items);
	obs_data_set_array(d, "items", items);
	obs_data_array_release(items);
	obs_data_array_push_back(scenes, d);
	obs_data_release(d);
	return true;
}
static obs_data_t *vc_backup(void)
{
	if (!VC.canvas)
		return NULL;
	obs_data_t *b = obs_data_create();
	obs_data_array_t *scenes = obs_data_array_create();
	CA.enum_scenes(VC.canvas, vc_backup_scene_cb, scenes);
	obs_data_set_array(b, "scenes", scenes);
	obs_data_array_release(scenes);
	obs_data_set_string(b, "current", VC.cur);
	return b;
}
static void vc_restore(obs_data_t *b)
{
	obs_data_array_t *scenes = obs_data_get_array(b, "scenes");
	size_t n = scenes ? obs_data_array_count(scenes) : 0;
	for (size_t i = 0; i < n; i++) {
		obs_data_t *sd = obs_data_array_item(scenes, i);
		const char *name = obs_data_get_string(sd, "name");
		if (*name && !vc_scene_src(name)) {
			obs_scene_t *sc = CA.scene_create(VC.canvas, name);
			obs_data_array_t *items = obs_data_get_array(sd, "items");
			size_t m = items ? obs_data_array_count(items) : 0;
			for (size_t k = 0; sc && k < m; k++) {
				obs_data_t *it = obs_data_array_item(items, k);
				obs_source_t *src = obs_get_source_by_name(obs_data_get_string(it, "source"));
				obs_sceneitem_t *si = src ? obs_scene_add(sc, src) : NULL;
				if (si) {
					struct vec2 pos = {(float)obs_data_get_double(it, "px"), (float)obs_data_get_double(it, "py")};
					struct vec2 scl = {(float)obs_data_get_double(it, "sx"), (float)obs_data_get_double(it, "sy")};
					struct vec2 bo = {(float)obs_data_get_double(it, "bx"), (float)obs_data_get_double(it, "by")};
					obs_sceneitem_set_alignment(si, (uint32_t)obs_data_get_int(it, "align"));
					obs_sceneitem_set_pos(si, &pos);
					obs_sceneitem_set_scale(si, &scl);
					obs_sceneitem_set_rot(si, (float)obs_data_get_double(it, "rot"));
					obs_sceneitem_set_bounds_type(si, (enum obs_bounds_type)obs_data_get_int(it, "btype"));
					obs_sceneitem_set_bounds_alignment(si, (uint32_t)obs_data_get_int(it, "balign"));
					obs_sceneitem_set_bounds(si, &bo);
					if (CA.bounds_crop)
						CA.bounds_crop(si, obs_data_get_bool(it, "bcrop"));
					struct obs_sceneitem_crop cr = {(int)obs_data_get_int(it, "cl"), (int)obs_data_get_int(it, "ct"),
									(int)obs_data_get_int(it, "cr"), (int)obs_data_get_int(it, "cb")};
					obs_sceneitem_set_crop(si, &cr);
					obs_sceneitem_set_visible(si, obs_data_get_bool(it, "visible"));
					obs_sceneitem_set_locked(si, obs_data_get_bool(it, "locked"));
				}
				obs_source_release(src);
				obs_data_release(it);
			}
			obs_data_array_release(items);
			if (sc) {
				vc_overlay_in(sc);
				obs_scene_release(sc);
			}
		}
		obs_data_release(sd);
	}
	obs_data_array_release(scenes);
	const char *cur = obs_data_get_string(b, "current");
	if (*cur && vc_scene_src(cur))
		snprintf(VC.cur, sizeof(VC.cur), "%s", cur);
}

static void vc_settings_save(obs_data_t *backup)
{
	obs_data_t *d = vc_settings_file(); /* conserva lo que no se toca aquí (copias de escenas, ventana) sin pisar lo de memoria */
	obs_data_set_bool(d, "enabled", VC.enabled);
	obs_data_set_int(d, "w", VC.w);
	obs_data_set_int(d, "h", VC.h);
	obs_data_set_int(d, "rec_kbps", VC.rec_kbps);
	obs_data_set_int(d, "str_kbps", VC.str_kbps);
	obs_data_set_int(d, "trans_ms", VC.trans_ms);
	obs_data_set_bool(d, "rec_with_main", VC.rec_with_main);
	obs_data_set_bool(d, "str_with_main", VC.str_with_main);
	obs_data_set_string(d, "server", VC.server);
	obs_data_set_bool(d, "win_open", VC.win_open);
	if (VC.win_w > 0) {
		obs_data_set_int(d, "win_x", VC.win_x);
		obs_data_set_int(d, "win_y", VC.win_y);
		obs_data_set_int(d, "win_w", VC.win_w);
		obs_data_set_int(d, "win_h", VC.win_h);
	}
	if (backup) {
		char *col = obs_frontend_get_current_scene_collection();
		obs_data_t *by = obs_data_get_obj(d, "backup");
		if (!by)
			by = obs_data_create();
		obs_data_set_obj(by, col ? col : "", backup); /* una copia por colección de escenas */
		obs_data_set_obj(d, "backup", by);
		obs_data_release(by);
		bfree(col);
	}
	char *p = obs_module_config_path("vcanvas.json");
	if (p) {
		char *dir = obs_module_config_path("");
		if (dir)
			os_mkdirs(dir);
		bfree(dir);
		obs_data_save_json_safe(d, p, "tmp", "bak");
	}
	bfree(p);
	obs_data_release(d);
}
static void vc_save_now(void)
{
	obs_data_t *b = vc_backup();
	vc_settings_save(b);
	obs_data_release(b);
	VC.dirty = false;
}


/* ------------------------------------------------------------------ ventana flotante de vista previa */
#ifdef _WIN32
static void vc_draw(void *param, uint32_t cx, uint32_t cy)
{
	(void)param;
	obs_canvas_t *c = VC.canvas;
	struct obs_video_info ovi;
	if (!c || (!CA.render && !CA.render_tex) || !CA.get_vi(c, &ovi) || !ovi.base_width || !ovi.base_height)
		return;
	float W = (float)ovi.base_width, H = (float)ovi.base_height;
	float k = (float)cx / W < (float)cy / H ? (float)cx / W : (float)cy / H;
	int vw = (int)(W * k), vh = (int)(H * k);
	gs_viewport_push();
	gs_projection_push();
	gs_ortho(0.0f, W, 0.0f, H, -100.0f, 100.0f);
	gs_set_viewport(((int)cx - vw) / 2, ((int)cy - vh) / 2, vw, vh);
	const bool prev_srgb = gs_set_linear_srgb(true);
	VC.n_draw++;
	/* como hace Aitum: dibujar las escenas del lienzo directamente (su textura solo existe mientras algo lo codifica) */
	if (CA.render)
		CA.render(c);
	else
		CA.render_tex(c);
	gs_set_linear_srgb(prev_srgb);
	gs_projection_pop();
	gs_viewport_pop();
}

static void vc_display_make(HWND h)
{
	if (VC.disp || !VC.canvas)
		return;
	RECT r;
	GetClientRect(h, &r);
	struct gs_init_data gi = {0};
	gi.window.hwnd = h; /* la zona de imagen (ventana hija), no la barra de controles */
	gi.cx = (uint32_t)(r.right > 1 ? r.right : 1);
	gi.cy = (uint32_t)(r.bottom > 1 ? r.bottom : 1);
	gi.format = GS_BGRA;
	gi.zsformat = GS_ZS_NONE;
	VC.disp = obs_display_create(&gi, 0x101014);
	if (VC.disp)
		obs_display_add_draw_callback(VC.disp, vc_draw, NULL);
}

static void vc_display_free(void)
{
	if (VC.disp) {
		obs_display_remove_draw_callback(VC.disp, vc_draw, NULL);
		obs_display_destroy(VC.disp);
		VC.disp = NULL;
	}
}

static void vc_win_remember(HWND h)
{
	RECT r;
	if (GetWindowRect(h, &r) && !IsIconic(h)) {
		VC.win_x = r.left;
		VC.win_y = r.top;
		VC.win_w = r.right - r.left;
		VC.win_h = r.bottom - r.top;
	}
}

#define VC_BAR_H 40
#define VC_ID_REC 101
#define VC_ID_STR 102
#define VC_ID_SC 103
static bool vc_set_program(const char *name, bool animate);
static void vc_rec_start(void);
static void vc_rec_stop(void);
static void vc_str_start(void);
static void vc_str_stop(void);
static void vc_settings_save(obs_data_t *scenes_backup);

static void vc_win_layout(HWND h)
{
	RECT r;
	GetClientRect(h, &r);
	int w = r.right, ih = r.bottom - VC_BAR_H;
	if (ih < 1)
		ih = 1;
	if (VC.view)
		MoveWindow((HWND)VC.view, 0, 0, w, ih, TRUE);
	if (VC.disp)
		obs_display_resize(VC.disp, (uint32_t)(w > 0 ? w : 1), (uint32_t)ih);
	int y = ih + 6, bh = VC_BAR_H - 12, bw = (w - 24) / 4;
	if (bw < 40)
		bw = 40;
	if (VC.b_rec)
		MoveWindow((HWND)VC.b_rec, 6, y, bw, bh, TRUE);
	if (VC.b_str)
		MoveWindow((HWND)VC.b_str, 12 + bw, y, bw, bh, TRUE);
	if (VC.cb_sc)
		MoveWindow((HWND)VC.cb_sc, 18 + 2 * bw, y, w - (24 + 2 * bw), 300, TRUE);
}

/* nombres de las escenas verticales para la lista desplegable */
struct vc_names {
	char names[32][128];
	int n;
};
static bool vc_names_cb(void *p, obs_source_t *src)
{
	struct vc_names *v = p;
	if (v->n < 32)
		snprintf(v->names[v->n++], 128, "%s", obs_source_get_name(src));
	return true;
}

/* hilo de la interfaz: texto de los botones y lista de escenas al día */
static void vc_win_sync(void)
{
	if (!VC.win || !VC.canvas)
		return;
	bool rec = VC.rec && obs_output_active(VC.rec), str = VC.str && obs_output_active(VC.str);
	SetWindowTextW((HWND)VC.b_rec, rec ? L"■ Detener" : L"● Grabar");
	SetWindowTextW((HWND)VC.b_str, str ? L"■ Cortar" : L"▶ Directo");
	struct vc_names v = {0};
	CA.enum_scenes(VC.canvas, vc_names_cb, &v);
	HWND cb = (HWND)VC.cb_sc;
	int cnt = (int)SendMessageW(cb, CB_GETCOUNT, 0, 0), sel = -1;
	bool same = cnt == v.n;
	for (int i = 0; same && i < v.n; i++) {
		wchar_t wb[128], *w = NULL;
		SendMessageW(cb, CB_GETLBTEXT, i, (LPARAM)wb);
		os_utf8_to_wcs_ptr(v.names[i], 0, &w);
		same = w && wcscmp(w, wb) == 0;
		bfree(w);
	}
	if (!same) {
		SendMessageW(cb, CB_RESETCONTENT, 0, 0);
		for (int i = 0; i < v.n; i++) {
			wchar_t *w = NULL;
			os_utf8_to_wcs_ptr(v.names[i], 0, &w);
			if (w)
				SendMessageW(cb, CB_ADDSTRING, 0, (LPARAM)w);
			bfree(w);
		}
	}
	for (int i = 0; i < v.n; i++)
		if (strcmp(v.names[i], VC.cur) == 0)
			sel = i;
	if ((int)SendMessageW(cb, CB_GETCURSEL, 0, 0) != sel && !SendMessageW(cb, CB_GETDROPPEDSTATE, 0, 0))
		SendMessageW(cb, CB_SETCURSEL, sel, 0);
}
static void vc_win_sync_task(void *p)
{
	(void)p;
	vc_win_sync();
}

static LRESULT CALLBACK vc_view_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
	if (m == WM_ERASEBKGND)
		return 1;
	return DefWindowProcW(h, m, wp, lp);
}

static LRESULT CALLBACK vc_wndproc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
	switch (m) {
	case WM_CREATE: {
		HINSTANCE inst = GetModuleHandleW(NULL);
		HFONT f = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
		VC.view = CreateWindowExW(0, L"AIVCVerticalView", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 10, 10, h, NULL,
					  inst, NULL);
		VC.b_rec = CreateWindowExW(0, L"BUTTON", L"● Grabar", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 10, 10, h,
					   (HMENU)(INT_PTR)VC_ID_REC, inst, NULL);
		VC.b_str = CreateWindowExW(0, L"BUTTON", L"▶ Directo", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 10, 10, h,
					   (HMENU)(INT_PTR)VC_ID_STR, inst, NULL);
		VC.cb_sc = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | CBS_DROPDOWNLIST, 0, 0, 10, 300,
					   h, (HMENU)(INT_PTR)VC_ID_SC, inst, NULL);
		SendMessageW((HWND)VC.b_rec, WM_SETFONT, (WPARAM)f, TRUE);
		SendMessageW((HWND)VC.b_str, WM_SETFONT, (WPARAM)f, TRUE);
		SendMessageW((HWND)VC.cb_sc, WM_SETFONT, (WPARAM)f, TRUE);
		return 0;
	}
	case WM_COMMAND: {
		int id = LOWORD(wp), code = HIWORD(wp);
		if (id == VC_ID_REC && code == BN_CLICKED) {
			if (VC.rec && obs_output_active(VC.rec))
				vc_rec_stop();
			else
				vc_rec_start();
			vc_win_sync();
		} else if (id == VC_ID_STR && code == BN_CLICKED) {
			if (VC.str && obs_output_active(VC.str))
				vc_str_stop();
			else
				vc_str_start();
			vc_win_sync();
		} else if (id == VC_ID_SC && code == CBN_SELCHANGE) {
			int i = (int)SendMessageW((HWND)VC.cb_sc, CB_GETCURSEL, 0, 0);
			wchar_t wb[128];
			if (i >= 0 && SendMessageW((HWND)VC.cb_sc, CB_GETLBTEXT, i, (LPARAM)wb) != CB_ERR) {
				char *u = NULL;
				os_wcs_to_utf8_ptr(wb, 0, &u);
				if (u && vc_set_program(u, true)) {
					VC.dirty = true;
					vc_settings_save(NULL);
				}
				bfree(u);
			}
		}
		return 0;
	}
	case WM_CTLCOLORSTATIC:
	case WM_CTLCOLORBTN: {
		static HBRUSH br = NULL;
		if (!br)
			br = CreateSolidBrush(RGB(24, 24, 30));
		SetBkColor((HDC)wp, RGB(24, 24, 30));
		return (LRESULT)br;
	}
	case WM_SIZING: { /* mantiene 9:16 en la zona de imagen (la barra de controles va aparte) */
		RECT *r = (RECT *)lp, frame = {0, 0, 0, 0};
		AdjustWindowRectEx(&frame, (DWORD)GetWindowLongPtrW(h, GWL_STYLE), FALSE, (DWORD)GetWindowLongPtrW(h, GWL_EXSTYLE));
		int fw = frame.right - frame.left, fh = frame.bottom - frame.top + VC_BAR_H;
		float W, H;
		vc_canvas_size(&W, &H);
		int cw = (r->right - r->left) - fw, ch = (r->bottom - r->top) - fh;
		if (wp == WMSZ_TOP || wp == WMSZ_BOTTOM)
			cw = (int)(ch * W / H);
		else
			ch = (int)(cw * H / W);
		if (wp == WMSZ_TOP || wp == WMSZ_TOPLEFT || wp == WMSZ_TOPRIGHT)
			r->top = r->bottom - ch - fh;
		else
			r->bottom = r->top + ch + fh;
		if (wp == WMSZ_LEFT || wp == WMSZ_TOPLEFT || wp == WMSZ_BOTTOMLEFT)
			r->left = r->right - cw - fw;
		else
			r->right = r->left + cw + fw;
		return TRUE;
	}
	case WM_SIZE:
		vc_win_layout(h);
		return 0;
	case WM_EXITSIZEMOVE:
		vc_win_remember(h);
		VC.dirty = true;
		return 0;
	case WM_ERASEBKGND: {
		RECT r;
		GetClientRect(h, &r);
		r.top = r.bottom - VC_BAR_H;
		static HBRUSH bg = NULL;
		if (!bg)
			bg = CreateSolidBrush(RGB(24, 24, 30));
		FillRect((HDC)wp, &r, bg);
		return 1;
	}
	case WM_CLOSE: /* cerrar = ocultar; se vuelve a abrir desde el panel */
		vc_win_remember(h);
		vc_display_free();
		ShowWindow(h, SW_HIDE);
		VC.win_open = false;
		VC.dirty = true;
		return 0;
	}
	return DefWindowProcW(h, m, wp, lp);
}

static void vc_window_show(void)
{
	if (!VC.canvas)
		return;
	HWND h = (HWND)VC.win;
	if (!h) {
		static bool reg = false;
		HINSTANCE inst = GetModuleHandleW(NULL);
		if (!reg) {
			WNDCLASSEXW wc = {sizeof(wc)};
			wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
			wc.lpfnWndProc = vc_wndproc;
			wc.hInstance = inst;
			wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
			wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
			wc.lpszClassName = L"AIVCVerticalPreview";
			reg = RegisterClassExW(&wc) != 0;
			WNDCLASSEXW vc2 = {sizeof(vc2)};
			vc2.style = CS_HREDRAW | CS_VREDRAW;
			vc2.lpfnWndProc = vc_view_proc;
			vc2.hInstance = inst;
			vc2.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
			vc2.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
			vc2.lpszClassName = L"AIVCVerticalView";
			RegisterClassExW(&vc2);
		}
		HWND owner = (HWND)obs_frontend_get_main_window_handle();
		float W, H;
		vc_canvas_size(&W, &H);
		RECT r = {0, 0, 300, (LONG)(300 * H / W) + VC_BAR_H};
		DWORD st = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MINIMIZEBOX | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
		AdjustWindowRectEx(&r, st, FALSE, 0);
		int x = CW_USEDEFAULT, y = CW_USEDEFAULT, w = r.right - r.left, hh = r.bottom - r.top;
		if (VC.win_w > 100 && VC.win_h > 100) { /* donde lo dejó el creador, si sigue en una pantalla */
			RECT want = {VC.win_x, VC.win_y, VC.win_x + VC.win_w, VC.win_y + VC.win_h};
			if (MonitorFromRect(&want, MONITOR_DEFAULTTONULL)) {
				x = VC.win_x;
				y = VC.win_y;
				w = VC.win_w;
				hh = VC.win_h;
			}
		}
		h = CreateWindowExW(0, L"AIVCVerticalPreview", L"PRO para OBS Studio · Vertical 9:16", st, x, y, w, hh, owner, NULL, inst, NULL);
		VC.win = h;
		if (h)
			vc_win_layout(h);
	}
	if (!h)
		return;
	ShowWindow(h, SW_SHOWNOACTIVATE);
	vc_display_make((HWND)VC.view);
	vc_win_sync();
	VC.win_open = true;
}

static void vc_window_hide(bool remember_closed)
{
	HWND h = (HWND)VC.win;
	vc_display_free();
	if (h) {
		vc_win_remember(h);
		ShowWindow(h, SW_HIDE);
	}
	if (remember_closed)
		VC.win_open = false;
}

static void vc_window_destroy(void)
{
	vc_display_free();
	if (VC.win) {
		DestroyWindow((HWND)VC.win);
		VC.win = NULL;
		VC.view = VC.b_rec = VC.b_str = VC.cb_sc = NULL;
	}
}
#else
static void vc_window_show(void) {}
static void vc_window_hide(bool r) { (void)r; }
static void vc_window_destroy(void) {}
static void vc_win_sync_task(void *p) { (void)p; }
#endif


/* como Aitum (SwapTransition): marcar la transición del lienzo como visible y activa; sin esto OBS no
 * enciende las fuentes de las escenas verticales (pantalla y cámara quedan en 0x0 y no se dibuja nada) */
static void vc_trans_show(bool on)
{
	if (!VC.trans || VC.trans_shown == on)
		return;
	if (on) {
		obs_source_inc_showing(VC.trans);
		obs_source_inc_active(VC.trans);
	} else {
		obs_source_dec_showing(VC.trans);
		obs_source_dec_active(VC.trans);
	}
	VC.trans_shown = on;
}

/* ------------------------------------------------------------------ activar / desactivar */
static bool vc_set_program(const char *name, bool animate)
{
	obs_source_t *src = vc_scene_src(name);
	if (!src || !VC.trans)
		return false;
	if (animate && VC.trans_ms > 0)
		obs_transition_start(VC.trans, OBS_TRANSITION_MODE_AUTO, (uint32_t)VC.trans_ms, src);
	else
		obs_transition_set(VC.trans, src);
	snprintf(VC.cur, sizeof(VC.cur), "%s", name);
	return true;
}

static obs_canvas_t *vc_find_existing(void)
{
	struct vc_canvas_list l = {0};
	CA.list(&l);
	obs_canvas_t *found = NULL;
	for (size_t i = 0; i < l.canvases.num; i++) {
		obs_canvas_t *c = l.canvases.array[i];
		if (!found && c && strcmp(CA.name(c), VC_NAME) == 0 && !(CA.removed && CA.removed(c)))
			found = CA.ref(c);
		CA.release(c);
	}
	da_free(l.canvases);
	return found;
}

static bool vc_attach(void)
{
	if (!CA.ok) {
		vc_msg(false, "necesita OBS 31.1 o posterior (este OBS no tiene lienzos adicionales)");
		return false;
	}
	if (VC.canvas)
		return true;
	obs_canvas_t *c = vc_find_existing(); /* la colección de escenas ya lo trae */
	if (!c) {
		struct obs_video_info ovi;
		if (!obs_get_video_info(&ovi)) {
			vc_msg(false, "OBS no tiene vídeo iniciado");
			return false;
		}
		ovi.base_width = ovi.output_width = (uint32_t)VC.w;
		ovi.base_height = ovi.output_height = (uint32_t)VC.h;
		obs_canvas_t *nc = CA.add(VC_NAME, &ovi, VC_FLAGS);
		c = nc ? CA.ref(nc) : NULL;
		if (!c) {
			vc_msg(false, "OBS no pudo crear el lienzo vertical");
			return false;
		}
	}
	/* como Aitum: el lienzo que OBS restaura desde la colección de escenas llega SIN vídeo; hay que encenderlo,
	 * si no, no hay nada que dibujar (ventana y panel en negro) */
	if (CA.has_video && !CA.has_video(c)) {
		struct obs_video_info ovi;
		if (obs_get_video_info(&ovi)) {
			ovi.base_width = ovi.output_width = (uint32_t)VC.w;
			ovi.base_height = ovi.output_height = (uint32_t)VC.h;
			bool okv = CA.reset && CA.reset(c, &ovi);
			blog(okv ? LOG_INFO : LOG_WARNING, "[ai-viral-clips] Lienzo vertical: vídeo %dx%d %s", VC.w, VC.h,
			     okv ? "encendido" : "NO se pudo encender");
		}
	}
	{
		struct obs_video_info cv;
		bool gv = CA.get_vi(c, &cv);
		blog(LOG_INFO, "[ai-viral-clips] Lienzo vertical: conectado (vídeo %s %ux%u)", gv ? "sí" : "no",
		     gv ? cv.base_width : 0, gv ? cv.base_height : 0);
	}
	pthread_mutex_lock(&VC.mx);
	VC.canvas = c;
	if (!VC.trans)
		VC.trans = obs_source_create_private("fade_transition", "AIVC Vertical · fundido", NULL);
	if (VC.trans) {
		obs_transition_set_size(VC.trans, (uint32_t)VC.w, (uint32_t)VC.h);
		CA.set_channel(VC.canvas, 0, VC.trans);
		vc_trans_show(true);
	}
	pthread_mutex_unlock(&VC.mx);
	/* escenas: las del lienzo, o la copia de esta colección, o una nueva */
	struct vc_find f = {0};
	CA.enum_scenes(VC.canvas, vc_find_cb, &f);
	if (!f.count) {
		obs_data_t *d = vc_settings_file();
		obs_data_t *by = obs_data_get_obj(d, "backup");
		char *col = obs_frontend_get_current_scene_collection();
		obs_data_t *b = by ? obs_data_get_obj(by, col ? col : "") : NULL;
		if (b)
			vc_restore(b);
		obs_data_release(b);
		obs_data_release(by);
		obs_data_release(d);
		bfree(col);
		f = (struct vc_find){0};
		CA.enum_scenes(VC.canvas, vc_find_cb, &f);
		if (!f.count) {
			obs_scene_t *sc = CA.scene_create(VC.canvas, "Vertical 1");
			if (sc) {
				vc_import_into(sc); /* no empieza vacía: cámara arriba y contenido abajo, desde la escena horizontal */
				obs_scene_release(sc);
			}
			f = (struct vc_find){0};
			CA.enum_scenes(VC.canvas, vc_find_cb, &f);
		}
	}
	if (!*VC.cur || !vc_scene_src(VC.cur))
		snprintf(VC.cur, sizeof(VC.cur), "%s", f.first ? obs_source_get_name(f.first) : "");
	vc_set_program(VC.cur, false);
	vc_repair_items();
	if (VC.win_open)
		vc_window_show();
	VC.dirty = true;
	return true;
}

static void vc_outputs_stop(void);
static void vc_preview_stop(void);

/* suelta el lienzo (al cambiar de colección o al desactivar); remove=true lo borra de la colección */
static void vc_detach(bool remove)
{
	if (!VC.canvas)
		return;
	vc_outputs_stop();
	vc_preview_stop();
	vc_window_hide(false);
	if (remove)
		vc_save_now();
	pthread_mutex_lock(&VC.mx);
	obs_canvas_t *c = VC.canvas;
	VC.canvas = NULL;
	pthread_mutex_unlock(&VC.mx);
	CA.set_channel(c, 0, NULL);
	vc_trans_show(false);
	if (remove)
		CA.remove(c);
	CA.release(c);
}

/* ------------------------------------------------------------------ salidas: grabación y transmisión */
static const char *vc_pick_encoder(void)
{
	static const char *ids[] = {"obs_nvenc_h264_tex", "jim_nvenc", "obs_nvenc_h264_cuda", "h264_texture_amf",
				    "obs_qsv11_v2", "obs_qsv11", "obs_x264"};
	for (size_t i = 0; i < sizeof(ids) / sizeof(*ids); i++)
		if (obs_get_encoder_codec(ids[i]))
			return ids[i];
	return "obs_x264";
}

static obs_encoder_t *vc_venc(const char *name, int kbps, bool cbr)
{
	const char *id = vc_pick_encoder();
	obs_data_t *s = obs_data_create();
	bool x264 = strcmp(id, "obs_x264") == 0;
	obs_data_set_string(s, "rate_control", cbr ? "CBR" : (x264 ? "CRF" : "VBR"));
	obs_data_set_int(s, "bitrate", kbps);
	obs_data_set_int(s, "max_bitrate", kbps * 3 / 2);
	obs_data_set_int(s, "crf", 20);
	obs_data_set_int(s, "keyint_sec", 2);
	obs_data_set_string(s, "preset", x264 ? "veryfast" : "p5");
	obs_data_set_string(s, "preset2", "p5");
	obs_data_set_string(s, "profile", "high");
	obs_data_set_int(s, "bf", 2);
	obs_encoder_t *e = obs_video_encoder_create(id, name, s, NULL);
	obs_data_release(s);
	if (e)
		obs_encoder_set_video(e, CA.video(VC.canvas));
	return e;
}

static obs_encoder_t *vc_aenc(void)
{
	if (!VC.aenc) {
		obs_data_t *s = obs_data_create();
		obs_data_set_int(s, "bitrate", 192);
		VC.aenc = obs_audio_encoder_create("ffmpeg_aac", "AIVC Vertical · AAC", s, 0, NULL);
		obs_data_release(s);
		if (VC.aenc)
			obs_encoder_set_audio(VC.aenc, obs_get_audio());
	}
	return VC.aenc;
}

static void vc_rec_start(void)
{
	if (!vc_attach())
		return;
	if (VC.rec && obs_output_active(VC.rec)) {
		vc_msg(true, "ya se está grabando en vertical");
		return;
	}
	char *dir = obs_frontend_get_current_record_output_path();
	if (!dir || !*dir || !os_file_exists(dir)) {
		vc_msg(false, "la carpeta de grabación de OBS no existe (Ajustes → Salida)");
		bfree(dir);
		return;
	}
	char stamp[64];
	time_t now = time(NULL);
	strftime(stamp, sizeof(stamp), "%Y-%m-%d %H-%M-%S", localtime(&now));
	snprintf(VC.rec_file, sizeof(VC.rec_file), "%s/%s vertical.mp4", dir, stamp);
	bfree(dir);
	if (!VC.venc_rec)
		VC.venc_rec = vc_venc("AIVC Vertical · vídeo (grabación)", VC.rec_kbps, false);
	if (!VC.rec)
		VC.rec = obs_output_create("ffmpeg_muxer", "AIVC Vertical · grabación", NULL, NULL);
	if (!VC.venc_rec || !vc_aenc() || !VC.rec) {
		vc_msg(false, "no se pudo preparar el codificador de la grabación vertical");
		return;
	}
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "path", VC.rec_file);
	obs_data_set_string(s, "muxer_settings", "movflags=frag_keyframe+empty_moov+delay_moov"); /* legible aunque OBS se cierre mal */
	obs_output_update(VC.rec, s);
	obs_data_release(s);
	obs_output_set_video_encoder(VC.rec, VC.venc_rec);
	obs_output_set_audio_encoder(VC.rec, VC.aenc, 0);
	if (obs_output_start(VC.rec)) {
		VC.rec_t0 = os_gettime_ns();
		vc_msg(true, "grabando en vertical: %s", VC.rec_file);
	} else {
		const char *e = obs_output_get_last_error(VC.rec);
		vc_msg(false, "no se pudo empezar a grabar en vertical%s%s", e ? ": " : "", e ? e : "");
	}
}

static void vc_rec_stop(void)
{
	if (VC.rec && obs_output_active(VC.rec)) {
		obs_output_stop(VC.rec);
		vc_msg(true, "grabación vertical guardada: %s", VC.rec_file);
	}
}

/* clave cifrada con DPAPI por el panel (nunca se registra) */
static bool vc_stream_key(char *out, size_t sz)
{
	out[0] = 0;
#ifdef _WIN32
	char *p = aivc_shared_path("vcanvas_stream.bin");
	size_t n = 0;
	uint8_t *buf = NULL;
	FILE *f = p ? vc_fopen(p, L"rb") : NULL;
	bfree(p);
	if (!f)
		return false;
	fseek(f, 0, SEEK_END);
	long len = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (len > 0 && len < 65536) {
		buf = bmalloc((size_t)len);
		n = fread(buf, 1, (size_t)len, f);
	}
	fclose(f);
	bool ok = false;
	if (buf && n) {
		DATA_BLOB in = {(DWORD)n, buf}, plain = {0};
		if (CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &plain)) {
			size_t k = plain.cbData < sz - 1 ? plain.cbData : sz - 1;
			memcpy(out, plain.pbData, k);
			out[k] = 0;
			SecureZeroMemory(plain.pbData, plain.cbData);
			LocalFree(plain.pbData);
			ok = k > 0;
		}
	}
	bfree(buf);
	return ok;
#else
	(void)sz;
	return false;
#endif
}

static void vc_str_start(void)
{
	if (!vc_attach())
		return;
	if (VC.str && obs_output_active(VC.str)) {
		vc_msg(true, "ya se está transmitiendo en vertical");
		return;
	}
	char key[512];
	if (!*VC.server || !vc_stream_key(key, sizeof(key))) {
		vc_msg(false, "falta el servidor o la clave de transmisión vertical (Panel → Vertical → Transmisión)");
		return;
	}
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "server", VC.server);
	obs_data_set_string(s, "key", key);
	SecureZeroMemory(key, sizeof(key));
	if (!VC.svc)
		VC.svc = obs_service_create_private("rtmp_custom", "AIVC Vertical · servicio", s);
	else
		obs_service_update(VC.svc, s);
	obs_data_release(s);
	if (!VC.venc_str)
		VC.venc_str = vc_venc("AIVC Vertical · vídeo (transmisión)", VC.str_kbps, true);
	if (!VC.str)
		VC.str = obs_output_create("rtmp_output", "AIVC Vertical · transmisión", NULL, NULL);
	if (!VC.svc || !VC.venc_str || !vc_aenc() || !VC.str) {
		vc_msg(false, "no se pudo preparar la transmisión vertical");
		return;
	}
	obs_output_set_service(VC.str, VC.svc);
	obs_output_set_video_encoder(VC.str, VC.venc_str);
	obs_output_set_audio_encoder(VC.str, VC.aenc, 0);
	VC.str_err[0] = 0;
	if (obs_output_start(VC.str)) {
		VC.str_t0 = os_gettime_ns();
		vc_msg(true, "transmitiendo en vertical a %s", VC.server);
	} else {
		const char *e = obs_output_get_last_error(VC.str);
		snprintf(VC.str_err, sizeof(VC.str_err), "%s", e ? e : "no se pudo conectar");
		vc_msg(false, "no se pudo empezar la transmisión vertical: %s", VC.str_err);
	}
}

static void vc_str_stop(void)
{
	if (VC.str && obs_output_active(VC.str)) {
		obs_output_stop(VC.str);
		vc_msg(true, "transmisión vertical detenida");
	}
}

static void vc_outputs_stop(void)
{
	vc_rec_stop();
	vc_str_stop();
}

static void vc_outputs_release(void)
{
	if (VC.rec)
		obs_output_force_stop(VC.rec);
	if (VC.str)
		obs_output_force_stop(VC.str);
	obs_output_release(VC.rec);
	obs_output_release(VC.str);
	obs_encoder_release(VC.venc_rec);
	obs_encoder_release(VC.venc_str);
	obs_encoder_release(VC.aenc);
	obs_service_release(VC.svc);
	VC.rec = VC.str = NULL;
	VC.venc_rec = VC.venc_str = VC.aenc = NULL;
	VC.svc = NULL;
}

/* ------------------------------------------------------------------ vista previa para el panel */
static void vc_jpg_write(void *ctx, void *data, int size)
{
	fwrite(data, 1, (size_t)size, (FILE *)ctx);
}

/* Vista previa para el panel: se DIBUJA el lienzo (obs_canvas_render) en una textura pequeña dentro del hilo de
 * gráficos, igual que la ventana flotante. Antes se pedían fotogramas a la salida de vídeo del lienzo, pero OBS solo
 * genera esos fotogramas mientras algo codifica el lienzo, así que el panel quedaba en negro. La compresión JPEG se
 * hace en un hilo aparte para no frenar el render de OBS. */
static struct {
	gs_texrender_t *tr;
	gs_stagesurf_t *stage;
	bool staged;
	uint32_t since; /* llamadas desde que se copió a la superficie: mapear tarde evita parar la GPU */
	int w, h;
	uint8_t *buf; /* RGBA compacto, w*h*4 */
	bool ready;
	pthread_mutex_t mx;
	os_sem_t *sem;
	pthread_t thr;
	bool thr_on;
	volatile bool quit;
	bool cb_on;
} PV;

static void *vc_pv_thread(void *p)
{
	(void)p;
	os_set_thread_name("aivc-vertical-preview");
	while (os_sem_wait(PV.sem) == 0 && !PV.quit) {
		pthread_mutex_lock(&PV.mx);
		if (!PV.ready || !PV.buf) {
			pthread_mutex_unlock(&PV.mx);
			continue;
		}
		int w = PV.w, h = PV.h;
		uint8_t *copy = bmemdup(PV.buf, (size_t)w * h * 4);
		PV.ready = false;
		pthread_mutex_unlock(&PV.mx);
		char *tmp = aivc_shared_path("vcanvas_preview.jpg.tmp");
		char *dst = aivc_shared_path("vcanvas_preview.jpg");
		FILE *f = tmp ? vc_fopen(tmp, L"wb") : NULL;
		if (f) {
			for (size_t i = 3; i < (size_t)w * h * 4; i += 4)
				copy[i] = 255;
			stbi_write_jpg_to_func(vc_jpg_write, f, w, h, 4, copy, 78);
			fclose(f);
			os_rename(tmp, dst);
		}
		bfree(tmp);
		bfree(dst);
		bfree(copy);
	}
	return NULL;
}

/* hilo de gráficos (callback del render principal) */
static void vc_pv_render(void *param, uint32_t cx, uint32_t cy)
{
	(void)param;
	(void)cx;
	(void)cy;
	if (!VC.pv_on)
		return;
	/* 1) el fotograma del ciclo anterior ya está en memoria de la CPU: copiarlo sin esperar a la GPU */
	if (PV.staged)
		PV.since++;
	if (PV.staged && PV.stage && PV.since >= 2) {
		uint8_t *d = NULL;
		uint32_t ls = 0;
		if (gs_stagesurface_map(PV.stage, &d, &ls)) {
			pthread_mutex_lock(&PV.mx);
			size_t row = (size_t)PV.w * 4;
			if (!PV.buf)
				PV.buf = bmalloc(row * PV.h);
			for (int y = 0; y < PV.h; y++)
				memcpy(PV.buf + row * y, d + (size_t)ls * y, row);
			PV.ready = true;
			pthread_mutex_unlock(&PV.mx);
			gs_stagesurface_unmap(PV.stage);
			os_sem_post(PV.sem);
		}
		PV.staged = false;
	}
	uint64_t now = os_gettime_ns();
	if (PV.staged || now - VC.pv_last < 66000000ULL) /* ~15 fotogramas por segundo */
		return;
	VC.pv_last = now;
	pthread_mutex_lock(&VC.mx);
	obs_canvas_t *c = VC.canvas ? CA.ref(VC.canvas) : NULL;
	pthread_mutex_unlock(&VC.mx);
	struct obs_video_info ovi;
	if (!c || (!CA.render && !CA.render_tex) || !CA.get_vi(c, &ovi) || !ovi.base_width || !ovi.base_height) {
		if (c)
			CA.release(c);
		return;
	}
	int w = 360, h = (int)((double)ovi.base_height * 360.0 / (double)ovi.base_width);
	if (h < 2)
		h = 2;
	if (!PV.tr)
		PV.tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (!PV.stage || PV.w != w || PV.h != h) {
		gs_stagesurface_destroy(PV.stage);
		PV.stage = gs_stagesurface_create((uint32_t)w, (uint32_t)h, GS_RGBA);
		pthread_mutex_lock(&PV.mx);
		bfree(PV.buf);
		PV.buf = NULL;
		PV.ready = false;
		PV.w = w;
		PV.h = h;
		pthread_mutex_unlock(&PV.mx);
	}
	gs_texrender_reset(PV.tr);
	if (PV.stage && gs_texrender_begin(PV.tr, (uint32_t)w, (uint32_t)h)) {
		struct vec4 clr;
		vec4_zero(&clr);
		gs_clear(GS_CLEAR_COLOR, &clr, 0.0f, 0);
		gs_ortho(0.0f, (float)ovi.base_width, 0.0f, (float)ovi.base_height, -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		const bool prev_srgb = gs_set_linear_srgb(true);
		VC.n_pv++;
		if (CA.render)
			CA.render(c);
		else
			CA.render_tex(c);
		gs_set_linear_srgb(prev_srgb);
		gs_blend_state_pop();
		gs_texrender_end(PV.tr);
		gs_stage_texture(PV.stage, gs_texrender_get_texture(PV.tr));
		PV.staged = true;
		PV.since = 0;
	}
	CA.release(c);
}

static void vc_preview_start(void)
{
	if (VC.pv_on || !VC.canvas)
		return;
	if (!PV.sem) {
		pthread_mutex_init(&PV.mx, NULL);
		os_sem_init(&PV.sem, 0);
	}
	if (!PV.thr_on) {
		PV.quit = false;
		PV.thr_on = pthread_create(&PV.thr, NULL, vc_pv_thread, NULL) == 0;
	}
	VC.pv_on = true;
	if (!PV.cb_on) {
		obs_add_main_render_callback(vc_pv_render, NULL);
		PV.cb_on = true;
	}
}

/* hilo de la interfaz */
static void vc_preview_stop(void)
{
	VC.pv_stopping = false;
	VC.pv_on = false;
	if (PV.cb_on) {
		obs_remove_main_render_callback(vc_pv_render, NULL);
		PV.cb_on = false;
	}
	if (PV.thr_on) {
		PV.quit = true;
		os_sem_post(PV.sem);
		pthread_join(PV.thr, NULL);
		PV.thr_on = false;
	}
	obs_enter_graphics();
	gs_texrender_destroy(PV.tr);
	gs_stagesurface_destroy(PV.stage);
	PV.tr = NULL;
	PV.stage = NULL;
	PV.staged = false;
	obs_leave_graphics();
}

static void vc_preview_stop_task(void *p)
{
	(void)p;
	if (os_gettime_ns() > VC.pv_until)
		vc_preview_stop();
	else
		VC.pv_stopping = false;
}

/* ------------------------------------------------------------------ estado para el panel */
struct vc_items_ctx {
	obs_data_array_t *arr;
	float W, H;
};
static bool vc_state_item_cb(obs_scene_t *scene, obs_sceneitem_t *it, void *p)
{
	(void)scene;
	struct vc_items_ctx *c = p;
	obs_source_t *src = obs_sceneitem_get_source(it);
	if (!src)
		return true;
	obs_data_t *d = obs_data_create();
	obs_data_set_int(d, "id", obs_sceneitem_get_id(it));
	obs_data_set_string(d, "name", obs_source_get_name(src));
	obs_data_set_string(d, "type", obs_source_get_unversioned_id(src));
	obs_data_set_bool(d, "visible", obs_sceneitem_visible(it));
	obs_data_set_bool(d, "locked", obs_sceneitem_locked(it));
	obs_data_set_bool(d, "overlay", strcmp(obs_source_get_name(src), VC_OVERLAY) == 0);
	obs_data_set_bool(d, "src_showing", obs_source_showing(src));
	obs_data_set_bool(d, "src_active", obs_source_active(src));
	obs_data_set_int(d, "src_w", obs_source_get_width(src));
	obs_data_set_int(d, "src_h", obs_source_get_height(src));
	obs_data_set_bool(d, "src_enabled", obs_source_enabled(src));
	/* caja en píxeles del lienzo: esquinas del cuadrado unidad transformadas */
	struct matrix4 m;
	obs_sceneitem_get_box_transform(it, &m);
	float xs[4], ys[4];
	const float ux[4] = {0, 1, 0, 1}, uy[4] = {0, 0, 1, 1};
	for (int k = 0; k < 4; k++) {
		xs[k] = ux[k] * m.x.x + uy[k] * m.y.x + m.t.x;
		ys[k] = ux[k] * m.x.y + uy[k] * m.y.y + m.t.y;
	}
	float x0 = xs[0], x1 = xs[0], y0 = ys[0], y1 = ys[0];
	for (int k = 1; k < 4; k++) {
		x0 = xs[k] < x0 ? xs[k] : x0;
		x1 = xs[k] > x1 ? xs[k] : x1;
		y0 = ys[k] < y0 ? ys[k] : y0;
		y1 = ys[k] > y1 ? ys[k] : y1;
	}
	obs_data_set_double(d, "x", x0);
	obs_data_set_double(d, "y", y0);
	obs_data_set_double(d, "w", x1 - x0);
	obs_data_set_double(d, "h", y1 - y0);
	obs_data_array_insert(c->arr, 0, d); /* el de arriba primero, como en OBS */
	obs_data_release(d);
	return true;
}
static bool vc_state_scene_cb(void *p, obs_source_t *src)
{
	struct vc_items_ctx *c = p;
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "name", obs_source_get_name(src));
	obs_data_set_bool(d, "current", strcmp(obs_source_get_name(src), VC.cur) == 0);
	struct vc_items_ctx ic = {obs_data_array_create(), c->W, c->H};
	obs_scene_enum_items(obs_scene_from_source(src), vc_state_item_cb, &ic);
	obs_data_set_array(d, "items", ic.arr);
	obs_data_array_release(ic.arr);
	obs_data_array_push_back(c->arr, d);
	obs_data_release(d);
	return true;
}
static bool vc_state_source_cb(void *p, obs_source_t *src)
{
	if (obs_source_get_type(src) != OBS_SOURCE_TYPE_INPUT)
		return true;
	const char *n = obs_source_get_name(src);
	if (!n || !*n || strncmp(n, "AIVC ", 5) == 0)
		return true;
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "name", n);
	obs_data_set_string(d, "type", obs_source_get_unversioned_id(src));
	obs_data_array_push_back((obs_data_array_t *)p, d);
	obs_data_release(d);
	return true;
}

static void vc_types(obs_data_t *d)
{
	obs_data_array_t *arr = obs_data_array_create();
	const char *id;
	for (size_t i = 0; obs_enum_input_types(i, &id); i++) {
		uint32_t fl = obs_get_source_output_flags(id);
		if (fl & (OBS_SOURCE_DEPRECATED | OBS_SOURCE_CAP_DISABLED))
			continue;
		if (strncmp(id, "aivc_", 5) == 0 && strcmp(id, "aivc_jarvis_voice") != 0)
			continue; /* filtros/fuentes internas del propio plugin */
		const char *nm = obs_source_get_display_name(id);
		if (!nm || !*nm)
			continue;
		obs_data_t *t = obs_data_create();
		obs_data_set_string(t, "id", id);
		obs_data_set_string(t, "name", nm);
		obs_data_array_push_back(arr, t);
		obs_data_release(t);
	}
	obs_data_set_array(d, "types", arr);
	obs_data_array_release(arr);
}


/* diagnóstico: qué hay realmente en el canal del lienzo y si OBS lo considera visible */
static obs_data_t *vc_diag(void)
{
	obs_data_t *g = obs_data_create();
	obs_data_set_int(g, "n_draw", VC.n_draw);
	obs_data_set_int(g, "n_pv", VC.n_pv);
	obs_data_set_bool(g, "render_fn", CA.render != NULL);
	obs_canvas_t *c = VC.canvas;
	if (c) {
		struct obs_video_info ovi;
		bool gv = CA.get_vi(c, &ovi);
		obs_data_set_bool(g, "has_video", CA.has_video ? CA.has_video(c) : gv);
		obs_data_set_int(g, "vi_w", gv ? ovi.base_width : 0);
		obs_data_set_int(g, "vi_h", gv ? ovi.base_height : 0);
		obs_source_t *ch = CA.get_channel ? CA.get_channel(c, 0) : NULL;
		obs_data_set_string(g, "ch0", ch ? obs_source_get_name(ch) : "(vacío)");
		obs_data_set_bool(g, "ch0_is_ours", ch && ch == VC.trans);
		if (ch) {
			obs_data_set_bool(g, "ch0_showing", obs_source_showing(ch));
			obs_data_set_bool(g, "ch0_active", obs_source_active(ch));
		}
		obs_source_release(ch);
	}
	if (VC.trans) {
		obs_source_t *a = obs_transition_get_active_source(VC.trans);
		obs_data_set_string(g, "trans_src", a ? obs_source_get_name(a) : "(nada)");
		if (a) {
			obs_data_set_bool(g, "scene_showing", obs_source_showing(a));
			obs_data_set_bool(g, "scene_active", obs_source_active(a));
			obs_data_set_int(g, "scene_w", obs_source_get_width(a));
			obs_data_set_int(g, "scene_h", obs_source_get_height(a));
		}
		obs_source_release(a);
		obs_data_set_int(g, "trans_w", obs_source_get_width(VC.trans));
		obs_data_set_int(g, "trans_h", obs_source_get_height(VC.trans));
	}
	return g;
}

static void vc_write_state(void)
{
	obs_data_t *d = obs_data_create();
	obs_data_set_bool(d, "available", CA.ok);
	obs_data_set_bool(d, "enabled", VC.enabled);
	obs_data_set_bool(d, "attached", VC.canvas != NULL);
	obs_data_set_bool(d, "aitum", obs_get_module("vertical-canvas") != NULL);
	float W, H;
	pthread_mutex_lock(&VC.mx);
	vc_canvas_size(&W, &H);
	obs_data_set_int(d, "w", (int)W);
	obs_data_set_int(d, "h", (int)H);
	obs_data_set_string(d, "current", VC.cur);
	{
		obs_data_t *g = vc_diag();
		obs_data_set_obj(d, "diag", g);
		VC.t_diag += 1.0f;
		if (VC.t_diag >= 10.0f) { /* también al registro de OBS, cada 10 s */
			VC.t_diag = 0;
			blog(LOG_INFO, "[ai-viral-clips] Lienzo vertical (diag): %s", obs_data_get_json(g));
		}
		obs_data_release(g);
	}
	obs_data_array_t *scenes = obs_data_array_create();
	if (VC.canvas) {
		struct vc_items_ctx c = {scenes, W, H};
		CA.enum_scenes(VC.canvas, vc_state_scene_cb, &c);
	}
	pthread_mutex_unlock(&VC.mx);
	obs_data_set_array(d, "scenes", scenes);
	obs_data_array_release(scenes);
	obs_data_array_t *srcs = obs_data_array_create();
	obs_enum_sources(vc_state_source_cb, srcs);
	obs_data_set_array(d, "sources", srcs);
	obs_data_array_release(srcs);
	vc_types(d);
	uint64_t now = os_gettime_ns();
	bool rec = VC.rec && obs_output_active(VC.rec), str = VC.str && obs_output_active(VC.str);
	obs_data_set_bool(d, "rec", rec);
	obs_data_set_int(d, "rec_s", rec ? (int)((now - VC.rec_t0) / 1000000000ULL) : 0);
	obs_data_set_string(d, "rec_file", VC.rec_file);
	obs_data_set_bool(d, "stream", str);
	obs_data_set_int(d, "stream_s", str ? (int)((now - VC.str_t0) / 1000000000ULL) : 0);
	obs_data_set_string(d, "stream_err", VC.str_err);
	obs_data_set_string(d, "server", VC.server);
	char *kp = aivc_shared_path("vcanvas_stream.bin");
	obs_data_set_bool(d, "has_key", kp && os_file_exists(kp));
	bfree(kp);
	obs_data_set_int(d, "rec_kbps", VC.rec_kbps);
	obs_data_set_int(d, "str_kbps", VC.str_kbps);
	obs_data_set_int(d, "trans_ms", VC.trans_ms);
	obs_data_set_bool(d, "rec_with_main", VC.rec_with_main);
	obs_data_set_bool(d, "str_with_main", VC.str_with_main);
	obs_data_set_bool(d, "preview", VC.pv_on);
	obs_data_set_bool(d, "window", VC.win_open && VC.disp != NULL);
	obs_data_set_string(d, "encoder", vc_pick_encoder());
	obs_data_set_string(d, "msg", VC.last_msg);
	obs_data_set_bool(d, "msg_ok", VC.last_ok);
	obs_data_set_int(d, "msg_age", VC.last_t ? (int)((now - VC.last_t) / 1000000ULL) : -1);
	obs_data_set_int(d, "time", (long long)time(NULL));
	char *p = aivc_shared_path("vcanvas_state.json");
	if (p)
		obs_data_save_json_safe(d, p, "tmp", NULL);
	bfree(p);
	obs_data_release(d);
}

/* ------------------------------------------------------------------ órdenes del panel (hilo de la interfaz) */
static char *vc_next(char **s) /* separa por tabulador */
{
	char *a = *s;
	if (!a)
		return NULL;
	char *t = strchr(a, '\t');
	if (t) {
		*t = 0;
		*s = t + 1;
	} else
		*s = NULL;
	return a;
}

static void vc_unique_name(const char *base, char *out, size_t sz, bool scene)
{
	snprintf(out, sz, "%s", base);
	for (int n = 2; n < 100; n++) {
		bool taken;
		if (scene)
			taken = vc_scene_src(out) != NULL;
		else {
			obs_source_t *s = obs_get_source_by_name(out);
			taken = s != NULL;
			obs_source_release(s);
		}
		if (!taken)
			return;
		snprintf(out, sz, "%s (%d)", base, n);
	}
}

/* coloca un elemento en una zona del lienzo: llenar (recorta), ajustar (cabe entero) o libre */
static void vc_place(obs_sceneitem_t *it, float x, float y, float w, float h, enum obs_bounds_type bt)
{
	struct vec2 pos = {x, y}, one = {1, 1}, bo = {w, h};
	obs_sceneitem_defer_update_begin(it);
	obs_sceneitem_set_alignment(it, OBS_ALIGN_LEFT | OBS_ALIGN_TOP);
	obs_sceneitem_set_rot(it, 0);
	obs_sceneitem_set_scale(it, &one);
	obs_sceneitem_set_pos(it, &pos);
	obs_sceneitem_set_bounds_type(it, bt);
	obs_sceneitem_set_bounds_alignment(it, OBS_ALIGN_CENTER);
	obs_sceneitem_set_bounds(it, &bo);
	if (CA.bounds_crop) /* «llenar» recorta lo que sobra en vez de invadir otras zonas */
		CA.bounds_crop(it, bt == OBS_BOUNDS_SCALE_OUTER);
	obs_sceneitem_defer_update_end(it);
}

static void vc_layout(obs_sceneitem_t *it, const char *how)
{
	float W, H;
	vc_canvas_size(&W, &H);
	float m = W * 0.04f, pw = W * 0.42f, ph = pw * 9.0f / 16.0f;
	if (strcmp(how, "fill") == 0)
		vc_place(it, 0, 0, W, H, OBS_BOUNDS_SCALE_OUTER);
	else if (strcmp(how, "fit") == 0)
		vc_place(it, 0, 0, W, H, OBS_BOUNDS_SCALE_INNER);
	else if (strcmp(how, "top") == 0)
		vc_place(it, 0, 0, W, H / 2, OBS_BOUNDS_SCALE_OUTER);
	else if (strcmp(how, "bottom") == 0)
		vc_place(it, 0, H / 2, W, H / 2, OBS_BOUNDS_SCALE_OUTER);
	else if (strcmp(how, "top3") == 0) /* cámara arriba (1/3) */
		vc_place(it, 0, 0, W, H / 3, OBS_BOUNDS_SCALE_OUTER);
	else if (strcmp(how, "bottom23") == 0) /* juego abajo (2/3) */
		vc_place(it, 0, H / 3, W, H * 2 / 3, OBS_BOUNDS_SCALE_OUTER);
	else if (strcmp(how, "center") == 0)
		vc_place(it, 0, (H - W * 9.0f / 16.0f) / 2, W, W * 9.0f / 16.0f, OBS_BOUNDS_SCALE_INNER);
	else if (strcmp(how, "pip_tl") == 0)
		vc_place(it, m, m, pw, ph, OBS_BOUNDS_SCALE_INNER);
	else if (strcmp(how, "pip_tr") == 0)
		vc_place(it, W - m - pw, m, pw, ph, OBS_BOUNDS_SCALE_INNER);
	else if (strcmp(how, "pip_bl") == 0)
		vc_place(it, m, H - m - ph, pw, ph, OBS_BOUNDS_SCALE_INNER);
	else if (strcmp(how, "pip_br") == 0)
		vc_place(it, W - m - pw, H - m - ph, pw, ph, OBS_BOUNDS_SCALE_INNER);
	else if (strcmp(how, "reset") == 0) {
		obs_sceneitem_set_bounds_type(it, OBS_BOUNDS_NONE);
		struct vec2 one = {1, 1}, zero = {0, 0};
		obs_sceneitem_set_scale(it, &one);
		obs_sceneitem_set_pos(it, &zero);
		obs_sceneitem_set_rot(it, 0);
	}
}


/* Reparación: las fuentes colocadas cuando el lienzo aún no tenía vídeo (tamaño 0) quedaron guardadas con tamaño 0,
 * porque OBS 31+ guarda posición y tamaño relativos al lienzo. Se recolocan para que se vean. */
static bool vc_bad(float v)
{
	return isnan(v) || isinf(v) || fabsf(v) < 1.0f;
}
static bool vc_repair_item_cb(obs_scene_t *scene, obs_sceneitem_t *it, void *p)
{
	(void)scene;
	int *n = p;
	obs_source_t *src = obs_sceneitem_get_source(it);
	if (!src || strcmp(obs_source_get_name(src), VC_OVERLAY) == 0) {
		if (src && strcmp(obs_source_get_name(src), VC_OVERLAY) == 0) {
			struct vec2 b;
			obs_sceneitem_get_bounds(it, &b);
			if (obs_sceneitem_get_bounds_type(it) != OBS_BOUNDS_NONE && (vc_bad(b.x) || vc_bad(b.y))) {
				vc_layout(it, "fill");
				(*n)++;
			}
		}
		return true;
	}
	struct vec2 pos, sc, b;
	obs_sceneitem_get_pos(it, &pos);
	obs_sceneitem_get_scale(it, &sc);
	obs_sceneitem_get_bounds(it, &b);
	bool bounded = obs_sceneitem_get_bounds_type(it) != OBS_BOUNDS_NONE;
	bool broken = isnan(pos.x) || isnan(pos.y) || isinf(pos.x) || isinf(pos.y) ||
		      (bounded ? (vc_bad(b.x) || vc_bad(b.y)) : (isnan(sc.x) || isnan(sc.y) || fabsf(sc.x) < 1e-4f || fabsf(sc.y) < 1e-4f));
	if (broken) {
		const char *id = obs_source_get_unversioned_id(src);
		bool cam = id && (strcmp(id, "dshow_input") == 0 || strcmp(id, "av_capture_input") == 0);
		vc_layout(it, cam ? "top3" : "fit");
		(*n)++;
	}
	return true;
}
static bool vc_repair_scene_cb(void *p, obs_source_t *src)
{
	obs_scene_t *sc = obs_scene_from_source(src);
	if (sc)
		obs_scene_enum_items(sc, vc_repair_item_cb, p);
	return true;
}
static void vc_repair_items(void)
{
	if (!VC.canvas)
		return;
	struct obs_video_info ovi;
	if (!CA.get_vi(VC.canvas, &ovi) || !ovi.base_width)
		return; /* sin vídeo todavía: recolocar ahora volvería a dar tamaño 0 */
	int n = 0;
	CA.enum_scenes(VC.canvas, vc_repair_scene_cb, &n);
	if (n) {
		blog(LOG_INFO, "[ai-viral-clips] Lienzo vertical: %d fuente(s) con tamaño 0 recolocada(s)", n);
		VC.dirty = true;
	}
}

static const char *vc_kind_id(const char *kind)
{
	static const char *map[][2] = {{"camara", "dshow_input"},   {"pantalla", "monitor_capture"},
				       {"juego", "game_capture"},    {"ventana", "window_capture"},
				       {"imagen", "image_source"},   {"texto", "text_gdiplus"},
				       {"navegador", "browser_source"}, {"multimedia", "ffmpeg_source"},
				       {"color", "color_source"},    {"audio", "wasapi_input_capture"}};
	for (size_t i = 0; i < sizeof(map) / sizeof(*map); i++)
		if (strcmp(kind, map[i][0]) == 0)
			return map[i][1];
	return NULL;
}

static obs_sceneitem_t *vc_item(const char *scene, const char *id, obs_scene_t **out_scene)
{
	obs_scene_t *sc = vc_scene(scene);
	if (out_scene)
		*out_scene = sc;
	return sc && id ? obs_scene_find_sceneitem_by_id(sc, (int64_t)strtoll(id, NULL, 10)) : NULL;
}


/* Importa la escena horizontal en el aire a una escena vertical: la cámara arriba (⅓) y el contenido principal
   (juego, pantalla, ventana, navegador o multimedia) abajo (⅔). Las fuentes se comparten, no se duplican. */
struct vc_imp {
	obs_source_t *cam, *content;
	int n;
	obs_source_t *others[16];
};
static bool vc_imp_cb(obs_scene_t *scene, obs_sceneitem_t *it, void *p)
{
	(void)scene;
	struct vc_imp *c = p;
	obs_source_t *s = obs_sceneitem_get_source(it);
	if (!s || !obs_sceneitem_visible(it) || strncmp(obs_source_get_name(s), "AIVC ", 5) == 0)
		return true;
	const char *id = obs_source_get_unversioned_id(s);
	uint32_t fl = obs_source_get_output_flags(s);
	if (!(fl & OBS_SOURCE_VIDEO))
		return true;
	if (!c->cam && (strcmp(id, "dshow_input") == 0 || strcmp(id, "av_capture_input") == 0))
		c->cam = s;
	else if (!c->content && (strcmp(id, "game_capture") == 0 || strcmp(id, "monitor_capture") == 0 ||
				 strcmp(id, "window_capture") == 0 || strcmp(id, "browser_source") == 0 ||
				 strcmp(id, "ffmpeg_source") == 0 || strcmp(id, "vlc_source") == 0 || strcmp(id, "scene") == 0))
		c->content = s;
	else if (c->n < 16)
		c->others[c->n++] = s;
	return true;
}
static int vc_import_into(obs_scene_t *dst)
{
	obs_source_t *cur = obs_frontend_get_current_scene();
	obs_scene_t *sc = cur ? obs_scene_from_source(cur) : NULL;
	struct vc_imp c = {0};
	if (sc)
		obs_scene_enum_items(sc, vc_imp_cb, &c);
	int added = 0;
	if (c.content) {
		obs_sceneitem_t *it = obs_scene_add(dst, c.content);
		if (it) {
			vc_layout(it, c.cam ? "bottom23" : "fill");
			added++;
		}
	}
	if (c.cam) {
		obs_sceneitem_t *it = obs_scene_add(dst, c.cam);
		if (it) {
			vc_layout(it, c.content ? "top3" : "fill");
			added++;
		}
	}
	if (!added && c.n) { /* escena sin cámara ni captura reconocible: la primera fuente de vídeo, llenando */
		obs_sceneitem_t *it = obs_scene_add(dst, c.others[0]);
		if (it) {
			vc_layout(it, "fill");
			added++;
		}
	}
	vc_overlay_in(dst);
	obs_source_release(cur);
	return added;
}

static bool vc_overlay_scene_cb(void *p, obs_source_t *src)
{
	(void)p;
	vc_overlay_in(obs_scene_from_source(src));
	return true;
}

static bool vc_count_cb(obs_scene_t *sc, obs_sceneitem_t *it, void *p)
{
	(void)sc;
	obs_source_t *s = obs_sceneitem_get_source(it);
	if (s && strcmp(obs_source_get_name(s), VC_OVERLAY) != 0)
		(*(int *)p)++;
	return true;
}

static void vc_command(char *text)
{
	char *s = text;
	char *cmd = vc_next(&s);
	if (!cmd)
		return;
	if (strcmp(cmd, "vc_enable") == 0) {
		VC.enabled = true;
		if (vc_attach()) {
			obs_scene_t *sc = vc_scene(VC.cur);
			int n = 0;
			if (sc)
				obs_scene_enum_items(sc, vc_count_cb, &n);
			if (sc && n == 0) /* escena vacía (solo la capa de efectos): traer cámara y contenido */
				vc_import_into(sc);
			vc_msg(true, "lienzo vertical %dx%d activo junto al horizontal", VC.w, VC.h);
		}
		else
			VC.enabled = false;
		vc_save_now();
		return;
	}
	if (strcmp(cmd, "vc_disable") == 0) {
		VC.enabled = false;
		vc_detach(true);
		vc_settings_save(NULL);
		vc_msg(true, "lienzo vertical desactivado (sus escenas quedan guardadas para la próxima vez)");
		return;
	}
	if (strcmp(cmd, "vc_window") == 0) { /* ventana flotante: mostrar u ocultar */
		char *v = vc_next(&s);
		if (v && atoi(v)) {
			if (VC.canvas) {
				VC.win_open = true;
				vc_window_show();
			}
		} else
			vc_window_hide(true);
		VC.dirty = true;
		vc_settings_save(NULL);
		return;
	}
	if (strcmp(cmd, "vc_preview") == 0) { /* el panel lo pide cada pocos segundos mientras está a la vista */
		VC.pv_until = os_gettime_ns() + 6000000000ULL;
		if (VC.canvas)
			vc_preview_start();
		return;
	}
	if (strcmp(cmd, "vc_set") == 0) { /* vc_set \t clave \t valor */
		char *k = vc_next(&s), *v = vc_next(&s);
		if (!k || !v)
			return;
		if (strcmp(k, "rec_kbps") == 0)
			VC.rec_kbps = atoi(v) < 2000 ? 2000 : atoi(v) > 80000 ? 80000 : atoi(v);
		else if (strcmp(k, "str_kbps") == 0)
			VC.str_kbps = atoi(v) < 1000 ? 1000 : atoi(v) > 20000 ? 20000 : atoi(v);
		else if (strcmp(k, "trans_ms") == 0)
			VC.trans_ms = atoi(v) < 0 ? 0 : atoi(v) > 3000 ? 3000 : atoi(v);
		else if (strcmp(k, "rec_with_main") == 0)
			VC.rec_with_main = atoi(v) != 0;
		else if (strcmp(k, "str_with_main") == 0)
			VC.str_with_main = atoi(v) != 0;
		else if (strcmp(k, "server") == 0)
			snprintf(VC.server, sizeof(VC.server), "%s", v);
		else if (strcmp(k, "size") == 0) { /* «1080x1920» o «720x1280» */
			int w = 0, h = 0;
			if (sscanf(v, "%dx%d", &w, &h) == 2 && w >= 360 && h >= 640 && w <= 2160 && h <= 3840) {
				if ((VC.rec && obs_output_active(VC.rec)) || (VC.str && obs_output_active(VC.str))) {
					vc_msg(false, "detén la grabación/transmisión vertical antes de cambiar el tamaño");
					return;
				}
				VC.w = w;
				VC.h = h;
				if (VC.canvas) {
					struct obs_video_info ovi;
					vc_preview_stop();
					obs_encoder_release(VC.venc_rec);
					obs_encoder_release(VC.venc_str);
					VC.venc_rec = VC.venc_str = NULL;
					if (CA.get_vi(VC.canvas, &ovi)) {
						ovi.base_width = ovi.output_width = (uint32_t)w;
						ovi.base_height = ovi.output_height = (uint32_t)h;
						if (!CA.reset(VC.canvas, &ovi))
							vc_msg(false, "OBS no pudo cambiar el tamaño del lienzo vertical");
					}
					if (VC.trans)
						obs_transition_set_size(VC.trans, (uint32_t)w, (uint32_t)h);
				}
			}
		}
		VC.dirty = true;
		vc_settings_save(NULL);
		return;
	}
	if (strcmp(cmd, "vc_rec_start") == 0) {
		vc_rec_start();
		return;
	}
	if (strcmp(cmd, "vc_rec_stop") == 0) {
		vc_rec_stop();
		return;
	}
	if (strcmp(cmd, "vc_stream_start") == 0) {
		vc_str_start();
		return;
	}
	if (strcmp(cmd, "vc_stream_stop") == 0) {
		vc_str_stop();
		return;
	}
	if (!VC.canvas) {
		vc_msg(false, "activa primero el lienzo vertical");
		return;
	}
	/* --- escenas */
	if (strcmp(cmd, "vc_scene_switch") == 0) {
		char *n = vc_next(&s);
		if (n && vc_set_program(n, true))
			VC.dirty = true;
		return;
	}
	if (strcmp(cmd, "vc_scene_add") == 0) {
		char *n = vc_next(&s), name[128];
		vc_unique_name(n && *n ? n : "Vertical", name, sizeof(name), true);
		obs_scene_t *sc = CA.scene_create(VC.canvas, name);
		if (sc) {
			vc_overlay_in(sc);
			obs_scene_release(sc);
			vc_set_program(name, true);
			vc_msg(true, "escena vertical «%s» creada", name);
		}
		VC.dirty = true;
		return;
	}
	if (strcmp(cmd, "vc_scene_rename") == 0) {
		char *o = vc_next(&s), *n = vc_next(&s);
		obs_source_t *src = o ? vc_scene_src(o) : NULL;
		if (src && n && *n && !vc_scene_src(n)) {
			obs_source_set_name(src, n);
			if (strcmp(VC.cur, o) == 0)
				snprintf(VC.cur, sizeof(VC.cur), "%s", n);
			VC.dirty = true;
		}
		return;
	}
	if (strcmp(cmd, "vc_scene_remove") == 0) {
		char *n = vc_next(&s);
		struct vc_find f = {0};
		CA.enum_scenes(VC.canvas, vc_find_cb, &f);
		obs_scene_t *sc = n ? vc_scene(n) : NULL;
		if (!sc)
			return;
		if (f.count <= 1) {
			vc_msg(false, "el lienzo vertical necesita al menos una escena");
			return;
		}
		bool was_cur = strcmp(VC.cur, n) == 0;
		CA.scene_remove(sc);
		if (was_cur) {
			f = (struct vc_find){0};
			CA.enum_scenes(VC.canvas, vc_find_cb, &f);
			if (f.first)
				vc_set_program(obs_source_get_name(f.first), true);
		}
		VC.dirty = true;
		return;
	}
	/* --- fuentes */
	if (strcmp(cmd, "vc_add") == 0) { /* fuente existente */
		char *sn = vc_next(&s), *src = vc_next(&s);
		obs_scene_t *sc = sn ? vc_scene(sn) : NULL;
		obs_source_t *so = src ? obs_get_source_by_name(src) : NULL;
		if (sc && so) {
			obs_sceneitem_t *it = obs_scene_add(sc, so);
			if (it) {
				vc_layout(it, "fit");
				vc_overlay_in(sc); /* la capa de efectos siempre encima */
				vc_msg(true, "«%s» añadida a «%s»", src, sn);
			}
			VC.dirty = true;
		}
		obs_source_release(so);
		return;
	}
	if (strcmp(cmd, "vc_new") == 0) { /* fuente nueva: tipo y nombre */
		char *sn = vc_next(&s), *kind = vc_next(&s), *nm = vc_next(&s);
		obs_scene_t *sc = sn ? vc_scene(sn) : NULL;
		const char *id = kind ? vc_kind_id(kind) : NULL;
		if (!id && kind && obs_source_get_display_name(kind))
			id = kind; /* cualquier tipo de fuente de OBS por su id */
		if (!sc || !id) {
			vc_msg(false, "tipo de fuente no válido");
			return;
		}
		char name[128];
		vc_unique_name(nm && *nm ? nm : (vc_kind_id(kind) ? kind : obs_source_get_display_name(id)), name, sizeof(name), false);
		obs_source_t *so = obs_source_create(id, name, NULL, NULL);
		if (!so) {
			vc_msg(false, "este OBS no tiene el tipo de fuente «%s»", kind);
			return;
		}
		obs_sceneitem_t *it = obs_scene_add(sc, so);
		if (it)
			vc_layout(it, (strcmp(id, "dshow_input") == 0 || strcmp(id, "av_capture_input") == 0) ? "top3" : "fill");
		vc_overlay_in(sc);
		obs_frontend_open_source_properties(so); /* el creador la configura con la ventana normal de OBS */
		obs_source_release(so);
		vc_msg(true, "fuente «%s» creada en «%s»", name, sn);
		VC.dirty = true;
		return;
	}
	/* --- elementos: vc_item \t escena \t id \t acción \t args… */
	if (strcmp(cmd, "vc_item") == 0) {
		char *sn = vc_next(&s), *id = vc_next(&s), *act = vc_next(&s);
		obs_scene_t *sc = NULL;
		obs_sceneitem_t *it = (sn && id) ? vc_item(sn, id, &sc) : NULL;
		if (!it || !act)
			return;
		obs_source_t *src = obs_sceneitem_get_source(it);
		if (strcmp(act, "visible") == 0) {
			char *v = vc_next(&s);
			obs_sceneitem_set_visible(it, v && atoi(v));
		} else if (strcmp(act, "lock") == 0) {
			char *v = vc_next(&s);
			obs_sceneitem_set_locked(it, v && atoi(v));
		} else if (strcmp(act, "remove") == 0)
			obs_sceneitem_remove(it);
		else if (strcmp(act, "up") == 0)
			obs_sceneitem_set_order(it, OBS_ORDER_MOVE_UP);
		else if (strcmp(act, "down") == 0)
			obs_sceneitem_set_order(it, OBS_ORDER_MOVE_DOWN);
		else if (strcmp(act, "top") == 0)
			obs_sceneitem_set_order(it, OBS_ORDER_MOVE_TOP);
		else if (strcmp(act, "bottom") == 0)
			obs_sceneitem_set_order(it, OBS_ORDER_MOVE_BOTTOM);
		else if (strcmp(act, "layout") == 0) {
			char *how = vc_next(&s);
			if (how && !obs_sceneitem_locked(it))
				vc_layout(it, how);
		} else if (strcmp(act, "rect") == 0) { /* arrastrar/redimensionar en la vista previa del panel */
			char *a = vc_next(&s), *b = vc_next(&s), *c = vc_next(&s), *d = vc_next(&s), *mode = vc_next(&s);
			if (a && b && c && d && !obs_sceneitem_locked(it)) {
				float w = (float)atof(c), h = (float)atof(d);
				if (w >= 8 && h >= 8) {
					enum obs_bounds_type bt = obs_sceneitem_get_bounds_type(it);
					if (mode && strcmp(mode, "fill") == 0)
						bt = OBS_BOUNDS_SCALE_OUTER;
					else if (bt == OBS_BOUNDS_NONE)
						bt = OBS_BOUNDS_SCALE_INNER;
					vc_place(it, (float)atof(a), (float)atof(b), w, h, bt);
				}
			}
		} else if (strcmp(act, "props") == 0)
			obs_frontend_open_source_properties(src);
		else if (strcmp(act, "filters") == 0)
			obs_frontend_open_source_filters(src);
		VC.dirty = true;
		return;
	}
	if (strcmp(cmd, "vc_import") == 0) { /* vc_import \t escena */
		char *sn = vc_next(&s);
		obs_scene_t *sc = sn ? vc_scene(sn) : NULL;
		if (sc) {
			int n = vc_import_into(sc);
			vc_msg(n > 0, n > 0 ? "escena horizontal importada: cámara arriba y contenido abajo (muévelos a tu gusto)"
					    : "la escena horizontal no tiene cámara ni captura que importar");
			VC.dirty = true;
		}
		return;
	}
	if (strcmp(cmd, "vc_overlay") == 0) {
		CA.enum_scenes(VC.canvas, vc_overlay_scene_cb, NULL);
		vc_msg(true, "capa de efectos encima de todas las escenas verticales");
		return;
	}
}

static void vc_command_task(void *p)
{
	vc_command((char *)p);
	bfree(p);
}

void aivc_vcanvas_command(const char *text)
{
	if (text && *text)
		obs_queue_task(OBS_TASK_UI, vc_command_task, bstrdup(text), false);
}

/* ------------------------------------------------------------------ ciclo de vida */
static void vc_frontend_save(obs_data_t *save_data, bool saving, void *p)
{
	(void)save_data;
	(void)p;
	if (saving && VC.canvas)
		vc_save_now();
}

void aivc_vcanvas_event(enum obs_frontend_event e)
{
	switch (e) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
		if (VC.enabled)
			vc_attach();
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
		VC.loading = true;
		if (VC.canvas)
			vc_save_now();
		vc_detach(false); /* el lienzo pertenece a la colección que se va */
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
		VC.loading = false;
		VC.cur[0] = 0;
		if (VC.enabled)
			vc_attach();
		break;
	case OBS_FRONTEND_EVENT_RECORDING_STARTED:
		if (VC.enabled && VC.rec_with_main)
			vc_rec_start();
		break;
	case OBS_FRONTEND_EVENT_RECORDING_STOPPING:
		if (VC.rec_with_main)
			vc_rec_stop();
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STARTED:
		if (VC.enabled && VC.str_with_main)
			vc_str_start();
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STOPPING:
		if (VC.str_with_main)
			vc_str_stop();
		break;
	case OBS_FRONTEND_EVENT_EXIT:
		/* OBS empieza a cerrarse: soltar TODO aquí, antes de que libere sus lienzos y fuentes
		   (si se suelta después, OBS avisa de «Double destroy») */
		if (VC.canvas)
			vc_save_now();
		vc_window_destroy();
		vc_preview_stop();
		vc_outputs_release();
		if (VC.canvas) {
			pthread_mutex_lock(&VC.mx);
			obs_canvas_t *c = VC.canvas;
			VC.canvas = NULL;
			pthread_mutex_unlock(&VC.mx);
			CA.set_channel(c, 0, NULL);
			CA.release(c);
		}
		vc_trans_show(false);
		obs_source_release(VC.trans);
		VC.trans = NULL;
		obs_frontend_remove_save_callback(vc_frontend_save, NULL);
		VC.exited = true;
		break;
	default:
		break;
	}
}

static void vc_save_task(void *p)
{
	(void)p;
	if (VC.dirty && VC.canvas && !VC.loading)
		vc_save_now();
}

void aivc_vcanvas_tick(float seconds)
{
	VC.t_state += seconds;
	VC.t_save += seconds;
	if (VC.pv_on && os_gettime_ns() > VC.pv_until && !VC.pv_stopping) {
		/* nunca desconectar la vista previa desde el hilo de gráficos: se hace en el de la interfaz */
		VC.pv_stopping = true;
		obs_queue_task(OBS_TASK_UI, vc_preview_stop_task, NULL, false);
	}
	if (VC.t_state >= 1.0f) {
		VC.t_state = 0;
		vc_write_state();
		if (VC.win && VC.win_open)
			obs_queue_task(OBS_TASK_UI, vc_win_sync_task, NULL, false);
	}
	if (VC.t_save >= 3.0f) {
		VC.t_save = 0;
		if (VC.dirty)
			obs_queue_task(OBS_TASK_UI, vc_save_task, NULL, false);
	}
}

void aivc_vcanvas_init(void)
{
	pthread_mutex_init(&VC.mx, NULL);
	ca_resolve();
	obs_data_t *d = vc_settings_load();
	obs_data_release(d);
	obs_frontend_add_save_callback(vc_frontend_save, NULL);
	blog(LOG_INFO, "[ai-viral-clips] Lienzo vertical: %s%s", CA.ok ? "disponible" : "no disponible (necesita OBS 31.1+)",
	     VC.enabled ? ", activado" : "");
}

void aivc_vcanvas_unload(void)
{
	if (!VC.exited) { /* descarga sin pasar por el cierre normal de OBS */
		obs_frontend_remove_save_callback(vc_frontend_save, NULL);
		vc_preview_stop();
		vc_window_destroy();
		vc_outputs_release();
		if (VC.canvas) {
			CA.release(VC.canvas);
			VC.canvas = NULL;
		}
		vc_trans_show(false);
		obs_source_release(VC.trans);
		VC.trans = NULL;
	}
	pthread_mutex_destroy(&VC.mx);
}
