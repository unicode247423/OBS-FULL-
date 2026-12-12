/* SPDX-License-Identifier: GPL-2.0-or-later — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
/*
 * PRO para OBS Studio — integración del Panel del Creador como panel acoplable nativo de OBS.
 *
 * OBS crea sus «paneles de navegador personalizados» (Paneles > Paneles de navegador personalizados) a partir de
 * la clave [BasicWindow] ExtraBrowserDocks de la configuración de usuario, y DESPUÉS restaura la disposición
 * guardada (DockState). Los plugins se cargan antes de ambos pasos (OBSBasic::OBSInit, OBS 31/32), así que aquí
 * registramos nuestro panel en esa lista: OBS lo crea como un QDockWidget propio, lo coloca a la derecha de la
 * vista previa la primera vez y se encarga de moverlo, redimensionarlo, desacoplarlo y recordar su posición.
 *
 * El panel apunta a un cargador local (data/dock.html) que espera a que el servidor del panel (aivc-studio.exe,
 * proceso aparte) esté listo y entonces abre http://127.0.0.1:17860/?dock=1.
 *
 * Licencia: GPL-2.0-or-later
 */
#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/config-file.h>
#include <util/platform.h>
#include <util/dstr.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#define blog_dock(level, fmt, ...) blog(level, "[ai-viral-clips] " fmt, ##__VA_ARGS__)

#define DOCK_UUID "aiviralclipscreatorpanel00000001"
#define DOCK_TITLE "PRO para OBS Studio"
#define VDOCK_UUID "aiviralclipsverticalcanvas000001"
#define VDOCK_TITLE "Vertical 9:16"

static void json_str(struct dstr *out, const char *s)
{
	dstr_cat_ch(out, '"');
	for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
		if (*p == '"' || *p == '\\') {
			dstr_cat_ch(out, '\\');
			dstr_cat_ch(out, (char)*p);
		} else if (*p < 0x20) {
			dstr_catf(out, "\\u%04x", *p);
		} else {
			dstr_cat_ch(out, (char)*p);
		}
	}
	dstr_cat_ch(out, '"');
}

/* file:///C:/ruta/con%20espacios/dock.html */
static char *loader_url(void)
{
	char *rel = obs_module_file("dock.html");
	if (!rel)
		return NULL;
	char *abs = os_get_abs_path_ptr(rel);
	bfree(rel);
	if (!abs)
		return NULL;
	struct dstr u = {0};
	dstr_copy(&u, "file:///");
	for (const unsigned char *p = (const unsigned char *)abs; *p; p++) {
		unsigned char c = *p == '\\' ? '/' : *p;
		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || strchr("-._~/:", c))
			dstr_cat_ch(&u, (char)c);
		else
			dstr_catf(&u, "%%%02X", c);
	}
	bfree(abs);
	return u.array;
}

static bool is_panel_url(const char *url)
{
	return url && (strstr(url, "127.0.0.1:17860") || strstr(url, "localhost:17860") ||
		       (strstr(url, "ai-viral-clips") && strstr(url, "dock.html")));
}

/* estado propio: {"installed": bool, "restore": bool} en plugin_config/ai-viral-clips/dock.json */
static obs_data_t *dock_state_load(void)
{
	char *path = obs_module_config_path("dock.json");
	obs_data_t *d = path ? obs_data_create_from_json_file_safe(path, "bak") : NULL;
	bfree(path);
	return d ? d : obs_data_create();
}

static void dock_state_save(obs_data_t *d)
{
	char *dir = obs_module_config_path("");
	if (dir) {
		os_mkdirs(dir);
		bfree(dir);
	}
	char *path = obs_module_config_path("dock.json");
	if (path)
		obs_data_save_json_safe(d, path, "tmp", "bak");
	bfree(path);
}

/* ------------------------------------------------------------------ */
/* Disposición inicial: QMainWindow::saveState (formato de Qt 6, qdockarealayout.cpp)                    */
/* La primera vez colocamos el panel en la zona derecha con un ancho cómodo (Qt le daría solo el mínimo). */
/* Solo se escribe si el resultado se vuelve a leer completo; si algo no cuadra, no se toca nada.        */
/* ------------------------------------------------------------------ */

struct buf {
	uint8_t *p;
	size_t n, cap;
};
static void b_put(struct buf *b, const void *d, size_t n)
{
	if (b->n + n > b->cap) {
		b->cap = (b->n + n) * 2 + 64;
		b->p = brealloc(b->p, b->cap);
	}
	memcpy(b->p + b->n, d, n);
	b->n += n;
}
static void b_u8(struct buf *b, uint8_t v) { b_put(b, &v, 1); }
static void b_i32(struct buf *b, int32_t v)
{
	uint8_t x[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
	b_put(b, x, 4);
}
static void b_qstr(struct buf *b, const char *utf8)
{
	wchar_t *w = NULL;
	size_t len = os_utf8_to_wcs_ptr(utf8, 0, &w);
	b_i32(b, (int32_t)(len * 2));
	for (size_t i = 0; i < len; i++) {
		b_u8(b, (uint8_t)(w[i] >> 8));
		b_u8(b, (uint8_t)w[i]);
	}
	bfree(w);
}

struct rd {
	const uint8_t *p;
	size_t n, i;
	bool bad;
};
static uint8_t r_u8(struct rd *r)
{
	if (r->i + 1 > r->n) {
		r->bad = true;
		return 0;
	}
	return r->p[r->i++];
}
static int32_t r_i32(struct rd *r)
{
	if (r->i + 4 > r->n) {
		r->bad = true;
		return 0;
	}
	const uint8_t *x = r->p + r->i;
	r->i += 4;
	return (int32_t)(((uint32_t)x[0] << 24) | ((uint32_t)x[1] << 16) | ((uint32_t)x[2] << 8) | x[3]);
}

/* ¿la QString en r->i es igual a alguno de los nombres? avanza siempre */
static bool r_qstr_is(struct rd *r, const char **names, int nnames)
{
	int32_t len = r_i32(r);
	if (len == -1 || r->bad)
		return false;
	if (len < 0 || (len & 1) || r->i + (size_t)len > r->n) {
		r->bad = true;
		return false;
	}
	const uint8_t *s = r->p + r->i;
	r->i += (size_t)len;
	for (int k = 0; k < nnames; k++) {
		wchar_t *w = NULL;
		size_t wl = os_utf8_to_wcs_ptr(names[k], 0, &w);
		bool eq = wl * 2 == (size_t)len;
		for (size_t j = 0; eq && j < wl; j++)
			eq = ((s[2 * j] << 8) | s[2 * j + 1]) == (int)w[j];
		bfree(w);
		if (eq)
			return true;
	}
	return false;
}

/* Copia un QDockAreaLayoutInfo; los elementos cuyo nombre esté en names se escriben con nombre vacío
 * (Qt los descarta al restaurar). Devuelve false si el formato no es el esperado. */
static bool copy_info(struct rd *r, struct buf *o, const char **names, int nnames, int depth, int *blanked,
		      uint8_t *orient)
{
	if (depth > 16)
		return false;
	uint8_t m = r_u8(r);
	if (m != 0xfc && m != 0xfa)
		return false;
	b_u8(o, m);
	if (m == 0xfa)
		b_i32(o, r_i32(r));
	uint8_t ori = r_u8(r);
	if (orient)
		*orient = ori;
	b_u8(o, ori);
	int32_t cnt = r_i32(r);
	if (r->bad || cnt < 0 || cnt > 256)
		return false;
	b_i32(o, cnt);
	for (int32_t i = 0; i < cnt; i++) {
		uint8_t im = r_u8(r);
		b_u8(o, im);
		if (im == 0xfb) {
			size_t at = r->i;
			bool hit = r_qstr_is(r, names, nnames);
			if (r->bad)
				return false;
			if (hit) {
				b_i32(o, 0); /* QString vacía */
				(*blanked)++;
			} else {
				b_put(o, r->p + at, r->i - at);
			}
			b_u8(o, r_u8(r)); /* flags */
			for (int k = 0; k < 4; k++)
				b_i32(o, r_i32(r));
		} else if (im == 0xfc) {
			for (int k = 0; k < 4; k++)
				b_i32(o, r_i32(r));
			if (!copy_info(r, o, names, nnames, depth + 1, blanked, NULL))
				return false;
		} else {
			return false;
		}
		if (r->bad)
			return false;
	}
	return !r->bad;
}

/* Reescribe el estado: quita las entradas viejas de los nombres dados y pone dock_name visible en la zona
 * derecha. Devuelve un nuevo búfer (bfree) o NULL si no se pudo. */
static uint8_t *place_dock_state(const uint8_t *in, size_t n, const char *dock_name, const char **old_names,
				 int nold, size_t *out_n, int *out_w)
{
	struct rd r = {in, n, 0, false};
	struct buf o = {0};
	if (r_i32(&r) != 0xff)
		return NULL;
	int32_t ver = r_i32(&r);
	if (r_u8(&r) != 0xfd || r.bad)
		return NULL;
	b_i32(&o, 0xff);
	b_i32(&o, ver);
	b_u8(&o, 0xfd);

	const char *names[9];
	int nn = 0;
	names[nn++] = dock_name;
	for (int k = 0; k < nold && nn < 9; k++)
		names[nn++] = old_names[k];

	int32_t cnt = r_i32(&r);
	if (r.bad || cnt < 0 || cnt > 4) {
		bfree(o.p);
		return NULL;
	}
	struct buf areas = {0};
	int blanked = 0, total_w = 0, height = 0, left_w = 0, right_w = 0;
	int right_at = -1; /* posición en areas del info de la zona derecha */
	uint8_t right_orient = 2;
	for (int32_t a = 0; a < cnt; a++) {
		int32_t pos = r_i32(&r), w = r_i32(&r), h = r_i32(&r);
		if (r.bad || pos < 0 || pos > 3)
			goto fail;
		b_i32(&areas, pos);
		size_t size_at = areas.n;
		b_i32(&areas, w);
		b_i32(&areas, h);
		if (pos == 0)
			left_w = w;
		if (pos == 1) {
			right_w = w;
			right_at = (int)size_at;
		}
		if (pos == 0 || pos == 1)
			height = h > height ? h : height;
		if (!copy_info(&r, &areas, names, nn, 0, &blanked, pos == 1 ? &right_orient : NULL))
			goto fail;
	}
	int32_t cw = r_i32(&r), ch = r_i32(&r);
	int32_t corners[4];
	for (int k = 0; k < 4; k++)
		corners[k] = r_i32(&r);
	if (r.bad)
		goto fail;
	if (!height)
		height = ch;
	total_w = left_w + cw + right_w;
	int W = total_w * 26 / 100;
	if (W < 420)
		W = 420;
	if (W > 640)
		W = 640;

	if (right_at >= 0) {
		/* ya hay paneles a la derecha: añadir el nuestro al final de esa zona y ensancharla */
		size_t info_at = (size_t)right_at + 8;
		uint8_t m = areas.p[info_at];
		size_t cnt_at = info_at + 1 + (m == 0xfa ? 4 : 0) + 1;
		if (cnt_at + 4 > areas.n)
			goto fail;
		int32_t c = (int32_t)(((uint32_t)areas.p[cnt_at] << 24) | ((uint32_t)areas.p[cnt_at + 1] << 16) |
				      ((uint32_t)areas.p[cnt_at + 2] << 8) | areas.p[cnt_at + 3]);
		/* localizar el final de esa zona: volver a recorrerla */
		struct rd rr = {areas.p, areas.n, info_at, false};
		struct buf scratch = {0};
		int dummy = 0;
		bool ok = copy_info(&rr, &scratch, names, 0, 0, &dummy, NULL);
		bfree(scratch.p);
		if (!ok)
			goto fail;
		struct buf item = {0};
		b_u8(&item, 0xfb);
		b_qstr(&item, dock_name);
		b_u8(&item, 1);
		b_i32(&item, 0);
		b_i32(&item, right_orient == 1 ? W : height / 2);
		b_i32(&item, 80);
		b_i32(&item, 16777215);
		struct buf na = {0};
		b_put(&na, areas.p, rr.i);
		b_put(&na, item.p, item.n);
		b_put(&na, areas.p + rr.i, areas.n - rr.i);
		bfree(item.p);
		bfree(areas.p);
		areas = na;
		c++;
		areas.p[cnt_at] = (uint8_t)(c >> 24);
		areas.p[cnt_at + 1] = (uint8_t)(c >> 16);
		areas.p[cnt_at + 2] = (uint8_t)(c >> 8);
		areas.p[cnt_at + 3] = (uint8_t)c;
		if (right_w < W) {
			cw -= W - right_w;
			struct buf t = {0};
			b_i32(&t, W);
			memcpy(areas.p + right_at, t.p, 4);
			bfree(t.p);
		}
		b_i32(&o, cnt);
	} else {
		b_i32(&areas, 1);
		b_i32(&areas, W);
		b_i32(&areas, height);
		b_u8(&areas, 0xfc);
		b_u8(&areas, 2); /* Qt::Vertical */
		b_i32(&areas, 1);
		b_u8(&areas, 0xfb);
		b_qstr(&areas, dock_name);
		b_u8(&areas, 1); /* visible, acoplado */
		b_i32(&areas, 0);
		b_i32(&areas, height);
		b_i32(&areas, 80);
		b_i32(&areas, 16777215);
		cw -= W + 4;
		b_i32(&o, cnt + 1);
	}
	if (cw < 320)
		cw = 320;
	b_put(&o, areas.p, areas.n);
	b_i32(&o, cw);
	b_i32(&o, ch);
	for (int k = 0; k < 4; k++)
		b_i32(&o, corners[k]);
	b_put(&o, in + r.i, n - r.i); /* paneles flotantes agrupados y barras de herramientas: sin cambios */
	bfree(areas.p);

	/* comprobación: el resultado debe recorrerse completo */
	{
		struct rd v = {o.p, o.n, 0, false};
		bool ok = r_i32(&v) == 0xff;
		r_i32(&v);
		ok = ok && r_u8(&v) == 0xfd;
		int32_t vc = r_i32(&v);
		struct buf sink = {0};
		int d2 = 0;
		for (int32_t a = 0; ok && a < vc; a++) {
			r_i32(&v);
			r_i32(&v);
			r_i32(&v);
			ok = copy_info(&v, &sink, names, 0, 0, &d2, NULL);
		}
		for (int k = 0; ok && k < 6; k++)
			r_i32(&v);
		bfree(sink.p);
		if (!ok || v.bad) {
			bfree(o.p);
			return NULL;
		}
	}
	blog_dock(LOG_INFO, "Panel acoplable: disposición inicial a la derecha, %d px de ancho (%d entrada(s) antigua(s) retirada(s))",
		  W, blanked);
	*out_n = o.n;
	*out_w = W;
	return o.p;
fail:
	bfree(areas.p);
	bfree(o.p);
	return NULL;
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static uint8_t *b64_decode(const char *s, size_t *out_n)
{
	size_t len = strlen(s);
	uint8_t *o = bmalloc(len / 4 * 3 + 3);
	size_t n = 0;
	uint32_t acc = 0;
	int bits = 0;
	for (size_t i = 0; i < len; i++) {
		const char *c = strchr(B64, s[i]);
		if (s[i] == '=' || !s[i])
			break;
		if (!c) {
			if (s[i] == '\r' || s[i] == '\n' || s[i] == ' ')
				continue;
			bfree(o);
			return NULL;
		}
		acc = (acc << 6) | (uint32_t)(c - B64);
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			o[n++] = (uint8_t)(acc >> bits);
		}
	}
	*out_n = n;
	return o;
}
static char *b64_encode(const uint8_t *p, size_t n)
{
	char *o = bmalloc((n + 2) / 3 * 4 + 1);
	size_t j = 0;
	for (size_t i = 0; i < n; i += 3) {
		uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
		o[j++] = B64[(v >> 18) & 63];
		o[j++] = B64[(v >> 12) & 63];
		o[j++] = i + 1 < n ? B64[(v >> 6) & 63] : '=';
		o[j++] = i + 2 < n ? B64[v & 63] : '=';
	}
	o[j] = 0;
	return o;
}

#define OBJ_NAME_SUFFIX "_extraBrowser"

/* Devuelve el ancho elegido (0 si no se colocó) */
static int place_initial_layout(config_t *cfg, const char *title, const char **removed_titles, int nremoved)
{
	const char *ds = config_get_string(cfg, "BasicWindow", "DockState");
	if (!ds || !*ds) {
		/* OBS sin disposición guardada (primera vez): OBS la crea al cerrar y la colocamos en el siguiente inicio */
		blog_dock(LOG_INFO, "Panel acoplable: OBS aún no tiene disposición guardada; se colocará en el próximo inicio");
		return 0;
	}
	size_t n = 0;
	uint8_t *raw = b64_decode(ds, &n);
	if (!raw)
		return 0;
	struct dstr name = {0};
	dstr_printf(&name, "%s" OBJ_NAME_SUFFIX, title);
	struct dstr olds[8] = {0};
	const char *old_names[8];
	int nold = 0;
	for (int k = 0; k < nremoved && k < 8; k++) {
		dstr_printf(&olds[k], "%s" OBJ_NAME_SUFFIX, removed_titles[k]);
		old_names[nold++] = olds[k].array;
	}
	size_t on = 0;
	int W = 0;
	uint8_t *out = place_dock_state(raw, n, name.array, old_names, nold, &on, &W);
	int ok = 0;
	if (out) {
		char *enc = b64_encode(out, on);
		config_set_string(cfg, "BasicWindow", "DockState", enc);
		bfree(enc);
		bfree(out);
		ok = W;
	} else {
		blog_dock(LOG_WARNING, "Panel acoplable: disposición guardada con formato inesperado; no se modifica (OBS lo pondrá a la derecha)");
	}
	for (int k = 0; k < nold; k++)
		dstr_free(&olds[k]);
	dstr_free(&name);
	bfree(raw);
	return ok;
}

void aivc_dock_register(void)
{
	config_t *cfg = obs_frontend_get_user_config();
	if (!cfg) {
		blog_dock(LOG_WARNING, "Panel acoplable: configuración de usuario de OBS no disponible");
		return;
	}
	char *url = loader_url();
	if (!url) {
		blog_dock(LOG_WARNING, "Panel acoplable: falta data/dock.html");
		return;
	}

	struct dstr vurl = {0}; /* panel del lienzo vertical: el mismo cargador abre la vista vertical */
	dstr_printf(&vurl, "%s?v=vertical", url);
	bool vours = false;
	obs_data_t *st = dock_state_load();
	bool installed = obs_data_get_bool(st, "installed");
	bool restore = obs_data_get_bool(st, "restore");
	bool placed = obs_data_get_bool(st, "placed") && !restore;
	const char *removed_titles[8];
	char *removed_store[8] = {0};
	char *our_title = NULL;

	const char *cur = config_get_string(cfg, "BasicWindow", "ExtraBrowserDocks");
	struct dstr wrap = {0};
	dstr_printf(&wrap, "{\"d\":%s}", cur && *cur ? cur : "[]");
	obs_data_t *root = obs_data_create_from_json(wrap.array);
	dstr_free(&wrap);
	obs_data_array_t *arr = root ? obs_data_get_array(root, "d") : NULL;

	struct dstr out = {0};
	dstr_copy(&out, "[");
	bool first = true, ours = false, changed = false;
	int removed = 0;
	size_t n = arr ? obs_data_array_count(arr) : 0;
	for (size_t i = 0; i < n; i++) {
		obs_data_t *it = obs_data_array_item(arr, i);
		const char *title = obs_data_get_string(it, "title");
		const char *u = obs_data_get_string(it, "url");
		const char *id = obs_data_get_string(it, "uuid");
		bool mine = strcmp(id, DOCK_UUID) == 0;
		if (strcmp(id, VDOCK_UUID) == 0) { /* panel vertical: se conserva (con la ruta del cargador al día) */
			vours = true;
			if (strcmp(u, vurl.array) != 0)
				changed = true;
			if (!first)
				dstr_cat(&out, ", ");
			first = false;
			dstr_cat(&out, "{\"title\": ");
			json_str(&out, title);
			dstr_cat(&out, ", \"url\": ");
			json_str(&out, vurl.array);
			dstr_cat(&out, ", \"uuid\": \"" VDOCK_UUID "\"}");
			obs_data_release(it);
			continue;
		}
		if (!mine && is_panel_url(u)) {
			/* panel añadido a mano con la misma dirección: se sustituye por el nativo para no duplicarlo */
			blog_dock(LOG_INFO, "Panel acoplable: se retira el panel duplicado «%s» (%s)", title, u);
			if (removed < 8) {
				removed_store[removed] = bstrdup(title);
				removed_titles[removed] = removed_store[removed];
			}
			removed++;
			changed = true;
			obs_data_release(it);
			continue;
		}
		if (mine && strcmp(title, "AI Viral Clips") == 0) { /* nombre antiguo: pasa a «PRO para OBS Studio» y se recoloca */
			title = DOCK_TITLE;
			placed = false;
			changed = true;
		}
		if (mine) {
			ours = true;
			our_title = bstrdup(title);
			if (strcmp(u, url) != 0)
				changed = true; /* OBS portátil movido o reinstalado: actualizar la ruta del cargador */
		}
		if (!first)
			dstr_cat(&out, ", ");
		first = false;
		dstr_cat(&out, "{\"title\": ");
		json_str(&out, title);
		dstr_cat(&out, ", \"url\": ");
		json_str(&out, mine ? url : u);
		dstr_cat(&out, ", \"uuid\": ");
		json_str(&out, id);
		dstr_cat(&out, "}");
		obs_data_release(it);
	}

	bool add = !ours && (!installed || restore);
	if (add) {
		if (!first)
			dstr_cat(&out, ", ");
		dstr_cat(&out, "{\"title\": ");
		json_str(&out, DOCK_TITLE);
		dstr_cat(&out, ", \"url\": ");
		json_str(&out, url);
		dstr_cat(&out, ", \"uuid\": \"" DOCK_UUID "\"}");
		changed = true;
	}
	if (!vours && !obs_data_get_bool(st, "v_installed")) { /* una sola vez: si el creador lo cierra, no vuelve solo */
		if (!first)
			dstr_cat(&out, ", ");
		first = false;
		dstr_cat(&out, "{\"title\": ");
		json_str(&out, VDOCK_TITLE);
		dstr_cat(&out, ", \"url\": ");
		json_str(&out, vurl.array);
		dstr_cat(&out, ", \"uuid\": \"" VDOCK_UUID "\"}");
		obs_data_set_bool(st, "v_installed", true);
		changed = true;
		blog_dock(LOG_INFO, "Panel acoplable «%s» registrado", VDOCK_TITLE);
	}
	dstr_cat(&out, "]");

	if (add || ours) {
		int just_placed = 0;
		if (!placed)
			just_placed = place_initial_layout(cfg, our_title ? our_title : DOCK_TITLE, removed_titles,
							   removed < 8 ? removed : 8);
		if (just_placed) {
			obs_data_set_bool(st, "placed", true);
			obs_data_set_bool(st, "fresh", true); /* revisar el ancho al cerrar esta primera sesión */
			obs_data_set_int(st, "want_width", just_placed);
			changed = true;
		}
	}
	if (changed) {
		config_set_string(cfg, "BasicWindow", "ExtraBrowserDocks", out.array);
		config_save_safe(cfg, "tmp", NULL);
	}
	for (int k = 0; k < 8; k++)
		bfree(removed_store[k]);
	bfree(our_title);
	if (add)
		blog_dock(LOG_INFO, "Panel acoplable «%s» registrado (OBS lo coloca a la derecha de la vista previa)", DOCK_TITLE);
	else if (ours)
		blog_dock(LOG_INFO, "Panel acoplable «%s» presente; OBS restaura su posición guardada", DOCK_TITLE);
	else
		blog_dock(LOG_INFO, "Panel acoplable retirado por el usuario; Herramientas > PRO para OBS Studio — restaurar panel");
	if (removed)
		blog_dock(LOG_INFO, "Panel acoplable: %d panel(es) duplicado(s) retirado(s)", removed);

	if (add || ours) {
		obs_data_set_bool(st, "installed", true);
		obs_data_set_bool(st, "restore", false);
		dock_state_save(st);
	}

	if (obs_data_get_bool(st, "v_installed"))
		dock_state_save(st);
	dstr_free(&vurl);
	dstr_free(&out);
	obs_data_array_release(arr);
	obs_data_release(root);
	obs_data_release(st);
	bfree(url);
}

void aivc_dock_restore_cb(void *data)
{
	UNUSED_PARAMETER(data);
	obs_data_t *st = dock_state_load();
	obs_data_set_bool(st, "restore", true);
	dock_state_save(st);
	obs_data_release(st);
	blog_dock(LOG_INFO, "Panel acoplable: se restaurará al reiniciar OBS");
#ifdef _WIN32
	MessageBoxW(NULL,
		    L"El Panel del Creador volverá a acoplarse a la derecha de la vista previa la próxima vez que abras OBS.\n\n"
		    L"Si solo lo cerraste con la X, también puedes mostrarlo ahora desde el menú Paneles > PRO para OBS Studio.",
		    L"PRO para OBS Studio", MB_OK | MB_ICONINFORMATION | MB_TOPMOST);
#endif
}

/* ------------------------------------------------------------------ */
/* Al cerrar OBS (OBS ya ha escrito geometry y DockState en la configuración)                         */
/* OBS restaura la disposición de los paneles ANTES de maximizar la ventana, con su tamaño «normal».    */
/* Si ese tamaño es mucho menor que el maximizado, Qt encoge los paneles en cada arranque. Igualamos el */
/* tamaño normal al maximizado para que los anchos elegidos por el usuario se conserven al reiniciar.   */
/* ------------------------------------------------------------------ */

static int32_t rd_be(const uint8_t *p)
{
	return (int32_t)(((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]);
}
static void wr_be(uint8_t *p, int32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static void fix_geometry(config_t *cfg)
{
	const char *gs = config_get_string(cfg, "BasicWindow", "geometry");
	if (!gs || !*gs)
		return;
	size_t n = 0;
	uint8_t *g = b64_decode(gs, &n);
	/* QWidget::saveGeometry v3: magic, ver, frame(4), normal(4), pantalla, maximizada, completa, ancho, geometría(4) */
	if (!g || n < 66 || rd_be(g) != 0x01d9d0cb || g[4] != 0 || g[5] != 3) {
		bfree(g);
		return;
	}
	bool maximized = g[44] != 0;
	int nw = rd_be(g + 32) - rd_be(g + 24) + 1;
	int gx = rd_be(g + 50), gy = rd_be(g + 54), gr = rd_be(g + 58), gb = rd_be(g + 62);
	int gw = gr - gx + 1;
	if (maximized && gw > 0 && nw < gw * 85 / 100) {
		wr_be(g + 24, gx);
		wr_be(g + 28, gy);
		wr_be(g + 32, gr);
		wr_be(g + 36, gb);
		char *enc = b64_encode(g, n);
		config_set_string(cfg, "BasicWindow", "geometry", enc);
		bfree(enc);
		blog_dock(LOG_INFO, "Ventana maximizada: tamaño normal %d → %d px para que OBS conserve el ancho de los paneles al reiniciar",
			  nw, gw);
	}
	bfree(g);
}

/* ancho de la zona que contiene el panel; ajusta la zona derecha a want si hace falta */
static int fix_dock_width(config_t *cfg, const char *name, int want)
{
	const char *ds = config_get_string(cfg, "BasicWindow", "DockState");
	if (!ds || !*ds)
		return 0;
	size_t n = 0;
	uint8_t *p = b64_decode(ds, &n);
	if (!p)
		return 0;
	struct rd r = {p, n, 0, false};
	int width = 0;
	size_t right_off = 0, central_off = 0;
	if (r_i32(&r) != 0xff)
		goto done;
	r_i32(&r);
	if (r_u8(&r) != 0xfd)
		goto done;
	int32_t cnt = r_i32(&r);
	if (r.bad || cnt < 0 || cnt > 4)
		goto done;
	const char *names[1] = {name};
	for (int32_t a = 0; a < cnt; a++) {
		int32_t pos = r_i32(&r);
		size_t woff = r.i;
		int32_t w = r_i32(&r);
		r_i32(&r);
		struct buf sink = {0};
		int hits = 0;
		bool ok = copy_info(&r, &sink, names, 1, 0, &hits, NULL);
		bfree(sink.p);
		if (!ok)
			goto done;
		if (hits && pos == 1) {
			width = w;
			right_off = woff;
		}
	}
	central_off = r.i;
	r_i32(&r);
	r_i32(&r);
	if (r.bad)
		goto done;
	if (width && want > width) {
		int32_t cw = rd_be(p + central_off) - (want - width);
		wr_be(p + central_off, cw < 320 ? 320 : cw);
		wr_be(p + right_off, want);
		char *enc = b64_encode(p, n);
		config_set_string(cfg, "BasicWindow", "DockState", enc);
		bfree(enc);
		blog_dock(LOG_INFO, "Panel acoplable: ancho inicial restablecido a %d px (Qt lo había encogido a %d px en el primer arranque)",
			  want, width);
		width = want;
	}
done:
	bfree(p);
	return width;
}

void aivc_dock_on_exit(void)
{
	config_t *cfg = obs_frontend_get_user_config();
	if (!cfg)
		return;
	obs_data_t *st = dock_state_load();
	if (!obs_data_get_bool(st, "installed")) {
		obs_data_release(st);
		return;
	}
	/* título actual del panel (objectName = título + sufijo) */
	struct dstr title = {0};
	dstr_copy(&title, DOCK_TITLE);
	const char *cur = config_get_string(cfg, "BasicWindow", "ExtraBrowserDocks");
	if (cur && *cur) {
		struct dstr wrap = {0};
		dstr_printf(&wrap, "{\"d\":%s}", cur);
		obs_data_t *root = obs_data_create_from_json(wrap.array);
		obs_data_array_t *arr = root ? obs_data_get_array(root, "d") : NULL;
		for (size_t i = 0; arr && i < obs_data_array_count(arr); i++) {
			obs_data_t *it = obs_data_array_item(arr, i);
			if (strcmp(obs_data_get_string(it, "uuid"), DOCK_UUID) == 0)
				dstr_copy(&title, obs_data_get_string(it, "title"));
			obs_data_release(it);
		}
		obs_data_array_release(arr);
		obs_data_release(root);
		dstr_free(&wrap);
	}
	struct dstr name = {0};
	dstr_printf(&name, "%s" OBJ_NAME_SUFFIX, title.array);
	bool fresh = obs_data_get_bool(st, "fresh");
	int want = fresh ? (int)obs_data_get_int(st, "want_width") : 0;
	int w = fix_dock_width(cfg, name.array, want);
	if (w)
		obs_data_set_int(st, "width", w);
	obs_data_set_bool(st, "fresh", false);
	fix_geometry(cfg);
	config_save_safe(cfg, "tmp", NULL);
	dock_state_save(st);
	dstr_free(&name);
	dstr_free(&title);
	obs_data_release(st);
}
