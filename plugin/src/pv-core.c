/* SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
 *
 * PRO Vertical · motor. Un segundo lienzo de OBS 32 (API de lienzos de libobs) que se compone y se dibuja a la vez
 * que el principal, con escenas propias, transición propia y las mismas fuentes que el lienzo horizontal.
 *
 * Orden de arranque tomado como referencia de Aitum Vertical Canvas 1.6.9 (GPL-2.0, https://github.com/Aitum/obs-vertical-canvas,
 * vertical-canvas.cpp: StartVideo / SwapTransition), reescrito en C. Ver docs/pro-vertical.md:
 *   1. lienzo existente (restaurado por OBS con la colección) o nuevo con banderas PROGRAM
 *   2. transición en el canal 0 + obs_source_inc_showing/inc_active
 *   3. vídeo del lienzo solo si no lo tiene (OBS lo restaura SIN vídeo)
 *   4. solo con vídeo: escenas, escena actual, reparar fuentes guardadas con tamaño 0
 * Cierre ordenado en OBS_FRONTEND_EVENT_EXIT (evita «Double destroy»).
 */
#include "pv-core.h"
#include "pv-outputs.h"
#include <obs-module.h>
#include <util/platform.h>
#include <util/dstr.h>
#include <graphics/vec2.h>
#include <math.h>
#include <string.h>

bool aivc_ring_pause(void); /* aivc-plugin.c: el búfer de clips es una salida activa */
void aivc_ring_resume(void);

#define LOGP(level, fmt, ...) blog(level, "[ai-viral-clips] PRO Vertical: " fmt, ##__VA_ARGS__)

static struct {
	obs_canvas_t *canvas; /* referencia propia */
	obs_source_t *trans;  /* transición privada en el canal 0 */
	bool shown;           /* inc_showing/inc_active hechos sobre trans */
	bool enabled;
	bool exited;
	uint32_t w, h;
	char cur[256];
	char trans_id[64];
	int trans_ms;
	uint64_t rev;
	char status[256];
	obs_data_t *per_collection; /* escena actual por colección */
	obs_data_t *links;          /* escena principal -> escena vertical (por colección) */
	bool follow_names;          /* si no hay enlace, seguir a la escena vertical con el mismo nombre */
} PV;

/* ------------------------------------------------------------------ ajustes */

static char *pv_settings_path(void)
{
	return obs_module_config_path("pro-vertical.json");
}

static void pv_settings_load(void)
{
	PV.enabled = false;
	PV.w = 1080;
	PV.h = 1920;
	PV.trans_ms = 300;
	PV.follow_names = true;
	snprintf(PV.trans_id, sizeof(PV.trans_id), "%s", "fade_transition");
	char *p = pv_settings_path();
	obs_data_t *d = p ? obs_data_create_from_json_file_safe(p, "bak") : NULL;
	bfree(p);
	if (!d)
		return;
	PV.enabled = obs_data_get_bool(d, "enabled");
	uint32_t w = (uint32_t)obs_data_get_int(d, "width"), h = (uint32_t)obs_data_get_int(d, "height");
	if (w >= 360 && h >= 640 && w <= 4320 && h <= 7680) {
		PV.w = w;
		PV.h = h;
	}
	const char *t = obs_data_get_string(d, "transition");
	if (t && *t)
		snprintf(PV.trans_id, sizeof(PV.trans_id), "%s", t);
	int ms = (int)obs_data_get_int(d, "transition_ms");
	if (ms >= 0 && ms <= 10000 && obs_data_has_user_value(d, "transition_ms"))
		PV.trans_ms = ms;
	obs_data_release(PV.per_collection);
	PV.per_collection = obs_data_get_obj(d, "current_scene");
	obs_data_release(PV.links);
	PV.links = obs_data_get_obj(d, "links");
	PV.follow_names = !obs_data_has_user_value(d, "follow_names") || obs_data_get_bool(d, "follow_names");
	obs_data_release(d);
}

static void pv_settings_save(void)
{
	char *p = pv_settings_path();
	if (!p)
		return;
	char *dir = obs_module_config_path("");
	if (dir) {
		os_mkdirs(dir);
		bfree(dir);
	}
	obs_data_t *d = obs_data_create();
	obs_data_set_bool(d, "enabled", PV.enabled);
	obs_data_set_int(d, "width", PV.w);
	obs_data_set_int(d, "height", PV.h);
	obs_data_set_string(d, "transition", PV.trans_id);
	obs_data_set_int(d, "transition_ms", PV.trans_ms);
	if (!PV.per_collection)
		PV.per_collection = obs_data_create();
	if (PV.canvas && PV.cur[0]) {
		char *coll = obs_frontend_get_current_scene_collection();
		if (coll) {
			obs_data_set_string(PV.per_collection, coll, PV.cur);
			bfree(coll);
		}
	}
	obs_data_set_obj(d, "current_scene", PV.per_collection);
	if (!PV.links)
		PV.links = obs_data_create();
	obs_data_set_obj(d, "links", PV.links);
	obs_data_set_bool(d, "follow_names", PV.follow_names);
	obs_data_save_json_safe(d, p, "tmp", "bak");
	obs_data_release(d);
	bfree(p);
}

static void pv_status(const char *s)
{
	snprintf(PV.status, sizeof(PV.status), "%s", s);
	PV.rev++;
}

/* ------------------------------------------------------------------ estado público */

bool pv_enabled(void)
{
	return PV.enabled;
}
bool pv_ready(void)
{
	return PV.canvas && obs_canvas_has_video(PV.canvas);
}
const char *pv_status_text(void)
{
	return PV.status;
}
obs_canvas_t *pv_canvas(void)
{
	return PV.canvas;
}
void pv_canvas_size(uint32_t *w, uint32_t *h)
{
	struct obs_video_info ovi;
	if (PV.canvas && obs_canvas_get_video_info(PV.canvas, &ovi) && ovi.base_width) {
		*w = ovi.base_width;
		*h = ovi.base_height;
		return;
	}
	*w = PV.w;
	*h = PV.h;
}
uint64_t pv_revision(void)
{
	return PV.rev;
}
void pv_touch(void)
{
	PV.rev++;
}
obs_source_t *pv_transition(void)
{
	return PV.trans;
}
const char *pv_transition_id(void)
{
	return PV.trans_id;
}
int pv_transition_ms(void)
{
	return PV.trans_ms;
}
const char *pv_current_scene(void)
{
	return PV.cur;
}

/* ------------------------------------------------------------------ escenas */

void pv_enum_scenes(pv_scene_enum_cb cb, void *param)
{
	if (PV.canvas)
		obs_canvas_enum_scenes(PV.canvas, cb, param);
}

struct pv_find {
	const char *name;
	obs_source_t *found;
	int count;
	obs_source_t *first;
};
static bool pv_find_cb(void *p, obs_source_t *src)
{
	struct pv_find *f = p;
	f->count++;
	if (!f->first)
		f->first = src;
	if (f->name && !f->found && strcmp(obs_source_get_name(src), f->name) == 0)
		f->found = src;
	return true;
}

obs_source_t *pv_scene_source(const char *name)
{
	struct pv_find f = {name, NULL, 0, NULL};
	pv_enum_scenes(pv_find_cb, &f);
	return f.found;
}

static void pv_trans_show(bool on)
{
	if (!PV.trans || PV.shown == on)
		return;
	if (on) {
		obs_source_inc_showing(PV.trans);
		obs_source_inc_active(PV.trans);
	} else {
		obs_source_dec_showing(PV.trans);
		obs_source_dec_active(PV.trans);
	}
	PV.shown = on;
}

bool pv_switch_scene(const char *name, bool animate)
{
	obs_source_t *s = name ? pv_scene_source(name) : NULL;
	if (!s || !PV.trans)
		return false;
	if (animate && PV.trans_ms > 0 && strcmp(PV.trans_id, "cut_transition") != 0)
		obs_transition_start(PV.trans, OBS_TRANSITION_MODE_AUTO, (uint32_t)PV.trans_ms, s);
	else
		obs_transition_set(PV.trans, s);
	snprintf(PV.cur, sizeof(PV.cur), "%s", name);
	PV.rev++;
	pv_settings_save();
	return true;
}

static void pv_unique_scene_name(const char *base, char *out, size_t sz)
{
	snprintf(out, sz, "%s", base && *base ? base : "Vertical");
	for (int i = 2; pv_scene_source(out) && i < 1000; i++)
		snprintf(out, sz, "%s %d", base && *base ? base : "Vertical", i);
}

bool pv_add_scene(const char *name)
{
	if (!pv_ready())
		return false;
	char n[256];
	pv_unique_scene_name(name, n, sizeof(n));
	obs_scene_t *sc = obs_canvas_scene_create(PV.canvas, n);
	if (!sc)
		return false;
	obs_scene_release(sc); /* el lienzo (SCENE_REF) conserva la suya */
	LOGP(LOG_INFO, "escena «%s» creada", n);
	return pv_switch_scene(n, false);
}

struct pv_other {
	obs_source_t *skip, *pick;
};
static bool pv_other_cb(void *p, obs_source_t *src)
{
	struct pv_other *o = p;
	if (src != o->skip) {
		o->pick = src;
		return false;
	}
	return true;
}

bool pv_remove_scene(const char *name)
{
	struct pv_find f = {name, NULL, 0, NULL};
	pv_enum_scenes(pv_find_cb, &f);
	if (!f.found || f.count < 2)
		return false; /* siempre queda al menos una escena */
	if (strcmp(PV.cur, name) == 0) {
		struct pv_other o = {f.found, NULL};
		pv_enum_scenes(pv_other_cb, &o);
		if (!o.pick)
			return false;
		char alt[256];
		snprintf(alt, sizeof(alt), "%s", obs_source_get_name(o.pick));
		pv_switch_scene(alt, false);
	}
	obs_scene_t *sc = obs_scene_from_source(f.found);
	if (!sc)
		return false;
	LOGP(LOG_INFO, "escena «%s» eliminada", name);
	obs_source_remove(f.found); /* como el botón «quitar escena» de OBS: avisa a quien la use */
	obs_canvas_scene_remove(sc);
	PV.rev++;
	return true;
}

bool pv_rename_scene(const char *from, const char *to)
{
	obs_source_t *s = pv_scene_source(from);
	if (!s || !to || !*to || pv_scene_source(to))
		return false;
	obs_source_set_name(s, to);
	if (strcmp(PV.cur, from) == 0)
		snprintf(PV.cur, sizeof(PV.cur), "%s", to);
	PV.rev++;
	pv_settings_save();
	return true;
}

/* ------------------------------------------------------------------ colocación */

static void pv_place(obs_sceneitem_t *it, float x, float y, float w, float h, enum obs_bounds_type bt)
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
	obs_sceneitem_set_bounds_crop(it, bt == OBS_BOUNDS_SCALE_OUTER); /* «llenar» recorta lo que sobra */
	obs_sceneitem_defer_update_end(it);
}

void pv_layout(obs_sceneitem_t *it, const char *how)
{
	if (!it || !how || !pv_ready())
		return; /* sin vídeo el lienzo mide 0 y OBS guardaría la fuente con tamaño 0 */
	uint32_t uw, uh;
	pv_canvas_size(&uw, &uh);
	float W = (float)uw, H = (float)uh;
	float m = W * 0.04f, pw = W * 0.42f, ph = pw * 9.0f / 16.0f;
	if (strcmp(how, "fill") == 0)
		pv_place(it, 0, 0, W, H, OBS_BOUNDS_SCALE_OUTER);
	else if (strcmp(how, "fit") == 0)
		pv_place(it, 0, 0, W, H, OBS_BOUNDS_SCALE_INNER);
	else if (strcmp(how, "top") == 0)
		pv_place(it, 0, 0, W, H / 2, OBS_BOUNDS_SCALE_OUTER);
	else if (strcmp(how, "bottom") == 0)
		pv_place(it, 0, H / 2, W, H / 2, OBS_BOUNDS_SCALE_OUTER);
	else if (strcmp(how, "top3") == 0)
		pv_place(it, 0, 0, W, H / 3, OBS_BOUNDS_SCALE_OUTER);
	else if (strcmp(how, "bottom23") == 0)
		pv_place(it, 0, H / 3, W, H * 2 / 3, OBS_BOUNDS_SCALE_OUTER);
	else if (strcmp(how, "center") == 0)
		pv_place(it, 0, (H - W * 9.0f / 16.0f) / 2, W, W * 9.0f / 16.0f, OBS_BOUNDS_SCALE_INNER);
	else if (strcmp(how, "pip_tl") == 0)
		pv_place(it, m, m, pw, ph, OBS_BOUNDS_SCALE_INNER);
	else if (strcmp(how, "pip_tr") == 0)
		pv_place(it, W - m - pw, m, pw, ph, OBS_BOUNDS_SCALE_INNER);
	else if (strcmp(how, "pip_bl") == 0)
		pv_place(it, m, H - m - ph, pw, ph, OBS_BOUNDS_SCALE_INNER);
	else if (strcmp(how, "pip_br") == 0)
		pv_place(it, W - m - pw, H - m - ph, pw, ph, OBS_BOUNDS_SCALE_INNER);
	else if (strcmp(how, "reset") == 0) {
		struct vec2 one = {1, 1}, zero = {0, 0};
		obs_sceneitem_defer_update_begin(it);
		obs_sceneitem_set_bounds_type(it, OBS_BOUNDS_NONE);
		obs_sceneitem_set_scale(it, &one);
		obs_sceneitem_set_pos(it, &zero);
		obs_sceneitem_set_rot(it, 0);
		obs_sceneitem_defer_update_end(it);
	}
	PV.rev++;
}

obs_sceneitem_t *pv_add_source(const char *scene, obs_source_t *src, const char *layout)
{
	if (!pv_ready() || !src)
		return NULL;
	obs_source_t *ss = pv_scene_source(scene && *scene ? scene : PV.cur);
	obs_scene_t *sc = ss ? obs_scene_from_source(ss) : NULL;
	if (!sc)
		return NULL;
	obs_sceneitem_t *it = obs_scene_add(sc, src); /* la MISMA fuente: no se abre otra captura */
	if (it && layout)
		pv_layout(it, layout);
	PV.rev++;
	return it;
}

/* fuentes guardadas con tamaño 0 (añadidas cuando el lienzo no tenía vídeo, posiciones relativas de OBS 31+) */
static bool pv_bad(float v)
{
	return isnan(v) || isinf(v) || fabsf(v) < 1.0f;
}
static bool pv_repair_item_cb(obs_scene_t *scene, obs_sceneitem_t *it, void *p)
{
	(void)scene;
	int *n = p;
	struct vec2 pos, sc, b;
	obs_sceneitem_get_pos(it, &pos);
	obs_sceneitem_get_scale(it, &sc);
	obs_sceneitem_get_bounds(it, &b);
	bool bounded = obs_sceneitem_get_bounds_type(it) != OBS_BOUNDS_NONE;
	bool broken = isnan(pos.x) || isnan(pos.y) || isinf(pos.x) || isinf(pos.y) ||
		      (bounded ? (pv_bad(b.x) || pv_bad(b.y))
			       : (isnan(sc.x) || isnan(sc.y) || fabsf(sc.x) < 1e-4f || fabsf(sc.y) < 1e-4f));
	if (broken) {
		pv_layout(it, "fit");
		(*n)++;
	}
	return true;
}
static bool pv_repair_scene_cb(void *p, obs_source_t *src)
{
	obs_scene_t *sc = obs_scene_from_source(src);
	if (sc)
		obs_scene_enum_items(sc, pv_repair_item_cb, p);
	return true;
}

/* ------------------------------------------------------------------ transición */

static obs_source_t *pv_make_transition(const char *id)
{
	obs_source_t *t = obs_source_create_private(id, "PRO Vertical · transición", NULL);
	if (!t)
		return NULL;
	uint32_t w, h;
	pv_canvas_size(&w, &h);
	obs_transition_set_size(t, w, h);
	return t;
}

/* Cambio de transición sin cortar la imagen: adaptado de CanvasDock::SwapTransition de Aitum Vertical Canvas
 * (GPL-2.0, Copyright Aitum), reescrito en C para PRO Vertical el 2026-12-12. */
static void pv_swap_transition(obs_source_t *nt)
{
	obs_source_t *old = PV.trans;
	if (!old) {
		PV.trans = nt;
		if (PV.canvas)
			obs_canvas_set_channel(PV.canvas, 0, nt);
		PV.shown = false;
		pv_trans_show(true);
		return;
	}
	obs_source_inc_showing(nt);
	obs_source_inc_active(nt);
	obs_transition_swap_begin(nt, old);
	if (PV.canvas)
		obs_canvas_set_channel(PV.canvas, 0, nt);
	obs_transition_swap_end(nt, old);
	if (PV.shown) {
		obs_source_dec_showing(old);
		obs_source_dec_active(old);
	}
	obs_source_release(old);
	PV.trans = nt;
	PV.shown = true;
}

bool pv_set_transition(const char *id, int ms)
{
	if (ms >= 0 && ms <= 10000)
		PV.trans_ms = ms;
	if (id && *id && strcmp(id, PV.trans_id) != 0) {
		if (PV.canvas) {
			obs_source_t *nt = pv_make_transition(id);
			if (!nt)
				return false;
			obs_source_t *cur = obs_transition_get_active_source(PV.trans);
			pv_swap_transition(nt);
			if (cur) { /* la nueva empieza mostrando la escena actual */
				obs_transition_set(PV.trans, cur);
				obs_source_release(cur);
			}
		}
		snprintf(PV.trans_id, sizeof(PV.trans_id), "%s", id);
	}
	PV.rev++;
	pv_settings_save();
	return true;
}


/* ------------------------------------------------------------------ escenas enlazadas (Director en Vivo, JARVIS) */

static obs_data_t *pv_links_coll(bool create)
{
	char *coll = obs_frontend_get_current_scene_collection();
	if (!coll)
		return NULL;
	if (!PV.links)
		PV.links = obs_data_create();
	obs_data_t *c = obs_data_get_obj(PV.links, coll);
	if (!c && create) {
		c = obs_data_create();
		obs_data_set_obj(PV.links, coll, c);
	}
	bfree(coll);
	return c; /* el que llama la libera */
}

const char *pv_link_get(const char *main_scene)
{
	static char out[256];
	out[0] = 0;
	obs_data_t *c = main_scene ? pv_links_coll(false) : NULL;
	if (c) {
		snprintf(out, sizeof(out), "%s", obs_data_get_string(c, main_scene));
		obs_data_release(c);
	}
	return out;
}

void pv_link_set(const char *main_scene, const char *vertical_scene)
{
	obs_data_t *c = main_scene ? pv_links_coll(true) : NULL;
	if (!c)
		return;
	if (vertical_scene && *vertical_scene)
		obs_data_set_string(c, main_scene, vertical_scene);
	else
		obs_data_erase(c, main_scene);
	obs_data_release(c);
	PV.rev++;
	pv_settings_save();
}

bool pv_follow_names(void)
{
	return PV.follow_names;
}
void pv_set_follow_names(bool on)
{
	PV.follow_names = on;
	PV.rev++;
	pv_settings_save();
}

/* la escena principal cambió (a mano, por el Director en Vivo o por JARVIS): el vertical la sigue si está enlazada */
static void pv_follow_main(void)
{
	if (!pv_ready())
		return;
	obs_source_t *m = obs_frontend_get_current_scene();
	if (!m)
		return;
	char name[256];
	snprintf(name, sizeof(name), "%s", obs_source_get_name(m));
	obs_source_release(m);
	const char *target = pv_link_get(name);
	char t[256];
	snprintf(t, sizeof(t), "%s", target);
	if (!t[0] && PV.follow_names && pv_scene_source(name))
		snprintf(t, sizeof(t), "%s", name);
	if (t[0] && strcmp(t, PV.cur) != 0 && pv_scene_source(t)) {
		LOGP(LOG_INFO, "escena principal «%s» → vertical «%s»", name, t);
		pv_switch_scene(t, true);
	}
}

/* ------------------------------------------------------------------ conectar / soltar */

static bool pv_video_on(void)
{
	if (obs_canvas_has_video(PV.canvas))
		return true;
	struct obs_video_info ovi;
	if (!obs_get_video_info(&ovi))
		return false;
	ovi.base_width = ovi.output_width = PV.w;
	ovi.base_height = ovi.output_height = PV.h;
	bool ok = obs_canvas_reset_video(PV.canvas, &ovi);
	if (!ok && obs_video_active()) {
		/* OBS no enciende el vídeo de un lienzo con salidas activas: el búfer de clips lo es; se pausa un instante */
		bool paused = aivc_ring_pause();
		ok = !obs_video_active() && obs_canvas_reset_video(PV.canvas, &ovi);
		if (paused)
			aivc_ring_resume();
	}
	LOGP(ok ? LOG_INFO : LOG_WARNING, "vídeo %ux%u %s", PV.w, PV.h,
	     ok ? "encendido" : "pendiente (hay una grabación o transmisión en marcha; se reintenta al pararla)");
	return ok;
}

static obs_canvas_t *pv_find_canvas(void)
{
	obs_canvas_t *found = NULL;
	struct obs_frontend_canvas_list cl = {0};
	obs_frontend_get_canvases(&cl);
	for (size_t i = 0; i < cl.canvases.num; i++) {
		obs_canvas_t *c = cl.canvases.array[i];
		if (!found && c && strcmp(obs_canvas_get_name(c), PV_CANVAS_NAME) == 0 && !obs_canvas_removed(c))
			found = obs_canvas_get_ref(c);
	}
	obs_frontend_canvas_list_free(&cl);
	return found;
}

static void pv_finish_attach(void)
{
	/* escenas: solo con vídeo encendido (si no, OBS guardaría las fuentes con tamaño 0) */
	struct pv_find f = {NULL, NULL, 0, NULL};
	pv_enum_scenes(pv_find_cb, &f);
	if (f.count == 0) {
		obs_scene_t *sc = obs_canvas_scene_create(PV.canvas, "Vertical 1");
		if (sc)
			obs_scene_release(sc);
	}
	const char *want = NULL;
	char *coll = obs_frontend_get_current_scene_collection();
	if (coll && PV.per_collection)
		want = obs_data_get_string(PV.per_collection, coll);
	bfree(coll);
	if (!want || !*want || !pv_scene_source(want)) {
		struct pv_find g = {NULL, NULL, 0, NULL};
		pv_enum_scenes(pv_find_cb, &g);
		want = g.first ? obs_source_get_name(g.first) : NULL;
	}
	if (want) {
		char w[256];
		snprintf(w, sizeof(w), "%s", want);
		pv_switch_scene(w, false);
	}
	int n = 0;
	pv_enum_scenes(pv_repair_scene_cb, &n);
	if (n)
		LOGP(LOG_INFO, "%d fuente(s) con tamaño 0 recolocada(s)", n);
	uint32_t w, h;
	pv_canvas_size(&w, &h);
	LOGP(LOG_INFO, "lienzo listo %ux%u, escena «%s», transición %s %d ms", w, h, PV.cur, PV.trans_id, PV.trans_ms);
	pv_status("Activo");
}

static void pv_attach(void)
{
	if (!PV.enabled || PV.exited)
		return;
	if (!PV.canvas) {
		obs_canvas_t *c = pv_find_canvas();
		bool created = false;
		if (!c) {
			c = obs_frontend_add_canvas(PV_CANVAS_NAME, NULL, PROGRAM);
			created = c != NULL;
		}
		if (!c) {
			LOGP(LOG_WARNING, "OBS no creó el lienzo");
			pv_status("OBS no pudo crear el lienzo vertical");
			return;
		}
		PV.canvas = c;
		LOGP(LOG_INFO, "lienzo «%s» %s", PV_CANVAS_NAME, created ? "creado" : "encontrado en la colección");
		/* 1) transición en el canal 0 y visible/activa (antes que el vídeo, como Aitum) */
		if (!PV.trans) {
			obs_source_t *t = pv_make_transition(PV.trans_id);
			if (!t) {
				snprintf(PV.trans_id, sizeof(PV.trans_id), "%s", "fade_transition");
				t = pv_make_transition(PV.trans_id);
			}
			PV.trans = t;
			PV.shown = false;
		}
		obs_canvas_set_channel(PV.canvas, 0, PV.trans);
		pv_trans_show(true);
	}
	/* 2) vídeo; 3) escenas */
	if (!pv_video_on()) {
		pv_status("Esperando: detén la grabación o la transmisión para encender el lienzo vertical");
		return;
	}
	pv_finish_attach();
}

static void pv_detach_ex(bool removing_for_exit);
static void pv_detach(void)
{
	pv_detach_ex(false);
}

/* Al salir de OBS, como Aitum (CanvasDock::~CanvasDock): parar salidas, vaciar el canal, retirar el lienzo del render
 * con obs_canvas_remove y soltarlo. Si solo se suelta, OBS lo destruye más tarde mientras su hilo de gráficos todavía
 * convierte su vídeo (fallo visto el 2026-12-12 17:37 en render_convert_plane). OBS ya guardó la colección antes. */
static void pv_detach_ex(bool removing_for_exit)
{
	if (!PV.canvas && !PV.trans)
		return;
	pv_outputs_shutdown(); /* los codificadores usan el vídeo del lienzo: primero ellos */
	/* La vista previa dibuja el lienzo desde el hilo de gráficos leyendo PV.canvas. Se vacía el puntero con el
	 * contexto de gráficos tomado: así ningún dibujo queda a medias con un lienzo que se va a destruir (fallo del
	 * 2026-12-12 18:11 en render_convert_plane durante ClearSceneData, con la v3). */
	obs_canvas_t *c = PV.canvas;
	obs_enter_graphics();
	PV.canvas = NULL;
	obs_leave_graphics();
	if (c)
		obs_canvas_set_channel(c, 0, NULL);
	pv_trans_show(false);
	obs_source_release(PV.trans);
	PV.trans = NULL;
	if (removing_for_exit && c)
		obs_canvas_remove(c);
	obs_canvas_release(c);
	PV.cur[0] = 0;
	pv_status(PV.enabled ? "Desconectado" : "Desactivado");
	LOGP(LOG_INFO, "lienzo soltado");
}

void pv_set_enabled(bool on)
{
	if (PV.exited)
		return;
	PV.enabled = on;
	pv_settings_save();
	if (on)
		pv_attach();
	else
		pv_detach(); /* el lienzo y sus escenas siguen guardados en la colección, sin usarse */
	PV.rev++;
}

/* ------------------------------------------------------------------ ciclo de vida */

void pv_core_init(void)
{
	memset(&PV, 0, sizeof(PV));
	pv_settings_load();
	pv_outputs_init();
	pv_status(PV.enabled ? "Cargando…" : "Desactivado");
	LOGP(LOG_INFO, "módulo cargado (%s)", PV.enabled ? "activado" : "desactivado");
}

void pv_core_event(enum obs_frontend_event event)
{
	pv_outputs_event(event);
	switch (event) {
	case OBS_FRONTEND_EVENT_SCENE_CHANGED:
		pv_follow_main();
		break;
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
		pv_attach();
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
		pv_detach();
		break;
	case OBS_FRONTEND_EVENT_RECORDING_STOPPED:
	case OBS_FRONTEND_EVENT_STREAMING_STOPPED:
	case OBS_FRONTEND_EVENT_REPLAY_BUFFER_STOPPED:
	case OBS_FRONTEND_EVENT_VIRTUALCAM_STOPPED:
		if (PV.enabled && PV.canvas && !obs_canvas_has_video(PV.canvas))
			pv_attach(); /* el vídeo quedó pendiente porque había salidas activas */
		break;
	case OBS_FRONTEND_EVENT_CANVAS_REMOVED:
		/* OBS retira sus lienzos (ClearCanvases) antes de CLEANUP: soltamos el nuestro en ese mismo momento */
		if (PV.canvas && obs_canvas_removed(PV.canvas))
			pv_detach();
		break;
	case OBS_FRONTEND_EVENT_SCRIPTING_SHUTDOWN:
		/* inicio del cierre de OBS: retirar y soltar el lienzo vertical mientras todas las fuentes siguen vivas,
		 * antes de ClearSceneData (donde ocurrían los fallos de render_convert_plane) */
		pv_detach_ex(true);
		PV.exited = true;
		break;
	case OBS_FRONTEND_EVENT_EXIT:
		pv_detach_ex(true);
		PV.exited = true;
		break;
	default:
		break;
	}
}

void pv_core_unload(void)
{
	if (!PV.exited)
		pv_detach();
	obs_data_release(PV.per_collection);
	PV.per_collection = NULL;
	obs_data_release(PV.links);
	PV.links = NULL;
}
