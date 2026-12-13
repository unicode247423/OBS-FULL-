/* SPDX-License-Identifier: GPL-2.0-or-later — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
/*
 * PRO para OBS Studio — plugin de OBS Studio (v0.1)
 * Copyright (C) 2026 PRO para OBS Studio
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Funciones v0.1:
 *  - Búfer continuo propio ("AI Ring"): salida replay_buffer privada con
 *    codificadores propios; funciona sin grabar ni transmitir y no usa el
 *    Replay Buffer del usuario.
 *  - Guardar clip con botón o atajo de teclado.
 *  - Detección automática ligera por picos de audio de una fuente elegida.
 *  - Lanza el motor externo (aivc-engine) para producir los clips finales.
 *
 * Reglas de hilos: los callbacks de audio solo calculan niveles y escriben
 * variables atómicas; nada pesado se ejecuta en hilos de OBS.
 */

#include "compat/mingw-msvc-intrin.h"
#include <obs-module.h>
#include <obs-frontend-api.h>
#include "aivc-capture.h"
#include "pv-core.h"
#include "../ui/pv-ui.h"
#include "../audio/aas-obs.h"
#include "../monitor/pm-obs.h"
#include <util/platform.h>
#include <util/dstr.h>
#include <util/threading.h>
#include <math.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#endif

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("ai-viral-clips", "en-US")

#define PLUGIN_VERSION "0.13.0-dev"
#define STUDIO_URL "http://127.0.0.1:17860/"
#define CONTROL_ID "aivc_control"
#define T(x) obs_module_text(x)
#define blog_aivc(level, fmt, ...) blog(level, "[ai-viral-clips] " fmt, ##__VA_ARGS__)

struct aivc {
	obs_source_t *control; /* fuente privada que guarda los ajustes */

	/* búfer */
	obs_output_t *ring;
	obs_encoder_t *venc;
	obs_encoder_t *aenc;
	char venc_id[64];
	bool ring_active;
	obs_view_t *view;      /* vista propia a la resolución del lienzo (máxima calidad) */
	video_t *view_video;
	bool full_res;
	uint32_t ring_w, ring_h;

	/* ajustes vigentes */
	bool enabled;
	int buffer_seconds;
	char clip_dir[1024];
	bool auto_detect;
	char detect_source[256];
	double sensitivity_db;
	int cooldown_s;
	int postroll_s;
	bool auto_process;
	char category[32];
	char language[16];
	bool fmt_9x16, fmt_1x1, fmt_16x9;
	char engine_path[1024];

	/* detección (escrita desde el hilo de audio): 0 = micrófono, 1 = audio del escritorio */
	struct detector {
		obs_weak_source_t *weak;
		double baseline_db;
		double short_db;
		int above_ms;
		double extra_db; /* el audio del escritorio necesita un salto mayor */
	} det[2];
	bool det_mic, det_desktop;
	bool continuous;
	int cont_every_s;      /* captura continua: cada cuánto revisa la IA (antes, búfer − 30 s ≈ 4,5 min) */
	int clip_min_s, clip_max_s; /* duración deseada de los clips */
	int min_score;
	bool notify_detect, notify_ready;
	char moment_trigger[16]; /* «auto» (audio) o «director» (marcado desde el panel) */
	float trigger_level;     /* interés del momento 0..1 */
	char director_file[512]; /* registro del Viral Moments Director para el próximo clip guardado */
	bool beeped;
	int cont_count; /* ventanas continuas ya enviadas (la 2ª en adelante se solapa 30 s) */
	volatile long trigger_pending; /* 1 = hay un disparo esperando post-roll */
	uint64_t trigger_ns;
	uint64_t last_save_ns;
	volatile long current_level_x10; /* nivel actual en dBFS*10 para la UI */

	/* estado */
	char last_clip[1024];
	char last_trigger[16];
	int clips_session;
	pthread_mutex_t mutex;
};

static struct aivc *g = NULL;

/* aivc-dock.c */
void aivc_dock_register(void);
void aivc_dock_restore_cb(void *data);
void aivc_dock_on_exit(void);

/* ------------------------------------------------------------------ */
/* Utilidades                                                          */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* Almacenamiento compartido con el motor y el panel                     */
/* %LOCALAPPDATA%\AIViralClips\storage.json: {"root": ..., "exports": ...} */
/* ------------------------------------------------------------------ */

/* archivo dentro de %LOCALAPPDATA%\AIViralClips (compartido con el panel) */
static char *shared_path(const char *name)
{
#ifdef _WIN32
	wchar_t w[1024];
	DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", w, 1024);
	if (!n || n >= 1024)
		return NULL;
	char *base = NULL;
	os_wcs_to_utf8_ptr(w, 0, &base);
	struct dstr d = {0};
	dstr_printf(&d, "%s\\AIViralClips\\%s", base, name);
	bfree(base);
	return d.array;
#else
	UNUSED_PARAMETER(name);
	return NULL;
#endif
}

static char *storage_path(void)
{
#ifdef _WIN32
	wchar_t w[1024];
	DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", w, 1024);
	if (!n || n >= 1024)
		return NULL;
	char *base = NULL;
	os_wcs_to_utf8_ptr(w, 0, &base);
	struct dstr d = {0};
	dstr_printf(&d, "%s\\AIViralClips\\storage.json", base);
	bfree(base);
	return d.array;
#else
	return NULL;
#endif
}

static obs_data_t *storage_load(void)
{
	char *p = storage_path();
	obs_data_t *d = p && os_file_exists(p) ? obs_data_create_from_json_file(p) : NULL;
	bfree(p);
	return d ? d : obs_data_create();
}

static void storage_save_root(const char *root)
{
	char *p = storage_path();
	if (!p)
		return;
	obs_data_t *d = storage_load();
	if (strcmp(obs_data_get_string(d, "root"), root) != 0) {
		obs_data_set_string(d, "root", root);
		struct dstr dir = {0};
		dstr_copy(&dir, p);
		char *slash = strrchr(dir.array, '\\');
		if (slash)
			*slash = 0;
		os_mkdirs(dir.array);
		dstr_free(&dir);
		obs_data_save_json_safe(d, p, "tmp", "bak");
	}
	obs_data_release(d);
	bfree(p);
}

static void default_clip_dir(char *out, size_t len)
{
	const char *rec = obs_frontend_get_current_record_output_path();
	struct dstr d = {0};
	if (rec && *rec)
		dstr_printf(&d, "%s/AIViralClips", rec);
	else {
		char *home = os_get_config_path_ptr("");
		dstr_printf(&d, "%sAIViralClips", home ? home : "");
		bfree(home);
	}
	bfree((void *)rec);
	strncpy(out, d.array ? d.array : "AIViralClips", len - 1);
	out[len - 1] = 0;
	dstr_free(&d);
}

static bool encoder_available(const char *id)
{
	const char *type;
	for (size_t i = 0; obs_enum_encoder_types(i, &type); i++) {
		if (strcmp(type, id) == 0)
			return true;
	}
	return false;
}

static const char *pick_video_encoder(void)
{
	static const char *ids[] = {"obs_nvenc_h264_tex", "jim_nvenc", "h264_texture_amf", "obs_qsv11_v2",
				    "obs_nvenc_h264_soft", "obs_x264"};
	for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
		if (encoder_available(ids[i]))
			return ids[i];
	}
	return NULL;
}

/* ------------------------------------------------------------------ */
/* Motor externo                                                       */
/* ------------------------------------------------------------------ */

/* Busca el motor: ruta configurada > %LOCALAPPDATA%\AIViralClips\engine > carpeta de datos del plugin */
static char *find_engine(void)
{
	if (*g->engine_path && os_file_exists(g->engine_path))
		return bstrdup(g->engine_path);
#ifdef _WIN32
	const char *lad = getenv("LOCALAPPDATA");
	if (lad) {
		struct dstr d = {0};
		dstr_printf(&d, "%s\\AIViralClips\\engine\\aivc-engine.exe", lad);
		if (os_file_exists(d.array))
			return d.array;
		dstr_free(&d);
	}
#endif
	char *f = obs_module_file("engine/aivc-engine.exe");
	if (f && os_file_exists(f))
		return f;
	bfree(f);
	return NULL;
}

/* intervalo de la captura continua: el elegido, sin pasar del búfer menos el contexto */
static int cont_every(void)
{
	int every = g->cont_every_s > 0 ? g->cont_every_s : 90;
	if (every > g->buffer_seconds - 45)
		every = g->buffer_seconds - 45;
	return every < 45 ? 45 : every;
}

static void launch_engine(const char *clip_path, const char *trigger, const char *director)
{
	char *engine = find_engine();
	if (!engine) {
		blog_aivc(LOG_WARNING, "Motor aivc-engine.exe no encontrado; el clip queda sin procesar");
		return;
	}

	struct dstr formats = {0};
	if (g->fmt_9x16)
		dstr_cat(&formats, "9x16,");
	if (g->fmt_1x1)
		dstr_cat(&formats, "1x1,");
	if (g->fmt_16x9)
		dstr_cat(&formats, "16x9,");
	if (formats.len)
		dstr_resize(&formats, formats.len - 1);
	else
		dstr_copy(&formats, "9x16");

	struct dstr cmd = {0};
	dstr_printf(&cmd, "\"%s\" --input \"%s\" --outdir \"%s\" --formats %s --category %s --lang %s --trigger %s --min-score %d",
		    engine, clip_path, g->clip_dir, formats.array, g->category, g->language, trigger, g->min_score);
	{
		obs_data_t *st = storage_load();
		const char *ex = obs_data_get_string(st, "exports");
		if (ex && *ex)
			dstr_catf(&cmd, " --exportdir \"%s\"", ex);
		obs_data_release(st);
	}
	if (director && *director)
		dstr_catf(&cmd, " --director \"%s\"", director);
	if (g->clip_min_s > 0)
		dstr_catf(&cmd, " --min-len %d", g->clip_min_s);
	if (g->clip_max_s > 0)
		dstr_catf(&cmd, " --max-len %d", g->clip_max_s);
	if (strcmp(trigger, "continuo") == 0) {
		/* solo la parte nueva del búfer + 45 s de contexto (lo anterior ya se analizó) */
		int every = cont_every();
		dstr_catf(&cmd, " --max-clips 3 --window %d --skip-before %d", every + 45, g->cont_count > 0 ? 45 : 0);
		g->cont_count++;
	}
	if (g->notify_ready) {
		char *snd = obs_module_file("sounds/ready.wav");
		if (snd)
			dstr_catf(&cmd, " --notify \"%s\"", snd);
		bfree(snd);
	}
	blog_aivc(LOG_INFO, "Lanzando motor: %s", cmd.array);

#ifdef _WIN32
	wchar_t *wcmd = NULL;
	os_utf8_to_wcs_ptr(cmd.array, 0, &wcmd);
	STARTUPINFOW si = {0};
	PROCESS_INFORMATION pi = {0};
	si.cb = sizeof(si);
	if (wcmd && CreateProcessW(NULL, wcmd, NULL, NULL, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
				   NULL, NULL, &si, &pi)) {
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
	} else {
		blog_aivc(LOG_WARNING, "No se pudo lanzar el motor (error %lu)", (unsigned long)GetLastError());
	}
	bfree(wcmd);
#else
	(void)trigger;
	blog_aivc(LOG_INFO, "Lanzar el motor solo está implementado en Windows en v0.1");
#endif
	dstr_free(&cmd);
	dstr_free(&formats);
	bfree(engine);
}

/* ------------------------------------------------------------------ */
/* Panel del Creador (aivc-studio.exe, servidor local 127.0.0.1)       */
/* ------------------------------------------------------------------ */

#ifdef _WIN32
static HANDLE studio_job = NULL;
static HANDLE studio_proc = NULL;
#endif

static void studio_start(void)
{
#ifdef _WIN32
	if (studio_proc) {
		DWORD code = 0;
		if (GetExitCodeProcess(studio_proc, &code) && code == STILL_ACTIVE)
			return;
		CloseHandle(studio_proc);
		studio_proc = NULL;
	}
	char *engine = find_engine();
	if (!engine) {
		blog_aivc(LOG_WARNING, "Panel del Creador no iniciado: falta el motor");
		return;
	}
	struct dstr studio = {0};
	dstr_copy(&studio, engine);
	char *slash = strrchr(studio.array, '\\');
	char *slash2 = strrchr(studio.array, '/');
	if (slash2 > slash)
		slash = slash2;
	if (slash)
		dstr_resize(&studio, (size_t)(slash - studio.array) + 1);
	dstr_cat(&studio, "aivc-studio.exe");
	if (!os_file_exists(studio.array)) {
		blog_aivc(LOG_WARNING, "Panel del Creador no encontrado: %s", studio.array);
		dstr_free(&studio);
		bfree(engine);
		return;
	}
	struct dstr cmd = {0};
	dstr_printf(&cmd, "\"%s\" --clips \"%s\" --engine \"%s\"", studio.array, g->clip_dir, engine);
	wchar_t *wcmd = NULL;
	os_utf8_to_wcs_ptr(cmd.array, 0, &wcmd);
	if (!studio_job) {
		/* el panel se cierra junto con OBS */
		studio_job = CreateJobObjectW(NULL, NULL);
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = {0};
		li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		if (studio_job)
			SetInformationJobObject(studio_job, JobObjectExtendedLimitInformation, &li, sizeof(li));
	}
	STARTUPINFOW si = {0};
	PROCESS_INFORMATION pi = {0};
	si.cb = sizeof(si);
	if (wcmd && CreateProcessW(NULL, wcmd, NULL, NULL, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS |
						       CREATE_BREAKAWAY_FROM_JOB,
				   NULL, NULL, &si, &pi)) {
		if (studio_job)
			AssignProcessToJobObject(studio_job, pi.hProcess);
		CloseHandle(pi.hThread);
		studio_proc = pi.hProcess;
		blog_aivc(LOG_INFO, "Panel del Creador iniciado en %s", STUDIO_URL);
	} else if (wcmd && CreateProcessW(NULL, wcmd, NULL, NULL, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
					  NULL, NULL, &si, &pi)) {
		if (studio_job)
			AssignProcessToJobObject(studio_job, pi.hProcess);
		CloseHandle(pi.hThread);
		studio_proc = pi.hProcess;
		blog_aivc(LOG_INFO, "Panel del Creador iniciado en %s", STUDIO_URL);
	} else {
		blog_aivc(LOG_WARNING, "No se pudo iniciar el Panel del Creador (error %lu)", (unsigned long)GetLastError());
	}
	bfree(wcmd);
	dstr_free(&cmd);
	dstr_free(&studio);
	bfree(engine);
#endif
}

static void studio_stop(void)
{
#ifdef _WIN32
	if (studio_job) {
		CloseHandle(studio_job); /* KILL_ON_JOB_CLOSE termina el panel */
		studio_job = NULL;
	}
	if (studio_proc) {
		CloseHandle(studio_proc);
		studio_proc = NULL;
	}
#endif
}

static void studio_open(void)
{
	studio_start();
#ifdef _WIN32
	ShellExecuteW(NULL, L"open", L"" STUDIO_URL, NULL, NULL, SW_SHOWNORMAL);
#endif
}

static void studio_menu_cb(void *data)
{
	UNUSED_PARAMETER(data);
	studio_open();
}

/* ------------------------------------------------------------------ */
/* Búfer (AI Ring)                                                     */
/* ------------------------------------------------------------------ */

static void ring_saved_cb(void *data, calldata_t *cd)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(cd);
	if (!g || !g->ring)
		return;

	calldata_t out = {0};
	proc_handler_t *ph = obs_output_get_proc_handler(g->ring);
	proc_handler_call(ph, "get_last_replay", &out);
	const char *path = calldata_string(&out, "path");

	char trigger[16];
	char director[512];
	pthread_mutex_lock(&g->mutex);
	snprintf(director, sizeof(director), "%s", g->director_file);
	g->director_file[0] = 0;
	if (path) {
		strncpy(g->last_clip, path, sizeof(g->last_clip) - 1);
		g->last_clip[sizeof(g->last_clip) - 1] = 0;
	}
	g->clips_session++;
	strncpy(trigger, g->last_trigger, sizeof(trigger));
	trigger[sizeof(trigger) - 1] = 0;
	pthread_mutex_unlock(&g->mutex);

	blog_aivc(LOG_INFO, "Clip guardado: %s (origen: %s)", path ? path : "?", trigger);
	if (path && g->auto_process)
		launch_engine(path, trigger, director);
	calldata_free(&out);
}

static void ring_stop(void)
{
	if (g->ring) {
		signal_handler_t *sh = obs_output_get_signal_handler(g->ring);
		signal_handler_disconnect(sh, "saved", ring_saved_cb, NULL);
		if (obs_output_active(g->ring))
			obs_output_stop(g->ring);
		obs_output_release(g->ring);
		g->ring = NULL;
	}
	obs_encoder_release(g->venc);
	obs_encoder_release(g->aenc);
	g->venc = NULL;
	g->aenc = NULL;
	if (g->view) {
		if (g->view_video)
			obs_view_remove(g->view);
		obs_view_set_source(g->view, 0, NULL);
		obs_view_destroy(g->view);
		g->view = NULL;
		g->view_video = NULL;
	}
	g->ring_active = false;
}

static bool ring_start(void)
{
	ring_stop();
	if (!g->enabled)
		return false;

	const char *vid = pick_video_encoder();
	if (!vid) {
		blog_aivc(LOG_ERROR, "No hay codificador de vídeo disponible");
		return false;
	}
	strncpy(g->venc_id, vid, sizeof(g->venc_id) - 1);

	/* resolución del búfer: lienzo completo (vista propia) o la salida de OBS */
	struct obs_video_info ovi = {0};
	obs_get_video_info(&ovi);
	video_t *vsrc = obs_get_video();
	g->ring_w = ovi.output_width;
	g->ring_h = ovi.output_height;
	if (g->full_res && (ovi.base_width != ovi.output_width || ovi.base_height != ovi.output_height)) {
		struct obs_video_info vi = ovi;
		vi.output_width = ovi.base_width;
		vi.output_height = ovi.base_height;
		g->view = obs_view_create();
		obs_source_t *main = obs_get_output_source(0);
		obs_view_set_source(g->view, 0, main);
		obs_source_release(main);
		g->view_video = obs_view_add2(g->view, &vi);
		if (g->view_video) {
			vsrc = g->view_video;
			g->ring_w = vi.output_width;
			g->ring_h = vi.output_height;
		} else {
			blog_aivc(LOG_WARNING, "No se pudo crear la vista a resolución completa; se usa la salida de OBS");
		}
	}
	double mpx = (double)g->ring_w * g->ring_h / (1280.0 * 720.0);
	int kbps = (int)(9000 * mpx);
	if (kbps < 9000)
		kbps = 9000;
	if (kbps > 30000)
		kbps = 30000;

	obs_data_t *vs = obs_data_create();
	if (strcmp(vid, "obs_x264") == 0) {
		obs_data_set_string(vs, "rate_control", "CBR");
		obs_data_set_int(vs, "bitrate", kbps * 2 / 3);
		obs_data_set_string(vs, "preset", "veryfast");
	} else {
		obs_data_set_string(vs, "rate_control", "CBR");
		obs_data_set_int(vs, "bitrate", kbps);
		obs_data_set_string(vs, "preset2", "p5");
	}
	obs_data_set_int(vs, "keyint_sec", 2);
	g->venc = obs_video_encoder_create(vid, "aivc_video", vs, NULL);
	obs_data_release(vs);

	obs_data_t *as = obs_data_create();
	obs_data_set_int(as, "bitrate", 160);
	g->aenc = obs_audio_encoder_create("ffmpeg_aac", "aivc_audio", as, 0, NULL);
	obs_data_release(as);

	if (!g->venc || !g->aenc) {
		blog_aivc(LOG_ERROR, "No se pudieron crear los codificadores (%s / ffmpeg_aac)", vid);
		ring_stop();
		return false;
	}
	obs_encoder_set_video(g->venc, vsrc);
	obs_encoder_set_audio(g->aenc, obs_get_audio());

	os_mkdirs(g->clip_dir);
	{
		struct dstr probe = {0};
		dstr_printf(&probe, "%s/raw/.aivc_test", g->clip_dir);
		struct dstr rawd = {0};
		dstr_printf(&rawd, "%s/raw", g->clip_dir);
		os_mkdirs(rawd.array);
		bool okw = os_quick_write_utf8_file(probe.array, "ok", 2, false);
		os_unlink(probe.array);
		if (!okw)
			blog_aivc(LOG_ERROR, "No se puede escribir en %s (¿disco desconectado o sin permiso?)", rawd.array);
		dstr_free(&probe);
		dstr_free(&rawd);
	}
	struct dstr raw = {0};
	dstr_printf(&raw, "%s/raw", g->clip_dir);
	os_mkdirs(raw.array);

	obs_data_t *os = obs_data_create();
	obs_data_set_string(os, "directory", raw.array);
	obs_data_set_string(os, "format", "AIVC %CCYY-%MM-%DD %hh-%mm-%ss");
	obs_data_set_string(os, "extension", "mp4");
	obs_data_set_bool(os, "allow_spaces", true);
	obs_data_set_int(os, "max_time_sec", g->buffer_seconds);
	obs_data_set_int(os, "max_size_mb", 4096);
	g->ring = obs_output_create("replay_buffer", "aivc_ring", os, NULL);
	obs_data_release(os);
	dstr_free(&raw);

	if (!g->ring) {
		blog_aivc(LOG_ERROR, "No se pudo crear la salida replay_buffer");
		ring_stop();
		return false;
	}
	obs_output_set_video_encoder(g->ring, g->venc);
	obs_output_set_audio_encoder(g->ring, g->aenc, 0);

	signal_handler_t *sh = obs_output_get_signal_handler(g->ring);
	signal_handler_connect(sh, "saved", ring_saved_cb, NULL);

	g->ring_active = obs_output_start(g->ring);
	if (!g->ring_active) {
		const char *err = obs_output_get_last_error(g->ring);
		blog_aivc(LOG_ERROR, "No se pudo iniciar el búfer: %s", err ? err : "desconocido");
		ring_stop();
		return false;
	}
	blog_aivc(LOG_INFO, "Búfer activo: %d s, %ux%u a %d kbps, codificador %s, carpeta %s", g->buffer_seconds, g->ring_w,
		  g->ring_h, kbps, vid, g->clip_dir);
	return true;
}

static void save_clip(const char *trigger)
{
	if (!g || !g->ring || !obs_output_active(g->ring)) {
		blog_aivc(LOG_WARNING, "Guardar clip: el búfer no está activo");
		return;
	}
	pthread_mutex_lock(&g->mutex);
	strncpy(g->last_trigger, trigger, sizeof(g->last_trigger) - 1);
	g->last_trigger[sizeof(g->last_trigger) - 1] = 0;
	pthread_mutex_unlock(&g->mutex);

	calldata_t cd = {0};
	proc_handler_call(obs_output_get_proc_handler(g->ring), "save", &cd);
	calldata_free(&cd);
	g->last_save_ns = os_gettime_ns();
	/* Viral Moments Director: el momento abierto viaja con este clip */
	if (strcmp(trigger, "continuo") != 0) {
		const char *dfile = aivc_reaction_moment_close(g->last_save_ns, g->clip_dir);
		pthread_mutex_lock(&g->mutex);
		snprintf(g->director_file, sizeof(g->director_file), "%s", dfile ? dfile : "");
		pthread_mutex_unlock(&g->mutex);
	}
}

bool aivc_trigger_moment(const char *trigger)
{
	if (!g || !g->ring || !obs_output_active(g->ring))
		return false;
	if (os_atomic_load_long(&g->trigger_pending))
		return true;
	snprintf(g->moment_trigger, sizeof(g->moment_trigger), "%s", trigger ? trigger : "director");
	g->trigger_level = 0.6f;
	g->trigger_ns = os_gettime_ns();
	os_atomic_set_long(&g->trigger_pending, 1);
	return true;
}

/* ------------------------------------------------------------------ */
/* Detección automática por audio                                       */
/* ------------------------------------------------------------------ */

static void audio_capture_cb(void *param, obs_source_t *source, const struct audio_data *audio, bool muted)
{
	UNUSED_PARAMETER(source);
	if (!g || muted || !audio->data[0] || !audio->frames)
		return;
	struct detector *d = &g->det[(intptr_t)param];

	const float *s = (const float *)audio->data[0];
	double sum = 0.0;
	for (uint32_t i = 0; i < audio->frames; i++)
		sum += (double)s[i] * s[i];
	double rms = sqrt(sum / audio->frames);
	double db = rms > 1e-9 ? 20.0 * log10(rms) : -90.0;

	const struct audio_output_info *ai = audio_output_get_info(obs_get_audio());
	double block_ms = ai && ai->samples_per_sec ? 1000.0 * audio->frames / ai->samples_per_sec : 21.0;

	/* nivel corto (~150 ms) y línea base lenta (~20 s), solo con voz/sonido presente */
	double a_short = block_ms / 150.0;
	if (a_short > 1.0)
		a_short = 1.0;
	d->short_db += (db - d->short_db) * a_short;
	if (db > -60.0) {
		double a_base = block_ms / 20000.0;
		d->baseline_db += (db - d->baseline_db) * a_base;
	}
	if ((intptr_t)param == 0)
		os_atomic_set_long(&g->current_level_x10, (long)(d->short_db * 10.0));

	if (!g->auto_detect || os_atomic_load_long(&g->trigger_pending))
		return;

	bool loud = d->short_db > d->baseline_db + g->sensitivity_db + d->extra_db && d->short_db > -35.0;
	d->above_ms = loud ? d->above_ms + (int)block_ms : 0;

	uint64_t now = os_gettime_ns();
	bool cooled = now - g->last_save_ns > (uint64_t)g->cooldown_s * 1000000000ULL;
	if (d->above_ms >= 400 && cooled) {
		double excess = d->short_db - (d->baseline_db + g->sensitivity_db + d->extra_db);
		double lv = 0.45 + excess / 16.0;
		g->trigger_level = (float)(lv < 0 ? 0 : lv > 1 ? 1 : lv);
		snprintf(g->moment_trigger, sizeof(g->moment_trigger), "auto");
		g->trigger_ns = now;
		d->above_ms = 0;
		os_atomic_set_long(&g->trigger_pending, 1);
	}
}

static void detect_detach(void)
{
	for (intptr_t i = 0; i < 2; i++) {
		struct detector *d = &g->det[i];
		if (!d->weak)
			continue;
		obs_source_t *src = obs_weak_source_get_source(d->weak);
		if (src) {
			obs_source_remove_audio_capture_callback(src, audio_capture_cb, (void *)i);
			obs_source_release(src);
		}
		obs_weak_source_release(d->weak);
		d->weak = NULL;
	}
}

/* Si no se eligió fuente, se usa el primer micrófono (captura de entrada de audio) */
static bool find_first_mic(void *param, obs_source_t *src)
{
	obs_source_t **out = param;
	const char *id = obs_source_get_unversioned_id(src);
	if (id && (strcmp(id, "wasapi_input_capture") == 0 || strcmp(id, "pulse_input_capture") == 0 ||
		   strcmp(id, "coreaudio_input_capture") == 0)) {
		*out = obs_source_get_ref(src);
		return false;
	}
	return true;
}

static bool find_first_desktop(void *param, obs_source_t *src)
{
	obs_source_t **out = param;
	const char *id = obs_source_get_unversioned_id(src);
	if (id && (strcmp(id, "wasapi_output_capture") == 0 || strcmp(id, "pulse_output_capture") == 0 ||
		   strcmp(id, "coreaudio_output_capture") == 0)) {
		*out = obs_source_get_ref(src);
		return false;
	}
	return true;
}

static obs_source_t *find_global(bool (*finder)(void *, obs_source_t *))
{
	obs_source_t *src = NULL;
	for (uint32_t ch = 1; ch < 7 && !src; ch++) {
		obs_source_t *s = obs_get_output_source(ch);
		if (s) {
			obs_source_t *tmp = NULL;
			finder(&tmp, s);
			src = tmp;
			obs_source_release(s);
		}
	}
	if (!src)
		obs_enum_sources(finder, &src);
	return src;
}

static void attach_one(intptr_t i, obs_source_t *src, double extra)
{
	struct detector *d = &g->det[i];
	d->baseline_db = -45.0;
	d->short_db = -60.0;
	d->above_ms = 0;
	d->extra_db = extra;
	obs_source_add_audio_capture_callback(src, audio_capture_cb, (void *)i);
	d->weak = obs_source_get_weak_source(src);
	blog_aivc(LOG_INFO, "Detección por audio en '%s' (sensibilidad +%.0f dB)", obs_source_get_name(src),
		  g->sensitivity_db + extra);
}

static void detect_attach(void)
{
	detect_detach();
	if (g->det_mic) {
		obs_source_t *src = *g->detect_source ? obs_get_source_by_name(g->detect_source) : find_global(find_first_mic);
		if (src) {
			attach_one(0, src, 0.0);
			obs_source_release(src);
		} else
			blog_aivc(LOG_WARNING, "Micrófono para la detección no encontrado");
	}
	if (g->det_desktop) {
		obs_source_t *src = find_global(find_first_desktop);
		if (src) {
			attach_one(1, src, 4.0);
			obs_source_release(src);
		} else
			blog_aivc(LOG_WARNING, "Audio del escritorio para la detección no encontrado");
	}
}

void aivc_live_hide_reapply(void); /* aivc-live.inc.c */

/* carpeta de grabaciones de OBS y última grabación (se leen en el hilo de la interfaz; el panel las usa para el
   Render PRO y para el control de espacio) */
static char g_rec_dir[512], g_last_rec[512];
static void rec_paths_update(void)
{
	char *d = obs_frontend_get_current_record_output_path();
	if (d) {
		snprintf(g_rec_dir, sizeof(g_rec_dir), "%s", d);
		bfree(d);
	}
	char *l = obs_frontend_get_last_recording();
	if (l) {
		snprintf(g_last_rec, sizeof(g_last_rec), "%s", l);
		bfree(l);
	}
}

/* Enlace con el Panel del Creador (proceso aparte): estado de OBS y petición «Crear clip ahora» */
static float link_status_t = 10.0f, link_req_t = 0.0f;
static void link_tick(float seconds)
{
	link_req_t += seconds;
	if (link_req_t >= 0.5f) {
		link_req_t = 0.0f;
		char *req = shared_path("save_request");
		if (req && os_file_exists(req)) {
			os_unlink(req);
			if (g->ring_active) {
				blog_aivc(LOG_INFO, "Clip pedido desde el Panel del Creador");
				save_clip("panel");
			} else {
				blog_aivc(LOG_WARNING, "Clip pedido desde el panel, pero el búfer no está activo");
			}
			link_status_t = 10.0f;
		}
		bfree(req);
	}
	link_status_t += seconds;
	if (link_status_t < 2.0f)
		return;
	link_status_t = 0.0f;
	char *path = shared_path("obs_status.json");
	if (!path)
		return;
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "plugin_version", PLUGIN_VERSION);
	obs_data_set_string(d, "obs_version", obs_get_version_string());
	obs_data_set_int(d, "time", (long long)time(NULL));
	obs_data_set_bool(d, "ring_active", g->ring_active);
	obs_data_set_string(d, "rec_dir", g_rec_dir);
	obs_data_set_string(d, "last_recording", g_last_rec);
	obs_data_set_int(d, "buffer_seconds", g->buffer_seconds);
	obs_data_set_int(d, "width", g->ring_w);
	obs_data_set_int(d, "height", g->ring_h);
	obs_data_set_string(d, "encoder", g->venc_id);
	obs_data_set_bool(d, "auto_detect", g->auto_detect);
	obs_data_set_bool(d, "continuous", g->continuous);
	obs_data_set_bool(d, "detecting", os_atomic_load_long(&g->trigger_pending) != 0);
	obs_data_set_int(d, "clips_session", g->clips_session);
	obs_data_set_string(d, "last_trigger", g->last_trigger);
	obs_data_set_bool(d, "streaming", obs_frontend_streaming_active());
	obs_data_set_bool(d, "recording", obs_frontend_recording_active());
	obs_data_save_json_safe(d, path, "tmp", NULL);
	obs_data_release(d);
	bfree(path);
}

static void tick_cb(void *param, float seconds)
{
	UNUSED_PARAMETER(param);
	aivc_capture_tick(seconds);
	if (!g)
		return;
	link_tick(seconds);
	uint64_t now = os_gettime_ns();
	if (g->continuous && g->ring_active && !os_atomic_load_long(&g->trigger_pending)) {
		/* captura continua: guardar cada (búfer − 10 s) y dejar que la IA elija o descarte */
		int every = cont_every();
		if (!g->last_save_ns)
			g->last_save_ns = now;
		if (now - g->last_save_ns >= (uint64_t)every * 1000000000ULL) {
			blog_aivc(LOG_INFO, "Captura continua: guardando los últimos %d s para que la IA elija", g->buffer_seconds);
			save_clip("continuo");
		}
	}
	if (!os_atomic_load_long(&g->trigger_pending)) {
		g->beeped = false;
		return;
	}
	if (!g->beeped) { /* aviso al instante de detectar: tiempo para reaccionar */
		g->beeped = true;
		if (g->notify_detect)
			aivc_play_sound("detect.wav");
		aivc_reaction_moment_begin(g->trigger_ns, g->trigger_level, g->moment_trigger[0] ? g->moment_trigger : "auto");
	}
	/* mientras sigues dirigiendo efectos del momento, el guardado espera (con un máximo) */
	if (now - g->trigger_ns >= (uint64_t)g->postroll_s * 1000000000ULL && !aivc_reaction_moment_hold(now)) {
		os_atomic_set_long(&g->trigger_pending, 0);
		bool marked = strcmp(g->moment_trigger, "director") == 0;
		if (marked)
			blog_aivc(LOG_INFO, "Momento marcado desde el panel; guardando clip");
		else
			blog_aivc(LOG_INFO, "Momento detectado por audio; guardando clip");
		save_clip(marked ? "director" : "auto");
		g->moment_trigger[0] = 0;
	}
}

/* ------------------------------------------------------------------ */
/* Ajustes (fuente privada de control)                                  */
/* ------------------------------------------------------------------ */

static void read_settings(obs_data_t *s)
{
	g->enabled = obs_data_get_bool(s, "enabled");
	g->buffer_seconds = (int)obs_data_get_int(s, "buffer_seconds");
	const char *dir = obs_data_get_string(s, "clip_dir");
	if (dir && *dir) {
		strncpy(g->clip_dir, dir, sizeof(g->clip_dir) - 1);
		g->clip_dir[sizeof(g->clip_dir) - 1] = 0;
	} else
		default_clip_dir(g->clip_dir, sizeof(g->clip_dir));
	storage_save_root(g->clip_dir); /* la carpeta elegida se recuerda para el motor y el panel */
	aivc_capture_set_hide(obs_data_get_bool(s, "hide_obs"));
	aivc_live_hide_reapply(); /* si el creador usó el interruptor del panel, ese valor manda */
	g->auto_detect = obs_data_get_bool(s, "auto_detect");
	g->det_mic = obs_data_get_bool(s, "det_mic");
	g->det_desktop = obs_data_get_bool(s, "det_desktop");
	g->continuous = obs_data_get_bool(s, "continuous");
	g->full_res = obs_data_get_bool(s, "full_res");
	g->notify_detect = obs_data_get_bool(s, "notify_detect");
	g->notify_ready = obs_data_get_bool(s, "notify_ready");
	g->min_score = (int)obs_data_get_int(s, "min_score");
	g->cont_every_s = (int)obs_data_get_int(s, "cont_every_s");
	g->clip_min_s = (int)obs_data_get_int(s, "clip_min_s");
	g->clip_max_s = (int)obs_data_get_int(s, "clip_max_s");
	strncpy(g->detect_source, obs_data_get_string(s, "detect_source"), sizeof(g->detect_source) - 1);
	g->sensitivity_db = obs_data_get_double(s, "sensitivity_db");
	g->cooldown_s = (int)obs_data_get_int(s, "cooldown_s");
	g->postroll_s = (int)obs_data_get_int(s, "postroll_s");
	g->auto_process = obs_data_get_bool(s, "auto_process");
	strncpy(g->category, obs_data_get_string(s, "category"), sizeof(g->category) - 1);
	strncpy(g->language, obs_data_get_string(s, "language"), sizeof(g->language) - 1);
	g->fmt_9x16 = obs_data_get_bool(s, "fmt_9x16");
	g->fmt_1x1 = obs_data_get_bool(s, "fmt_1x1");
	g->fmt_16x9 = obs_data_get_bool(s, "fmt_16x9");
	strncpy(g->engine_path, obs_data_get_string(s, "engine_path"), sizeof(g->engine_path) - 1);
}

static void save_settings_file(obs_data_t *s)
{
	char *dir = obs_module_config_path("");
	if (dir) {
		os_mkdirs(dir);
		bfree(dir);
	}
	char *path = obs_module_config_path("settings.json");
	if (path) {
		obs_data_save_json_safe(s, path, "tmp", "bak");
		bfree(path);
	}
}

static const char *control_get_name(void *unused)
{
	UNUSED_PARAMETER(unused);
	return "PRO para OBS Studio";
}

static void control_defaults(obs_data_t *s)
{
	char dir[1024];
	default_clip_dir(dir, sizeof(dir));
	obs_data_set_default_bool(s, "enabled", true);
	obs_data_set_default_bool(s, "hide_obs", true);
	obs_data_set_default_bool(s, "det_mic", true);
	obs_data_set_default_bool(s, "det_desktop", true);
	obs_data_set_default_bool(s, "continuous", true);
	obs_data_set_default_bool(s, "full_res", true);
	obs_data_set_default_bool(s, "notify_detect", true);
	obs_data_set_default_bool(s, "notify_ready", true);
	obs_data_set_default_int(s, "min_score", 65);
	obs_data_set_default_int(s, "cont_every_s", 90);
	obs_data_set_default_int(s, "clip_min_s", 20);
	obs_data_set_default_int(s, "clip_max_s", 75);
	obs_data_set_default_int(s, "buffer_seconds", 300);
	obs_data_set_default_string(s, "clip_dir", dir);
	obs_data_set_default_bool(s, "auto_detect", true);
	obs_data_set_default_string(s, "detect_source", "");
	obs_data_set_default_double(s, "sensitivity_db", 14.0);
	obs_data_set_default_int(s, "cooldown_s", 60);
	obs_data_set_default_int(s, "postroll_s", 8);
	obs_data_set_default_bool(s, "auto_process", true);
	obs_data_set_default_string(s, "category", "gaming");
	obs_data_set_default_string(s, "language", "auto");
	obs_data_set_default_bool(s, "fmt_9x16", true);
	obs_data_set_default_bool(s, "fmt_1x1", false);
	obs_data_set_default_bool(s, "fmt_16x9", false);
	obs_data_set_default_string(s, "engine_path", "");
}

static void apply_settings(obs_data_t *s, bool restart_ring)
{
	int old_buf = g->buffer_seconds;
	bool old_en = g->enabled;
	char old_dir[1024];
	strncpy(old_dir, g->clip_dir, sizeof(old_dir));
	char old_src[256];
	strncpy(old_src, g->detect_source, sizeof(old_src));
	bool old_mic = g->det_mic, old_desk = g->det_desktop, old_full = g->full_res;

	read_settings(s);
	save_settings_file(s);

	if (restart_ring || old_buf != g->buffer_seconds || old_en != g->enabled || strcmp(old_dir, g->clip_dir) != 0 ||
	    old_full != g->full_res)
		ring_start();
	if (strcmp(old_src, g->detect_source) != 0 || old_mic != g->det_mic || old_desk != g->det_desktop ||
	    (!g->det[0].weak && !g->det[1].weak))
		detect_attach();
}

static void *control_create(obs_data_t *settings, obs_source_t *source)
{
	UNUSED_PARAMETER(source);
	UNUSED_PARAMETER(settings);
	return g;
}

static void control_destroy(void *data)
{
	UNUSED_PARAMETER(data);
}

static void control_update(void *data, obs_data_t *settings)
{
	UNUSED_PARAMETER(data);
	apply_settings(settings, false);
}

static bool add_audio_source(void *param, obs_source_t *src)
{
	obs_property_t *list = param;
	uint32_t flags = obs_source_get_output_flags(src);
	if (flags & OBS_SOURCE_AUDIO) {
		const char *name = obs_source_get_name(src);
		obs_property_list_add_string(list, name, name);
	}
	return true;
}

static bool btn_save(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	UNUSED_PARAMETER(data);
	save_clip("manual");
	return false;
}

static bool btn_open_folder(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	UNUSED_PARAMETER(data);
	os_mkdirs(g->clip_dir);
#ifdef _WIN32
	wchar_t *w = NULL;
	os_utf8_to_wcs_ptr(g->clip_dir, 0, &w);
	if (w)
		ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL);
	bfree(w);
#endif
	return false;
}

static char quality_report[1024];

void aivc_request_save(const char *trigger)
{
	if (g && g->ring_active)
		save_clip(trigger);
}

static bool btn_cam(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	UNUSED_PARAMETER(data);
	aivc_optimize_cameras(quality_report, sizeof(quality_report));
	return true; /* refrescar para mostrar el informe */
}

static bool btn_mic(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	UNUSED_PARAMETER(data);
	aivc_enhance_mic(quality_report, sizeof(quality_report));
	return true;
}

static bool btn_youtube(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	UNUSED_PARAMETER(data);
	obs_data_t *s = obs_source_get_settings(g->control);
	const char *url = obs_data_get_string(s, "yt_url");
	if (url && *url) {
		studio_start(); /* el reproductor lo sirve el Panel del Creador */
		aivc_add_youtube(url);
	}
	obs_data_release(s);
	return false;
}

static bool btn_studio(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	UNUSED_PARAMETER(data);
	studio_open();
	return false;
}

static bool btn_restart(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	UNUSED_PARAMETER(p);
	UNUSED_PARAMETER(data);
	obs_data_t *s = obs_source_get_settings(g->control);
	apply_settings(s, true);
	obs_data_release(s);
	return false;
}

static obs_properties_t *control_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();

	struct dstr status = {0};
	pthread_mutex_lock(&g->mutex);
	dstr_printf(&status, "%s %s\n%s: %s (%s)\n%s: %d\n%s: %s", T("Status.Version"), PLUGIN_VERSION, T("Status.Buffer"),
		    g->ring_active ? T("Status.Active") : T("Status.Inactive"), g->venc_id, T("Status.ClipsSession"),
		    g->clips_session, T("Status.LastClip"), *g->last_clip ? g->last_clip : "-");
	pthread_mutex_unlock(&g->mutex);
	obs_property_t *info = obs_properties_add_text(props, "status", status.array, OBS_TEXT_INFO);
	UNUSED_PARAMETER(info);
	dstr_free(&status);

	obs_properties_add_button(props, "btn_studio", T("OpenStudio"), btn_studio);
	obs_properties_add_button(props, "btn_save", T("SaveClipNow"), btn_save);
	obs_properties_add_button(props, "btn_open", T("OpenClipFolder"), btn_open_folder);

	obs_properties_t *buf = obs_properties_create();
	obs_properties_add_bool(buf, "enabled", T("BufferEnabled"));
	obs_properties_add_bool(buf, "full_res", T("FullRes"));
	obs_properties_add_int_slider(buf, "buffer_seconds", T("BufferSeconds"), 30, 600, 10);
	obs_properties_add_path(buf, "clip_dir", T("ClipFolder"), OBS_PATH_DIRECTORY, NULL, NULL);
	obs_properties_add_button(buf, "btn_restart", T("RestartBuffer"), btn_restart);
	obs_properties_add_group(props, "grp_buffer", T("Group.Buffer"), OBS_GROUP_NORMAL, buf);

	obs_properties_t *q = obs_properties_create();
	obs_properties_add_text(q, "q_help", T("Quality.Help"), OBS_TEXT_INFO);
	obs_properties_add_button(q, "btn_cam", T("Quality.Cam"), btn_cam);
	obs_properties_add_button(q, "btn_mic", T("Quality.Mic"), btn_mic);
	if (*quality_report)
		obs_properties_add_text(q, "q_report", quality_report, OBS_TEXT_INFO);
	obs_properties_add_group(props, "grp_quality", T("Group.Quality"), OBS_GROUP_NORMAL, q);

	obs_properties_t *cap = obs_properties_create();
	obs_properties_add_bool(cap, "hide_obs", T("HideObs"));
	obs_properties_add_text(cap, "cap_help", T("Capture.Help"), OBS_TEXT_INFO);
	obs_properties_add_text(cap, "yt_url", T("YouTube.Url"), OBS_TEXT_DEFAULT);
	obs_properties_add_button(cap, "btn_yt", T("YouTube.Add"), btn_youtube);
	obs_properties_add_group(props, "grp_capture", T("Group.Capture"), OBS_GROUP_NORMAL, cap);

	obs_properties_t *det = obs_properties_create();
	obs_properties_add_bool(det, "notify_detect", T("NotifyDetect"));
	obs_properties_add_bool(det, "notify_ready", T("NotifyReady"));
	obs_properties_add_bool(det, "continuous", T("Continuous"));
	obs_properties_add_int_slider(det, "min_score", T("MinScore"), 0, 90, 5);
	obs_properties_add_int_slider(det, "cont_every_s", T("ContEvery"), 45, 270, 15);
	obs_properties_add_int_slider(det, "clip_min_s", T("ClipMin"), 10, 60, 5);
	obs_properties_add_int_slider(det, "clip_max_s", T("ClipMax"), 30, 180, 5);
	obs_properties_add_bool(det, "auto_detect", T("AutoDetect"));
	obs_properties_add_bool(det, "det_mic", T("DetMic"));
	obs_properties_add_bool(det, "det_desktop", T("DetDesktop"));
	obs_property_t *list = obs_properties_add_list(det, "detect_source", T("DetectSource"), OBS_COMBO_TYPE_LIST,
						       OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(list, T("AutoMic"), "");
	obs_enum_sources(add_audio_source, list);
	obs_properties_add_float_slider(det, "sensitivity_db", T("Sensitivity"), 6.0, 30.0, 1.0);
	obs_properties_add_int_slider(det, "cooldown_s", T("Cooldown"), 10, 600, 5);
	obs_properties_add_int_slider(det, "postroll_s", T("Postroll"), 2, 30, 1);
	obs_properties_add_group(props, "grp_detect", T("Group.Detect"), OBS_GROUP_NORMAL, det);

	obs_properties_t *prod = obs_properties_create();
	obs_properties_add_bool(prod, "auto_process", T("AutoProcess"));
	obs_property_t *cat = obs_properties_add_list(prod, "category", T("Category"), OBS_COMBO_TYPE_LIST,
						      OBS_COMBO_FORMAT_STRING);
	const char *cats[] = {"gaming", "podcast", "interview", "reaction", "education", "sports", "events", "business"};
	for (size_t i = 0; i < sizeof(cats) / sizeof(cats[0]); i++) {
		struct dstr key = {0};
		dstr_printf(&key, "Category.%s", cats[i]);
		obs_property_list_add_string(cat, T(key.array), cats[i]);
		dstr_free(&key);
	}
	obs_property_t *lang = obs_properties_add_list(prod, "language", T("Language"), OBS_COMBO_TYPE_LIST,
						       OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(lang, T("Language.auto"), "auto");
	obs_property_list_add_string(lang, "Español", "es");
	obs_property_list_add_string(lang, "English", "en");
	obs_property_list_add_string(lang, "Português", "pt");
	obs_properties_add_bool(prod, "fmt_9x16", "9:16 (TikTok, Reels, Shorts)");
	obs_properties_add_bool(prod, "fmt_1x1", "1:1");
	obs_properties_add_bool(prod, "fmt_16x9", "16:9");
	obs_properties_add_path(prod, "engine_path", T("EnginePath"), OBS_PATH_FILE, "aivc-engine.exe (aivc-engine.exe)",
				NULL);
	obs_properties_add_group(props, "grp_prod", T("Group.Production"), OBS_GROUP_NORMAL, prod);

	return props;
}

static struct obs_source_info control_info = {
	.id = CONTROL_ID,
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_CAP_DISABLED,
	.get_name = control_get_name,
	.create = control_create,
	.destroy = control_destroy,
	.update = control_update,
	.get_defaults = control_defaults,
	.get_properties = control_properties,
};

/* ------------------------------------------------------------------ */
/* Integración con la interfaz de OBS                                  */
/* ------------------------------------------------------------------ */

static obs_hotkey_id hotkey_save = OBS_INVALID_HOTKEY_ID;

static void hotkey_save_cb(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);
	if (pressed)
		save_clip("hotkey");
}

static void tools_menu_cb(void *data)
{
	UNUSED_PARAMETER(data);
	if (g && g->control)
		obs_frontend_open_source_properties(g->control);
}

static void load_hotkey(void)
{
	char *path = obs_module_config_path("hotkeys.json");
	obs_data_t *d = path ? obs_data_create_from_json_file(path) : NULL;
	if (d) {
		obs_data_array_t *arr = obs_data_get_array(d, "save_clip");
		if (arr) {
			obs_hotkey_load(hotkey_save, arr);
			obs_data_array_release(arr);
		}
		obs_data_release(d);
	}
	bfree(path);
}

static void save_hotkey(void)
{
	char *path = obs_module_config_path("hotkeys.json");
	if (!path)
		return;
	obs_data_t *d = obs_data_create();
	obs_data_array_t *arr = obs_hotkey_save(hotkey_save);
	obs_data_set_array(d, "save_clip", arr);
	obs_data_save_json_safe(d, path, "tmp", "bak");
	obs_data_array_release(arr);
	obs_data_release(d);
	bfree(path);
}

static void frontend_event_cb(enum obs_frontend_event event, void *data)
{
	/* PRO Vertical primero: al terminar de cargar enciende su lienzo antes de que arranque el búfer de clips
	 * (OBS no enciende el vídeo de un lienzo con salidas activas); al salir suelta la vista previa y el lienzo */
	pv_ui_event(event);
	pv_core_event(event);
	aas_event(event);
	pm_event(event);
	if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING || event == OBS_FRONTEND_EVENT_RECORDING_STOPPED ||
	    event == OBS_FRONTEND_EVENT_PROFILE_CHANGED || event == OBS_FRONTEND_EVENT_RECORDING_STARTED)
		rec_paths_update();
	UNUSED_PARAMETER(data);
	if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING) {
		char *path = obs_module_config_path("settings.json");
		obs_data_t *s = path ? obs_data_create_from_json_file_safe(path, "bak") : NULL;
		bfree(path);
		if (!s)
			s = obs_data_create();
		{ /* la carpeta principal elegida en el panel tiene prioridad */
			obs_data_t *st = storage_load();
			const char *root = obs_data_get_string(st, "root");
			if (root && *root && strcmp(root, obs_data_get_string(s, "clip_dir")) != 0) {
				obs_data_set_string(s, "clip_dir", root);
				blog_aivc(LOG_INFO, "Carpeta principal desde el panel: %s", root);
			}
			obs_data_release(st);
		}
		/* migración v0.3: búfer de 5 min para clips de hasta 4 min en la captura continua */
		if (obs_data_get_int(s, "cfg_version") < 3) {
			if (obs_data_get_int(s, "buffer_seconds") < 300)
				obs_data_set_int(s, "buffer_seconds", 300);
			obs_data_set_int(s, "cfg_version", 3);
		}
		/* migración v0.4: la puntuación v2 es más realista (ya no satura en 85–99); el mínimo
		   antiguo por defecto (75) pasa a 65. Un valor elegido por el usuario se respeta. */
		if (obs_data_get_int(s, "cfg_version") < 4) {
			if (!obs_data_has_user_value(s, "min_score") || obs_data_get_int(s, "min_score") == 75)
				obs_data_set_int(s, "min_score", 65);
			obs_data_set_int(s, "cfg_version", 4);
		}
		g->control = obs_source_create_private(CONTROL_ID, "PRO para OBS Studio", s);
		obs_data_release(s);

		obs_data_t *cur = obs_source_get_settings(g->control);
		read_settings(cur);
		obs_data_release(cur);
		ring_start();
		detect_attach();
		load_hotkey();
		studio_start();
	} else if (event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED) {
		detect_attach();
	} else if (event == OBS_FRONTEND_EVENT_EXIT) {
		aivc_dock_on_exit(); /* OBS ya guardó la geometría y la disposición de paneles */
		save_hotkey();
		studio_stop();
		detect_detach();
		ring_stop();
		obs_source_release(g->control);
		g->control = NULL;
	}
}

bool obs_module_load(void)
{
	g = bzalloc(sizeof(struct aivc));
	pthread_mutex_init(&g->mutex, NULL);
	strcpy(g->category, "gaming");
	strcpy(g->language, "auto");
	g->fmt_9x16 = true;

	obs_register_source(&control_info);
	aivc_capture_register();
	aivc_reaction_register(); /* AI Reaction Studio (gestos y director; la IA corre en aivc-vision) */
	aivc_keep_awake();
	hotkey_save = obs_hotkey_register_frontend("aivc.save_clip", T("Hotkey.SaveClip"), hotkey_save_cb, NULL);
	obs_frontend_add_tools_menu_item("PRO para OBS Studio", tools_menu_cb, NULL);
	obs_frontend_add_tools_menu_item(T("Menu.Studio"), studio_menu_cb, NULL);
	obs_frontend_add_tools_menu_item(T("Menu.RestoreDock"), aivc_dock_restore_cb, NULL);
	aivc_dock_register(); /* antes de que OBS cree los paneles y restaure su disposición */
	pv_core_init();       /* PRO Vertical: segundo lienzo 1080x1920 (apagado hasta que el creador lo active) */
	pv_ui_init();         /* sus paneles nativos: vista previa, escenas, fuentes y transiciones verticales */
	aas_init();           /* AI Audio Studio: mezclador por aplicación, DSP de canal y su panel */
	pm_init();            /* Monitor PRO: telemetría de AI Game Booster junto a la vista previa y en su panel */
	obs_frontend_add_event_callback(frontend_event_cb, NULL);
	obs_add_tick_callback(tick_cb, NULL);

	blog_aivc(LOG_INFO, "Cargado v%s (compilado contra libobs %d.%d.%d)", PLUGIN_VERSION, LIBOBS_API_MAJOR_VER,
		  LIBOBS_API_MINOR_VER, LIBOBS_API_PATCH_VER);
	return true;
}

void obs_module_unload(void)
{
	pm_unload();
	aas_unload();
	pv_core_unload();
	aivc_reaction_unload();
	if (!g)
		return;
	obs_remove_tick_callback(tick_cb, NULL);
	obs_frontend_remove_event_callback(frontend_event_cb, NULL);
	if (hotkey_save != OBS_INVALID_HOTKEY_ID)
		obs_hotkey_unregister(hotkey_save);
	studio_stop();
	aivc_capture_unload();
	detect_detach();
	ring_stop();
	if (g->control)
		obs_source_release(g->control);
	pthread_mutex_destroy(&g->mutex);
	bfree(g);
	g = NULL;
	blog(LOG_INFO, "[ai-viral-clips] Descargado");
}

const char *obs_module_description(void)
{
	return "PRO para OBS Studio: búfer continuo, detección de momentos y producción de clips para redes sociales.";
}

/* ------------------------------------------------------------------ */
/* Ayudantes para AI Reaction Studio (aivc-reaction.c)                  */
/* ------------------------------------------------------------------ */
char *aivc_shared_path(const char *name)
{
	return shared_path(name);
}
char *aivc_find_engine(void)
{
	return find_engine();
}
void aivc_mic_levels(float *short_db, float *base_db)
{
	if (!g) {
		*short_db = -90.0f;
		*base_db = -60.0f;
		return;
	}
	*short_db = (float)g->det[0].short_db;
	*base_db = (float)g->det[0].baseline_db;
}
/* Modo vertical: OBS solo cambia el lienzo si ninguna salida usa el vídeo; el búfer de clips se pausa y vuelve. */
bool aivc_ring_pause(void)
{
	if (!g)
		return false;
	bool was = g->ring != NULL;
	ring_stop();
	return was;
}
void aivc_ring_resume(void)
{
	if (g)
		ring_start();
}
/* audio del escritorio/juego (detector 1) para el Director en Vivo */
void aivc_desk_levels(float *short_db, float *base_db)
{
	if (!g) {
		*short_db = -90.0f;
		*base_db = -60.0f;
		return;
	}
	*short_db = (float)g->det[1].short_db;
	*base_db = (float)g->det[1].baseline_db;
}
