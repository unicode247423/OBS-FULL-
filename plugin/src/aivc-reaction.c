/* SPDX-License-Identifier: GPL-2.0-or-later — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
/*
 * PRO para OBS Studio — AI Reaction Studio dentro del plugin de OBS (GPL-2.0-or-later)
 *
 * El plugin solo hace lo ligero: pasar fotogramas reducidos de la cámara (y del contenido) al motor de visión
 * externo (aivc-vision.exe), leer sus gestos y aplicarlos a la cámara de la escena con movimientos suaves.
 * Toda la IA pesada corre fuera de OBS. Nada se procesa si los gestos y el director están apagados.
 *
 *  - Filtro «PRO para OBS Studio — Visión»: en la cámara (y opcionalmente en la captura del contenido).
 *  - Gestos → acciones configurables (reaction_studio.json), con activación previa, confirmación para
 *    acciones importantes, zonas muertas y esperas contra repeticiones.
 *  - Agarrar la cámara con un pellizco y moverla; separar/juntar dedos o dos manos para el tamaño.
 *  - Diseños guardados (esquina, tamaño, forma, transparencia, pantalla dividida).
 *  - Director: agranda la cámara en las reacciones, la reduce cuando importa el contenido y elige la esquina
 *    que menos tapa (rostros, texto y detalle del contenido), sin cambios bruscos.
 */
#include "compat/mingw-msvc-intrin.h"
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <graphics/matrix4.h>
#include <util/dstr.h>
#include <util/platform.h>
#include <util/threading.h>
#include <util/config-file.h>
#include <math.h>
#include <stdarg.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#endif
#include "aivc-capture.h"
#include "../audio/aas-obs.h" /* AI Audio Studio: acciones de audio de JARVIS */
#include "../ui/obs-ctl.h"     /* JARVIS: control total de OBS */
#include "../../shared/protocol/aivc_vision.h"

#define blog_r(level, fmt, ...) blog(level, "[ai-viral-clips] " fmt, ##__VA_ARGS__)

/* ------------------------------------------------------------------ */
/* Estado                                                              */
/* ------------------------------------------------------------------ */
struct rectf {
	float x, y, w, h; /* píxeles del lienzo */
};

#define MAX_LAYOUTS 16
struct layout {
	char name[64];
	float x, y, w;    /* normalizados al lienzo; x,y = esquina superior izquierda */
	char shape[16];   /* none, circle, rounded, square */
	float opacity;    /* 0..1 */
	int border;
	bool split;       /* pantalla dividida: también coloca el contenido */
	float cx, cy, cw, ch;
};

#define MAX_MAP 40
struct mapping {
	char key[32];
	char action[48];
};

static struct {
	bool ready;
	pthread_mutex_t mx;
#ifdef _WIN32
	HANDLE hframe, hstate, hctrl, hlive, vproc, vjob;
#endif
	aivc_frame_shm *fr;
	aivc_state_shm *st;
	aivc_control_shm *ctl;
	aivc_live_shm *live;
	uint64_t vstarted_ns, last_restart_ns, state_try_ns;
	int restarts;
	/* configuración */
	bool gestures_on, director_on, calibration, require_activation, cam_visible_cache;
	int invert_x;
	float gain, arm_seconds, small_w, large_w, margin;
	char gpu[16];
	char cam_source[128], content_source[128];
	struct mapping map[MAX_MAP];
	int nmap;
	char confirm_list[8][48];
	int nconfirm;
	char seq_actions[8][48];
	int nseq;
	struct layout layouts[MAX_LAYOUTS];
	int nlayouts, layout_idx;
	time_t cfg_mtime;
	float cfg_check;
	/* tiempo real */
	uint32_t last_event, last_cmd;
	bool armed;
	uint64_t armed_until;
	bool have_rect, animating;
	struct rectf cur, tgt, last_set;
	float tau;
	bool dragging;
	struct rectf grab;
	float grab_x, grab_y;
	bool two_resizing;
	struct rectf two_base;
	uint64_t manual_until;
	char pending[48];
	uint64_t pending_until;
	char last_action[128];
	uint64_t last_action_ns;
	char layout_name[64];
	/* contenido (pantalla dividida) */
	bool content_split;
	struct obs_transform_info content_saved;
	char content_saved_name[128];
	/* director */
	int dir_mode; /* 0 pequeño, 1 grande, 2 hablando */
	uint64_t dir_since;
	int dir_corner;
	float busy_s[4];
	bool busy_init;
	float react_acc, speak_acc;
	char dir_reason[128];
	float dir_t, live_t;
	/* filtros de alimentación */
	obs_weak_source_t *feed_cam, *feed_content;
} R;

static uint64_t now_ns(void)
{
	return os_gettime_ns();
}

static void note_action(const char *fmt, const char *a);
static void canvas_size(float *w, float *h);
#include "aivc-moments.inc.c"
static void voice_exit(void);
static bool live_run_action(uint32_t id, const char *a, float lat);
#include "aivc-jarvis.inc.c"
#include "aivc-voice.inc.c"
static obs_sceneitem_t *scene_item(const char *name);
static struct rectf item_rect(obs_sceneitem_t *it);
static void set_item_rect(obs_sceneitem_t *it, struct rectf r);
static bool find_capture_device(void *param, obs_source_t *src);
static void cam_name(char *out, size_t n);
#include "aivc-live.inc.c"

/* ------------------------------------------------------------------ */
/* Memoria compartida                                                   */
/* ------------------------------------------------------------------ */
#ifdef _WIN32
static void *shm_create(const wchar_t *name, size_t sz, HANDLE *h)
{
	*h = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, (DWORD)sz, name);
	if (!*h)
		return NULL;
	return MapViewOfFile(*h, FILE_MAP_ALL_ACCESS, 0, 0, sz);
}
static void *shm_open_existing(const wchar_t *name, size_t sz, HANDLE *h)
{
	*h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
	if (!*h)
		return NULL;
	void *p = MapViewOfFile(*h, FILE_MAP_ALL_ACCESS, 0, 0, sz);
	if (!p) {
		CloseHandle(*h);
		*h = NULL;
	}
	return p;
}
#endif

static bool shm_init(void)
{
#ifdef _WIN32
	if (R.fr)
		return true;
	R.fr = shm_create(AIVC_SHM_FRAME, sizeof(aivc_frame_shm), &R.hframe);
	R.ctl = shm_create(AIVC_SHM_CONTROL, sizeof(aivc_control_shm), &R.hctrl);
	R.live = shm_create(AIVC_SHM_LIVE, sizeof(aivc_live_shm), &R.hlive);
	if (!R.fr || !R.ctl || !R.live) {
		blog_r(LOG_WARNING, "Reaction Studio: no se pudo crear la memoria compartida");
		return false;
	}
	R.fr->magic = AIVC_VISION_MAGIC;
	R.fr->version = 1;
	R.fr->plugin_pid = GetCurrentProcessId();
	R.fr->want = 0;
	R.ctl->magic = AIVC_VISION_MAGIC;
	R.last_cmd = R.ctl->head; /* ignorar órdenes viejas */
	R.live->magic = AIVC_VISION_MAGIC;
	R.live->plugin_pid = GetCurrentProcessId();
	return true;
#else
	return false;
#endif
}

/* ------------------------------------------------------------------ */
/* Configuración (reaction_studio.json, compartido con el panel)        */
/* ------------------------------------------------------------------ */
static const char *DEFAULT_MAP[][2] = {
	{"open_palm", "activate"},   {"fist", "cancel"},	   {"thumbs_up", "confirm"},	{"thumbs_down", "cancel"},
	{"point", "none"},	   {"two", "next_layout"},	   {"three", "save_clip"},	{"four", "toggle_director"},
	{"pinch", "move_cam"},	   {"spread", "none"},	   {"squeeze", "none"},	{"swipe_left", "cam_left"},
	{"swipe_right", "cam_right"}, {"swipe_up", "cam_up"},	   {"swipe_down", "cam_down"},	{"two_hands", "resize_two_hands"},
};

static void layouts_default(void)
{
	R.nlayouts = 0;
	struct layout L[] = {
		{"PiP abajo derecha", 0.74f, 0.69f, 0.23f, "rounded", 1.0f, 6, false, 0, 0, 0, 0},
		{"Cámara redonda", 0.78f, 0.62f, 0.19f, "circle", 1.0f, 8, false, 0, 0, 0, 0},
		{"PiP arriba izquierda", 0.03f, 0.04f, 0.23f, "rounded", 1.0f, 6, false, 0, 0, 0, 0},
		{"Cámara destacada", 0.58f, 0.40f, 0.39f, "rounded", 1.0f, 6, false, 0, 0, 0, 0},
		{"Pantalla dividida", 0.5f, 0.0f, 0.5f, "none", 1.0f, 0, true, 0.0f, 0.0f, 0.5f, 1.0f},
	};
	for (size_t i = 0; i < sizeof(L) / sizeof(L[0]); i++)
		R.layouts[R.nlayouts++] = L[i];
}

static void config_defaults(void)
{
	R.gestures_on = false;
	R.director_on = false;
	R.require_activation = true;
	R.invert_x = 1;
	R.gain = 1.8f;
	R.arm_seconds = 12.0f;
	R.small_w = 0.22f;
	R.large_w = 0.34f;
	R.margin = 0.025f;
	strcpy(R.gpu, "cpu");
	R.cam_source[0] = R.content_source[0] = 0;
	R.nmap = 0;
	for (size_t i = 0; i < sizeof(DEFAULT_MAP) / sizeof(DEFAULT_MAP[0]); i++) {
		snprintf(R.map[R.nmap].key, sizeof(R.map[0].key), "%s", DEFAULT_MAP[i][0]);
		snprintf(R.map[R.nmap].action, sizeof(R.map[0].action), "%s", DEFAULT_MAP[i][1]);
		R.nmap++;
	}
	R.nconfirm = 0;
	strcpy(R.confirm_list[R.nconfirm++], "toggle_cam");
	strcpy(R.confirm_list[R.nconfirm++], "toggle_recording");
	strcpy(R.confirm_list[R.nconfirm++], "next_scene");
	strcpy(R.confirm_list[R.nconfirm++], "prev_scene");
	R.nseq = 0;
	layouts_default();
	vmd_config_defaults();
	jv_config_defaults();
}

static char *config_path(void)
{
	return aivc_shared_path("reaction_studio.json");
}

static void config_load(void)
{
	config_defaults();
	char *p = config_path();
	obs_data_t *d = p && os_file_exists(p) ? obs_data_create_from_json_file(p) : NULL;
	if (p) {
		struct stat stt;
		if (stat(p, &stt) == 0)
			R.cfg_mtime = stt.st_mtime;
	}
	bfree(p);
	if (!d) {
		obs_data_t *e = obs_data_create(); /* sin archivo todavía: valores por defecto (p. ej. OBS invisible en sus capturas) */
		live_config_load(e);
		obs_data_release(e);
		return;
	}
	R.gestures_on = obs_data_get_bool(d, "gestures_enabled");
	R.director_on = obs_data_get_bool(d, "director_enabled");
	obs_data_set_default_bool(d, "require_activation", true);
	R.require_activation = obs_data_get_bool(d, "require_activation");
	obs_data_set_default_bool(d, "invert_x", true);
	R.invert_x = obs_data_get_bool(d, "invert_x");
	obs_data_set_default_double(d, "gain", 1.8);
	R.gain = (float)obs_data_get_double(d, "gain");
	obs_data_set_default_double(d, "arm_seconds", 12);
	R.arm_seconds = (float)obs_data_get_double(d, "arm_seconds");
	const char *gp = obs_data_get_string(d, "gpu");
	snprintf(R.gpu, sizeof(R.gpu), "%s", *gp ? gp : "cpu");
	snprintf(R.cam_source, sizeof(R.cam_source), "%s", obs_data_get_string(d, "camera_source"));
	snprintf(R.content_source, sizeof(R.content_source), "%s", obs_data_get_string(d, "content_source"));
	obs_data_t *dir = obs_data_get_obj(d, "director");
	if (dir) {
		obs_data_set_default_double(dir, "small", 0.22);
		obs_data_set_default_double(dir, "large", 0.34);
		R.small_w = (float)obs_data_get_double(dir, "small");
		R.large_w = (float)obs_data_get_double(dir, "large");
		obs_data_release(dir);
	}
	/* acciones por gesto */
	obs_data_t *acts = obs_data_get_obj(d, "actions");
	if (acts) {
		for (int i = 0; i < R.nmap; i++) {
			const char *a = obs_data_get_string(acts, R.map[i].key);
			if (a && *a)
				snprintf(R.map[i].action, sizeof(R.map[0].action), "%s", a);
		}
		obs_data_release(acts);
	}
	obs_data_array_t *cf = obs_data_get_array(d, "confirm");
	if (cf) {
		R.nconfirm = 0;
		for (size_t i = 0; i < obs_data_array_count(cf) && R.nconfirm < 8; i++) {
			obs_data_t *it = obs_data_array_item(cf, i);
			snprintf(R.confirm_list[R.nconfirm++], 48, "%s", obs_data_get_string(it, "action"));
			obs_data_release(it);
		}
		obs_data_array_release(cf);
	}
	/* «toggle_recording» siempre pide confirmación, esté o no en la lista */
	obs_data_array_t *sq = obs_data_get_array(d, "sequences");
	if (sq) {
		R.nseq = 0;
		for (size_t i = 0; i < obs_data_array_count(sq) && R.nseq < 8; i++) {
			obs_data_t *it = obs_data_array_item(sq, i);
			snprintf(R.seq_actions[R.nseq++], 48, "%s", obs_data_get_string(it, "action"));
			obs_data_release(it);
		}
		obs_data_array_release(sq);
	}
	obs_data_array_t *ls = obs_data_get_array(d, "layouts");
	if (ls && obs_data_array_count(ls)) {
		R.nlayouts = 0;
		for (size_t i = 0; i < obs_data_array_count(ls) && R.nlayouts < MAX_LAYOUTS; i++) {
			obs_data_t *it = obs_data_array_item(ls, i);
			struct layout *L = &R.layouts[R.nlayouts++];
			memset(L, 0, sizeof(*L));
			snprintf(L->name, sizeof(L->name), "%s", obs_data_get_string(it, "name"));
			obs_data_set_default_double(it, "opacity", 1.0);
			L->x = (float)obs_data_get_double(it, "x");
			L->y = (float)obs_data_get_double(it, "y");
			L->w = (float)obs_data_get_double(it, "w");
			snprintf(L->shape, sizeof(L->shape), "%s", obs_data_get_string(it, "shape"));
			L->opacity = (float)obs_data_get_double(it, "opacity");
			L->border = (int)obs_data_get_int(it, "border");
			L->split = obs_data_get_bool(it, "split");
			L->cx = (float)obs_data_get_double(it, "content_x");
			L->cy = (float)obs_data_get_double(it, "content_y");
			L->cw = (float)obs_data_get_double(it, "content_w");
			L->ch = (float)obs_data_get_double(it, "content_h");
			obs_data_release(it);
		}
	}
	if (ls)
		obs_data_array_release(ls);
	vmd_config_load(d);
	jv_config_load(d);
	voice_config_load(d);
	live_config_load(d); /* Producción en vivo */
	V.mode_moments = J.profile == JV_DIRECTOR; /* perfiles independientes: un gesto va a un solo sistema */
	obs_data_release(d);
}

static const char *action_for(const char *key)
{
	for (int i = 0; i < R.nmap; i++)
		if (strcmp(R.map[i].key, key) == 0)
			return R.map[i].action;
	return "none";
}
static bool needs_confirm(const char *act)
{
	if (strcmp(act, "toggle_recording") == 0)
		return true;
	for (int i = 0; i < R.nconfirm; i++)
		if (strcmp(R.confirm_list[i], act) == 0)
			return true;
	return false;
}

/* ------------------------------------------------------------------ */
/* Escena: la cámara y el contenido                                     */
/* ------------------------------------------------------------------ */
static void canvas_size(float *w, float *h)
{
	struct obs_video_info ovi;
	if (obs_get_video_info(&ovi)) {
		*w = (float)ovi.base_width;
		*h = (float)ovi.base_height;
	} else {
		*w = 1920;
		*h = 1080;
	}
}

static obs_source_t *feed_parent(obs_weak_source_t *w)
{
	obs_source_t *f = w ? obs_weak_source_get_source(w) : NULL;
	if (!f)
		return NULL;
	obs_source_t *p = obs_filter_get_parent(f); /* sin referencia */
	obs_source_t *res = p ? obs_source_get_ref(p) : NULL;
	obs_source_release(f);
	return res;
}

static bool ensure_cam_feed(const char *name);

/* nombre de la fuente de cámara: la configurada o la que tiene el filtro de visión */
static void cam_name(char *out, size_t n)
{
	if (*R.cam_source) {
		snprintf(out, n, "%s", R.cam_source);
		return;
	}
	pthread_mutex_lock(&R.mx);
	obs_source_t *p = feed_parent(R.feed_cam);
	pthread_mutex_unlock(&R.mx);
	snprintf(out, n, "%s", p ? obs_source_get_name(p) : "");
	obs_source_release(p);
}
static void content_name(char *out, size_t n)
{
	if (*R.content_source) {
		snprintf(out, n, "%s", R.content_source);
		return;
	}
	pthread_mutex_lock(&R.mx);
	obs_source_t *p = feed_parent(R.feed_content);
	pthread_mutex_unlock(&R.mx);
	snprintf(out, n, "%s", p ? obs_source_get_name(p) : "");
	obs_source_release(p);
}

/* elemento de la escena actual (con referencia) */
static obs_sceneitem_t *scene_item(const char *name)
{
	if (!name || !*name)
		return NULL;
	/* escena del programa por libobs (seguro desde el hilo de vídeo, a diferencia de la API del frontend) */
	obs_source_t *out = obs_get_output_source(0), *ss = NULL;
	if (!out)
		return NULL;
	if (obs_source_get_type(out) == OBS_SOURCE_TYPE_TRANSITION)
		ss = obs_transition_get_active_source(out);
	else
		ss = obs_source_get_ref(out);
	obs_source_release(out);
	if (!ss)
		return NULL;
	obs_scene_t *scene = obs_scene_from_source(ss);
	obs_sceneitem_t *it = scene ? obs_scene_find_source_recursive(scene, name) : NULL;
	if (it)
		obs_sceneitem_addref(it);
	obs_source_release(ss);
	return it;
}

static struct rectf item_rect(obs_sceneitem_t *it)
{
	struct matrix4 m;
	obs_sceneitem_get_box_transform(it, &m);
	struct rectf r;
	r.w = sqrtf(m.x.x * m.x.x + m.x.y * m.x.y);
	r.h = sqrtf(m.y.x * m.y.x + m.y.y * m.y.y);
	r.x = m.t.x;
	r.y = m.t.y;
	return r;
}

static void set_item_rect(obs_sceneitem_t *it, struct rectf r)
{
	struct obs_transform_info info;
	obs_sceneitem_get_info2(it, &info);
	info.pos.x = r.x;
	info.pos.y = r.y;
	info.rot = 0;
	info.alignment = OBS_ALIGN_LEFT | OBS_ALIGN_TOP;
	info.bounds_type = OBS_BOUNDS_SCALE_INNER;
	info.bounds_alignment = OBS_ALIGN_CENTER;
	info.bounds.x = r.w;
	info.bounds.y = r.h;
	obs_sceneitem_defer_update_begin(it);
	obs_sceneitem_set_info2(it, &info);
	obs_sceneitem_defer_update_end(it);
}

static float cam_aspect(obs_sceneitem_t *it)
{
	obs_source_t *s = obs_sceneitem_get_source(it);
	uint32_t w = obs_source_get_width(s), h = obs_source_get_height(s);
	return (w && h) ? (float)w / (float)h : 16.0f / 9.0f;
}

static void clamp_rect(struct rectf *r)
{
	float W, H;
	canvas_size(&W, &H);
	if (r->w > W * 0.95f) {
		r->h *= W * 0.95f / r->w;
		r->w = W * 0.95f;
	}
	if (r->w < W * 0.08f) {
		r->h *= W * 0.08f / r->w;
		r->w = W * 0.08f;
	}
	if (r->x < 0)
		r->x = 0;
	if (r->y < 0)
		r->y = 0;
	if (r->x + r->w > W)
		r->x = W - r->w;
	if (r->y + r->h > H)
		r->y = H - r->h;
}

static void set_target(struct rectf r, float tau)
{
	clamp_rect(&r);
	R.tgt = r;
	R.tau = tau;
	R.animating = true;
}

/* forma y transparencia: filtro «cámara redonda» del propio plugin */
static void apply_shape(obs_sceneitem_t *it, const char *shape, float opacity, int border)
{
	obs_source_t *src = obs_sceneitem_get_source(it);
	obs_source_t *f = obs_source_get_filter_by_name(src, "PRO para OBS Studio — Forma");
	bool none = !shape || !*shape || strcmp(shape, "none") == 0;
	if (none && opacity >= 0.999f) {
		if (f)
			obs_source_set_enabled(f, false);
		obs_source_release(f);
		return;
	}
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "shape", none ? "square" : shape);
	obs_data_set_int(s, "border", none ? 0 : border);
	obs_data_set_double(s, "opacity", opacity);
	obs_data_set_bool(s, "keep_aspect", true); /* redondeado/cuadrado con la proporción de la cámara */
	obs_data_set_double(s, "zoom", 1.0);
	if (!f) {
		f = obs_source_create_private("aivc_round_cam", "PRO para OBS Studio — Forma", s);
		if (f)
			obs_source_filter_add(src, f);
	} else
		obs_source_update(f, s);
	if (f)
		obs_source_set_enabled(f, true);
	obs_data_release(s);
	obs_source_release(f);
}

/* ------------------------------------------------------------------ */
/* Acciones                                                             */
/* ------------------------------------------------------------------ */
static void note_action(const char *fmt, const char *a)
{
	snprintf(R.last_action, sizeof(R.last_action), fmt, a);
	R.last_action_ns = now_ns();
	blog_r(LOG_INFO, "Reaction Studio: %s", R.last_action);
}

static void apply_layout(int idx, obs_sceneitem_t *cam)
{
	if (idx < 0 || idx >= R.nlayouts || !cam)
		return;
	R.layout_idx = idx;
	struct layout *L = &R.layouts[idx];
	snprintf(R.layout_name, sizeof(R.layout_name), "%s", L->name);
	float W, H;
	canvas_size(&W, &H);
	float asp = cam_aspect(cam);
	if (strcmp(L->shape, "circle") == 0)
		asp = 1.0f;
	struct rectf r = {L->x * W, L->y * H, L->w * W, L->w * W / asp};
	if (L->split) /* mitad de la pantalla: la cámara ocupa su caja entera */
		r.h = H;
	apply_shape(cam, L->shape, L->opacity > 0 ? L->opacity : 1.0f, L->border);
	set_target(r, 0.35f);
	/* pantalla dividida: colocar también el contenido; al salir, devolverlo a su sitio */
	char cname[128];
	content_name(cname, sizeof(cname));
	obs_sceneitem_t *ci = scene_item(cname);
	if (ci) {
		if (L->split) {
			if (!R.content_split) {
				obs_sceneitem_get_info2(ci, &R.content_saved);
				snprintf(R.content_saved_name, sizeof(R.content_saved_name), "%s", cname);
				R.content_split = true;
			}
			struct rectf c = {L->cx * W, L->cy * H, L->cw * W, L->ch * H};
			set_item_rect(ci, c);
		} else if (R.content_split && strcmp(R.content_saved_name, cname) == 0) {
			obs_sceneitem_set_info2(ci, &R.content_saved);
			R.content_split = false;
		}
		obs_sceneitem_release(ci);
	}
}

static void corner_rect(int corner, float w_norm, obs_sceneitem_t *cam, struct rectf *r)
{
	float W, H;
	canvas_size(&W, &H);
	float asp = cam_aspect(cam);
	r->w = w_norm * W;
	r->h = r->w / asp;
	float m = R.margin * W;
	r->x = (corner & 1) ? W - r->w - m : m;
	r->y = (corner & 2) ? H - r->h - m : m;
}

static void execute(const char *act, const aivc_event_rec *e, obs_sceneitem_t *cam);

/* tareas en el hilo de la interfaz (la API del frontend no debe usarse desde el hilo de vídeo) */
static void ui_toggle_recording(void *p)
{
	UNUSED_PARAMETER(p);
	if (obs_frontend_recording_active())
		obs_frontend_recording_stop();
	else
		obs_frontend_recording_start();
}
static void ui_switch_scene(void *p)
{
	int dir = (int)(intptr_t)p;
	struct obs_frontend_source_list list = {0};
	obs_frontend_get_scenes(&list);
	obs_source_t *curs = obs_frontend_get_current_scene();
	size_t n = list.sources.num, cur = 0;
	for (size_t i = 0; i < n; i++)
		if (list.sources.array[i] == curs)
			cur = i;
	if (n > 1)
		obs_frontend_set_current_scene(list.sources.array[(cur + (dir > 0 ? 1 : n - 1)) % n]);
	obs_source_release(curs);
	obs_frontend_source_list_free(&list);
}

static void handle_action(const char *act, const aivc_event_rec *e, obs_sceneitem_t *cam)
{
	if (!act || !*act || strcmp(act, "none") == 0)
		return;
	uint64_t t = now_ns();
	if (R.calibration) { /* modo práctica: reconocer sin ejecutar */
		note_action("Práctica: %s (no se ejecuta)", act);
		return;
	}
	if (strcmp(act, "activate") == 0) {
		bool was = R.armed && t < R.armed_until;
		R.armed = true;
		R.armed_until = t + (uint64_t)(R.arm_seconds * 1e9);
		if (!was) {
			aivc_play_sound("gesture.wav");
			note_action("Control por gestos activado%s", "");
		}
		return;
	}
	if (R.require_activation && (!R.armed || t > R.armed_until) && strcmp(act, "confirm") != 0 && strcmp(act, "cancel") != 0) {
		R.armed = false;
		return; /* sin activar: los gestos sueltos no hacen nada */
	}
	R.armed_until = t + (uint64_t)(R.arm_seconds * 1e9);
	if (strcmp(act, "confirm") == 0) {
		if (*R.pending && t < R.pending_until) {
			char p[48];
			snprintf(p, sizeof(p), "%s", R.pending);
			R.pending[0] = 0;
			execute(p, e, cam);
		}
		return;
	}
	if (strcmp(act, "cancel") == 0) {
		if (*R.pending) {
			R.pending[0] = 0;
			note_action("Acción cancelada%s", "");
		}
		if (R.dragging) {
			R.dragging = false;
			set_target(R.grab, 0.2f);
		}
		return;
	}
	if (needs_confirm(act)) {
		snprintf(R.pending, sizeof(R.pending), "%s", act);
		R.pending_until = t + 5000000000ULL;
		aivc_play_sound("detect.wav");
		note_action("Confirma con el pulgar arriba: %s", act);
		return;
	}
	execute(act, e, cam);
}

static void execute(const char *act, const aivc_event_rec *e, obs_sceneitem_t *cam)
{
	float W, H;
	canvas_size(&W, &H);
	uint64_t t = now_ns();
	bool moved = false;
	if (strcmp(act, "save_clip") == 0) {
		aivc_request_save("gesto");
		aivc_play_sound("gesture.wav");
		note_action("Clip guardado por gesto%s", "");
		return;
	}
	if (strcmp(act, "toggle_director") == 0) {
		R.director_on = !R.director_on;
		note_action("Director %s", R.director_on ? "activado" : "desactivado");
		return;
	}
	if (strcmp(act, "toggle_recording") == 0) {
		obs_queue_task(OBS_TASK_UI, ui_toggle_recording, NULL, false);
		note_action("Grabación: %s", "cambiar");
		return;
	}
	if (strcmp(act, "next_scene") == 0 || strcmp(act, "prev_scene") == 0) {
		obs_queue_task(OBS_TASK_UI, ui_switch_scene, (void *)(intptr_t)(act[0] == 'n' ? 1 : -1), false);
		note_action("Escena cambiada (%s)", act);
		return;
	}
	if (!cam)
		return;
	if (strcmp(act, "toggle_cam") == 0) {
		bool v = !obs_sceneitem_visible(cam);
		obs_sceneitem_set_visible(cam, v);
		note_action("Cámara %s", v ? "visible" : "oculta");
		return;
	}
	struct rectf r = R.tgt;
	if (strcmp(act, "next_layout") == 0 || strcmp(act, "prev_layout") == 0) {
		int n = R.nlayouts > 0 ? R.nlayouts : 1;
		apply_layout((R.layout_idx + (act[0] == 'n' ? 1 : n - 1)) % n, cam);
		note_action("Diseño: %s", R.layout_name);
		R.manual_until = t + 20000000000ULL;
		return;
	}
	if (strncmp(act, "layout:", 7) == 0) {
		for (int i = 0; i < R.nlayouts; i++)
			if (strcmp(R.layouts[i].name, act + 7) == 0)
				apply_layout(i, cam);
		note_action("Diseño: %s", R.layout_name);
		R.manual_until = t + 20000000000ULL;
		return;
	}
	if (strcmp(act, "bigger") == 0 || strcmp(act, "smaller") == 0) {
		float k = act[0] == 'b' ? 1.18f : 1.0f / 1.18f;
		float cx = r.x + r.w / 2, cy = r.y + r.h / 2;
		r.w *= k;
		r.h *= k;
		r.x = cx - r.w / 2;
		r.y = cy - r.h / 2;
		moved = true;
	} else if (strcmp(act, "cam_left") == 0) {
		r.x = R.margin * W;
		moved = true;
	} else if (strcmp(act, "cam_right") == 0) {
		r.x = W - r.w - R.margin * W;
		moved = true;
	} else if (strcmp(act, "cam_up") == 0) {
		r.y = R.margin * W;
		moved = true;
	} else if (strcmp(act, "cam_down") == 0) {
		r.y = H - r.h - R.margin * W;
		moved = true;
	}
	if (moved) {
		set_target(r, 0.25f);
		R.manual_until = t + 20000000000ULL; /* el director no pisa lo que acabas de hacer */
		aivc_play_sound("gesture.wav");
		note_action("Cámara: %s", act);
	}
	UNUSED_PARAMETER(e);
}

/* eventos continuos: agarrar y arrastrar, redimensionar con dos manos */
static void handle_event(const aivc_event_rec *e, obs_sceneitem_t *cam)
{
	float W, H;
	canvas_size(&W, &H);
	uint64_t t = now_ns();
	bool armed = !R.require_activation || (R.armed && t < R.armed_until);
	switch (e->type) {
	case AIVC_E_GESTURE:
		handle_action(action_for(aivc_gesture_id(e->a)), e, cam);
		break;
	case AIVC_E_PINCH_START:
		if (strcmp(action_for("pinch"), "move_cam") != 0) {
			handle_action(action_for("pinch"), e, cam);
			break;
		}
		if (R.calibration) {
			note_action("Práctica: agarrar la cámara%s", "");
			break;
		}
		if (!armed || !cam)
			break;
		R.dragging = true;
		R.grab = R.tgt;
		R.grab_x = e->x;
		R.grab_y = e->y;
		R.armed_until = t + (uint64_t)(R.arm_seconds * 1e9);
		aivc_play_sound("gesture.wav");
		note_action("Cámara agarrada%s", "");
		break;
	case AIVC_E_PINCH_MOVE:
		if (R.dragging && cam) {
			float dx = e->dx * (R.invert_x ? -1.0f : 1.0f), dy = e->dy;
			struct rectf r = R.grab;
			r.x += dx * W * R.gain;
			r.y += dy * H * R.gain;
			set_target(r, 0.09f); /* sigue la mano de cerca, sin temblores (zona muerta en el motor) */
			R.armed_until = t + (uint64_t)(R.arm_seconds * 1e9);
		}
		break;
	case AIVC_E_PINCH_END:
		if (R.dragging) {
			R.dragging = false;
			R.manual_until = t + 20000000000ULL;
			note_action("Cámara soltada%s", "");
		}
		break;
	case AIVC_E_SPREAD:
		handle_action(action_for("spread"), e, cam);
		break;
	case AIVC_E_SQUEEZE:
		handle_action(action_for("squeeze"), e, cam);
		break;
	case AIVC_E_SWIPE_LEFT:
	case AIVC_E_SWIPE_RIGHT: {
		/* el movimiento de la mano se ve al revés en una cámara sin espejo */
		bool left = (e->type == AIVC_E_SWIPE_LEFT) != (R.invert_x != 0);
		handle_action(action_for(left ? "swipe_left" : "swipe_right"), e, cam);
		break;
	}
	case AIVC_E_SWIPE_UP:
		handle_action(action_for("swipe_up"), e, cam);
		break;
	case AIVC_E_SWIPE_DOWN:
		handle_action(action_for("swipe_down"), e, cam);
		break;
	case AIVC_E_HANDS_APART:
	case AIVC_E_HANDS_CLOSER:
		if (strcmp(action_for("two_hands"), "resize_two_hands") != 0 || R.calibration || !armed || !cam)
			break;
		if (!R.two_resizing) {
			R.two_resizing = true;
			R.two_base = R.dragging ? R.grab : R.tgt;
			R.dragging = false; /* con dos manos se redimensiona, no se arrastra */
		}
		{
			float k = e->dx < 0.3f ? 0.3f : (e->dx > 3.0f ? 3.0f : e->dx);
			struct rectf r = R.two_base;
			float cx = r.x + r.w / 2, cy = r.y + r.h / 2;
			r.w *= k;
			r.h *= k;
			r.x = cx - r.w / 2;
			r.y = cy - r.h / 2;
			set_target(r, 0.12f);
			R.manual_until = t + 20000000000ULL;
			R.armed_until = t + (uint64_t)(R.arm_seconds * 1e9);
		}
		break;
	case AIVC_E_SEQUENCE:
		if (e->a < (uint32_t)R.nseq)
			handle_action(R.seq_actions[e->a], e, cam);
		break;
	case AIVC_E_HANDS_LOST:
		R.dragging = false;
		R.two_resizing = false;
		break;
	default:
		break;
	}
	if (e->type != AIVC_E_HANDS_APART && e->type != AIVC_E_HANDS_CLOSER && e->type != AIVC_E_PINCH_MOVE)
		R.two_resizing = false;
}

/* ------------------------------------------------------------------ */
/* Director: cuándo destacar la reacción y dónde colocar la cámara      */
/* ------------------------------------------------------------------ */
static void director_step(float dt, obs_sceneitem_t *cam, const aivc_state_shm *st)
{
	uint64_t t = now_ns();
	if (!cam || !st)
		return;
	float smile = st->smile, surp = st->surprise, inten = st->intensity;
	float react = fmaxf(fmaxf(smile, surp * 1.1f), (inten - 0.35f) * 1.4f);
	if (!st->face_present)
		react = 0;
	float mic, base;
	aivc_mic_levels(&mic, &base);
	bool speaking = mic > base + 7.0f && mic > -45.0f;
	/* acumuladores con subida rápida y bajada lenta: nada de saltos por un fotograma */
	R.react_acc += (react > 0.5f ? 1.0f : -0.35f) * dt * 2.5f;
	R.speak_acc += (speaking ? 1.0f : -0.5f) * dt * 0.6f;
	R.react_acc = fminf(1.5f, fmaxf(0, R.react_acc));
	R.speak_acc = fminf(1.5f, fmaxf(0, R.speak_acc));
	if (t < R.manual_until || R.dragging)
		return;
	int mode = R.react_acc > 0.6f ? 1 : (R.speak_acc > 1.0f ? 2 : 0);
	float held = (float)((t - R.dir_since) / 1e9);
	if (mode != R.dir_mode && held < (R.dir_mode == 1 ? 4.0f : 2.5f))
		mode = R.dir_mode; /* mantener cada decisión un mínimo de tiempo */
	/* esquina que menos tapa: solo si mejora claramente y no se acaba de mover */
	int corner = R.dir_corner;
	if (st->content_valid) {
		/* ocupación suavizada (≈3 s): un pico de un solo análisis no mueve la cámara */
		float k = R.busy_init ? fminf(1.0f, dt / 3.0f) : 1.0f;
		for (int i = 0; i < 4; i++)
			R.busy_s[i] += (st->content_busy[i] - R.busy_s[i]) * k;
		R.busy_init = true;
		int best = 0;
		for (int i = 1; i < 4; i++)
			if (R.busy_s[i] < R.busy_s[best])
				best = i;
		if (best != corner && R.busy_s[corner] - R.busy_s[best] > 0.25f && held > 6.0f)
			corner = best;
	}
	if (mode == R.dir_mode && corner == R.dir_corner && R.have_rect && !R.animating)
		return;
	if (mode != R.dir_mode || corner != R.dir_corner)
		R.dir_since = t;
	R.dir_mode = mode;
	R.dir_corner = corner;
	float w = mode == 1 ? R.large_w : (mode == 2 ? (R.small_w + R.large_w) / 2 : R.small_w);
	struct rectf r;
	corner_rect(corner, w, cam, &r);
	set_target(r, 0.6f);
	static const char *CN[4] = {"arriba izquierda", "arriba derecha", "abajo izquierda", "abajo derecha"};
	snprintf(R.dir_reason, sizeof(R.dir_reason), "%s · %s%s", mode == 1 ? "Reacción: cámara grande" : (mode == 2 ? "Hablando: cámara media" : "El contenido manda: cámara pequeña"),
		 CN[corner], st->content_valid ? " (la esquina que menos tapa)" : "");
}

/* ------------------------------------------------------------------ */
/* Motor de visión: arrancar, vigilar y parar                           */
/* ------------------------------------------------------------------ */
static bool engine_running(void)
{
#ifdef _WIN32
	if (!R.vproc)
		return false;
	DWORD code = 0;
	if (GetExitCodeProcess(R.vproc, &code) && code == STILL_ACTIVE)
		return true;
	CloseHandle(R.vproc);
	R.vproc = NULL;
	return false;
#else
	return false;
#endif
}

static void engine_start(void)
{
#ifdef _WIN32
	if (engine_running())
		return;
	uint64_t t = now_ns();
	if (t - R.last_restart_ns < 5000000000ULL)
		return;
	if (R.restarts >= 3 && t - R.last_restart_ns < 60000000000ULL)
		return; /* falla seguido: no insistir más de 3 veces por minuto */
	if (t - R.last_restart_ns > 60000000000ULL)
		R.restarts = 0;
	R.last_restart_ns = t;
	R.restarts++;
	char *engine = aivc_find_engine();
	if (!engine)
		return;
	struct dstr dir = {0}, cmd = {0};
	dstr_copy(&dir, engine);
	bfree(engine);
	char *sl = strrchr(dir.array, '\\'), *sl2 = strrchr(dir.array, '/');
	if (sl2 > sl)
		sl = sl2;
	if (sl)
		dstr_resize(&dir, (size_t)(sl - dir.array) + 1);
	struct dstr exe = {0};
	dstr_printf(&exe, "%saivc-vision.exe", dir.array);
	if (!os_file_exists(exe.array)) {
		blog_r(LOG_WARNING, "Reaction Studio: falta %s", exe.array);
		dstr_free(&exe);
		dstr_free(&dir);
		return;
	}
	char *cfg = config_path(), *logp = aivc_shared_path("vision.log");
	dstr_printf(&cmd, "\"%s\" --live --parent %lu --gpu %s --config \"%s\" --log \"%s\"", exe.array, (unsigned long)GetCurrentProcessId(),
		    R.gpu, cfg ? cfg : "", logp ? logp : "");
	bfree(cfg);
	bfree(logp);
	wchar_t *wcmd = NULL;
	os_utf8_to_wcs_ptr(cmd.array, 0, &wcmd);
	if (!R.vjob) {
		R.vjob = CreateJobObjectW(NULL, NULL);
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = {0};
		li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		if (R.vjob)
			SetInformationJobObject(R.vjob, JobObjectExtendedLimitInformation, &li, sizeof(li));
	}
	R.fr->stop = 0;
	STARTUPINFOW si = {0};
	PROCESS_INFORMATION pi = {0};
	si.cb = sizeof(si);
	if (wcmd && CreateProcessW(NULL, wcmd, NULL, NULL, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | CREATE_BREAKAWAY_FROM_JOB, NULL,
				   NULL, &si, &pi)) {
		if (R.vjob)
			AssignProcessToJobObject(R.vjob, pi.hProcess);
		CloseHandle(pi.hThread);
		R.vproc = pi.hProcess;
		R.vstarted_ns = t;
		blog_r(LOG_INFO, "Reaction Studio: motor de visión iniciado (%s)", R.gpu);
	} else
		blog_r(LOG_WARNING, "Reaction Studio: no se pudo iniciar el motor de visión (error %lu)", (unsigned long)GetLastError());
	bfree(wcmd);
	dstr_free(&cmd);
	dstr_free(&exe);
	dstr_free(&dir);
#endif
}

static void engine_stop(void)
{
#ifdef _WIN32
	if (R.fr)
		R.fr->stop = 1;
	if (R.vproc) {
		if (WaitForSingleObject(R.vproc, 1500) == WAIT_TIMEOUT)
			TerminateProcess(R.vproc, 0);
		CloseHandle(R.vproc);
		R.vproc = NULL;
	}
#endif
}

/* ------------------------------------------------------------------ */
/* Órdenes del panel                                                    */
/* ------------------------------------------------------------------ */
static void save_flags(void)
{
	/* el panel es el dueño del archivo; el plugin solo actualiza los interruptores */
	char *p = config_path();
	if (!p)
		return;
	obs_data_t *d = os_file_exists(p) ? obs_data_create_from_json_file(p) : obs_data_create();
	if (!d)
		d = obs_data_create();
	obs_data_set_bool(d, "gestures_enabled", R.gestures_on);
	obs_data_set_bool(d, "director_enabled", R.director_on);
	obs_data_save_json_safe(d, p, "tmp", "bak");
	obs_data_release(d);
	struct stat stt;
	if (stat(p, &stt) == 0)
		R.cfg_mtime = stt.st_mtime;
	bfree(p);
}

static void handle_cmds(obs_sceneitem_t *cam)
{
	if (!R.ctl)
		return;
	uint32_t head = R.ctl->head;
	if (head - R.last_cmd > AIVC_CMDS)
		R.last_cmd = head - AIVC_CMDS;
	while (R.last_cmd != head) {
		R.last_cmd++;
		aivc_cmd_rec c = R.ctl->cmds[R.last_cmd % AIVC_CMDS];
		if (c.id != R.last_cmd)
			continue;
		switch (c.type) {
		case AIVC_C_SET_GESTURES:
			R.gestures_on = c.a != 0;
			save_flags();
			note_action("Gestos %s", R.gestures_on ? "activados" : "desactivados");
			break;
		case AIVC_C_SET_DIRECTOR:
			R.director_on = c.a != 0;
			save_flags();
			note_action("Director %s", R.director_on ? "activado" : "desactivado");
			break;
		case AIVC_C_MOMENT:
			if (V.open)
				note_action("Ya hay un momento abierto: %s", V.id);
			else if (!aivc_trigger_moment("director"))
				note_action("No se pudo marcar el momento: %s", "el búfer no está activo");
			break;
		case AIVC_C_FX:
			c.text[sizeof(c.text) - 1] = 0;
			if (!V.open)
				note_action("Sin momento abierto: %s", "marca uno o espera a una detección");
			else {
				pthread_mutex_lock(&vmd_mx);
				vmd_apply_target(c.text, "panel");
				pthread_mutex_unlock(&vmd_mx);
			}
			break;
		case AIVC_C_JARVIS_ACTION:
			c.text[sizeof(c.text) - 1] = 0;
			if (c.a) { /* JARVIS AI: el registro lleva la marca IA#<petición> para devolverle el resultado real */
				char trig[24];
				snprintf(trig, sizeof(trig), "IA#%u", c.a);
				jv_panel_action_from(c.text, trig);
			} else
				jv_panel_action(c.text);
			break;
		case AIVC_C_VCANVAS:
			c.text[sizeof(c.text) - 1] = 0;
			/* lienzo vertical aparte: retirado en 0.12.1 */
			break;
		case AIVC_C_OBS_CTL:
			c.text[sizeof(c.text) - 1] = 0;
			obsctl_queue(c.text, c.a);
			break;
		case AIVC_C_JARVIS_SIMULATE:
			c.text[sizeof(c.text) - 1] = 0;
			jv_simulate(c.text);
			break;
		case AIVC_C_JARVIS_REFRESH:
			obs_queue_task(OBS_TASK_UI, jv_ui_refresh, (void *)1, false);
			break;
		case AIVC_C_FX_UNDO:
			if (V.open) {
				pthread_mutex_lock(&vmd_mx);
				vmd_apply_target("undo", "panel");
				pthread_mutex_unlock(&vmd_mx);
			}
			break;
		case AIVC_C_SET_CALIBRATION:
			R.calibration = c.a != 0;
			note_action("Modo práctica %s", R.calibration ? "activado" : "desactivado");
			break;
		case AIVC_C_RECALIBRATE:
			if (R.fr)
				R.fr->recalibrate++;
			note_action("Recalibrando las manos%s", "");
			break;
		case AIVC_C_RELOAD_CONFIG: {
			bool g0 = R.gestures_on, d0 = R.director_on;
			config_load();
			if (c.a == 0) { /* conservar los interruptores en vivo salvo que el panel los cambie */
				R.gestures_on = g0;
				R.director_on = d0;
			}
			break;
		}
		case AIVC_C_APPLY_LAYOUT:
			if (cam) {
				for (int i = 0; i < R.nlayouts; i++)
					if (strcmp(R.layouts[i].name, c.text) == 0)
						apply_layout(i, cam);
				R.manual_until = now_ns() + 20000000000ULL;
				note_action("Diseño: %s", R.layout_name);
			}
			break;
		case AIVC_C_CAM_VISIBLE:
			if (cam)
				obs_sceneitem_set_visible(cam, c.a == 2 ? !obs_sceneitem_visible(cam) : c.a != 0);
			break;
		case AIVC_C_CONFIRM:
			if (c.a && *R.pending)
				execute(R.pending, NULL, cam);
			R.pending[0] = 0;
			break;
		case AIVC_C_NUDGE:
			if (cam) {
				float W, H;
				canvas_size(&W, &H);
				struct rectf r = R.tgt;
				float k = c.dx > 0 ? c.dx : 1.0f;
				float cx = r.x + r.w / 2 + c.x * W, cy = r.y + r.h / 2 + c.y * H;
				r.w *= k;
				r.h *= k;
				r.x = cx - r.w / 2;
				r.y = cy - r.h / 2;
				set_target(r, 0.2f);
				R.manual_until = now_ns() + 20000000000ULL;
			}
			break;
		case AIVC_C_SETUP_FEED:
		case AIVC_C_REMOVE_FEED: {
			obs_source_t *src = obs_get_source_by_name(c.text);
			if (!src)
				break;
			obs_source_t *f = obs_source_get_filter_by_name(src, "PRO para OBS Studio — Visión");
			if (c.type == AIVC_C_REMOVE_FEED) {
				if (f)
					obs_source_filter_remove(src, f);
				note_action("Visión quitada de %s", c.text);
			} else {
				if (!c.a) { /* cámara: una sola, y quitar la visión de cámara de cualquier otra fuente */
					obs_source_release(f);
					obs_source_release(src);
					ensure_cam_feed(c.text);
					snprintf(R.cam_source, sizeof(R.cam_source), "%s", c.text);
					note_action("Cámara preparada: %s", c.text);
					break;
				}
				obs_data_t *st = obs_data_create();
				obs_data_set_string(st, "role", c.a ? "content" : "camera");
				if (!f) {
					f = obs_source_create_private("aivc_vision_feed", "PRO para OBS Studio — Visión", st);
					if (f)
						obs_source_filter_add(src, f);
				} else
					obs_source_update(f, st);
				obs_data_release(st);
				note_action(c.a ? "Contenido preparado: %s" : "Cámara preparada: %s", c.text);
			}
			obs_source_release(f);
			obs_source_release(src);
			break;
		}
		default:
			break;
		}
	}
}

/* Gestos: la visión de cámara va SOLO en la cámara elegida (antes podía quedarse en un vídeo de prueba
   y los gestos no veían la cámara real) */
struct feed_fix {
	const char *keep;
	int removed;
};
static bool strip_other_cam_feeds(void *param, obs_source_t *src)
{
	struct feed_fix *ff = param;
	if (strcmp(obs_source_get_name(src), ff->keep) == 0)
		return true;
	obs_source_t *f = obs_source_get_filter_by_name(src, "PRO para OBS Studio — Visión");
	if (f) {
		obs_data_t *fs = obs_source_get_settings(f);
		if (strcmp(obs_data_get_string(fs, "role"), "content") != 0) {
			obs_source_filter_remove(src, f);
			ff->removed++;
			blog(LOG_INFO, "[ai-viral-clips] Gestos: visión quitada de «%s» (la cámara elegida es «%s»)", obs_source_get_name(src), ff->keep);
		}
		obs_data_release(fs);
		obs_source_release(f);
	}
	return true;
}
static bool ensure_cam_feed(const char *name)
{
	if (!name || !*name)
		return false;
	obs_source_t *src = obs_get_source_by_name(name);
	if (!src)
		return false;
	struct feed_fix ff = {name, 0};
	obs_enum_sources(strip_other_cam_feeds, &ff);
	obs_source_t *f = obs_source_get_filter_by_name(src, "PRO para OBS Studio — Visión");
	obs_data_t *st = obs_data_create();
	obs_data_set_string(st, "role", "camera");
	bool created = false;
	if (!f) {
		f = obs_source_create_private("aivc_vision_feed", "PRO para OBS Studio — Visión", st);
		if (f) {
			obs_source_filter_add(src, f);
			created = true;
		}
	} else
		obs_source_update(f, st); /* vuelve a registrarse como cámara */
	obs_data_release(st);
	obs_source_release(f);
	obs_source_release(src);
	if (created)
		blog(LOG_INFO, "[ai-viral-clips] Gestos: visión conectada a la cámara «%s»", name);
	return true;
}

static bool find_capture_device(void *param, obs_source_t *src)
{
	char *out = param;
	const char *id = obs_source_get_unversioned_id(src);
	if (!*out && (strcmp(id, "dshow_input") == 0 || strcmp(id, "av_capture_input") == 0 || strcmp(id, "v4l2_input") == 0)) {
		snprintf(out, 128, "%s", obs_source_get_name(src));
		return false;
	}
	return true;
}

/* lista de fuentes de vídeo para el panel (cada 3 s; barato) */
static bool enum_video(void *param, obs_source_t *src)
{
	struct dstr *js = param;
	uint32_t flags = obs_source_get_output_flags(src);
	if (!(flags & OBS_SOURCE_VIDEO) || obs_source_get_type(src) != OBS_SOURCE_TYPE_INPUT)
		return true;
	obs_data_t *o = obs_data_create();
	obs_data_set_string(o, "name", obs_source_get_name(src));
	obs_data_set_string(o, "id", obs_source_get_unversioned_id(src));
	obs_source_t *f = obs_source_get_filter_by_name(src, "PRO para OBS Studio — Visión");
	if (f) {
		obs_data_t *fs = obs_source_get_settings(f);
		obs_data_set_string(o, "feed", obs_data_get_string(fs, "role"));
		obs_data_release(fs);
		obs_source_release(f);
	}
	const char *j = obs_data_get_json(o);
	if (js->len > 1)
		dstr_cat(js, ",");
	dstr_cat(js, j);
	obs_data_release(o);
	return true;
}
static void write_sources(void)
{
	struct dstr js = {0};
	dstr_copy(&js, "[");
	obs_enum_sources(enum_video, &js);
	dstr_cat(&js, "]");
	char *p = aivc_shared_path("studio_sources.json");
	if (p)
		os_quick_write_utf8_file_safe(p, js.array, js.len, false, "tmp", NULL);
	bfree(p);
	dstr_free(&js);
}

/* ------------------------------------------------------------------ */
/* Bucle (en cada fotograma de OBS; trabajo mínimo)                      */
/* ------------------------------------------------------------------ */
void aivc_reaction_tick(void *param, float seconds)
{
	UNUSED_PARAMETER(param);
	if (!R.ready)
		return;
	uint64_t t = now_ns();
	voice_tick(t); /* JARVIS AI: escucha del micrófono a petición del Core */
	live_tick(t);  /* Producción en vivo: Director (cada 250 ms; barato) */
	jarvis_tick(t); /* Jarvis Hand Control: plazos y estado real de OBS (siempre, es barato) */
	R.cfg_check += seconds;
	if (R.cfg_check > 2.0f) { /* el panel cambió la configuración */
		R.cfg_check = 0;
		static int n_src = 0;
		if (++n_src % 2 == 0)
			write_sources();
		if (!*R.cam_source && (R.gestures_on || LV.enabled)) { /* gestos o Director en Vivo sin cámara elegida: la primera cámara real */
			char dev[128] = "";
			obs_enum_sources(find_capture_device, dev);
			if (*dev) {
				snprintf(R.cam_source, sizeof(R.cam_source), "%s", dev);
				blog(LOG_INFO, "[ai-viral-clips] Gestos: sin cámara elegida en el panel; se usa «%s»", dev);
			}
		}
		if (*R.cam_source) { /* la cámara elegida en el panel es la que ven los gestos */
			bool ok = false;
			pthread_mutex_lock(&R.mx);
			obs_source_t *p = feed_parent(R.feed_cam);
			pthread_mutex_unlock(&R.mx);
			ok = p && strcmp(obs_source_get_name(p), R.cam_source) == 0;
			obs_source_release(p);
			if (!ok)
				ensure_cam_feed(R.cam_source);
		}
		char *p = config_path();
		struct stat stt;
		if (p && stat(p, &stt) == 0 && stt.st_mtime != R.cfg_mtime) {
			bool g0 = R.gestures_on, d0 = R.director_on;
			config_load();
			UNUSED_PARAMETER(g0);
			UNUSED_PARAMETER(d0);
		}
		bfree(p);
	}
	char cname[128];
	cam_name(cname, sizeof(cname));
	bool has_feed = false;
	pthread_mutex_lock(&R.mx);
	has_feed = R.feed_cam != NULL;
	pthread_mutex_unlock(&R.mx);
	bool active = (R.gestures_on || R.director_on || R.calibration || LV.enabled) && has_feed;
	if ((active || R.gestures_on || LV.enabled) && !R.fr) /* el panel necesita el estado aunque falte la cámara */
		shm_init();
	if (!R.fr && !R.ctl) {
		return;
	}
	obs_sceneitem_t *cam = scene_item(cname);
	handle_cmds(cam);

	/* qué análisis hacen falta ahora (si nada: el motor queda en reposo y luego se cierra) */
	uint32_t want = 0;
	if ((R.gestures_on && J.profile != JV_OFF) || R.calibration)
		want |= AIVC_WANT_HANDS; /* perfil desactivado: ningún reconocimiento */
	if (R.director_on)
		want |= AIVC_WANT_FACE | AIVC_WANT_EXPRESSION | AIVC_WANT_CONTENT;
	if (LV.enabled) /* Director en Vivo: cara y expresión para reacciones y planos */
		want |= AIVC_WANT_FACE | AIVC_WANT_EXPRESSION;
	if (V.open && V.mode_moments && R.gestures_on)
		want |= AIVC_WANT_FACE | AIVC_WANT_EXPRESSION; /* reacción del momento para el registro */
	if (!has_feed)
		want = 0;
	if (R.fr) {
		R.fr->want = want;
		R.fr->mirrored = R.invert_x ? 0 : 1;
	}
	if (want)
		engine_start();
#ifdef _WIN32
	if (want && !R.st && t - R.state_try_ns > 500000000ULL) {
		R.state_try_ns = t;
		R.st = shm_open_existing(AIVC_SHM_STATE, sizeof(aivc_state_shm), &R.hstate);
		if (R.st)
			R.last_event = R.st->event_head;
	}
#endif
	/* eventos de gestos */
	aivc_state_shm snap;
	bool have_state = false;
	if (R.st && R.st->magic == AIVC_VISION_MAGIC) {
		for (int tries = 0; tries < 3 && !have_state; tries++) {
			uint32_t s0 = R.st->seq;
			if (s0 & 1)
				continue;
			memcpy(&snap, (const void *)R.st, sizeof(snap));
			have_state = R.st->seq == s0;
		}
	}
	if (cam && !R.have_rect) {
		R.cur = R.tgt = R.last_set = item_rect(cam);
		R.have_rect = true;
	}
	if (cam && R.have_rect && !R.animating) { /* la moviste a mano en OBS: adoptar esa posición */
		struct rectf now = item_rect(cam);
		if (fabsf(now.x - R.last_set.x) > 2 || fabsf(now.y - R.last_set.y) > 2 || fabsf(now.w - R.last_set.w) > 2) {
			R.cur = R.tgt = R.last_set = now;
			R.manual_until = t + 20000000000ULL;
		}
	}
	if (have_state && (R.gestures_on || R.calibration)) {
		uint32_t head = snap.event_head;
		if (head - R.last_event > AIVC_EVENTS)
			R.last_event = head - AIVC_EVENTS;
		while (R.last_event != head) {
			R.last_event++;
			aivc_event_rec e = snap.events[R.last_event % AIVC_EVENTS];
			if (e.id == R.last_event) {
				/* un evento va SOLO al perfil activo */
				if (J.profile == JV_DIRECTOR)
					vmd_handle_event(&e); /* los gestos dirigen efectos del momento */
				else if (J.profile == JV_OBS)
					jarvis_handle_event(&e); /* control directo de OBS */
				else if (J.profile == JV_COMPOSITION)
					handle_event(&e, cam); /* modo antiguo: mover la cámara */
			}
		}
	} else if (have_state)
		R.last_event = snap.event_head;
	if (have_state)
		vmd_sample_state(&snap);
	if (*R.pending && t > R.pending_until) {
		note_action("Sin confirmar: %s", R.pending);
		R.pending[0] = 0;
	}
	if (R.armed && t > R.armed_until)
		R.armed = false;

	/* director (10 veces por segundo) */
	R.dir_t += seconds;
	if (R.dir_t >= 0.1f) {
		if (R.director_on && have_state && !R.calibration)
			director_step(R.dir_t, cam, &snap);
		R.dir_t = 0;
	}

	/* animación suave hacia el destino (amortiguada, sin rebotes) */
	if (cam && R.have_rect && R.animating) {
		float a = 1.0f - expf(-seconds / (R.tau > 0.01f ? R.tau : 0.01f));
		R.cur.x += (R.tgt.x - R.cur.x) * a;
		R.cur.y += (R.tgt.y - R.cur.y) * a;
		R.cur.w += (R.tgt.w - R.cur.w) * a;
		R.cur.h += (R.tgt.h - R.cur.h) * a;
		if (fabsf(R.tgt.x - R.cur.x) < 0.4f && fabsf(R.tgt.y - R.cur.y) < 0.4f && fabsf(R.tgt.w - R.cur.w) < 0.4f) {
			R.cur = R.tgt;
			R.animating = false;
		}
		set_item_rect(cam, R.cur);
		R.last_set = R.cur;
	}

	/* estado para el panel (10 veces por segundo) */
	R.live_t += seconds;
	if (R.live && R.live_t >= 0.1f) {
		R.live_t = 0;
		float W, H;
		canvas_size(&W, &H);
		aivc_live_shm *L = R.live;
		L->seq++;
		L->updated_ns = t;
		L->gestures_on = R.gestures_on;
		L->director_on = R.director_on;
		L->calibration = R.calibration;
		L->cam_visible = cam ? obs_sceneitem_visible(cam) : 0;
		L->engine_running = engine_running();
		L->engine_provider = have_state ? snap.provider : 0;
		L->canvas_w = W;
		L->canvas_h = H;
		if (cam) {
			L->cam_x = R.cur.x / W;
			L->cam_y = R.cur.y / H;
			L->cam_w = R.cur.w / W;
			L->cam_h = R.cur.h / H;
		}
		snprintf(L->cam_source, sizeof(L->cam_source), "%s", cname);
		content_name(L->content_source, sizeof(L->content_source));
		snprintf(L->layout, sizeof(L->layout), "%s", R.layout_name);
		snprintf(L->last_action, sizeof(L->last_action), "%s", R.last_action);
		L->last_action_ns = R.last_action_ns;
		snprintf(L->pending, sizeof(L->pending), "%s", R.pending);
		L->pending_until_ns = R.pending_until;
		snprintf(L->director_reason, sizeof(L->director_reason), "%s",
			 R.director_on ? (t < R.manual_until ? "En pausa: acabas de mover la cámara" : R.dir_reason) : "");
		vmd_live(L, t);
		jarvis_live(L, t);
		aivc_mic_levels(&L->mic_db, &L->mic_base_db);
		L->reserved[0] = R.armed && t < R.armed_until;
		L->reserved[1] = R.dragging;
		L->seq++;
	}
	obs_sceneitem_release(cam);
}

/* ------------------------------------------------------------------ */
/* Filtro «PRO para OBS Studio — Visión»: pasa fotogramas reducidos al motor  */
/* ------------------------------------------------------------------ */
struct feed {
	obs_source_t *ctx;
	bool content;
	int fps;
	float t_acc;
	gs_texrender_t *tr;
	gs_stagesurf_t *stage;
	uint32_t sw, sh;
	bool staged;
};

static const char *feed_name(void *u)
{
	UNUSED_PARAMETER(u);
	return "PRO para OBS Studio — Visión (gestos y reacciones)";
}

static void feed_register_role(struct feed *f)
{
	pthread_mutex_lock(&R.mx);
	obs_weak_source_t **slot = f->content ? &R.feed_content : &R.feed_cam;
	obs_weak_source_release(*slot);
	*slot = obs_source_get_weak_source(f->ctx);
	pthread_mutex_unlock(&R.mx);
}

static void feed_update(void *data, obs_data_t *s)
{
	struct feed *f = data;
	bool was = f->content;
	f->content = strcmp(obs_data_get_string(s, "role"), "content") == 0;
	f->fps = (int)obs_data_get_int(s, "fps");
	if (f->fps < 5)
		f->fps = 5;
	if (was != f->content) {
		pthread_mutex_lock(&R.mx);
		obs_weak_source_t **old = was ? &R.feed_content : &R.feed_cam;
		if (*old && obs_weak_source_references_source(*old, f->ctx)) {
			obs_weak_source_release(*old);
			*old = NULL;
		}
		pthread_mutex_unlock(&R.mx);
	}
	feed_register_role(f);
}

static void *feed_create(obs_data_t *s, obs_source_t *ctx)
{
	struct feed *f = bzalloc(sizeof(*f));
	f->ctx = ctx;
	feed_update(f, s);
	return f;
}

static void feed_destroy(void *data)
{
	struct feed *f = data;
	pthread_mutex_lock(&R.mx);
	obs_weak_source_t **slots[2] = {&R.feed_cam, &R.feed_content};
	for (int i = 0; i < 2; i++)
		if (*slots[i] && obs_weak_source_references_source(*slots[i], f->ctx)) {
			obs_weak_source_release(*slots[i]);
			*slots[i] = NULL;
		}
	pthread_mutex_unlock(&R.mx);
	obs_enter_graphics();
	gs_texrender_destroy(f->tr);
	gs_stagesurface_destroy(f->stage);
	obs_leave_graphics();
	bfree(f);
}

static void feed_defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, "role", "camera");
	obs_data_set_default_int(s, "fps", 30);
}

static obs_properties_t *feed_props(void *u)
{
	UNUSED_PARAMETER(u);
	obs_properties_t *p = obs_properties_create();
	obs_property_t *r = obs_properties_add_list(p, "role", "Uso", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(r, "Mi cámara (gestos, rostro y expresiones)", "camera");
	obs_property_list_add_string(r, "Contenido (para no tapar lo importante)", "content");
	obs_properties_add_int(p, "fps", "Análisis por segundo (cámara)", 5, 30, 1);
	obs_properties_add_text(p, "info",
				"El análisis se hace fuera de OBS (aivc-vision) y solo cuando los gestos o el director están activados en AI Reaction Studio.",
				OBS_TEXT_INFO);
	return p;
}

static void feed_tick(void *data, float seconds)
{
	struct feed *f = data;
	f->t_acc += seconds;
}

static void feed_copy(struct feed *f, const uint8_t *d, uint32_t ls)
{
	aivc_frame_shm *fr = R.fr;
	if (!fr)
		return;
#ifdef _WIN32
	if (f->content) {
		InterlockedIncrement((volatile LONG *)&fr->cseq);
		for (uint32_t y = 0; y < f->sh; y++)
			memcpy(fr->content_rgba + (size_t)y * f->sw * 4, d + (size_t)y * ls, (size_t)f->sw * 4);
		fr->cw = f->sw;
		fr->ch = f->sh;
		fr->cts_ns = os_gettime_ns();
		InterlockedIncrement((volatile LONG *)&fr->cseq);
	} else {
		InterlockedIncrement((volatile LONG *)&fr->seq);
		for (uint32_t y = 0; y < f->sh; y++)
			memcpy(fr->rgba + (size_t)y * f->sw * 4, d + (size_t)y * ls, (size_t)f->sw * 4);
		fr->w = f->sw;
		fr->h = f->sh;
		fr->ts_ns = os_gettime_ns();
		InterlockedIncrement((volatile LONG *)&fr->seq);
	}
#else
	UNUSED_PARAMETER(d);
	UNUSED_PARAMETER(ls);
#endif
}

static void feed_render(void *data, gs_effect_t *effect)
{
	UNUSED_PARAMETER(effect);
	struct feed *f = data;
	obs_source_t *target = obs_filter_get_target(f->ctx);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0, cy = target ? obs_source_get_base_height(target) : 0;
	aivc_frame_shm *fr = R.fr;
	uint32_t need = f->content ? AIVC_WANT_CONTENT : (AIVC_WANT_HANDS | AIVC_WANT_FACE);
	float period = f->content ? 0.5f : 1.0f / (float)f->fps;
	/* solo si alguien lo usa: sin coste cuando los gestos y el director están apagados */
	if (fr && (fr->want & need) && cx && cy && f->t_acc >= period) {
		f->t_acc = 0;
		if (f->staged) {
			uint8_t *d = NULL;
			uint32_t ls = 0;
			if (gs_stagesurface_map(f->stage, &d, &ls)) {
				feed_copy(f, d, ls);
				gs_stagesurface_unmap(f->stage);
			}
			f->staged = false;
		}
		uint32_t maxw = f->content ? AIVC_CONTENT_MAX_W : 640, maxh = f->content ? AIVC_CONTENT_MAX_H : AIVC_FRAME_MAX_H;
		uint32_t w = maxw, h = (uint32_t)((double)maxw * cy / cx);
		if (h > maxh) {
			h = maxh;
			w = (uint32_t)((double)maxh * cx / cy);
		}
		w &= ~1u;
		h &= ~1u;
		if (!f->tr)
			f->tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		if (!f->stage || f->sw != w || f->sh != h) {
			gs_stagesurface_destroy(f->stage);
			f->stage = gs_stagesurface_create(w, h, GS_RGBA);
			f->sw = w;
			f->sh = h;
		}
		gs_texrender_reset(f->tr);
		if (gs_texrender_begin(f->tr, w, h)) {
			struct vec4 clear;
			vec4_zero(&clear);
			gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
			gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
			gs_blend_state_push();
			gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
			obs_source_video_render(target);
			gs_blend_state_pop();
			gs_texrender_end(f->tr);
			gs_stage_texture(f->stage, gs_texrender_get_texture(f->tr));
			f->staged = true;
		}
	}
	obs_source_skip_video_filter(f->ctx);
}

static struct obs_source_info feed_info = {
	.id = "aivc_vision_feed",
	.type = OBS_SOURCE_TYPE_FILTER,
	.output_flags = OBS_SOURCE_VIDEO,
	.get_name = feed_name,
	.create = feed_create,
	.destroy = feed_destroy,
	.update = feed_update,
	.get_defaults = feed_defaults,
	.get_properties = feed_props,
	.video_tick = feed_tick,
	.video_render = feed_render,
};

void aivc_reaction_register(void)
{
	memset(&R, 0, sizeof(R));
	pthread_mutex_init(&R.mx, NULL);
	memset(&J, 0, sizeof(J));
	pthread_mutex_init(&J.mx, NULL);
	R.dir_corner = 3;
	R.layout_idx = -1;
	config_load();
	obs_register_source(&feed_info);
	voice_register(); /* JARVIS AI: fuente de voz nativa y escucha */
	live_vertical_load(); /* Producción en vivo: ¿quedó el lienzo en vertical? */
	R.ready = true;
	/* el panel siempre puede hablar con el plugin (órdenes y estado) */
	shm_init();
	obs_add_tick_callback(aivc_reaction_tick, NULL);
}

void aivc_reaction_unload(void)
{
	if (!R.ready)
		return;
	obs_remove_tick_callback(aivc_reaction_tick, NULL);
	R.ready = false;
	J.exiting = true;
	if (J.cb_added)
		obs_frontend_remove_event_callback(jv_frontend_event, NULL);
	voice_unload();
	engine_stop();
#ifdef _WIN32
	if (R.vjob)
		CloseHandle(R.vjob);
	if (R.st)
		UnmapViewOfFile((void *)R.st);
	if (R.fr)
		UnmapViewOfFile(R.fr);
	if (R.ctl)
		UnmapViewOfFile(R.ctl);
	if (R.live)
		UnmapViewOfFile(R.live);
	HANDLE hs[4] = {R.hstate, R.hframe, R.hctrl, R.hlive};
	for (int i = 0; i < 4; i++)
		if (hs[i])
			CloseHandle(hs[i]);
#endif
	pthread_mutex_lock(&R.mx);
	obs_weak_source_release(R.feed_cam);
	obs_weak_source_release(R.feed_content);
	R.feed_cam = R.feed_content = NULL;
	pthread_mutex_unlock(&R.mx);
	pthread_mutex_destroy(&R.mx);
}
