/* SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
 *
 * PRO Vertical · salidas. Grabación y transmisión del lienzo vertical, independientes de las del lienzo principal:
 * su propio codificador de vídeo unido a obs_canvas_get_video() del lienzo vertical y audio de la mezcla 1 de OBS.
 * Flujo de referencia: Aitum Vertical Canvas 1.6.9 (StartRecord / StartStreamOutput), reescrito en C.
 */
#include "pv-outputs.h"
#include "pv-core.h"
#include <obs-module.h>
#include <util/platform.h>
#include <time.h>
#include <string.h>
#include <stdio.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>
#endif

#define LOGO(level, fmt, ...) blog(level, "[ai-viral-clips] PRO Vertical: " fmt, ##__VA_ARGS__)

static struct {
	struct pv_out_settings cfg;
	obs_output_t *rec, *str;
	obs_encoder_t *venc_rec, *venc_str, *aenc;
	obs_service_t *svc;
	char rec_file[1100];
	uint64_t rec_t0, str_t0;
	char msg[512];
	char enc_id[64];
	bool started_with_main_rec, started_with_main_str;
} PO;

static void pv_msg(bool ok, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(PO.msg, sizeof(PO.msg), fmt, ap);
	va_end(ap);
	LOGO(ok ? LOG_INFO : LOG_WARNING, "%s", PO.msg);
	pv_touch();
}

/* ------------------------------------------------------------------ ajustes */

static char *pv_out_path(const char *f)
{
	return obs_module_config_path(f);
}

static void pv_out_load(void)
{
	PO.cfg.rec_kbps = 0;
	PO.cfg.str_kbps = 6000;
	char *p = pv_out_path("pro-vertical-salidas.json");
	obs_data_t *d = p ? obs_data_create_from_json_file_safe(p, "bak") : NULL;
	bfree(p);
	if (d) {
		if (obs_data_has_user_value(d, "rec_kbps"))
			PO.cfg.rec_kbps = (int)obs_data_get_int(d, "rec_kbps");
		if (obs_data_has_user_value(d, "str_kbps"))
			PO.cfg.str_kbps = (int)obs_data_get_int(d, "str_kbps");
		PO.cfg.with_main_rec = obs_data_get_bool(d, "with_main_rec");
		PO.cfg.with_main_str = obs_data_get_bool(d, "with_main_str");
		snprintf(PO.cfg.server, sizeof(PO.cfg.server), "%s", obs_data_get_string(d, "server"));
		snprintf(PO.cfg.rec_dir, sizeof(PO.cfg.rec_dir), "%s", obs_data_get_string(d, "rec_dir"));
		obs_data_release(d);
	}
	char *k = pv_out_path("pro-vertical-clave.bin");
	PO.cfg.has_key = k && os_file_exists(k);
	bfree(k);
}

static void pv_out_save(void)
{
	char *dir = obs_module_config_path("");
	if (dir) {
		os_mkdirs(dir);
		bfree(dir);
	}
	char *p = pv_out_path("pro-vertical-salidas.json");
	if (!p)
		return;
	obs_data_t *d = obs_data_create();
	obs_data_set_int(d, "rec_kbps", PO.cfg.rec_kbps);
	obs_data_set_int(d, "str_kbps", PO.cfg.str_kbps);
	obs_data_set_bool(d, "with_main_rec", PO.cfg.with_main_rec);
	obs_data_set_bool(d, "with_main_str", PO.cfg.with_main_str);
	obs_data_set_string(d, "server", PO.cfg.server);
	obs_data_set_string(d, "rec_dir", PO.cfg.rec_dir);
	obs_data_save_json_safe(d, p, "tmp", "bak");
	obs_data_release(d);
	bfree(p);
}

void pv_out_get(struct pv_out_settings *s)
{
	*s = PO.cfg;
}

void pv_out_set(const struct pv_out_settings *s)
{
	bool had_key = PO.cfg.has_key;
	PO.cfg = *s;
	PO.cfg.has_key = had_key;
	if (PO.cfg.rec_kbps < 0 || PO.cfg.rec_kbps > 100000)
		PO.cfg.rec_kbps = 0;
	if (PO.cfg.str_kbps < 500 || PO.cfg.str_kbps > 50000)
		PO.cfg.str_kbps = 6000;
	/* el codificador se rehace con los ajustes nuevos la próxima vez (si no está en uso) */
	if (PO.venc_rec && !pv_rec_active()) {
		obs_encoder_release(PO.venc_rec);
		PO.venc_rec = NULL;
	}
	if (PO.venc_str && !pv_str_active()) {
		obs_encoder_release(PO.venc_str);
		PO.venc_str = NULL;
	}
	pv_out_save();
	pv_touch();
}

/* clave de transmisión: cifrada con DPAPI (solo este usuario de Windows la descifra); nunca se registra */
bool pv_out_set_key(const char *key)
{
	char *p = pv_out_path("pro-vertical-clave.bin");
	if (!p)
		return false;
	bool ok = false;
	if (!key || !*key) {
		os_unlink(p);
		ok = true;
	}
#ifdef _WIN32
	else {
		DATA_BLOB in = {(DWORD)strlen(key), (BYTE *)key}, out = {0};
		if (CryptProtectData(&in, L"PRO Vertical", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
			FILE *f = os_fopen(p, "wb");
			if (f) {
				ok = fwrite(out.pbData, 1, out.cbData, f) == out.cbData;
				fclose(f);
			}
			LocalFree(out.pbData);
		}
	}
#endif
	bfree(p);
	char *k = pv_out_path("pro-vertical-clave.bin");
	PO.cfg.has_key = k && os_file_exists(k);
	bfree(k);
	pv_msg(ok, ok ? (key && *key ? "clave de transmisión vertical guardada (cifrada)" : "clave de transmisión vertical borrada")
		      : "no se pudo guardar la clave");
	return ok;
}

static bool pv_out_key(char *out, size_t sz)
{
	out[0] = 0;
#ifdef _WIN32
	char *p = pv_out_path("pro-vertical-clave.bin");
	FILE *f = p ? os_fopen(p, "rb") : NULL;
	bfree(p);
	if (!f)
		return false;
	uint8_t buf[8192];
	size_t n = fread(buf, 1, sizeof(buf), f);
	fclose(f);
	bool ok = false;
	DATA_BLOB in = {(DWORD)n, buf}, plain = {0};
	if (n && CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &plain)) {
		size_t k = plain.cbData < sz - 1 ? plain.cbData : sz - 1;
		memcpy(out, plain.pbData, k);
		out[k] = 0;
		SecureZeroMemory(plain.pbData, plain.cbData);
		LocalFree(plain.pbData);
		ok = k > 0;
	}
	SecureZeroMemory(buf, sizeof(buf));
	return ok;
#else
	(void)sz;
	return false;
#endif
}

/* ------------------------------------------------------------------ codificadores */

static const char *pv_pick_encoder(void)
{
	static const char *ids[] = {"obs_nvenc_h264_tex", "jim_nvenc", "obs_nvenc_h264_cuda", "h264_texture_amf",
				    "obs_qsv11_v2", "obs_qsv11", "obs_x264"};
	for (size_t i = 0; i < sizeof(ids) / sizeof(*ids); i++)
		if (obs_get_encoder_codec(ids[i]))
			return ids[i];
	return "obs_x264";
}

const char *pv_out_encoder(void)
{
	return PO.enc_id;
}

static obs_encoder_t *pv_venc(const char *name, int kbps, bool cbr)
{
	obs_canvas_t *c = pv_canvas();
	video_t *v = c ? obs_canvas_get_video(c) : NULL;
	if (!v)
		return NULL;
	const char *id = pv_pick_encoder();
	snprintf(PO.enc_id, sizeof(PO.enc_id), "%s", id);
	obs_data_t *s = obs_data_create();
	bool x264 = strcmp(id, "obs_x264") == 0;
	bool cq = !cbr && kbps <= 0;
	if (cq) { /* calidad constante: el modo habitual para grabar */
		obs_data_set_string(s, "rate_control", x264 ? "CRF" : "CQP");
		obs_data_set_int(s, "crf", 20);
		obs_data_set_int(s, "cqp", 20);
		obs_data_set_int(s, "cq", 20);
	} else {
		obs_data_set_string(s, "rate_control", cbr ? "CBR" : "VBR");
		obs_data_set_int(s, "bitrate", kbps);
		obs_data_set_int(s, "max_bitrate", kbps * 3 / 2);
	}
	obs_data_set_int(s, "keyint_sec", 2);
	obs_data_set_string(s, "preset", x264 ? "veryfast" : "p5");
	obs_data_set_string(s, "preset2", "p5");
	obs_data_set_string(s, "profile", "high");
	obs_data_set_int(s, "bf", 2);
	obs_encoder_t *e = obs_video_encoder_create(id, name, s, NULL);
	obs_data_release(s);
	if (e)
		obs_encoder_set_video(e, v);
	return e;
}

static obs_encoder_t *pv_aenc(void)
{
	if (!PO.aenc) {
		obs_data_t *s = obs_data_create();
		obs_data_set_int(s, "bitrate", 192);
		PO.aenc = obs_audio_encoder_create("ffmpeg_aac", "PRO Vertical · audio", s, 0, NULL);
		obs_data_release(s);
		if (PO.aenc)
			obs_encoder_set_audio(PO.aenc, obs_get_audio());
	}
	return PO.aenc;
}

/* ------------------------------------------------------------------ grabación */

bool pv_rec_active(void)
{
	return PO.rec && obs_output_active(PO.rec);
}
const char *pv_rec_file(void)
{
	return PO.rec_file;
}
uint64_t pv_rec_elapsed_ns(void)
{
	return pv_rec_active() ? os_gettime_ns() - PO.rec_t0 : 0;
}

bool pv_rec_start(void)
{
	if (pv_rec_active())
		return true;
	if (!pv_ready()) {
		pv_msg(false, "activa PRO Vertical antes de grabar en vertical");
		return false;
	}
	char *dir = PO.cfg.rec_dir[0] ? bstrdup(PO.cfg.rec_dir) : obs_frontend_get_current_record_output_path();
	if (!dir || !*dir || !os_file_exists(dir)) {
		pv_msg(false, "la carpeta de grabación no existe (OBS: Ajustes → Salida, o la de PRO Vertical)");
		bfree(dir);
		return false;
	}
	char stamp[64];
	time_t now = time(NULL);
	struct tm tmv;
#ifdef _WIN32
	localtime_s(&tmv, &now);
#else
	localtime_r(&now, &tmv);
#endif
	strftime(stamp, sizeof(stamp), "%Y-%m-%d %H-%M-%S", &tmv);
	snprintf(PO.rec_file, sizeof(PO.rec_file), "%s/%s vertical.mp4", dir, stamp);
	bfree(dir);
	if (!PO.venc_rec)
		PO.venc_rec = pv_venc("PRO Vertical · vídeo (grabación)", PO.cfg.rec_kbps, false);
	if (!PO.rec)
		PO.rec = obs_output_create("ffmpeg_muxer", "PRO Vertical · grabación", NULL, NULL);
	if (!PO.venc_rec || !pv_aenc() || !PO.rec) {
		pv_msg(false, "no se pudo preparar el codificador de la grabación vertical");
		return false;
	}
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "path", PO.rec_file);
	obs_data_set_string(s, "muxer_settings", "movflags=frag_keyframe+empty_moov+delay_moov"); /* legible aunque OBS se cierre mal */
	obs_output_update(PO.rec, s);
	obs_data_release(s);
	obs_output_set_video_encoder(PO.rec, PO.venc_rec);
	obs_output_set_audio_encoder(PO.rec, PO.aenc, 0);
	if (!obs_output_start(PO.rec)) {
		const char *e = obs_output_get_last_error(PO.rec);
		pv_msg(false, "no se pudo empezar a grabar en vertical%s%s", e ? ": " : "", e ? e : "");
		return false;
	}
	PO.rec_t0 = os_gettime_ns();
	pv_msg(true, "grabando en vertical (%s): %s", PO.enc_id, PO.rec_file);
	return true;
}

void pv_rec_stop(void)
{
	if (pv_rec_active()) {
		obs_output_stop(PO.rec);
		pv_msg(true, "grabación vertical guardada: %s", PO.rec_file);
	}
}

/* ------------------------------------------------------------------ transmisión */

bool pv_str_active(void)
{
	return PO.str && obs_output_active(PO.str);
}
uint64_t pv_str_elapsed_ns(void)
{
	return pv_str_active() ? os_gettime_ns() - PO.str_t0 : 0;
}

bool pv_str_start(void)
{
	if (pv_str_active())
		return true;
	if (!pv_ready()) {
		pv_msg(false, "activa PRO Vertical antes de transmitir en vertical");
		return false;
	}
	char key[1024];
	if (!PO.cfg.server[0] || !pv_out_key(key, sizeof(key))) {
		pv_msg(false, "falta el servidor o la clave de la transmisión vertical (⚙ en el panel PRO Vertical)");
		return false;
	}
	obs_data_t *s = obs_data_create();
	obs_data_set_string(s, "server", PO.cfg.server);
	obs_data_set_string(s, "key", key);
#ifdef _WIN32
	SecureZeroMemory(key, sizeof(key));
#endif
	if (!PO.svc)
		PO.svc = obs_service_create_private("rtmp_custom", "PRO Vertical · servicio", s);
	else
		obs_service_update(PO.svc, s);
	obs_data_release(s);
	if (!PO.venc_str)
		PO.venc_str = pv_venc("PRO Vertical · vídeo (transmisión)", PO.cfg.str_kbps, true);
	if (!PO.str)
		PO.str = obs_output_create("rtmp_output", "PRO Vertical · transmisión", NULL, NULL);
	if (!PO.svc || !PO.venc_str || !pv_aenc() || !PO.str) {
		pv_msg(false, "no se pudo preparar la transmisión vertical");
		return false;
	}
	obs_output_set_service(PO.str, PO.svc);
	obs_output_set_video_encoder(PO.str, PO.venc_str);
	obs_output_set_audio_encoder(PO.str, PO.aenc, 0);
	if (!obs_output_start(PO.str)) {
		const char *e = obs_output_get_last_error(PO.str);
		pv_msg(false, "no se pudo empezar la transmisión vertical: %s", e ? e : "no se pudo conectar");
		return false;
	}
	PO.str_t0 = os_gettime_ns();
	pv_msg(true, "transmitiendo en vertical (%s)", PO.enc_id); /* el servidor y la clave no se registran */
	return true;
}

void pv_str_stop(void)
{
	if (pv_str_active()) {
		obs_output_stop(PO.str);
		pv_msg(true, "transmisión vertical detenida");
	}
}

const char *pv_out_message(void)
{
	return PO.msg;
}

/* ------------------------------------------------------------------ ciclo de vida */

void pv_outputs_init(void)
{
	memset(&PO, 0, sizeof(PO));
	pv_out_load();
}

void pv_outputs_event(enum obs_frontend_event event)
{
	switch (event) {
	case OBS_FRONTEND_EVENT_RECORDING_STARTED:
		if (PO.cfg.with_main_rec && pv_ready() && !pv_rec_active())
			PO.started_with_main_rec = pv_rec_start();
		break;
	case OBS_FRONTEND_EVENT_RECORDING_STOPPING:
		if (PO.started_with_main_rec)
			pv_rec_stop();
		PO.started_with_main_rec = false;
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STARTED:
		if (PO.cfg.with_main_str && pv_ready() && !pv_str_active())
			PO.started_with_main_str = pv_str_start();
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STOPPING:
		if (PO.started_with_main_str)
			pv_str_stop();
		PO.started_with_main_str = false;
		break;
	default:
		break;
	}
}

void pv_outputs_shutdown(void)
{
	if (PO.rec) {
		if (obs_output_active(PO.rec))
			obs_output_force_stop(PO.rec);
		obs_output_release(PO.rec);
		PO.rec = NULL;
	}
	if (PO.str) {
		if (obs_output_active(PO.str))
			obs_output_force_stop(PO.str);
		obs_output_release(PO.str);
		PO.str = NULL;
	}
	obs_encoder_release(PO.venc_rec);
	obs_encoder_release(PO.venc_str);
	obs_encoder_release(PO.aenc);
	obs_service_release(PO.svc);
	PO.venc_rec = PO.venc_str = PO.aenc = NULL;
	PO.svc = NULL;
}
