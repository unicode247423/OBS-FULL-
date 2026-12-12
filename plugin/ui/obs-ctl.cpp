// SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
//
// JARVIS · control total de OBS. Canal ancho: la orden llega como JSON (AIVC_C_OBS_CTL, hasta 1023 bytes) y el
// resultado se escribe como JSON en %LOCALAPPDATA%\AIViralClips\obsctl-<petición>.json, que lee el estudio.
// Todo se ejecuta en el hilo de la interfaz de OBS y cada cambio se COMPRUEBA leyendo de nuevo el estado real.
// Las operaciones destructivas o globales exigen "confirmado": true (JARVIS debe haber preguntado antes).
// Nunca se leen ni escriben claves de transmisión.
#include "obs-ctl.h"
extern "C" {
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <obs-hotkey.h>
#include <util/config-file.h>
#include <util/platform.h>
#include <util/dstr.h>
char *aivc_shared_path(const char *name); /* aivc-plugin.c */
bool aivc_ring_pause(void);               /* aivc-plugin.c */
void aivc_ring_resume(void);
}
#include <string>
#include <vector>
#include <algorithm>
#include <cstring>
#include <cmath>
#include <cctype>

namespace {

struct Res {
	obs_data_t *d = obs_data_create();
	~Res() { obs_data_release(d); }
	void fail(const std::string &why)
	{
		obs_data_set_bool(d, "ok", false);
		obs_data_set_string(d, "resultado", why.c_str());
	}
	void ok(const std::string &what)
	{
		obs_data_set_bool(d, "ok", true);
		obs_data_set_string(d, "resultado", what.c_str());
	}
};

std::string low(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
	return s;
}
std::string S(obs_data_t *a, const char *k)
{
	const char *v = obs_data_get_string(a, k);
	return v ? v : "";
}
bool has(obs_data_t *a, const char *k)
{
	return obs_data_has_user_value(a, k);
}

// --------------------------------------------------------------------- búsquedas
obs_source_t *scene_by_name(const std::string &name) // ref nueva; vacío = escena actual del programa
{
	if (name.empty())
		return obs_frontend_get_current_scene();
	obs_source_t *s = obs_get_source_by_name(name.c_str());
	if (s && !obs_source_is_scene(s)) {
		obs_source_release(s);
		return nullptr;
	}
	return s;
}
obs_sceneitem_t *item_in(obs_source_t *scene_src, const std::string &name) // sin ref
{
	obs_scene_t *sc = obs_scene_from_source(scene_src);
	return sc ? obs_scene_find_source_recursive(sc, name.c_str()) : nullptr;
}
// escena donde está la fuente: la pedida; si no se pidió, la actual y después cualquier otra que la contenga (ref nueva)
obs_source_t *scene_with(const std::string &scene_name, const std::string &src_name)
{
	obs_source_t *sc = scene_by_name(scene_name);
	if (!scene_name.empty() || (sc && item_in(sc, src_name)))
		return sc;
	obs_source_release(sc);
	struct obs_frontend_source_list scenes = {};
	obs_frontend_get_scenes(&scenes);
	obs_source_t *found = nullptr;
	for (size_t i = 0; i < scenes.sources.num && !found; i++)
		if (item_in(scenes.sources.array[i], src_name))
			found = obs_source_get_ref(scenes.sources.array[i]);
	obs_frontend_source_list_free(&scenes);
	return found;
}
std::string match_type(const std::string &want, bool filter) // id exacto o nombre visible
{
	const char *id = nullptr;
	std::string w = low(want), best;
	for (size_t i = 0; filter ? obs_enum_filter_types(i, &id) : obs_enum_input_types(i, &id); i++) {
		if (!id)
			continue;
		const char *dn = obs_source_get_display_name(id);
		if (low(id) == w || (dn && low(dn) == w))
			return id;
		if (best.empty() && dn && low(dn).find(w) != std::string::npos)
			best = id;
	}
	return best;
}
const char *prop_type(enum obs_property_type t)
{
	switch (t) {
	case OBS_PROPERTY_BOOL: return "bool";
	case OBS_PROPERTY_INT: return "int";
	case OBS_PROPERTY_FLOAT: return "float";
	case OBS_PROPERTY_TEXT: return "text";
	case OBS_PROPERTY_PATH: return "path";
	case OBS_PROPERTY_LIST: return "list";
	case OBS_PROPERTY_COLOR: return "color";
	case OBS_PROPERTY_COLOR_ALPHA: return "color_alpha";
	case OBS_PROPERTY_BUTTON: return "button";
	case OBS_PROPERTY_FONT: return "font";
	case OBS_PROPERTY_EDITABLE_LIST: return "editable_list";
	case OBS_PROPERTY_FRAME_RATE: return "frame_rate";
	case OBS_PROPERTY_GROUP: return "group";
	default: return "otro";
	}
}

void props_to_array(obs_properties_t *props, obs_data_t *settings, obs_data_array_t *arr, int depth = 0)
{
	for (obs_property_t *p = obs_properties_first(props); p; obs_property_next(&p)) {
		if (!obs_property_visible(p))
			continue;
		const char *name = obs_property_name(p);
		enum obs_property_type t = obs_property_get_type(p);
		if (t == OBS_PROPERTY_GROUP && depth < 3) {
			props_to_array(obs_property_group_content(p), settings, arr, depth + 1);
			continue;
		}
		if (t == OBS_PROPERTY_BUTTON)
			continue;
		if (name && (strstr(name, "key") || strstr(name, "password") || strstr(name, "token")))
			continue; // nunca exponer secretos
		obs_data_t *o = obs_data_create();
		obs_data_set_string(o, "clave", name ? name : "");
		obs_data_set_string(o, "descripcion", obs_property_description(p) ? obs_property_description(p) : "");
		obs_data_set_string(o, "tipo", prop_type(t));
		switch (t) {
		case OBS_PROPERTY_BOOL: obs_data_set_bool(o, "valor", obs_data_get_bool(settings, name)); break;
		case OBS_PROPERTY_INT:
			obs_data_set_int(o, "valor", obs_data_get_int(settings, name));
			obs_data_set_int(o, "min", obs_property_int_min(p));
			obs_data_set_int(o, "max", obs_property_int_max(p));
			break;
		case OBS_PROPERTY_FLOAT:
			obs_data_set_double(o, "valor", obs_data_get_double(settings, name));
			obs_data_set_double(o, "min", obs_property_float_min(p));
			obs_data_set_double(o, "max", obs_property_float_max(p));
			break;
		case OBS_PROPERTY_TEXT:
			if (obs_property_text_type(p) != OBS_TEXT_PASSWORD)
				obs_data_set_string(o, "valor", obs_data_get_string(settings, name));
			break;
		case OBS_PROPERTY_PATH: obs_data_set_string(o, "valor", obs_data_get_string(settings, name)); break;
		case OBS_PROPERTY_COLOR:
		case OBS_PROPERTY_COLOR_ALPHA: obs_data_set_int(o, "valor", obs_data_get_int(settings, name)); break;
		case OBS_PROPERTY_LIST: {
			enum obs_combo_format f = obs_property_list_format(p);
			obs_data_array_t *opts = obs_data_array_create();
			size_t n = std::min<size_t>(obs_property_list_item_count(p), 40);
			for (size_t i = 0; i < n; i++) {
				obs_data_t *it = obs_data_create();
				obs_data_set_string(it, "nombre", obs_property_list_item_name(p, i));
				if (f == OBS_COMBO_FORMAT_INT)
					obs_data_set_int(it, "valor", obs_property_list_item_int(p, i));
				else if (f == OBS_COMBO_FORMAT_FLOAT)
					obs_data_set_double(it, "valor", obs_property_list_item_float(p, i));
				else if (f == OBS_COMBO_FORMAT_BOOL)
					obs_data_set_bool(it, "valor", obs_property_list_item_bool(p, i));
				else
					obs_data_set_string(it, "valor", obs_property_list_item_string(p, i));
				obs_data_array_push_back(opts, it);
				obs_data_release(it);
			}
			obs_data_set_array(o, "opciones", opts);
			obs_data_array_release(opts);
			if (f == OBS_COMBO_FORMAT_INT)
				obs_data_set_int(o, "valor", obs_data_get_int(settings, name));
			else if (f == OBS_COMBO_FORMAT_FLOAT)
				obs_data_set_double(o, "valor", obs_data_get_double(settings, name));
			else if (f == OBS_COMBO_FORMAT_BOOL)
				obs_data_set_bool(o, "valor", obs_data_get_bool(settings, name));
			else
				obs_data_set_string(o, "valor", obs_data_get_string(settings, name));
			break;
		}
		default: break;
		}
		obs_data_array_push_back(arr, o);
		obs_data_release(o);
		if (obs_data_array_count(arr) >= 150)
			return;
	}
}

// compara un ajuste pedido con el aplicado (como JSON de un solo elemento)
bool same_item(obs_data_t *want, obs_data_t *got, const char *key)
{
	obs_data_item_t *a = obs_data_item_byname(want, key), *b = obs_data_item_byname(got, key);
	bool eq = false;
	if (a && b) {
		enum obs_data_type t = obs_data_item_gettype(a);
		if (t == OBS_DATA_STRING)
			eq = strcmp(obs_data_item_get_string(a), obs_data_item_get_string(b)) == 0;
		else if (t == OBS_DATA_NUMBER)
			eq = std::fabs(obs_data_item_get_double(a) - obs_data_item_get_double(b)) < 1e-6;
		else if (t == OBS_DATA_BOOLEAN)
			eq = obs_data_item_get_bool(a) == obs_data_item_get_bool(b);
		else
			eq = true; // objetos/arreglos: OBS los guarda tal cual
	}
	obs_data_item_release(&a);
	obs_data_item_release(&b);
	return eq;
}

bool need_confirm(obs_data_t *a, Res &r, const std::string &what)
{
	if (obs_data_get_bool(a, "confirmado"))
		return false;
	obs_data_set_bool(r.d, "necesita_confirmacion", true);
	r.fail("pregunta antes al creador y repite con confirmado=true: " + what);
	return true;
}

// --------------------------------------------------------------------- operaciones
void op_estado(Res &r)
{
	struct obs_video_info ovi = {};
	obs_get_video_info(&ovi);
	obs_source_t *cs = obs_frontend_get_current_scene();
	char *prof = obs_frontend_get_current_profile(), *coll = obs_frontend_get_current_scene_collection();
	obs_data_set_string(r.d, "escena", cs ? obs_source_get_name(cs) : "");
	obs_data_set_string(r.d, "perfil", prof ? prof : "");
	obs_data_set_string(r.d, "coleccion", coll ? coll : "");
	obs_data_set_bool(r.d, "grabando", obs_frontend_recording_active());
	obs_data_set_bool(r.d, "grabacion_pausada", obs_frontend_recording_paused());
	obs_data_set_bool(r.d, "transmitiendo", obs_frontend_streaming_active());
	obs_data_set_bool(r.d, "bufer_repeticion", obs_frontend_replay_buffer_active());
	obs_data_set_bool(r.d, "camara_virtual", obs_frontend_virtualcam_active());
	obs_data_set_bool(r.d, "modo_estudio", obs_frontend_preview_program_mode_active());
	obs_data_set_string(r.d, "lienzo", (std::to_string(ovi.base_width) + "x" + std::to_string(ovi.base_height)).c_str());
	obs_data_set_string(r.d, "salida", (std::to_string(ovi.output_width) + "x" + std::to_string(ovi.output_height)).c_str());
	obs_data_set_double(r.d, "fps", ovi.fps_den ? (double)ovi.fps_num / ovi.fps_den : 0);
	obs_data_set_double(r.d, "fps_reales", obs_get_active_fps());
	obs_data_set_int(r.d, "transicion_ms", obs_frontend_get_transition_duration());
	char *rp = obs_frontend_get_current_record_output_path();
	obs_data_set_string(r.d, "carpeta_grabacion", rp ? rp : "");
	bfree(rp);
	bfree(prof);
	bfree(coll);
	obs_source_release(cs);
	r.ok("estado de OBS leído");
}

void op_listar_fuentes(Res &r)
{
	obs_data_array_t *arr = obs_data_array_create();
	obs_enum_sources(
		[](void *p, obs_source_t *s) {
			obs_data_t *o = obs_data_create();
			obs_data_set_string(o, "nombre", obs_source_get_name(s));
			obs_data_set_string(o, "tipo", obs_source_get_unversioned_id(s));
			obs_data_set_string(o, "tipo_visible", obs_source_get_display_name(obs_source_get_id(s)));
			uint32_t f = obs_source_get_output_flags(s);
			obs_data_set_bool(o, "audio", (f & OBS_SOURCE_AUDIO) != 0);
			obs_data_set_bool(o, "video", (f & OBS_SOURCE_VIDEO) != 0);
			obs_data_set_bool(o, "activa", obs_source_active(s));
			if (f & OBS_SOURCE_AUDIO) {
				float v = obs_source_get_volume(s);
				obs_data_set_double(o, "volumen_db", v > 0 ? 20.0 * std::log10(v) : -100.0);
				obs_data_set_bool(o, "silenciada", obs_source_muted(s));
			}
			std::string fl;
			obs_source_enum_filters(
				s,
				[](obs_source_t *, obs_source_t *f, void *q) {
					auto *str = static_cast<std::string *>(q);
					*str += (str->empty() ? "" : ", ") + std::string(obs_source_get_name(f)) +
						(obs_source_enabled(f) ? "" : " (desactivado)");
				},
				&fl);
			obs_data_set_string(o, "filtros", fl.c_str());
			obs_data_array_push_back(static_cast<obs_data_array_t *>(p), o);
			obs_data_release(o);
			return true;
		},
		arr);
	obs_data_set_array(r.d, "fuentes", arr);
	size_t n = obs_data_array_count(arr);
	obs_data_array_release(arr);
	r.ok(std::to_string(n) + " fuentes");
}

void op_listar_escenas(Res &r)
{
	obs_data_array_t *arr = obs_data_array_create();
	struct obs_frontend_source_list scenes = {};
	obs_frontend_get_scenes(&scenes);
	for (size_t i = 0; i < scenes.sources.num; i++) {
		obs_source_t *src = scenes.sources.array[i];
		obs_data_t *o = obs_data_create();
		obs_data_set_string(o, "escena", obs_source_get_name(src));
		obs_data_array_t *items = obs_data_array_create();
		obs_scene_enum_items(
			obs_scene_from_source(src),
			[](obs_scene_t *, obs_sceneitem_t *it, void *p) {
				obs_data_t *e = obs_data_create();
				obs_data_set_string(e, "fuente", obs_source_get_name(obs_sceneitem_get_source(it)));
				obs_data_set_bool(e, "visible", obs_sceneitem_visible(it));
				obs_data_set_bool(e, "bloqueado", obs_sceneitem_locked(it));
				struct vec2 pos, sc;
				obs_sceneitem_get_pos(it, &pos);
				obs_sceneitem_get_scale(it, &sc);
				obs_data_set_double(e, "x", pos.x);
				obs_data_set_double(e, "y", pos.y);
				obs_data_set_double(e, "escala_x", sc.x);
				obs_data_set_double(e, "escala_y", sc.y);
				obs_data_set_double(e, "rotacion", obs_sceneitem_get_rot(it));
				obs_data_array_push_back(static_cast<obs_data_array_t *>(p), e);
				obs_data_release(e);
				return true;
			},
			items);
		obs_data_set_array(o, "elementos", items);
		obs_data_array_release(items);
		obs_data_array_push_back(arr, o);
		obs_data_release(o);
	}
	obs_frontend_source_list_free(&scenes);
	obs_data_set_array(r.d, "escenas", arr);
	obs_data_array_release(arr);
	r.ok("escenas leídas");
}

void op_tipos(Res &r, bool filters)
{
	obs_data_array_t *arr = obs_data_array_create();
	const char *id = nullptr;
	for (size_t i = 0; filters ? obs_enum_filter_types(i, &id) : obs_enum_input_types(i, &id); i++) {
		if (!id)
			continue;
		uint32_t caps = obs_get_source_output_flags(id);
		if (caps & OBS_SOURCE_CAP_DISABLED)
			continue;
		obs_data_t *o = obs_data_create();
		obs_data_set_string(o, "tipo", id);
		obs_data_set_string(o, "nombre", obs_source_get_display_name(id));
		obs_data_array_push_back(arr, o);
		obs_data_release(o);
	}
	obs_data_set_array(r.d, "tipos", arr);
	obs_data_array_release(arr);
	r.ok(filters ? "tipos de filtro" : "tipos de fuente");
}

void op_propiedades(obs_data_t *a, Res &r)
{
	std::string name = S(a, "fuente");
	obs_source_t *s = obs_get_source_by_name(name.c_str());
	if (!s)
		return r.fail("no existe la fuente «" + name + "»");
	std::string filt = S(a, "filtro");
	obs_source_t *target = s;
	if (!filt.empty()) {
		target = obs_source_get_filter_by_name(s, filt.c_str());
		if (!target) {
			obs_source_release(s);
			return r.fail("«" + name + "» no tiene el filtro «" + filt + "»");
		}
	} else
		obs_source_get_ref(target);
	obs_properties_t *props = obs_source_properties(target);
	obs_data_t *st = obs_source_get_settings(target);
	obs_data_array_t *arr = obs_data_array_create();
	if (props)
		props_to_array(props, st, arr);
	obs_data_set_array(r.d, "propiedades", arr);
	obs_data_set_string(r.d, "tipo", obs_source_get_unversioned_id(target));
	size_t n = obs_data_array_count(arr);
	obs_data_array_release(arr);
	obs_data_release(st);
	obs_properties_destroy(props);
	obs_source_release(target);
	obs_source_release(s);
	r.ok(std::to_string(n) + " ajustes; usa «ajustar» con sus claves");
}

void op_ajustar(obs_data_t *a, Res &r)
{
	std::string name = S(a, "fuente"), filt = S(a, "filtro");
	obs_data_t *want = obs_data_get_obj(a, "ajustes");
	if (!want)
		return r.fail("faltan los ajustes (objeto «ajustes» con las claves de «propiedades»)");
	for (obs_data_item_t *it = obs_data_first(want); it; obs_data_item_next(&it)) {
		const char *k = obs_data_item_get_name(it);
		if (strstr(k, "key") || strstr(k, "password") || strstr(k, "token")) {
			obs_data_item_release(&it);
			obs_data_release(want);
			return r.fail("por seguridad JARVIS no cambia claves ni contraseñas");
		}
	}
	obs_source_t *s = obs_get_source_by_name(name.c_str());
	obs_source_t *target = s;
	if (s && !filt.empty())
		target = obs_source_get_filter_by_name(s, filt.c_str());
	else if (s)
		obs_source_get_ref(s);
	if (!target) {
		obs_source_release(s);
		obs_data_release(want);
		return r.fail(filt.empty() ? "no existe la fuente «" + name + "»" : "no existe el filtro «" + filt + "» en «" + name + "»");
	}
	{ // ajustes que son objetos (p. ej. «font»): se fusionan con el actual para no perder el resto (cara, estilo…)
		obs_data_t *cur = obs_source_get_settings(target);
		std::vector<std::string> objs;
		for (obs_data_item_t *it = obs_data_first(want); it; obs_data_item_next(&it))
			if (obs_data_item_gettype(it) == OBS_DATA_OBJECT)
				objs.push_back(obs_data_item_get_name(it));
		for (const std::string &key : objs) {
			const char *k = key.c_str();
			obs_data_t *w = obs_data_get_obj(want, k), *c = obs_data_get_obj(cur, k);
			if (c) {
				obs_data_t *m = obs_data_create();
				obs_data_apply(m, c);
				obs_data_apply(m, w);
				obs_data_set_obj(want, k, m);
				obs_data_release(m);
				obs_data_release(c);
			}
			obs_data_release(w);
		}
		obs_data_release(cur);
	}
	obs_source_update(target, want);
	obs_data_t *got = obs_source_get_settings(target);
	std::string bad, okk;
	for (obs_data_item_t *it = obs_data_first(want); it; obs_data_item_next(&it)) {
		const char *k = obs_data_item_get_name(it);
		(same_item(want, got, k) ? okk : bad) += std::string(okk.empty() && bad.empty() ? "" : ", ") + k;
	}
	obs_data_release(got);
	obs_data_release(want);
	obs_source_release(target);
	obs_source_release(s);
	if (bad.empty())
		r.ok("ajustes aplicados y comprobados: " + okk);
	else
		r.fail("OBS no aceptó: " + bad + (okk.empty() ? "" : " (sí: " + okk + ")"));
}

void op_crear(obs_data_t *a, Res &r)
{
	std::string type = match_type(S(a, "tipo"), false), name = S(a, "nombre");
	if (type.empty())
		return r.fail("tipo de fuente desconocido «" + S(a, "tipo") + "» (usa «tipos_fuente»)");
	if (name.empty())
		return r.fail("falta el nombre");
	obs_source_t *ex = obs_get_source_by_name(name.c_str());
	if (ex) {
		obs_source_release(ex);
		return r.fail("ya existe una fuente llamada «" + name + "»");
	}
	obs_source_t *scene = scene_by_name(S(a, "escena"));
	if (!scene)
		return r.fail("no existe la escena «" + S(a, "escena") + "»");
	obs_data_t *st = obs_data_get_obj(a, "ajustes");
	obs_source_t *src = obs_source_create(type.c_str(), name.c_str(), st, nullptr);
	obs_data_release(st);
	if (!src) {
		obs_source_release(scene);
		return r.fail("OBS no pudo crear la fuente");
	}
	obs_sceneitem_t *it = obs_scene_add(obs_scene_from_source(scene), src);
	bool ok = it && item_in(scene, name);
	if (ok && has(a, "visible"))
		obs_sceneitem_set_visible(it, obs_data_get_bool(a, "visible"));
	std::string sn = obs_source_get_name(scene);
	obs_source_release(src);
	obs_source_release(scene);
	ok ? r.ok("fuente «" + name + "» (" + type + ") creada en «" + sn + "»") : r.fail("no se pudo añadir a la escena");
}

void op_crear_escena(obs_data_t *a, Res &r)
{
	std::string name = S(a, "nombre");
	obs_source_t *ex = obs_get_source_by_name(name.c_str());
	if (ex || name.empty()) {
		obs_source_release(ex);
		return r.fail(name.empty() ? "falta el nombre" : "ya existe «" + name + "»");
	}
	obs_scene_t *sc = obs_scene_create(name.c_str());
	bool ok = sc != nullptr;
	if (ok && obs_data_get_bool(a, "activar"))
		obs_frontend_set_current_scene(obs_scene_get_source(sc));
	obs_scene_release(sc);
	ok ? r.ok("escena «" + name + "» creada") : r.fail("OBS no pudo crear la escena");
}

void op_eliminar(obs_data_t *a, Res &r)
{
	std::string clase = low(S(a, "clase")), name = S(a, "nombre");
	if (need_confirm(a, r, "eliminar " + clase + " «" + name + "»"))
		return;
	if (clase == "elemento") {
		obs_source_t *scene = scene_with(S(a, "escena"), name);
		obs_sceneitem_t *it = scene ? item_in(scene, name) : nullptr;
		if (it)
			obs_sceneitem_remove(it);
		bool ok = it && !item_in(scene, name);
		obs_source_release(scene);
		return ok ? r.ok("«" + name + "» quitado de la escena") : r.fail("no está «" + name + "» en esa escena");
	}
	if (clase == "filtro") {
		obs_source_t *s = obs_get_source_by_name(S(a, "fuente").c_str());
		obs_source_t *f = s ? obs_source_get_filter_by_name(s, name.c_str()) : nullptr;
		if (f)
			obs_source_filter_remove(s, f);
		obs_source_t *f2 = s && f ? obs_source_get_filter_by_name(s, name.c_str()) : nullptr;
		bool ok = f && !f2;
		obs_source_release(f2);
		obs_source_release(f);
		obs_source_release(s);
		return ok ? r.ok("filtro «" + name + "» eliminado") : r.fail("no existe ese filtro en esa fuente");
	}
	if (clase == "fuente" || clase == "escena") {
		obs_source_t *s = obs_get_source_by_name(name.c_str());
		if (!s)
			return r.fail("no existe «" + name + "»");
		if (clase == "escena") {
			struct obs_frontend_source_list scenes = {};
			obs_frontend_get_scenes(&scenes);
			size_t n = scenes.sources.num;
			obs_frontend_source_list_free(&scenes);
			if (!obs_source_is_scene(s) || n <= 1) {
				obs_source_release(s);
				return r.fail(n <= 1 ? "no se borra la única escena" : "«" + name + "» no es una escena");
			}
		}
		obs_source_remove(s);
		bool ok = obs_source_removed(s);
		obs_source_release(s);
		return ok ? r.ok(clase + " «" + name + "» eliminada") : r.fail("OBS no la eliminó");
	}
	r.fail("clase desconocida (elemento, fuente, escena o filtro)");
}

void op_renombrar(obs_data_t *a, Res &r)
{
	std::string name = S(a, "nombre"), nn = S(a, "nuevo");
	obs_source_t *s = obs_get_source_by_name(name.c_str()), *ex = obs_get_source_by_name(nn.c_str());
	bool ok = false;
	if (s && !ex && !nn.empty()) {
		obs_source_set_name(s, nn.c_str());
		ok = nn == obs_source_get_name(s);
	}
	obs_source_release(s);
	obs_source_release(ex);
	ok ? r.ok("«" + name + "» ahora se llama «" + nn + "»") : r.fail(!s ? "no existe «" + name + "»" : "nombre nuevo vacío u ocupado");
}

void op_transformar(obs_data_t *a, Res &r)
{
	std::string name = S(a, "fuente");
	obs_source_t *scene = scene_with(S(a, "escena"), name);
	obs_sceneitem_t *it = scene ? item_in(scene, name) : nullptr;
	if (!it) {
		obs_source_release(scene);
		return r.fail("no está «" + name + "» en esa escena");
	}
	struct obs_video_info ovi = {};
	obs_get_video_info(&ovi);
	const float W = (float)ovi.base_width, H = (float)ovi.base_height;
	obs_sceneitem_defer_update_begin(it);
	struct obs_transform_info ti;
	obs_sceneitem_get_info2(it, &ti);
	std::string fit = low(S(a, "ajuste"));
	if (fit == "rellenar" || fit == "ajustar" || fit == "estirar") {
		ti.alignment = OBS_ALIGN_LEFT | OBS_ALIGN_TOP;
		ti.pos.x = ti.pos.y = 0;
		ti.rot = 0;
		ti.bounds_type = fit == "rellenar" ? OBS_BOUNDS_SCALE_OUTER : fit == "ajustar" ? OBS_BOUNDS_SCALE_INNER : OBS_BOUNDS_STRETCH;
		ti.bounds_alignment = OBS_ALIGN_CENTER;
		ti.bounds.x = W;
		ti.bounds.y = H;
		ti.crop_to_bounds = fit == "rellenar";
	} else if (fit == "original") {
		ti.bounds_type = OBS_BOUNDS_NONE;
		ti.scale.x = ti.scale.y = 1;
		ti.rot = 0;
	}
	if (has(a, "x")) ti.pos.x = (float)obs_data_get_double(a, "x");
	if (has(a, "y")) ti.pos.y = (float)obs_data_get_double(a, "y");
	if (has(a, "escala")) ti.scale.x = ti.scale.y = (float)obs_data_get_double(a, "escala");
	if (has(a, "escala_x")) ti.scale.x = (float)obs_data_get_double(a, "escala_x");
	if (has(a, "escala_y")) ti.scale.y = (float)obs_data_get_double(a, "escala_y");
	if (has(a, "rotacion")) ti.rot = (float)obs_data_get_double(a, "rotacion");
	if (has(a, "ancho") && has(a, "alto")) {
		ti.bounds_type = OBS_BOUNDS_SCALE_INNER;
		ti.bounds.x = (float)obs_data_get_double(a, "ancho");
		ti.bounds.y = (float)obs_data_get_double(a, "alto");
	}
	if (low(S(a, "posicion")) == "centro") {
		ti.alignment = OBS_ALIGN_CENTER;
		ti.pos.x = W / 2;
		ti.pos.y = H / 2;
	}
	obs_sceneitem_set_info2(it, &ti);
	obs_data_t *c = obs_data_get_obj(a, "recorte");
	if (c) {
		struct obs_sceneitem_crop cr = {(int)obs_data_get_int(c, "izquierda"), (int)obs_data_get_int(c, "arriba"),
						 (int)obs_data_get_int(c, "derecha"), (int)obs_data_get_int(c, "abajo")};
		obs_sceneitem_set_crop(it, &cr);
		obs_data_release(c);
	}
	obs_sceneitem_defer_update_end(it);
	struct vec2 p, sc;
	obs_sceneitem_get_pos(it, &p);
	obs_sceneitem_get_scale(it, &sc);
	char b[200];
	snprintf(b, sizeof b, "«%s»: posición %.0f,%.0f · escala %.2f×%.2f · rotación %.0f°", name.c_str(), p.x, p.y, sc.x, sc.y,
		 obs_sceneitem_get_rot(it));
	obs_source_release(scene);
	r.ok(b);
}

void op_elemento(obs_data_t *a, Res &r) // visible, bloqueado, orden
{
	std::string name = S(a, "fuente");
	obs_source_t *scene = scene_with(S(a, "escena"), name);
	obs_sceneitem_t *it = scene ? item_in(scene, name) : nullptr;
	if (!it) {
		obs_source_release(scene);
		return r.fail("no está «" + name + "» en esa escena");
	}
	std::string done;
	if (has(a, "visible")) {
		bool v = obs_data_get_bool(a, "visible");
		obs_sceneitem_set_visible(it, v);
		done += obs_sceneitem_visible(it) == v ? (v ? "visible " : "oculta ") : "visibilidad NO aplicada ";
	}
	if (has(a, "bloqueado")) {
		bool v = obs_data_get_bool(a, "bloqueado");
		obs_sceneitem_set_locked(it, v);
		done += obs_sceneitem_locked(it) == v ? (v ? "bloqueada " : "desbloqueada ") : "bloqueo NO aplicado ";
	}
	std::string m = low(S(a, "mover"));
	if (!m.empty()) {
		enum obs_order_movement mv = m == "arriba" ? OBS_ORDER_MOVE_UP : m == "abajo" ? OBS_ORDER_MOVE_DOWN
					   : m == "primero"   ? OBS_ORDER_MOVE_TOP
							      : OBS_ORDER_MOVE_BOTTOM;
		obs_sceneitem_set_order(it, mv);
		done += "orden: " + m + " ";
	}
	obs_source_release(scene);
	done.empty() ? r.fail("indica visible, bloqueado o mover") : r.ok("«" + name + "»: " + done);
}

void op_filtro(obs_data_t *a, Res &r)
{
	std::string src = S(a, "fuente"), name = S(a, "filtro"), acc = low(S(a, "accion"));
	obs_source_t *s = obs_get_source_by_name(src.c_str());
	if (!s)
		return r.fail("no existe la fuente «" + src + "»");
	if (acc == "crear") {
		std::string type = match_type(S(a, "tipo"), true);
		if (type.empty()) {
			obs_source_release(s);
			return r.fail("tipo de filtro desconocido «" + S(a, "tipo") + "» (usa «tipos_filtro»)");
		}
		if (name.empty())
			name = obs_source_get_display_name(type.c_str());
		obs_source_t *ex = obs_source_get_filter_by_name(s, name.c_str());
		if (ex) {
			obs_source_release(ex);
			obs_source_release(s);
			return r.fail("ya hay un filtro «" + name + "» en «" + src + "»");
		}
		obs_data_t *st = obs_data_get_obj(a, "ajustes");
		obs_source_t *f = obs_source_create(type.c_str(), name.c_str(), st, nullptr);
		obs_data_release(st);
		if (f)
			obs_source_filter_add(s, f);
		obs_source_t *chk = obs_source_get_filter_by_name(s, name.c_str());
		bool ok = chk != nullptr;
		obs_source_release(chk);
		obs_source_release(f);
		obs_source_release(s);
		return ok ? r.ok("filtro «" + name + "» (" + type + ") añadido a «" + src + "»") : r.fail("OBS no creó el filtro");
	}
	obs_source_t *f = obs_source_get_filter_by_name(s, name.c_str());
	if (!f) {
		obs_source_release(s);
		return r.fail("«" + src + "» no tiene el filtro «" + name + "»");
	}
	if (acc == "activar" || acc == "desactivar") {
		bool on = acc == "activar";
		obs_source_set_enabled(f, on);
		bool ok = obs_source_enabled(f) == on;
		obs_source_release(f);
		obs_source_release(s);
		return ok ? r.ok("filtro «" + name + "» " + (on ? "activado" : "desactivado")) : r.fail("OBS no cambió el filtro");
	}
	if (acc == "subir" || acc == "bajar") {
		obs_source_filter_set_order(s, f, acc == "subir" ? OBS_ORDER_MOVE_UP : OBS_ORDER_MOVE_DOWN);
		obs_source_release(f);
		obs_source_release(s);
		return r.ok("filtro «" + name + "» movido " + (acc == "subir" ? "arriba" : "abajo"));
	}
	obs_source_release(f);
	obs_source_release(s);
	r.fail("acción de filtro desconocida (crear, activar, desactivar, subir, bajar; para ajustar usa «ajustar» con «filtro»)");
}

void op_audio(obs_data_t *a, Res &r)
{
	std::string name = S(a, "fuente");
	obs_source_t *s = obs_get_source_by_name(name.c_str());
	if (!s || !(obs_source_get_output_flags(s) & OBS_SOURCE_AUDIO)) {
		obs_source_release(s);
		return r.fail("no existe la fuente de audio «" + name + "»");
	}
	std::string done;
	char b[96];
	if (has(a, "volumen_db")) {
		double db = std::clamp(obs_data_get_double(a, "volumen_db"), -100.0, 20.0);
		obs_source_set_volume(s, db <= -99 ? 0.f : (float)std::pow(10.0, db / 20.0));
		float v = obs_source_get_volume(s);
		snprintf(b, sizeof b, "volumen %.1f dB; ", v > 0 ? 20 * std::log10(v) : -100.0);
		done += b;
	}
	if (has(a, "silencio")) {
		obs_source_set_muted(s, obs_data_get_bool(a, "silencio"));
		done += obs_source_muted(s) ? "silenciada; " : "con sonido; ";
	}
	std::string mon = low(S(a, "monitorizacion"));
	if (!mon.empty()) {
		enum obs_monitoring_type t = mon == "solo_monitor" ? OBS_MONITORING_TYPE_MONITOR_ONLY
					     : mon == "monitor_y_salida" ? OBS_MONITORING_TYPE_MONITOR_AND_OUTPUT
									: OBS_MONITORING_TYPE_NONE;
		obs_source_set_monitoring_type(s, t);
		done += obs_source_get_monitoring_type(s) == t ? "monitorización " + mon + "; " : "monitorización NO aplicada; ";
	}
	obs_data_array_t *tr = obs_data_get_array(a, "pistas");
	if (tr) {
		uint32_t mask = 0;
		for (size_t i = 0; i < obs_data_array_count(tr); i++) {
			obs_data_t *e = obs_data_array_item(tr, i);
			long long n = obs_data_get_int(e, "value");
			if (n >= 1 && n <= 6)
				mask |= 1u << (n - 1);
			obs_data_release(e);
		}
		obs_data_array_release(tr);
		obs_source_set_audio_mixers(s, mask);
		done += obs_source_get_audio_mixers(s) == mask ? "pistas aplicadas; " : "pistas NO aplicadas; ";
	}
	if (has(a, "sincronia_ms")) {
		obs_source_set_sync_offset(s, (int64_t)(obs_data_get_double(a, "sincronia_ms") * 1000000.0));
		snprintf(b, sizeof b, "retardo %.0f ms; ", obs_source_get_sync_offset(s) / 1e6);
		done += b;
	}
	if (has(a, "balance")) {
		obs_source_set_balance_value(s, (float)std::clamp(obs_data_get_double(a, "balance"), 0.0, 1.0));
		snprintf(b, sizeof b, "balance %.2f; ", obs_source_get_balance_value(s));
		done += b;
	}
	if (has(a, "mono")) {
		uint32_t fl = obs_source_get_flags(s);
		fl = obs_data_get_bool(a, "mono") ? fl | OBS_SOURCE_FLAG_FORCE_MONO : fl & ~OBS_SOURCE_FLAG_FORCE_MONO;
		obs_source_set_flags(s, fl);
		done += (obs_source_get_flags(s) & OBS_SOURCE_FLAG_FORCE_MONO) ? "mono; " : "estéreo; ";
	}
	obs_source_release(s);
	done.empty() ? r.fail("indica volumen_db, silencio, monitorizacion, pistas, sincronia_ms, balance o mono") : r.ok("«" + name + "»: " + done);
}

bool parse_res(const std::string &s, uint32_t &w, uint32_t &h)
{
	return sscanf(s.c_str(), "%ux%u", &w, &h) == 2 && w >= 128 && h >= 128 && w <= 8192 && h <= 8192;
}

void op_video(obs_data_t *a, Res &r)
{
	if (obs_frontend_recording_active() || obs_frontend_streaming_active() || obs_frontend_virtualcam_active())
		return r.fail("no se cambia el vídeo mientras grabas, transmites o usas la cámara virtual");
	config_t *pc = obs_frontend_get_profile_config();
	if (!pc)
		return r.fail("no hay perfil de OBS");
	uint32_t bw = (uint32_t)config_get_uint(pc, "Video", "BaseCX"), bh = (uint32_t)config_get_uint(pc, "Video", "BaseCY");
	uint32_t ow = (uint32_t)config_get_uint(pc, "Video", "OutputCX"), oh = (uint32_t)config_get_uint(pc, "Video", "OutputCY");
	if (has(a, "base") && !parse_res(S(a, "base"), bw, bh))
		return r.fail("resolución base no válida (ej. 1920x1080)");
	if (has(a, "salida") && !parse_res(S(a, "salida"), ow, oh))
		return r.fail("resolución de salida no válida (ej. 1280x720)");
	long long fps = has(a, "fps") ? obs_data_get_int(a, "fps") : 0;
	if (fps && (fps < 1 || fps > 240))
		return r.fail("fps no válidos");
	if (need_confirm(a, r, "cambiar el vídeo a " + std::to_string(bw) + "x" + std::to_string(bh) + " → " + std::to_string(ow) + "x" +
				       std::to_string(oh) + (fps ? " a " + std::to_string(fps) + " fps" : "")))
		return;
	config_set_uint(pc, "Video", "BaseCX", bw);
	config_set_uint(pc, "Video", "BaseCY", bh);
	config_set_uint(pc, "Video", "OutputCX", ow);
	config_set_uint(pc, "Video", "OutputCY", oh);
	if (fps) {
		config_set_uint(pc, "Video", "FPSType", 2); // fracción
		config_set_uint(pc, "Video", "FPSNum", (uint64_t)fps);
		config_set_uint(pc, "Video", "FPSDen", 1);
	}
	config_save_safe(pc, "tmp", nullptr);
	bool ring = aivc_ring_pause(); // el búfer de clips impide reiniciar el vídeo
	obs_frontend_reset_video();
	struct obs_video_info ovi = {};
	bool ok = obs_get_video_info(&ovi) && ovi.base_width == bw && ovi.base_height == bh && ovi.output_width == ow && ovi.output_height == oh;
	if (ring)
		aivc_ring_resume();
	char b[160];
	snprintf(b, sizeof b, "vídeo: lienzo %ux%u, salida %ux%u, %.2f fps", ovi.base_width, ovi.base_height, ovi.output_width, ovi.output_height,
		 ovi.fps_den ? (double)ovi.fps_num / ovi.fps_den : 0.0);
	ok ? r.ok(b) : r.fail(std::string("OBS no aplicó todo el cambio; ahora: ") + b);
}

void op_grabacion_ajustes(obs_data_t *a, Res &r)
{
	if (obs_frontend_recording_active())
		return r.fail("no se cambian los ajustes de grabación mientras grabas");
	config_t *pc = obs_frontend_get_profile_config();
	if (!pc)
		return r.fail("no hay perfil de OBS");
	std::string dir = S(a, "carpeta"), fmt = low(S(a, "formato"));
	if (!dir.empty() && !os_file_exists(dir.c_str()))
		return r.fail("la carpeta «" + dir + "» no existe");
	static const char *fmts[] = {"mkv", "mp4", "hybrid_mp4", "mov", "flv", "fragmented_mp4", "fragmented_mov", "mpegts", nullptr};
	bool fmt_ok = fmt.empty();
	for (int i = 0; fmts[i]; i++)
		fmt_ok = fmt_ok || fmt == fmts[i];
	if (!fmt_ok)
		return r.fail("formato no válido (mkv, mp4, hybrid_mp4, mov, flv, fragmented_mp4…)");
	if (need_confirm(a, r, "cambiar la grabación" + (dir.empty() ? std::string() : " a la carpeta «" + dir + "»") +
				       (fmt.empty() ? std::string() : " en formato " + fmt)))
		return;
	if (!dir.empty()) {
		config_set_string(pc, "SimpleOutput", "FilePath", dir.c_str());
		config_set_string(pc, "AdvOut", "RecFilePath", dir.c_str());
	}
	if (!fmt.empty()) {
		config_set_string(pc, "SimpleOutput", "RecFormat2", fmt.c_str());
		config_set_string(pc, "AdvOut", "RecFormat2", fmt.c_str());
	}
	config_save_safe(pc, "tmp", nullptr);
	char *rp = obs_frontend_get_current_record_output_path();
	std::string now = rp ? rp : "";
	bfree(rp);
	bool ok = dir.empty() || low(now) == low(dir);
	ok ? r.ok("grabación: carpeta «" + now + "»" + (fmt.empty() ? "" : ", formato " + fmt + " (se usa en la próxima grabación)"))
	   : r.fail("OBS sigue grabando en «" + now + "»");
}

struct HotkeyFind {
	std::string want;
	obs_hotkey_id id = OBS_INVALID_HOTKEY_ID;
	std::string found;
	obs_data_array_t *list = nullptr;
};

void op_atajos(obs_data_t *a, Res &r, bool trigger)
{
	HotkeyFind hf;
	hf.want = low(S(a, "nombre"));
	if (!trigger)
		hf.list = obs_data_array_create();
	obs_enum_hotkeys(
		[](void *p, obs_hotkey_id id, obs_hotkey_t *k) {
			auto *h = static_cast<HotkeyFind *>(p);
			const char *n = obs_hotkey_get_name(k), *d = obs_hotkey_get_description(k);
			std::string reg;
			obs_weak_source_t *ws = obs_hotkey_get_registerer_type(k) == OBS_HOTKEY_REGISTERER_SOURCE
							? (obs_weak_source_t *)obs_hotkey_get_registerer(k)
							: nullptr;
			if (ws) {
				obs_source_t *s = obs_weak_source_get_source(ws);
				if (s)
					reg = obs_source_get_name(s);
				obs_source_release(s);
			}
			std::string full = (reg.empty() ? "" : reg + ": ") + (d ? d : "");
			if (h->list) {
				if (obs_data_array_count(h->list) < 300) {
					obs_data_t *o = obs_data_create();
					obs_data_set_string(o, "nombre", full.c_str());
					obs_data_set_string(o, "id_interno", n ? n : "");
					obs_data_array_push_back(h->list, o);
					obs_data_release(o);
				}
			} else if (h->id == OBS_INVALID_HOTKEY_ID && (low(full) == h->want || (n && low(n) == h->want))) {
				h->id = id;
				h->found = full;
			}
			return true;
		},
		&hf);
	if (!trigger) {
		obs_data_set_array(r.d, "atajos", hf.list);
		size_t n = obs_data_array_count(hf.list);
		obs_data_array_release(hf.list);
		return r.ok(std::to_string(n) + " funciones de OBS con atajo (se pueden ejecutar con «atajo»)");
	}
	if (hf.id == OBS_INVALID_HOTKEY_ID)
		return r.fail("no hay ninguna función de OBS llamada «" + S(a, "nombre") + "» (usa «listar_atajos»)");
	obs_hotkey_trigger_routed_callback(hf.id, true);
	obs_hotkey_trigger_routed_callback(hf.id, false);
	r.ok("ejecutado: " + hf.found);
}

void op_perfil(obs_data_t *a, Res &r, bool collection)
{
	char **names = collection ? obs_frontend_get_scene_collections() : obs_frontend_get_profiles();
	std::string want = S(a, "nombre"), list, real;
	for (char **n = names; n && *n; n++) {
		list += (list.empty() ? "" : ", ") + std::string(*n);
		if (low(*n) == low(want))
			real = *n;
	}
	bfree(names);
	if (want.empty()) {
		obs_data_set_string(r.d, "disponibles", list.c_str());
		return r.ok(list);
	}
	if (real.empty())
		return r.fail("no existe «" + want + "»; hay: " + list);
	if (obs_frontend_recording_active() || obs_frontend_streaming_active())
		return r.fail("no se cambia de perfil ni de colección mientras grabas o transmites");
	if (need_confirm(a, r, std::string(collection ? "cambiar a la colección de escenas «" : "cambiar al perfil «") + real + "»"))
		return;
	if (collection)
		obs_frontend_set_current_scene_collection(real.c_str());
	else
		obs_frontend_set_current_profile(real.c_str());
	char *cur = collection ? obs_frontend_get_current_scene_collection() : obs_frontend_get_current_profile();
	bool ok = cur && real == cur;
	bfree(cur);
	ok ? r.ok(std::string(collection ? "colección" : "perfil") + " «" + real + "» activo") : r.fail("OBS no cambió");
}

void op_varios(const std::string &op, obs_data_t *a, Res &r)
{
	if (op == "captura_pantalla") {
		std::string src = S(a, "fuente");
		if (src.empty())
			obs_frontend_take_screenshot();
		else {
			obs_source_t *s = obs_get_source_by_name(src.c_str());
			if (!s)
				return r.fail("no existe «" + src + "»");
			obs_frontend_take_source_screenshot(s);
			obs_source_release(s);
		}
		return r.ok("captura solicitada (OBS la guarda en la carpeta de grabación)");
	}
	if (op == "proyector") {
		std::string t = low(S(a, "tipo"));
		const char *type = t == "fuente" ? "Source" : t == "escena" ? "Scene" : t == "multivista" ? "Multiview" : t == "programa" ? "StudioProgram" : "Preview";
		obs_frontend_open_projector(type, -1, "", S(a, "nombre").c_str());
		return r.ok("proyector abierto en ventana");
	}
	if (op == "transicion_duracion") {
		long long ms = std::clamp<long long>(obs_data_get_int(a, "ms"), 50, 20000);
		obs_frontend_set_transition_duration((int)ms);
		return obs_frontend_get_transition_duration() == ms ? r.ok("duración de la transición " + std::to_string(ms) + " ms")
								     : r.fail("OBS no cambió la duración");
	}
	if (op == "dividir_grabacion") {
		if (!obs_frontend_recording_active())
			return r.fail("no se está grabando");
		return obs_frontend_recording_split_file() ? r.ok("grabación dividida en un archivo nuevo")
							   : r.fail("este formato de grabación no permite dividir (usa formato con división automática)");
	}
	if (op == "capitulo") {
		if (!obs_frontend_recording_active())
			return r.fail("no se está grabando");
		std::string n = S(a, "nombre");
		return obs_frontend_recording_add_chapter(n.empty() ? nullptr : n.c_str()) ? r.ok("capítulo añadido")
											     : r.fail("los capítulos necesitan grabar en Hybrid MP4");
	}
	if (op == "abrir_propiedades" || op == "abrir_filtros") {
		obs_source_t *s = obs_get_source_by_name(S(a, "fuente").c_str());
		if (!s)
			return r.fail("no existe esa fuente");
		op == "abrir_propiedades" ? obs_frontend_open_source_properties(s) : obs_frontend_open_source_filters(s);
		obs_source_release(s);
		return r.ok("ventana abierta en OBS");
	}
	r.fail("operación desconocida «" + op + "»");
}

void run(obs_data_t *a, Res &r)
{
	const std::string op = low(S(a, "op"));
	if (op == "estado") return op_estado(r);
	if (op == "listar_fuentes") return op_listar_fuentes(r);
	if (op == "listar_escenas") return op_listar_escenas(r);
	if (op == "tipos_fuente") return op_tipos(r, false);
	if (op == "tipos_filtro") return op_tipos(r, true);
	if (op == "propiedades") return op_propiedades(a, r);
	if (op == "ajustar") return op_ajustar(a, r);
	if (op == "crear_fuente") return op_crear(a, r);
	if (op == "crear_escena") return op_crear_escena(a, r);
	if (op == "eliminar") return op_eliminar(a, r);
	if (op == "renombrar") return op_renombrar(a, r);
	if (op == "transformar") return op_transformar(a, r);
	if (op == "elemento") return op_elemento(a, r);
	if (op == "filtro") return op_filtro(a, r);
	if (op == "audio") return op_audio(a, r);
	if (op == "video") return op_video(a, r);
	if (op == "grabacion_ajustes") return op_grabacion_ajustes(a, r);
	if (op == "listar_atajos") return op_atajos(a, r, false);
	if (op == "atajo") return op_atajos(a, r, true);
	if (op == "perfil") return op_perfil(a, r, false);
	if (op == "coleccion") return op_perfil(a, r, true);
	op_varios(op, a, r);
}

struct Task {
	std::string json;
	uint32_t req;
};

void task(void *p)
{
	Task *t = static_cast<Task *>(p);
	Res r;
	obs_data_t *a = obs_data_create_from_json(t->json.c_str());
	if (!a)
		r.fail("la orden no es JSON válido");
	else {
		run(a, r);
		obs_data_set_string(r.d, "op", obs_data_get_string(a, "op"));
		obs_data_release(a);
	}
	obs_data_set_int(r.d, "peticion", t->req);
	blog(LOG_INFO, "[ai-viral-clips] JARVIS control OBS #%u %s: %s", t->req, obs_data_get_string(r.d, "op"),
	     obs_data_get_string(r.d, "resultado"));
	char name[48];
	snprintf(name, sizeof name, "obsctl-%u.json", t->req);
	char *path = aivc_shared_path(name);
	if (path)
		obs_data_save_json_safe(r.d, path, "tmp", nullptr);
	bfree(path);
	delete t;
}

} // namespace

extern "C" void obsctl_queue(const char *json, uint32_t req)
{
	obs_queue_task(OBS_TASK_UI, task, new Task{json ? json : "", req}, false);
}
