// SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
// AI Audio Studio · filtro de audio de OBS «AI Audio Studio (canal)»: cadena DSP propia por fuente.
// No destructivo: OBS conserva la fuente original y el filtro se puede desactivar o poner en «Escuchar original».
#include "aas-filter.h"
#include "aas-dsp.h"
extern "C" {
#include <obs-module.h>
#include <media-io/audio-io.h>
}
#include <atomic>
#include <mutex>
#include <string>
#include <vector>
#include <algorithm>
#include <cstring>

using namespace aas;

static const int kUiBands = 5; // bandas visibles en las propiedades (el motor admite 8)

struct AasFilter {
	obs_source_t *ctx = nullptr;
	std::mutex mx;
	ChannelSettings pending;
	bool dirty = true;
	Channel ch;
	uint32_t fs = 0;
	int nch = 0;
	AasMeters m;
	std::atomic<bool> reset_lufs{false};
};

static std::mutex g_reg_mx;
static std::vector<AasFilter *> g_reg;

// ------------------------------------------------------------------ ajustes <-> ChannelSettings
static const char *type_ids[] = {"peak", "lowshelf", "highshelf", "highpass", "lowpass", "notch", "bandpass"};

static void band_key(char *b, size_t n, int i, const char *f)
{
	snprintf(b, n, "eq%d_%s", i, f);
}

static ChannelSettings from_settings(obs_data_t *s)
{
	ChannelSettings c;
	c.bypass = obs_data_get_bool(s, "bypass");
	c.input_gain_db = (float)obs_data_get_double(s, "in_gain");
	c.hpf_on = obs_data_get_bool(s, "hpf_on");
	c.hpf_freq = (float)obs_data_get_double(s, "hpf_freq");
	c.lpf_on = obs_data_get_bool(s, "lpf_on");
	c.lpf_freq = (float)obs_data_get_double(s, "lpf_freq");
	c.agc.on = obs_data_get_bool(s, "agc_on");
	c.agc.target_db = (float)obs_data_get_double(s, "agc_target");
	c.agc.max_gain_db = (float)obs_data_get_double(s, "agc_max");
	c.gate.on = obs_data_get_bool(s, "gate_on");
	c.gate.threshold_db = (float)obs_data_get_double(s, "gate_thr");
	c.gate.range_db = (float)obs_data_get_double(s, "gate_range");
	c.gate.ratio = (float)obs_data_get_double(s, "gate_ratio");
	c.gate.release_ms = (float)obs_data_get_double(s, "gate_rel");
	c.eq_on = obs_data_get_bool(s, "eq_on");
	for (int i = 0; i < kUiBands; i++) {
		char k[32];
		band_key(k, sizeof k, i, "on");
		c.eq.band[i].on = obs_data_get_bool(s, k);
		band_key(k, sizeof k, i, "type");
		const char *t = obs_data_get_string(s, k);
		for (int j = 0; j < 7; j++)
			if (t && strcmp(t, type_ids[j]) == 0)
				c.eq.band[i].type = (FilterType)j;
		band_key(k, sizeof k, i, "freq");
		c.eq.band[i].freq = (float)obs_data_get_double(s, k);
		band_key(k, sizeof k, i, "gain");
		c.eq.band[i].gain_db = (float)obs_data_get_double(s, k);
		band_key(k, sizeof k, i, "q");
		c.eq.band[i].q = (float)obs_data_get_double(s, k);
	}
	c.comp.on = obs_data_get_bool(s, "comp_on");
	c.comp.threshold_db = (float)obs_data_get_double(s, "comp_thr");
	c.comp.ratio = (float)obs_data_get_double(s, "comp_ratio");
	c.comp.knee_db = (float)obs_data_get_double(s, "comp_knee");
	c.comp.attack_ms = (float)obs_data_get_double(s, "comp_att");
	c.comp.release_ms = (float)obs_data_get_double(s, "comp_rel");
	c.comp.makeup_db = (float)obs_data_get_double(s, "comp_makeup");
	c.limiter.on = obs_data_get_bool(s, "lim_on");
	c.limiter.ceiling_db = (float)obs_data_get_double(s, "lim_ceil");
	return c;
}

static void to_settings(const ChannelSettings &c, obs_data_t *s)
{
	obs_data_set_bool(s, "bypass", c.bypass);
	obs_data_set_double(s, "in_gain", c.input_gain_db);
	obs_data_set_bool(s, "hpf_on", c.hpf_on);
	obs_data_set_double(s, "hpf_freq", c.hpf_freq);
	obs_data_set_bool(s, "lpf_on", c.lpf_on);
	obs_data_set_double(s, "lpf_freq", c.lpf_freq);
	obs_data_set_bool(s, "agc_on", c.agc.on);
	obs_data_set_double(s, "agc_target", c.agc.target_db);
	obs_data_set_double(s, "agc_max", c.agc.max_gain_db);
	obs_data_set_bool(s, "gate_on", c.gate.on);
	obs_data_set_double(s, "gate_thr", c.gate.threshold_db);
	obs_data_set_double(s, "gate_range", c.gate.range_db);
	obs_data_set_double(s, "gate_ratio", c.gate.ratio);
	obs_data_set_double(s, "gate_rel", c.gate.release_ms);
	obs_data_set_bool(s, "eq_on", c.eq_on);
	for (int i = 0; i < kUiBands; i++) {
		char k[32];
		band_key(k, sizeof k, i, "on");
		obs_data_set_bool(s, k, c.eq.band[i].on);
		band_key(k, sizeof k, i, "type");
		obs_data_set_string(s, k, type_ids[(int)c.eq.band[i].type]);
		band_key(k, sizeof k, i, "freq");
		obs_data_set_double(s, k, c.eq.band[i].freq);
		band_key(k, sizeof k, i, "gain");
		obs_data_set_double(s, k, c.eq.band[i].gain_db);
		band_key(k, sizeof k, i, "q");
		obs_data_set_double(s, k, c.eq.band[i].q);
	}
	obs_data_set_bool(s, "comp_on", c.comp.on);
	obs_data_set_double(s, "comp_thr", c.comp.threshold_db);
	obs_data_set_double(s, "comp_ratio", c.comp.ratio);
	obs_data_set_double(s, "comp_knee", c.comp.knee_db);
	obs_data_set_double(s, "comp_att", c.comp.attack_ms);
	obs_data_set_double(s, "comp_rel", c.comp.release_ms);
	obs_data_set_double(s, "comp_makeup", c.comp.makeup_db);
	obs_data_set_bool(s, "lim_on", c.limiter.on);
	obs_data_set_double(s, "lim_ceil", c.limiter.ceiling_db);
}

// ------------------------------------------------------------------ callbacks de OBS
static const char *f_name(void *)
{
	return "AI Audio Studio (canal)";
}

static void f_defaults(obs_data_t *s)
{
	ChannelSettings c; // plano: todo apagado
	static const float freqs[kUiBands] = {100, 300, 1000, 3000, 8000};
	for (int i = 0; i < kUiBands; i++) {
		c.eq.band[i].freq = freqs[i];
		c.eq.band[i].q = 1.0f;
		c.eq.band[i].type = i == 0 ? FilterType::LowShelf : i == kUiBands - 1 ? FilterType::HighShelf : FilterType::Peak;
	}
	obs_data_t *tmp = obs_data_create();
	to_settings(c, tmp);
	obs_data_item_t *it = obs_data_first(tmp);
	for (; it; obs_data_item_next(&it)) { // copiar como valores por defecto
		const char *k = obs_data_item_get_name(it);
		switch (obs_data_item_gettype(it)) {
		case OBS_DATA_BOOLEAN: obs_data_set_default_bool(s, k, obs_data_item_get_bool(it)); break;
		case OBS_DATA_NUMBER: obs_data_set_default_double(s, k, obs_data_item_get_double(it)); break;
		case OBS_DATA_STRING: obs_data_set_default_string(s, k, obs_data_item_get_string(it)); break;
		default: break;
		}
	}
	obs_data_release(tmp);
	obs_data_set_default_string(s, "preset", "microfono");
}

static void f_update(void *data, obs_data_t *s)
{
	auto *f = static_cast<AasFilter *>(data);
	ChannelSettings c = from_settings(s);
	std::lock_guard<std::mutex> lk(f->mx);
	f->pending = c;
	f->dirty = true;
}

static void *f_create(obs_data_t *s, obs_source_t *ctx)
{
	auto *f = new AasFilter();
	f->ctx = ctx;
	f_update(f, s);
	std::lock_guard<std::mutex> lk(g_reg_mx);
	g_reg.push_back(f);
	return f;
}

static void f_destroy(void *data)
{
	auto *f = static_cast<AasFilter *>(data);
	{
		std::lock_guard<std::mutex> lk(g_reg_mx);
		g_reg.erase(std::remove(g_reg.begin(), g_reg.end(), f), g_reg.end());
	}
	delete f;
}

static struct obs_audio_data *f_audio(void *data, struct obs_audio_data *a)
{
	auto *f = static_cast<AasFilter *>(data);
	audio_t *ao = obs_get_audio();
	const uint32_t fs = audio_output_get_sample_rate(ao);
	const int nch = (int)std::min<size_t>(audio_output_get_channels(ao), kMaxCh);
	if (!a || !a->frames || nch <= 0)
		return a;
	{
		std::unique_lock<std::mutex> lk(f->mx, std::try_to_lock); // nunca bloquear el hilo de audio
		if (lk.owns_lock() && (f->dirty || fs != f->fs || nch != f->nch)) {
			f->ch.s = f->pending;
			f->ch.prepare(fs, nch);
			f->fs = fs;
			f->nch = nch;
			f->dirty = false;
		}
	}
	if (!f->fs)
		return a;
	if (f->reset_lufs.exchange(false))
		f->ch.reset_loudness();
	float *planes[kMaxCh];
	for (int c = 0; c < nch; c++) {
		planes[c] = reinterpret_cast<float *>(a->data[c]);
		if (!planes[c])
			return a;
	}
	f->ch.process(planes, nch, a->frames);
	// medidores para el panel (lecturas atómicas)
	const Meter &mi = f->ch.meter_in(), &mo = f->ch.meter_out();
	float pin = -150, pout = -150, rms = -150;
	for (int c = 0; c < nch; c++) {
		pin = std::max(pin, mi.peak_db(c));
		pout = std::max(pout, mo.peak_db(c));
		rms = std::max(rms, mo.rms_db(c));
	}
	f->m.in_peak_db = pin;
	f->m.out_peak_db = pout;
	f->m.out_rms_db = rms;
	f->m.agc_gain_db = f->ch.s.agc.on ? f->ch.s.agc.gain_db() : 0.f;
	f->m.comp_gr_db = f->ch.s.comp.on ? f->ch.s.comp.gain_reduction_db() : 0.f;
	f->m.lim_gr_db = f->ch.s.limiter.on ? f->ch.s.limiter.gain_reduction_db() : 0.f;
	f->m.gate_open = !f->ch.s.gate.on || f->ch.s.gate.is_open();
	f->m.lufs_m = f->ch.loudness().momentary();
	f->m.lufs_s = f->ch.loudness().short_term();
	f->m.lufs_i = f->ch.loudness().integrated();
	if (mi.clipped()) {
		f->m.clip_in_count++;
		const_cast<Meter &>(mi).clear_clip();
	}
	if (mo.clipped()) {
		f->m.clip_out_count++;
		const_cast<Meter &>(mo).clear_clip();
	}
	f->m.updates++;
	return a;
}

static bool apply_preset_clicked(obs_properties_t *, obs_property_t *, void *data)
{
	auto *f = static_cast<AasFilter *>(data);
	obs_data_t *s = obs_source_get_settings(f->ctx);
	ChannelSettings c = from_settings(s);
	if (apply_preset(obs_data_get_string(s, "preset"), c)) {
		to_settings(c, s);
		obs_source_update(f->ctx, s);
	}
	obs_data_release(s);
	return true; // refrescar la ventana de propiedades
}

static bool reset_lufs_clicked(obs_properties_t *, obs_property_t *, void *data)
{
	auto *f = static_cast<AasFilter *>(data);
	f->reset_lufs = true; // lo aplica el hilo de audio en el siguiente bloque
	return false;
}

static obs_properties_t *f_props(void *data)
{
	obs_properties_t *p = obs_properties_create();
	obs_property_t *pl = obs_properties_add_list(p, "preset", "Preset", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	for (auto &ps : presets())
		obs_property_list_add_string(pl, ps.name, ps.id);
	obs_properties_add_button2(p, "apply_preset", "Aplicar preset (sustituye los ajustes de abajo)", apply_preset_clicked, data);
	obs_properties_add_bool(p, "bypass", "Escuchar original (sin efectos, para comparar)");
	obs_properties_add_float_slider(p, "in_gain", "Ganancia de entrada (dB)", -24, 24, 0.5);

	obs_properties_t *g = obs_properties_create();
	obs_properties_add_bool(g, "hpf_on", "Pasa-altos (quita retumbes y golpes)");
	obs_properties_add_float_slider(g, "hpf_freq", "Frecuencia pasa-altos (Hz)", 20, 400, 1);
	obs_properties_add_bool(g, "lpf_on", "Pasa-bajos (quita siseo)");
	obs_properties_add_float_slider(g, "lpf_freq", "Frecuencia pasa-bajos (Hz)", 3000, 20000, 100);
	obs_properties_add_group(p, "grp_filters", "Filtros", OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	obs_properties_add_bool(g, "agc_on", "Activar nivelador automático (sube la voz si el micrófono llega bajo)");
	obs_properties_add_float_slider(g, "agc_target", "Nivel objetivo de la voz (dB RMS)", -30, -10, 0.5);
	obs_properties_add_float_slider(g, "agc_max", "Subida máxima (dB)", 0, 40, 1);
	obs_properties_add_group(p, "grp_agc", "Nivelador automático de voz", OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	obs_properties_add_bool(g, "gate_on", "Activar puerta de ruido / expansor");
	obs_properties_add_float_slider(g, "gate_thr", "Umbral (dB)", -80, 0, 0.5);
	obs_properties_add_float_slider(g, "gate_range", "Atenuación máxima (dB)", -80, 0, 1);
	obs_properties_add_float_slider(g, "gate_ratio", "Proporción (0 = puerta; 2-4 = expansor suave)", 0, 8, 0.1);
	obs_properties_add_float_slider(g, "gate_rel", "Liberación (ms)", 10, 1000, 5);
	obs_properties_add_group(p, "grp_gate", "Puerta de ruido", OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	obs_properties_add_bool(g, "eq_on", "Activar ecualizador paramétrico");
	for (int i = 0; i < kUiBands; i++) {
		char k[32], lbl[64];
		band_key(k, sizeof k, i, "on");
		snprintf(lbl, sizeof lbl, "Banda %d", i + 1);
		obs_properties_add_bool(g, k, lbl);
		band_key(k, sizeof k, i, "type");
		obs_property_t *t = obs_properties_add_list(g, k, "  Tipo", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
		obs_property_list_add_string(t, "Campana", "peak");
		obs_property_list_add_string(t, "Estante graves", "lowshelf");
		obs_property_list_add_string(t, "Estante agudos", "highshelf");
		obs_property_list_add_string(t, "Pasa-altos", "highpass");
		obs_property_list_add_string(t, "Pasa-bajos", "lowpass");
		obs_property_list_add_string(t, "Muesca (notch)", "notch");
		band_key(k, sizeof k, i, "freq");
		obs_properties_add_float_slider(g, k, "  Frecuencia (Hz)", 20, 20000, 1);
		band_key(k, sizeof k, i, "gain");
		obs_properties_add_float_slider(g, k, "  Ganancia (dB)", -18, 18, 0.1);
		band_key(k, sizeof k, i, "q");
		obs_properties_add_float_slider(g, k, "  Q (ancho)", 0.1, 10, 0.01);
	}
	obs_properties_add_group(p, "grp_eq", "Ecualizador", OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	obs_properties_add_bool(g, "comp_on", "Activar compresor");
	obs_properties_add_float_slider(g, "comp_thr", "Umbral (dB)", -60, 0, 0.5);
	obs_properties_add_float_slider(g, "comp_ratio", "Proporción", 1, 20, 0.1);
	obs_properties_add_float_slider(g, "comp_knee", "Rodilla (dB)", 0, 24, 0.5);
	obs_properties_add_float_slider(g, "comp_att", "Ataque (ms)", 0.1, 200, 0.1);
	obs_properties_add_float_slider(g, "comp_rel", "Liberación (ms)", 10, 2000, 5);
	obs_properties_add_float_slider(g, "comp_makeup", "Ganancia de compensación (dB)", 0, 24, 0.5);
	obs_properties_add_group(p, "grp_comp", "Compresor", OBS_GROUP_NORMAL, g);

	g = obs_properties_create();
	obs_properties_add_bool(g, "lim_on", "Activar limitador (nunca supera el techo; 1,5 ms de anticipación)");
	obs_properties_add_float_slider(g, "lim_ceil", "Techo (dBFS)", -12, 0, 0.1);
	obs_properties_add_group(p, "grp_lim", "Limitador", OBS_GROUP_NORMAL, g);

	obs_properties_add_button2(p, "reset_lufs", "Reiniciar medición LUFS integrada", reset_lufs_clicked, data);
	return p;
}

void aas_filter_register(void)
{
	struct obs_source_info si = {};
	si.id = "aas_channel_filter";
	si.type = OBS_SOURCE_TYPE_FILTER;
	si.output_flags = OBS_SOURCE_AUDIO;
	si.get_name = f_name;
	si.create = f_create;
	si.destroy = f_destroy;
	si.update = f_update;
	si.get_defaults = f_defaults;
	si.get_properties = f_props;
	si.filter_audio = f_audio;
	obs_register_source(&si);
}

std::vector<AasChannelView> aas_filter_list(void)
{
	std::vector<AasChannelView> out;
	std::lock_guard<std::mutex> lk(g_reg_mx);
	for (auto *f : g_reg) {
		obs_source_t *parent = obs_filter_get_parent(f->ctx);
		AasChannelView v;
		v.filter = obs_source_get_weak_source(f->ctx);
		v.source_name = parent ? obs_source_get_name(parent) : "";
		v.enabled = obs_source_enabled(f->ctx);
		const AasMeters &m = f->m;
		v.m.in_peak_db = m.in_peak_db;
		v.m.out_peak_db = m.out_peak_db;
		v.m.out_rms_db = m.out_rms_db;
		v.m.comp_gr_db = m.comp_gr_db;
		v.m.agc_gain_db = m.agc_gain_db;
		v.m.lim_gr_db = m.lim_gr_db;
		v.m.lufs_m = m.lufs_m;
		v.m.lufs_s = m.lufs_s;
		v.m.lufs_i = m.lufs_i;
		v.m.gate_open = m.gate_open;
		v.m.clip_in = m.clip_in_count;
		v.m.clip_out = m.clip_out_count;
		v.m.updates = m.updates;
		out.push_back(v);
	}
	return out;
}

bool aas_filter_apply_preset(obs_source_t *filter, const char *preset_id)
{
	obs_data_t *s = obs_source_get_settings(filter);
	ChannelSettings c = from_settings(s);
	bool ok = apply_preset(preset_id ? preset_id : "", c);
	if (ok) {
		to_settings(c, s);
		obs_data_set_string(s, "preset", preset_id);
		obs_source_update(filter, s);
	}
	obs_data_release(s);
	return ok;
}
