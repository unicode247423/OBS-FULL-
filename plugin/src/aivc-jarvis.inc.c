/* SPDX-License-Identifier: GPL-2.0-or-later — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
/* PRO para OBS Studio — JARVIS HAND CONTROL (incluido desde aivc-reaction.c)
 *
 * Coordinador central del control gestual directo de OBS.
 *   motor de visión (otro proceso) → eventos en memoria compartida → este coordinador (hilo del tick)
 *   → cola de órdenes → hilo de la interfaz de OBS (API oficial obs_frontend_* / libobs) → verificación → registro
 *
 * Perfiles independientes: desactivado · control de OBS · director de momentos (· composición, el modo antiguo).
 * Un evento va SOLO al perfil activo: nunca ejecuta a la vez una acción de OBS y una del director.
 *
 * Por qué la API nativa y no obs-websocket: el plugin vive dentro de OBS, así que llama directamente a las
 * mismas funciones oficiales que usa obs-websocket (StartRecord → obs_frontend_recording_start, etc.), sin
 * red, sin contraseña y aunque el servidor WebSocket esté apagado. obs-websocket sigue disponible para
 * herramientas externas; este control no depende de él.
 */

#define JV_MAX_MAP 40
#define JV_MAX_PAT 12
#define JV_MAX_STEPS 4
#define JV_MAX_Q 16
#define JV_MAX_LIST 64
#define JV_MAX_VER 8

enum { JV_OFF = 0, JV_OBS = 1, JV_DIRECTOR = 2, JV_COMPOSITION = 3 };
enum { JVS_RUN = 0, JVS_OK = 1, JVS_FAIL = -1, JVS_SKIP = 2, JVS_WAIT = 3, JVS_CANCEL = 4, JVS_PRACTICE = 5 };
enum { JVV_REC_START = 1, JVV_REC_STOP, JVV_REC_PAUSE, JVV_REC_RESUME, JVV_STREAM_START, JVV_STREAM_STOP, JVV_SCENE };

struct jv_cmd {
	uint32_t id;
	char act[128];
	char trig[32];
	uint64_t ts_ns; /* captura del fotograma que originó la orden (0 = panel) */
};

struct jv_verify {
	uint32_t id;
	int kind;
	char want[96];
	uint64_t deadline, ts_ns;
};

static struct {
	/* configuración */
	int profile;
	bool practice;
	char map_key[JV_MAX_MAP][32], map_act[JV_MAX_MAP][128];
	int nmap;
	struct {
		char name[48];
		int n;
		char steps[JV_MAX_STEPS][24];
		char act[128];
	} pat[JV_MAX_PAT];
	int npat;
	char confirm_key[24], cancel_key[24];
	float confirm_timeout, cooldown, combo_window, select_timeout;
	bool scene_select;
	char confirm_acts[16][32];
	int nconfirm;
	char mic_name[128], desktop_name[128];

	/* estado del coordinador (hilo del tick) */
	uint64_t block_until;
	char pend_act[128], pend_trig[32];
	uint64_t pend_deadline;
	uint32_t pend_id;
	bool sel_active;
	int sel_idx;
	uint64_t sel_deadline;
	uint32_t sel_id;
	char sel_trig[32];
	char combo[JV_MAX_STEPS][24];
	uint64_t combo_t[JV_MAX_STEPS];
	int ncombo;
	bool single_pending;
	char single_act[128], single_key[32];
	uint64_t single_deadline, single_ts;
	char last_move[24];
	uint64_t last_move_ns;

	/* estado real de OBS (lo escribe el hilo de la interfaz; protegido por mx) */
	pthread_mutex_t mx;
	bool obs_rec, obs_rec_paused, obs_stream, obs_studio, obs_transitioning;
	int mic_muted, desk_muted; /* 0/1, 2 = no existe */
	char scene[96], transition[64];
	char scenes[JV_MAX_LIST][96];
	int nscenes;
	char transitions[32][64];
	int ntrans;
	uint64_t state_ns;
	bool refresh_queued;
	uint64_t refresh_queued_ns, last_refresh_req;
	bool obs_ok, exiting, cb_added;

	/* cola de órdenes (tick → interfaz) */
	struct jv_cmd q[JV_MAX_Q];
	int qn;
	bool exec_queued;
	uint64_t exec_queued_ns;

	/* verificaciones y peticiones aplazadas (hilo de la interfaz) */
	struct jv_verify ver[JV_MAX_VER];
	int nver;
	char deferred_scene[96];
	uint32_t deferred_id;
	uint64_t deferred_ts;
	uint32_t lists_hash;

	/* métricas medidas */
	float m_queue_ms, m_task_ms, m_tick_ms;
	uint64_t m_reset_ns, last_tick_ns;

	/* registro */
	uint32_t cmd_head;
	struct {
		uint32_t id;
		uint64_t ns;
		char trigger[24], action[40], target[96], result[96];
		int32_t status;
		float latency_ms;
	} log[16];
} J;

static const char *JV_DEFAULT_MAP[][2] = {
	{"move_right", "scene_next"},	  {"move_left", "scene_prev"},	   {"move_up", "record_pause_toggle"},
	{"move_down", "mic_toggle"},	  {"roll_cw", "transition_next"},  {"roll_ccw", "transition_prev"},
	{"push", "none"},		  {"pull", "none"},		   {"open_palm", "none"},
	{"fist", "none"},		  {"thumbs_up", "none"},	   {"thumbs_down", "none"},
	{"point", "none"},		  {"two", "none"},		   {"three", "none"},
	{"four", "none"},		  {"pinch", "none"},		   {"swipe_left", "none"},
	{"swipe_right", "none"},	  {"swipe_up", "none"},		   {"swipe_down", "none"},
};

static const char *jv_label(const char *act)
{
	static const struct {
		const char *id, *l;
	} L[] = {{"scene_next", "Escena siguiente"},
		 {"scene_prev", "Escena anterior"},
		 {"transition_next", "Transición siguiente"},
		 {"transition_prev", "Transición anterior"},
		 {"record_start", "Iniciar grabación"},
		 {"record_stop", "Detener grabación"},
		 {"record_toggle", "Iniciar/detener grabación"},
		 {"record_pause", "Pausar grabación"},
		 {"record_resume", "Reanudar grabación"},
		 {"record_pause_toggle", "Pausar/reanudar grabación"},
		 {"stream_start", "Iniciar transmisión"},
		 {"stream_stop", "Detener transmisión"},
		 {"stream_toggle", "Iniciar/detener transmisión"},
		 {"mic_toggle", "Micrófono (silenciar/activar)"},
		 {"mic_mute", "Silenciar micrófono"},
		 {"mic_unmute", "Activar micrófono"},
		 {"desktop_toggle", "Audio del escritorio (silenciar/activar)"},
		 {"desktop_mute", "Silenciar escritorio"},
		 {"desktop_unmute", "Activar escritorio"},
		 {"cam_toggle", "Mostrar/ocultar cámara"},
		 {"status", "Consultar estado"},
		 {"confirm", "Confirmar"},
		 {"cancel", "Cancelar"}};
	for (size_t i = 0; i < sizeof(L) / sizeof(L[0]); i++)
		if (strcmp(L[i].id, act) == 0)
			return L[i].l;
	if (strncmp(act, "scene:", 6) == 0)
		return "Ir a escena";
	if (strncmp(act, "transition:", 11) == 0)
		return "Usar transición";
	if (strncmp(act, "source_toggle:", 14) == 0)
		return "Mostrar/ocultar fuente";
	return act;
}

static void jv_config_defaults(void)
{
	J.profile = JV_DIRECTOR;
	J.practice = false;
	J.nmap = 0;
	for (size_t i = 0; i < sizeof(JV_DEFAULT_MAP) / sizeof(JV_DEFAULT_MAP[0]) && J.nmap < JV_MAX_MAP; i++) {
		snprintf(J.map_key[J.nmap], sizeof(J.map_key[0]), "%s", JV_DEFAULT_MAP[i][0]);
		snprintf(J.map_act[J.nmap], sizeof(J.map_act[0]), "%s", JV_DEFAULT_MAP[i][1]);
		J.nmap++;
	}
	J.npat = 0;
	const char *defp[][4] = {{"Iniciar grabación", "move_up", "move_up", "record_start"},
				 {"Detener grabación", "move_down", "move_down", "record_stop"},
				 {"Audio del escritorio", "roll_cw", "roll_ccw", "desktop_toggle"}};
	for (size_t i = 0; i < 3; i++) {
		snprintf(J.pat[J.npat].name, sizeof(J.pat[0].name), "%s", defp[i][0]);
		J.pat[J.npat].n = 2;
		snprintf(J.pat[J.npat].steps[0], 24, "%s", defp[i][1]);
		snprintf(J.pat[J.npat].steps[1], 24, "%s", defp[i][2]);
		snprintf(J.pat[J.npat].act, sizeof(J.pat[0].act), "%s", defp[i][3]);
		J.npat++;
	}
	snprintf(J.confirm_key, sizeof(J.confirm_key), "push");
	snprintf(J.cancel_key, sizeof(J.cancel_key), "pull");
	J.confirm_timeout = 4.0f;
	J.cooldown = 1.0f;
	J.combo_window = 0.7f;
	J.select_timeout = 5.0f;
	J.scene_select = true;
	J.nconfirm = 0;
	const char *dc[] = {"record_stop", "stream_stop", "stream_start", "stream_toggle"};
	for (size_t i = 0; i < 4; i++)
		snprintf(J.confirm_acts[J.nconfirm++], 32, "%s", dc[i]);
	J.mic_name[0] = J.desktop_name[0] = 0;
}

static void jv_config_load(obs_data_t *d)
{
	jv_config_defaults();
	if (!d)
		return;
	const char *prof = obs_data_get_string(d, "profile");
	if (prof && *prof) {
		J.profile = strcmp(prof, "off") == 0	     ? JV_OFF
			    : strcmp(prof, "obs") == 0	     ? JV_OBS
			    : strcmp(prof, "composicion") == 0 ? JV_COMPOSITION
							       : JV_DIRECTOR;
	} else { /* configuraciones anteriores: vmd.mode decidía entre momentos y composición */
		obs_data_t *v = obs_data_get_obj(d, "vmd");
		const char *mode = v ? obs_data_get_string(v, "mode") : NULL;
		J.profile = mode && strcmp(mode, "control") == 0 ? JV_COMPOSITION : JV_DIRECTOR;
		if (v)
			obs_data_release(v);
	}
	obs_data_t *j = obs_data_get_obj(d, "jarvis");
	if (!j)
		return;
	J.practice = obs_data_get_bool(j, "practice");
	obs_data_t *m = obs_data_get_obj(j, "map");
	if (m) {
		for (obs_data_item_t *it = obs_data_first(m); it; obs_data_item_next(&it)) {
			const char *k = obs_data_item_get_name(it), *a = obs_data_item_get_string(it);
			if (!k || !a)
				continue;
			int i;
			for (i = 0; i < J.nmap; i++)
				if (strcmp(J.map_key[i], k) == 0)
					break;
			if (i == J.nmap) {
				if (J.nmap >= JV_MAX_MAP)
					continue;
				snprintf(J.map_key[J.nmap++], sizeof(J.map_key[0]), "%s", k);
			}
			snprintf(J.map_act[i], sizeof(J.map_act[0]), "%s", a);
		}
		obs_data_release(m);
	}
	obs_data_array_t *pa = obs_data_get_array(j, "patterns");
	if (pa) {
		J.npat = 0;
		for (size_t i = 0; i < obs_data_array_count(pa) && J.npat < JV_MAX_PAT; i++) {
			obs_data_t *p = obs_data_array_item(pa, i);
			obs_data_array_t *st = obs_data_get_array(p, "steps");
			int n = 0;
			for (size_t k = 0; st && k < obs_data_array_count(st) && n < JV_MAX_STEPS; k++) {
				obs_data_t *s = obs_data_array_item(st, k);
				const char *v = obs_data_get_string(s, "key");
				if (v && *v)
					snprintf(J.pat[J.npat].steps[n++], 24, "%s", v);
				obs_data_release(s);
			}
			if (st)
				obs_data_array_release(st);
			const char *act = obs_data_get_string(p, "action");
			if (n >= 2 && act && *act) {
				snprintf(J.pat[J.npat].name, sizeof(J.pat[0].name), "%s", obs_data_get_string(p, "name"));
				snprintf(J.pat[J.npat].act, sizeof(J.pat[0].act), "%s", act);
				J.pat[J.npat].n = n;
				J.npat++;
			}
			obs_data_release(p);
		}
		obs_data_array_release(pa);
	}
	const char *ck = obs_data_get_string(j, "confirm_key"), *xk = obs_data_get_string(j, "cancel_key");
	if (ck && *ck)
		snprintf(J.confirm_key, sizeof(J.confirm_key), "%s", ck);
	if (xk && *xk)
		snprintf(J.cancel_key, sizeof(J.cancel_key), "%s", xk);
	obs_data_set_default_double(j, "confirm_timeout", 4);
	obs_data_set_default_double(j, "cooldown", 1);
	obs_data_set_default_double(j, "combo_window", 0.7);
	obs_data_set_default_double(j, "select_timeout", 5);
	obs_data_set_default_bool(j, "scene_select", true);
	J.confirm_timeout = (float)fmax(1.5, fmin(15, obs_data_get_double(j, "confirm_timeout")));
	J.cooldown = (float)fmax(0.2, fmin(10, obs_data_get_double(j, "cooldown")));
	J.combo_window = (float)fmax(0.2, fmin(2, obs_data_get_double(j, "combo_window")));
	J.select_timeout = (float)fmax(2, fmin(20, obs_data_get_double(j, "select_timeout")));
	J.scene_select = obs_data_get_bool(j, "scene_select");
	obs_data_array_t *ca = obs_data_get_array(j, "confirm_actions");
	if (ca) {
		J.nconfirm = 0;
		for (size_t i = 0; i < obs_data_array_count(ca) && J.nconfirm < 16; i++) {
			obs_data_t *c = obs_data_array_item(ca, i);
			const char *v = obs_data_get_string(c, "action");
			if (v && *v)
				snprintf(J.confirm_acts[J.nconfirm++], 32, "%s", v);
			obs_data_release(c);
		}
		obs_data_array_release(ca);
	}
	snprintf(J.mic_name, sizeof(J.mic_name), "%s", obs_data_get_string(j, "mic_source"));
	snprintf(J.desktop_name, sizeof(J.desktop_name), "%s", obs_data_get_string(j, "desktop_source"));
	obs_data_release(j);
}

/* --------------------------- registro ----------------------------------- */

static void jv_file_log(uint32_t id, const char *trig, const char *act, const char *target, const char *result, int status,
			float lat)
{
	char *path = aivc_shared_path("jarvis.log");
	if (!path)
		return;
	/* abrir con el mismo CRT que escribe (os_fopen devuelve un FILE* del CRT de libobs: mezclarlos corrompe el montón) */
#ifdef _WIN32
	wchar_t *wpath = NULL;
	os_utf8_to_wcs_ptr(path, 0, &wpath);
	FILE *f = wpath ? _wfopen(wpath, L"ab") : NULL;
	bfree(wpath);
#else
	FILE *f = fopen(path, "ab");
#endif
	bfree(path);
	if (!f)
		return;
	time_t tt = time(NULL);
	struct tm lt;
#ifdef _WIN32
	localtime_s(&lt, &tt);
#else
	localtime_r(&tt, &lt);
#endif
	char ts[32];
	strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &lt);
	static const char *st[] = {"en curso", "hecho", "fallo", "omitido", "esperando confirmación", "cancelado", "práctica"};
	int si = status == JVS_FAIL ? 2 : status == JVS_OK ? 1 : status == JVS_RUN ? 0 : status + 1;
	if (si < 0 || si > 6)
		si = 0;
	fprintf(f, "%s #%u [%s] %s%s%s → %s: %s", ts, id, trig, jv_label(act), target && *target ? " " : "", target ? target : "", st[si],
		result ? result : "");
	if (lat > 0)
		fprintf(f, " (%.0f ms)", lat);
	fprintf(f, "\r\n");
	fclose(f);
}

/* crea (id = 0) o actualiza una entrada del registro; devuelve su id */
static uint32_t jv_log(uint32_t id, const char *trig, const char *act, const char *target, int status, const char *result,
		       float lat)
{
	pthread_mutex_lock(&J.mx);
	if (!id)
		id = ++J.cmd_head;
	unsigned k = id % 16;
	if (J.log[k].id != id) {
		memset(&J.log[k], 0, sizeof(J.log[k]));
		J.log[k].id = id;
		J.log[k].ns = now_ns();
	}
	if (trig)
		snprintf(J.log[k].trigger, sizeof(J.log[k].trigger), "%s", trig);
	if (act)
		snprintf(J.log[k].action, sizeof(J.log[k].action), "%s", act);
	if (target)
		snprintf(J.log[k].target, sizeof(J.log[k].target), "%s", target);
	if (result)
		snprintf(J.log[k].result, sizeof(J.log[k].result), "%s", result);
	J.log[k].status = status;
	if (lat > 0)
		J.log[k].latency_ms = lat;
	char t2[24], a2[40], tg[96];
	snprintf(t2, sizeof(t2), "%s", J.log[k].trigger);
	snprintf(a2, sizeof(a2), "%s", J.log[k].action);
	snprintf(tg, sizeof(tg), "%s", J.log[k].target);
	pthread_mutex_unlock(&J.mx);
	if (status != JVS_RUN)
		jv_file_log(id, t2, a2, tg, result, status, lat);
	return id;
}

/* ------------------------ estado real de OBS ----------------------------- */

static obs_source_t *jv_audio_source(bool mic)
{
	const char *name = mic ? J.mic_name : J.desktop_name;
	if (*name) {
		obs_source_t *s = obs_get_source_by_name(name);
		if (s)
			return s;
	}
	/* dispositivos de audio globales de OBS: 1-2 escritorio, 3-5 micrófono/auxiliar */
	int a = mic ? 3 : 1, b = mic ? 5 : 2;
	for (int ch = a; ch <= b; ch++) {
		obs_source_t *s = obs_get_output_source(ch);
		if (s)
			return s;
	}
	return NULL;
}

/* hilo de la interfaz */
static void jv_read_state(void)
{
	bool rec = obs_frontend_recording_active(), paused = rec && obs_frontend_recording_paused();
	bool stream = obs_frontend_streaming_active(), studio = obs_frontend_preview_program_mode_active();
	obs_source_t *cs = obs_frontend_get_current_scene();
	obs_source_t *ct = obs_frontend_get_current_transition();
	float tt = ct ? obs_transition_get_time(ct) : 1.0f;
	bool transitioning = ct && tt > 0.0f && tt < 1.0f;
	obs_source_t *mic = jv_audio_source(true), *desk = jv_audio_source(false);
	struct obs_frontend_source_list sl = {0}, tl = {0};
	obs_frontend_get_scenes(&sl);
	obs_frontend_get_transitions(&tl);
	pthread_mutex_lock(&J.mx);
	J.obs_rec = rec;
	J.obs_rec_paused = paused;
	J.obs_stream = stream;
	J.obs_studio = studio;
	J.obs_transitioning = transitioning;
	snprintf(J.scene, sizeof(J.scene), "%s", cs ? obs_source_get_name(cs) : "");
	snprintf(J.transition, sizeof(J.transition), "%s", ct ? obs_source_get_name(ct) : "");
	J.mic_muted = mic ? obs_source_muted(mic) : 2;
	J.desk_muted = desk ? obs_source_muted(desk) : 2;
	J.nscenes = 0;
	for (size_t i = 0; i < sl.sources.num && J.nscenes < JV_MAX_LIST; i++)
		snprintf(J.scenes[J.nscenes++], 96, "%s", obs_source_get_name(sl.sources.array[i]));
	J.ntrans = 0;
	for (size_t i = 0; i < tl.sources.num && J.ntrans < 32; i++)
		snprintf(J.transitions[J.ntrans++], 64, "%s", obs_source_get_name(tl.sources.array[i]));
	J.state_ns = now_ns();
	J.obs_ok = true;
	pthread_mutex_unlock(&J.mx);
	obs_frontend_source_list_free(&sl);
	obs_frontend_source_list_free(&tl);
	if (mic)
		obs_source_release(mic);
	if (desk)
		obs_source_release(desk);
	obs_source_release(cs);
	obs_source_release(ct);
}

static bool jv_items_cb(obs_scene_t *scene, obs_sceneitem_t *item, void *p)
{
	UNUSED_PARAMETER(scene);
	obs_data_array_t *a = p;
	obs_source_t *s = obs_sceneitem_get_source(item);
	obs_data_t *o = obs_data_create();
	obs_data_set_string(o, "name", obs_source_get_name(s));
	obs_data_set_string(o, "kind", obs_source_get_id(s));
	obs_data_set_bool(o, "visible", obs_sceneitem_visible(item));
	obs_data_array_push_back(a, o);
	obs_data_release(o);
	return true;
}

/* jarvis_state.json: listas reales de OBS para el panel (escenas, transiciones, fuentes, audio) */
/* estado ampliado para JARVIS AI: mezclador, filtros y salidas (con duración, cuadros perdidos y errores) */
static void jv_hash_str(uint32_t *h, const char *c)
{
	for (; c && *c; c++)
		*h = (*h ^ (uint8_t)*c) * 16777619u;
}

static void jv_filter_cb(obs_source_t *parent, obs_source_t *f, void *p);
static bool jv_audio_enum_cb(void *p, obs_source_t *s)
{
	obs_data_array_t *arr = p;
	uint32_t fl = obs_source_get_output_flags(s);
	if (!(fl & OBS_SOURCE_AUDIO) || obs_source_get_type(s) != OBS_SOURCE_TYPE_INPUT)
		return true;
	if (!obs_source_active(s) && !obs_source_audio_active(s))
		return true;
	obs_data_t *e = obs_data_create();
	obs_data_set_string(e, "name", obs_source_get_name(s));
	obs_data_set_string(e, "kind", obs_source_get_unversioned_id(s));
	float db = obs_mul_to_db(obs_source_get_volume(s));
	obs_data_set_double(e, "volume_db", db < -100 ? -100 : roundf(db * 10) / 10);
	obs_data_set_bool(e, "muted", obs_source_muted(s));
	obs_data_set_int(e, "monitoring", obs_source_get_monitoring_type(s));
	obs_data_set_int(e, "tracks", obs_source_get_audio_mixers(s));
	obs_data_array_t *fa = obs_data_array_create();
	obs_source_enum_filters(s, jv_filter_cb, fa);
	obs_data_set_array(e, "filters", fa);
	obs_data_array_release(fa);
	obs_data_array_push_back(arr, e);
	obs_data_release(e);
	return true;
}

static void jv_filter_cb(obs_source_t *parent, obs_source_t *f, void *p)
{
	UNUSED_PARAMETER(parent);
	obs_data_t *e = obs_data_create();
	obs_data_set_string(e, "name", obs_source_get_name(f));
	obs_data_set_string(e, "kind", obs_source_get_unversioned_id(f));
	obs_data_set_bool(e, "enabled", obs_source_enabled(f));
	obs_data_array_push_back(p, e);
	obs_data_release(e);
}

static void jv_output_info(obs_data_t *o, const char *key, obs_output_t *out, bool active, uint32_t *h)
{
	obs_data_t *e = obs_data_create();
	obs_data_set_bool(e, "active", active);
	if (out) {
		struct obs_video_info ovi;
		double fps = obs_get_video_info(&ovi) && ovi.fps_den ? (double)ovi.fps_num / ovi.fps_den : 30.0;
		int total = obs_output_get_total_frames(out);
		long long secs = active && fps > 0 ? (long long)(total / fps) : 0;
		obs_data_set_int(e, "seconds", secs);
		obs_data_set_int(e, "frames_dropped", obs_output_get_frames_dropped(out));
		obs_data_set_int(e, "frames_total", total);
		obs_data_set_bool(e, "reconnecting", obs_output_reconnecting(out));
		float cg = obs_output_get_congestion(out);
		obs_data_set_double(e, "congestion", roundf(cg * 100) / 100);
		const char *err = obs_output_get_last_error(out);
		obs_data_set_string(e, "last_error", err ? err : "");
		*h = (*h ^ (uint32_t)secs) * 16777619u;
		*h = (*h ^ (uint32_t)obs_output_get_frames_dropped(out)) * 16777619u;
		jv_hash_str(h, err);
	}
	*h = (*h ^ (active ? 7u : 3u)) * 16777619u;
	obs_data_set_obj(o, key, e);
	obs_data_release(e);
}

static void jv_state_extra(obs_data_t *o, uint32_t *h)
{
	obs_data_array_t *aa = obs_data_array_create();
	obs_enum_sources(jv_audio_enum_cb, aa);
	for (size_t i = 0; i < obs_data_array_count(aa); i++) {
		obs_data_t *e = obs_data_array_item(aa, i);
		jv_hash_str(h, obs_data_get_string(e, "name"));
		*h = (*h ^ (uint32_t)(int)(obs_data_get_double(e, "volume_db") * 10)) * 16777619u;
		*h = (*h ^ (obs_data_get_bool(e, "muted") ? 5u : 9u)) * 16777619u;
		obs_data_array_t *fa = obs_data_get_array(e, "filters");
		for (size_t k = 0; fa && k < obs_data_array_count(fa); k++) {
			obs_data_t *f = obs_data_array_item(fa, k);
			jv_hash_str(h, obs_data_get_string(f, "name"));
			*h = (*h ^ (obs_data_get_bool(f, "enabled") ? 11u : 13u)) * 16777619u;
			obs_data_release(f);
		}
		obs_data_array_release(fa);
		obs_data_release(e);
	}
	obs_data_set_array(o, "audio", aa);
	obs_data_array_release(aa);

	obs_output_t *ro = obs_frontend_get_recording_output(), *so = obs_frontend_get_streaming_output(),
		     *rb = obs_frontend_get_replay_buffer_output();
	jv_output_info(o, "recording", ro, obs_frontend_recording_active(), h);
	jv_output_info(o, "streaming", so, obs_frontend_streaming_active(), h);
	obs_data_set_bool(o, "recording_paused", obs_frontend_recording_paused());
	obs_data_set_bool(o, "replay_available", rb != NULL);
	obs_data_set_bool(o, "replay_active", obs_frontend_replay_buffer_active());
	obs_data_set_bool(o, "virtualcam_active", obs_frontend_virtualcam_active());
	obs_data_set_bool(o, "studio_mode", obs_frontend_preview_program_mode_active());
	*h = (*h ^ (obs_frontend_replay_buffer_active() ? 17u : 19u) ^ (obs_frontend_virtualcam_active() ? 23u : 29u) ^
	      (obs_frontend_preview_program_mode_active() ? 31u : 37u) ^ (obs_frontend_recording_paused() ? 41u : 43u)) *
	     16777619u;
	if (ro)
		obs_output_release(ro);
	if (so)
		obs_output_release(so);
	if (rb)
		obs_output_release(rb);
	struct obs_video_info ovi;
	if (obs_get_video_info(&ovi)) {
		obs_data_set_int(o, "canvas_w", ovi.base_width);
		obs_data_set_int(o, "canvas_h", ovi.base_height);
		obs_data_set_double(o, "fps", ovi.fps_den ? (double)ovi.fps_num / ovi.fps_den : 0);
	}
	char *rp = obs_frontend_get_current_record_output_path();
	obs_data_set_string(o, "record_path", rp ? rp : "");
	bfree(rp);
}

static void jv_write_lists(bool force)
{
	obs_data_t *o = obs_data_create();
	obs_data_array_t *sa = obs_data_array_create(), *ta = obs_data_array_create(), *ia = obs_data_array_create();
	uint32_t h = 2166136261u;
	pthread_mutex_lock(&J.mx);
	for (int i = 0; i < J.nscenes; i++) {
		obs_data_t *e = obs_data_create();
		obs_data_set_string(e, "name", J.scenes[i]);
		obs_data_array_push_back(sa, e);
		obs_data_release(e);
		for (const char *c = J.scenes[i]; *c; c++)
			h = (h ^ (uint8_t)*c) * 16777619u;
	}
	for (int i = 0; i < J.ntrans; i++) {
		obs_data_t *e = obs_data_create();
		obs_data_set_string(e, "name", J.transitions[i]);
		obs_data_array_push_back(ta, e);
		obs_data_release(e);
		for (const char *c = J.transitions[i]; *c; c++)
			h = (h ^ (uint8_t)*c) * 16777619u;
	}
	obs_data_set_string(o, "scene", J.scene);
	obs_data_set_string(o, "transition", J.transition);
	for (const char *c = J.scene; *c; c++)
		h = (h ^ (uint8_t)*c) * 16777619u;
	pthread_mutex_unlock(&J.mx);
	obs_source_t *cs = obs_frontend_get_current_scene();
	obs_scene_t *sc = cs ? obs_scene_from_source(cs) : NULL;
	if (sc)
		obs_scene_enum_items(sc, jv_items_cb, ia);
	for (size_t i = 0; i < obs_data_array_count(ia); i++) {
		obs_data_t *e = obs_data_array_item(ia, i);
		for (const char *c = obs_data_get_string(e, "name"); *c; c++)
			h = (h ^ (uint8_t)*c) * 16777619u;
		h = (h ^ (obs_data_get_bool(e, "visible") ? 1u : 2u)) * 16777619u;
		obs_data_release(e);
	}
	obs_source_release(cs);
	obs_source_t *mic = jv_audio_source(true), *desk = jv_audio_source(false);
	obs_data_set_string(o, "mic", mic ? obs_source_get_name(mic) : "");
	obs_data_set_string(o, "desktop", desk ? obs_source_get_name(desk) : "");
	if (mic)
		obs_source_release(mic);
	if (desk)
		obs_source_release(desk);
	jv_state_extra(o, &h);
	obs_data_set_array(o, "scenes", sa);
	obs_data_set_array(o, "transitions", ta);
	obs_data_set_array(o, "items", ia);
	obs_data_array_release(sa);
	obs_data_array_release(ta);
	obs_data_array_release(ia);
	if (force || h != J.lists_hash) {
		J.lists_hash = h;
		char *path = aivc_shared_path("jarvis_state.json");
		if (path) {
			obs_data_save_json_safe(o, path, "tmp", "bak");
			bfree(path);
		}
	}
	obs_data_release(o);
}

/* ---------------------- ejecución (hilo de la interfaz) ------------------- */

static void jv_add_verify(uint32_t id, int kind, const char *want, float secs, uint64_t ts)
{
	if (J.nver >= JV_MAX_VER)
		return;
	J.ver[J.nver].id = id;
	J.ver[J.nver].kind = kind;
	snprintf(J.ver[J.nver].want, sizeof(J.ver[0].want), "%s", want ? want : "");
	J.ver[J.nver].deadline = now_ns() + (uint64_t)(secs * 1e9);
	J.ver[J.nver].ts_ns = ts;
	J.nver++;
}

static float jv_lat(uint64_t ts)
{
	return ts && now_ns() > ts ? (float)((now_ns() - ts) / 1e6) : 0;
}

static void jv_check_verifies(void)
{
	uint64_t t = now_ns();
	for (int i = 0; i < J.nver;) {
		struct jv_verify *v = &J.ver[i];
		bool ok = false;
		const char *okmsg = "hecho", *failmsg = "OBS no lo confirmó a tiempo";
		switch (v->kind) {
		case JVV_REC_START:
			ok = J.obs_rec;
			okmsg = "grabando";
			failmsg = "la grabación no empezó (revisa la configuración de salida de OBS)";
			break;
		case JVV_REC_STOP:
			ok = !J.obs_rec;
			okmsg = "grabación detenida y guardada por OBS";
			break;
		case JVV_REC_PAUSE:
			ok = J.obs_rec_paused;
			okmsg = "grabación en pausa";
			break;
		case JVV_REC_RESUME:
			ok = J.obs_rec && !J.obs_rec_paused;
			okmsg = "grabación reanudada";
			break;
		case JVV_STREAM_START:
			ok = J.obs_stream;
			okmsg = "transmitiendo";
			failmsg = "la transmisión no empezó";
			break;
		case JVV_STREAM_STOP:
			ok = !J.obs_stream;
			okmsg = "transmisión detenida";
			break;
		case JVV_SCENE:
			ok = strcmp(J.scene, v->want) == 0;
			okmsg = "escena activa";
			failmsg = "OBS no cambió a esa escena";
			break;
		}
		if (ok || t > v->deadline) {
			char msg[96];
			if (ok && v->kind == JVV_SCENE)
				snprintf(msg, sizeof(msg), "%s: %s", okmsg, v->want);
			else
				snprintf(msg, sizeof(msg), "%s", ok ? okmsg : failmsg);
			jv_log(v->id, NULL, NULL, NULL, ok ? JVS_OK : JVS_FAIL, msg, 0);
			J.ver[i] = J.ver[--J.nver];
		} else
			i++;
	}
}

static obs_source_t *jv_find_scene(const char *name)
{
	struct obs_frontend_source_list sl = {0};
	obs_frontend_get_scenes(&sl);
	obs_source_t *found = NULL;
	for (size_t i = 0; i < sl.sources.num; i++)
		if (strcmp(obs_source_get_name(sl.sources.array[i]), name) == 0) {
			found = obs_source_get_ref(sl.sources.array[i]);
			break;
		}
	obs_frontend_source_list_free(&sl);
	return found;
}

static void jv_set_scene(uint32_t id, const char *name, uint64_t ts)
{
	obs_source_t *s = jv_find_scene(name);
	if (!s) {
		jv_log(id, NULL, NULL, name, JVS_FAIL, "esa escena ya no existe en OBS", 0);
		return;
	}
	if (strcmp(J.scene, name) == 0) {
		jv_log(id, NULL, NULL, name, JVS_SKIP, "ya era la escena activa", 0);
		obs_source_release(s);
		return;
	}
	if (J.obs_transitioning) { /* no se pisa una transición en curso: se aplica al terminar */
		snprintf(J.deferred_scene, sizeof(J.deferred_scene), "%s", name);
		J.deferred_id = id;
		J.deferred_ts = ts;
		jv_log(id, NULL, NULL, name, JVS_RUN, "en espera: hay una transición en curso", 0);
		obs_source_release(s);
		return;
	}
	obs_frontend_set_current_scene(s);
	obs_source_release(s);
	float dur = obs_frontend_get_transition_duration() / 1000.0f;
	jv_log(id, NULL, NULL, name, JVS_RUN, "cambiando de escena…", jv_lat(ts));
	jv_add_verify(id, JVV_SCENE, name, dur + 3.0f, ts);
}

static bool jv_stream_service_ready(char *why, size_t n)
{
	obs_service_t *svc = obs_frontend_get_streaming_service();
	if (!svc) {
		snprintf(why, n, "no hay servicio de transmisión configurado");
		return false;
	}
	const char *server = obs_service_get_connect_info(svc, OBS_SERVICE_CONNECT_INFO_SERVER_URL);
	const char *key = obs_service_get_connect_info(svc, OBS_SERVICE_CONNECT_INFO_STREAM_KEY);
	const char *sid = obs_service_get_id(svc);
	bool custom = sid && (strstr(sid, "custom") != NULL);
	if (!server || !*server) {
		snprintf(why, n, "el perfil de OBS no tiene servidor de transmisión");
		return false;
	}
	if (!custom && (!key || !*key)) {
		snprintf(why, n, "el perfil de OBS no tiene clave de transmisión");
		return false;
	}
	return true;
}

static void jv_toggle_source(uint32_t id, const char *name)
{
	obs_source_t *cs = obs_frontend_get_current_scene();
	obs_scene_t *sc = cs ? obs_scene_from_source(cs) : NULL;
	obs_sceneitem_t *it = sc && name && *name ? obs_scene_find_source_recursive(sc, name) : NULL;
	if (!it) {
		jv_log(id, NULL, NULL, name, JVS_FAIL, "la fuente no está en la escena activa", 0);
		obs_source_release(cs);
		return;
	}
	bool vis = obs_sceneitem_visible(it);
	obs_sceneitem_set_visible(it, !vis);
	bool now = obs_sceneitem_visible(it);
	jv_log(id, NULL, NULL, name, now != vis ? JVS_OK : JVS_FAIL, now != vis ? (now ? "visible" : "oculta") : "OBS no cambió la visibilidad",
	       0);
	obs_source_release(cs);
}

static void jv_mute(uint32_t id, bool mic, int want) /* want: 1 silenciar, 0 activar, -1 alternar */
{
	obs_source_t *s = jv_audio_source(mic);
	if (!s) {
		jv_log(id, NULL, NULL, mic ? "micrófono" : "escritorio", JVS_FAIL,
		       mic ? "no hay micrófono configurado en OBS" : "no hay audio de escritorio configurado en OBS", 0);
		return;
	}
	bool cur = obs_source_muted(s), target = want < 0 ? !cur : want == 1;
	if (cur == target) {
		jv_log(id, NULL, NULL, obs_source_get_name(s), JVS_SKIP, target ? "ya estaba silenciado" : "ya estaba activo", 0);
		obs_source_release(s);
		return;
	}
	obs_source_set_muted(s, target);
	bool after = obs_source_muted(s);
	jv_log(id, NULL, NULL, obs_source_get_name(s), after == target ? JVS_OK : JVS_FAIL,
	       after == target ? (target ? "silenciado" : "activo") : "OBS no aplicó el cambio", 0);
	obs_source_release(s);
}

/* ---------------- acciones ampliadas (JARVIS AI) ----------------
 * volume:<fuente>=-6dB | =50% | =~+3 | =~-3 (relativo)     mute:/unmute:/mute_toggle:<fuente>
 * item_show:/item_hide:<fuente>                  item_fullscreen:/item_restore:<fuente>
 * filter_on:/filter_off:/filter_toggle:<fuente>/<filtro>
 * studio_mode_on/off  preview:<escena>  transition_run
 * replay_start/stop/save  virtualcam_start/stop
 * Todas leen el estado real, actúan y comprueban el resultado. */
static struct {
	char name[96];
	struct obs_transform_info info;
	struct obs_sceneitem_crop crop;
	bool used;
} jv_saved_tf[8];

static obs_sceneitem_t *jv_item(const char *name, obs_source_t **cs_out)
{
	obs_source_t *cs = obs_frontend_get_current_scene();
	obs_scene_t *sc = cs ? obs_scene_from_source(cs) : NULL;
	obs_sceneitem_t *it = sc && name && *name ? obs_scene_find_source_recursive(sc, name) : NULL;
	*cs_out = cs;
	return it;
}

static bool jv_run_extra(uint32_t id, const char *a, float lat)
{
	char why[128];
	{ /* AI Audio Studio: volumen y silencio por aplicación de Windows, presets de canal, saturación */
		bool aok = false;
		char awhy[512];
		if (aas_jarvis_action(a, &aok, awhy, sizeof(awhy))) {
			jv_log(id, NULL, "audio", a, aok ? JVS_OK : JVS_FAIL, awhy, lat);
			return true;
		}
	}
	if (strncmp(a, "volume:", 7) == 0) {
		char name[128];
		snprintf(name, sizeof(name), "%s", a + 7);
		char *eq = strrchr(name, '=');
		if (!eq) {
			jv_log(id, NULL, "volume", name, JVS_FAIL, "falta el valor (=-6dB, =50%, =+3dB)", 0);
			return true;
		}
		*eq = 0;
		const char *val = eq + 1;
		obs_source_t *s = obs_get_source_by_name(name);
		if (!s || !(obs_source_get_output_flags(s) & OBS_SOURCE_AUDIO)) {
			jv_log(id, NULL, "volume", name, JVS_FAIL, "no existe una fuente de audio con ese nombre", 0);
			if (s)
				obs_source_release(s);
			return true;
		}
		/* =-6dB absoluto · =50% del máximo · =~+3 / =~-3 relativo en dB */
		float cur_db = obs_mul_to_db(obs_source_get_volume(s)), target_db;
		if (val[0] == '~')
			target_db = (cur_db < -96.f ? -60.f : cur_db) + (float)atof(val + 1);
		else if (strchr(val, '%')) {
			double v = atof(val);
			target_db = v <= 0 ? -100.f : obs_mul_to_db((float)(v / 100.0));
		} else
			target_db = (float)atof(val);
		if (target_db > 0.f)
			target_db = 0.f; /* el máximo de OBS en el mezclador es 0 dB */
		float mul = target_db <= -96.f ? 0.f : obs_db_to_mul(target_db);
		obs_source_set_volume(s, mul);
		float now_db = obs_mul_to_db(obs_source_get_volume(s));
		bool ok = fabsf(obs_source_get_volume(s) - mul) < 1e-4f;
		snprintf(why, sizeof(why), ok ? "volumen %.1f dB (antes %.1f dB)" : "OBS no aplicó el volumen", now_db, cur_db);
		jv_log(id, NULL, "volume", name, ok ? JVS_OK : JVS_FAIL, why, lat);
		obs_source_release(s);
		return true;
	}
	if (strncmp(a, "mute:", 5) == 0 || strncmp(a, "unmute:", 7) == 0 || strncmp(a, "mute_toggle:", 12) == 0) {
		const char *name = strchr(a, ':') + 1;
		obs_source_t *s = obs_get_source_by_name(name);
		if (!s || !(obs_source_get_output_flags(s) & OBS_SOURCE_AUDIO)) {
			jv_log(id, NULL, "mute", name, JVS_FAIL, "no existe una fuente de audio con ese nombre", 0);
			if (s)
				obs_source_release(s);
			return true;
		}
		bool m0 = obs_source_muted(s), target = a[0] == 'u' ? false : a[4] == '_' ? !m0 : true;
		if (m0 == target)
			jv_log(id, NULL, "mute", name, JVS_SKIP, target ? "ya estaba silenciada" : "ya estaba activa", 0);
		else {
			obs_source_set_muted(s, target);
			bool ok = obs_source_muted(s) == target;
			jv_log(id, NULL, "mute", name, ok ? JVS_OK : JVS_FAIL, ok ? (target ? "silenciada" : "activa") : "OBS no aplicó el cambio", lat);
		}
		obs_source_release(s);
		return true;
	}
	if (strncmp(a, "monitor:", 8) == 0) { /* monitor:<fuente>=off|monitor|both */
		char name[128];
		snprintf(name, sizeof(name), "%s", a + 8);
		char *eq = strrchr(name, '=');
		const char *mode = eq ? eq + 1 : "both";
		if (eq)
			*eq = 0;
		obs_source_t *s = obs_get_source_by_name(name);
		if (!s || !(obs_source_get_output_flags(s) & OBS_SOURCE_AUDIO)) {
			jv_log(id, NULL, "monitor", name, JVS_FAIL, "no existe una fuente de audio con ese nombre", 0);
			if (s)
				obs_source_release(s);
			return true;
		}
		enum obs_monitoring_type mt = strcmp(mode, "off") == 0 ? OBS_MONITORING_TYPE_NONE
					      : strcmp(mode, "monitor") == 0 ? OBS_MONITORING_TYPE_MONITOR_ONLY
									    : OBS_MONITORING_TYPE_MONITOR_AND_OUTPUT;
		obs_source_set_monitoring_type(s, mt);
		bool ok = obs_source_get_monitoring_type(s) == mt;
		jv_log(id, NULL, "monitor", name, ok ? JVS_OK : JVS_FAIL,
		       ok ? (mt == OBS_MONITORING_TYPE_NONE ? "sin monitorización" : mt == OBS_MONITORING_TYPE_MONITOR_ONLY ? "solo monitorización" : "monitorización y salida")
			  : "OBS no la aplicó",
		       lat);
		obs_source_release(s);
		return true;
	}
	if (strncmp(a, "item_show:", 10) == 0 || strncmp(a, "item_hide:", 10) == 0) {
		obs_source_t *cs;
		const char *name = a + 10;
		obs_sceneitem_t *it = jv_item(name, &cs);
		bool want = a[5] == 's';
		if (!it)
			jv_log(id, NULL, "item", name, JVS_FAIL, "la fuente no está en la escena activa", 0);
		else if (obs_sceneitem_visible(it) == want)
			jv_log(id, NULL, "item", name, JVS_SKIP, want ? "ya estaba visible" : "ya estaba oculta", 0);
		else {
			obs_sceneitem_set_visible(it, want);
			bool ok = obs_sceneitem_visible(it) == want;
			jv_log(id, NULL, "item", name, ok ? JVS_OK : JVS_FAIL, ok ? (want ? "visible" : "oculta") : "OBS no cambió la visibilidad", lat);
		}
		obs_source_release(cs);
		return true;
	}
	if (strncmp(a, "item_fullscreen:", 16) == 0 || strncmp(a, "item_restore:", 13) == 0) {
		bool full = a[5] == 'f';
		const char *name = a + (full ? 16 : 13);
		obs_source_t *cs;
		obs_sceneitem_t *it = jv_item(name, &cs);
		if (!it) {
			jv_log(id, NULL, "item", name, JVS_FAIL, "la fuente no está en la escena activa", 0);
			obs_source_release(cs);
			return true;
		}
		int slot = -1, freeslot = -1;
		for (int i = 0; i < 8; i++) {
			if (jv_saved_tf[i].used && strcmp(jv_saved_tf[i].name, name) == 0)
				slot = i;
			if (!jv_saved_tf[i].used && freeslot < 0)
				freeslot = i;
		}
		if (full) {
			if (slot < 0)
				slot = freeslot >= 0 ? freeslot : 0;
			snprintf(jv_saved_tf[slot].name, sizeof(jv_saved_tf[slot].name), "%s", name);
			obs_sceneitem_get_info2(it, &jv_saved_tf[slot].info);
			obs_sceneitem_get_crop(it, &jv_saved_tf[slot].crop);
			jv_saved_tf[slot].used = true;
			struct obs_video_info ovi;
			obs_get_video_info(&ovi);
			struct obs_transform_info ti = jv_saved_tf[slot].info;
			ti.pos.x = 0;
			ti.pos.y = 0;
			ti.rot = 0;
			ti.alignment = OBS_ALIGN_LEFT | OBS_ALIGN_TOP;
			ti.bounds_type = OBS_BOUNDS_SCALE_INNER;
			ti.bounds_alignment = OBS_ALIGN_CENTER;
			ti.bounds.x = (float)ovi.base_width;
			ti.bounds.y = (float)ovi.base_height;
			obs_sceneitem_defer_update_begin(it);
			obs_sceneitem_set_info2(it, &ti);
			obs_sceneitem_set_visible(it, true);
			obs_sceneitem_defer_update_end(it);
			struct obs_transform_info chk;
			obs_sceneitem_get_info2(it, &chk);
			bool ok = chk.bounds_type == OBS_BOUNDS_SCALE_INNER && fabsf(chk.bounds.x - ti.bounds.x) < 1;
			jv_log(id, NULL, "item_fullscreen", name, ok ? JVS_OK : JVS_FAIL, ok ? "a pantalla completa (se puede restaurar)" : "OBS no aplicó la posición", lat);
		} else {
			if (slot < 0)
				jv_log(id, NULL, "item_restore", name, JVS_SKIP, "no hay una posición anterior guardada", 0);
			else {
				obs_sceneitem_defer_update_begin(it);
				obs_sceneitem_set_info2(it, &jv_saved_tf[slot].info);
				obs_sceneitem_set_crop(it, &jv_saved_tf[slot].crop);
				obs_sceneitem_defer_update_end(it);
				jv_saved_tf[slot].used = false;
				jv_log(id, NULL, "item_restore", name, JVS_OK, "posición anterior restaurada", lat);
			}
		}
		obs_source_release(cs);
		return true;
	}
	if (strncmp(a, "filter_on:", 10) == 0 || strncmp(a, "filter_off:", 11) == 0 || strncmp(a, "filter_toggle:", 14) == 0) {
		const char *spec = strchr(a, ':') + 1;
		char src[128];
		snprintf(src, sizeof(src), "%s", spec);
		char *sl = strrchr(src, '/');
		if (!sl) {
			jv_log(id, NULL, "filter", spec, JVS_FAIL, "usa fuente/filtro", 0);
			return true;
		}
		*sl = 0;
		const char *fname = sl + 1;
		obs_source_t *s = obs_get_source_by_name(src);
		obs_source_t *f = s ? obs_source_get_filter_by_name(s, fname) : NULL;
		if (!f)
			jv_log(id, NULL, "filter", spec, JVS_FAIL, s ? "esa fuente no tiene un filtro con ese nombre" : "la fuente no existe", 0);
		else {
			bool e0 = obs_source_enabled(f), want = a[7] == 'o' ? (a[8] == 'n') : !e0;
			if (strncmp(a, "filter_toggle:", 14) == 0)
				want = !e0;
			if (e0 == want)
				jv_log(id, NULL, "filter", spec, JVS_SKIP, want ? "ya estaba activo" : "ya estaba desactivado", 0);
			else {
				obs_source_set_enabled(f, want);
				bool ok = obs_source_enabled(f) == want;
				jv_log(id, NULL, "filter", spec, ok ? JVS_OK : JVS_FAIL, ok ? (want ? "filtro activo" : "filtro desactivado") : "OBS no lo aplicó", lat);
			}
			obs_source_release(f);
		}
		if (s)
			obs_source_release(s);
		return true;
	}
	if (strcmp(a, "studio_mode_on") == 0 || strcmp(a, "studio_mode_off") == 0) {
		bool want = a[13] == 'n';
		if (obs_frontend_preview_program_mode_active() == want)
			jv_log(id, NULL, a, NULL, JVS_SKIP, want ? "el modo estudio ya estaba activo" : "el modo estudio ya estaba apagado", 0);
		else {
			obs_frontend_set_preview_program_mode(want);
			bool ok = obs_frontend_preview_program_mode_active() == want;
			jv_log(id, NULL, a, NULL, ok ? JVS_OK : JVS_FAIL, ok ? (want ? "modo estudio activo" : "modo estudio apagado") : "OBS no lo aplicó", lat);
		}
		return true;
	}
	if (strncmp(a, "preview:", 8) == 0) {
		if (!obs_frontend_preview_program_mode_active()) {
			jv_log(id, NULL, "preview", a + 8, JVS_FAIL, "la vista previa solo existe en modo estudio", 0);
			return true;
		}
		obs_source_t *sc = jv_find_scene(a + 8);
		if (!sc)
			jv_log(id, NULL, "preview", a + 8, JVS_FAIL, "esa escena no existe", 0);
		else {
			obs_frontend_set_current_preview_scene(sc);
			obs_source_t *pv = obs_frontend_get_current_preview_scene();
			bool ok = pv == sc;
			jv_log(id, NULL, "preview", a + 8, ok ? JVS_OK : JVS_FAIL, ok ? "en la vista previa" : "OBS no la puso en la vista previa", lat);
			if (pv)
				obs_source_release(pv);
			obs_source_release(sc);
		}
		return true;
	}
	if (strcmp(a, "transition_run") == 0) {
		if (!obs_frontend_preview_program_mode_active())
			jv_log(id, NULL, a, NULL, JVS_FAIL, "ejecutar la transición necesita el modo estudio (sin él, cambia de escena directamente)", 0);
		else {
			obs_frontend_preview_program_trigger_transition();
			jv_log(id, NULL, a, NULL, JVS_OK, "transición ejecutada (vista previa → programa)", lat);
		}
		return true;
	}
	if (strncmp(a, "replay_", 7) == 0) {
		obs_output_t *ro = obs_frontend_get_replay_buffer_output();
		bool active = obs_frontend_replay_buffer_active();
		if (!ro)
			jv_log(id, NULL, a, NULL, JVS_FAIL, "el búfer de repetición de OBS no está habilitado (Ajustes → Salida)", 0);
		else if (strcmp(a, "replay_start") == 0) {
			if (active)
				jv_log(id, NULL, a, NULL, JVS_SKIP, "el búfer de repetición ya estaba activo", 0);
			else {
				obs_frontend_replay_buffer_start();
				jv_log(id, NULL, a, NULL, JVS_OK, "búfer de repetición iniciándose", lat);
			}
		} else if (strcmp(a, "replay_stop") == 0) {
			if (!active)
				jv_log(id, NULL, a, NULL, JVS_SKIP, "el búfer de repetición no estaba activo", 0);
			else {
				obs_frontend_replay_buffer_stop();
				jv_log(id, NULL, a, NULL, JVS_OK, "búfer de repetición deteniéndose", lat);
			}
		} else if (strcmp(a, "replay_save") == 0) {
			if (!active)
				jv_log(id, NULL, a, NULL, JVS_FAIL, "el búfer de repetición no está activo", 0);
			else {
				obs_frontend_replay_buffer_save();
				jv_log(id, NULL, a, NULL, JVS_OK, "OBS está guardando la repetición", lat);
			}
		} else
			jv_log(id, NULL, a, NULL, JVS_FAIL, "acción desconocida", 0);
		if (ro)
			obs_output_release(ro);
		return true;
	}
	if (strcmp(a, "virtualcam_start") == 0 || strcmp(a, "virtualcam_stop") == 0) {
		bool want = a[11] == 's' && a[12] == 't' && a[13] == 'a';
		bool active = obs_frontend_virtualcam_active();
		if (active == want)
			jv_log(id, NULL, a, NULL, JVS_SKIP, want ? "la cámara virtual ya estaba activa" : "la cámara virtual no estaba activa", 0);
		else {
			if (want)
				obs_frontend_start_virtualcam();
			else
				obs_frontend_stop_virtualcam();
			jv_log(id, NULL, a, NULL, JVS_OK, want ? "cámara virtual iniciándose" : "cámara virtual deteniéndose", lat);
		}
		return true;
	}
	return false;
}

/* ---------------- Estudio JARVIS (Dominican Virtual Studio) ----------------
 * studio_setup: crea o completa la escena «Estudio JARVIS» con la fuente de navegador del estudio 3D (se dibuja en el
 *               proceso del navegador de OBS, fuera del hilo principal) y la cámara del creador. No cambia de escena.
 * studio_enter: recuerda la escena actual y pasa al estudio.   studio_exit: vuelve a la escena recordada. */
#define JV_STUDIO_SCENE "Estudio JARVIS"
#define JV_STUDIO_BROWSER "JARVIS Estudio 3D"
static char jv_studio_prev[128];

static bool jv_studio_setup(char *why, size_t wsz)
{
	obs_source_t *sc = jv_find_scene(JV_STUDIO_SCENE);
	bool created = false;
	if (!sc) {
		obs_scene_t *ns = obs_scene_create(JV_STUDIO_SCENE);
		if (!ns) {
			snprintf(why, wsz, "OBS no pudo crear la escena");
			return false;
		}
		sc = obs_source_get_ref(obs_scene_get_source(ns));
		obs_scene_release(ns);
		created = true;
	}
	obs_scene_t *scene = obs_scene_from_source(sc);
	struct obs_video_info ovi;
	obs_get_video_info(&ovi);
	int added = 0;
	if (!obs_scene_find_source(scene, JV_STUDIO_BROWSER)) {
		obs_source_t *b = obs_get_source_by_name(JV_STUDIO_BROWSER);
		if (!b) {
			obs_data_t *st = obs_data_create();
			obs_data_set_string(st, "url", "http://127.0.0.1:17860/web/stage.html");
			obs_data_set_int(st, "width", ovi.base_width);
			obs_data_set_int(st, "height", ovi.base_height);
			obs_data_set_int(st, "fps", 30);
			obs_data_set_bool(st, "fps_custom", true);
			obs_data_set_bool(st, "reroute_audio", false); /* las voces llegan por sus propias fuentes */
			obs_data_set_bool(st, "shutdown", false);
			obs_data_set_bool(st, "restart_when_active", false);
			b = obs_source_create("browser_source", JV_STUDIO_BROWSER, st, NULL);
			obs_data_release(st);
		}
		if (b) {
			obs_sceneitem_t *it = obs_scene_add(scene, b);
			if (it) {
				struct obs_transform_info ti;
				obs_sceneitem_get_info2(it, &ti);
				ti.pos.x = ti.pos.y = 0;
				ti.bounds_type = OBS_BOUNDS_SCALE_INNER;
				ti.bounds.x = (float)ovi.base_width;
				ti.bounds.y = (float)ovi.base_height;
				ti.alignment = OBS_ALIGN_LEFT | OBS_ALIGN_TOP;
				obs_sceneitem_set_info2(it, &ti);
				obs_sceneitem_set_order(it, OBS_ORDER_MOVE_BOTTOM);
				added++;
			}
			obs_source_release(b);
		} else {
			obs_source_release(sc);
			snprintf(why, wsz, "OBS no tiene la fuente de navegador (obs-browser)");
			return false;
		}
	}
	/* cámara del creador: la misma fuente (no se duplica el dispositivo), en la pantalla del invitado */
	if (R.cam_source[0] && !obs_scene_find_source(scene, R.cam_source)) {
		obs_source_t *cam = obs_get_source_by_name(R.cam_source);
		if (cam) {
			obs_sceneitem_t *it = obs_scene_add(scene, cam);
			if (it) {
				struct obs_transform_info ti;
				obs_sceneitem_get_info2(it, &ti);
				ti.bounds_type = OBS_BOUNDS_SCALE_INNER;
				ti.bounds.x = ovi.base_width * 0.25f;
				ti.bounds.y = ovi.base_height * 0.25f;
				ti.pos.x = ovi.base_width * 0.735f;
				ti.pos.y = ovi.base_height * 0.06f;
				ti.alignment = OBS_ALIGN_LEFT | OBS_ALIGN_TOP;
				obs_sceneitem_set_info2(it, &ti);
				added++;
			}
			obs_source_release(cam);
		}
	}
	bool ok = obs_scene_find_source(scene, JV_STUDIO_BROWSER) != NULL;
	snprintf(why, wsz, "%s%s", created ? "escena «Estudio JARVIS» creada" : "escena «Estudio JARVIS» lista",
		 added ? (R.cam_source[0] ? " con el estudio 3D y tu cámara" : " con el estudio 3D") : "");
	obs_source_release(sc);
	return ok;
}

static bool jv_run_studio(uint32_t id, const char *a, float lat, uint64_t ts)
{
	char why[160];
	if (strcmp(a, "studio_setup") == 0) {
		bool ok = jv_studio_setup(why, sizeof(why));
		jv_log(id, NULL, a, JV_STUDIO_SCENE, ok ? JVS_OK : JVS_FAIL, why, lat);
		return true;
	}
	if (strcmp(a, "studio_enter") == 0) {
		if (!jv_studio_setup(why, sizeof(why))) {
			jv_log(id, NULL, a, JV_STUDIO_SCENE, JVS_FAIL, why, 0);
			return true;
		}
		obs_source_t *cur = obs_frontend_get_current_scene();
		const char *cn = cur ? obs_source_get_name(cur) : "";
		if (strcmp(cn, JV_STUDIO_SCENE) != 0)
			snprintf(jv_studio_prev, sizeof(jv_studio_prev), "%s", cn);
		if (cur)
			obs_source_release(cur);
		jv_set_scene(id, JV_STUDIO_SCENE, ts); /* verificado como cualquier cambio de escena (espera transiciones) */
		return true;
	}
	if (strcmp(a, "studio_exit") == 0) {
		if (!jv_studio_prev[0]) {
			jv_log(id, NULL, a, NULL, JVS_FAIL, "no sé a qué escena volver: di cuál", 0);
			return true;
		}
		jv_set_scene(id, jv_studio_prev, ts);
		return true;
	}
	return false;
}

static void jv_run(const struct jv_cmd *c)
{
	const char *a = c->act;
	uint32_t id = c->id;
	char why[96];
	float lat = jv_lat(c->ts_ns);
	/* 1) estado real  2) validez  3) duplicados  4) ejecutar  5) verificar  6) registrar */
	if (strcmp(a, "record_toggle") == 0)
		a = J.obs_rec ? "record_stop" : "record_start";
	else if (strcmp(a, "record_pause_toggle") == 0)
		a = J.obs_rec_paused ? "record_resume" : "record_pause";
	else if (strcmp(a, "stream_toggle") == 0)
		a = J.obs_stream ? "stream_stop" : "stream_start";

	if (strcmp(a, "record_start") == 0) {
		char *rp = obs_frontend_get_current_record_output_path();
		bool path_ok = rp && *rp && os_file_exists(rp);
		if (J.obs_rec)
			jv_log(id, NULL, a, NULL, JVS_SKIP, "ya se estaba grabando", 0);
		else if (!path_ok) /* sin esto OBS abre un aviso que bloquea su interfaz */
			jv_log(id, NULL, a, rp ? rp : "", JVS_FAIL, "la carpeta de grabación de OBS no existe (Ajustes → Salida)", 0);
		else {
			obs_frontend_recording_start();
			jv_log(id, NULL, a, NULL, JVS_RUN, "iniciando grabación…", lat);
			jv_add_verify(id, JVV_REC_START, NULL, 8, c->ts_ns);
		}
		bfree(rp);
	} else if (strcmp(a, "record_stop") == 0) {
		if (!J.obs_rec)
			jv_log(id, NULL, a, NULL, JVS_SKIP, "no había grabación en curso", 0);
		else {
			obs_frontend_recording_stop();
			jv_log(id, NULL, a, NULL, JVS_RUN, "deteniendo grabación…", lat);
			jv_add_verify(id, JVV_REC_STOP, NULL, 15, c->ts_ns);
		}
	} else if (strcmp(a, "record_pause") == 0 || strcmp(a, "record_resume") == 0) {
		bool pause = a[7] == 'p';
		obs_output_t *ro = obs_frontend_get_recording_output();
		bool can = ro && obs_output_can_pause(ro);
		if (ro)
			obs_output_release(ro);
		/* misma regla que OBS para ofrecer «pausar»: la grabación no puede compartir codificador con la transmisión */
		bool shared = false;
		config_t *pc = obs_frontend_get_profile_config();
		if (pc) {
			const char *mode = config_get_string(pc, "Output", "Mode");
			if (mode && strcmp(mode, "Advanced") == 0) {
				const char *re = config_get_string(pc, "AdvOut", "RecEncoder");
				shared = !re || !*re || strcmp(re, "none") == 0;
			} else {
				const char *q = config_get_string(pc, "SimpleOutput", "RecQuality");
				shared = !q || !*q || strcmp(q, "Stream") == 0;
			}
		}
		if (!J.obs_rec)
			jv_log(id, NULL, a, NULL, JVS_SKIP, "no hay grabación en curso", 0);
		else if (pause == J.obs_rec_paused)
			jv_log(id, NULL, a, NULL, JVS_SKIP, pause ? "ya estaba en pausa" : "no estaba en pausa", 0);
		else if (!can)
			jv_log(id, NULL, a, NULL, JVS_FAIL, "esta grabación no admite pausa (formato o codificador)", 0);
		else if (shared)
			jv_log(id, NULL, a, NULL, JVS_FAIL, "OBS no permite pausar si la grabación usa el codificador de la transmisión (Ajustes → Salida → Calidad de grabación)", 0);
		else {
			obs_frontend_recording_pause(pause);
			jv_log(id, NULL, a, NULL, JVS_RUN, pause ? "pausando…" : "reanudando…", lat);
			jv_add_verify(id, pause ? JVV_REC_PAUSE : JVV_REC_RESUME, NULL, 4, c->ts_ns);
		}
	} else if (strcmp(a, "stream_start") == 0) {
		if (J.obs_stream)
			jv_log(id, NULL, a, NULL, JVS_SKIP, "ya se estaba transmitiendo", 0);
		else if (!jv_stream_service_ready(why, sizeof(why)))
			jv_log(id, NULL, a, NULL, JVS_FAIL, why, 0);
		else {
			obs_frontend_streaming_start();
			jv_log(id, NULL, a, NULL, JVS_RUN, "iniciando transmisión…", lat);
			jv_add_verify(id, JVV_STREAM_START, NULL, 20, c->ts_ns);
		}
	} else if (strcmp(a, "stream_stop") == 0) {
		if (!J.obs_stream)
			jv_log(id, NULL, a, NULL, JVS_SKIP, "no había transmisión en curso", 0);
		else {
			obs_frontend_streaming_stop();
			jv_log(id, NULL, a, NULL, JVS_RUN, "deteniendo transmisión…", lat);
			jv_add_verify(id, JVV_STREAM_STOP, NULL, 20, c->ts_ns);
		}
	} else if (strcmp(a, "scene_next") == 0 || strcmp(a, "scene_prev") == 0) {
		int cur = -1, n = J.nscenes;
		for (int i = 0; i < n; i++)
			if (strcmp(J.scenes[i], J.scene) == 0)
				cur = i;
		if (n < 2)
			jv_log(id, NULL, a, NULL, JVS_SKIP, "solo hay una escena", 0);
		else {
			int k = (cur + (a[6] == 'n' ? 1 : n - 1)) % n;
			if (k < 0)
				k += n;
			char name[96];
			snprintf(name, sizeof(name), "%s", J.scenes[k]);
			jv_set_scene(id, name, c->ts_ns);
		}
	} else if (strncmp(a, "scene:", 6) == 0) {
		jv_set_scene(id, a + 6, c->ts_ns);
	} else if (strcmp(a, "transition_next") == 0 || strcmp(a, "transition_prev") == 0 || strncmp(a, "transition:", 11) == 0) {
		struct obs_frontend_source_list tl = {0};
		obs_frontend_get_transitions(&tl);
		size_t n = tl.sources.num, cur = 0;
		obs_source_t *ct = obs_frontend_get_current_transition();
		for (size_t i = 0; i < n; i++)
			if (tl.sources.array[i] == ct)
				cur = i;
		obs_source_t *target = NULL;
		if (a[10] == ':') {
			for (size_t i = 0; i < n; i++)
				if (strcmp(obs_source_get_name(tl.sources.array[i]), a + 11) == 0)
					target = tl.sources.array[i];
		} else if (n > 1)
			target = tl.sources.array[(cur + (a[11] == 'n' ? 1 : n - 1)) % n];
		if (!target)
			jv_log(id, NULL, a, NULL, n > 1 ? JVS_FAIL : JVS_SKIP, n > 1 ? "esa transición no existe" : "solo hay una transición", 0);
		else if (target == ct)
			jv_log(id, NULL, a, obs_source_get_name(target), JVS_SKIP, "ya era la transición activa", 0);
		else {
			obs_frontend_set_current_transition(target);
			obs_source_t *now = obs_frontend_get_current_transition();
			bool ok = now == target;
			jv_log(id, NULL, a, obs_source_get_name(target), ok ? JVS_OK : JVS_FAIL, ok ? "transición activa" : "OBS no la aplicó", lat);
			obs_source_release(now);
		}
		obs_source_release(ct);
		obs_frontend_source_list_free(&tl);
	} else if (strncmp(a, "mic_", 4) == 0) {
		jv_mute(id, true, strcmp(a, "mic_mute") == 0 ? 1 : strcmp(a, "mic_unmute") == 0 ? 0 : -1);
	} else if (strncmp(a, "desktop_", 8) == 0) {
		jv_mute(id, false, strcmp(a, "desktop_mute") == 0 ? 1 : strcmp(a, "desktop_unmute") == 0 ? 0 : -1);
	} else if (strncmp(a, "source_toggle:", 14) == 0) {
		jv_toggle_source(id, a + 14);
	} else if (strcmp(a, "cam_toggle") == 0) {
		char name[128];
		snprintf(name, sizeof(name), "%s", R.cam_source);
		if (!*name)
			jv_log(id, NULL, a, NULL, JVS_FAIL, "elige la cámara en AI Reaction Studio → Cámara y fuentes", 0);
		else
			jv_toggle_source(id, name);
	} else if (jv_run_studio(id, a, lat, c->ts_ns)) {
		/* estudio virtual */
	} else if (live_run_action(id, a, lat)) {
		/* producción en vivo: escenas por rol, modo vertical, plano pedido */
	} else if (jv_run_extra(id, a, lat)) {
		/* acciones ampliadas para JARVIS AI (audio, filtros, salidas, composición) */
	} else if (strcmp(a, "status") == 0) {
		char msg[96];
		snprintf(msg, sizeof(msg), "%s%s · %s · escena %s", J.obs_rec ? "grabando" : "sin grabar", J.obs_rec_paused ? " (pausa)" : "",
			 J.obs_stream ? "en directo" : "sin directo", J.scene);
		jv_log(id, NULL, a, NULL, JVS_OK, msg, 0);
	} else
		jv_log(id, NULL, a, NULL, JVS_FAIL, "acción desconocida", 0);
}

static void jv_metric(uint64_t queued, uint64_t start)
{
	uint64_t end = now_ns();
	float q = queued && start > queued ? (float)((start - queued) / 1e6) : 0, d = (float)((end - start) / 1e6);
	pthread_mutex_lock(&J.mx);
	if (q > J.m_queue_ms)
		J.m_queue_ms = q;
	if (d > J.m_task_ms)
		J.m_task_ms = d;
	pthread_mutex_unlock(&J.mx);
	if (q > 1000 || d > 250)
		blog_r(LOG_INFO, "Jarvis Hand Control: tarea de interfaz esperó %.0f ms y tardó %.0f ms", q, d);
}

static void jv_ui_exec(void *p)
{
	UNUSED_PARAMETER(p);
	if (J.exiting)
		return;
	uint64_t t0 = now_ns(), queued = J.exec_queued_ns;
	jv_read_state();
	struct jv_cmd local[JV_MAX_Q];
	int n;
	pthread_mutex_lock(&J.mx);
	n = J.qn;
	memcpy(local, J.q, sizeof(struct jv_cmd) * (size_t)n);
	J.qn = 0;
	J.exec_queued = false;
	pthread_mutex_unlock(&J.mx);
	for (int i = 0; i < n; i++) {
		jv_run(&local[i]);
		jv_read_state(); /* la siguiente orden ve el resultado de la anterior */
	}
	jv_check_verifies();
	jv_write_lists(false);
	jv_metric(queued, t0);
}

static void jv_ui_refresh(void *p)
{
	UNUSED_PARAMETER(p);
	if (J.exiting)
		return;
	uint64_t t0 = now_ns(), queued = J.refresh_queued_ns;
	jv_read_state();
	jv_check_verifies();
	if (*J.deferred_scene && !J.obs_transitioning) {
		char name[96];
		snprintf(name, sizeof(name), "%s", J.deferred_scene);
		J.deferred_scene[0] = 0;
		jv_set_scene(J.deferred_id, name, J.deferred_ts);
	}
	jv_write_lists(p != NULL);
	pthread_mutex_lock(&J.mx);
	J.refresh_queued = false;
	pthread_mutex_unlock(&J.mx);
	jv_metric(p ? 0 : queued, t0);
}

static void jv_frontend_event(enum obs_frontend_event ev, void *p)
{
	UNUSED_PARAMETER(p);
	if (ev == OBS_FRONTEND_EVENT_EXIT || ev == OBS_FRONTEND_EVENT_SCRIPTING_SHUTDOWN) {
		J.exiting = true;
		voice_exit(); /* guarda y suelta la fuente «JARVIS (voz)» antes de que OBS cierre (idempotente) */
		return;
	}
	if (J.exiting)
		return;
	char before[96];
	snprintf(before, sizeof(before), "%s", J.scene);
	jv_read_state();
	bool ours = false;
	for (int i = 0; i < J.nver; i++)
		if (J.ver[i].kind == JVV_SCENE && strcmp(J.ver[i].want, J.scene) == 0)
			ours = true;
	jv_check_verifies();
	if (ev == OBS_FRONTEND_EVENT_SCENE_CHANGED && strcmp(before, J.scene) != 0 && !ours && *before)
		/* cambio hecho a mano en OBS: se registra y se adopta; nunca se revierte */
		jv_log(0, "OBS (manual)", "scene", J.scene, JVS_OK, "cambio manual detectado; estado actualizado", 0);
	if (ev == OBS_FRONTEND_EVENT_TRANSITION_STOPPED && *J.deferred_scene)
		jv_ui_refresh(NULL);
	if (ev == OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED || ev == OBS_FRONTEND_EVENT_TRANSITION_LIST_CHANGED ||
	    ev == OBS_FRONTEND_EVENT_SCENE_CHANGED || ev == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED)
		jv_write_lists(false);
}

/* ------------------------- coordinador (hilo del tick) -------------------- */

static const char *jv_map(const char *key)
{
	for (int i = 0; i < J.nmap; i++)
		if (strcmp(J.map_key[i], key) == 0)
			return J.map_act[i];
	return "none";
}

static bool jv_needs_confirm(const char *a)
{
	char eff[40];
	snprintf(eff, sizeof(eff), "%s", a);
	pthread_mutex_lock(&J.mx);
	if (strcmp(a, "record_toggle") == 0)
		snprintf(eff, sizeof(eff), "%s", J.obs_rec ? "record_stop" : "record_start");
	else if (strcmp(a, "stream_toggle") == 0)
		snprintf(eff, sizeof(eff), "%s", J.obs_stream ? "stream_stop" : "stream_start");
	pthread_mutex_unlock(&J.mx);
	for (int i = 0; i < J.nconfirm; i++)
		if (strcmp(J.confirm_acts[i], eff) == 0 || strcmp(J.confirm_acts[i], a) == 0)
			return true;
	return false;
}

static void jv_schedule_exec(void)
{
	pthread_mutex_lock(&J.mx);
	bool q = !J.exec_queued && J.qn > 0;
	if (q) {
		J.exec_queued = true;
		J.exec_queued_ns = now_ns();
	}
	pthread_mutex_unlock(&J.mx);
	if (q)
		obs_queue_task(OBS_TASK_UI, jv_ui_exec, NULL, false);
}

static void jv_enqueue(uint32_t id, const char *act, const char *trig, uint64_t ts)
{
	if (!id) /* la orden conserva el mismo número de registro de principio a fin */
		id = jv_log(0, trig, act, NULL, JVS_RUN, "en cola", 0);
	pthread_mutex_lock(&J.mx);
	bool ok = J.obs_ok && J.qn < JV_MAX_Q;
	if (ok) {
		struct jv_cmd *c = &J.q[J.qn++];
		c->id = id;
		snprintf(c->act, sizeof(c->act), "%s", act);
		snprintf(c->trig, sizeof(c->trig), "%s", trig);
		c->ts_ns = ts;
	}
	pthread_mutex_unlock(&J.mx);
	if (!ok) {
		jv_log(id, trig, act, NULL, JVS_FAIL, J.obs_ok ? "cola llena" : "OBS no responde: no se envía la orden", 0);
		return;
	}
	jv_log(id, trig, act, NULL, JVS_RUN, "en cola", 0);
	jv_schedule_exec();
}

static int jv_scene_index(const char *name)
{
	for (int i = 0; i < J.nscenes; i++)
		if (strcmp(J.scenes[i], name) == 0)
			return i;
	return -1;
}

static void jv_dispatch(const char *act, const char *trig, uint64_t ts)
{
	if (!act || !*act || strcmp(act, "none") == 0)
		return;
	uint64_t t = now_ns();
	if (J.practice) {
		jv_log(0, trig, act, NULL, JVS_PRACTICE, "calibración: reconocido, no se ejecuta", jv_lat(ts));
		return;
	}
	if (t < J.block_until) {
		jv_log(0, trig, act, NULL, JVS_SKIP, "bloqueo entre órdenes", 0);
		return;
	}
	if (!J.obs_ok) {
		jv_log(0, trig, act, NULL, JVS_FAIL, "OBS no responde: no se envía la orden", 0);
		return;
	}
	J.block_until = t + (uint64_t)(J.cooldown * 1e9);
	if (J.scene_select && (strcmp(act, "scene_next") == 0 || strcmp(act, "scene_prev") == 0)) {
		pthread_mutex_lock(&J.mx);
		int n = J.nscenes, cur = jv_scene_index(J.scene);
		pthread_mutex_unlock(&J.mx);
		if (n < 2) {
			jv_log(0, trig, act, NULL, JVS_SKIP, "solo hay una escena", 0);
			return;
		}
		J.sel_active = true;
		J.sel_idx = ((cur < 0 ? 0 : cur) + (act[6] == 'n' ? 1 : n - 1)) % n;
		J.sel_deadline = t + (uint64_t)(J.select_timeout * 1e9);
		snprintf(J.sel_trig, sizeof(J.sel_trig), "%s", trig);
		char msg[96];
		snprintf(msg, sizeof(msg), "elige escena: %s · confirma con «%s»", J.scenes[J.sel_idx], J.confirm_key);
		J.sel_id = jv_log(0, trig, "scene_select", J.scenes[J.sel_idx], JVS_WAIT, msg, 0);
		return;
	}
	if (jv_needs_confirm(act)) {
		snprintf(J.pend_act, sizeof(J.pend_act), "%s", act);
		snprintf(J.pend_trig, sizeof(J.pend_trig), "%s", trig);
		J.pend_deadline = t + (uint64_t)(J.confirm_timeout * 1e9);
		char msg[96];
		snprintf(msg, sizeof(msg), "confirma con «%s» o cancela con «%s»", J.confirm_key, J.cancel_key);
		J.pend_id = jv_log(0, trig, act, NULL, JVS_WAIT, msg, 0);
		return;
	}
	jv_enqueue(0, act, trig, ts);
}

/* acción pedida desde el panel: misma cola, mismas comprobaciones (sin pasar por la confirmación por gesto) */
static void jv_panel_action_from(const char *act, const char *trig)
{
	if (!J.obs_ok) {
		jv_log(0, trig, act, NULL, JVS_FAIL, "OBS no responde", 0);
		return;
	}
	if (strcmp(trig, "panel") != 0) { /* JARVIS AI: confirma de palabra antes de pedir acciones delicadas */
		jv_enqueue(0, act, trig, 0);
		return;
	}
	if (strcmp(act, "confirm") == 0 || strcmp(act, "cancel") == 0) {
		bool c = act[1] == 'o';
		if (*J.pend_act) {
			if (c)
				jv_enqueue(J.pend_id, J.pend_act, "panel (confirmación)", 0);
			else
				jv_log(J.pend_id, NULL, NULL, NULL, JVS_CANCEL, "cancelado desde el panel", 0);
			J.pend_act[0] = 0;
		} else if (J.sel_active) {
			char a[128];
			snprintf(a, sizeof(a), "scene:%s", J.scenes[J.sel_idx]);
			if (c)
				jv_enqueue(J.sel_id, a, "panel (confirmación)", 0);
			else
				jv_log(J.sel_id, NULL, NULL, NULL, JVS_CANCEL, "cancelado desde el panel", 0);
			J.sel_active = false;
		}
		return;
	}
	jv_enqueue(0, act, "panel", 0);
}

static void jv_panel_action(const char *act)
{
	jv_panel_action_from(act, "panel");
}

static const char *jv_event_key(const aivc_event_rec *e)
{
	bool inv = R.invert_x;
	switch (e->type) {
	case AIVC_E_GESTURE:
		return aivc_gesture_id(e->a);
	case AIVC_E_PINCH_START:
		return "pinch";
	case AIVC_E_SWIPE_LEFT:
		return inv ? "swipe_right" : "swipe_left";
	case AIVC_E_SWIPE_RIGHT:
		return inv ? "swipe_left" : "swipe_right";
	case AIVC_E_SWIPE_UP:
		return "swipe_up";
	case AIVC_E_SWIPE_DOWN:
		return "swipe_down";
	case AIVC_E_MOVE_LEFT:
		return inv ? "move_right" : "move_left";
	case AIVC_E_MOVE_RIGHT:
		return inv ? "move_left" : "move_right";
	case AIVC_E_MOVE_UP:
		return "move_up";
	case AIVC_E_MOVE_DOWN:
		return "move_down";
	case AIVC_E_ROLL_CW:
		return inv ? "roll_ccw" : "roll_cw";
	case AIVC_E_ROLL_CCW:
		return inv ? "roll_cw" : "roll_ccw";
	case AIVC_E_PUSH:
		return "push";
	case AIVC_E_PULL:
		return "pull";
	default:
		return NULL;
	}
}

static void jv_flush_single(void)
{
	if (!J.single_pending)
		return;
	J.single_pending = false;
	jv_dispatch(J.single_act, J.single_key, J.single_ts);
}

/* tiempo transcurrido sin desbordar: una marca puede ser posterior a t si se tomó dentro del mismo tick */
static inline uint64_t jv_since(uint64_t t, uint64_t past)
{
	return t > past ? t - past : 0;
}

static void jarvis_handle_event(const aivc_event_rec *e)
{
	uint64_t t = now_ns();
	if (e->type == AIVC_E_HANDS_LOST) { /* sin mano no se confirma nada */
		if (*J.pend_act) {
			jv_log(J.pend_id, NULL, NULL, NULL, JVS_CANCEL, "se perdió la mano: cancelado", 0);
			J.pend_act[0] = 0;
		}
		if (J.sel_active) {
			jv_log(J.sel_id, NULL, NULL, NULL, JVS_CANCEL, "se perdió la mano: selección cancelada", 0);
			J.sel_active = false;
		}
		J.ncombo = 0;
		J.single_pending = false;
		return;
	}
	const char *key = jv_event_key(e);
	if (!key)
		return;
	if (e->type >= AIVC_E_MOVE_LEFT || e->type == AIVC_E_GESTURE) {
		snprintf(J.last_move, sizeof(J.last_move), "%s", key);
		J.last_move_ns = t;
	}
	bool is_confirm = strcmp(key, J.confirm_key) == 0, is_cancel = strcmp(key, J.cancel_key) == 0;
	/* calibración: también se muestra lo reconocido sin acción, con la latencia real desde la captura del fotograma */
	if (J.practice && !*J.pend_act && !J.sel_active && !is_confirm && !is_cancel && strcmp(jv_map(key), "none") == 0) {
		bool in_pattern = false;
		for (int p = 0; p < J.npat && !in_pattern; p++)
			for (int k = 0; k < J.pat[p].n && !in_pattern; k++)
				in_pattern = strcmp(J.pat[p].steps[k], key) == 0;
		if (!in_pattern) {
			jv_log(0, key, "none", NULL, JVS_PRACTICE, "calibración: reconocido · sin acción asignada", jv_lat(e->ts_ns));
			return;
		}
	}
	/* 1) confirmación pendiente: solo confirmar o cancelar */
	if (*J.pend_act) {
		if (is_confirm) {
			char trig[32], act[128];
			snprintf(trig, sizeof(trig), "%s+%s", J.pend_trig, key);
			snprintf(act, sizeof(act), "%s", J.pend_act);
			J.pend_act[0] = 0;
			if (J.practice)
				jv_log(J.pend_id, NULL, NULL, NULL, JVS_PRACTICE, "calibración: confirmado, no se ejecuta", 0);
			else
				jv_enqueue(J.pend_id, act, trig, e->ts_ns);
		} else if (is_cancel) {
			jv_log(J.pend_id, NULL, NULL, NULL, JVS_CANCEL, "cancelado con un movimiento", 0);
			J.pend_act[0] = 0;
		}
		return;
	}
	/* 2) navegación por escenas: recorrer, confirmar o cancelar */
	if (J.sel_active) {
		const char *a = jv_map(key);
		pthread_mutex_lock(&J.mx);
		int n = J.nscenes;
		pthread_mutex_unlock(&J.mx);
		if (n > 0 && (strcmp(a, "scene_next") == 0 || strcmp(a, "scene_prev") == 0)) {
			J.sel_idx = (J.sel_idx + (a[6] == 'n' ? 1 : n - 1)) % n;
			J.sel_deadline = t + (uint64_t)(J.select_timeout * 1e9);
			char msg[96];
			snprintf(msg, sizeof(msg), "elige escena: %s · confirma con «%s»", J.scenes[J.sel_idx], J.confirm_key);
			jv_log(J.sel_id, NULL, NULL, J.scenes[J.sel_idx], JVS_WAIT, msg, 0);
		} else if (is_confirm) {
			char act[128], trig[32];
			snprintf(act, sizeof(act), "scene:%s", J.scenes[J.sel_idx]);
			snprintf(trig, sizeof(trig), "%s+%s", J.sel_trig, key);
			J.sel_active = false;
			if (J.practice)
				jv_log(J.sel_id, NULL, NULL, NULL, JVS_PRACTICE, "calibración: escena elegida, no se cambia", 0);
			else
				jv_enqueue(J.sel_id, act, trig, e->ts_ns);
		} else if (is_cancel) {
			jv_log(J.sel_id, NULL, NULL, NULL, JVS_CANCEL, "selección de escena cancelada", 0);
			J.sel_active = false;
		}
		return;
	}
	if (is_confirm || is_cancel)
		return; /* sin nada pendiente, confirmar/cancelar no hace nada */
	/* 3) combinaciones (patrones) */
	if (J.ncombo > 0 && jv_since(t, J.combo_t[J.ncombo - 1]) > (uint64_t)(J.combo_window * 1e9))
		J.ncombo = 0;
	if (J.ncombo == JV_MAX_STEPS) {
		memmove(J.combo, J.combo + 1, sizeof(J.combo[0]) * (JV_MAX_STEPS - 1));
		memmove(J.combo_t, J.combo_t + 1, sizeof(J.combo_t[0]) * (JV_MAX_STEPS - 1));
		J.ncombo--;
	}
	snprintf(J.combo[J.ncombo], 24, "%s", key);
	J.combo_t[J.ncombo++] = t;
	bool prefix = false;
	for (int p = 0; p < J.npat; p++) {
		int n = J.pat[p].n;
		if (J.ncombo >= n) {
			bool eq = true;
			for (int k = 0; k < n && eq; k++)
				eq = strcmp(J.combo[J.ncombo - n + k], J.pat[p].steps[k]) == 0;
			if (eq) {
				J.single_pending = false;
				J.ncombo = 0;
				/* el registro guarda la secuencia real (cabe en 24 bytes): «up+up», «cw+ccw»… */
				char trig[24] = "";
				for (int k = 0; k < n; k++) {
					const char *st = J.pat[p].steps[k];
					const char *sh = strncmp(st, "move_", 5) == 0 ? st + 5 : strncmp(st, "roll_", 5) == 0 ? st + 5 : st;
					size_t l = strlen(trig);
					snprintf(trig + l, sizeof(trig) - l, "%s%s", k ? "+" : "", sh);
				}
				jv_dispatch(J.pat[p].act, trig, e->ts_ns);
				return;
			}
		}
		for (int len = 1; len < n && !prefix; len++) { /* ¿lo último forma el principio de un patrón? */
			if (J.ncombo < len)
				break;
			bool eq = true;
			for (int k = 0; k < len && eq; k++)
				eq = strcmp(J.combo[J.ncombo - len + k], J.pat[p].steps[k]) == 0;
			prefix = eq;
		}
	}
	const char *act = jv_map(key);
	if (prefix) {
		/* puede empezar una combinación: la acción suelta espera un momento */
		jv_flush_single();
		if (strcmp(act, "none") != 0) {
			J.single_pending = true;
			snprintf(J.single_act, sizeof(J.single_act), "%s", act);
			snprintf(J.single_key, sizeof(J.single_key), "%s", key);
			J.single_deadline = t + (uint64_t)(J.combo_window * 1e9);
			J.single_ts = e->ts_ns;
		}
		return;
	}
	jv_flush_single();
	jv_dispatch(act, key, e->ts_ns);
}

/* cada tick: plazos de confirmación/selección/combinaciones y lectura periódica del estado de OBS */
static void jarvis_tick(uint64_t t)
{
	if (!J.cb_added) {
		obs_frontend_add_event_callback(jv_frontend_event, NULL);
		J.cb_added = true;
	}
	if (J.single_pending && t > J.single_deadline)
		jv_flush_single();
	if (*J.pend_act && t > J.pend_deadline) {
		jv_log(J.pend_id, NULL, NULL, NULL, JVS_CANCEL, "sin confirmación a tiempo: no se ejecuta", 0);
		J.pend_act[0] = 0;
	}
	if (J.sel_active && t > J.sel_deadline) {
		jv_log(J.sel_id, NULL, NULL, NULL, JVS_CANCEL, "sin confirmación a tiempo: la escena no cambia", 0);
		J.sel_active = false;
	}
	/* OBS «responde» si sus tareas de interfaz se ejecutan; si no, no se envían órdenes */
	if (J.last_tick_ns) {
		float gap = (float)(jv_since(t, J.last_tick_ns) / 1e6);
		if (gap > J.m_tick_ms)
			J.m_tick_ms = gap;
	}
	J.last_tick_ns = t;
	if (jv_since(t, J.m_reset_ns) > 5000000000ULL) { /* ventana de 5 s para las métricas */
		pthread_mutex_lock(&J.mx);
		J.m_queue_ms = J.m_task_ms = J.m_tick_ms = 0;
		pthread_mutex_unlock(&J.mx);
		J.m_reset_ns = t;
	}
	struct jv_cmd dropped[JV_MAX_Q];
	int ndrop = 0;
	pthread_mutex_lock(&J.mx);
	/* las marcas pueden ser posteriores a t (orden encolada en este mismo tick): nunca restar sin comprobar */
	bool stuck = (J.refresh_queued && jv_since(t, J.refresh_queued_ns) > 5000000000ULL) ||
		     (J.exec_queued && jv_since(t, J.exec_queued_ns) > 5000000000ULL);
	if (stuck && J.obs_ok) {
		J.obs_ok = false;
		ndrop = J.qn; /* las órdenes en espera se anulan y se registran: OBS no las ejecutará tarde */
		memcpy(dropped, J.q, sizeof(struct jv_cmd) * (size_t)ndrop);
		J.qn = 0;
	}
	bool need = !J.refresh_queued && jv_since(t, J.last_refresh_req) > 1000000000ULL && !J.exiting;
	if (need) {
		J.refresh_queued = true;
		J.refresh_queued_ns = J.last_refresh_req = t;
	}
	pthread_mutex_unlock(&J.mx);
	for (int i = 0; i < ndrop; i++)
		jv_log(dropped[i].id, NULL, NULL, NULL, JVS_FAIL, "OBS no respondió en 5 s: orden anulada", 0);
	if (stuck)
		blog_r(LOG_WARNING, "Jarvis Hand Control: OBS no responde; %d orden(es) anuladas", ndrop);
	if (need)
		obs_queue_task(OBS_TASK_UI, jv_ui_refresh, NULL, false);
}

static void jarvis_live(aivc_live_shm *L, uint64_t t)
{
	pthread_mutex_lock(&J.mx);
	L->profile = (uint32_t)J.profile;
	L->obs_ok = J.obs_ok && !J.exiting;
	L->obs_state_ns = J.state_ns;
	L->rec_active = J.obs_rec;
	L->rec_paused = J.obs_rec_paused;
	L->stream_active = J.obs_stream;
	L->studio_mode = J.obs_studio;
	L->transitioning = J.obs_transitioning;
	L->mic_muted = (uint32_t)J.mic_muted;
	L->desktop_muted = (uint32_t)J.desk_muted;
	snprintf(L->scene, sizeof(L->scene), "%s", J.scene);
	snprintf(L->transition, sizeof(L->transition), "%s", J.transition);
	L->select_active = J.sel_active;
	snprintf(L->select_scene, sizeof(L->select_scene), "%s", J.sel_active && J.sel_idx < J.nscenes ? J.scenes[J.sel_idx] : "");
	L->select_left = J.sel_active ? (float)((J.sel_deadline - t) / 1e9) : 0;
	snprintf(L->pending_confirm, sizeof(L->pending_confirm), "%s", J.pend_act);
	L->confirm_left = *J.pend_act ? (float)((J.pend_deadline - t) / 1e9) : 0;
	snprintf(L->last_move, sizeof(L->last_move), "%s", J.last_move);
	L->last_move_age = J.last_move_ns ? (float)(jv_since(t, J.last_move_ns) / 1e9) : -1;
	L->practice = J.practice;
	for (int k = 0; k < 16; k++) {
		L->cmd[k].id = J.log[k].id;
		L->cmd[k].age = J.log[k].ns ? (float)(jv_since(t, J.log[k].ns) / 1e9) : 0;
		snprintf(L->cmd[k].trigger, sizeof(L->cmd[k].trigger), "%s", J.log[k].trigger);
		snprintf(L->cmd[k].action, sizeof(L->cmd[k].action), "%s", J.log[k].action);
		snprintf(L->cmd[k].target, sizeof(L->cmd[k].target), "%s", J.log[k].target);
		snprintf(L->cmd[k].result, sizeof(L->cmd[k].result), "%s", J.log[k].result);
		L->cmd[k].status = J.log[k].status;
		L->cmd[k].latency_ms = J.log[k].latency_ms;
	}
	L->cmd_head = J.cmd_head;
	L->ui_queue_ms = J.m_queue_ms;
	L->ui_task_ms = J.m_task_ms;
	L->tick_gap_ms = J.m_tick_ms;
	pthread_mutex_unlock(&J.mx);
}

/* prueba/calibración: un movimiento simulado entra por el mismo camino que uno real */
static void jv_simulate(const char *key)
{
	static const struct {
		const char *k;
		uint32_t t;
	} M[] = {{"move_left", AIVC_E_MOVE_LEFT}, {"move_right", AIVC_E_MOVE_RIGHT}, {"move_up", AIVC_E_MOVE_UP},
		 {"move_down", AIVC_E_MOVE_DOWN}, {"roll_cw", AIVC_E_ROLL_CW},	   {"roll_ccw", AIVC_E_ROLL_CCW},
		 {"push", AIVC_E_PUSH},		  {"pull", AIVC_E_PULL},	   {"hands_lost", AIVC_E_HANDS_LOST}};
	aivc_event_rec e;
	memset(&e, 0, sizeof(e));
	e.ts_ns = now_ns();
	for (size_t i = 0; i < sizeof(M) / sizeof(M[0]); i++)
		if (strcmp(M[i].k, key) == 0)
			e.type = M[i].t;
	if (!e.type)
		for (uint32_t g = 1; g < AIVC_G_COUNT; g++)
			if (strcmp(aivc_gesture_id(g), key) == 0) {
				e.type = AIVC_E_GESTURE;
				e.a = g;
			}
	if (!e.type)
		return;
	/* los movimientos izquierda/derecha simulados ya vienen en el sentido del usuario */
	bool inv = R.invert_x;
	R.invert_x = false;
	if (J.profile == JV_OBS)
		jarvis_handle_event(&e);
	else if (J.profile == JV_DIRECTOR)
		vmd_handle_event(&e);
	R.invert_x = inv;
}
