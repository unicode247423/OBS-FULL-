/* SPDX-License-Identifier: GPL-2.0-or-later — Copyright (c) 2026 Nathanael Diaz — AI Viral Clips */
/*
 * Producción en vivo — Director en Vivo (v0.10)
 *
 * Mientras se graba o se transmite decide el plano (rol de escena), la transición, los memes, los sonidos y los
 * zooms de reacción, con las señales que el plugin ya tiene: nivel de voz del micrófono, audio del escritorio/juego,
 * cara y expresión (motor de visión) y el estado de OBS. La lógica está en shared/live/aivc_live_logic.h (probada
 * sin OBS); aquí solo se leen señales, se aplican decisiones en el hilo de la interfaz y se publica el estado.
 *
 * Independiente de la captura de clips: no guarda ni edita clips. Nunca inicia ni detiene grabaciones o transmisiones.
 * Modo «ensayo»: registra lo que haría sin tocar OBS.
 *
 * Archivos compartidos con el Panel del Creador (carpeta de AI Viral Clips):
 *   live_state.json   estado, señales y últimas decisiones (cada segundo)
 *   live_events.json  memes y sonidos pedidos por el Director (la capa en vivo los muestra/reproduce)
 */
#include "../../shared/live/aivc_live_logic.h"

#define LIVE_OVERLAY "AIVC Capa en vivo"
#define LIVE_LOG 40
#define LIVE_EVS 24

static const char *const LIVE_SCENE_H[LR_COUNT] = {"AIVC · Juego", "AIVC · Cámara", "AIVC · Charla", "AIVC · Pausa"};
static const char *const LIVE_SCENE_V[LR_COUNT] = {"AIVC Vertical · Juego", "AIVC Vertical · Cámara", "AIVC Vertical · Charla",
						   "AIVC Vertical · Pausa"};

static struct {
	bool enabled, act, vertical;
	live_cfg cfg;
	live_state st;
	char roles[LR_COUNT][128], vroles[LR_COUNT][128];
	uint64_t last_step_ns, last_state_ns, last_roles_ns;
	int loud_ticks;
	double last_peak;
	char last_scene[128];
	char expect_scene[128];
	uint64_t expect_until_ns;
	/* cambio pendiente para el hilo de la interfaz */
	pthread_mutex_t mx;
	bool mx_ok;
	char pend_scene[128];
	int pend_tr, pend_ms;
	bool pend;
	/* transición del creador que se restaura tras el cambio */
	char restore_tr[64];
	int restore_ms;
	uint64_t restore_at_ns;
	/* zoom de reacción */
	bool zoom_on;
	struct rectf zoom_orig;
	uint64_t zoom_back_ns;
	/* registro */
	struct {
		double t;
		char text[200];
	} log[LIVE_LOG];
	int log_n;
	struct {
		uint32_t id;
		double t;
		char kind[8], tag[16], reason[120], style[16], phase[8];
	} ev[LIVE_EVS];
	uint32_t ev_seq;
	live_signals sig;
	float mic_db, mic_base, desk_db, desk_base;
	float mic_floor, desk_floor; /* suelo de ruido propio (no la base del detector de clips, que sigue a la voz) */
	bool floor_ok, talk_hold;
	/* efectos de producción (independientes del Director): intro, transiciones propias, cierre */
	bool fx_intro, fx_trans, was_air;
	bool hide_self; /* OBS invisible en sus propias capturas (sin «efecto espejo») */
	uint64_t hide_last_ns;
	char fx_style[16], fx_scene[128], fx_skip[128];
	uint64_t fx_skip_until, apply_at_ns, finish_at_ns;
	uint32_t steps, switches, memes, sounds, zooms;
	double step_us_max, step_us_sum;
} LV;

void aivc_desk_levels(float *short_db, float *base_db); /* aivc-plugin.c */
static bool live_aitum(void);
static int live_overlay_all_scenes(void);
static void live_overlay_in(obs_scene_t *scene, bool vertical, float W, float H);

static double live_now(void) { return os_gettime_ns() / 1e9; }

static void live_log(const char *fmt, ...)
{
	char buf[200];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	int i = LV.log_n % LIVE_LOG;
	LV.log[i].t = live_now();
	snprintf(LV.log[i].text, sizeof(LV.log[i].text), "%s", buf);
	LV.log_n++;
	blog(LOG_INFO, "[ai-viral-clips] Producción en vivo: %s", buf);
}

static const char *live_scene_of(live_role r) { return r == LR_NONE ? "" : LV.vertical ? LV.vroles[r] : LV.roles[r]; }

static live_role live_role_of(const char *scene)
{
	for (int i = 0; i < LR_COUNT; i++)
		if (*scene && strcmp(scene, live_scene_of((live_role)i)) == 0)
			return (live_role)i;
	return LR_NONE;
}

static bool live_scene_exists(const char *name)
{
	if (!*name)
		return false;
	obs_source_t *s = obs_get_source_by_name(name);
	bool ok = s && obs_source_get_type(s) == OBS_SOURCE_TYPE_SCENE;
	obs_source_release(s);
	return ok;
}

/* ---------------------------------------------------------------- configuración (reaction_studio.json → "live") */
static void live_config_load(obs_data_t *d)
{
	if (!LV.mx_ok) {
		pthread_mutex_init(&LV.mx, NULL);
		LV.mx_ok = true;
		live_state_init(&LV.st, live_now());
	}
	live_cfg_defaults(&LV.cfg);
	obs_data_t *l = obs_data_get_obj(d, "live");
	if (!l)
		l = obs_data_create();
	obs_data_set_default_bool(l, "enabled", false);
	obs_data_set_default_string(l, "mode", "ensayo");
	obs_data_set_default_string(l, "profile", "videojuegos");
	obs_data_set_default_bool(l, "only_when_live", true);
	obs_data_set_default_double(l, "min_shot_s", 5);
	obs_data_set_default_double(l, "manual_pause_s", 30);
	obs_data_set_default_double(l, "talk_to_cam_s", 6);
	obs_data_set_default_double(l, "idle_pause_s", 45);
	obs_data_set_default_double(l, "meme_cooldown_s", 45);
	obs_data_set_default_double(l, "sound_cooldown_s", 20);
	obs_data_set_default_bool(l, "memes", true);
	obs_data_set_default_bool(l, "sounds", true);
	obs_data_set_default_bool(l, "reactions", true);
	obs_data_set_default_bool(l, "fx_intro", true);
	obs_data_set_default_bool(l, "hide_self", true);
	obs_data_set_default_bool(l, "fx_trans", true);
	obs_data_set_default_string(l, "fx_trans_style", "auto");
	bool was = LV.enabled;
	LV.enabled = obs_data_get_bool(l, "enabled");
	LV.act = strcmp(obs_data_get_string(l, "mode"), "activo") == 0;
	const char *p = obs_data_get_string(l, "profile");
	LV.cfg.profile = strcmp(p, "podcast") == 0 ? LP_PODCAST : strcmp(p, "noticias") == 0 ? LP_NOTICIAS : strcmp(p, "charla") == 0 ? LP_CHARLA : LP_GAMING;
	LV.cfg.only_when_live = obs_data_get_bool(l, "only_when_live");
	LV.cfg.min_shot_s = (float)obs_data_get_double(l, "min_shot_s");
	LV.cfg.manual_pause_s = (float)obs_data_get_double(l, "manual_pause_s");
	LV.cfg.talk_to_cam_s = (float)obs_data_get_double(l, "talk_to_cam_s");
	LV.cfg.idle_pause_s = (float)obs_data_get_double(l, "idle_pause_s");
	LV.cfg.meme_cooldown_s = (float)obs_data_get_double(l, "meme_cooldown_s");
	LV.cfg.sound_cooldown_s = (float)obs_data_get_double(l, "sound_cooldown_s");
	LV.cfg.memes = obs_data_get_bool(l, "memes");
	LV.cfg.sounds = obs_data_get_bool(l, "sounds");
	LV.cfg.reactions = obs_data_get_bool(l, "reactions");
	LV.fx_intro = obs_data_get_bool(l, "fx_intro");
	LV.hide_self = obs_data_get_bool(l, "hide_self");
	LV.hide_last_ns = 0; /* aplicar ya */
	LV.fx_trans = obs_data_get_bool(l, "fx_trans");
	snprintf(LV.fx_style, sizeof(LV.fx_style), "%s", obs_data_get_string(l, "fx_trans_style"));
	obs_data_t *ro = obs_data_get_obj(l, "roles"), *vo = obs_data_get_obj(l, "vroles");
	for (int i = 0; i < LR_COUNT; i++) {
		const char *a = ro ? obs_data_get_string(ro, LIVE_ROLE_NAMES[i]) : "";
		const char *b = vo ? obs_data_get_string(vo, LIVE_ROLE_NAMES[i]) : "";
		snprintf(LV.roles[i], sizeof(LV.roles[i]), "%s", *a ? a : LIVE_SCENE_H[i]);
		snprintf(LV.vroles[i], sizeof(LV.vroles[i]), "%s", *b ? b : LIVE_SCENE_V[i]);
	}
	obs_data_release(ro);
	obs_data_release(vo);
	obs_data_release(l);
	LV.last_roles_ns = 0;
	if (LV.enabled != was) {
		live_state_init(&LV.st, live_now());
		LV.last_scene[0] = 0;
		live_log(LV.enabled ? (LV.act ? "Director activado" : "Director en ensayo (solo registra)") : "Director desactivado");
	}
}

/* ---------------------------------------------------------------- aplicar en el hilo de la interfaz */
static obs_source_t *live_find_transition(const char *id_or_name)
{
	struct obs_frontend_source_list tl = {0};
	obs_frontend_get_transitions(&tl);
	obs_source_t *f = NULL;
	for (size_t i = 0; i < tl.sources.num && !f; i++) {
		obs_source_t *s = tl.sources.array[i];
		if (strcmp(obs_source_get_unversioned_id(s), id_or_name) == 0 || strcmp(obs_source_get_name(s), id_or_name) == 0)
			f = obs_source_get_ref(s);
	}
	obs_frontend_source_list_free(&tl);
	return f;
}

static void live_ui_apply(void *p)
{
	UNUSED_PARAMETER(p);
	char scene[128];
	int tr, ms;
	pthread_mutex_lock(&LV.mx);
	if (!LV.pend) {
		pthread_mutex_unlock(&LV.mx);
		return;
	}
	snprintf(scene, sizeof(scene), "%s", LV.pend_scene);
	tr = LV.pend_tr;
	ms = LV.pend_ms;
	LV.pend = false;
	pthread_mutex_unlock(&LV.mx);
	obs_source_t *sc = jv_find_scene(scene);
	if (!sc)
		return;
	obs_source_t *cur = obs_frontend_get_current_transition();
	obs_source_t *want = live_find_transition(tr == LT_CUT ? "cut_transition" : "fade_transition");
	if (cur && !LV.restore_tr[0]) { /* la transición del creador vuelve después */
		snprintf(LV.restore_tr, sizeof(LV.restore_tr), "%s", obs_source_get_name(cur));
		LV.restore_ms = obs_frontend_get_transition_duration();
	}
	if (want && want != cur)
		obs_frontend_set_current_transition(want);
	if (tr == LT_FADE && ms > 0)
		obs_frontend_set_transition_duration(ms);
	if (obs_frontend_preview_program_mode_active()) {
		obs_frontend_set_current_preview_scene(sc);
		obs_frontend_preview_program_trigger_transition();
	} else
		obs_frontend_set_current_scene(sc);
	LV.restore_at_ns = os_gettime_ns() + (uint64_t)(ms + 400) * 1000000ULL;
	obs_source_release(want);
	obs_source_release(cur);
	obs_source_release(sc);
}

static void live_ui_restore(void *p)
{
	UNUSED_PARAMETER(p);
	if (!LV.restore_tr[0])
		return;
	obs_source_t *t = live_find_transition(LV.restore_tr);
	if (t)
		obs_frontend_set_current_transition(t);
	obs_frontend_set_transition_duration(LV.restore_ms);
	obs_source_release(t);
	LV.restore_tr[0] = 0;
}

/* ---------------------------------------------------------------- publicación para el panel y la capa */
static void live_emit_fx(const char *kind, const char *tag, const char *reason, const char *style, const char *phase)
{
	int i = LV.ev_seq % LIVE_EVS;
	LV.ev_seq++;
	LV.ev[i].id = LV.ev_seq;
	LV.ev[i].t = live_now();
	snprintf(LV.ev[i].kind, sizeof(LV.ev[i].kind), "%s", kind);
	snprintf(LV.ev[i].tag, sizeof(LV.ev[i].tag), "%s", tag);
	snprintf(LV.ev[i].reason, sizeof(LV.ev[i].reason), "%s", reason);
	snprintf(LV.ev[i].style, sizeof(LV.ev[i].style), "%s", style ? style : "");
	snprintf(LV.ev[i].phase, sizeof(LV.ev[i].phase), "%s", phase ? phase : "");
	obs_data_t *d = obs_data_create();
	obs_data_set_int(d, "seq", LV.ev_seq);
	obs_data_array_t *a = obs_data_array_create();
	uint32_t from = LV.ev_seq > LIVE_EVS ? LV.ev_seq - LIVE_EVS + 1 : 1;
	for (uint32_t id = from; id <= LV.ev_seq; id++) {
		int k = (id - 1) % LIVE_EVS;
		if (LV.ev[k].id != id)
			continue;
		obs_data_t *e = obs_data_create();
		obs_data_set_int(e, "id", id);
		obs_data_set_double(e, "t", LV.ev[k].t);
		obs_data_set_string(e, "kind", LV.ev[k].kind);
		obs_data_set_string(e, "tag", LV.ev[k].tag);
		obs_data_set_string(e, "reason", LV.ev[k].reason);
		obs_data_set_string(e, "style", LV.ev[k].style);
		obs_data_set_string(e, "phase", LV.ev[k].phase);
		obs_data_array_push_back(a, e);
		obs_data_release(e);
	}
	obs_data_set_array(d, "events", a);
	obs_data_array_release(a);
	char *path = aivc_shared_path("live_events.json");
	if (path)
		obs_data_save_json_safe(d, path, "tmp", NULL);
	bfree(path);
	obs_data_release(d);
}

static void live_emit(const char *kind, const char *tag, const char *reason) { live_emit_fx(kind, tag, reason, NULL, NULL); }

/* estilo de transición: el del creador, o automático según el plano de destino */
static const char *live_trans_style(live_role to)
{
	if (strcmp(LV.fx_style, "auto") != 0 && *LV.fx_style)
		return LV.fx_style;
	switch (to) {
	case LR_CAMARA:
		return "zoom";
	case LR_PAUSA:
		return "cortina";
	case LR_CHARLA:
		return "destello";
	default:
		return "barrido";
	}
}

static void live_write_state(void)
{
	obs_data_t *d = obs_data_create();
	obs_data_set_bool(d, "enabled", LV.enabled);
	obs_data_set_string(d, "mode", LV.act ? "activo" : "ensayo");
	obs_data_set_bool(d, "vertical", LV.vertical);
	obs_data_set_bool(d, "aitum", live_aitum());
	obs_data_set_bool(d, "fx_intro", LV.fx_intro);
	obs_data_set_bool(d, "hide_self", LV.hide_self);
	obs_data_set_bool(d, "fx_trans", LV.fx_trans);
	obs_data_set_bool(d, "live", LV.sig.live);
	obs_data_set_string(d, "scene", J.scene);
	obs_data_set_string(d, "role", LV.st.role == LR_NONE ? "" : LIVE_ROLE_NAMES[LV.st.role]);
	obs_data_set_double(d, "manual_left", LV.st.manual_until > live_now() ? LV.st.manual_until - live_now() : 0);
	obs_data_t *r = obs_data_create();
	for (int i = 0; i < LR_COUNT; i++) {
		obs_data_t *x = obs_data_create();
		obs_data_set_string(x, "scene", live_scene_of((live_role)i));
		obs_data_set_bool(x, "exists", LV.cfg.has_role[i]);
		obs_data_set_obj(r, LIVE_ROLE_NAMES[i], x);
		obs_data_release(x);
	}
	obs_data_set_obj(d, "roles", r);
	obs_data_release(r);
	obs_data_t *s = obs_data_create();
	obs_data_set_bool(s, "talking", LV.sig.talking);
	obs_data_set_double(s, "content", LV.sig.content);
	obs_data_set_bool(s, "vision", LV.sig.vision);
	obs_data_set_bool(s, "face", LV.sig.face);
	obs_data_set_double(s, "smile", LV.sig.smile);
	obs_data_set_double(s, "surprise", LV.sig.surprise);
	obs_data_set_double(s, "mic_db", LV.mic_db);
	obs_data_set_double(s, "mic_base_db", LV.mic_base);
	obs_data_set_double(s, "mic_floor_db", LV.mic_floor);
	obs_data_set_double(s, "desk_floor_db", LV.desk_floor);
	obs_data_set_double(s, "desk_db", LV.desk_db);
	obs_data_set_double(s, "desk_base_db", LV.desk_base);
	obs_data_set_double(s, "talk_s", LV.st.talk_s);
	obs_data_set_double(s, "quiet_s", LV.st.quiet_s);
	obs_data_set_double(s, "idle_s", LV.st.idle_s);
	obs_data_set_obj(d, "signals", s);
	obs_data_release(s);
	obs_data_t *m = obs_data_create();
	obs_data_set_int(m, "steps", LV.steps);
	obs_data_set_int(m, "switches", LV.switches);
	obs_data_set_int(m, "memes", LV.memes);
	obs_data_set_int(m, "sounds", LV.sounds);
	obs_data_set_int(m, "zooms", LV.zooms);
	obs_data_set_double(m, "step_us_avg", LV.steps ? LV.step_us_sum / LV.steps : 0);
	obs_data_set_double(m, "step_us_max", LV.step_us_max);
	obs_data_set_obj(d, "metrics", m);
	obs_data_release(m);
	obs_data_array_t *a = obs_data_array_create();
	int n = LV.log_n < LIVE_LOG ? LV.log_n : LIVE_LOG;
	for (int k = 0; k < n; k++) {
		int i = (LV.log_n - 1 - k) % LIVE_LOG;
		obs_data_t *e = obs_data_create();
		obs_data_set_double(e, "t", LV.log[i].t);
		obs_data_set_string(e, "text", LV.log[i].text);
		obs_data_array_push_back(a, e);
		obs_data_release(e);
	}
	obs_data_set_array(d, "log", a);
	obs_data_array_release(a);
	obs_data_set_double(d, "now", live_now());
	char *path = aivc_shared_path("live_state.json");
	if (path)
		obs_data_save_json_safe(d, path, "tmp", NULL);
	bfree(path);
	obs_data_release(d);
}

/* «Terminar con despedida»: la capa muestra el cierre y, al acabar, se detiene lo que esté activo */
static void live_ui_finish(void *p)
{
	UNUSED_PARAMETER(p);
	if (obs_frontend_recording_active())
		obs_frontend_recording_stop();
	if (obs_frontend_streaming_active())
		obs_frontend_streaming_stop();
	live_log("cierre terminado: grabación/transmisión detenida");
}

/* ---------------------------------------------------------------- bucle (hilo de vídeo; barato) */

/*
 * «OBS no se graba a sí mismo»: marca las ventanas de OBS (principal, proyectores, paneles sueltos y diálogos) con
 * WDA_EXCLUDEFROMCAPTURE. La captura de pantalla de OBS, la de Windows y las de otros programas las ven como si no
 * estuvieran, así desaparece el efecto espejo al capturar el monitor donde está OBS. Windows 10 2004 o posterior.
 * Se puede desactivar desde el panel (WDA_NONE).
 */
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif
static int g_hide_changed;
static BOOL CALLBACK live_hide_enum(HWND h, LPARAM on)
{
	DWORD pid = 0;
	GetWindowThreadProcessId(h, &pid);
	if (pid != GetCurrentProcessId() || !IsWindowVisible(h))
		return TRUE;
	DWORD cur = 0;
	GetWindowDisplayAffinity(h, &cur);
	DWORD want = on ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE;
	if (cur != want && SetWindowDisplayAffinity(h, want))
		g_hide_changed++;
	return TRUE;
}
static void live_ui_hide(void *p)
{
	bool on = p != NULL;
	g_hide_changed = 0;
	EnumWindows(live_hide_enum, (LPARAM)on);
	if (g_hide_changed)
		blog(LOG_INFO, "[ai-viral-clips] OBS %s sus propias capturas (%d ventana/s)", on ? "invisible en" : "visible otra vez en",
		     g_hide_changed);
}

static void live_tick(uint64_t t)
{
	if (t - LV.hide_last_ns > 2000000000ULL) { /* ventanas nuevas (proyectores, diálogos) cada 2 s */
		LV.hide_last_ns = t;
		obs_queue_task(OBS_TASK_UI, live_ui_hide, LV.hide_self ? (void *)1 : NULL, false);
	}
	if (!LV.mx_ok)
		return;
	obs_sceneitem_t *cam = NULL;
	/* restaurar la transición del creador y deshacer el zoom aunque el Director se apague */
	if (LV.restore_tr[0] && LV.restore_at_ns && t > LV.restore_at_ns) {
		LV.restore_at_ns = 0;
		obs_queue_task(OBS_TASK_UI, live_ui_restore, NULL, false);
	}
	if (LV.zoom_on && t > LV.zoom_back_ns) { /* fin del zoom de reacción */
		LV.zoom_on = false;
		char cn[128];
		cam_name(cn, sizeof(cn));
		cam = scene_item(cn);
		if (cam) {
			set_item_rect(cam, LV.zoom_orig);
			R.cur = R.tgt = R.last_set = LV.zoom_orig;
			obs_sceneitem_release(cam);
			cam = NULL;
		}
	}
	if (t - LV.last_state_ns > 1000000000ULL) {
		LV.last_state_ns = t;
		if (LV.enabled || LV.log_n)
			live_write_state();
	}
	/* ---- efectos de producción: funcionan aunque el Director esté apagado ---- */
	bool on_air = J.obs_rec || J.obs_stream;
	if (on_air && !LV.was_air && LV.fx_intro)
		live_emit_fx("intro", "intro", "empieza la grabación o la transmisión", "intro", "cover");
	if (on_air && !LV.was_air && LV.fx_intro)
		live_log("intro de apertura en la grabación o transmisión");
	LV.was_air = on_air;
	if (LV.apply_at_ns && t >= LV.apply_at_ns) { /* cambio del Director: la transición ya tapa la pantalla */
		LV.apply_at_ns = 0;
		obs_queue_task(OBS_TASK_UI, live_ui_apply, NULL, false);
	}
	if (LV.finish_at_ns && t >= LV.finish_at_ns) { /* «Terminar con despedida» */
		LV.finish_at_ns = 0;
		obs_queue_task(OBS_TASK_UI, live_ui_finish, NULL, false);
	}
	if (strcmp(J.scene, LV.fx_scene) != 0) {
		bool skip = *LV.fx_skip && strcmp(J.scene, LV.fx_skip) == 0 && t < LV.fx_skip_until;
		if (*LV.fx_scene && *J.scene && on_air && LV.fx_trans && !skip) /* cambio a mano: la transición revela la escena */
			live_emit_fx("trans", "transiciones", "cambio de escena", live_trans_style(live_role_of(J.scene)), "reveal");
		snprintf(LV.fx_scene, sizeof(LV.fx_scene), "%s", J.scene);
		if (skip)
			LV.fx_skip[0] = 0;
	}
	if (!LV.enabled || t - LV.last_step_ns < 250000000ULL)
		return;
	uint64_t t0 = os_gettime_ns();
	double now = t / 1e9, dt = LV.last_step_ns ? (t - LV.last_step_ns) / 1e9 : 0.25;
	if (dt > 1.0)
		dt = 0.25;
	LV.last_step_ns = t;

	/* roles que existen (cada 2 s) */
	if (t - LV.last_roles_ns > 2000000000ULL) {
		LV.last_roles_ns = t;
		for (int i = 0; i < LR_COUNT; i++)
			LV.cfg.has_role[i] = live_scene_exists(live_scene_of((live_role)i));
	}

	/* escena actual: ¿la puso el Director o el creador? */
	if (strcmp(J.scene, LV.last_scene) != 0) {
		live_role r = live_role_of(J.scene);
		bool ours = *LV.expect_scene && strcmp(J.scene, LV.expect_scene) == 0 && t < LV.expect_until_ns;
		if (ours || !*LV.last_scene)
			live_applied(&LV.st, r, now);
		else {
			live_manual(&LV.st, r, now, &LV.cfg);
			live_log("cambiaste a «%s» a mano: el Director se aparta %.0f s", J.scene, LV.cfg.manual_pause_s);
		}
		snprintf(LV.last_scene, sizeof(LV.last_scene), "%s", J.scene);
		LV.expect_scene[0] = 0;
	}

	/* señales */
	live_signals g = {0};
	g.live = J.obs_rec || J.obs_stream;
	aivc_mic_levels(&LV.mic_db, &LV.mic_base);
	aivc_desk_levels(&LV.desk_db, &LV.desk_base);
	/* suelo de ruido: baja rápido, sube muy despacio (~0,3 dB/s) → la voz siempre queda por encima */
	if (!LV.floor_ok) {
		LV.mic_floor = LV.mic_db < -40.0f ? LV.mic_db : -60.0f;
		LV.desk_floor = LV.desk_db < -40.0f ? LV.desk_db : -60.0f;
		LV.floor_ok = true;
	}
	LV.mic_floor = LV.mic_db < LV.mic_floor ? LV.mic_floor + (LV.mic_db - LV.mic_floor) * 0.35f : LV.mic_floor + 0.08f;
	LV.desk_floor = LV.desk_db < LV.desk_floor ? LV.desk_floor + (LV.desk_db - LV.desk_floor) * 0.35f : LV.desk_floor + 0.08f;
	if (LV.mic_floor < -75.0f)
		LV.mic_floor = -75.0f;
	if (LV.desk_floor < -75.0f)
		LV.desk_floor = -75.0f;
	/* voz: claramente sobre el ruido; con histéresis para no cortar entre palabras */
	float over = LV.mic_db - LV.mic_floor;
	LV.talk_hold = LV.talk_hold ? (over > 6.0f && LV.mic_db > -56.0f) : (over > 10.0f && LV.mic_db > -52.0f);
	g.talking = LV.talk_hold;
	float rel = (LV.desk_db - LV.desk_floor) / 18.0f, ab = (LV.desk_db + 55.0f) / 35.0f;
	rel = rel < 0 ? 0 : rel > 1 ? 1 : rel;
	ab = ab < 0 ? 0 : ab > 1 ? 1 : ab;
	g.content = 0.6f * rel + 0.4f * ab;
	/* pico de emoción propio (independiente de la captura de clips): voz muy por encima de su base ≥ 0,5 s */
	/* grito/risa: muy por encima de tu voz normal (base lenta) y del ruido */
	bool loud = LV.mic_db > (LV.mic_base > LV.mic_floor + 10.0f ? LV.mic_base : LV.mic_floor + 10.0f) + 12.0f && LV.mic_db > -30.0f;
	LV.loud_ticks = loud ? LV.loud_ticks + 1 : 0;
	if (LV.loud_ticks >= 2 && now - LV.last_peak > 8.0) {
		g.peak = true;
		float lv = (LV.mic_db - LV.mic_base - 14.0f) / 16.0f + 0.5f;
		g.peak_level = lv < 0 ? 0 : lv > 1 ? 1 : lv;
		LV.last_peak = now;
		LV.loud_ticks = 0;
	}
	if (R.st && R.st->magic == AIVC_VISION_MAGIC) {
		uint32_t s0 = R.st->seq;
		if (!(s0 & 1) && os_gettime_ns() - R.st->updated_ns < 1500000000ULL) {
			g.vision = R.st->status == 1;
			g.face = R.st->face_present != 0;
			g.smile = R.st->smile;
			g.surprise = R.st->surprise;
			g.anger = R.st->expr[0];
		}
	}
	LV.sig = g;

	live_decision d;
	live_step(&LV.cfg, &LV.st, &g, now, dt, &d);
	LV.steps++;
	const char *pre = LV.act ? "" : "(ensayo) ";
	if (d.sound && strcmp(d.emotion, "saludo") == 0 && LV.fx_intro) {
		/* la intro de apertura ya lleva su sonido */
	} else if (d.sound && strcmp(d.emotion, "saludo") == 0) {
		LV.sounds++;
		live_log("%ssonido de saludo: %s", pre, d.reason);
		if (LV.act)
			live_emit("sound", "saludo", d.reason);
	} else {
		if (d.meme) {
			LV.memes++;
			live_log("%smeme «%s»: %s", pre, d.emotion, d.reason);
			if (LV.act)
				live_emit("meme", d.emotion, d.reason);
		}
		if (d.sound) {
			LV.sounds++;
			live_log("%ssonido «%s»: %s", pre, d.emotion, d.reason);
			if (LV.act)
				live_emit("sound", d.emotion, d.reason);
		}
	}
	if (d.zoom && !LV.zoom_on && !R.animating) {
		char cn[128];
		cam_name(cn, sizeof(cn));
		cam = scene_item(cn);
	}
	if (d.zoom && cam) {
		LV.zooms++;
		if (LV.act) {
			struct rectf r = item_rect(cam), z = r;
			z.w = r.w * 1.12f;
			z.h = r.h * 1.12f;
			z.x = r.x - (z.w - r.w) / 2;
			z.y = r.y - (z.h - r.h) / 2;
			LV.zoom_orig = r;
			LV.zoom_on = true;
			LV.zoom_back_ns = t + 650000000ULL;
			set_item_rect(cam, z); /* golpe de zoom instantáneo; vuelve a los 0,65 s */
			R.cur = R.tgt = R.last_set = z;
			live_log("zoom de reacción en la cámara");
		}
		obs_sceneitem_release(cam);
		cam = NULL;
	}
	if (d.switch_to != LR_NONE) {
		const char *sc = live_scene_of(d.switch_to);
		LV.switches++;
		live_log("%s%s → «%s» (%s%s): %s", pre, LIVE_ROLE_LABELS[d.switch_to], sc, d.transition == LT_CUT ? "corte" : "fundido",
			 d.transition == LT_FADE ? "" : "", d.reason);
		live_applied(&LV.st, d.switch_to, now); /* en ensayo, el estado simula el cambio */
		if (LV.act) {
			pthread_mutex_lock(&LV.mx);
			snprintf(LV.pend_scene, sizeof(LV.pend_scene), "%s", sc);
			LV.pend_tr = d.transition;
			LV.pend_ms = d.transition_ms;
			LV.pend = true;
			pthread_mutex_unlock(&LV.mx);
			snprintf(LV.expect_scene, sizeof(LV.expect_scene), "%s", sc);
			LV.expect_until_ns = t + 5000000000ULL;
			if (LV.fx_trans && LV.sig.live) {
				/* transición propia: la capa tapa la pantalla y el corte ocurre debajo, en su punto máximo */
				pthread_mutex_lock(&LV.mx);
				LV.pend_tr = LT_CUT;
				pthread_mutex_unlock(&LV.mx);
				live_emit_fx("trans", "transiciones", d.reason, live_trans_style(d.switch_to), "cover");
				snprintf(LV.fx_skip, sizeof(LV.fx_skip), "%s", sc);
				LV.fx_skip_until = t + 3000000000ULL;
				LV.apply_at_ns = t + 450000000ULL;
			} else
				obs_queue_task(OBS_TASK_UI, live_ui_apply, NULL, false);
		}
	}
	double us = (os_gettime_ns() - t0) / 1000.0;
	LV.step_us_sum += us;
	if (us > LV.step_us_max)
		LV.step_us_max = us;
}

/* ---------------------------------------------------------------- escenas por rol y modo vertical (hilo de la interfaz) */
struct live_find_ctx {
	const char *const *ids;
	char name[128];
};
static bool live_find_cb(void *p, obs_source_t *s)
{
	struct live_find_ctx *c = p;
	const char *id = obs_source_get_unversioned_id(s);
	for (int i = 0; c->ids[i]; i++)
		if (strcmp(id, c->ids[i]) == 0) {
			snprintf(c->name, sizeof(c->name), "%s", obs_source_get_name(s));
			return false;
		}
	return true;
}
static void live_content_name(char *out, size_t n)
{
	if (*R.content_source) {
		snprintf(out, n, "%s", R.content_source);
		return;
	}
	static const char *const ids[] = {"game_capture", "monitor_capture", "window_capture", "display_capture", "xshm_input",
					  "screen_capture", NULL};
	struct live_find_ctx c = {ids, ""};
	obs_enum_sources(live_find_cb, &c);
	snprintf(out, n, "%s", c.name);
}
static void live_cam_name(char *out, size_t n)
{
	if (*R.cam_source) {
		snprintf(out, n, "%s", R.cam_source);
		return;
	}
	char dev[128] = "";
	obs_enum_sources(find_capture_device, dev);
	snprintf(out, n, "%s", dev);
}

/* añade una fuente a la escena ocupando el rectángulo (cover = recorta para llenar) */
static bool live_add(obs_scene_t *scene, const char *name, float x, float y, float w, float h, bool cover)
{
	if (!*name)
		return false;
	obs_source_t *src = obs_get_source_by_name(name);
	if (!src)
		return false;
	obs_sceneitem_t *it = obs_scene_add(scene, src);
	if (it) {
		struct obs_transform_info ti;
		obs_sceneitem_get_info2(it, &ti);
		ti.pos.x = x;
		ti.pos.y = y;
		ti.rot = 0;
		ti.alignment = OBS_ALIGN_LEFT | OBS_ALIGN_TOP;
		ti.bounds_type = cover ? OBS_BOUNDS_SCALE_OUTER : OBS_BOUNDS_SCALE_INNER;
		ti.bounds_alignment = OBS_ALIGN_CENTER;
		ti.bounds.x = w;
		ti.bounds.y = h;
		ti.crop_to_bounds = cover;
		obs_sceneitem_set_info2(it, &ti);
	}
	obs_source_release(src);
	return it != NULL;
}

static obs_source_t *live_get_or_create(const char *id, const char *name, obs_data_t *st)
{
	obs_source_t *s = obs_get_source_by_name(name);
	if (!s)
		s = obs_source_create(id, name, st, NULL);
	return s;
}

static void live_overlay_in(obs_scene_t *scene, bool vertical, float W, float H)
{
	const char *name = vertical ? LIVE_OVERLAY " (vertical)" : LIVE_OVERLAY;
	if (obs_scene_find_source(scene, name)) {
		obs_sceneitem_t *it = obs_scene_find_source(scene, name);
		obs_sceneitem_set_order(it, OBS_ORDER_MOVE_TOP);
		return;
	}
	obs_data_t *st = obs_data_create();
	obs_data_set_string(st, "url", vertical ? "http://127.0.0.1:17860/web/live-overlay.html?v=1" : "http://127.0.0.1:17860/web/live-overlay.html");
	obs_data_set_int(st, "width", (int)W);
	obs_data_set_int(st, "height", (int)H);
	obs_data_set_int(st, "fps", 30);
	obs_data_set_bool(st, "fps_custom", true);
	obs_data_set_bool(st, "reroute_audio", true); /* los sonidos entran en la grabación y la transmisión */
	obs_data_set_bool(st, "shutdown", false);
	obs_data_set_bool(st, "restart_when_active", false);
	obs_source_t *b = live_get_or_create("browser_source", name, st);
	obs_data_release(st);
	if (b) {
		obs_source_set_monitoring_type(b, OBS_MONITORING_TYPE_MONITOR_AND_OUTPUT); /* el creador también los oye */
		obs_source_release(b);
		live_add(scene, name, 0, 0, W, H, false);
		obs_sceneitem_t *it = obs_scene_find_source(scene, name);
		if (it)
			obs_sceneitem_set_order(it, OBS_ORDER_MOVE_TOP);
	}
}

/* crea las escenas de los roles que falten (las existentes no se tocan, salvo añadir la capa en vivo encima) */
static bool live_prepare(bool vertical, char *why, size_t wsz)
{
	struct obs_video_info ovi;
	obs_get_video_info(&ovi);
	float W = vertical ? 1080.0f : (float)ovi.base_width, H = vertical ? 1920.0f : (float)ovi.base_height;
	char content[128], camn[128];
	live_content_name(content, sizeof(content));
	live_cam_name(camn, sizeof(camn));
	int created = 0;
	for (int r = 0; r < LR_COUNT; r++) {
		const char *name = vertical ? LV.vroles[r] : LV.roles[r];
		obs_source_t *sc = jv_find_scene(name);
		bool fresh = !sc;
		if (!sc) {
			obs_scene_t *ns = obs_scene_create(name);
			if (!ns)
				continue;
			sc = obs_source_get_ref(obs_scene_get_source(ns));
			obs_scene_release(ns);
		}
		obs_scene_t *scene = obs_scene_from_source(sc);
		if (fresh)
			created++;
		if (fresh && vertical && r != LR_PAUSA) {
			/* vertical: escena vacía (solo la capa en vivo); el creador coloca sus elementos */
		} else if (fresh) {
			if (r == LR_JUEGO) {
				if (vertical) {
					live_add(scene, camn, 0, 0, W, H * 0.40f, true);
					live_add(scene, content, 0, H * 0.40f, W, H * 0.60f, true);
				} else {
					live_add(scene, content, 0, 0, W, H, true);
					live_add(scene, camn, W * 0.70f, H * 0.64f, W * 0.27f, H * 0.32f, false);
				}
			} else if (r == LR_CAMARA) {
				live_add(scene, camn, 0, 0, W, H, true);
			} else if (r == LR_CHARLA) {
				if (vertical) {
					live_add(scene, content, 0, 0, W, H * 0.5f, true);
					live_add(scene, camn, 0, H * 0.5f, W, H * 0.5f, true);
				} else {
					live_add(scene, content, 0, 0, W * 0.62f, H, true);
					live_add(scene, camn, W * 0.62f, 0, W * 0.38f, H, true);
				}
			} else if (r == LR_PAUSA) {
				obs_data_t *cs = obs_data_create();
				obs_data_set_int(cs, "color", 0xFF1E1712);
				obs_data_set_int(cs, "width", (int)W);
				obs_data_set_int(cs, "height", (int)H);
				obs_source_t *bg = live_get_or_create("color_source", vertical ? "AIVC Fondo pausa (vertical)" : "AIVC Fondo pausa", cs);
				obs_data_release(cs);
				if (bg) {
					live_add(scene, obs_source_get_name(bg), 0, 0, W, H, false);
					obs_source_release(bg);
				}
				obs_data_t *ts = obs_data_create();
				obs_data_set_string(ts, "text", "Volvemos enseguida");
				obs_data_t *font = obs_data_create();
				obs_data_set_string(font, "face", "Arial");
				obs_data_set_int(font, "size", vertical ? 96 : 110);
				obs_data_set_int(font, "flags", 1);
				obs_data_set_obj(ts, "font", font);
				obs_data_release(font);
				obs_source_t *tx = live_get_or_create("text_gdiplus", "AIVC Texto pausa", ts);
				if (!tx)
					tx = live_get_or_create("text_ft2_source", "AIVC Texto pausa", ts);
				obs_data_release(ts);
				if (tx) {
					live_add(scene, obs_source_get_name(tx), W * 0.1f, H * 0.42f, W * 0.8f, H * 0.16f, false);
					obs_source_release(tx);
				}
			}
		}
		live_overlay_in(scene, vertical, W, H);
		obs_source_release(sc);
	}
	LV.last_roles_ns = 0;
	snprintf(why, wsz, "%s: %d escena(s) nueva(s)%s%s%s", vertical ? "escenas verticales listas" : "escenas de producción listas", created,
		 *camn ? "" : " (sin cámara: elígela en el panel)", *content ? "" : " (sin fuente de contenido)",
		 " con la capa en vivo encima");
	live_log("%s", why);
	return true;
}

static char *live_backup_path(void) { return obs_module_config_path("live_video_backup.json"); }

#define LIVE_VCOLL "AIVC Vertical"
bool aivc_ring_pause(void); /* aivc-plugin.c */
void aivc_ring_resume(void);

static bool live_aitum(void) { return obs_get_module("vertical-canvas") != NULL; }

static void live_vertical_load(void)
{
	char *p = live_backup_path();
	obs_data_t *d = p ? obs_data_create_from_json_file(p) : NULL;
	bfree(p);
	LV.vertical = d && obs_data_get_bool(d, "vertical");
	obs_data_release(d);
	struct obs_video_info ovi;
	if (LV.vertical && obs_get_video_info(&ovi) && (ovi.base_width > ovi.base_height))
		LV.vertical = false; /* el creador cambió el lienzo en los ajustes de OBS */
	if (live_aitum())
		blog(LOG_INFO, "[ai-viral-clips] Producción en vivo: Aitum Vertical detectado (su lienzo vertical sigue disponible aparte)");
}

static bool live_has_collection(const char *name)
{
	char **l = obs_frontend_get_scene_collections();
	bool ok = false;
	for (char **i = l; i && *i && !ok; i++)
		ok = strcmp(*i, name) == 0;
	bfree(l);
	return ok;
}

/* fija el lienzo del perfil y lo aplica; devuelve false si OBS no pudo (alguna salida sigue activa) */
static bool live_set_canvas(config_t *pc, uint64_t bx, uint64_t by, uint64_t ox, uint64_t oy)
{
	config_set_uint(pc, "Video", "BaseCX", bx);
	config_set_uint(pc, "Video", "BaseCY", by);
	config_set_uint(pc, "Video", "OutputCX", ox);
	config_set_uint(pc, "Video", "OutputCY", oy);
	config_save_safe(pc, "tmp", NULL);
	obs_frontend_reset_video();
	struct obs_video_info ovi;
	return obs_get_video_info(&ovi) && ovi.base_width == bx && ovi.base_height == by;
}

/*
 * Modo vertical = un MARCO 9:16 limpio. Usa una colección de escenas propia («AIVC Vertical») para que las escenas
 * horizontales no se deformen ni aparezcan con bordes negros; ahí el creador coloca sus propios elementos (no se
 * auto-coloca nada). Al volver se restauran el lienzo y la colección horizontal tal como estaban.
 */
static bool live_vertical(bool on, char *why, size_t wsz)
{
	if (J.obs_rec || J.obs_stream) {
		snprintf(why, wsz, "no se cambia el formato mientras grabas o transmites");
		return false;
	}
	if (on == LV.vertical) {
		snprintf(why, wsz, on ? "ya estás en vertical 9:16" : "ya estás en horizontal");
		return true;
	}
	config_t *pc = obs_frontend_get_profile_config();
	if (!pc) {
		snprintf(why, wsz, "no hay perfil de OBS");
		return false;
	}
	char *p = live_backup_path();
	obs_data_t *b = p ? obs_data_create_from_json_file(p) : NULL;
	if (!b)
		b = obs_data_create();
	if (on) { /* guardar lienzo y colección horizontales */
		obs_data_set_int(b, "BaseCX", config_get_uint(pc, "Video", "BaseCX"));
		obs_data_set_int(b, "BaseCY", config_get_uint(pc, "Video", "BaseCY"));
		obs_data_set_int(b, "OutputCX", config_get_uint(pc, "Video", "OutputCX"));
		obs_data_set_int(b, "OutputCY", config_get_uint(pc, "Video", "OutputCY"));
		char *cur = obs_frontend_get_current_scene_collection();
		if (cur && strcmp(cur, LIVE_VCOLL) != 0)
			obs_data_set_string(b, "collection", cur);
		bfree(cur);
	} else if (!obs_data_get_int(b, "BaseCX")) {
		snprintf(why, wsz, "no hay un lienzo horizontal guardado");
		obs_data_release(b);
		bfree(p);
		return false;
	}
	bool ring = aivc_ring_pause(); /* sin esto OBS responde «Tried to reset when already active» */
	bool ok = on ? live_set_canvas(pc, 1080, 1920, 1080, 1920)
		     : live_set_canvas(pc, obs_data_get_int(b, "BaseCX"), obs_data_get_int(b, "BaseCY"), obs_data_get_int(b, "OutputCX"),
				       obs_data_get_int(b, "OutputCY"));
	if (!ok) {
		if (ring)
			aivc_ring_resume();
		snprintf(why, wsz, "OBS no pudo cambiar el lienzo: apaga la cámara virtual o el búfer de repetición de OBS y repite");
		live_log("%s", why);
		obs_data_release(b);
		bfree(p);
		return false;
	}
	if (on) {
		if (live_has_collection(LIVE_VCOLL))
			obs_frontend_set_current_scene_collection(LIVE_VCOLL);
		else
			obs_frontend_add_scene_collection(LIVE_VCOLL); /* colección nueva y vacía: solo el marco 9:16 */
		live_overlay_all_scenes(); /* capa transparente de efectos (intro, transiciones, memes); nada más */
	} else {
		const char *hc = obs_data_get_string(b, "collection");
		if (*hc && live_has_collection(hc))
			obs_frontend_set_current_scene_collection(hc);
	}
	LV.vertical = on;
	obs_data_set_bool(b, "vertical", on);
	if (p)
		obs_data_save_json_safe(b, p, "tmp", NULL);
	obs_data_release(b);
	bfree(p);
	if (ring)
		aivc_ring_resume(); /* el búfer vuelve con la nueva resolución */
	struct obs_video_info ovi;
	obs_get_video_info(&ovi);
	snprintf(why, wsz, "%s: lienzo %ux%u%s", on ? "marco vertical 9:16 (colección «" LIVE_VCOLL "»; coloca ahí tus elementos)" : "de vuelta a horizontal",
		 ovi.base_width, ovi.base_height, on && live_aitum() ? "; también tienes Aitum Vertical" : "");
	live_log("%s", why);
	LV.last_roles_ns = 0;
	return true;
}

static int live_overlay_all_scenes(void)
{
	struct obs_frontend_source_list sl = {0};
	obs_frontend_get_scenes(&sl);
	struct obs_video_info ovi;
	obs_get_video_info(&ovi);
	bool vert = ovi.base_height > ovi.base_width;
	int n = 0;
	for (size_t i = 0; i < sl.sources.num; i++) {
		obs_scene_t *sc = obs_scene_from_source(sl.sources.array[i]);
		if (sc) {
			live_overlay_in(sc, vert, (float)ovi.base_width, (float)ovi.base_height);
			n++;
		}
	}
	obs_frontend_source_list_free(&sl);
	return n;
}

/* acciones de texto (panel, JARVIS, gestos) — se ejecutan en el hilo de la interfaz desde jv_run */
static bool live_run_action(uint32_t id, const char *a, float lat)
{
	char why[200];
	if (strcmp(a, "live_prepare") == 0 || strcmp(a, "live_prepare_vertical") == 0) {
		bool ok = live_prepare(a[12] == '_', why, sizeof(why));
		jv_log(id, NULL, a, NULL, ok ? JVS_OK : JVS_FAIL, why, lat);
		return true;
	}
	if (strcmp(a, "vertical_on") == 0 || strcmp(a, "vertical_off") == 0) {
		bool ok = live_vertical(a[10] == 'n', why, sizeof(why));
		jv_log(id, NULL, a, NULL, ok ? JVS_OK : JVS_FAIL, why, lat);
		return true;
	}
	if (strcmp(a, "live_finish") == 0) { /* cierre con despedida y luego se detiene */
		if (!J.obs_rec && !J.obs_stream) {
			jv_log(id, NULL, a, NULL, JVS_FAIL, "no estás grabando ni transmitiendo", lat);
			return true;
		}
		live_emit_fx("outro", "despedida", "cierre del vídeo", "outro", "cover");
		LV.finish_at_ns = os_gettime_ns() + 3600000000ULL;
		live_log("cierre con despedida: se detiene en 3,6 s");
		jv_log(id, NULL, a, NULL, JVS_OK, "cierre con despedida en marcha", lat);
		return true;
	}
	if (strncmp(a, "live_fx_test:", 13) == 0) { /* probar un efecto desde el panel */
		const char *st = a + 13;
		bool intro = strcmp(st, "intro") == 0, outro = strcmp(st, "outro") == 0;
		live_emit_fx(intro ? "intro" : outro ? "outro" : "trans", intro ? "intro" : outro ? "despedida" : "transiciones", "prueba desde el panel", st,
			     "cover");
		jv_log(id, NULL, a, NULL, JVS_OK, "efecto de prueba enviado a la capa", lat);
		return true;
	}
	if (strcmp(a, "live_overlay_all") == 0) { /* capa de efectos encima de TODAS las escenas de la colección */
		int n = live_overlay_all_scenes();
		snprintf(why, sizeof(why), "capa de efectos encima de %d escena(s) (transparente salvo cuando hay un efecto)", n);
		live_log("%s", why);
		jv_log(id, NULL, a, NULL, JVS_OK, why, lat);
		return true;
	}
	if (strncmp(a, "live_role:", 10) == 0) { /* el creador pide un plano: se pone y el Director se aparta */
		live_role r = LR_NONE;
		for (int i = 0; i < LR_COUNT; i++)
			if (strcmp(a + 10, LIVE_ROLE_NAMES[i]) == 0)
				r = (live_role)i;
		const char *sc = live_scene_of(r);
		if (r == LR_NONE || !live_scene_exists(sc)) {
			jv_log(id, NULL, a, NULL, JVS_FAIL, "ese plano no tiene escena (Preparar escenas)", 0);
			return true;
		}
		obs_source_t *s = jv_find_scene(sc);
		obs_frontend_set_current_scene(s);
		obs_source_release(s);
		snprintf(why, sizeof(why), "plano %s", LIVE_ROLE_LABELS[r]);
		jv_log(id, NULL, a, sc, JVS_OK, why, lat);
		return true; /* el cambio llega como manual: el Director se aparta */
	}
	return false;
}
