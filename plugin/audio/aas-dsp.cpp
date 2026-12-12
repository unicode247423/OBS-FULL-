// AI Audio Studio — motor DSP propio. Copyright (C) 2026 Nathanael Diaz. GPL-2.0 (parte de AI Viral Clips).
// Fórmulas públicas: RBJ «Audio EQ Cookbook» (biquads), Giannoulis/Massberg/Reiss 2012 (rodilla suave),
// ITU-R BS.1770-4 y EBU R128 (sonoridad). Implementación escrita desde cero para este proyecto.
#include "aas-dsp.h"
#include <cmath>
#include <algorithm>

namespace aas {

static const double kPi = 3.14159265358979323846;

float db_to_lin(float db)
{
	return std::pow(10.f, db / 20.f);
}
float lin_to_db(float lin)
{
	return lin > 1e-8f ? 20.f * std::log10(lin) : -150.f;
}

// ================================================================ biquad
BiquadCoef BiquadCoef::design(FilterType t, double fs, double f0, double q, double gain_db)
{
	f0 = std::clamp(f0, 1.0, fs * 0.49);
	q = std::max(q, 0.05);
	const double A = std::pow(10.0, gain_db / 40.0);
	const double w = 2 * kPi * f0 / fs, cw = std::cos(w), sw = std::sin(w);
	const double al = sw / (2 * q);
	double b0, b1, b2, a0, a1, a2;
	switch (t) {
	case FilterType::Peak:
		b0 = 1 + al * A; b1 = -2 * cw; b2 = 1 - al * A;
		a0 = 1 + al / A; a1 = -2 * cw; a2 = 1 - al / A;
		break;
	case FilterType::LowShelf: {
		const double s = 2 * std::sqrt(A) * al;
		b0 = A * ((A + 1) - (A - 1) * cw + s); b1 = 2 * A * ((A - 1) - (A + 1) * cw); b2 = A * ((A + 1) - (A - 1) * cw - s);
		a0 = (A + 1) + (A - 1) * cw + s; a1 = -2 * ((A - 1) + (A + 1) * cw); a2 = (A + 1) + (A - 1) * cw - s;
		break;
	}
	case FilterType::HighShelf: {
		const double s = 2 * std::sqrt(A) * al;
		b0 = A * ((A + 1) + (A - 1) * cw + s); b1 = -2 * A * ((A - 1) + (A + 1) * cw); b2 = A * ((A + 1) + (A - 1) * cw - s);
		a0 = (A + 1) - (A - 1) * cw + s; a1 = 2 * ((A - 1) - (A + 1) * cw); a2 = (A + 1) - (A - 1) * cw - s;
		break;
	}
	case FilterType::HighPass:
		b0 = (1 + cw) / 2; b1 = -(1 + cw); b2 = (1 + cw) / 2;
		a0 = 1 + al; a1 = -2 * cw; a2 = 1 - al;
		break;
	case FilterType::LowPass:
		b0 = (1 - cw) / 2; b1 = 1 - cw; b2 = (1 - cw) / 2;
		a0 = 1 + al; a1 = -2 * cw; a2 = 1 - al;
		break;
	case FilterType::Notch:
		b0 = 1; b1 = -2 * cw; b2 = 1;
		a0 = 1 + al; a1 = -2 * cw; a2 = 1 - al;
		break;
	case FilterType::BandPass:
	default:
		b0 = al; b1 = 0; b2 = -al;
		a0 = 1 + al; a1 = -2 * cw; a2 = 1 - al;
		break;
	}
	BiquadCoef c;
	c.b0 = b0 / a0; c.b1 = b1 / a0; c.b2 = b2 / a0; c.a1 = a1 / a0; c.a2 = a2 / a0;
	return c;
}

double BiquadCoef::magnitude_db(double f, double fs) const
{
	const double w = 2 * kPi * f / fs;
	// H(e^jw) = (b0 + b1 e^-jw + b2 e^-2jw) / (1 + a1 e^-jw + a2 e^-2jw)
	const double c1 = std::cos(w), s1 = std::sin(w), c2 = std::cos(2 * w), s2 = std::sin(2 * w);
	const double nr = b0 + b1 * c1 + b2 * c2, ni = -(b1 * s1 + b2 * s2);
	const double dr = 1 + a1 * c1 + a2 * c2, di = -(a1 * s1 + a2 * s2);
	const double m = std::sqrt((nr * nr + ni * ni) / std::max(dr * dr + di * di, 1e-300));
	return 20 * std::log10(std::max(m, 1e-15));
}

void Biquad::reset()
{
	std::fill(std::begin(z1), std::end(z1), 0.0);
	std::fill(std::begin(z2), std::end(z2), 0.0);
}

void Biquad::process(float *const *ch, int nch, size_t frames)
{
	for (int c = 0; c < nch && c < kMaxCh; c++) {
		float *x = ch[c];
		double s1 = z1[c], s2 = z2[c];
		for (size_t i = 0; i < frames; i++) { // forma directa II transpuesta, en doble precisión
			const double in = x[i];
			const double out = c_.b0 * in + s1;
			s1 = c_.b1 * in - c_.a1 * out + s2;
			s2 = c_.b2 * in - c_.a2 * out;
			x[i] = (float)out;
		}
		// evita desnormales en silencio
		z1[c] = std::fabs(s1) < 1e-25 ? 0 : s1;
		z2[c] = std::fabs(s2) < 1e-25 ? 0 : s2;
	}
}

// ================================================================ EQ
void ParamEq::prepare(double fs)
{
	fs_ = fs;
	for (int b = 0; b < kEqBands; b++)
		bq_[b].c_ = BiquadCoef::design(band[b].type, fs, band[b].freq, band[b].q, band[b].gain_db);
}
void ParamEq::reset()
{
	for (auto &b : bq_)
		b.reset();
}
void ParamEq::process(float *const *ch, int nch, size_t frames)
{
	for (int b = 0; b < kEqBands; b++)
		if (band[b].on)
			bq_[b].process(ch, nch, frames);
}
double ParamEq::response_db(double f) const
{
	double db = 0;
	for (int b = 0; b < kEqBands; b++)
		if (band[b].on)
			db += BiquadCoef::design(band[b].type, fs_, band[b].freq, band[b].q, band[b].gain_db).magnitude_db(f, fs_);
	return db;
}

// ================================================================ envolvente
void Envelope::set(double fs, float a_ms, float r_ms)
{
	att = a_ms <= 0 ? 0.f : (float)std::exp(-1.0 / (fs * a_ms / 1000.0));
	rel = r_ms <= 0 ? 0.f : (float)std::exp(-1.0 / (fs * r_ms / 1000.0));
}

// ================================================================ compresor
float Compressor::static_curve(float x, float thr, float ratio, float knee)
{
	ratio = std::max(ratio, 1.f);
	const float d = x - thr;
	if (knee > 0 && 2 * std::fabs(d) <= knee)
		return x + (1.f / ratio - 1.f) * (d + knee / 2) * (d + knee / 2) / (2 * knee);
	if (2 * d > knee)
		return thr + d / ratio;
	return x;
}
void Compressor::prepare(double fs)
{
	env_.set(fs, attack_ms, release_ms);
}
void Compressor::reset()
{
	env_.y = 0;
	gr_db_ = 0;
}
void Compressor::process(float *const *ch, int nch, size_t frames)
{
	const float mk = db_to_lin(makeup_db);
	float maxgr = 0;
	for (size_t i = 0; i < frames; i++) {
		float pk = 0;
		for (int c = 0; c < nch; c++)
			pk = std::max(pk, std::fabs(ch[c][i])); // enlace estéreo: misma ganancia en todos los canales
		const float lvl = env_.run(pk);
		const float in_db = lin_to_db(lvl);
		const float gr = static_curve(in_db, threshold_db, ratio, knee_db) - in_db; // <= 0
		const float g = db_to_lin(gr) * mk;
		for (int c = 0; c < nch; c++)
			ch[c][i] *= g;
		maxgr = std::min(maxgr, gr);
	}
	gr_db_ = maxgr;
}

// ================================================================ limitador
void Limiter::prepare(double fs, int nch)
{
	la_ = std::max(1, (int)std::lround(fs * lookahead_ms / 1000.0));
	nch_ = std::clamp(nch, 1, kMaxCh);
	delay_.assign((size_t)la_ * nch_, 0.f);
	peakq_.assign((size_t)la_ + 1, 1.f);
	pos_ = 0;
	rel_ = (float)std::exp(-1.0 / (fs * std::max(release_ms, 1.f) / 1000.0));
	g_ = 1;
}
void Limiter::reset()
{
	std::fill(delay_.begin(), delay_.end(), 0.f);
	std::fill(peakq_.begin(), peakq_.end(), 1.f);
	g_ = 1;
	gr_db_ = 0;
}
void Limiter::process(float *const *ch, int nch, size_t frames)
{
	if (nch != nch_ || delay_.empty())
		return; // formato distinto al preparado: no tocar el audio
	const float ceil = db_to_lin(ceiling_db);
	const size_t W = peakq_.size();
	float mingain = 1;
	for (size_t i = 0; i < frames; i++) {
		float pk = 0;
		for (int c = 0; c < nch; c++)
			pk = std::max(pk, std::fabs(ch[c][i]));
		const float req = pk > ceil ? ceil / pk : 1.f;
		peakq_[(pos_ + la_) % W] = req; // la ventana cubre [n-la, n]
		float target = 1;
		for (size_t k = 0; k < W; k++)
			target = std::min(target, peakq_[k]);
		g_ = target < g_ ? target : rel_ * (g_ - target) + target;
		if (g_ > target && target < 1)
			g_ = std::min(g_, 1.f);
		const size_t di = (pos_ % la_) * nch;
		for (int c = 0; c < nch; c++) {
			const float delayed = delay_[di + c];
			delay_[di + c] = ch[c][i];
			float y = delayed * g_;
			// red de seguridad numérica: nunca por encima del techo
			if (y > ceil) y = ceil;
			else if (y < -ceil) y = -ceil;
			ch[c][i] = y;
		}
		pos_++;
		mingain = std::min(mingain, g_);
	}
	gr_db_ = lin_to_db(mingain);
}

// ================================================================ puerta / expansor
void Gate::prepare(double fs)
{
	fs_ = fs;
	det_.set(fs, 0.1f, 20.f);
	ga_ = (float)std::exp(-1.0 / (fs * std::max(attack_ms, 0.05f) / 1000.0));
	gr_ = (float)std::exp(-1.0 / (fs * std::max(release_ms, 1.f) / 1000.0));
}
void Gate::reset()
{
	det_.y = 0;
	g_ = 1;
	open_ = false;
	hold_left_ = 0;
}
void Gate::process(float *const *ch, int nch, size_t frames)
{
	const int hold = (int)(fs_ * hold_ms / 1000.0);
	for (size_t i = 0; i < frames; i++) {
		float pk = 0;
		for (int c = 0; c < nch; c++)
			pk = std::max(pk, std::fabs(ch[c][i]));
		const float lvl_db = lin_to_db(det_.run(pk));
		if (lvl_db >= threshold_db) {
			open_ = true;
			hold_left_ = hold;
		} else if (open_ && lvl_db < threshold_db - hysteresis_db) {
			if (hold_left_ > 0)
				hold_left_--;
			else
				open_ = false;
		}
		float target_db = 0;
		if (!open_)
			target_db = ratio > 1.f ? std::max(range_db, (lvl_db - threshold_db) * (ratio - 1.f)) : range_db;
		const float target = db_to_lin(target_db);
		g_ = target > g_ ? ga_ * (g_ - target) + target : gr_ * (g_ - target) + target;
		for (int c = 0; c < nch; c++)
			ch[c][i] *= g_;
	}
}

// ================================================================ nivelador automático
void AutoLevel::prepare(double fs)
{
	fs_ = fs;
	coef_ = std::exp(-1.0 / (fs * 0.4));   // RMS con ventana ~400 ms (sílabas)
	fcoef_ = std::exp(-1.0 / (fs * 0.05)); // detector rápido: ¿se está hablando AHORA?
}
void AutoLevel::reset()
{
	ms_ = 0;
	fast_ = 0;
	hi_ = lo_ = floor_db - 10.f;
	lo_hold_ = 0.f;
	g_db_ = 0;
	g_lin_ = 1;
}
void AutoLevel::process(float *const *ch, int nch, size_t frames)
{
	const size_t sub = 32; // la ganancia se recalcula cada 32 muestras y se interpola dentro
	for (size_t o = 0; o < frames; o += sub) {
		const size_t n = std::min(sub, frames - o);
		for (size_t i = 0; i < n; i++) {
			float pk = 0;
			for (int c = 0; c < nch; c++)
				pk = std::max(pk, std::fabs(ch[c][o + i]));
			ms_ = coef_ * ms_ + (1 - coef_) * (double)pk * pk;
			fast_ = fcoef_ * fast_ + (1 - fcoef_) * (double)pk * pk;
		}
		const float lvl = ms_ > 1e-20 ? (float)(10 * std::log10(ms_)) : -200.f;
		const float now = fast_ > 1e-20 ? std::max(-100.f, (float)(10 * std::log10(fast_))) : -100.f;
		const float dt0 = (float)n / (float)fs_;
		hi_ = now > hi_ ? now : hi_ - 10.f * dt0; // picos: caen 10 dB/s
		if (now < lo_) { // valle nuevo: se mantiene 400 ms y luego sube 25 dB/s (una señal continua lo cierra en ~1 s)
			lo_ = now;
			lo_hold_ = 0.4f;
		} else if (lo_hold_ > 0.f)
			lo_hold_ -= dt0;
		else
			lo_ += 25.f * dt0;
		lo_ = std::max(lo_, floor_db - 10.f);     // el valle nunca baja del ruido de fondo: arranques rápidos
		// solo se adapta mientras se habla: el nivel rápido está por encima del suelo y no muy por debajo del lento
		// (si no, es la cola de una frase o una pausa y subir la ganancia solo subiría el ruido)
		if (lvl > floor_db && now > floor_db && now > lvl - 6.f && hi_ - lo_ >= speech_spread_db_min) {
			const float want = std::clamp(target_db - lvl, min_gain_db, max_gain_db);
			const float dt = (float)n / (float)fs_;
			if (want > g_db_)
				g_db_ = std::min(want, g_db_ + up_db_s * dt);
			else
				g_db_ = std::max(want, g_db_ - down_db_s * dt);
		} // en silencio: ganancia congelada
		const float g1 = db_to_lin(g_db_);
		const float step = (g1 - g_lin_) / (float)n;
		for (int c = 0; c < nch; c++) {
			float g = g_lin_;
			for (size_t i = 0; i < n; i++) {
				g += step;
				ch[c][o + i] *= g;
			}
		}
		g_lin_ = g1;
	}
}

// ================================================================ medidores
void Meter::prepare(double fs, int nch)
{
	fs_ = fs;
	nch_ = std::clamp(nch, 1, kMaxCh);
	ms_coef_ = std::exp(-1.0 / (fs * 0.300)); // ventana RMS ~300 ms
	peak_decay_ = 0;
	reset();
}
void Meter::reset()
{
	std::fill(std::begin(peak_), std::end(peak_), 0.f);
	std::fill(std::begin(ms_), std::end(ms_), 0.0);
	clip_ = false;
}
void Meter::process(const float *const *ch, int nch, size_t frames)
{
	// caída de pico ~ 20 dB/s para que el medidor sea legible
	const float decay = (float)std::pow(10.0, -20.0 * (double)frames / fs_ / 20.0);
	for (int c = 0; c < nch && c < kMaxCh; c++) {
		float pk = peak_[c] * decay;
		double ms = ms_[c];
		for (size_t i = 0; i < frames; i++) {
			const float a = std::fabs(ch[c][i]);
			if (a > pk) pk = a;
			if (a >= 0.999f) clip_ = true;
			ms = ms_coef_ * ms + (1 - ms_coef_) * (double)a * a;
		}
		peak_[c] = pk;
		ms_[c] = ms;
	}
}
float Meter::peak_db(int c) const
{
	return c < kMaxCh ? lin_to_db(peak_[c]) : -150.f;
}
float Meter::rms_db(int c) const
{
	return c < kMaxCh ? lin_to_db((float)std::sqrt(ms_[c])) : -150.f;
}

// ================================================================ sonoridad BS.1770
static BiquadCoef kw_pre(double fs)
{
	const double G = 3.99984385397, Q = 0.7071752369554193, fc = 1681.9744509555319;
	const double K = std::tan(kPi * fc / fs), Vh = std::pow(10.0, G / 20.0), Vb = std::pow(Vh, 0.4996667741545416);
	const double a0 = 1 + K / Q + K * K;
	BiquadCoef c;
	c.b0 = (Vh + Vb * K / Q + K * K) / a0;
	c.b1 = 2 * (K * K - Vh) / a0;
	c.b2 = (Vh - Vb * K / Q + K * K) / a0;
	c.a1 = 2 * (K * K - 1) / a0;
	c.a2 = (1 - K / Q + K * K) / a0;
	return c;
}
static BiquadCoef kw_rlb(double fs)
{
	const double Q = 0.5003270373253953, fc = 38.13547087613982;
	const double K = std::tan(kPi * fc / fs), a0 = 1 + K / Q + K * K;
	BiquadCoef c;
	c.b0 = 1; c.b1 = -2; c.b2 = 1;
	c.a1 = 2 * (K * K - 1) / a0;
	c.a2 = (1 - K / Q + K * K) / a0;
	return c;
}
static inline double ch_weight(int c, int nch)
{
	if (nch == 6) // 5.1: L R C LFE Ls Rs
		return c == 3 ? 0.0 : (c >= 4 ? 1.41 : 1.0);
	return 1.0;
}
static inline double e_to_lufs(double e)
{
	return e > 1e-20 ? -0.691 + 10 * std::log10(e) : -150.0;
}

void Loudness::prepare(double fs, int nch)
{
	fs_ = fs;
	nch_ = std::clamp(nch, 1, kMaxCh);
	pre_ = kw_pre(fs);
	rlb_ = kw_rlb(fs);
	block_ = (size_t)std::lround(fs * 0.1);
	reset();
}
void Loudness::reset()
{
	for (auto &a : s1) a[0] = a[1] = 0;
	for (auto &a : s2) a[0] = a[1] = 0;
	sub_ = 0;
	acc_ = 0;
	ring_.assign(30, 0.0);
	ring_n_ = 0;
	blocks400_.clear();
	mom_ = st_ = 0;
	have_mom_ = have_st_ = false;
}
void Loudness::process(const float *const *ch, int nch, size_t frames)
{
	nch = std::min(nch, nch_);
	for (size_t i = 0; i < frames; i++) {
		double e = 0;
		for (int c = 0; c < nch; c++) {
			const double w = ch_weight(c, nch);
			if (w == 0) continue;
			double x = ch[c][i];
			// etapa 1 (estante agudo) y etapa 2 (pasa-altos RLB), DF-II transpuesta
			double y = pre_.b0 * x + s1[c][0];
			s1[c][0] = pre_.b1 * x - pre_.a1 * y + s1[c][1];
			s1[c][1] = pre_.b2 * x - pre_.a2 * y;
			x = y;
			y = rlb_.b0 * x + s2[c][0];
			s2[c][0] = rlb_.b1 * x - rlb_.a1 * y + s2[c][1];
			s2[c][1] = rlb_.b2 * x - rlb_.a2 * y;
			e += w * y * y;
		}
		acc_ += e;
		if (++sub_ >= block_) {
			ring_[ring_n_ % 30] = acc_ / (double)block_;
			ring_n_++;
			acc_ = 0;
			sub_ = 0;
			if (ring_n_ >= 4) {
				double m = 0;
				for (size_t k = 0; k < 4; k++) m += ring_[(ring_n_ - 1 - k) % 30];
				mom_ = m / 4;
				have_mom_ = true;
				blocks400_.push_back(mom_); // bloques de 400 ms con salto de 100 ms (75 % de solape)
			}
			if (ring_n_ >= 30) {
				double s = 0;
				for (double v : ring_) s += v;
				st_ = s / 30;
				have_st_ = true;
			}
		}
	}
}
float Loudness::momentary() const
{
	return have_mom_ ? (float)e_to_lufs(mom_) : -150.f;
}
float Loudness::short_term() const
{
	return have_st_ ? (float)e_to_lufs(st_) : -150.f;
}
float Loudness::integrated() const
{
	double sum = 0;
	size_t n = 0;
	for (double b : blocks400_)
		if (e_to_lufs(b) > -70.0) { sum += b; n++; }
	if (!n) return -150.f;
	const double rel = e_to_lufs(sum / n) - 10.0;
	sum = 0;
	n = 0;
	for (double b : blocks400_)
		if (e_to_lufs(b) > -70.0 && e_to_lufs(b) > rel) { sum += b; n++; }
	return n ? (float)e_to_lufs(sum / n) : -150.f;
}

// ================================================================ canal
void Channel::prepare(double fs, int nch)
{
	const bool fmt = !ready_ || fs != fs_ || nch != nch_;
	ready_ = true;
	fs_ = fs;
	nch_ = std::clamp(nch, 1, kMaxCh);
	hpf_.c_ = BiquadCoef::design(FilterType::HighPass, fs, s.hpf_freq, 0.707, 0);
	lpf_.c_ = BiquadCoef::design(FilterType::LowPass, fs, s.lpf_freq, 0.707, 0);
	s.agc.prepare(fs);
	s.gate.prepare(fs);
	s.eq.prepare(fs);
	s.comp.prepare(fs);
	if (fmt || s.limiter.latency_frames() == 0)
		s.limiter.prepare(fs, nch_);
	if (fmt) {
		in_.prepare(fs, nch_);
		out_.prepare(fs, nch_);
		lufs_.prepare(fs, nch_);
		reset();
	}
}
void Channel::reset()
{
	hpf_.reset();
	lpf_.reset();
	s.agc.reset();
	s.gate.reset();
	s.eq.reset();
	s.comp.reset();
	s.limiter.reset();
}
void Channel::process(float *const *ch, int nch, size_t frames)
{
	if (nch != nch_)
		prepare(fs_, nch);
	in_.process(ch, nch, frames);
	if (!s.bypass) {
		if (s.input_gain_db != 0.f) {
			const float g = db_to_lin(s.input_gain_db);
			for (int c = 0; c < nch; c++)
				for (size_t i = 0; i < frames; i++) ch[c][i] *= g;
		}
		if (s.hpf_on) hpf_.process(ch, nch, frames);
		if (s.lpf_on) lpf_.process(ch, nch, frames);
		if (s.agc.on) s.agc.process(ch, nch, frames);
		if (s.gate.on) s.gate.process(ch, nch, frames);
		if (s.eq_on) s.eq.process(ch, nch, frames);
		if (s.comp.on) s.comp.process(ch, nch, frames);
	}
	// volumen + balance (ley de potencia constante; centro = ganancia unitaria), con rampa para no hacer clics
	float tl = 0, tr = 0;
	if (!s.mute) {
		const float v = db_to_lin(s.volume_db);
		const double ang = (std::clamp(s.balance, -1.f, 1.f) + 1.0) * kPi / 4.0;
		tl = v * (float)(std::cos(ang) * std::sqrt(2.0));
		tr = v * (float)(std::sin(ang) * std::sqrt(2.0));
		tl = std::min(tl, v);
		tr = std::min(tr, v);
	}
	const float step = frames ? 1.f / (float)frames : 1.f;
	for (int c = 0; c < nch; c++) {
		const bool right = nch >= 2 && (c % 2) == 1;
		const float a = right ? gr_ : gl_, b = right ? tr : tl;
		for (size_t i = 0; i < frames; i++)
			ch[c][i] *= a + (b - a) * step * (float)(i + 1);
	}
	gl_ = tl;
	gr_ = tr;
	if (!s.bypass && s.limiter.on) s.limiter.process(ch, nch, frames);
	out_.process(ch, nch, frames);
	lufs_.process(ch, nch, frames);
}

// ================================================================ presets
static void base(ChannelSettings &s)
{
	ChannelSettings d;
	d.volume_db = s.volume_db;
	d.mute = s.mute;
	d.balance = s.balance;
	s = d;
	for (int i = 0; i < kEqBands; i++) s.eq.band[i] = EqBand{};
}
static void band(ChannelSettings &s, int i, FilterType t, float f, float q, float g)
{
	s.eq.band[i] = EqBand{true, t, f, q, g};
	s.eq_on = true;
}
static void agc(ChannelSettings &s, float target)
{
	s.agc.on = true;
	s.agc.target_db = target;
}
static void setc(ChannelSettings &s, float thr, float ratio, float knee, float att, float rel, float mk)
{
	s.comp.on = true;
	s.comp.threshold_db = thr; s.comp.ratio = ratio; s.comp.knee_db = knee;
	s.comp.attack_ms = att; s.comp.release_ms = rel; s.comp.makeup_db = mk;
}
const std::vector<Preset> &presets()
{
	static const std::vector<Preset> list = {
		{"plano", "Plano (sin efectos)", [](ChannelSettings &s) { base(s); }},
		{"gaming", "Gaming", [](ChannelSettings &s) {
			 base(s);
			 band(s, 0, FilterType::LowShelf, 90, 0.7f, 2.5f);
			 band(s, 1, FilterType::Peak, 350, 1.0f, -2.f);
			 band(s, 2, FilterType::Peak, 3200, 1.0f, 2.f);
			 band(s, 3, FilterType::HighShelf, 9000, 0.7f, 1.5f);
			 setc(s, -20, 2.f, 8, 15, 150, 2);
			 s.limiter.on = true;
		 }},
		{"fps", "FPS competitivo (pasos y disparos)", [](ChannelSettings &s) {
			 base(s);
			 band(s, 0, FilterType::LowShelf, 120, 0.7f, -4.f);
			 band(s, 1, FilterType::Peak, 450, 1.0f, -2.f);
			 band(s, 2, FilterType::Peak, 2500, 1.2f, 4.f);
			 band(s, 3, FilterType::Peak, 5000, 1.5f, 3.f);
			 setc(s, -28, 4.f, 10, 5, 80, 6);
			 s.limiter.on = true;
		 }},
		{"musica", "Música", [](ChannelSettings &s) {
			 base(s);
			 band(s, 0, FilterType::LowShelf, 80, 0.7f, 2.f);
			 band(s, 1, FilterType::HighShelf, 10000, 0.7f, 1.5f);
			 s.limiter.on = true;
		 }},
		{"streaming", "Streaming (mezcla para el directo)", [](ChannelSettings &s) {
			 base(s);
			 s.hpf_on = true; s.hpf_freq = 40;
			 setc(s, -18, 2.5f, 6, 20, 200, 2);
			 s.limiter.on = true; s.limiter.ceiling_db = -1.f;
		 }},
		{"podcast", "Podcast", [](ChannelSettings &s) {
			 base(s);
			 s.hpf_on = true; s.hpf_freq = 80;
			 s.gate.on = true; s.gate.ratio = 2.f; s.gate.threshold_db = -50; s.gate.range_db = -20;
			 band(s, 0, FilterType::Peak, 250, 1.0f, -2.5f);
			 band(s, 1, FilterType::Peak, 3000, 1.0f, 2.5f);
			 band(s, 2, FilterType::HighShelf, 10000, 0.7f, 1.5f);
			 setc(s, -22, 3.f, 6, 8, 120, 4);
			 s.limiter.on = true;
			 agc(s, -18);
		 }},
		{"voz", "Voz clara", [](ChannelSettings &s) {
			 base(s);
			 s.hpf_on = true; s.hpf_freq = 90;
			 band(s, 0, FilterType::Peak, 200, 1.2f, -2.f);
			 band(s, 1, FilterType::Peak, 2800, 1.0f, 3.f);
			 band(s, 2, FilterType::Peak, 7000, 2.0f, -1.5f);
			 setc(s, -20, 3.f, 6, 6, 100, 3);
			 s.limiter.on = true;
			 agc(s, -18);
		 }},
		{"microfono", "Micrófono de directo (puerta + compresión)", [](ChannelSettings &s) {
			 base(s);
			 s.hpf_on = true; s.hpf_freq = 85;
			 s.gate.on = true; s.gate.threshold_db = -40; s.gate.range_db = -60; // umbral sobre la voz ya nivelada (~-18 dB)
			 band(s, 0, FilterType::Peak, 300, 1.0f, -2.f);
			 band(s, 1, FilterType::Peak, 3500, 1.0f, 3.f);
			 setc(s, -20, 4.f, 6, 5, 100, 5);
			 s.limiter.on = true; s.limiter.ceiling_db = -1.f;
			 agc(s, -18);
		 }},
		{"auriculares", "Auriculares", [](ChannelSettings &s) {
			 base(s);
			 band(s, 0, FilterType::LowShelf, 100, 0.7f, 1.5f);
			 band(s, 1, FilterType::Peak, 3000, 1.5f, -1.5f);
			 band(s, 2, FilterType::HighShelf, 8000, 0.7f, -1.f);
			 s.limiter.on = true;
		 }},
		{"comunicacion", "Comunicación (Discord, chat)", [](ChannelSettings &s) {
			 base(s);
			 s.hpf_on = true; s.hpf_freq = 120;
			 s.lpf_on = true; s.lpf_freq = 9000;
			 band(s, 0, FilterType::Peak, 2500, 1.0f, 3.f);
			 setc(s, -24, 3.f, 6, 5, 120, 4);
			 s.limiter.on = true;
			 agc(s, -20);
		 }},
	};
	return list;
}
bool apply_preset(const std::string &id, ChannelSettings &s)
{
	for (auto &p : presets())
		if (id == p.id) {
			p.apply(s);
			return true;
		}
	return false;
}

} // namespace aas
