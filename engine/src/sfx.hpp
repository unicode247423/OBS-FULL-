/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// Biblioteca de efectos de sonido sintetizados (sin muestras de terceros ni descargas).
// Se generan una vez en <exe>/sfx y se eligen según el momento: transiciones, gancho, impactos,
// subidas de tensión y un acento propio para cada tipo (risas, pelea, épico, baile, consejo).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace sfx {
namespace fs = std::filesystem;
static const int R = 48000;
static const double PI = 3.14159265358979323846;

struct Rng {
	uint32_t s;
	explicit Rng(uint32_t seed) : s(seed ? seed : 1) {}
	double operator()() // −1..1
	{
		s ^= s << 13;
		s ^= s >> 17;
		s ^= s << 5;
		return (s & 0xFFFFFF) / 8388608.0 - 1.0;
	}
};

// filtro de estado variable TPT (Zavalishin/Cytomic): estable con cualquier corte y Q, también en barridos rápidos
struct Svf {
	double lp = 0, bp = 0, hp = 0;
	double ic1 = 0, ic2 = 0;
	void run(double x, double fc, double q)
	{
		double g = std::tan(PI * std::clamp(fc, 20.0, R * 0.45) / R), k = 1.0 / std::max(0.3, q);
		double a1 = 1.0 / (1.0 + g * (g + k)), a2 = g * a1, a3 = g * a2;
		double v3 = x - ic2, v1 = a1 * ic1 + a2 * v3, v2 = ic2 + a2 * ic1 + a3 * v3;
		ic1 = 2 * v1 - ic1;
		ic2 = 2 * v2 - ic2;
		lp = v2;
		bp = v1;
		hp = x - k * v1 - v2;
	}
};

// cola de reverberación sencilla (4 peines + 2 pasa todo)
static void reverb(std::vector<float> &s, double mix, double size = 1.0)
{
	const int cl[4] = {1557, 1617, 1491, 1422}, al[2] = {225, 556};
	std::vector<std::vector<float>> cb(4), ab(2);
	for (int k = 0; k < 4; k++)
		cb[k].assign((size_t)(cl[k] * size), 0.f);
	for (int k = 0; k < 2; k++)
		ab[k].assign(al[k], 0.f);
	std::vector<size_t> ci(4, 0), ai(2, 0);
	for (auto &v : s) {
		double in = v, o = 0;
		for (int k = 0; k < 4; k++) {
			float &d = cb[k][ci[k]];
			o += d;
			d = (float)(in + d * 0.80);
			ci[k] = (ci[k] + 1) % cb[k].size();
		}
		o *= 0.25;
		for (int k = 0; k < 2; k++) {
			float &d = ab[k][ai[k]];
			double y = -o * 0.5 + d;
			d = (float)(o + d * 0.5);
			o = y;
			ai[k] = (ai[k] + 1) % ab[k].size();
		}
		v = (float)(in * (1 - mix) + o * mix);
	}
}

static void normalize(std::vector<float> &s, double peak = 0.89)
{
	double m = 1e-9;
	for (float v : s)
		m = std::max(m, (double)std::fabs(v));
	for (auto &v : s)
		v = (float)(v / m * peak);
	size_t fade = std::min(s.size(), (size_t)(0.004 * R)); // sin clics al final
	for (size_t i = 0; i < fade; i++)
		s[s.size() - 1 - i] *= (float)i / fade;
}

static std::vector<float> buf(double secs) { return std::vector<float>((size_t)(secs * R), 0.f); }

// ---- generadores ------------------------------------------------------------------------------
// barrido de ruido: f(t) = a→b→c (t en 0..1), forma de la envolvente
static std::vector<float> sweep_noise(double dur, double fa, double fb, double fc, double q, double attack, uint32_t seed)
{
	auto s = buf(dur);
	Rng rnd(seed);
	Svf f;
	for (size_t i = 0; i < s.size(); i++) {
		double t = (double)i / s.size();
		double fr = t < 0.5 ? fa * std::pow(fb / fa, t * 2) : fb * std::pow(fc / fb, (t - 0.5) * 2);
		double env = t < attack ? std::pow(t / attack, 1.5) : std::pow(1 - (t - attack) / (1 - attack), 1.6);
		f.run(rnd(), fr, q);
		s[i] = (float)(f.bp * env);
	}
	return s;
}

static std::vector<float> kick(double dur, double f0, double f1, double decay, double click, uint32_t seed)
{
	auto s = buf(dur);
	Rng rnd(seed);
	double ph = 0;
	for (size_t i = 0; i < s.size(); i++) {
		double t = (double)i / R;
		ph += 2 * PI * (f1 + (f0 - f1) * std::exp(-t * 14)) / R;
		double body = std::sin(ph) * std::exp(-t * decay);
		s[i] = (float)std::tanh((body + rnd() * click * std::exp(-t * 90)) * 1.8);
	}
	return s;
}

// campana / metal: parciales inarmónicos
static std::vector<float> partials(double dur, const std::vector<std::pair<double, double>> &fr_decay, double bright)
{
	auto s = buf(dur);
	for (size_t i = 0; i < s.size(); i++) {
		double t = (double)i / R, v = 0;
		int k = 0;
		for (auto &p : fr_decay)
			v += std::sin(2 * PI * p.first * t) * std::exp(-t * p.second) * std::pow(bright, k++);
		s[i] = (float)(v * std::min(1.0, t * 2000)); // ataque de 0,5 ms
	}
	return s;
}

static void mix_into(std::vector<float> &dst, const std::vector<float> &src, double at, double gain)
{
	size_t o = (size_t)(at * R);
	if (dst.size() < o + src.size())
		dst.resize(o + src.size(), 0.f);
	for (size_t i = 0; i < src.size(); i++)
		dst[o + i] += (float)(src[i] * gain);
}

static double saw(double ph) { return 2 * (ph / (2 * PI) - std::floor(ph / (2 * PI) + 0.5)); }

struct Def {
	const char *file;
	std::function<std::vector<float>()> gen;
};

static std::vector<Def> library()
{
	return {
		// --- transiciones ---
		{"tr_whoosh_up.wav", [] { auto s = sweep_noise(0.45, 300, 3200, 700, 2.5, 0.55, 11); reverb(s, 0.15); return s; }},
		{"tr_whoosh_down.wav", [] { auto s = sweep_noise(0.38, 5000, 1400, 400, 2.0, 0.25, 12); reverb(s, 0.12); return s; }},
		{"tr_swipe.wav", [] { return sweep_noise(0.20, 1800, 6500, 9000, 1.6, 0.6, 13); }},
		{"tr_air.wav", [] { auto s = sweep_noise(0.75, 160, 1500, 500, 1.2, 0.5, 14); reverb(s, 0.25, 1.2); return s; }},
		{"tr_swoosh_in.wav",
		 [] {
			 auto s = sweep_noise(0.55, 400, 2500, 6000, 2.2, 0.97, 15);
			 return s;
		 }},
		{"tr_zap.wav",
		 [] {
			 auto s = buf(0.28);
			 double ph = 0;
			 for (size_t i = 0; i < s.size(); i++) {
				 double t = (double)i / s.size();
				 double f = 2600 * std::pow(180.0 / 2600, t) * (1 + 0.04 * std::sin(2 * PI * 38 * t * 0.28));
				 ph += 2 * PI * f / R;
				 s[i] = (float)((std::sin(ph) + 0.35 * std::sin(3 * ph)) * std::pow(1 - t, 1.3));
			 }
			 reverb(s, 0.2);
			 return s;
		 }},
		{"tr_glitch.wav",
		 [] {
			 auto s = buf(0.34);
			 Rng rnd(77);
			 double ph = 0, hold = 0;
			 int cnt = 0;
			 for (size_t i = 0; i < s.size(); i++) {
				 if (i % 1100 == 0) // cada ~23 ms cambia el fragmento
					 cnt = (int)((rnd() + 1) * 3);
				 double t = (double)i / s.size();
				 ph += 2 * PI * (220 * (1 + cnt)) / R;
				 double sq = std::sin(ph) > 0 ? 1 : -1;
				 if (i % (2 + cnt * 3) == 0) // reducción de resolución (bitcrush)
					 hold = cnt % 2 ? sq * 0.6 : rnd();
				 double gate = (cnt == 0 || cnt == 3) ? 0.15 : 1.0;
				 s[i] = (float)(std::round(hold * 6) / 6 * gate * (1 - t * 0.5));
			 }
			 return s;
		 }},
		{"tr_shutter.wav",
		 [] {
			 auto s = buf(0.16);
			 Rng rnd(5);
			 Svf f;
			 for (size_t i = 0; i < s.size(); i++) {
				 double t = (double)i / R;
				 double e = std::exp(-t * 180) + std::exp(-std::max(0.0, t - 0.07) * 200) * (t >= 0.07 ? 0.8 : 0);
				 f.run(rnd(), 3500, 1.2);
				 s[i] = (float)(f.hp * e);
			 }
			 return s;
		 }},
		// --- gancho (inicio del clip) ---
		{"hk_pop.wav",
		 [] {
			 auto s = buf(0.14);
			 double ph = 0;
			 for (size_t i = 0; i < s.size(); i++) {
				 double t = (double)i / R;
				 ph += 2 * PI * (950 - 2500 * t) / R;
				 s[i] = (float)(std::sin(ph) * std::exp(-t * 32));
			 }
			 return s;
		 }},
		{"hk_ding.wav",
		 [] {
			 auto s = partials(1.3, {{880, 3.2}, {880 * 2.76, 5.5}, {880 * 5.4, 9}, {880 * 8.93, 14}}, 0.55);
			 reverb(s, 0.25, 1.3);
			 return s;
		 }},
		{"hk_bloop.wav",
		 [] {
			 auto s = buf(0.16);
			 double ph = 0;
			 for (size_t i = 0; i < s.size(); i++) {
				 double t = (double)i / s.size();
				 ph += 2 * PI * (280 + 900 * t * t) / R;
				 s[i] = (float)(std::sin(ph) * std::sin(PI * t));
			 }
			 return s;
		 }},
		{"hk_chime.wav",
		 [] {
			 auto s = buf(0.9);
			 auto n1 = partials(0.7, {{1318.5, 5}, {2637, 9}}, 0.4), n2 = partials(0.7, {{1975.5, 5}, {3951, 9}}, 0.4);
			 mix_into(s, n1, 0.0, 0.7);
			 mix_into(s, n2, 0.09, 0.7);
			 reverb(s, 0.3, 1.1);
			 return s;
		 }},
		// --- impactos ---
		{"im_boom.wav",
		 [] {
			 auto s = kick(1.4, 120, 38, 3.2, 0.6, 21);
			 Rng rnd(22);
			 Svf f;
			 for (size_t i = 0; i < s.size(); i++) {
				 double t = (double)i / R;
				 f.run(rnd(), 400, 0.8);
				 s[i] += (float)(f.lp * 1.4 * std::exp(-t * 7));
			 }
			 reverb(s, 0.25, 1.4);
			 return s;
		 }},
		{"im_punch.wav", [] { return kick(0.35, 170, 52, 11, 0.9, 23); }},
		{"im_hit.wav",
		 [] {
			 auto s = kick(1.6, 110, 40, 3.8, 0.5, 24);
			 auto m = partials(1.6, {{196, 4}, {311, 5}, {467, 6.5}, {742, 8}, {1131, 11}}, 0.8);
			 mix_into(s, m, 0.0, 0.35);
			 reverb(s, 0.35, 1.6);
			 return s;
		 }},
		{"im_thud.wav",
		 [] {
			 auto s = kick(0.5, 95, 60, 9, 0.2, 25);
			 Rng rnd(26);
			 Svf f;
			 for (size_t i = 0; i < s.size(); i++) {
				 double t = (double)i / R;
				 f.run(rnd(), 260, 0.9);
				 s[i] += (float)(f.lp * 2.0 * std::exp(-t * 18));
			 }
			 return s;
		 }},
		{"im_clang.wav",
		 [] {
			 auto s = partials(1.2, {{523, 3.5}, {1187, 4.5}, {1723, 6}, {2611, 8}, {3407, 11}}, 0.85);
			 auto k = kick(0.2, 300, 120, 25, 1.0, 27);
			 mix_into(s, k, 0, 0.4);
			 reverb(s, 0.3, 1.2);
			 return s;
		 }},
		// --- subidas de tensión ---
		{"ri_noise.wav",
		 [] {
			 auto s = buf(1.3);
			 Rng rnd(31);
			 Svf f;
			 double ph = 0;
			 for (size_t i = 0; i < s.size(); i++) {
				 double t = (double)i / s.size();
				 ph += 2 * PI * (180 + 900 * t * t) / R;
				 f.run(rnd(), 300 + 6000 * t * t, 1.5);
				 double env = std::pow(t, 1.8) * (t > 0.97 ? (1 - t) / 0.03 : 1.0);
				 s[i] = (float)((std::sin(ph) * 0.35 + f.bp * 1.6) * env);
			 }
			 return s;
		 }},
		{"ri_tone.wav",
		 [] {
			 auto s = buf(1.5);
			 double ph[3] = {0, 0, 0};
			 for (size_t i = 0; i < s.size(); i++) {
				 double t = (double)i / s.size();
				 double f = 200 * std::pow(8.0, t), trem = 0.6 + 0.4 * std::sin(2 * PI * (4 + 18 * t) * t * 1.5);
				 double v = 0;
				 for (int k = 0; k < 3; k++) {
					 ph[k] += 2 * PI * f * (1 + 0.006 * (k - 1)) / R;
					 v += saw(ph[k]);
				 }
				 s[i] = (float)(v / 3 * trem * std::pow(t, 1.5) * (t > 0.97 ? (1 - t) / 0.03 : 1.0));
			 }
			 Svf f;
			 for (auto &x : s) {
				 f.run(x, 2500, 0.7);
				 x = (float)f.lp;
			 }
			 return s;
		 }},
		{"ri_reverse.wav",
		 [] { // platillo al revés
			 auto s = buf(1.2);
			 Rng rnd(33);
			 Svf f;
			 for (size_t i = 0; i < s.size(); i++) {
				 double t = (double)i / s.size();
				 f.run(rnd(), 7000, 0.7);
				 s[i] = (float)(f.hp * std::pow(t, 3.0) * (t > 0.985 ? (1 - t) / 0.015 : 1.0));
			 }
			 return s;
		 }},
		// --- acentos por tipo de momento ---
		{"ac_boing.wav",
		 [] { // risas: muelle
			 auto s = buf(0.75);
			 double ph = 0;
			 for (size_t i = 0; i < s.size(); i++) {
				 double t = (double)i / R;
				 double f = 210 + 170 * std::sin(2 * PI * 11 * t) * std::exp(-t * 3.2) + 60 * std::exp(-t * 8);
				 ph += 2 * PI * f / R;
				 s[i] = (float)((std::sin(ph) + 0.25 * std::sin(2 * ph)) * std::exp(-t * 4.2));
			 }
			 return s;
		 }},
		{"ac_rimshot.wav",
		 [] { // risas: «ba-dum-tss»
			 auto s = buf(1.4);
			 auto tom = [](double f, uint32_t sd) {
				 auto t = kick(0.25, f * 1.6, f, 14, 0.35, sd);
				 return t;
			 };
			 mix_into(s, tom(170, 41), 0.0, 0.8);
			 mix_into(s, tom(120, 42), 0.16, 0.8);
			 auto cy = buf(1.1);
			 Rng rnd(43);
			 Svf f;
			 for (size_t i = 0; i < cy.size(); i++) {
				 double t = (double)i / R;
				 f.run(rnd(), 8000, 0.6);
				 cy[i] = (float)(f.hp * std::exp(-t * 3.5));
			 }
			 mix_into(s, cy, 0.34, 0.9);
			 return s;
		 }},
		{"ac_scratch.wav",
		 [] { // risas: disco rayado
			 auto s = buf(0.42);
			 Rng rnd(44);
			 Svf f;
			 for (size_t i = 0; i < s.size(); i++) {
				 double t = (double)i / s.size();
				 double sp = std::sin(2 * PI * 2.4 * t); // adelante y atrás
				 f.run(rnd(), 400 + 2600 * std::fabs(sp), 4.0);
				 s[i] = (float)(f.bp * (0.3 + std::fabs(sp)) * (1 - t * 0.4));
			 }
			 return s;
		 }},
		{"ac_sting.wav",
		 [] { // pelea: golpe dramático con acorde grave
			 auto s = buf(2.0);
			 const double fr[4] = {55, 82.4, 110, 130.8};
			 double ph[4] = {0, 0, 0, 0};
			 Svf f;
			 for (size_t i = 0; i < s.size(); i++) {
				 double t = (double)i / R, v = 0;
				 for (int k = 0; k < 4; k++) {
					 ph[k] += 2 * PI * fr[k] / R;
					 v += saw(ph[k]);
				 }
				 f.run(v / 4, 300 + 1800 * std::exp(-t * 2.5), 0.8);
				 s[i] = (float)(f.lp * std::min(1.0, t * 60) * std::exp(-t * 1.6));
			 }
			 mix_into(s, kick(1.0, 100, 40, 4, 0.5, 45), 0, 0.8);
			 reverb(s, 0.3, 1.5);
			 return s;
		 }},
		{"ac_bassdrop.wav",
		 [] { // épico / baile
			 auto s = buf(1.6);
			 double ph = 0;
			 for (size_t i = 0; i < s.size(); i++) {
				 double t = (double)i / R;
				 ph += 2 * PI * (30 + 70 * std::exp(-t * 2.2)) / R;
				 s[i] = (float)std::tanh(std::sin(ph) * 2.2 * std::exp(-t * 1.4) * std::min(1.0, t * 200));
			 }
			 mix_into(s, sweep_noise(0.5, 6000, 1500, 200, 1.0, 0.05, 46), 0, 0.35);
			 return s;
		 }},
		{"ac_horn.wav",
		 [] { // baile: bocina de fiesta (sintetizada)
			 auto s = buf(1.0);
			 double ph[3] = {0, 0, 0};
			 Svf f;
			 for (size_t i = 0; i < s.size(); i++) {
				 double t = (double)i / R;
				 double bend = 1 + 0.03 * std::exp(-t * 18);
				 double v = 0;
				 for (int k = 0; k < 3; k++) {
					 ph[k] += 2 * PI * 466 * bend * (1 + 0.004 * (k - 1)) / R;
					 v += saw(ph[k]);
				 }
				 f.run(v / 3, 2400, 1.4);
				 double env = std::min(1.0, t * 80) * (t > 0.85 ? std::max(0.0, (1.0 - t) / 0.15) : 1.0);
				 s[i] = (float)std::tanh(f.lp * 2.0 * env);
			 }
			 reverb(s, 0.2);
			 return s;
		 }},
		{"ac_bell.wav",
		 [] { // consejo: campana suave
			 auto s = partials(1.8, {{523.25, 1.8}, {523.25 * 2.0, 2.6}, {523.25 * 3.01, 3.8}, {523.25 * 4.2, 6}}, 0.5);
			 reverb(s, 0.35, 1.5);
			 return s;
		 }},
	};
}

// genera lo que falte (o todo si cambió la versión de la biblioteca)
static void ensure(const fs::path &dir, const std::function<void(const fs::path &, const std::vector<float> &, int)> &write)
{
	const char *VERSION = "sfx-v3";
	std::error_code ec;
	fs::create_directories(dir, ec);
	bool fresh = !fs::exists(dir / VERSION);
	for (auto &d : library())
		if (fresh || !fs::exists(dir / d.file)) {
			auto s = d.gen();
			normalize(s);
			write(dir / d.file, s, R);
		}
	if (fresh) {
		FILE *f = fopen((dir / VERSION).string().c_str(), "wb");
		if (f)
			fclose(f);
	}
}

// --- elección: variada, sin repetir seguido, estable para el mismo clip ---
static const std::map<std::string, std::vector<std::string>> &groups()
{
	static const std::map<std::string, std::vector<std::string>> G = {
		{"transition", {"tr_whoosh_up.wav", "tr_whoosh_down.wav", "tr_swipe.wav", "tr_air.wav", "tr_swoosh_in.wav", "tr_zap.wav", "tr_glitch.wav"}},
		{"hook", {"hk_pop.wav", "hk_ding.wav", "hk_bloop.wav", "hk_chime.wav", "tr_shutter.wav"}},
		{"impact", {"im_punch.wav", "im_thud.wav", "im_boom.wav", "im_hit.wav", "im_clang.wav"}},
		{"riser", {"ri_noise.wav", "ri_tone.wav", "ri_reverse.wav"}},
		{"peak_risas", {"ac_boing.wav", "ac_rimshot.wav", "ac_scratch.wav"}},
		{"peak_pelea", {"ac_sting.wav", "im_hit.wav", "im_boom.wav"}},
		{"peak_epico", {"ac_bassdrop.wav", "im_hit.wav", "im_boom.wav"}},
		{"peak_baile", {"ac_horn.wav", "ac_bassdrop.wav", "im_punch.wav"}},
		{"peak_consejo", {"ac_bell.wav", "hk_chime.wav"}},
		{"glitch", {"tr_glitch.wav", "tr_zap.wav"}},
	};
	return G;
}

struct Picker {
	uint32_t seed;
	std::map<std::string, size_t> next;
	std::string last;
	explicit Picker(const std::string &key)
	{
		uint32_t h = 2166136261u; // FNV-1a del id del clip: mismo clip → mismos sonidos al re-renderizar
		for (unsigned char c : key)
			h = (h ^ c) * 16777619u;
		seed = h;
	}
	std::string pick(const std::string &group)
	{
		auto it = groups().find(group);
		if (it == groups().end() || it->second.empty())
			return "";
		const auto &v = it->second;
		if (!next.count(group))
			next[group] = (seed >> 3) % v.size() + (size_t)(group.size() * 7) % v.size();
		std::string f;
		for (size_t tries = 0; tries < v.size(); tries++) {
			f = v[next[group] % v.size()];
			next[group]++;
			if (f != last)
				break;
		}
		last = f;
		return f;
	}
};
} // namespace sfx
