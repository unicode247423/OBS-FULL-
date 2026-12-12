// AI Audio Studio — motor DSP propio (C++17, sin dependencias).
// Copyright (C) 2026 Nathanael Diaz. Parte de AI Viral Clips (GPL-2.0).
//
// Todo el procesamiento es no destructivo: trabaja sobre el flujo en tiempo real y cada efecto se puede
// activar/desactivar sin tocar la fuente original. Formato interno: float planar, -1..1, cualquier frecuencia.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>
#include <string>

namespace aas {

constexpr int kMaxCh = 8;
constexpr int kEqBands = 8;

float db_to_lin(float db);
float lin_to_db(float lin); // -inf protegido: devuelve -150 dB para 0

// ---------------------------------------------------------------- biquad (RBJ Audio EQ Cookbook)
enum class FilterType : uint8_t { Peak, LowShelf, HighShelf, HighPass, LowPass, Notch, BandPass };

struct BiquadCoef {
	double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
	static BiquadCoef design(FilterType t, double fs, double f0, double q, double gain_db);
	// respuesta en magnitud (dB) a la frecuencia f, para pruebas y para dibujar la curva en la interfaz
	double magnitude_db(double f, double fs) const;
};

struct Biquad {
	BiquadCoef c_;
	double z1[kMaxCh] = {}, z2[kMaxCh] = {};
	void reset();
	void process(float *const *ch, int nch, size_t frames);
};

// ---------------------------------------------------------------- ecualizador paramétrico
struct EqBand {
	bool on = false;
	FilterType type = FilterType::Peak;
	float freq = 1000.f, q = 0.707f, gain_db = 0.f;
};

struct ParamEq {
	EqBand band[kEqBands];
	void prepare(double fs);         // recalcula coeficientes (llamar tras cambiar bandas)
	void process(float *const *ch, int nch, size_t frames);
	double response_db(double f) const; // curva total (bandas activas)
	void reset();

private:
	double fs_ = 48000;
	Biquad bq_[kEqBands];
};

// ---------------------------------------------------------------- detector de envolvente
struct Envelope {
	float att = 0, rel = 0, y = 0;
	void set(double fs, float attack_ms, float release_ms);
	inline float run(float x)
	{
		y = x > y ? att * (y - x) + x : rel * (y - x) + x;
		return y;
	}
};

// ---------------------------------------------------------------- compresor (feed-forward, rodilla suave, enlace estéreo)
struct Compressor {
	bool on = false;
	float threshold_db = -18.f, ratio = 3.f, knee_db = 6.f, attack_ms = 10.f, release_ms = 120.f, makeup_db = 0.f;
	void prepare(double fs);
	void process(float *const *ch, int nch, size_t frames);
	float gain_reduction_db() const { return gr_db_; }
	static float static_curve(float in_db, float thr, float ratio, float knee); // salida (dB) para entrada (dB)
	void reset();

private:
	Envelope env_;
	float gr_db_ = 0;
};

// ---------------------------------------------------------------- limitador de picos con anticipación (sin sobrepasar el techo)
struct Limiter {
	bool on = false;
	float ceiling_db = -1.f, release_ms = 60.f, lookahead_ms = 1.5f;
	void prepare(double fs, int nch);
	void process(float *const *ch, int nch, size_t frames);
	float gain_reduction_db() const { return gr_db_; }
	int latency_frames() const { return la_; }
	void reset();

private:
	int la_ = 0, nch_ = 0;
	size_t pos_ = 0;
	std::vector<float> delay_;  // la_ * nch
	std::vector<float> peakq_;  // ventana de máximos para la anticipación
	float rel_ = 0, g_ = 1, gr_db_ = 0;
};

// ---------------------------------------------------------------- puerta de ruido / expansor descendente
struct Gate {
	bool on = false;
	float threshold_db = -45.f, range_db = -60.f; // atenuación máxima
	float ratio = 0.f;                             // 0 = puerta (cierre total hasta range); >1 = expansor
	float attack_ms = 2.f, hold_ms = 80.f, release_ms = 150.f, hysteresis_db = 4.f;
	void prepare(double fs);
	void process(float *const *ch, int nch, size_t frames);
	bool is_open() const { return open_; }
	void reset();

private:
	double fs_ = 48000;
	Envelope det_;
	float ga_ = 0, gr_ = 0, g_ = 1;
	int hold_left_ = 0;
	bool open_ = false;
};

// ---------------------------------------------------------------- nivelador automático de voz (ganancia automática lenta)
// Lleva la voz a un nivel objetivo (RMS) aunque el micrófono llegue muy bajo. Es lento a propósito: no aplasta la
// dinámica (un grito sigue destacando, lo usa la detección de momentos) y en silencio CONGELA la ganancia (no sube el
// ruido de fondo). El limitador posterior evita cualquier saturación.
struct AutoLevel {
	bool on = false;
	float target_db = -18.f;   // RMS objetivo de la voz
	float max_gain_db = 36.f;  // subida máxima (micrófonos que llegan a ~-50 dBFS)
	float min_gain_db = -12.f; // bajada máxima
	float up_db_s = 4.f;       // velocidad de subida (dB/s)
	float down_db_s = 8.f;     // velocidad de bajada (dB/s)
	float floor_db = -62.f;    // por debajo de esto es silencio/ruido: la ganancia se congela
	float speech_spread_db_min = 12.f; // solo se adapta si la señal tiene la dinámica de la voz (no música continua)
	void prepare(double fs);
	void process(float *const *ch, int nch, size_t frames);
	float gain_db() const { return g_db_; }
	void reset();

private:
	double fs_ = 48000, ms_ = 0, coef_ = 0, fast_ = 0, fcoef_ = 0; // lento (400 ms) y rápido (50 ms)
	float g_db_ = 0.f, g_lin_ = 1.f;
	float hi_ = -72.f, lo_ = -72.f, lo_hold_ = 0.f; // envolventes de picos y valles: la voz tiene valles hondos entre sílabas

public:
	float speech_spread_db() const { return hi_ - lo_; } // > 12 dB: se parece a voz; música continua ~5-8 dB
};

// ---------------------------------------------------------------- reducción de ruido (expansor espectral simple por bandas no; supresor por envolvente)
// Nota honesta: es un supresor de ruido de fondo por umbral adaptativo (estima el piso de ruido y atenúa por debajo),
// no un modelo de IA como RNNoise. Para RNNoise OBS ya trae su filtro «Supresión de ruido»; no lo duplicamos.

// ---------------------------------------------------------------- medidores
struct Meter {
	// pico verdadero aproximado (muestra) y RMS en ventana de 300 ms, por canal
	void prepare(double fs, int nch);
	void process(const float *const *ch, int nch, size_t frames);
	float peak_db(int c) const;
	float rms_db(int c) const;
	bool clipped() const { return clip_; }
	void clear_clip() { clip_ = false; }
	void reset();

private:
	int nch_ = 0;
	double fs_ = 48000;
	float peak_[kMaxCh] = {}, peak_decay_ = 0;
	double ms_[kMaxCh] = {}, ms_coef_ = 0;
	bool clip_ = false;
};

// Sonoridad ITU-R BS.1770-4 / EBU R128: momentánea (400 ms), corta (3 s), integrada (con compuertas -70 LUFS y -10 LU)
struct Loudness {
	void prepare(double fs, int nch);
	void process(const float *const *ch, int nch, size_t frames);
	float momentary() const;  // LUFS
	float short_term() const; // LUFS
	float integrated() const; // LUFS
	void reset();

private:
	double fs_ = 48000;
	int nch_ = 0;
	BiquadCoef pre_, rlb_;
	double s1[kMaxCh][2] = {}, s2[kMaxCh][2] = {};
	size_t block_ = 0, sub_ = 0;       // 100 ms
	double acc_ = 0;                   // energía del sub-bloque en curso
	std::vector<double> ring_;         // energías por 100 ms (últimos 30 = 3 s)
	size_t ring_n_ = 0;
	std::vector<double> blocks400_;    // energías de bloques de 400 ms con 75 % de solape (para la integrada)
	double mom_ = 0, st_ = 0;
	bool have_mom_ = false, have_st_ = false;
};

// ---------------------------------------------------------------- cadena de canal (orden fijo de estudio)
// ganancia de entrada -> HPF -> LPF -> nivelador automático -> puerta/expansor -> EQ -> compresor -> balance/volumen -> limitador -> medidores
struct ChannelSettings {
	float input_gain_db = 0.f;
	bool hpf_on = false;
	float hpf_freq = 80.f;
	AutoLevel agc;
	bool lpf_on = false;
	float lpf_freq = 18000.f;
	Gate gate;
	ParamEq eq;
	bool eq_on = false;
	Compressor comp;
	float volume_db = 0.f, balance = 0.f; // -1 izquierda .. 1 derecha (ley de potencia constante)
	bool mute = false;
	Limiter limiter;
	bool bypass = false; // escuchar el original sin ningún efecto
};

class Channel {
public:
	ChannelSettings s;
	void prepare(double fs, int nch); // llamar al cambiar formato o tras modificar s
	void process(float *const *ch, int nch, size_t frames);
	const Meter &meter_in() const { return in_; }
	const Meter &meter_out() const { return out_; }
	const Loudness &loudness() const { return lufs_; }
	void reset_loudness() { lufs_.reset(); }
	void reset();

private:
	double fs_ = 48000;
	int nch_ = 2;
	Biquad hpf_, lpf_;
	Meter in_, out_;
	Loudness lufs_;
	float gl_ = 1, gr_ = 1; // ganancias L/R suavizadas
	bool ready_ = false;
};

// ---------------------------------------------------------------- presets
struct Preset {
	const char *id;
	const char *name; // en español para la interfaz
	void (*apply)(ChannelSettings &);
};
const std::vector<Preset> &presets();
bool apply_preset(const std::string &id, ChannelSettings &s);

} // namespace aas
