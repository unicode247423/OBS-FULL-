/* SPDX-License-Identifier: GPL-2.0-or-later — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
/* PRO para OBS Studio — JARVIS AI dentro de OBS: fuente de audio nativa con la voz pública y escucha del micrófono.
 * Se incluye desde aivc-reaction.c después de aivc-jarvis.inc.c.
 *
 * La voz de JARVIS se genera fuera de OBS (Panel del Creador / JARVIS Core) y llega por memoria compartida
 * (shared/protocol/aivc_voice.h). Aquí se entrega a OBS con obs_source_output_audio() desde una fuente
 * propia «JARVIS (voz)» colocada en un canal global de audio: aparece en el mezclador de todas las escenas,
 * con su volumen, silencio, filtros, pistas y monitorización de OBS, sin cables virtuales.
 * Sus ajustes (volumen, filtros, pistas…) se guardan al cerrar y se recuperan al abrir.
 *
 * Para escuchar, se copia el audio del micrófono que ya recibe OBS (después de sus filtros) a 24 kHz mono,
 * solo mientras el Core lo pide. Si OBS tiene el micrófono silenciado, por defecto JARVIS tampoco escucha.
 */
#include "../../shared/protocol/aivc_voice.h"

#define VOICE_SOURCE_ID "aivc_jarvis_voice"

#ifdef _WIN32
static void *shm_create(const wchar_t *name, size_t sz, HANDLE *h);
#endif
static void voice_save_and_remove(void);

static struct {
	bool want_public;       /* configuración: canal público activo */
	bool listen_when_muted; /* configuración: escuchar aunque OBS tenga el micrófono silenciado */
	char mic_name[128];     /* configuración: fuente a escuchar ("" = Mic/Aux) */

	aivc_voice_shm *shm;
#ifdef _WIN32
	HANDLE hshm;
#endif
	obs_source_t *src[AIVC_VOICE_CH]; /* fuente de voz por canal (referencia propia) */
	uint32_t channel[AIVC_VOICE_CH];
	char want_name[AIVC_VOICE_CH][64]; /* lo que pide el Core para cada canal (último visto) */
	volatile bool ui_pending;
	volatile bool frontend_ready; /* la colección de escenas ya está cargada */
	pthread_t th;
	volatile bool th_run;

	/* micrófono */
	obs_source_t *mic; /* referencia propia mientras se escucha */
	double rs_pos;     /* fase del remuestreo */
	float rs_prev;
	double mic_acc;
	uint32_t mic_n;
	pthread_mutex_t mx;

	/* visión */
	gs_texrender_t *snap_tr;
	gs_stagesurf_t *snap_stage;
	uint32_t snap_w, snap_h, snap_staged_req;
	bool snap_staged;
} VO;

/* ----------------------------- memoria compartida ------------------------- */

static bool voice_shm_open(void)
{
	if (VO.shm)
		return true;
#ifdef _WIN32
	VO.shm = shm_create(AIVC_SHM_VOICE, sizeof(aivc_voice_shm), &VO.hshm);
	if (!VO.shm)
		return false;
	if (VO.shm->magic != AIVC_VOICE_MAGIC || VO.shm->version != AIVC_VOICE_VERSION) {
		memset(VO.shm, 0, offsetof(aivc_voice_shm, out));
		VO.shm->version = AIVC_VOICE_VERSION;
		VO.shm->magic = AIVC_VOICE_MAGIC;
	}
	return true;
#else
	return false;
#endif
}

/* ----------------------------- fuente de voz ------------------------------ */

static const char *voice_get_name(void *u)
{
	UNUSED_PARAMETER(u);
	return "Voz de JARVIS / agente — PRO para OBS Studio";
}
static void *voice_create(obs_data_t *s, obs_source_t *source)
{
	UNUSED_PARAMETER(s);
	return source;
}
static void voice_destroy(void *d)
{
	UNUSED_PARAMETER(d);
}

static struct obs_source_info voice_info = {
	.id = VOICE_SOURCE_ID,
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_AUDIO | OBS_SOURCE_DO_NOT_DUPLICATE,
	.get_name = voice_get_name,
	.create = voice_create,
	.destroy = voice_destroy,
	.icon_type = OBS_ICON_TYPE_AUDIO_OUTPUT,
};

/* hilo que entrega cada voz a OBS en bloques de 20 ms con marcas de tiempo continuas */
static void *voice_thread(void *p)
{
	UNUSED_PARAMETER(p);
	os_set_thread_name("aivc-jarvis-voice");
	int16_t buf[480];
	uint64_t base[AIVC_VOICE_CH] = {0}, samples_since[AIVC_VOICE_CH] = {0}, last_ts[AIVC_VOICE_CH] = {0};
	uint32_t last_flush[AIVC_VOICE_CH] = {0};
	float lvl_acc[AIVC_VOICE_CH] = {0};
	int lvl_n[AIVC_VOICE_CH] = {0};
	while (VO.th_run) {
		aivc_voice_shm *m = VO.shm;
		if (!m) {
			os_sleep_ms(50);
			continue;
		}
		m->plugin_ns = os_gettime_ns();
		uint64_t ahead_min = UINT64_MAX;
		bool worked = false;
		for (int c = 0; c < AIVC_VOICE_CH; c++) {
			if (m->out_flush[c] != last_flush[c]) { /* interrupción: se descarta lo pendiente */
				last_flush[c] = m->out_flush[c];
				m->out_r[c] = m->out_w[c];
			}
			uint64_t w = m->out_w[c], r = m->out_r[c];
			if (w - r > AIVC_VOICE_RING) /* desbordado: se queda con lo último */
				r = w - AIVC_VOICE_RATE;
			uint64_t avail = w - r;
			pthread_mutex_lock(&VO.mx);
			obs_source_t *src = VO.src[c] ? obs_source_get_ref(VO.src[c]) : NULL;
			pthread_mutex_unlock(&VO.mx);
			uint64_t now = os_gettime_ns();
			if (!avail || !m->out_enabled[c] || !src) {
				if (avail && (!m->out_enabled[c] || !src))
					m->out_r[c] = w; /* canal apagado o sin fuente: no se acumula */
				if (src)
					obs_source_release(src);
				base[c] = 0;
				m->out_db[c] = -120.f;
				continue;
			}
			/* ritmo real: no adelantarse más de ~100 ms al reloj */
			if (last_ts[c] > now + 100000000ULL) {
				uint64_t ah = last_ts[c] - now;
				if (ah < ahead_min)
					ahead_min = ah;
				obs_source_release(src);
				continue;
			}
			uint32_t n = avail > 480 ? 480 : (uint32_t)avail;
			for (uint32_t i = 0; i < n; i++) {
				buf[i] = m->out[c][(r + i) % AIVC_VOICE_RING];
				float v = buf[i] / 32768.f;
				lvl_acc[c] += v * v;
			}
			lvl_n[c] += (int)n;
			m->out_r[c] = r + n;
			if (!base[c] || now > last_ts[c] + 200000000ULL) { /* primer bloque o hueco: se reinicia el reloj */
				base[c] = now;
				samples_since[c] = 0;
			}
			uint64_t ts = base[c] + samples_since[c] * 1000000000ULL / AIVC_VOICE_RATE;
			samples_since[c] += n;
			last_ts[c] = ts + (uint64_t)n * 1000000000ULL / AIVC_VOICE_RATE;
			struct obs_source_audio a = {0};
			a.data[0] = (const uint8_t *)buf;
			a.frames = n;
			a.speakers = SPEAKERS_MONO;
			a.format = AUDIO_FORMAT_16BIT;
			a.samples_per_sec = AIVC_VOICE_RATE;
			a.timestamp = ts;
			obs_source_output_audio(src, &a);
			obs_source_release(src);
			worked = true;
			if (lvl_n[c] >= 2400) {
				m->out_db[c] = 10.f * log10f(lvl_acc[c] / lvl_n[c] + 1e-12f);
				lvl_acc[c] = 0;
				lvl_n[c] = 0;
			}
		}
		if (!worked)
			os_sleep_ms(ahead_min != UINT64_MAX && ahead_min > 80000000ULL ? (uint32_t)((ahead_min - 80000000ULL) / 1000000ULL) : 10);
	}
	return NULL;
}

static char *voice_saved_path(int c)
{
	char f[64];
	if (c == 0)
		snprintf(f, sizeof(f), "jarvis_voice_source.json"); /* compatible con 0.7.0 */
	else
		snprintf(f, sizeof(f), "jarvis_voice_source_%d.json", c);
	return obs_module_config_path(f);
}

static void voice_save_one(int c);

/* nombre que debe tener la fuente del canal c ("" = ninguna) */
static void voice_wanted_name(int c, char *out, size_t sz)
{
	out[0] = 0;
	if (!VO.want_public || !VO.shm)
		return;
	if (VO.shm->ch_name[c][0])
		snprintf(out, sz, "%.63s", (const char *)VO.shm->ch_name[c]);
	else if (c == 0)
		snprintf(out, sz, "JARVIS (voz)");
}

static uint32_t voice_free_channel(uint32_t pref)
{
	obs_source_t *occ = pref >= 7 && pref < MAX_CHANNELS ? obs_get_output_source(pref) : NULL;
	if (pref >= 7 && pref < MAX_CHANNELS && !occ) {
		bool mine = false;
		for (int c = 0; c < AIVC_VOICE_CH; c++)
			if (VO.channel[c] == pref)
				mine = true;
		if (!mine)
			return pref;
	}
	if (occ)
		obs_source_release(occ);
	for (uint32_t ch = 10; ch < MAX_CHANNELS; ch++) {
		obs_source_t *o = obs_get_output_source(ch);
		if (o) {
			obs_source_release(o);
			continue;
		}
		bool mine = false;
		for (int c = 0; c < AIVC_VOICE_CH; c++)
			if (VO.channel[c] == ch)
				mine = true;
		if (!mine)
			return ch;
	}
	return 0;
}

/* hilo de la interfaz: crea, renombra o retira las fuentes según lo pedido */
static void voice_ui_apply(void *p)
{
	UNUSED_PARAMETER(p);
	VO.ui_pending = false;
	if (J.exiting || !VO.frontend_ready) /* nunca antes de que OBS cargue la colección: OBS limpia los canales al cargarla */
		return;
	for (int c = 0; c < AIVC_VOICE_CH; c++) {
		char want[64];
		voice_wanted_name(c, want, sizeof(want));
		snprintf(VO.want_name[c], sizeof(VO.want_name[c]), "%s", want);
		if (!*want) {
			if (VO.src[c])
				voice_save_one(c);
			continue;
		}
		if (VO.src[c]) {
			if (strcmp(obs_source_get_name(VO.src[c]), want) != 0)
				obs_source_set_name(VO.src[c], want); /* el agente cambió de nombre */
			continue;
		}
		char *path = voice_saved_path(c);
		obs_data_t *saved = path && os_file_exists(path) ? obs_data_create_from_json_file(path) : NULL;
		bfree(path);
		obs_source_t *s = NULL;
		uint32_t pref = 0;
		if (saved) {
			pref = (uint32_t)obs_data_get_int(saved, "aivc_channel");
			obs_data_t *sd = obs_data_get_obj(saved, "source");
			if (sd) {
				s = obs_load_source(sd); /* recupera volumen, filtros, pistas y monitorización */
				obs_data_release(sd);
			}
			obs_data_release(saved);
		}
		if (s && strcmp(obs_source_get_unversioned_id(s), VOICE_SOURCE_ID) != 0) {
			obs_source_release(s);
			s = NULL;
		}
		if (s && strcmp(obs_source_get_name(s), want) != 0)
			obs_source_set_name(s, want);
		if (!s) {
			s = obs_source_create(VOICE_SOURCE_ID, want, NULL, NULL);
			/* presentador nuevo: se oye igual que JARVIS (misma monitorización) para que el creador lo escuche */
			if (s && c > 0 && VO.src[0])
				obs_source_set_monitoring_type(s, obs_source_get_monitoring_type(VO.src[0]));
		}
		if (!s)
			continue;
		uint32_t ch = voice_free_channel(pref);
		if (!ch) {
			blog_r(LOG_WARNING, "JARVIS AI: no hay canal de audio libre para «%s»", want);
			obs_source_release(s);
			continue;
		}
		obs_set_output_source(ch, s);
		pthread_mutex_lock(&VO.mx);
		VO.src[c] = s;
		VO.channel[c] = ch;
		pthread_mutex_unlock(&VO.mx);
		blog_r(LOG_INFO, "JARVIS AI: fuente «%s» en el mezclador de OBS (canal global %u)", obs_source_get_name(s), ch);
	}
	if (VO.shm)
		for (int c = 0; c < AIVC_VOICE_CH; c++) {
			VO.shm->voice_source[c] = VO.src[c] != NULL;
			VO.shm->voice_channel[c] = VO.channel[c];
			snprintf(VO.shm->voice_name[c], sizeof(VO.shm->voice_name[c]), "%s", VO.src[c] ? obs_source_get_name(VO.src[c]) : "");
		}
}

static void voice_save_one(int c)
{
	pthread_mutex_lock(&VO.mx);
	obs_source_t *s = VO.src[c];
	uint32_t ch = VO.channel[c];
	VO.src[c] = NULL;
	VO.channel[c] = 0;
	pthread_mutex_unlock(&VO.mx);
	if (!s)
		return;
	obs_data_t *sd = obs_save_source(s);
	obs_data_t *o = obs_data_create();
	obs_data_set_obj(o, "source", sd);
	obs_data_set_int(o, "aivc_channel", ch);
	char *path = voice_saved_path(c);
	if (path) {
		obs_data_save_json_safe(o, path, "tmp", "bak");
		bfree(path);
	}
	obs_data_release(o);
	obs_data_release(sd);
	obs_source_t *cur = obs_get_output_source(ch);
	if (cur == s)
		obs_set_output_source(ch, NULL);
	if (cur)
		obs_source_release(cur);
	obs_source_release(s);
	if (VO.shm) {
		VO.shm->voice_source[c] = 0;
		VO.shm->voice_channel[c] = 0;
		VO.shm->voice_name[c][0] = 0;
	}
}

static void voice_save_and_remove(void)
{
	for (int c = 0; c < AIVC_VOICE_CH; c++)
		voice_save_one(c);
}

/* ----------------------------- escucha del micrófono ---------------------- */

static void voice_mic_cb(void *param, obs_source_t *source, const struct audio_data *ad, bool muted)
{
	UNUSED_PARAMETER(param);
	UNUSED_PARAMETER(source);
	aivc_voice_shm *m = VO.shm;
	if (!m || !ad || !ad->frames)
		return;
	m->mic_muted = muted;
	if (!m->mic_enable)
		return;
	const struct audio_output_info *ai = audio_output_get_info(obs_get_audio());
	if (!ai)
		return;
	size_t ch = get_audio_channels(ai->speakers);
	double rate = (double)ai->samples_per_sec, step = rate / AIVC_VOICE_RATE;
	bool silent = muted && !VO.listen_when_muted; /* privacidad: micrófono silenciado en OBS = JARVIS no oye */
	uint64_t w = m->mic_w;
	for (uint32_t i = 0; i < ad->frames; i++) {
		float v = 0;
		for (size_t c = 0; c < ch && c < MAX_AV_PLANES; c++)
			if (ad->data[c])
				v += ((const float *)ad->data[c])[i];
		v = silent ? 0.f : v / (float)(ch ? ch : 1);
		/* remuestreo lineal a 24 kHz */
		while (VO.rs_pos < 1.0) {
			float s = VO.rs_prev + (v - VO.rs_prev) * (float)VO.rs_pos;
			if (s > 1.f)
				s = 1.f;
			if (s < -1.f)
				s = -1.f;
			m->mic[w % AIVC_VOICE_RING] = (int16_t)(s * 32767.f);
			w++;
			VO.mic_acc += (double)s * s;
			VO.mic_n++;
			VO.rs_pos += step;
		}
		VO.rs_pos -= 1.0;
		VO.rs_prev = v;
	}
	m->mic_w = w;
	if (VO.mic_n >= 2400) {
		m->mic_db = (float)(10.0 * log10(VO.mic_acc / VO.mic_n + 1e-12));
		VO.mic_acc = 0;
		VO.mic_n = 0;
	}
}

static void voice_mic_detach(void)
{
	if (!VO.mic)
		return;
	obs_source_remove_audio_capture_callback(VO.mic, voice_mic_cb, NULL);
	obs_source_release(VO.mic);
	VO.mic = NULL;
	if (VO.shm)
		VO.shm->mic_source[0] = 0;
}

/* ----------------------------- visión: fotograma de la salida ------------- */
/* Se ejecuta en el hilo de gráficos después de cada fotograma; solo trabaja cuando el Core pide uno. */
static void voice_snap_rendered(void *p)
{
	UNUSED_PARAMETER(p);
	aivc_voice_shm *m = VO.shm;
	if (!m)
		return;
	if (VO.snap_staged) { /* fotograma del ciclo anterior listo para leer */
		uint8_t *d = NULL;
		uint32_t ls = 0;
		if (gs_stagesurface_map(VO.snap_stage, &d, &ls)) {
			for (uint32_t y = 0; y < VO.snap_h; y++)
				memcpy(m->snap_rgba + (size_t)y * VO.snap_w * 4, d + (size_t)y * ls, (size_t)VO.snap_w * 4);
			gs_stagesurface_unmap(VO.snap_stage);
			m->snap_w = VO.snap_w;
			m->snap_h = VO.snap_h;
			m->snap_ns = os_gettime_ns();
			m->snap_done = VO.snap_staged_req;
		}
		VO.snap_staged = false;
		return;
	}
	if (m->snap_req == m->snap_done)
		return;
	gs_texture_t *tex = obs_get_main_texture();
	if (!tex)
		return;
	uint32_t cx = gs_texture_get_width(tex), cy = gs_texture_get_height(tex);
	if (!cx || !cy)
		return;
	uint32_t w = AIVC_SNAP_W, h = (uint32_t)((double)AIVC_SNAP_W * cy / cx);
	if (h > AIVC_SNAP_H) {
		h = AIVC_SNAP_H;
		w = (uint32_t)((double)AIVC_SNAP_H * cx / cy);
	}
	w &= ~1u;
	h &= ~1u;
	if (!VO.snap_tr)
		VO.snap_tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (!VO.snap_stage || VO.snap_w != w || VO.snap_h != h) {
		gs_stagesurface_destroy(VO.snap_stage);
		VO.snap_stage = gs_stagesurface_create(w, h, GS_RGBA);
		VO.snap_w = w;
		VO.snap_h = h;
	}
	gs_texrender_reset(VO.snap_tr);
	if (gs_texrender_begin(VO.snap_tr, w, h)) {
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
		gs_effect_t *e = obs_get_base_effect(OBS_EFFECT_DEFAULT);
		gs_eparam_t *img = gs_effect_get_param_by_name(e, "image");
		gs_effect_set_texture(img, tex);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
		while (gs_effect_loop(e, "Draw"))
			gs_draw_sprite(tex, 0, cx, cy);
		gs_blend_state_pop();
		gs_texrender_end(VO.snap_tr);
		gs_stage_texture(VO.snap_stage, gs_texrender_get_texture(VO.snap_tr));
		VO.snap_staged = true;
		VO.snap_staged_req = m->snap_req;
	}
}

/* ----------------------------- ciclo, configuración ----------------------- */

static void voice_config_load(obs_data_t *d)
{
	obs_data_t *j = d ? obs_data_get_obj(d, "jarvis_ai") : NULL;
	bool pub = j ? obs_data_get_bool(j, "public_voice") : false;
	VO.listen_when_muted = j ? obs_data_get_bool(j, "listen_when_muted") : false;
	char mic[128];
	snprintf(mic, sizeof(mic), "%s", j ? obs_data_get_string(j, "mic_source") : "");
	if (j)
		obs_data_release(j);
	if (strcmp(mic, VO.mic_name) != 0) {
		snprintf(VO.mic_name, sizeof(VO.mic_name), "%s", mic);
		voice_mic_detach(); /* se vuelve a enganchar con la fuente nueva */
	}
	if (pub != VO.want_public || (pub && !VO.src[0])) {
		VO.want_public = pub;
		if (!VO.ui_pending) {
			VO.ui_pending = true;
			obs_queue_task(OBS_TASK_UI, voice_ui_apply, NULL, false);
		}
	}
}

/* desde el tick (cada fotograma): engancha o suelta el micrófono según lo pida el Core */
static void voice_tick(uint64_t t)
{
	static uint64_t last = 0;
	if (t - last < 250000000ULL)
		return;
	last = t;
	if (!voice_shm_open())
		return;
	VO.shm->plugin_ns = t;
	/* ¿cambió lo que pide el Core (agentes nuevos, renombrados o retirados)? */
	if (VO.frontend_ready && !VO.ui_pending) {
		bool diff = false;
		for (int c = 0; c < AIVC_VOICE_CH && !diff; c++) {
			char want[64];
			voice_wanted_name(c, want, sizeof(want));
			diff = strcmp(want, VO.want_name[c]) != 0;
		}
		if (diff) {
			VO.ui_pending = true;
			obs_queue_task(OBS_TASK_UI, voice_ui_apply, NULL, false);
		}
	}
	/* el Core deja de pedir escucha si se cierra: sin latido suyo no se escucha */
	bool want = VO.shm->mic_enable != 0 && !J.exiting;
	if (want && !VO.mic) {
		obs_source_t *s = *VO.mic_name ? obs_get_source_by_name(VO.mic_name) : jv_audio_source(true);
		if (s) {
			VO.rs_pos = 0;
			VO.rs_prev = 0;
			obs_source_add_audio_capture_callback(s, voice_mic_cb, NULL);
			VO.mic = s;
			snprintf(VO.shm->mic_source, sizeof(VO.shm->mic_source), "%s", obs_source_get_name(s));
			blog_r(LOG_INFO, "JARVIS AI: escuchando «%s» (después de sus filtros)", obs_source_get_name(s));
		}
	} else if (!want && VO.mic) {
		voice_mic_detach();
		blog_r(LOG_INFO, "JARVIS AI: escucha detenida");
	}
}

/* OBS limpia todos los canales globales al cargar o cambiar de colección de escenas y espera que nadie retenga
 * fuentes: la voz se guarda y se suelta antes, y se vuelve a crear cuando la colección nueva ya está cargada. */
static void voice_frontend_event(enum obs_frontend_event ev, void *p)
{
	UNUSED_PARAMETER(p);
	switch (ev) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
		VO.frontend_ready = true;
		voice_ui_apply(NULL);
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
		VO.frontend_ready = false;
		voice_save_and_remove();
		break;
	case OBS_FRONTEND_EVENT_EXIT:
		VO.frontend_ready = false;
		voice_exit();
		break;
	default:
		break;
	}
}

static void voice_register(void)
{
	memset(&VO, 0, sizeof(VO));
	pthread_mutex_init(&VO.mx, NULL);
	obs_register_source(&voice_info);
	obs_frontend_add_event_callback(voice_frontend_event, NULL);
	voice_shm_open();
	obs_add_main_rendered_callback(voice_snap_rendered, NULL);
	VO.th_run = true;
	pthread_create(&VO.th, NULL, voice_thread, NULL);
}

/* al salir OBS (antes de descargar el módulo): guardar la fuente y soltarla, para que OBS no destruya
 * una fuente cuyo tipo ya no existe */
static void voice_exit(void)
{
	voice_mic_detach();
	voice_save_and_remove();
}

static void voice_unload(void)
{
	obs_frontend_remove_event_callback(voice_frontend_event, NULL);
	obs_remove_main_rendered_callback(voice_snap_rendered, NULL);
	obs_enter_graphics();
	gs_texrender_destroy(VO.snap_tr);
	gs_stagesurface_destroy(VO.snap_stage);
	obs_leave_graphics();
	VO.snap_tr = NULL;
	VO.snap_stage = NULL;
	if (VO.th_run) {
		VO.th_run = false;
		pthread_join(VO.th, NULL);
	}
	voice_mic_detach();
#ifdef _WIN32
	if (VO.shm)
		UnmapViewOfFile(VO.shm);
	if (VO.hshm)
		CloseHandle(VO.hshm);
#endif
	VO.shm = NULL;
}
