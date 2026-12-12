// Pruebas automáticas del motor DSP de AI Audio Studio. Señales sintéticas, valores de referencia publicados.
// Salida: una línea por prueba con el valor medido; código de salida != 0 si alguna falla.
#include "../../plugin/audio/aas-dsp.h"
#include <cmath>
#include <cstdio>
#include <vector>
#include <chrono>
#include <algorithm>

using namespace aas;
static int fails = 0;
static void check(bool ok, const char *name, const char *fmt, double v)
{
	char b[160];
	snprintf(b, sizeof b, fmt, v);
	printf("[%s] %-58s %s\n", ok ? "OK  " : "FALLO", name, b);
	if (!ok) fails++;
}
static const double PI = 3.14159265358979323846;

struct Buf {
	int nch;
	std::vector<std::vector<float>> d;
	std::vector<float *> p;
	Buf(int n, size_t frames) : nch(n), d(n, std::vector<float>(frames, 0.f)), p(n)
	{
		for (int c = 0; c < n; c++) p[c] = d[c].data();
	}
	size_t frames() const { return d[0].size(); }
};
static void sine(Buf &b, double fs, double f, double amp_db, int only_ch = -1, size_t off = 0)
{
	const double a = std::pow(10.0, amp_db / 20.0);
	for (int c = 0; c < b.nch; c++)
		for (size_t i = 0; i < b.frames(); i++)
			b.d[c][i] = (only_ch < 0 || only_ch == c) ? (float)(a * std::sin(2 * PI * f * (double)(i + off) / fs)) : 0.f;
}
static double rms_db_range(const Buf &b, int c, size_t from, size_t to)
{
	double s = 0;
	for (size_t i = from; i < to; i++) s += (double)b.d[c][i] * b.d[c][i];
	return 10 * std::log10(std::max(s / (double)(to - from), 1e-30));
}
static float max_abs(const Buf &b)
{
	float m = 0;
	for (auto &ch : b.d)
		for (float x : ch) m = std::max(m, std::fabs(x));
	return m;
}
// procesa por bloques de 480 como haría OBS
template <class F> static void blocks(Buf &b, F f, size_t bs = 480)
{
	for (size_t o = 0; o < b.frames(); o += bs) {
		size_t n = std::min(bs, b.frames() - o);
		std::vector<float *> q(b.nch);
		for (int c = 0; c < b.nch; c++) q[c] = b.p[c] + o;
		f(q.data(), b.nch, n);
	}
}

int main()
{
	const double fs = 48000;
	printf("AI Audio Studio — pruebas DSP (fs = %.0f Hz)\n\n", fs);

	// ---- 1. EQ: pico +6 dB a 1 kHz medido en la señal procesada
	{
		ParamEq eq;
		eq.band[0] = EqBand{true, FilterType::Peak, 1000, 1.0f, 6.f};
		eq.prepare(fs);
		Buf b(2, 48000);
		sine(b, fs, 1000, -20);
		blocks(b, [&](float *const *q, int n, size_t f) { eq.process(q, n, f); });
		double g = rms_db_range(b, 0, 24000, 48000) - (-20 - 3.0103);
		check(std::fabs(g - 6.0) < 0.05, "EQ pico +6 dB @1 kHz: ganancia medida", "%.3f dB", g);
		double r = eq.response_db(1000);
		check(std::fabs(r - 6.0) < 0.01, "EQ curva teórica @1 kHz", "%.3f dB", r);
		double far = eq.response_db(100);
		check(std::fabs(far) < 0.3, "EQ pico no afecta 100 Hz", "%.3f dB", far);
	}
	// ---- 2. Pasa-altos 80 Hz: -3 dB en el corte, fuerte atenuación a 20 Hz
	{
		auto c = BiquadCoef::design(FilterType::HighPass, fs, 80, 0.7071, 0);
		check(std::fabs(c.magnitude_db(80, fs) + 3.01) < 0.05, "Pasa-altos 80 Hz: -3 dB en el corte", "%.3f dB", c.magnitude_db(80, fs));
		check(c.magnitude_db(20, fs) < -23.5, "Pasa-altos 80 Hz: atenuación a 20 Hz (12 dB/oct)", "%.2f dB", c.magnitude_db(20, fs));
		auto l = BiquadCoef::design(FilterType::LowShelf, fs, 100, 0.7071, 4);
		check(std::fabs(l.magnitude_db(20, fs) - 4) < 0.2, "Estante grave +4 dB a 20 Hz", "%.3f dB", l.magnitude_db(20, fs));
	}
	// ---- 3. Compresor: curva estática 4:1 por encima del umbral
	{
		float out = Compressor::static_curve(-10, -20, 4, 0);
		check(std::fabs(out - (-17.5f)) < 1e-4, "Compresor 4:1 umbral -20: entrada -10 -> -17.5 dB", "%.3f dB", out);
		float k = Compressor::static_curve(-20, -20, 4, 6);
		check(k < -20 && k > -21.2, "Compresor rodilla suave 6 dB en el umbral", "%.3f dB", k);
		Compressor cp;
		cp.on = true; cp.threshold_db = -20; cp.ratio = 4; cp.knee_db = 0; cp.attack_ms = 1; cp.release_ms = 50;
		cp.prepare(fs);
		Buf b(2, 96000);
		sine(b, fs, 1000, -6); // pico -6 dBFS
		blocks(b, [&](float *const *q, int n, size_t f) { cp.process(q, n, f); });
		// pico -6 -> salida esperada en pico: -20 + 14/4 = -16.5 dBFS (detector de pico): RMS = -19.5
		double r = rms_db_range(b, 0, 48000, 96000);
		check(std::fabs(r - (-19.51)) < 0.6, "Compresor en régimen: RMS de salida (esperado ~-19.5)", "%.2f dBFS", r);
	}
	// ---- 4. Limitador: nada supera el techo, ni con picos instantáneos de +6 dBFS
	{
		Limiter lm;
		lm.on = true; lm.ceiling_db = -1; lm.release_ms = 50; lm.lookahead_ms = 1.5f;
		lm.prepare(fs, 2);
		Buf b(2, 48000);
		sine(b, fs, 220, -12);
		for (size_t i = 10000; i < 10003; i++) b.d[0][i] = 2.0f; // transitorio +6 dBFS
		for (size_t i = 30000; i < 30200; i++) b.d[1][i] = -1.6f;
		blocks(b, [&](float *const *q, int n, size_t f) { lm.process(q, n, f); });
		float m = max_abs(b);
		check(m <= db_to_lin(-1.f) + 1e-6f, "Limitador: pico máximo de salida (techo -1 dBFS)", "%.3f dBFS", lin_to_db(m));
		check(lm.latency_frames() == 72, "Limitador: latencia de anticipación 1.5 ms", "%.0f muestras", lm.latency_frames());
		// señal bajo el techo: debe pasar intacta (solo retrasada)
		Limiter l2;
		l2.on = true; l2.ceiling_db = -1; l2.prepare(fs, 1);
		Buf c(1, 4800);
		sine(c, fs, 1000, -12);
		std::vector<float> orig = c.d[0];
		blocks(c, [&](float *const *q, int n, size_t f) { l2.process(q, n, f); });
		double err = 0;
		for (size_t i = 72; i < 4800; i++) err = std::max(err, (double)std::fabs(c.d[0][i] - orig[i - 72]));
		check(err < 1e-6, "Limitador: señal bajo el techo sale idéntica", "error máx %.2e", err);
	}
	// ---- 5. Puerta de ruido: cierra el ruido de fondo, deja pasar la voz
	{
		Gate g;
		g.on = true; g.threshold_db = -40; g.range_db = -60; g.hold_ms = 50; g.release_ms = 50;
		g.prepare(fs);
		Buf b(1, 96000);
		sine(b, fs, 300, -60);                 // "ruido" a -60 dBFS
		Buf v(1, 48000);
		sine(v, fs, 300, -12);
		for (size_t i = 0; i < 48000; i++) b.d[0][48000 + i] = v.d[0][i]; // "voz" en la segunda mitad
		blocks(b, [&](float *const *q, int n, size_t f) { g.process(q, n, f); });
		double noise = rms_db_range(b, 0, 24000, 46000);
		double voice = rms_db_range(b, 0, 60000, 96000);
		check(noise < -110, "Puerta: ruido de -63 dB RMS atenuado", "%.1f dBFS", noise);
		check(std::fabs(voice - (-15.05)) < 0.1, "Puerta: voz pasa sin cambio", "%.2f dBFS", voice);
	}
	// ---- 6. Sonoridad BS.1770: seno 1 kHz a 0 dBFS en UN canal = -3.01 LUFS (referencia de la norma)
	{
		Loudness L;
		L.prepare(fs, 2);
		Buf b(2, (size_t)(fs * 10));
		sine(b, fs, 1000, 0, 0);
		blocks(b, [&](float *const *q, int n, size_t f) { L.process(q, n, f); });
		check(std::fabs(L.integrated() + 3.01) < 0.05, "LUFS integrada: 1 kHz 0 dBFS un canal (ref -3.01)", "%.3f LUFS", L.integrated());
		check(std::fabs(L.momentary() + 3.01) < 0.05, "LUFS momentánea", "%.3f LUFS", L.momentary());
		check(std::fabs(L.short_term() + 3.01) < 0.05, "LUFS a corto plazo", "%.3f LUFS", L.short_term());
		// EBU Tech 3341 caso 1: estéreo 1 kHz a -23 dBFS por canal -> -23 LUFS
		Loudness L2;
		L2.prepare(fs, 2);
		Buf e(2, (size_t)(fs * 20));
		sine(e, fs, 1000, -23);
		blocks(e, [&](float *const *q, int n, size_t f) { L2.process(q, n, f); });
		check(std::fabs(L2.integrated() + 23.0) < 0.1, "EBU 3341 caso 1: -23 dBFS estéreo = -23 LUFS", "%.3f LUFS", L2.integrated());
		// misma prueba a 44.1 kHz (coeficientes calculados para cualquier frecuencia)
		Loudness L3;
		L3.prepare(44100, 2);
		Buf h(2, 44100 * 10);
		sine(h, 44100, 1000, -23);
		blocks(h, [&](float *const *q, int n, size_t f) { L3.process(q, n, f); }, 441);
		check(std::fabs(L3.integrated() + 23.0) < 0.1, "BS.1770 a 44.1 kHz: -23 LUFS", "%.3f LUFS", L3.integrated());
		// compuerta: 10 s a -23 + 10 s de silencio -> la integrada no baja
		Loudness L4;
		L4.prepare(fs, 2);
		Buf s(2, (size_t)(fs * 20));
		sine(s, fs, 1000, -23);
		for (auto &c : s.d) std::fill(c.begin() + (long)(fs * 10), c.end(), 0.f);
		blocks(s, [&](float *const *q, int n, size_t f) { L4.process(q, n, f); });
		check(std::fabs(L4.integrated() + 23.0) < 0.2, "LUFS compuerta absoluta: el silencio no cuenta", "%.3f LUFS", L4.integrated());
	}
	// ---- 7. Canal: balance de potencia constante, silencio, bypass, medidores
	{
		Channel ch;
		ch.prepare(fs, 2);
		Buf b(2, 48000);
		sine(b, fs, 1000, -20);
		blocks(b, [&](float *const *q, int n, size_t f) { ch.process(q, n, f); });
		double l = rms_db_range(b, 0, 24000, 48000), r = rms_db_range(b, 1, 24000, 48000);
		check(std::fabs(l + 23.01) < 0.02 && std::fabs(r + 23.01) < 0.02, "Canal plano: ganancia unitaria", "L %.3f dBFS", l);
		check(std::fabs(ch.meter_out().peak_db(0) + 20) < 0.3, "Medidor de pico", "%.2f dBFS", ch.meter_out().peak_db(0));
		check(std::fabs(ch.meter_out().rms_db(0) + 23.01) < 0.2, "Medidor RMS", "%.2f dBFS", ch.meter_out().rms_db(0));
		ch.s.balance = 1.f;
		Buf c(2, 48000);
		sine(c, fs, 1000, -20);
		blocks(c, [&](float *const *q, int n, size_t f) { ch.process(q, n, f); });
		double lb = rms_db_range(c, 0, 24000, 48000), rb = rms_db_range(c, 1, 24000, 48000);
		check(lb < -120 && std::fabs(rb + 23.01) < 0.05, "Balance a la derecha: L silencio, R sin pasar de 0 dB", "R %.3f dBFS", rb);
		ch.s.balance = 0;
		ch.s.mute = true;
		Buf d(2, 48000);
		sine(d, fs, 1000, -20);
		blocks(d, [&](float *const *q, int n, size_t f) { ch.process(q, n, f); });
		check(rms_db_range(d, 0, 4800, 48000) < -140, "Silenciar", "%.1f dBFS", rms_db_range(d, 0, 4800, 48000));
	}
	// ---- 8. Presets: todos se aplican y ninguno satura con señal fuerte
	{
		int n = 0;
		float worst = -150;
		for (auto &p : presets()) {
			Channel ch;
			apply_preset(p.id, ch.s);
			ch.prepare(fs, 2);
			Buf b(2, 48000);
			sine(b, fs, 2500, -3);
			blocks(b, [&](float *const *q, int nn, size_t f) { ch.process(q, nn, f); });
			float m = lin_to_db(max_abs(b));
			if (ch.s.limiter.on) worst = std::max(worst, m);
			n++;
		}
		check(n == 10, "Presets disponibles", "%.0f", n);
		check(worst <= -0.99f, "Presets con limitador: pico máximo con seno de -3 dBFS", "%.2f dBFS", worst);
	}
	// ---- 9. Rendimiento: cadena completa (preset micrófono), estéreo 48 kHz
	{
		Channel ch;
		apply_preset("microfono", ch.s);
		ch.prepare(fs, 2);
		Buf b(2, 480);
		const int iters = 6000; // 60 s de audio
		auto t0 = std::chrono::steady_clock::now();
		for (int k = 0; k < iters; k++) {
			sine(b, fs, 440, -12, -1, (size_t)k * 480);
			ch.process(b.p.data(), 2, 480);
		}
		double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		double load = sec / 60.0 * 100.0;
		printf("       cadena completa: %.3f s de CPU para 60 s de audio estéreo = %.3f %% de un núcleo\n", sec, load);
		check(load < 5.0, "Rendimiento: carga de CPU de un canal completo", "%.3f %%", load);
	}

	// ---- 10. Nivelador automático de voz: el caso real del 2026-12-12 (voz a ~-50 dBFS, agentes a ~-17)
	{
		// "voz": ráfagas de 600 ms con pausas de 200 ms, seno modulado de 220 Hz, RMS ~-50 dBFS en las ráfagas
		auto speech = [&](Buf &b, double rms_db, size_t from, size_t to) {
			const double a = std::pow(10.0, rms_db / 20.0) * std::sqrt(2.0);
			for (size_t i = from; i < to; i++) {
				double t = (double)i / fs;
				bool on = std::fmod(t, 0.8) < 0.6;
				float v = on ? (float)(a * std::sin(2 * PI * 220 * t)) : 0.f;
				for (int c = 0; c < b.nch; c++) b.d[c][i] = v;
			}
		};
		auto burst_rms = [&](const Buf &b, size_t from, size_t to) { // RMS solo en las ráfagas
			double s2 = 0; size_t n = 0;
			for (size_t i = from; i < to; i++) {
				double t = (double)i / fs;
				double ph = std::fmod(t, 0.8);
				if (ph > 0.05 && ph < 0.55) { s2 += (double)b.d[0][i] * b.d[0][i]; n++; }
			}
			return 10 * std::log10(std::max(s2 / std::max<size_t>(n, 1), 1e-30));
		};
		AutoLevel ag;
		ag.on = true; ag.target_db = -18;
		ag.prepare(fs);
		const size_t N = (size_t)(fs * 30);
		Buf b(2, N);
		speech(b, -50, 0, (size_t)(fs * 20));                 // 20 s de voz baja
		for (size_t i = (size_t)(fs * 20); i < N; i++)        // 10 s de "ruido de fondo" a -80 dBFS
			for (int c = 0; c < 2; c++) b.d[c][i] = (float)(1e-4 * std::sin(2 * PI * 3000 * (double)i / fs));
		float g_at_20 = 0;
		for (size_t o = 0; o < N; o += 480) {
			size_t n = std::min<size_t>(480, N - o);
			float *q[2] = {b.p[0] + o, b.p[1] + o};
			ag.process(q, 2, n);
			if (o <= (size_t)(fs * 20) && o + n > (size_t)(fs * 20)) g_at_20 = ag.gain_db();
		}
		double lvl = burst_rms(b, (size_t)(fs * 14), (size_t)(fs * 20));
		check(std::fabs(lvl - (-18.0)) < 2.0, "Nivelador: voz de -50 dB llevada a ~-18 dB (RMS en ráfagas)", "%.2f dBFS", lvl);
		check(ag.gain_db() <= g_at_20 + 0.01f, "Nivelador: en silencio la ganancia se congela (no sube el ruido)", "%.2f dB", ag.gain_db());
		check(g_at_20 <= 36.01f, "Nivelador: ganancia máxima respetada (36 dB)", "%.2f dB", g_at_20);
		// un grito de 1 s 20 dB por encima sigue destacando (la detección de momentos lo necesita)
		AutoLevel a2;
		a2.on = true; a2.target_db = -18; a2.prepare(fs);
		Buf c(2, (size_t)(fs * 17));
		speech(c, -50, 0, (size_t)(fs * 15));
		speech(c, -30, (size_t)(fs * 15), (size_t)(fs * 16));
		speech(c, -50, (size_t)(fs * 16), (size_t)(fs * 17));
		blocks(c, [&](float *const *q, int n, size_t f) { a2.process(q, n, f); });
		double before = burst_rms(c, (size_t)(fs * 12), (size_t)(fs * 15)), shout = burst_rms(c, (size_t)(fs * 15), (size_t)(fs * 16));
		check(shout - before > 12.0, "Nivelador: un grito de +20 dB sigue destacando más de 12 dB", "+%.1f dB", shout - before);
		// música continua por el canal del micrófono (caso real 19:31): el nivelador NO debe subirla
		AutoLevel a3;
		a3.on = true; a3.target_db = -18; a3.prepare(fs);
		Buf m(2, (size_t)(fs * 15));
		for (size_t i = 0; i < m.frames(); i++) {
			double t = (double)i / fs;
			double amp = std::pow(10.0, -45.0 / 20.0) * (1.0 + 0.25 * std::sin(2 * PI * 2.0 * t)); // ±2 dB de vaivén
			float v = (float)(amp * (0.5 * std::sin(2 * PI * 440 * t) + 0.3 * std::sin(2 * PI * 660 * t) + 0.2 * std::sin(2 * PI * 880 * t)));
			m.d[0][i] = m.d[1][i] = v;
		}
		blocks(m, [&](float *const *q, int n, size_t f) { a3.process(q, n, f); });
		check(a3.gain_db() < 3.0f, "Nivelador: música continua a -45 dB no se sube (no es voz)", "%.2f dB", a3.gain_db());
		// cadena completa (preset micrófono): voz baja nivelada y sin pasar del techo del limitador
		Channel ch;
		apply_preset("microfono", ch.s);
		ch.prepare(fs, 2);
		Buf d(2, (size_t)(fs * 20));
		speech(d, -50, 0, d.frames());
		blocks(d, [&](float *const *q, int n, size_t f) { ch.process(q, n, f); });
		double out = burst_rms(d, (size_t)(fs * 14), (size_t)(fs * 20));
		check(out > -24.0 && max_abs(d) <= db_to_lin(-1.f) + 1e-6f, "Preset micrófono con voz a -50 dB: audible y sin saturar", "%.2f dBFS", out);
	}

	printf("\n%s: %d fallo(s)\n", fails ? "RESULTADO FALLIDO" : "RESULTADO CORRECTO", fails);
	return fails ? 1 : 0;
}
