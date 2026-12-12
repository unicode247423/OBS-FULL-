/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — motor de producción (v0.1)
// Ejecutable independiente de OBS. Recibe un clip del búfer y produce:
//   - transcripción con marcas de tiempo por palabra (whisper.cpp, local)
//   - selección del mejor momento con puntuación explicable
//   - eliminación de silencios largos
//   - subtítulos animados palabra a palabra (ASS)
//   - versiones 9:16, 1:1 y 16:9, miniatura, título, descripción y hashtags
//   - entrada en la biblioteca (JSON) y galería HTML
//
// Herramientas externas (junto al ejecutable): tools/ffmpeg(.exe), tools/ffprobe(.exe),
// tools/whisper-cli(.exe) y models/ggml-*.bin. Sin modelo, el motor funciona sin subtítulos.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <functional>
#include <thread>
#include <memory>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "json.hpp"
#include "facedetectcnn.h"
#include "naming.hpp"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <bcrypt.h>
#include <urlmon.h>
#endif

namespace fs = std::filesystem;
using json = nlohmann::json;

static const char *ENGINE_VERSION = "0.12.1";

// ---------------------------------------------------------------------------
// Utilidades de texto y rutas
// ---------------------------------------------------------------------------

static std::string path_utf8(const fs::path &p)
{
	auto u = p.u8string();
	return std::string(u.begin(), u.end());
}

static fs::path utf8_path(const std::string &s)
{
	return fs::u8path(s);
}

static std::string lower(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
	return s;
}

static std::string trim(const std::string &s)
{
	size_t a = s.find_first_not_of(" \t\r\n");
	if (a == std::string::npos)
		return "";
	size_t b = s.find_last_not_of(" \t\r\n");
	return s.substr(a, b - a + 1);
}

static std::string now_stamp(const char *fmt)
{
	std::time_t t = std::time(nullptr);
	std::tm tm{};
#ifdef _WIN32
	localtime_s(&tm, &t);
#else
	localtime_r(&t, &tm);
#endif
	char buf[64];
	std::strftime(buf, sizeof(buf), fmt, &tm);
	return buf;
}

static std::ofstream g_log;

static void logln(const std::string &s)
{
	std::string line = "[" + now_stamp("%H:%M:%S") + "] " + s;
	std::cerr << line << "\n";
	if (g_log.is_open())
		g_log << line << "\n" << std::flush;
}

static fs::path exe_dir()
{
#ifdef _WIN32
	wchar_t buf[MAX_PATH * 4];
	DWORD n = GetModuleFileNameW(nullptr, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
	return fs::path(std::wstring(buf, n)).parent_path();
#else
	return fs::canonical("/proc/self/exe").parent_path();
#endif
}

// ---------------------------------------------------------------------------
// Ejecución de procesos externos
// ---------------------------------------------------------------------------

static std::string quote(const std::string &a)
{
	std::string out = "\"";
	for (char c : a) {
		if (c == '"')
			out += "\\\"";
		else
			out += c;
	}
	return out + "\"";
}

// Ejecuta un programa; devuelve el código de salida. La salida estándar y de error
// se guardan en out_file (si no está vacío).
static int run(const fs::path &prog, const std::vector<std::string> &args, const fs::path &cwd = {},
	       const fs::path &out_file = {})
{
	std::string cmd = quote(path_utf8(prog));
	for (auto &a : args)
		cmd += " " + quote(a);
#ifdef _WIN32
	int wlen = MultiByteToWideChar(CP_UTF8, 0, cmd.c_str(), -1, nullptr, 0);
	std::wstring wcmd(wlen, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, cmd.c_str(), -1, wcmd.data(), wlen);

	SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
	HANDLE hout = INVALID_HANDLE_VALUE;
	if (!out_file.empty())
		hout = CreateFileW(out_file.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS,
				   FILE_ATTRIBUTE_NORMAL, nullptr);
	STARTUPINFOW si{};
	si.cb = sizeof(si);
	if (hout != INVALID_HANDLE_VALUE) {
		si.dwFlags = STARTF_USESTDHANDLES;
		si.hStdOutput = hout;
		si.hStdError = hout;
		si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
	}
	PROCESS_INFORMATION pi{};
	std::wstring wcwd = cwd.empty() ? L"" : cwd.wstring();
	BOOL ok = CreateProcessW(nullptr, wcmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
				 cwd.empty() ? nullptr : wcwd.c_str(), &si, &pi);
	if (hout != INVALID_HANDLE_VALUE)
		CloseHandle(hout);
	if (!ok) {
		logln("No se pudo ejecutar: " + cmd);
		return -1;
	}
	WaitForSingleObject(pi.hProcess, INFINITE);
	DWORD code = 1;
	GetExitCodeProcess(pi.hProcess, &code);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return (int)code;
#else
	std::string full = cmd;
	if (!cwd.empty())
		full = "cd " + quote(path_utf8(cwd)) + " && " + full;
	if (!out_file.empty())
		full += " > " + quote(path_utf8(out_file)) + " 2>&1";
	int rc = std::system(full.c_str());
	return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
#endif
}

static std::string read_file(const fs::path &p)
{
	std::ifstream f(p, std::ios::binary);
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

// ---------------------------------------------------------------------------
// Configuración
// ---------------------------------------------------------------------------

struct Options {
	fs::path input;
	fs::path outdir;
	std::vector<std::string> formats{"9x16"};
	std::string category = "gaming";
	std::string lang = "auto";
	std::string trigger = "manual";
	fs::path transcript_override; // pruebas: JSON de whisper ya generado
	bool keep_temp = false;
	std::string model_size = "base";
};

struct CategoryProfile {
	double min_len, target_len, max_len;
	double pre_ratio;     // fracción del clip antes del pico
	double w_energy, w_speech, w_excite, w_density;
	std::vector<std::string> hashtags;
};

static CategoryProfile profile_for(const std::string &cat)
{
	if (cat == "podcast" || cat == "interview")
		return {20, 45, 60, 0.55, 0.25, 0.35, 0.25, 0.15, {"#podcast", "#entrevista", "#clips"}};
	if (cat == "education" || cat == "business")
		return {20, 40, 60, 0.45, 0.15, 0.45, 0.20, 0.20, {"#aprende", "#tips", "#educacion"}};
	if (cat == "reaction")
		return {12, 25, 45, 0.45, 0.40, 0.20, 0.30, 0.10, {"#reaccion", "#reaction", "#viral"}};
	if (cat == "sports" || cat == "events")
		return {10, 25, 45, 0.6, 0.50, 0.15, 0.25, 0.10, {"#deportes", "#highlights", "#viral"}};
	return {12, 30, 50, 0.65, 0.45, 0.20, 0.25, 0.10, {"#gaming", "#gamer", "#clips"}}; // gaming
}

// ---------------------------------------------------------------------------
// Audio y transcripción
// ---------------------------------------------------------------------------

struct Word {
	double start, end; // segundos
	std::string text;
};

static std::vector<float> read_wav_s16_mono(const fs::path &p, int &rate)
{
	std::vector<float> out;
	std::ifstream f(p, std::ios::binary);
	if (!f)
		return out;
	char hdr[12];
	f.read(hdr, 12);
	rate = 16000;
	while (f) {
		char id[4];
		uint32_t size = 0;
		f.read(id, 4);
		f.read(reinterpret_cast<char *>(&size), 4);
		if (!f)
			break;
		if (std::string(id, 4) == "fmt ") {
			std::vector<char> fmt(size);
			f.read(fmt.data(), size);
			rate = *reinterpret_cast<uint32_t *>(&fmt[4]);
		} else if (std::string(id, 4) == "data") {
			std::vector<int16_t> s(size / 2);
			f.read(reinterpret_cast<char *>(s.data()), size);
			out.resize(s.size());
			for (size_t i = 0; i < s.size(); i++)
				out[i] = s[i] / 32768.0f;
			break;
		} else {
			f.seekg(size, std::ios::cur);
		}
	}
	return out;
}

// Energía en dBFS por ventana de 100 ms
static std::vector<double> energy_frames(const std::vector<float> &pcm, int rate, double frame_s = 0.1)
{
	size_t n = (size_t)(rate * frame_s);
	std::vector<double> e;
	for (size_t i = 0; i + n <= pcm.size(); i += n) {
		double sum = 0;
		for (size_t j = 0; j < n; j++)
			sum += (double)pcm[i + j] * pcm[i + j];
		double rms = std::sqrt(sum / n);
		e.push_back(rms > 1e-9 ? 20 * std::log10(rms) : -90.0);
	}
	return e;
}

static double percentile(std::vector<double> v, double p)
{
	if (v.empty())
		return -90;
	std::sort(v.begin(), v.end());
	size_t k = (size_t)std::clamp(p * (v.size() - 1), 0.0, (double)(v.size() - 1));
	return v[k];
}

static std::vector<Word> parse_whisper_json(const fs::path &p)
{
	std::vector<Word> words;
	json j;
	try {
		j = json::parse(read_file(p));
	} catch (...) {
		logln("Transcripción ilegible: " + path_utf8(p));
		return words;
	}
	if (!j.contains("transcription"))
		return words;
	for (auto &seg : j["transcription"]) {
		std::string t = trim(seg.value("text", ""));
		if (t.empty() || t[0] == '[' || t[0] == '(')
			continue; // [Música], (risas) generados por el modelo
		double a = seg["offsets"].value("from", 0) / 1000.0;
		double b = seg["offsets"].value("to", 0) / 1000.0;
		// whisper -ml 1 puede partir una palabra en varios tokens: unir los que no empiezan con espacio
		std::string raw = seg.value("text", "");
		bool new_word = words.empty() || (!raw.empty() && raw[0] == ' ');
		if (!new_word) {
			words.back().text += t;
			words.back().end = b;
		} else {
			words.push_back({a, b, t});
		}
	}
	return words;
}

// ---------------------------------------------------------------------------
// Selección del momento
// ---------------------------------------------------------------------------

static const std::vector<std::string> EXCITE = {
	"no puede ser", "qué", "que fue eso", "increíble", "increible", "wow", "guau", "dios", "vamos", "brutal",
	"locura", "jaja", "jajaja", "noo", "sí", "siii", "omg", "oh my god", "what", "no way", "let's go",
	"lets go", "insane", "crazy", "holy", "bro", "wtf", "gg", "clutch", "eso", "mira", "imposible", "épico",
	"epico", "nooo", "ayuda", "corre", "vamo", "uff", "madre mía", "madre mia"};

struct Moment {
	double start = 0, end = 0, peak = 0;
	double score = 0;
	json reasons = json::array();
};

static double excite_at(const std::vector<Word> &words, double a, double b)
{
	int hits = 0;
	for (auto &w : words) {
		if (w.start < a || w.end > b)
			continue;
		std::string t = lower(w.text);
		for (auto &k : EXCITE)
			if (t.find(k) != std::string::npos) {
				hits++;
				break;
			}
		if (t.find('!') != std::string::npos || t.find('?') != std::string::npos)
			hits++;
	}
	return hits;
}

static Moment select_moment(const std::vector<double> &e, const std::vector<Word> &words, double duration,
			    const CategoryProfile &pr, const std::string &trigger)
{
	Moment m;
	const double fs_ = 0.1;
	size_t n = e.size();
	double floor_db = percentile(e, 0.2), loud_db = percentile(e, 0.95);
	double span = std::max(6.0, loud_db - floor_db);

	// energía suavizada (1 s)
	std::vector<double> sm(n, -90);
	for (size_t i = 0; i < n; i++) {
		double s = 0;
		int c = 0;
		for (size_t j = (i >= 5 ? i - 5 : 0); j < std::min(n, i + 5); j++, c++)
			s += e[j];
		sm[i] = c ? s / c : -90;
	}

	// candidatos: picos locales; en disparo automático se favorece la zona final (donde ocurrió el disparo)
	double best = -1e9;
	size_t best_i = n ? n - 1 : 0;
	for (size_t i = 0; i < n; i++) {
		double t = i * fs_;
		double energy = (sm[i] - floor_db) / span;
		double ex = excite_at(words, t - 3, t + 3);
		double bias = 0;
		if (trigger == "auto" || trigger == "hotkey" || trigger == "manual" || trigger == "panel" || trigger == "gesto") {
			// el momento suele estar en los últimos ~25 s del búfer
			double from_end = duration - t;
			bias = from_end < 25 ? 0.15 : (from_end < 45 ? 0.05 : 0);
		}
		double s = energy + 0.15 * std::min(ex, 4.0) + bias;
		if (s > best) {
			best = s;
			best_i = i;
		}
	}
	m.peak = best_i * fs_;

	double len = std::min(pr.target_len, duration);
	double start = std::max(0.0, m.peak - len * pr.pre_ratio);
	double end = std::min(duration, start + len);
	start = std::max(0.0, end - len);

	// ajustar a límites de palabra / silencio (±1.5 s)
	auto quiet = [&](double t) {
		size_t i = (size_t)std::clamp(t / fs_, 0.0, (double)(n ? n - 1 : 0));
		return n && e[i] < floor_db + 0.25 * span;
	};
	auto in_word = [&](double t) {
		for (auto &w : words)
			if (t > w.start + 0.02 && t < w.end - 0.02)
				return true;
		return false;
	};
	auto snap = [&](double t, int dir) {
		for (double d = 0; d <= 1.5; d += 0.1) {
			double c = t + dir * d;
			if (c < 0 || c > duration)
				break;
			if (!in_word(c) && (words.empty() ? quiet(c) : true))
				return c;
		}
		return t;
	};
	start = snap(start, -1);
	end = snap(end, +1);
	if (end - start < pr.min_len && duration >= pr.min_len) {
		end = std::min(duration, start + pr.min_len);
		start = std::max(0.0, end - pr.min_len);
	}
	m.start = start;
	m.end = std::min(end, start + pr.max_len);

	// puntuación explicable
	double peak_energy = std::clamp((sm[best_i] - floor_db) / span, 0.0, 1.0);
	double speech = 0, wcount = 0;
	for (auto &w : words)
		if (w.start >= m.start && w.end <= m.end) {
			speech += w.end - w.start;
			wcount++;
		}
	double mlen = std::max(1.0, m.end - m.start);
	double speech_ratio = std::clamp(speech / mlen, 0.0, 1.0);
	double excite = std::clamp(excite_at(words, m.start, m.end) / 5.0, 0.0, 1.0);
	double density = std::clamp((wcount / mlen) / 3.0, 0.0, 1.0); // ~3 palabras/s = ritmo alto
	double score = pr.w_energy * peak_energy + pr.w_speech * speech_ratio + pr.w_excite * excite +
		       pr.w_density * density;
	m.score = std::round(score * 100);

	auto reason = [&](const char *key, double v, double w, const std::string &txt) {
		m.reasons.push_back({{"factor", key}, {"valor", std::round(v * 100)}, {"peso", w}, {"explicacion", txt}});
	};
	reason("energia", peak_energy, pr.w_energy,
	       peak_energy > 0.7 ? "Pico de audio claro frente al resto del clip"
				 : (peak_energy > 0.4 ? "Subida de audio moderada" : "Sin un pico de audio destacado"));
	reason("voz", speech_ratio, pr.w_speech,
	       words.empty() ? "Sin transcripción (falta el modelo de voz)"
			     : (speech_ratio > 0.5 ? "Hay voz durante la mayor parte del clip" : "Poca voz en el clip"));
	reason("emocion", excite, pr.w_excite,
	       excite > 0.4 ? "Expresiones de sorpresa o emoción detectadas"
			    : "Pocas expresiones de emoción en la transcripción");
	reason("ritmo", density, pr.w_density, density > 0.5 ? "Ritmo de habla alto" : "Ritmo de habla tranquilo");
	return m;
}

// Segmentos que se conservan tras quitar silencios largos (sin voz y con energía baja)
static std::vector<std::pair<double, double>> keep_segments(const std::vector<double> &e,
							    const std::vector<Word> &words, double a, double b)
{
	const double fs_ = 0.1, min_gap = 1.2, pad = 0.25;
	// Silencio real: por debajo de -48 dBFS (o muy cerca del suelo si este es aún más bajo).
	// El sonido de fondo de un juego o una sala NO se considera silencio.
	double floor_db = percentile(e, 0.2);
	double thr = std::min(-48.0, floor_db + 3.0);
	std::vector<std::pair<double, double>> gaps;
	double gs = -1;
	for (double t = a; t < b; t += fs_) {
		size_t i = (size_t)(t / fs_);
		bool silent = i < e.size() && e[i] < thr;
		for (auto &w : words)
			if (t >= w.start && t <= w.end) {
				silent = false;
				break;
			}
		if (silent && gs < 0)
			gs = t;
		if ((!silent || t + fs_ >= b) && gs >= 0) {
			double ge = silent ? b : t;
			if (ge - gs >= min_gap) {
				// silencio al principio o al final: se recorta dejando un margen corto
				double ga = gs <= a + 0.15 ? a : gs + pad;
				double gb = ge >= b - 0.15 ? b : ge - pad;
				gaps.push_back({ga, gb});
			}
			gs = -1;
		}
	}
	std::vector<std::pair<double, double>> keep;
	double cur = a;
	for (auto &g : gaps) {
		if (g.first - cur > 0.05)
			keep.push_back({cur, g.first});
		cur = g.second;
	}
	if (b - cur > 0.05)
		keep.push_back({cur, b});
	if (keep.empty())
		keep.push_back({a, b});
	return keep;
}

// Convierte un tiempo del clip original al tiempo del clip editado.
// td = duración de las transiciones entre segmentos (se solapan td segundos).
static double map_time(double t, const std::vector<std::pair<double, double>> &keep, bool &inside, double td = 0)
{
	double acc = 0;
	for (size_t i = 0; i < keep.size(); i++) {
		auto &k = keep[i];
		if (t >= k.first && t <= k.second) {
			inside = true;
			return acc + (t - k.first);
		}
		acc += k.second - k.first - (i + 1 < keep.size() ? td : 0);
	}
	inside = false;
	return acc;
}

// ---------------------------------------------------------------------------
// Subtítulos ASS (palabra activa resaltada)
// ---------------------------------------------------------------------------

static std::string ass_time(double t)
{
	if (t < 0)
		t = 0;
	int cs = (int)std::round(t * 100);
	int h = cs / 360000, m = (cs / 6000) % 60, s = (cs / 100) % 60, c = cs % 100;
	char buf[32];
	std::snprintf(buf, sizeof(buf), "%d:%02d:%02d.%02d", h, m, s, c);
	return buf;
}

static std::string ass_escape(std::string s)
{
	std::string out;
	for (char c : s) {
		if (c == '{' || c == '}')
			continue;
		out += c;
	}
	return out;
}

// Ajustes de edición automática (se guardan en meta.json → "edit" y el panel los cambia)
struct EditOpts {
	std::string layout = "auto"; // auto | blur | face | split | center
	bool zoom = true;            // zoom de impacto en los picos + empuje lento
	bool shake = true;           // sacudida de cámara en el pico principal
	bool transitions = true;     // transiciones entre cortes
	bool sfx = true;             // efectos de sonido (whoosh, impacto)
	bool hook = true;            // texto gancho los primeros segundos
	bool captions = true;        // subtítulos palabra a palabra
	std::string caption_style = "viral"; // viral | hormozi | beast | neon | minimal | impacto | caja (+ antiguos)
	std::string transition_style = "dinamico"; // dinamico | suave | gaming
	bool progress_bar = false;   // barra de progreso abajo (retención)
	bool voice_enhance = true;   // filtro paso alto + reducción de ruido + compresor
	bool enhance_video = true;   // nitidez adaptativa y reducción de ruido en cámaras ampliadas
	bool intro_punch = true;     // entrada con golpe de zoom
	bool trim_silence = true;
	bool loudnorm = true;        // volumen estándar para redes (-14 LUFS)
	double start = -1, end = -1; // recorte manual (tiempo del clip original)
	std::string hook_text;       // vacío = título automático
	double gain_db = 0;          // volumen final (+/- dB) tras normalizar
	double crop_x = 0.5, crop_y = 0.5, crop_zoom = 1.0; // encuadre manual (layout «manual»)
	json caption_lines = json::array(); // subtítulos editados: [{start, end, text}] en tiempo del clip original

	json to_json() const
	{
		return {{"layout", layout},       {"zoom", zoom},         {"shake", shake},
			{"transitions", transitions}, {"sfx", sfx},         {"hook", hook},
			{"captions", captions},   {"caption_style", caption_style}, {"trim_silence", trim_silence},
			{"loudnorm", loudnorm},   {"start", start},       {"end", end},
			{"hook_text", hook_text},  {"transition_style", transition_style}, {"progress_bar", progress_bar},
			{"voice_enhance", voice_enhance}, {"enhance_video", enhance_video}, {"intro_punch", intro_punch},
			{"gain_db", gain_db}, {"crop_x", crop_x}, {"crop_y", crop_y}, {"crop_zoom", crop_zoom}, {"caption_lines", caption_lines}};
	}
	void from_json(const json &j)
	{
		if (!j.is_object())
			return;
		layout = j.value("layout", layout);
		zoom = j.value("zoom", zoom);
		shake = j.value("shake", shake);
		transitions = j.value("transitions", transitions);
		sfx = j.value("sfx", sfx);
		hook = j.value("hook", hook);
		captions = j.value("captions", captions);
		caption_style = j.value("caption_style", caption_style);
		trim_silence = j.value("trim_silence", trim_silence);
		loudnorm = j.value("loudnorm", loudnorm);
		start = j.value("start", start);
		end = j.value("end", end);
		hook_text = j.value("hook_text", hook_text);
		transition_style = j.value("transition_style", transition_style);
		progress_bar = j.value("progress_bar", progress_bar);
		voice_enhance = j.value("voice_enhance", voice_enhance);
		enhance_video = j.value("enhance_video", enhance_video);
		intro_punch = j.value("intro_punch", intro_punch);
		gain_db = std::clamp(j.value("gain_db", gain_db), -20.0, 12.0);
		crop_x = std::clamp(j.value("crop_x", crop_x), 0.0, 1.0);
		crop_y = std::clamp(j.value("crop_y", crop_y), 0.0, 1.0);
		crop_zoom = std::clamp(j.value("crop_zoom", crop_zoom), 1.0, 4.0);
		if (j.contains("caption_lines") && j["caption_lines"].is_array())
			caption_lines = j["caption_lines"];
	}
};

// subtítulos editados → palabras con tiempos repartidos dentro de cada línea
static std::vector<Word> words_from_captions(const json &caps)
{
	std::vector<Word> out;
	for (auto &c : caps) {
		if (!c.is_object())
			continue;
		double a = c.value("start", 0.0), b = c.value("end", 0.0);
		std::istringstream is(c.value("text", ""));
		std::vector<std::string> toks;
		std::string t;
		while (is >> t)
			toks.push_back(t);
		if (toks.empty() || b <= a)
			continue;
		double step = (b - a) / toks.size();
		for (size_t i = 0; i < toks.size(); i++)
			out.push_back({a + i * step, a + (i + 1) * step, toks[i]});
	}
	return out;
}
static bool g_preview = false; // vista previa rápida: 540 px de ancho, codificador rápido, sin exportar

// Estilos de subtítulos (fuentes incluidas con licencia libre para uso comercial: OFL / Apache 2.0)
struct CapStyle {
	const char *font;
	double size;          // relativo a la altura
	const char *primary;  // color base (ASS BGR)
	const char *hi;       // palabra activa
	const char *outline;
	int border_style;     // 1 contorno, 3 caja
	double outline_w;     // relativo al tamaño de letra
	int shadow;
	int blur;             // brillo / suavizado del contorno
	int max_words;
	int max_chars;
	bool upper;
	int pop;              // % de escala de la palabra activa
	const char *hi_box;   // caja detrás de la palabra activa (vacío = no)
};

static CapStyle cap_style(const std::string &n)
{
	// font, size, primary, hi, outline, bstyle, outline_w, shadow, blur, words, chars, upper, pop, hi_box
	if (n == "hormozi" || n == "verde")
		return {"Montserrat Black", 0.050, "&H00FFFFFF", "&H0040FF5C", "&H00000000", 1, 0.11, 0, 0, 3, 18, true, 115, ""};
	if (n == "beast")
		return {"Luckiest Guy", 0.058, "&H00FFFFFF", "&H0000D7FF", "&H00000000", 1, 0.13, 3, 0, 2, 14, true, 125, ""};
	if (n == "neon")
		return {"Bebas Neue", 0.066, "&H00FFFFFF", "&H00FFF200", "&H00FF8A00", 1, 0.07, 0, 6, 3, 20, true, 112, ""};
	if (n == "minimal")
		return {"Poppins ExtraBold", 0.040, "&H00FFFFFF", "&H00FFFFFF", "&H00101010", 1, 0.0, 4, 2, 4, 26, false, 104, ""};
	if (n == "impacto")
		return {"Anton", 0.075, "&H00FFFFFF", "&H000AD5FF", "&H00000000", 1, 0.10, 2, 0, 2, 12, true, 120, ""};
	if (n == "caja")
		return {"Montserrat ExtraBold", 0.044, "&H00FFFFFF", "&H00000000", "&H00000000", 1, 0.0, 0, 0, 3, 20, true, 108, "&H0000D7FF"};
	// viral (por defecto) y "amarillo"
	return {"Montserrat Black", 0.050, "&H00FFFFFF", "&H0000E1FF", "&H00000000", 1, 0.12, 2, 0, 3, 18, true, 118, ""};
}

// Mayúsculas con soporte para letras latinas en UTF-8 (á é í ó ú ñ ü ç ...)
static std::string upper_ascii(std::string t)
{
	for (size_t i = 0; i < t.size(); i++) {
		unsigned char c = (unsigned char)t[i];
		if (c == 0xC3 && i + 1 < t.size()) {
			unsigned char d = (unsigned char)t[i + 1];
			if (d >= 0xA0 && d <= 0xBE && d != 0xB7)
				t[i + 1] = (char)(d - 0x20);
			i++;
		} else if (c < 0x80)
			t[i] = (char)std::toupper(c);
	}
	return t;
}

// Escribe subtítulos y texto gancho. Devuelve true si escribió algo.
static bool write_ass(const fs::path &file, const std::vector<Word> &words,
		      const std::vector<std::pair<double, double>> &keep, int w, int h, const EditOpts &ed,
		      const std::string &hook, const std::string &layout, double td)
{
	std::vector<Word> mapped;
	if (ed.captions)
		for (auto &wd : words) {
			bool in1 = false, in2 = false;
			double a = map_time(wd.start, keep, in1, td), b = map_time(wd.end, keep, in2, td);
			if (!in1 && !in2)
				continue;
			mapped.push_back({a, std::max(b, a + 0.08), wd.text});
		}
	bool want_hook = ed.hook && !hook.empty();
	if (mapped.empty() && !want_hook)
		return false;

	CapStyle cs = cap_style(ed.caption_style);
	bool vertical = w < h;
	double ref = vertical ? h : h * 1.25;
	int font = (int)(ref * cs.size * (vertical ? 1.0 : 0.85));
	int align = 2, marginv = (int)(h * (vertical ? 0.22 : 0.08));
	if (layout == "split") { // justo debajo de la cámara
		align = 8;
		marginv = h / 3 + (int)(h * 0.02);
	}
	int outline = (int)std::lround(font * cs.outline_w);
	int hook_font = (int)(h * (vertical ? 0.040 : 0.052));
	int hook_mv = layout == "split" ? h / 3 + (int)(h * 0.10) : (int)(h * (vertical ? 0.10 : 0.06));
	if (layout == "circle" && vertical)
		hook_mv = (int)(h * 0.07 + w * 0.46 + h * 0.03);

	std::ofstream f(file, std::ios::binary);
	f << "[Script Info]\nScriptType: v4.00+\nPlayResX: " << w << "\nPlayResY: " << h
	  << "\nWrapStyle: 0\nScaledBorderAndShadow: yes\nYCbCr Matrix: TV.709\n\n[V4+ Styles]\n"
	  << "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, "
	     "Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, "
	     "MarginL, MarginR, MarginV, Encoding\n"
	  << "Style: Clip," << cs.font << "," << font << "," << cs.primary << ",&H0000E1FF," << cs.outline
	  << ",&H96000000,0,0,0,0,100,100," << (cs.upper ? 1 : 0) << ",0," << cs.border_style << "," << outline << ","
	  << cs.shadow << "," << align << ",70,70," << marginv << ",1\n"
	  << "Style: Hook,Montserrat Black," << hook_font
	  << ",&H00FFFFFF,&H0000E1FF,&H00141414,&H00000000,0,0,0,0,100,100,1,0,3," << std::max(10, hook_font / 3)
	  << ",0,8,80,80," << hook_mv << ",1\n\n[Events]\n"
	  << "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n";

	if (want_hook)
		f << "Dialogue: 2,0:00:00.00," << ass_time(3.2)
		  << ",Hook,,0,0,0,,{\\fad(120,250)\\fscx70\\fscy70\\t(0,160,\\fscx108\\fscy108)\\t(160,300,\\fscx100\\fscy100)}"
		  << ass_escape(upper_ascii(hook)) << "\n";

	std::string blur = cs.blur ? "\\blur" + std::to_string(cs.blur) : "";
	size_t i = 0;
	while (i < mapped.size()) {
		size_t j = i;
		size_t chars = 0;
		while (j < mapped.size() && (int)(j - i) < cs.max_words && (int)(chars + mapped[j].text.size()) <= cs.max_chars) {
			chars += mapped[j].text.size() + 1;
			j++;
			if (j < mapped.size() && mapped[j].start - mapped[j - 1].end > 0.6)
				break;
		}
		if (j == i)
			j = i + 1;
		for (size_t k = i; k < j; k++) {
			double a = mapped[k].start;
			double b = (k + 1 < j) ? mapped[k + 1].start : mapped[k].end + 0.15;
			// entrada del grupo: aparece con un pequeño rebote
			std::string line = "{" + blur + (k == i ? "\\fscx85\\fscy85\\t(0,80,\\fscx104\\fscy104)\\t(80,140,\\fscx100\\fscy100)" : "") + "}";
			for (size_t q = i; q < j; q++) {
				std::string t = ass_escape(mapped[q].text);
				if (cs.upper)
					t = upper_ascii(t);
				if (q == k) {
					std::string pop = std::to_string(cs.pop);
					if (*cs.hi_box) // palabra activa en una caja de color (estilo "caja")
						line += "{\\bord" + std::to_string(std::max(6, font / 7)) + "\\3c" + std::string(cs.hi_box) +
							"&\\c" + cs.hi + "&\\fscx" + pop + "\\fscy" + pop + "}" + t + "{\\bord" +
							std::to_string(outline) + "\\3c" + cs.outline + "&\\c" + cs.primary +
							"&\\fscx100\\fscy100}";
					else
						line += "{\\c" + std::string(cs.hi) + "&\\fscx" + pop + "\\fscy" + pop + "}" + t + "{\\c" +
							cs.primary + "&\\fscx100\\fscy100}";
				} else
					line += t;
				if (q + 1 < j)
					line += " ";
			}
			f << "Dialogue: 0," << ass_time(a) << "," << ass_time(b) << ",Clip,,0,0,0,," << line << "\n";
		}
		i = j;
	}
	return true;
}


// ---------------------------------------------------------------------------
// Descarga del modelo de voz (solo la primera vez, en el equipo del usuario)
// ---------------------------------------------------------------------------

struct ModelInfo {
	const char *name, *file, *sha1;
	uint64_t min_bytes;
};
static const ModelInfo MODELS[] = {
	{"tiny", "ggml-tiny.bin", "bd577a113a864445d4c299885e0cb97d4ba92b5f", 70000000ULL},
	{"base", "ggml-base.bin", "465707469ff3a37a2b9b8d8f89f2f99de7299dac", 140000000ULL},
	{"small", "ggml-small.bin", "55356645c2b361a969dfd0ef2c5a50d530afd8d5", 460000000ULL},
	{"large-v3-turbo", "ggml-large-v3-turbo.bin", "4af2b29d7ec73d781377bfd1758ca957a807e941", 1500000000ULL},
};

static std::string sha1_file(const fs::path &p)
{
#ifdef _WIN32
	BCRYPT_ALG_HANDLE alg = nullptr;
	BCRYPT_HASH_HANDLE h = nullptr;
	if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA1_ALGORITHM, nullptr, 0) != 0)
		return "";
	BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0);
	std::ifstream f(p, std::ios::binary);
	std::vector<char> buf(1 << 20);
	while (f) {
		f.read(buf.data(), buf.size());
		if (f.gcount() > 0)
			BCryptHashData(h, (PUCHAR)buf.data(), (ULONG)f.gcount(), 0);
	}
	unsigned char out[20];
	BCryptFinishHash(h, out, 20, 0);
	BCryptDestroyHash(h);
	BCryptCloseAlgorithmProvider(alg, 0);
	std::ostringstream ss;
	for (unsigned char c : out)
		ss << std::hex << std::setw(2) << std::setfill('0') << (int)c;
	return ss.str();
#else
	(void)p;
	return "";
#endif
}

static int download_model(const std::string &name)
{
	const ModelInfo *mi = nullptr;
	for (auto &m : MODELS)
		if (name == m.name)
			mi = &m;
	if (!mi) {
		std::cerr << "Modelo desconocido: " << name << " (tiny, base, small, large-v3-turbo)\n";
		return 2;
	}
	fs::path dir = exe_dir() / "models";
	fs::create_directories(dir);
	fs::path dst = dir / mi->file, part = dir / (std::string(mi->file) + ".part");
	std::string url = std::string("https://huggingface.co/ggerganov/whisper.cpp/resolve/main/") + mi->file;
	logln("Descargando modelo de voz " + std::string(mi->name) + " desde " + url);
#ifdef _WIN32
	std::wstring wurl(url.begin(), url.end());
	HRESULT hr = URLDownloadToFileW(nullptr, wurl.c_str(), part.wstring().c_str(), 0, nullptr);
	if (FAILED(hr)) {
		logln("La descarga falló (HRESULT " + std::to_string((long)hr) + ")");
		return 3;
	}
#else
	if (run("curl", {"-L", "-o", path_utf8(part), url}) != 0)
		return 3;
#endif
	std::error_code ec;
	uint64_t size = fs::file_size(part, ec);
	std::string sha = sha1_file(part);
	if (size < mi->min_bytes || (!sha.empty() && sha != mi->sha1)) {
		logln("Modelo descargado no válido (tamaño " + std::to_string(size) + ", sha1 " + sha + ")");
		fs::remove(part, ec);
		return 4;
	}
	fs::rename(part, dst, ec);
	logln("Modelo listo: " + path_utf8(dst) + (sha.empty() ? "" : " (SHA-1 verificado)"));
	return 0;
}

// ---------------------------------------------------------------------------
// Render con FFmpeg
// ---------------------------------------------------------------------------

struct Tools {
	fs::path ffmpeg, ffprobe, whisper, model;
};

static Tools find_tools()
{
	fs::path base = exe_dir();
#ifdef _WIN32
	const char *ext = ".exe";
#else
	const char *ext = "";
#endif
	Tools t;
	auto pick = [&](const std::string &name) {
		for (auto p : {base / "tools" / (name + ext), base / (name + ext)})
			if (fs::exists(p))
				return p;
		return fs::path(name + ext); // en el PATH
	};
	t.ffmpeg = pick("ffmpeg");
	t.ffprobe = pick("ffprobe");
	t.whisper = pick("whisper-cli");
	if (fs::exists(base / "models")) {
		// preferencia: el modelo más grande disponible
		std::vector<fs::path> models;
		for (auto &e : fs::directory_iterator(base / "models"))
			if (e.path().extension() == ".bin")
				models.push_back(e.path());
		std::sort(models.begin(), models.end(),
			  [](const fs::path &a, const fs::path &b) { return fs::file_size(a) > fs::file_size(b); });
		if (!models.empty())
			t.model = models.front();
	}
	return t;
}

static double probe_duration(const Tools &t, const fs::path &in, const fs::path &tmp, int &w, int &h)
{
	fs::path out = tmp / "probe.json";
	run(t.ffprobe,
	    {"-v", "error", "-print_format", "json", "-show_format", "-show_streams", path_utf8(in)}, {}, out);
	w = 1920;
	h = 1080;
	try {
		json j = json::parse(read_file(out));
		for (auto &s : j["streams"])
			if (s.value("codec_type", "") == "video") {
				w = s.value("width", 1920);
				h = s.value("height", 1080);
			}
		return std::stod(j["format"].value("duration", "0"));
	} catch (...) {
		return 0;
	}
}

// ---------------------------------------------------------------------------
// Seguimiento de rostro (libfacedetection, BSD-3, CPU) y decisión de encuadre
// ---------------------------------------------------------------------------

struct FaceSample {
	double t = 0;            // tiempo del clip original
	bool found = false;
	double cx = 0, cy = 0;   // centro normalizado 0..1
	double fw = 0, fh = 0;   // tamaño normalizado
};

struct FaceTrack {
	std::string layout = "blur"; // blur | face | split
	std::vector<FaceSample> samples;
	double cam_x = 0, cam_y = 0, cam_w = 0, cam_h = 0; // caja de la webcam (normalizada) para split
	double face_cx = 0.5, face_cy = 0.5, face_w = 0;    // rostro mediano (normalizado) para la cámara redonda
	double ov_x = 0, ov_y = 0, ov_w = 0, ov_h = 0;       // rectángulo real de la webcam superpuesta (bordes)
	double found_ratio = 0;
	std::string reason;
};

static double median_of(std::vector<double> v)
{
	if (v.empty())
		return 0;
	std::sort(v.begin(), v.end());
	return v[v.size() / 2];
}

static FaceTrack analyze_faces(const fs::path &ffmpeg, const fs::path &in, double a, double b, int sw, int sh,
			       const fs::path &work)
{
	FaceTrack tr;
#if defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
	if (!__builtin_cpu_supports("avx2")) {
		tr.reason = "CPU sin AVX2: seguimiento de rostro desactivado";
		return tr;
	}
#endif
	const int AW = 640;
	int ah = (int)std::lround(AW * (double)sh / std::max(1, sw) / 2.0) * 2;
	const double FPS = 3.0;
	fs::path raw = work / "faces.raw";
	std::ostringstream ss, dd, vf;
	ss << std::fixed << std::setprecision(3) << a;
	dd << std::fixed << std::setprecision(3) << (b - a);
	vf << "fps=" << FPS << ",scale=" << AW << ":" << ah;
	if (run(ffmpeg, {"-y", "-hide_banner", "-loglevel", "error", "-ss", ss.str(), "-t", dd.str(), "-i", path_utf8(in),
			 "-an", "-vf", vf.str(), "-pix_fmt", "bgr24", "-f", "rawvideo", path_utf8(raw)},
		{}, work / "ffmpeg_faces.log") != 0) {
		tr.reason = "no se pudieron extraer fotogramas";
		return tr;
	}
	std::string data = read_file(raw);
	std::error_code ec;
	fs::remove(raw, ec);
	size_t fsz = (size_t)AW * ah * 3;
	size_t nframes = fsz ? data.size() / fsz : 0;
	std::vector<unsigned char> buf(FACEDETECTION_RESULT_BUFFER_SIZE);
	std::vector<double> ws, cxs, cys;
	for (size_t i = 0; i < nframes; i++) {
		FaceSample fsmp;
		fsmp.t = a + i / FPS;
		int *res = facedetect_cnn(buf.data(), (unsigned char *)data.data() + i * fsz, AW, ah, AW * 3);
		int n = res ? *res : 0;
		double best = 0;
		for (int k = 0; k < n; k++) {
			short *p = ((short *)(res + 1)) + FACEDETECTION_RESULT_STRIDE_SHORTS * k;
			int conf = p[0], x = p[1], y = p[2], w = p[3], h = p[4];
			if (conf < 70 || w < 8)
				continue;
			double score = (double)w * h * conf;
			if (score > best) {
				best = score;
				fsmp.found = true;
				fsmp.cx = (x + w / 2.0) / AW;
				fsmp.cy = (y + h / 2.0) / ah;
				fsmp.fw = (double)w / AW;
				fsmp.fh = (double)h / ah;
			}
		}
		if (fsmp.found) {
			ws.push_back(fsmp.fw);
			cxs.push_back(fsmp.cx);
			cys.push_back(fsmp.cy);
		}
		tr.samples.push_back(fsmp);
	}
	if (tr.samples.empty()) {
		tr.reason = "sin fotogramas";
		return tr;
	}
	tr.found_ratio = (double)ws.size() / tr.samples.size();
	if (tr.found_ratio < 0.35) {
		tr.layout = "blur";
		tr.reason = "no hay un rostro estable";
		return tr;
	}
	double mw = median_of(ws), mcx = median_of(cxs), mcy = median_of(cys);
	tr.face_cx = mcx;
	tr.face_cy = mcy;
	tr.face_w = mw;
	double dev = 0;
	for (double c : cxs)
		dev += std::fabs(c - mcx);
	dev /= cxs.size();
	if (mw < 0.13 && dev < 0.04) {
		// rostro pequeño y quieto: webcam superpuesta sobre el juego → pantalla dividida
		tr.layout = "split";
		double faceh = median_of([&] {
			std::vector<double> v;
			for (auto &s : tr.samples)
				if (s.found)
					v.push_back(s.fh);
			return v;
		}());
		double aspect_src = (double)sw / sh;
		double cw = std::min(0.45, mw * 3.4);                 // ancho normalizado
		double ch = cw * aspect_src / (1080.0 / 640.0);         // alto normalizado para 1080x640
		ch = std::max(ch, faceh * 2.2);
		cw = ch * (1080.0 / 640.0) / aspect_src;
		tr.cam_w = std::min(cw, 1.0);
		tr.cam_h = std::min(ch, 1.0);
		tr.cam_x = std::clamp(mcx - tr.cam_w / 2, 0.0, 1.0 - tr.cam_w);
		tr.cam_y = std::clamp(mcy - tr.cam_h * 0.42, 0.0, 1.0 - tr.cam_h);
		tr.reason = "webcam detectada sobre la pantalla";
		// bordes reales de la webcam: líneas rectas persistentes alrededor del rostro (imagen media)
		{
			std::vector<double> mean((size_t)AW * ah, 0.0);
			for (size_t f = 0; f < nframes; f++)
				for (size_t k = 0; k < (size_t)AW * ah; k++) {
					const unsigned char *px = (const unsigned char *)data.data() + f * fsz + k * 3;
					mean[k] += (px[0] * 29 + px[1] * 150 + px[2] * 77) / 256.0;
				}
			for (auto &v : mean)
				v /= std::max<size_t>(1, nframes);
			double fx0 = (mcx - mw / 2) * AW, fx1 = (mcx + mw / 2) * AW, fwp = mw * AW;
			double fy0 = (mcy - faceh / 2) * ah, fy1 = (mcy + faceh / 2) * ah, fhp = faceh * ah;
			auto colE = [&](int x, int y0, int y1) {
				double e = 0;
				for (int y = std::max(0, y0); y < std::min(ah, y1); y++)
					e += std::fabs(mean[(size_t)y * AW + x] - mean[(size_t)y * AW + x - 1]);
				return e / std::max(1, std::min(ah, y1) - std::max(0, y0));
			};
			auto rowE = [&](int y, int x0, int x1) {
				double e = 0;
				for (int x = std::max(0, x0); x < std::min(AW, x1); x++)
					e += std::fabs(mean[(size_t)y * AW + x] - mean[(size_t)(y - 1) * AW + x]);
				return e / std::max(1, std::min(AW, x1) - std::max(0, x0));
			};
			int vy0 = (int)(fy0 - fhp), vy1 = (int)(fy1 + 2 * fhp), hx0 = (int)(fx0 - fwp), hx1 = (int)(fx1 + fwp);
			auto best_col = [&](int a, int b, int edge_default) {
				a = std::clamp(a, 1, AW - 1);
				b = std::clamp(b, 1, AW - 1);
				double bestv = 0;
				int bx = edge_default;
				for (int x = std::min(a, b); x <= std::max(a, b); x++) {
					double v = colE(x, vy0, vy1);
					if (v > bestv)
						bestv = v, bx = x;
				}
				return bestv > 6.0 ? bx : edge_default;
			};
			auto best_row = [&](int a, int b, int edge_default) {
				a = std::clamp(a, 1, ah - 1);
				b = std::clamp(b, 1, ah - 1);
				double bestv = 0;
				int by = edge_default;
				for (int y = std::min(a, b); y <= std::max(a, b); y++) {
					double v = rowE(y, hx0, hx1);
					if (v > bestv)
						bestv = v, by = y;
				}
				return bestv > 6.0 ? by : edge_default;
			};
			int L = best_col((int)(fx0 - 0.3 * fwp), (int)(fx0 - 4 * fwp), 0);
			int R = best_col((int)(fx1 + 0.3 * fwp), (int)(fx1 + 4 * fwp), AW);
			int Tt = best_row((int)(fy0 - 0.3 * fhp), (int)(fy0 - 3 * fhp), 0);
			int B = best_row((int)(fy1 + 0.5 * fhp), (int)(fy1 + 4 * fhp), ah);
			double ow = (double)(R - L) / AW, oh = (double)(B - Tt) / ah;
			if (ow > mw * 1.3 && oh > faceh * 1.3 && ow < 0.75 && oh < 0.9) {
				tr.ov_x = (double)L / AW;
				tr.ov_y = (double)Tt / ah;
				tr.ov_w = ow;
				tr.ov_h = oh;
				// la cámara de arriba muestra exactamente la webcam (mismo aspecto 1080x640, centrada en ella)
				double cxm = tr.ov_x + ow / 2, cym = tr.ov_y + oh / 2;
				double want = 1080.0 / 640.0 / aspect_src; // ancho/alto normalizados para ese aspecto
				double cw2 = ow, ch2 = ow / want;
				if (ch2 > oh)
					ch2 = oh, cw2 = oh * want;
				tr.cam_w = cw2;
				tr.cam_h = ch2;
				tr.cam_x = std::clamp(cxm - cw2 / 2, 0.0, 1.0 - cw2);
				tr.cam_y = std::clamp(cym - ch2 / 2, 0.0, 1.0 - ch2);
				tr.reason += " (bordes de la webcam localizados)";
			}
		}
	} else {
		tr.layout = "face";
		tr.reason = "rostro principal en cámara";
	}
	return tr;
}

// Trayectoria suave de la cámara virtual (centro x normalizado) con zona muerta
static std::vector<double> smooth_track(const FaceTrack &tr)
{
	std::vector<double> x(tr.samples.size(), 0.5);
	double last = 0.5;
	bool any = false;
	for (auto &s : tr.samples)
		if (s.found) {
			last = s.cx;
			any = true;
			break;
		}
	for (size_t i = 0; i < tr.samples.size(); i++) {
		if (tr.samples[i].found)
			last = tr.samples[i].cx;
		x[i] = any ? last : 0.5;
	}
	// zona muerta: la cámara solo se mueve si el rostro se aleja > 6 % del ancho
	double cur = x.empty() ? 0.5 : x[0];
	for (auto &v : x) {
		if (v - cur > 0.06)
			cur = v - 0.06;
		else if (cur - v > 0.06)
			cur = v + 0.06;
		v = cur;
	}
	// suavizado de fase cero (EMA ida y vuelta)
	for (int pass = 0; pass < 2; pass++) {
		for (size_t i = 1; i < x.size(); i++)
			x[i] = x[i - 1] + 0.35 * (x[i] - x[i - 1]);
		for (size_t i = x.size(); i-- > 1;)
			x[i - 1] = x[i] + 0.35 * (x[i - 1] - x[i]);
	}
	return x;
}

// ---------------------------------------------------------------------------
// Efectos de sonido sintetizados (propios, sin licencias de terceros)
// ---------------------------------------------------------------------------

static void write_wav(const fs::path &p, const std::vector<float> &s, int rate)
{
	std::ofstream f(p, std::ios::binary);
	auto u32 = [&](uint32_t v) { f.write((const char *)&v, 4); };
	auto u16 = [&](uint16_t v) { f.write((const char *)&v, 2); };
	f.write("RIFF", 4);
	u32(36 + (uint32_t)s.size() * 2);
	f.write("WAVEfmt ", 8);
	u32(16);
	u16(1);
	u16(1);
	u32(rate);
	u32(rate * 2);
	u16(2);
	u16(16);
	f.write("data", 4);
	u32((uint32_t)s.size() * 2);
	for (float v : s) {
		int16_t q = (int16_t)std::clamp(v * 32767.0f, -32767.0f, 32767.0f);
		f.write((const char *)&q, 2);
	}
}

#include "sfx.hpp"

static fs::path ensure_sfx(const fs::path &dir)
{
	sfx::ensure(dir, [](const fs::path &p, const std::vector<float> &s, int r) { write_wav(p, s, r); });
	fs::create_directories(dir);
	const int R = 48000;
	const double PI = 3.14159265358979;
	uint32_t seed = 12345;
	auto rnd = [&]() {
		seed = seed * 1664525u + 1013904223u;
		return ((seed >> 8) & 0xFFFF) / 32768.0 - 1.0;
	};
	if (!fs::exists(dir / "whoosh.wav")) { // ruido filtrado con barrido
		int n = (int)(0.5 * R);
		std::vector<float> s(n);
		double lp = 0, lp2 = 0;
		for (int i = 0; i < n; i++) {
			double t = (double)i / n;
			double env = std::sin(PI * std::pow(t, 0.7));
			double cut = 0.02 + 0.25 * std::sin(PI * t);
			lp += cut * (rnd() - lp);
			lp2 += cut * (lp - lp2);
			s[i] = (float)(lp2 * env * 2.2);
		}
		write_wav(dir / "whoosh.wav", s, R);
	}
	if (!fs::exists(dir / "impact.wav")) { // golpe grave con caída de tono
		int n = (int)(0.9 * R);
		std::vector<float> s(n);
		double ph = 0;
		for (int i = 0; i < n; i++) {
			double t = (double)i / R;
			double f0 = 38 + 60 * std::exp(-t * 9);
			ph += 2 * PI * f0 / R;
			double body = std::sin(ph) * std::exp(-t * 4.5);
			double click = rnd() * std::exp(-t * 60) * 0.5;
			s[i] = (float)std::tanh((body + click) * 1.6) * 0.85f;
		}
		write_wav(dir / "impact.wav", s, R);
	}
	if (!fs::exists(dir / "riser.wav")) { // tensión creciente: ruido filtrado + tono que sube
		int n = (int)(1.3 * R);
		std::vector<float> s(n);
		double ph = 0, lp = 0;
		for (int i = 0; i < n; i++) {
			double t = (double)i / n;
			ph += 2 * PI * (180 + 900 * t * t) / R;
			double cut = 0.02 + 0.3 * t;
			lp += cut * (rnd() - lp);
			double env = std::pow(t, 1.8) * (t > 0.97 ? (1 - t) / 0.03 : 1.0);
			s[i] = (float)((std::sin(ph) * 0.35 + lp * 1.2) * env);
		}
		write_wav(dir / "riser.wav", s, R);
	}
	if (!fs::exists(dir / "pop.wav")) {
		int n = (int)(0.14 * R);
		std::vector<float> s(n);
		double ph = 0;
		for (int i = 0; i < n; i++) {
			double t = (double)i / R;
			ph += 2 * PI * (950 - 2500 * t) / R;
			s[i] = (float)(std::sin(ph) * std::exp(-t * 32) * 0.6);
		}
		write_wav(dir / "pop.wav", s, R);
	}
	return dir;
}

// ---------------------------------------------------------------------------
// Render con edición automática
// ---------------------------------------------------------------------------

static std::vector<std::string> g_encoders_tried;

static std::string fx3(double v)
{
	std::ostringstream o;
	o << std::fixed << std::setprecision(3) << v;
	return o.str();
}

static int even(double v)
{
	return std::max(2, (int)std::lround(v / 2.0) * 2);
}

// Máscara circular con borde suavizado (PGM en escala de grises)
static void write_circle_mask(const fs::path &p, int size, int)
{
	std::ofstream f(p, std::ios::binary);
	f << "P5\n" << size << " " << size << "\n255\n";
	double r = size / 2.0, c = (size - 1) / 2.0;
	std::string row(size, '\0');
	for (int y = 0; y < size; y++) {
		for (int x = 0; x < size; x++) {
			double d = std::hypot(x - c, y - c);
			double a = std::clamp(r - d, 0.0, 1.0);
			row[x] = (char)(unsigned char)std::lround(a * 255);
		}
		f.write(row.data(), size);
	}
}

struct RenderPlan {
	std::vector<std::pair<double, double>> keep;
	double td = 0;                 // duración de transición
	std::vector<double> punches;   // tiempos (editados) para zoom/sonido de impacto
	double main_peak = -1;         // tiempo editado del pico principal
	double total = 0;              // duración final
	FaceTrack faces;
	std::vector<double> track_x;   // trayectoria suavizada
	std::string type, key;         // tipo de momento y clave estable (efectos de sonido)
};

static std::vector<std::string> transitions_for(const std::string &style)
{
	if (style == "suave")
		return {"fade", "dissolve", "smoothup", "fadeblack"};
	if (style == "gaming")
		return {"pixelize", "hblur", "squeezeh", "wipetl", "radial", "fadewhite"};
	return {"zoomin", "smoothleft", "slideup", "fadewhite", "smoothright", "circleopen"};
}

// Mejora de imagen para zonas ampliadas (cámaras): reducción de ruido suave + nitidez adaptativa (CAS)
static std::string enhance_chain(const EditOpts &ed, double upscale)
{
	if (!ed.enhance_video)
		return "";
	double s = std::clamp(0.25 + 0.18 * (upscale - 1.0), 0.25, 0.85);
	std::ostringstream o;
	if (upscale > 1.3)
		o << ",hqdn3d=1.5:1.5:5:5";
	o << ",cas=" << std::fixed << std::setprecision(2) << s;
	return o.str();
}

// Ruta para opciones de filtros de FFmpeg (Windows: escapar los dos puntos de la unidad)
static std::string filter_path(const fs::path &p)
{
	std::string s = path_utf8(p);
	std::replace(s.begin(), s.end(), '\\', '/');
	std::string o;
	for (char c : s) {
		if (c == ':' || c == '\'' || c == ',' || c == '[' || c == ']' || c == ';')
			o += '\\';
		o += c;
	}
	return o;
}

// ---------------------------------------------------------------------------
// Viral Moments Director: efectos dirigidos con gestos durante un momento detectado.
// Se guardan en meta["director"]["fx"] con tiempos del VÍDEO ORIGINAL y se reconstruyen en cada render,
// así que se pueden editar, quitar o repetir sin volver a grabar.
// ---------------------------------------------------------------------------
struct DirFx {
	std::string id, effect;
	double t = 0, d = 1, I = 1;  // segundos del original, duración, intensidad
	double cx = 0, cy = 0, cw = 0, ch = 0; // cámara en el lienzo (normalizada)
};
static std::vector<DirFx> g_dfx;

static void load_dfx(const json &meta)
{
	g_dfx.clear();
	if (!meta.contains("director") || !meta["director"].is_object())
		return;
	const json &fx = meta["director"].value("fx", json::array());
	for (auto &f : fx) {
		if (!f.is_object() || !f.value("enabled", true))
			continue;
		DirFx d;
		d.id = f.value("id", "");
		d.effect = f.value("effect", "");
		d.t = f.value("t", 0.0);
		d.d = std::clamp(f.value("dur", 1.0), 0.1, 10.0);
		d.I = std::clamp(f.value("intensity", 1.0), 0.1, 2.0);
		if (f.contains("cam") && f["cam"].is_array() && f["cam"].size() == 4) {
			d.cx = f["cam"][0].get<double>();
			d.cy = f["cam"][1].get<double>();
			d.cw = f["cam"][2].get<double>();
			d.ch = f["cam"][3].get<double>();
		}
		if (!d.effect.empty())
			g_dfx.push_back(d);
	}
	std::sort(g_dfx.begin(), g_dfx.end(), [](const DirFx &a, const DirFx &b) { return a.t < b.t; });
}

// tiempo del original → tiempo editado; un efecto que cae en un silencio recortado pasa al siguiente segmento
static bool map_fx(double t, const std::vector<std::pair<double, double>> &keep, double td, double &out)
{
	double acc = 0;
	for (size_t i = 0; i < keep.size(); i++) {
		auto &k = keep[i];
		if (t <= k.second) {
			out = acc + std::max(0.0, t - k.first);
			return true;
		}
		acc += k.second - k.first - (i + 1 < keep.size() ? td : 0);
	}
	return false;
}

static bool render_format(const Tools &t, const fs::path &in, const fs::path &dir, const std::string &fmt,
			  const RenderPlan &pl, const EditOpts &ed, bool has_subs, int sw, int sh, const fs::path &sfx_dir,
			  std::string &out_name, std::string &layout_used)
{
	int W = 1080, H = 1920;
	if (fmt == "1x1")
		W = H = 1080;
	else if (fmt == "16x9")
		W = 1920, H = 1080;
	if (g_preview) {
		W /= 2;
		H /= 2;
	}
	const auto &keep = pl.keep;
	double td = pl.td;
	std::ostringstream fc;
	std::vector<std::string> vid_inputs; // imágenes auxiliares (máscaras), se añaden tras la entrada 0

	// 1) segmentos
	for (size_t i = 0; i < keep.size(); i++) {
		fc << "[0:v]trim=start=" << fx3(keep[i].first) << ":end=" << fx3(keep[i].second)
		   << ",setpts=PTS-STARTPTS,fps=30,format=yuv420p[v" << i << "];";
		fc << "[0:a]atrim=start=" << fx3(keep[i].first) << ":end=" << fx3(keep[i].second)
		   << ",asetpts=PTS-STARTPTS,aresample=48000[a" << i << "];";
	}
	if (keep.size() == 1) {
		fc << "[v0]null[vc];[a0]anull[ac];";
	} else if (td > 0) {
		double off = 0;
		std::string pv = "v0", pa = "a0";
		for (size_t i = 1; i < keep.size(); i++) {
			off += keep[i - 1].second - keep[i - 1].first - td;
			std::string nv = i + 1 == keep.size() ? "vc" : "xv" + std::to_string(i);
			std::string na = i + 1 == keep.size() ? "ac" : "xa" + std::to_string(i);
			auto tl = transitions_for(ed.transition_style);
			fc << "[" << pv << "][v" << i << "]xfade=transition=" << tl[(i - 1) % tl.size()]
			   << ":duration=" << fx3(td) << ":offset=" << fx3(off) << "[" << nv << "];";
			fc << "[" << pa << "][a" << i << "]acrossfade=d=" << fx3(td) << "[" << na << "];";
			pv = nv;
			pa = na;
		}
	} else {
		for (size_t i = 0; i < keep.size(); i++)
			fc << "[v" << i << "][a" << i << "]";
		fc << "concat=n=" << keep.size() << ":v=1:a=1[vc][ac];";
	}

	// 2) encuadre
	std::string layout = ed.layout;
	if (layout == "auto")
		layout = pl.faces.layout;
	if (fmt == "16x9")
		layout = "wide";
	if (layout == "split" && (fmt != "9x16" || pl.faces.cam_w <= 0))
		layout = "blur"; // la webcam es pequeña: en 1:1 se muestra la pantalla completa
	if (layout == "circle" && (pl.faces.found_ratio < 0.2 || pl.faces.face_w <= 0))
		layout = "blur"; // sin rostro no hay cámara que redondear
	if (layout == "face" && pl.track_x.empty())
		layout = "center";
	layout_used = layout;

	// Tapa (difumina) la webcam original dentro del contenido para que no salga dos veces
	auto cover_cam = [&](const std::string &in, const std::string &out) {
		if (pl.faces.cam_w <= 0) {
			fc << "[" << in << "]null[" << out << "];";
			return;
		}
		double mx = pl.faces.cam_w * 0.06, my = pl.faces.cam_h * 0.06;
		int bx = std::max(0, (int)((pl.faces.cam_x - mx) * sw));
		int by = std::max(0, (int)((pl.faces.cam_y - my) * sh));
		int bw = std::min(sw - bx, even((pl.faces.cam_w + 2 * mx) * sw));
		int bh = std::min(sh - by, even((pl.faces.cam_h + 2 * my) * sh));
		int r = std::max(2, std::min(bw, bh) / 8);
		fc << "[" << in << "]split[" << out << "k1][" << out << "k2];[" << out << "k2]crop=" << bw << ":" << bh << ":" << bx
		   << ":" << by << ",boxblur=luma_radius=" << r << ":luma_power=3:chroma_radius=" << std::max(1, r / 2)
		   << ":chroma_power=3,eq=brightness=-0.06:saturation=0.7[" << out << "k3];[" << out << "k1][" << out << "k3]overlay="
		   << bx << ":" << by << "[" << out << "];";
	};

	// Recorte del contenido que NO incluye la webcam (A = ancho/alto deseado). Devuelve false si no hay
	// una zona limpia suficientemente grande (entonces se difumina como último recurso).
	auto avoid_crop = [&](double A, int &cx_, int &cy_, int &cw_, int &ch_) {
		double rx0 = (pl.faces.ov_w > 0 ? pl.faces.ov_x : pl.faces.cam_x) * sw;
		double ry0 = (pl.faces.ov_w > 0 ? pl.faces.ov_y : pl.faces.cam_y) * sh;
		double rx1 = rx0 + (pl.faces.ov_w > 0 ? pl.faces.ov_w : pl.faces.cam_w) * sw;
		double ry1 = ry0 + (pl.faces.ov_w > 0 ? pl.faces.ov_h : pl.faces.cam_h) * sh;
		if (pl.faces.cam_w <= 0)
			return false;
		double full_h = sh, full_w = std::min((double)sw, sh * A);
		double best_area = 0;
		double bx = 0, by = 0, bw = 0, bh = 0;
		auto consider = [&](double x0, double y0, double x1, double y1) { // zona libre → mayor rect de aspecto A
			double zw = x1 - x0, zh = y1 - y0;
			if (zw < 32 || zh < 32)
				return;
			double w = std::min(zw, zh * A), h = w / A;
			// lo más cerca del centro de la imagen posible dentro de la zona
			double x = std::clamp(sw / 2.0 - w / 2, x0, x1 - w), y = std::clamp(sh / 2.0 - h / 2, y0, y1 - h);
			if (w * h > best_area)
				best_area = w * h, bx = x, by = y, bw = w, bh = h;
		};
		consider(rx1, 0, sw, sh); // derecha de la webcam
		consider(0, 0, rx0, sh);  // izquierda
		consider(0, ry1, sw, sh); // debajo
		consider(0, 0, sw, ry0);  // encima
		if (best_area < 0.35 * full_w * full_h)
			return false;
		cx_ = even(bx);
		cy_ = even(by);
		cw_ = std::min(sw - cx_, even(bw));
		ch_ = std::min(sh - cy_, even(bh));
		return true;
	};

	if (layout == "wide") {
		fc << "[vc]scale=" << W << ":" << H << ":force_original_aspect_ratio=decrease,pad=" << W << ":" << H
		   << ":(ow-iw)/2:(oh-ih)/2,setsar=1[vv];";
	} else if (layout == "manual") { // encuadre elegido a mano: posición y ampliación
		double ch = sh / ed.crop_zoom, cw = ch * W / H;
		if (cw > sw) {
			cw = sw;
			ch = cw * H / W;
		}
		int icw = even(cw), ich = even(ch);
		int x0 = std::clamp(even(ed.crop_x * sw - icw / 2.0), 0, std::max(0, sw - icw));
		int y0 = std::clamp(even(ed.crop_y * sh - ich / 2.0), 0, std::max(0, sh - ich));
		fc << "[vc]crop=" << icw << ":" << ich << ":" << x0 << ":" << y0 << ",scale=" << W << ":" << H << ":flags=lanczos"
		   << enhance_chain(ed, (double)H / ich) << ",setsar=1[vv];";
	} else if (layout == "face" || layout == "center") {
		int cw = std::min(sw, even((double)sh * W / H));
		int x0 = (sw - cw) / 2;
		if (layout == "face") {
			// comandos en tiempo editado: interpolación lineal entre muestras
			std::ofstream cmd(dir / ("facecmd_" + fmt + ".txt"), std::ios::binary);
			std::vector<std::pair<double, double>> pts; // (t editado, x en píxeles)
			for (size_t i = 0; i < pl.faces.samples.size(); i++) {
				bool inside = false;
				double te = map_time(pl.faces.samples[i].t, keep, inside, td);
				if (!inside)
					continue;
				double px = std::clamp(pl.track_x[i] * sw - cw / 2.0, 0.0, (double)(sw - cw));
				if (!pts.empty() && te <= pts.back().first)
					continue;
				pts.push_back({te, px});
			}
			if (!pts.empty())
				x0 = (int)pts[0].second;
			for (size_t i = 0; i + 1 < pts.size(); i++) {
				double t0 = pts[i].first, t1 = pts[i + 1].first;
				double a0 = pts[i].second, a1 = pts[i + 1].second;
				cmd << fx3(t0) << " crop@fc x '" << fx3(a0) << "+(" << fx3(a1 - a0) << ")*(t-" << fx3(t0)
				    << ")/" << fx3(std::max(0.01, t1 - t0)) << "';\n";
			}
			if (pts.size() >= 2)
				cmd << fx3(pts.back().first) << " crop@fc x '" << fx3(pts.back().second) << "';\n";
			cmd.close();
			fc << "[vc]sendcmd=f=facecmd_" << fmt << ".txt,crop@fc=" << cw << ":" << sh << ":" << x0
			   << ":0,scale=" << W << ":" << H << ":flags=lanczos" << enhance_chain(ed, (double)H / sh) << ",setsar=1[vv];";
		} else {
			fc << "[vc]crop=" << cw << ":" << sh << ":" << x0 << ":0,scale=" << W << ":" << H
			   << ":flags=lanczos" << enhance_chain(ed, (double)H / sh) << ",setsar=1[vv];";
		}
	} else if (layout == "split") {
		int top_h = H / 3, bot_h = H - top_h;
		int cx = even(pl.faces.cam_x * sw), cy = even(pl.faces.cam_y * sh);
		int cw = std::min(sw - cx, even(pl.faces.cam_w * sw)), ch = std::min(sh - cy, even(pl.faces.cam_h * sh));
		int gw = std::min(sw, even((double)sh * W / bot_h));
		int gx = (sw - gw) / 2, gy = 0, gh = sh;
		fc << "[vc]split[c1][c2raw];";
		if (avoid_crop((double)W / bot_h, gx, gy, gw, gh)) {
			fc << "[c2raw]null[c2];";
			logln("Contenido recortado sin la webcam: " + std::to_string(gw) + "x" + std::to_string(gh) + " en (" +
			      std::to_string(gx) + "," + std::to_string(gy) + ")");
		} else {
			cover_cam("c2raw", "c2");
		}
		fc << "[c1]crop=" << cw << ":" << ch << ":" << cx << ":" << cy << ",scale=" << W << ":"
		   << top_h << ":force_original_aspect_ratio=increase:flags=lanczos,crop=" << W << ":" << top_h
		   << enhance_chain(ed, (double)W / std::max(1, cw)) << ",setsar=1[top];[c2]crop=" << gw << ":" << gh << ":" << gx
		   << ":" << gy << ",scale=" << W << ":" << bot_h << ":flags=lanczos" << enhance_chain(ed, (double)bot_h / gh)
		   << ",setsar=1[bot];[top][bot]vstack,drawbox=x=0:y=" << top_h - 3 << ":w=" << W
		   << ":h=6:color=white@0.9:t=fill[vv];";
	} else if (layout == "circle") {
		// vídeo completo sobre fondo difuso + cámara redonda con borde (reacción vertical)
		bool vert = H > W;
		int D = even(W * (vert ? 0.46 : 0.30));
		int B = std::max(4, D / 60);
		int cs = std::min(sh, even(std::max(pl.faces.face_w * sw * 2.6, 64.0)));
		int ccx = std::clamp((int)(pl.faces.face_cx * sw) - cs / 2, 0, std::max(0, sw - cs));
		int ccy = std::clamp((int)(pl.faces.face_cy * sh) - (int)(cs * 0.45), 0, std::max(0, sh - cs));
		int X = vert ? (W - D) / 2 : W - D - (int)(W * 0.04);
		int Y = vert ? (int)(H * 0.07) : (int)(H * 0.06);
		write_circle_mask(dir / ("mask_" + fmt + "_c.pgm"), D, 0);
		write_circle_mask(dir / ("mask_" + fmt + "_r.pgm"), D + 2 * B, 0);
		int mi = 1 + (int)vid_inputs.size();
		vid_inputs.push_back("mask_" + fmt + "_c.pgm");
		vid_inputs.push_back("mask_" + fmt + "_r.pgm");
		fc << "[vc]split[b3][cvraw];";
		int ax = 0, ay = 0, aw = sw, ahh = sh;
		if (avoid_crop(16.0 / 9.0, ax, ay, aw, ahh))
			fc << "[cvraw]crop=" << aw << ":" << ahh << ":" << ax << ":" << ay << "[cvc];";
		else
			cover_cam("cvraw", "cvc");
		fc << "[cvc]split[b1][b2];[b1]scale=" << W << ":" << H << ":force_original_aspect_ratio=increase,crop=" << W
		   << ":" << H << ",boxblur=24:2,eq=brightness=-0.1[bgb];[b2]scale=" << W << ":-2:flags=lanczos[fgs];"
		   << "[bgb][fgs]overlay=(W-w)/2:(H-h)/2" << (vert ? "+" + std::to_string((int)(H * 0.06)) : std::string(""))
		   << "[base];[b3]crop=" << cs << ":" << cs << ":" << ccx << ":" << ccy << ",scale=" << D << ":" << D
		   << ":flags=lanczos" << enhance_chain(ed, (double)D / std::max(1, cs)) << ",format=yuva420p[cam];[" << mi << ":v]format=gray,scale=" << D << ":" << D << "[m1];[cam][m1]alphamerge[camc];"
		   << "color=c=white:s=" << D + 2 * B << "x" << D + 2 * B << ":r=30,format=yuva420p[ring0];[" << mi + 1
		   << ":v]format=gray[m2];[ring0][m2]alphamerge[ring];[base][ring]overlay=" << X - B << ":" << Y - B
		   << ":shortest=1[t1];[t1][camc]overlay=" << X << ":" << Y << ":shortest=1,setsar=1[vv];";
	} else { // blur
		fc << "[vc]split[bg][fg];[bg]scale=" << W << ":" << H << ":force_original_aspect_ratio=increase,crop="
		   << W << ":" << H << ",boxblur=24:2,eq=brightness=-0.08[bgb];[fg]scale=" << W
		   << ":-2:flags=lanczos" << (ed.enhance_video ? ",cas=0.30" : "") << "[fgs];[bgb][fgs]overlay=(W-w)/2:(H-h)/2,setsar=1[vv];";
	}

	// 3) movimiento de cámara: empuje lento + zoom de impacto + sacudida (+ efectos del director)
	struct FxO {
		std::string e;
		double a, b, d, I;
	};
	std::vector<FxO> fxo; // efectos del Viral Moments Director en tiempo editado
	for (auto &f : g_dfx) {
		double te;
		if (!map_fx(f.t, keep, td, te) || te >= pl.total - 0.05)
			continue;
		double d = std::min(f.d, pl.total - te);
		fxo.push_back({f.effect, te, te + d, d, f.I});
	}
	// la cámara recortada del original (para destacar la reacción, ampliarla o dividir la pantalla)
	double kx = 0, ky = 0, kw = 0, kh = 0;
	for (auto &f : g_dfx)
		if (f.cw > 0.02 && f.ch > 0.02) {
			kx = f.cx, ky = f.cy, kw = f.cw, kh = f.ch;
			break;
		}
	if (kw <= 0 && pl.faces.cam_w > 0)
		kx = pl.faces.cam_x, ky = pl.faces.cam_y, kw = pl.faces.cam_w, kh = pl.faces.cam_h;
	auto is_cam_fx = [](const std::string &e) {
		return e == "reaction_highlight" || e == "cam_bigger" || e == "cam_smaller" || e == "split";
	};
	if (kw <= 0) // sin cámara conocida: esos efectos se convierten en un zoom de impacto
		for (auto &f : fxo)
			if (is_cam_fx(f.e))
				f.e = "impact_zoom";
	auto fxw = [](const FxO &f, const char *var) {
		std::ostringstream o;
		o << "between(" << var << "," << fx3(f.a) << "," << fx3(f.b) << ")";
		return o.str();
	};
	auto prog = [](const FxO &f, const char *var) { // 0→1 a lo largo del efecto
		std::ostringstream o;
		o << "(" << var << "-" << fx3(f.a) << ")/" << fx3(std::max(0.05, f.d));
		return o.str();
	};
	std::ostringstream dz, dx, dy, rot, bright;
	std::string glitch_en;
	for (auto &f : fxo) {
		std::string w = fxw(f, "it"), p = prog(f, "it");
		if (f.e == "impact_zoom")
			dz << "+" << fx3(0.28 * f.I) << "*" << w << "*pow(sin(PI*" << p << "),0.6)";
		else if (f.e == "slide_h" || f.e == "slide_v") {
			dz << "+" << fx3(0.35 * f.I) << "*" << w << "*sin(PI*" << p << ")";
			(f.e == "slide_h" ? dx : dy) << "+" << w << "*" << (f.e == "slide_h" ? "iw" : "ih") << "*" << fx3(0.12 * f.I)
						     << "*(2*" << p << "-1)";
			double mid = (f.a + f.b) / 2;
			bright << "+" << fx3(0.30 * f.I) << "*exp(-pow((t-" << fx3(mid) << ")/0.07,2))";
		} else if (f.e == "spin") {
			dz << "+" << fx3(0.6) << "*" << w << "*sin(PI*" << p << ")";
			std::string pt = prog(f, "t");
			rot << "+" << fxw(f, "t") << "*" << fx3(2 * 3.14159265358979 * std::min(1.0, f.I)) << "*(1-cos(PI*" << pt << "))/2";
		} else if (f.e == "glitch") {
			dz << "+0.04*" << w;
			dx << "+" << w << "*iw*" << fx3(0.012 * f.I) << "*sin(it*97)";
			glitch_en += (glitch_en.empty() ? "" : "+") + fxw(f, "t");
		} else if (f.e == "intro") {
			dz << "+" << fx3(0.30 * f.I) << "*" << w << "*pow(1-" << p << ",2)";
			bright << "+" << fx3(0.70 * f.I) << "*" << fxw(f, "t") << "*(1-" << prog(f, "t") << ")";
		} else if (f.e == "outro") {
			dz << "+" << fx3(0.08 * f.I) << "*" << w << "*" << p;
			bright << "-" << fx3(std::min(1.0, 0.9 * f.I)) << "*" << fxw(f, "t") << "*" << prog(f, "t");
		} else if (f.e == "flash")
			bright << "+" << fx3(0.55 * f.I) << "*" << fxw(f, "t") << "*exp(-4*" << prog(f, "t") << ")";
		else if (f.e == "freeze")
			bright << "+" << fx3(0.35 * f.I) << "*" << fxw(f, "t") << "*exp(-10*" << prog(f, "t") << ")";
	}
	std::string cur = "vv";
	if (!rot.str().empty()) {
		fc << "[vv]rotate=a='0" << rot.str() << "':c=black[vrot];";
		cur = "vrot";
	}
	if (ed.zoom || ed.shake || !dz.str().empty() || !dx.str().empty() || !dy.str().empty()) {
		std::ostringstream z, sx;
		z << "1.0";
		if (ed.zoom) {
			z << "+0.05*it/" << fx3(std::max(1.0, pl.total));
			if (ed.intro_punch)
				z << "+0.12*exp(-it*it/0.04)";
			for (double p : pl.punches)
				z << "+0.13*exp(-(it-" << fx3(p) << ")*(it-" << fx3(p) << ")/0.09)";
		}
		sx << "0";
		if (ed.shake && pl.main_peak >= 0) {
			z << "+0.03";
			sx << "+" << (int)(W * 0.012) << "*sin(it*57)*exp(-(it-" << fx3(pl.main_peak) << ")*(it-"
			   << fx3(pl.main_peak) << ")/0.05)";
		}
		z << dz.str();
		sx << dx.str();
		fc << "[" << cur << "]zoompan=z='" << z.str() << "':x='iw/2-(iw/zoom/2)+" << sx.str()
		   << "':y='ih/2-(ih/zoom/2)+0" << dy.str() << "':d=1:s=" << W << "x" << H << ":fps=30[vz];";
		cur = "vz";
	}
	// efectos con la cámara: un flujo recortado del original con los mismos segmentos que el vídeo
	int ncam = 0;
	for (auto &f : fxo)
		ncam += is_cam_fx(f.e) && f.e != "split";
	bool any_split = std::any_of(fxo.begin(), fxo.end(), [](const FxO &f) { return f.e == "split"; });
	ncam += any_split;
	if (ncam > 0) {
		int cx = std::clamp((int)(kx * sw), 0, sw - 16), cy = std::clamp((int)(ky * sh), 0, sh - 16);
		int cw = std::max(16, std::min(sw - cx, even(kw * sw))), ch = std::max(16, std::min(sh - cy, even(kh * sh)));
		for (size_t i = 0; i < keep.size(); i++)
			fc << "[0:v]trim=start=" << fx3(keep[i].first) << ":end=" << fx3(keep[i].second)
			   << ",setpts=PTS-STARTPTS,fps=30,crop=" << cw << ":" << ch << ":" << cx << ":" << cy << ",setsar=1,format=yuv420p[kq" << i << "];";
		if (keep.size() == 1)
			fc << "[kq0]null[kam];";
		else if (td > 0) {
			double off = 0;
			std::string pv = "kq0";
			for (size_t i = 1; i < keep.size(); i++) {
				off += keep[i - 1].second - keep[i - 1].first - td;
				std::string nv = i + 1 == keep.size() ? "kam" : "kx" + std::to_string(i);
				fc << "[" << pv << "][kq" << i << "]xfade=transition=fade:duration=" << fx3(td) << ":offset=" << fx3(off) << "[" << nv << "];";
				pv = nv;
			}
		} else {
			for (size_t i = 0; i < keep.size(); i++)
				fc << "[kq" << i << "]";
			fc << "concat=n=" << keep.size() << ":v=1:a=0[kam];";
		}
		if (ncam == 1)
			fc << "[kam]null[kc0];";
		else {
			fc << "[kam]split=" << ncam;
			for (int i = 0; i < ncam; i++)
				fc << "[kc" << i << "]";
			fc << ";";
		}
		int ki = 0, ov = 0;
		bool vertical = H > W;
		for (auto &f : fxo) {
			if (!is_cam_fx(f.e) || f.e == "split")
				continue;
			std::string kc = "kc" + std::to_string(ki++), o = "ov" + std::to_string(ov++);
			double fin = std::min(0.25, f.d / 3), fout = std::min(0.35, f.d / 3);
			std::ostringstream fades;
			fades << ",format=yuva420p,fade=t=in:st=" << fx3(f.a) << ":d=" << fx3(fin) << ":alpha=1,fade=t=out:st=" << fx3(f.b - fout)
			      << ":d=" << fx3(fout) << ":alpha=1";
			if (f.e == "reaction_highlight") {
				fc << "[" << kc << "]scale=" << W << ":" << H << ":force_original_aspect_ratio=increase,crop=" << W << ":" << H
				   << ",setsar=1" << fades.str() << "[" << o << "k];[" << cur << "][" << o << "k]overlay=0:0:eof_action=pass:enable='"
				   << fxw(f, "t") << "'[" << o << "];";
			} else {
				bool big = f.e == "cam_bigger";
				double frac = big ? (vertical ? 0.86 : W == H ? 0.6 : 0.45) : (vertical ? 0.34 : 0.24);
				frac = std::clamp(frac * (0.85 + 0.15 * f.I), 0.15, 0.95);
				int pw = even(W * frac), bd = std::max(4, W / 180);
				std::string X, Y;
				if (big && vertical)
					X = "(W-w)/2", Y = std::to_string((int)(H * 0.50));
				else
					X = "W-w-" + std::to_string((int)(W * 0.04)), Y = "H-h-" + std::to_string((int)(H * (vertical ? 0.16 : 0.06)));
				fc << "[" << kc << "]scale=" << pw << ":-2:flags=lanczos,pad=iw+" << 2 * bd << ":ih+" << 2 * bd << ":" << bd << ":" << bd
				   << ":white,setsar=1" << fades.str() << "[" << o << "k];[" << cur << "][" << o << "k]overlay=" << X << ":" << Y
				   << ":eof_action=pass:enable='" << fxw(f, "t") << "'[" << o << "];";
			}
			cur = o;
		}
		if (any_split) {
			std::string kc = "kc" + std::to_string(ki++), en;
			for (auto &f : fxo)
				if (f.e == "split")
					en += (en.empty() ? "" : "+") + fxw(f, "t");
			if (vertical || W == H) {
				int hh = even(H / 2.0);
				fc << "[" << cur << "]split[spa][spb];[spb]crop=" << W << ":" << hh << ":0:" << (H - hh) / 2 << "[spt];[" << kc << "]scale=" << W
				   << ":" << H - hh << ":force_original_aspect_ratio=increase,crop=" << W << ":" << H - hh
				   << ",setsar=1[spk];[spt][spk]vstack[sps];[spa][sps]overlay=0:0:eof_action=pass:enable='" << en << "'[vsp];";
			} else {
				int hw = even(W / 2.0);
				fc << "[" << cur << "]split[spa][spb];[spb]crop=" << hw << ":" << H << ":" << (W - hw) / 2 << ":0[spt];[" << kc << "]scale=" << W - hw
				   << ":" << H << ":force_original_aspect_ratio=increase,crop=" << W - hw << ":" << H
				   << ",setsar=1[spk];[spt][spk]hstack[sps];[spa][sps]overlay=0:0:eof_action=pass:enable='" << en << "'[vsp];";
			}
			cur = "vsp";
		}
	}
	// congelar imagen: repite el primer fotograma del efecto (el sonido sigue)
	int fz = 0;
	for (auto &f : fxo)
		if (f.e == "freeze") {
			// un solo flujo (sin split, que acumularía fotogramas): repetir el fotograma f0 N veces y quitar los N
			// originales que vienen detrás, así la duración y la sincronía con el audio no cambian
			int f0 = (int)std::lround(f.a * 30), n = std::max(1, (int)std::lround(f.d * 30) - 1);
			std::string o = "fz" + std::to_string(fz++);
			fc << "[" << cur << "]loop=loop=" << n << ":size=1:start=" << f0 << ",select='not(between(n," << f0 + n + 1 << "," << f0 + 2 * n
			   << "))',setpts=N/30/TB[" << o << "];";
			cur = o;
		}
	if (!bright.str().empty()) { // destellos, entradas y salidas
		fc << "[" << cur << "]eq=brightness='0" << bright.str() << "':eval=frame[vfl];";
		cur = "vfl";
	}
	if (!glitch_en.empty()) {
		fc << "[" << cur << "]rgbashift=rh=" << std::max(4, W / 90) << ":bh=-" << std::max(4, W / 90) << ":gv=" << std::max(2, W / 240)
		   << ":enable='" << glitch_en << "',noise=alls=36:allf=t+u:enable='" << glitch_en << "'[vgl];";
		cur = "vgl";
	}
	if (!fxo.empty())
		logln("Viral Moments Director: " + std::to_string(fxo.size()) + " efecto(s) reconstruidos en " + fmt);
	if (fxo.size() < g_dfx.size())
		logln("Viral Moments Director: " + std::to_string(g_dfx.size() - fxo.size()) + " efecto(s) quedan fuera del corte de " + fmt +
		      " (amplía el inicio o el final del clip para incluirlos)");
	std::string subs = "subs_" + fmt + ".ass";
	if (has_subs) {
		fs::path fonts = exe_dir() / "fonts";
		fc << "[" << cur << "]subtitles=" << subs
		   << (fs::exists(fonts) ? ":fontsdir='" + filter_path(fonts) + "'" : std::string()) << "[vsub];";
		cur = "vsub";
	}
	if (ed.progress_bar) { // barra que avanza de izquierda a derecha
		int bh = std::max(6, H / 160);
		fc << "color=c=0xFFD000:s=" << W << "x" << bh << ":r=30[pbar];[" << cur << "][pbar]overlay=x='-w+w*t/"
		   << fx3(std::max(1.0, pl.total)) << "':y=" << H - bh << ":shortest=1[vbar];";
		cur = "vbar";
	}
	fc << "[" << cur << "]format=yuv420p[vout];";

	// 4) audio: volumen estándar + efectos
	std::vector<std::string> extra_inputs;
	std::string acur = "ac";
	if (ed.voice_enhance) { // voz más limpia y presente: sin retumbe, menos ruido, nivel parejo
		fc << "[" << acur << "]highpass=f=70,afftdn=nr=8:nf=-42:tn=1,acompressor=threshold=0.125:ratio=3:attack=6:"
		      "release=160:makeup=1.6[avx];";
		acur = "avx";
	}
	if (ed.loudnorm) {
		fc << "[" << acur << "]loudnorm=I=-14:TP=-1.5:LRA=11,aresample=48000[an];";
		acur = "an";
	}
	if (std::fabs(ed.gain_db) > 0.05) {
		fc << "[" << acur << "]volume=" << fx3(ed.gain_db) << "dB,alimiter=limit=0.97[agn];";
		acur = "agn";
	}
	struct Ev {
		double t;
		std::string file;
		double vol;
	};
	std::vector<Ev> evs;
	// v0.9: biblioteca variada (sfx.hpp); la elección es estable por clip y no repite el mismo sonido seguido
	sfx::Picker pk(pl.key + fmt);
	auto exists = [&](const std::string &f) { return !f.empty() && fs::exists(sfx_dir / f); };
	auto add = [&](double t, const std::string &grp, const char *fallback, double vol) {
		std::string f = pk.pick(grp);
		if (!exists(f))
			f = fallback;
		evs.push_back({std::max(0.0, t), f, vol});
	};
	if (ed.sfx) {
		if (keep.size() > 1 && td > 0) { // sonido de transición en cada corte
			double off = 0;
			for (size_t i = 1; i < keep.size(); i++) {
				off += keep[i - 1].second - keep[i - 1].first - td;
				add(off - 0.15, "transition", "whoosh.wav", 0.5);
			}
		}
		if (ed.hook)
			add(0.0, "hook", "pop.wav", 0.42);
		std::string peak_grp = "peak_" + pl.type;
		for (double p : pl.punches) {
			bool main = p == pl.main_peak;
			if (main && sfx::groups().count(peak_grp))
				add(p - 0.05, peak_grp, "impact.wav", 0.62);
			else
				add(p - 0.05, "impact", "impact.wav", main ? 0.62 : 0.36);
		}
		if (pl.main_peak > 1.6) // subida de tensión antes del momento fuerte
			add(pl.main_peak - 1.25, "riser", "riser.wav", 0.32);
		if (pl.total > 8) // cierre: un roce suave al final
			add(pl.total - 0.55, "transition", "whoosh.wav", 0.25);
	}
	if (!sfx_dir.empty()) // sonidos de los efectos dirigidos con gestos
		for (auto &f : fxo) {
			if (f.e == "glitch")
				add(f.a - 0.03, "glitch", "impact.wav", 0.45);
			else if (f.e == "impact_zoom" || f.e == "flash" || f.e == "freeze")
				add(f.a - 0.03, "impact", "impact.wav", 0.35 + 0.2 * std::min(1.0, f.I));
			else if (f.e == "slide_h" || f.e == "slide_v" || f.e == "spin" || f.e == "split" || f.e == "reaction_highlight" ||
				 f.e == "cam_bigger")
				add(f.a - 0.12, "transition", "whoosh.wav", 0.42);
		}
	if (!evs.empty()) {
		std::string used;
		for (auto &e : evs)
			used += (used.empty() ? "" : ", ") + e.file.substr(0, e.file.size() - 4) + "@" + fx3(e.t);
		logln("Efectos de sonido " + fmt + ": " + used);
		std::map<std::string, std::vector<size_t>> by_file;
		for (size_t i = 0; i < evs.size(); i++)
			by_file[evs[i].file].push_back(i);
		std::vector<std::string> labels(evs.size());
		int input_idx = 1 + (int)vid_inputs.size();
		int file_no = 0;
		for (auto &kv : by_file) {
			extra_inputs.push_back(path_utf8(sfx_dir / kv.first));
			std::string src = std::to_string(input_idx++) + ":a";
			std::string pre = "sf" + std::to_string(file_no++) + "_"; // etiqueta única por archivo
			if (kv.second.size() > 1) {
				fc << "[" << src << "]asplit=" << kv.second.size();
				for (size_t k = 0; k < kv.second.size(); k++)
					fc << "[" << pre << k << "]";
				fc << ";";
			}
			for (size_t k = 0; k < kv.second.size(); k++) {
				size_t ei = kv.second[k];
				std::string in_l = kv.second.size() > 1 ? pre + std::to_string(k) : src;
				long ms = std::lround(evs[ei].t * 1000);
				labels[ei] = "fx" + std::to_string(ei);
				fc << "[" << in_l << "]aresample=48000,aformat=channel_layouts=stereo,adelay=" << ms << "|" << ms
				   << ",volume=" << fx3(evs[ei].vol) << "[" << labels[ei] << "];";
			}
		}
		fc << "[" << acur << "]aformat=channel_layouts=stereo[am];[am]";
		for (auto &l : labels)
			fc << "[" << l << "]";
		fc << "amix=inputs=" << labels.size() + 1 << ":normalize=0:duration=first,alimiter=limit=0.95[aout]";
	} else {
		fc << "[" << acur << "]anull[aout]";
	}

	out_name = (g_preview ? "preview_" : "clip_") + fmt + ".mp4";
	std::vector<std::vector<std::string>> encs_preview = {{"-c:v", "h264_nvenc", "-preset", "p1", "-cq", "28"},
							      {"-c:v", "libx264", "-preset", "ultrafast", "-crf", "28"}};
	std::vector<std::vector<std::string>> encs = {
		{"-c:v", "h264_nvenc", "-preset", "p6", "-tune", "hq", "-rc", "vbr", "-cq", "17", "-b:v", "0", "-maxrate", "40M",
		 "-bufsize", "60M", "-spatial-aq", "1", "-aq-strength", "8", "-profile:v", "high"},
		{"-c:v", "h264_amf", "-quality", "quality", "-rc", "cqp", "-qp_i", "19", "-qp_p", "21"},
		{"-c:v", "h264_qsv", "-global_quality", "20"},
		{"-c:v", "libx264", "-preset", "medium", "-crf", "17", "-profile:v", "high"}};
	if (g_preview)
		encs = encs_preview;
	{
		std::ofstream gf(dir / ("filtergraph_" + fmt + ".txt"), std::ios::binary);
		gf << fc.str();
	}
	for (auto &enc : encs) {
		std::vector<std::string> args = {"-y", "-hide_banner", "-loglevel", "error", "-i", path_utf8(in)};
		for (auto &x : vid_inputs) {
			args.push_back("-loop");
			args.push_back("1");
			args.push_back("-i");
			args.push_back(x);
		}
		for (auto &x : extra_inputs) {
			args.push_back("-i");
			args.push_back(x);
		}
		std::vector<std::string> mid = {"-filter_complex", fc.str(), "-map", "[vout]",
						"-map", "[aout]"};
		args.insert(args.end(), mid.begin(), mid.end());
		args.insert(args.end(), enc.begin(), enc.end());
		std::vector<std::string> tail = {"-pix_fmt", "yuv420p", "-r", "30", "-c:a", "aac", "-b:a", g_preview ? "128k" : "320k", "-ar", "48000",
						 "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709",
						 "-movflags", "+faststart", out_name};
		args.insert(args.end(), tail.begin(), tail.end());
		int rc = run(t.ffmpeg, args, dir, dir / ("ffmpeg_" + fmt + "_" + enc[1] + ".log"));
		g_encoders_tried.push_back(enc[1] + (rc == 0 ? ":ok" : ":fallo"));
		if (rc == 0 && fs::exists(dir / out_name) && fs::file_size(dir / out_name) > 1000) {
			logln("Render " + fmt + " (" + layout + ") con " + enc[1]);
			return true;
		}
	}
	logln("Render " + fmt + " falló con todos los codificadores; ver ffmpeg_" + fmt + ".log");
	return false;
}

// ---------------------------------------------------------------------------
// Texto para redes
// ---------------------------------------------------------------------------

// Título corto y con gancho: la frase completa más llamativa cerca del pico (3–7 palabras)
static std::string make_title(const std::vector<Word> &words, const Moment &m, const std::string &cat)
{
	struct Sent {
		std::string text;
		double t;
		int nw;
	};
	std::vector<Sent> sents;
	Sent cur{"", 0, 0};
	for (auto &w : words) {
		if (w.end < m.peak - 8 || w.start > m.peak + 5)
			continue;
		std::string t = trim(w.text);
		while (!t.empty() && (t[0] == '-' || t[0] == '"' || t[0] == '\''))
			t.erase(0, 1);
		while (!t.empty() && (t.back() == '"' || t.back() == '\''))
			t.pop_back();
		if (t.empty())
			continue;
		if (cur.nw == 0)
			cur.t = w.start;
		cur.text += (cur.text.empty() ? "" : " ") + t;
		cur.nw++;
		char last = t.back();
		if (last == '.' || last == '?' || last == '!' || cur.nw >= 9) {
			sents.push_back(cur);
			cur = {"", 0, 0};
		}
	}
	if (cur.nw)
		sents.push_back(cur);
	double best = -1e9;
	std::string pick;
	for (auto &st : sents) {
		if (st.nw < 2 || st.text.size() > 48)
			continue;
		double sc = 0;
		sc -= std::fabs(st.nw - 5) * 1.5;            // 3–7 palabras
		sc -= std::fabs(st.t - m.peak) * 0.6;        // cerca del momento fuerte
		if (st.text.find('?') != std::string::npos)
			sc += 3;
		if (st.text.find('!') != std::string::npos)
			sc += 4;
		// evitar repeticiones tipo "no, no, no"
		std::set<std::string> uniq;
		{
			std::istringstream is(st.text);
			std::string tok;
			while (is >> tok)
				uniq.insert(tok);
		}
		if ((int)uniq.size() * 2 < st.nw)
			sc -= 6;
		if (sc > best) {
			best = sc;
			pick = st.text;
		}
	}
	pick = trim(pick);
	while (!pick.empty() && (pick.back() == '.' || pick.back() == ','))
		pick.pop_back();
	if (pick.size() >= 8) {
		if ((unsigned char)pick[0] < 0x80)
			pick[0] = (char)std::toupper((unsigned char)pick[0]);
		return pick;
	}
	if (cat == "gaming")
		return "Este momento no lo vi venir";
	if (cat == "podcast" || cat == "interview")
		return "Lo que dijo aquí lo cambia todo";
	return "Momento destacado del directo";
}

static std::string fold_accents(const std::string &in)
{
	static const std::map<std::string, char> m = {{"á", 'a'}, {"é", 'e'}, {"í", 'i'}, {"ó", 'o'}, {"ú", 'u'},
						     {"ü", 'u'}, {"ñ", 'n'}, {"Á", 'a'}, {"É", 'e'}, {"Í", 'i'},
						     {"Ó", 'o'}, {"Ú", 'u'}, {"Ñ", 'n'}, {"ç", 'c'}, {"ã", 'a'},
						     {"õ", 'o'}, {"â", 'a'}, {"ê", 'e'}, {"ô", 'o'}, {"à", 'a'}};
	std::string out;
	for (size_t i = 0; i < in.size();) {
		bool hit = false;
		if ((unsigned char)in[i] >= 0x80 && i + 1 < in.size()) {
			auto it = m.find(in.substr(i, 2));
			if (it != m.end()) {
				out += it->second;
				i += 2;
				hit = true;
			}
		}
		if (!hit)
			out += in[i++];
	}
	return out;
}

static std::string slugify(const std::string &s0)
{
	std::string s = fold_accents(s0);
	std::string out;
	for (unsigned char c : s) {
		if (std::isalnum(c))
			out += (char)std::tolower(c);
		else if (!out.empty() && out.back() != '-')
			out += '-';
		if (out.size() >= 40)
			break;
	}
	while (!out.empty() && out.back() == '-')
		out.pop_back();
	return out.empty() ? "clip" : out;
}

// ---------------------------------------------------------------------------
// Biblioteca y galería
// ---------------------------------------------------------------------------

static std::string html_escape(const std::string &s)
{
	std::string o;
	for (char c : s) {
		switch (c) {
		case '<': o += "&lt;"; break;
		case '>': o += "&gt;"; break;
		case '&': o += "&amp;"; break;
		case '"': o += "&quot;"; break;
		default: o += c;
		}
	}
	return o;
}

static void update_library(const fs::path &outdir, const json &entry)
{
	fs::path lib = outdir / "library.json";
	json arr = json::array();
	if (fs::exists(lib)) {
		try {
			arr = json::parse(read_file(lib));
		} catch (...) {
			fs::copy_file(lib, outdir / "library.corrupt.json", fs::copy_options::overwrite_existing);
		}
	}
	json keep_arr = json::array();
	for (auto &c : arr)
		if (c.value("id", "") != entry.value("id", "") && fs::exists(outdir / "clips" / c.value("folder", "")))
			keep_arr.push_back(c);
	arr = keep_arr;
	arr.push_back(entry);
	fs::path tmp = outdir / "library.json.tmp";
	{
		std::ofstream f(tmp, std::ios::binary);
		f << arr.dump(2);
	}
	fs::rename(tmp, lib);

	// galería HTML local (abrir con doble clic)
	std::ostringstream h;
	h << "<!DOCTYPE html><html lang=\"es\"><head><meta charset=\"utf-8\"><title>PRO para OBS Studio — Biblioteca</title>"
	     "<style>body{font-family:Segoe UI,system-ui,sans-serif;background:#0f1115;color:#e8e8e8;margin:0;padding:24px}"
	     "h1{font-size:22px;margin:0 0 4px}p.sub{color:#9aa0a6;margin:0 0 20px}"
	     ".grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(260px,1fr));gap:18px}"
	     ".card{background:#1a1d24;border-radius:12px;padding:12px;display:flex;flex-direction:column;gap:8px}"
	     "video{width:100%;border-radius:8px;background:#000;max-height:460px}"
	     ".score{font-weight:700;font-size:13px;color:#ffd166}.t{font-weight:600}"
	     ".m{font-size:12px;color:#9aa0a6}.r{font-size:12px;color:#c7c7c7;margin:0;padding-left:16px}"
	     "button{background:#2d6cdf;color:#fff;border:0;border-radius:6px;padding:6px 10px;cursor:pointer}"
	     "a{color:#8ab4f8}</style></head><body><h1>PRO para OBS Studio</h1><p class=\"sub\">"
	  << arr.size()
	  << " clips · la puntuación es una estimación explicable, no una promesa de visualizaciones</p><div class=\"grid\">";
	for (auto it = arr.rbegin(); it != arr.rend(); ++it) {
		const json &c = *it;
		std::string folder = c.value("folder", "");
		std::string main = c["outputs"].size() ? c["outputs"][0].get<std::string>() : "";
		h << "<div class=\"card\">";
		if (!main.empty())
			h << "<video controls preload=\"metadata\" poster=\"clips/" << html_escape(folder) << "/thumb.jpg\" src=\"clips/"
			  << html_escape(folder) << "/" << html_escape(main) << "\"></video>";
		h << "<div class=\"score\">Puntuación " << c.value("score", 0) << "/100</div><div class=\"t\">"
		  << html_escape(c.value("title", "")) << "</div><div class=\"m\">" << html_escape(c.value("created", ""))
		  << " · " << html_escape(c.value("category", "")) << " · " << html_escape(c.value("trigger", ""))
		  << "</div><ul class=\"r\">";
		for (auto &r : c["reasons"])
			h << "<li>" << html_escape(r.value("explicacion", "")) << "</li>";
		std::string tags = c.value("hashtags", "");
		h << "</ul><div class=\"m\">" << html_escape(tags) << "</div><div>";
		for (auto &o : c["outputs"])
			h << "<a href=\"clips/" << html_escape(folder) << "/" << html_escape(o.get<std::string>()) << "\">"
			  << html_escape(o.get<std::string>()) << "</a> ";
		h << "</div><button onclick=\"navigator.clipboard.writeText(this.dataset.t)\" data-t=\""
		  << html_escape(c.value("title", "") + "\n\n" + c.value("description", "")) << "\">Copiar título y descripción</button></div>";
	}
	h << "</div></body></html>";
	std::ofstream f(outdir / "biblioteca.html", std::ios::binary);
	f << h.str();
}

// ---------------------------------------------------------------------------
// Programa principal
// ---------------------------------------------------------------------------

static void usage()
{
	std::cerr << "aivc-engine " << ENGINE_VERSION
		  << "\nUso: aivc-engine --input CLIP --outdir CARPETA [--formats 9x16,1x1,16x9] [--category gaming]\n"
		     "                   [--lang auto|es|en|pt] [--trigger manual|auto|hotkey|import] [--keep-temp]\n"
		     "                   [--max-clips N] [--edit '{\"zoom\":false,...}']\n"
		     "       aivc-engine --rerender CARPETA_DEL_CLIP   (vuelve a producir con meta.json → edit)\n"
		     "       aivc-engine --check   (comprueba herramientas y modelo)\n"
		     "       aivc-engine --download-model tiny|base|small|large-v3-turbo\n";
}

static std::vector<std::string> split(const std::string &s, char d)
{
	std::vector<std::string> out;
	std::stringstream ss(s);
	std::string x;
	while (std::getline(ss, x, d))
		if (!x.empty())
			out.push_back(x);
	return out;
}

#include "smart.hpp"
#include "scoring.hpp"
#include "events.hpp"

// Picos secundarios para zoom/impacto (tiempos del clip original)
static std::vector<double> find_punches(const std::vector<double> &e, double a, double b, double main_peak)
{
	std::vector<double> out = {main_peak};
	if (e.empty())
		return out;
	double floor_db = percentile(e, 0.2), loud_db = percentile(e, 0.97);
	double thr = floor_db + 0.75 * std::max(6.0, loud_db - floor_db);
	std::vector<std::pair<double, double>> cands;
	for (size_t i = 2; i + 2 < e.size(); i++) {
		double t = i * 0.1;
		if (t < a + 1 || t > b - 1)
			continue;
		if (e[i] >= thr && e[i] >= e[i - 1] && e[i] >= e[i + 1] && e[i] >= e[i - 2] && e[i] >= e[i + 2])
			cands.push_back({e[i], t});
	}
	std::sort(cands.rbegin(), cands.rend());
	for (auto &c : cands) {
		bool ok = true;
		for (double p : out)
			if (std::fabs(p - c.second) < 4.0)
				ok = false;
		if (ok)
			out.push_back(c.second);
		if (out.size() >= 3)
			break;
	}
	return out;
}

struct Analysis {
	fs::path input;
	double duration = 0;
	int sw = 1920, sh = 1080;
	std::vector<double> e;
	std::vector<double> laugh, music;
	std::vector<double> clip; // fracción de muestras saturadas por 100 ms
	std::vector<Word> words;
	std::string asr = "sin_modelo";
};

static json words_to_json(const std::vector<Word> &w)
{
	json a = json::array();
	for (auto &x : w)
		a.push_back({x.start, x.end, x.text});
	return a;
}

static std::vector<Word> words_from_json(const json &a)
{
	std::vector<Word> w;
	if (a.is_array())
		for (auto &x : a)
			if (x.is_array() && x.size() == 3)
				w.push_back({x[0].get<double>(), x[1].get<double>(), x[2].get<std::string>()});
	return w;
}

// Produce (o vuelve a producir) un clip en 'dir'. 'meta' trae datos previos (rerender) o vacío.
static bool produce_clip(const Tools &t, const Analysis &an, const fs::path &dir, Moment m, EditOpts ed,
			 const std::vector<std::string> &formats, const CategoryProfile &pr, json &meta)
{
	load_dfx(meta);
	double a = ed.start >= 0 ? std::clamp(ed.start, 0.0, an.duration) : m.start;
	double b = ed.end > 0 ? std::clamp(ed.end, a + 1.0, an.duration) : m.end;
	if (m.peak < a || m.peak > b)
		m.peak = (a + b) / 2;
	RenderPlan pl;
	pl.type = meta.value("type", "");
	pl.key = meta.value("id", path_utf8(dir.filename()));
	pl.keep = ed.trim_silence ? keep_segments(an.e, an.words, a, b) : std::vector<std::pair<double, double>>{{a, b}};
	double edited = 0;
	for (auto &k : pl.keep)
		edited += k.second - k.first;
	double keep_min = std::min(b - a, std::max(std::min(pr.min_len, b - a) * 0.6, std::max(g_len_min, 15.0) * 0.9));
	if (edited < keep_min) { // quitar silencios no puede dejar el clip demasiado corto
		logln("Recorte de silencios descartado (dejaría solo " + std::to_string(edited) + " s)");
		pl.keep = {{a, b}};
	}
	// Viral Moments Director: el recorte de silencios nunca se come un efecto que dirigiste
	if (!g_dfx.empty() && pl.keep.size() >= 1) {
		std::vector<std::pair<double, double>> ks = pl.keep;
		int added = 0;
		for (auto &f : g_dfx) {
			double s0 = std::max(a, f.t - 0.4), s1 = std::min(b, f.t + f.d + 0.4);
			if (s1 <= s0)
				continue;
			bool covered = false;
			for (auto &k : ks)
				if (k.first <= s0 && k.second >= s1)
					covered = true;
			if (!covered) {
				ks.push_back({s0, s1});
				added++;
			}
		}
		if (added) {
			std::sort(ks.begin(), ks.end());
			std::vector<std::pair<double, double>> mg;
			for (auto &k : ks) {
				if (!mg.empty() && k.first <= mg.back().second + 0.15)
					mg.back().second = std::max(mg.back().second, k.second);
				else
					mg.push_back(k);
			}
			pl.keep = mg;
			logln("Viral Moments Director: " + std::to_string(added) + " tramo(s) con efectos se conservan aunque haya silencio");
		}
	}
	// segmentos muy cortos: sin transiciones (xfade necesita > duración)
	bool short_seg = false;
	for (auto &k : pl.keep)
		if (k.second - k.first < 0.9)
			short_seg = true;
	double tdur = ed.transition_style == "suave" ? 0.45 : ed.transition_style == "gaming" ? 0.25 : 0.30;
	pl.td = (ed.transitions && pl.keep.size() > 1 && !short_seg) ? tdur : 0.0;
	pl.total = 0;
	for (size_t i = 0; i < pl.keep.size(); i++)
		pl.total += pl.keep[i].second - pl.keep[i].first - (i + 1 < pl.keep.size() ? pl.td : 0);
	for (double p : find_punches(an.e, a, b, m.peak)) {
		bool inside = false;
		double te = map_time(p, pl.keep, inside, pl.td);
		if (inside) {
			pl.punches.push_back(te);
			if (p == m.peak)
				pl.main_peak = te;
		}
	}
	logln("Corte " + fx3(a) + "–" + fx3(b) + " s, " + std::to_string(pl.keep.size()) + " segmentos, " +
	      std::to_string(pl.punches.size()) + " picos, duración final " + fx3(pl.total) + " s");

	// rostro (caché por rango)
	bool need_faces = ed.layout == "auto" || ed.layout == "face" || ed.layout == "split" || ed.layout == "circle";
	if (need_faces) {
		json fj;
		fs::path fcache = dir / "faces.json";
		if (fs::exists(fcache)) {
			try {
				fj = json::parse(read_file(fcache));
			} catch (...) {
			}
		}
		if (fj.is_object() && std::fabs(fj.value("a", -1.0) - a) < 0.01 && std::fabs(fj.value("b", -1.0) - b) < 0.01) {
			pl.faces.layout = fj.value("layout", "blur");
			pl.faces.reason = fj.value("reason", "");
			pl.faces.found_ratio = fj.value("found_ratio", 0.0);
			pl.faces.cam_x = fj.value("cam_x", 0.0);
			pl.faces.cam_y = fj.value("cam_y", 0.0);
			pl.faces.cam_w = fj.value("cam_w", 0.0);
			pl.faces.cam_h = fj.value("cam_h", 0.0);
			pl.faces.face_cx = fj.value("face_cx", 0.5);
			pl.faces.face_cy = fj.value("face_cy", 0.5);
			pl.faces.face_w = fj.value("face_w", 0.0);
			pl.faces.ov_x = fj.value("ov_x", 0.0);
			pl.faces.ov_y = fj.value("ov_y", 0.0);
			pl.faces.ov_w = fj.value("ov_w", 0.0);
			pl.faces.ov_h = fj.value("ov_h", 0.0);
			for (auto &s : fj["samples"])
				pl.faces.samples.push_back({s[0].get<double>(), s[1].get<int>() != 0, s[2].get<double>(),
							    s[3].get<double>(), s[4].get<double>(), s[5].get<double>()});
		} else {
			auto f0 = std::chrono::steady_clock::now();
			pl.faces = analyze_faces(t.ffmpeg, an.input, a, b, an.sw, an.sh, dir);
			json samples = json::array();
			for (auto &s : pl.faces.samples)
				samples.push_back({s.t, s.found ? 1 : 0, s.cx, s.cy, s.fw, s.fh});
			fj = {{"a", a},
			      {"b", b},
			      {"layout", pl.faces.layout},
			      {"reason", pl.faces.reason},
			      {"found_ratio", pl.faces.found_ratio},
			      {"cam_x", pl.faces.cam_x},
			      {"cam_y", pl.faces.cam_y},
			      {"cam_w", pl.faces.cam_w},
			      {"cam_h", pl.faces.cam_h},
			      {"face_cx", pl.faces.face_cx},
			      {"face_cy", pl.faces.face_cy},
			      {"face_w", pl.faces.face_w},
			      {"ov_x", pl.faces.ov_x},
			      {"ov_y", pl.faces.ov_y},
			      {"ov_w", pl.faces.ov_w},
			      {"ov_h", pl.faces.ov_h},
			      {"samples", samples}};
			std::ofstream(fcache, std::ios::binary) << fj.dump();
			double fsec = std::chrono::duration<double>(std::chrono::steady_clock::now() - f0).count();
			logln("Rostros: " + std::to_string(pl.faces.samples.size()) + " fotogramas, " +
			      std::to_string((int)std::lround(pl.faces.found_ratio * 100)) + " % con rostro → " +
			      pl.faces.layout + " (" + pl.faces.reason + ") en " + fx3(fsec) + " s");
		}
		pl.track_x = smooth_track(pl.faces);
	}

	// texto
	std::string title = meta.value("title", "");
	if (title.empty()) {
		int tyi = 4;
		for (int k = 0; k < 5; k++)
			if (meta.value("type", "") == TYPES[k].type)
				tyi = k;
		title = make_title_v2(an.words, m.start, m.end, m.peak, tyi, library_titles(dir.parent_path().parent_path(), meta.value("id", "")),
				      meta.value("id", ""));
	}
	std::string hook = ed.hook_text.empty() ? title : ed.hook_text;
	fs::path sfx_dir;
	try {
		sfx_dir = ensure_sfx(exe_dir() / "sfx");
	} catch (...) { // carpeta del programa sin permiso de escritura
		sfx_dir = ensure_sfx(fs::temp_directory_path() / "aivc-sfx");
	}

	json outputs = json::array(), layouts = json::object();
	for (auto &fmt : formats) {
		int W = fmt == "16x9" ? 1920 : 1080, H = fmt == "16x9" ? 1080 : (fmt == "1x1" ? 1080 : 1920);
		if (g_preview) {
			W /= 2;
			H /= 2;
		}
		std::string lay = ed.layout == "auto" ? pl.faces.layout : ed.layout;
		if (fmt != "9x16" && lay == "split")
			lay = "blur";
		std::vector<Word> cap_words = ed.caption_lines.empty() ? an.words : words_from_captions(ed.caption_lines);
		bool subs = write_ass(dir / ("subs_" + fmt + ".ass"), cap_words, pl.keep, W, H, ed, hook, lay, pl.td);
		std::string name, used;
		if (render_format(t, an.input, dir, fmt, pl, ed, subs, an.sw, an.sh, sfx_dir, name, used)) {
			outputs.push_back(name);
			layouts[fmt] = used;
		}
	}
	if (!outputs.empty()) {
		double tt = pl.main_peak >= 0 ? std::max(0.0, pl.main_peak - 0.3) : pl.total / 2;
		run(t.ffmpeg, {"-y", "-hide_banner", "-loglevel", "error", "-ss", fx3(tt), "-i", outputs[0].get<std::string>(),
			       "-frames:v", "1", "-q:v", "3", "thumb.jpg"},
		    dir, dir / "ffmpeg_thumb.log");
	}

	std::string transcript_txt;
	for (auto &w : an.words)
		if (w.start >= a && w.end <= b)
			transcript_txt += (transcript_txt.empty() ? "" : " ") + w.text;
	std::string hashtags = meta.value("hashtags", "");
	if (hashtags.empty()) {
		for (auto &h : pr.hashtags)
			hashtags += h + " ";
		hashtags += "#viral #shorts";
	}
	std::string description = meta.value("description", "");
	if (description.empty()) {
		description = transcript_txt.size() > 180 ? transcript_txt.substr(0, 177) + "..." : transcript_txt;
		if (!description.empty())
			description += "\n\n";
		description += hashtags;
	}
	ed.start = a;
	ed.end = b;
	meta["title"] = title;
	meta["description"] = description;
	meta["hashtags"] = hashtags;
	meta["transcript"] = transcript_txt;
	meta["moment"] = {{"start", a}, {"end", b}, {"peak", m.peak}};
	meta["segments"] = pl.keep;
	meta["duration_final"] = pl.total;
	meta["outputs"] = outputs;
	meta["layouts"] = layouts;
	meta["face"] = {{"layout", pl.faces.layout}, {"reason", pl.faces.reason}, {"found_ratio", pl.faces.found_ratio}};
	meta["edit"] = ed.to_json();
	meta["formats"] = formats;
	meta["source_duration"] = an.duration;
	meta["encoders_tried"] = g_encoders_tried;
	meta["engine_version"] = ENGINE_VERSION;
	meta["updated"] = now_stamp("%Y-%m-%d %H:%M:%S");
	if (!meta.contains("publish"))
		meta["publish"] = json::object();
	std::ofstream(dir / "words.json", std::ios::binary) << words_to_json(an.words).dump();
	return !outputs.empty();
}

static bool load_energy(const Tools &t, Analysis &an, const fs::path &work)
{
	fs::path wav = work / "audio16k.wav";
	if (run(t.ffmpeg, {"-y", "-hide_banner", "-loglevel", "error", "-i", path_utf8(an.input), "-vn", "-ac", "1", "-ar",
			   "16000", "-c:a", "pcm_s16le", path_utf8(wav)},
		{}, work / "ffmpeg_audio.log") != 0)
		return false;
	int rate = 16000;
	auto pcm = read_wav_s16_mono(wav, rate);
	an.e = energy_frames(pcm, rate);
	audio_rhythm(pcm, rate, an.e.size(), an.laugh, an.music);
	an.clip.assign(an.e.size(), 0.0);
	size_t hop = (size_t)rate / 10;
	for (size_t i = 0; i < an.clip.size(); i++) {
		size_t c = 0;
		for (size_t k = i * hop; k < std::min(pcm.size(), (i + 1) * hop); k++)
			if (std::fabs(pcm[k]) >= 0.985f)
				c++;
		an.clip[i] = (double)c / std::max<size_t>(1, hop);
	}
	return true;
}

static void write_meta(const fs::path &dir, const json &meta)
{
	fs::path tmp = dir / "meta.json.tmp";
	{
		std::ofstream f(tmp, std::ios::binary);
		f << meta.dump(2);
	}
	std::error_code ec;
	fs::rename(tmp, dir / "meta.json", ec);
	if (ec) {
		fs::remove(dir / "meta.json", ec);
		fs::rename(tmp, dir / "meta.json", ec);
	}
}

// Guarda solo el tramo útil del original (momento ± 15 s) dentro de la carpeta del clip y
// rebasa todos los tiempos, para que la captura continua no llene el disco.
static void trim_source(const Tools &t, const fs::path &dir, json &meta, double dur)
{
	double a = meta["moment"].value("start", 0.0), b = meta["moment"].value("end", dur);
	double off = std::max(0.0, a - 15.0), len = std::min(dur, b + 15.0) - off;
	std::vector<std::vector<std::string>> encs = {{"-c:v", "h264_nvenc", "-preset", "p1", "-cq", "20"},
						      {"-c:v", "h264_amf", "-quality", "speed"},
						      {"-c:v", "h264_qsv"},
						      {"-c:v", "libx264", "-preset", "ultrafast", "-crf", "20"}};
	bool ok = false;
	for (auto &enc : encs) {
		std::vector<std::string> args = {"-y", "-hide_banner", "-loglevel", "error", "-ss", fx3(off), "-i",
						 meta.value("source_clip", ""), "-t", fx3(len)};
		args.insert(args.end(), enc.begin(), enc.end());
		std::vector<std::string> tail = {"-c:a", "aac", "-b:a", "192k", "source.mp4"};
		args.insert(args.end(), tail.begin(), tail.end());
		if (run(t.ffmpeg, args, dir, dir / "ffmpeg_source.log") == 0 && fs::exists(dir / "source.mp4")) {
			ok = true;
			break;
		}
	}
	if (!ok) {
		logln("No se pudo guardar el tramo original; se conserva el archivo completo");
		return;
	}
	auto sh = [&](json &v) {
		if (v.is_number())
			v = std::max(0.0, v.get<double>() - off);
	};
	sh(meta["moment"]["start"]);
	sh(meta["moment"]["end"]);
	sh(meta["moment"]["peak"]);
	for (auto &sg : meta["segments"])
		for (auto &x : sg)
			sh(x);
	if (meta["edit"].value("start", -1.0) >= 0)
		sh(meta["edit"]["start"]);
	if (meta["edit"].value("end", -1.0) > 0)
		sh(meta["edit"]["end"]);
	meta["source_clip"] = path_utf8(dir / "source.mp4");
	meta["source_duration"] = len;
	meta["source_offset"] = off;
	try {
		json w = json::parse(read_file(dir / "words.json")), w2 = json::array();
		for (auto &x : w)
			if (x[0].get<double>() >= off && x[1].get<double>() <= off + len)
				w2.push_back({x[0].get<double>() - off, x[1].get<double>() - off, x[2]});
		std::ofstream(dir / "words.json", std::ios::binary) << w2.dump();
	} catch (...) {
	}
	std::error_code ec;
	fs::remove(dir / "faces.json", ec); // se recalcula con los nuevos tiempos
	logln("Tramo original guardado: " + fx3(off) + " s + " + fx3(len) + " s → source.mp4");
}

// Exporta los vídeos finales a la carpeta de exportados con el título de la IA como nombre,
// junto a su ficha .json/.txt. El proyecto (miniatura, subtítulos, registros) se queda en su carpeta.
// ---------------------------------------------------------------------------
// Almacenamiento compartido (%LOCALAPPDATA%\AIViralClips\storage.json): carpeta de másteres y si se guardan
// ---------------------------------------------------------------------------
static fs::path engine_data_dir()
{
#ifdef _WIN32
	const wchar_t *la = _wgetenv(L"LOCALAPPDATA");
	if (la && *la)
		return fs::path(la) / L"AIViralClips";
#endif
	const char *h = std::getenv("HOME");
	return fs::path(h ? h : "/tmp") / ".aiviralclips";
}
static json engine_storage()
{
	try {
		return json::parse(read_file(aivc::storage_file(engine_data_dir())));
	} catch (...) {
		return json::object();
	}
}
static fs::path g_masterdir_override;
static fs::path masters_root(const fs::path &clips_root)
{
	if (!g_masterdir_override.empty())
		return g_masterdir_override;
	json st = engine_storage();
	std::string m = st.value("masters", "");
	return m.empty() ? clips_root / "Masters" : aivc::from_utf8(m);
}
static bool keep_masters()
{
	return engine_storage().value("keep_masters", true);
}

// ancho, alto, fps, bytes y duración medidos con ffprobe (no supuestos)
static json probe_file_info(const Tools &t, const fs::path &f, const fs::path &tmp)
{
	json info = {{"bytes", 0}};
	std::error_code ec;
	if (!fs::exists(f, ec))
		return info;
	info["bytes"] = (long long)fs::file_size(f, ec);
	fs::path out = tmp / "probe_info.json";
	if (run(t.ffprobe, {"-v", "error", "-select_streams", "v:0", "-show_entries", "stream=width,height,r_frame_rate:format=duration,bit_rate",
			    "-of", "json", path_utf8(f)},
		{}, out) == 0) {
		try {
			std::string txt = read_file(out);
			size_t p = txt.find('{');
			json j = json::parse(p == std::string::npos ? txt : txt.substr(p));
			auto &st = j["streams"][0];
			info["width"] = st.value("width", 0);
			info["height"] = st.value("height", 0);
			std::string fr = st.value("r_frame_rate", "0/1");
			double num = std::atof(fr.c_str()), den = fr.find('/') != std::string::npos ? std::atof(fr.c_str() + fr.find('/') + 1) : 1;
			info["fps"] = den > 0 ? std::round(num / den * 100) / 100 : 0;
			info["duration"] = std::atof(j["format"].value("duration", "0").c_str());
			info["kbps"] = std::atof(j["format"].value("bit_rate", "0").c_str()) / 1000.0;
		} catch (...) {
		}
	}
	fs::remove(out, ec);
	return info;
}

// enlace duro (no ocupa espacio extra) o copia si no se puede (otro disco)
static bool link_or_copy(const fs::path &from, const fs::path &to, bool &linked, std::string &err)
{
	std::error_code ec;
	fs::remove(to, ec);
	fs::create_hard_link(from, to, ec);
	if (!ec) {
		linked = true;
		return true;
	}
	linked = false;
	fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
	if (ec) {
		err = ec.message();
		return false;
	}
	return true;
}

// Tras producir: el render pasa a ser el máster del clip (alta calidad, en su carpeta) y el vídeo exportado
// con el título de la IA es un enlace a ese máster (perfil «Original»). Sin másteres, se mueve como antes.
static bool export_outputs(const fs::path &dir, json &meta, const fs::path &exportdir)
{
	if (exportdir.empty())
		return true;
	std::string err;
	if (!aivc::writable_dir(exportdir, err)) {
		meta["export_error"] = err + " (" + path_utf8(exportdir) + ")";
		logln("Exportar: " + meta["export_error"].get<std::string>());
		return false;
	}
	Tools t = find_tools();
	std::string id = meta.value("id", "");
	bool masters = keep_masters();
	fs::path mdir = masters_root(dir.parent_path().parent_path()) / aivc::from_utf8(id);
	if (masters && !aivc::writable_dir(mdir, err)) {
		logln("Carpeta de másteres no disponible (" + err + "); se exporta sin máster");
		masters = false;
	}
	std::string base0 = aivc::safe_base(meta.value("title", ""), aivc::fallback_base(meta.value("created", ""), id));
	std::string base = aivc::unique_base(exportdir, base0, "", id);
	json old = meta.value("files", json::object()), files = json::object(), mfiles = json::object(), info = json::object();
	json old_masters = meta.value("masters", json::object());
	meta["project_dir"] = path_utf8(dir);
	auto outs = meta.value("outputs", json::array());
	bool ok = true;
	for (size_t i = 0; i < outs.size(); i++) {
		std::string name = outs[i].get<std::string>(); // clip_<fmt>.mp4
		std::string fmt = name.substr(5, name.size() - 9);
		fs::path target = exportdir / aivc::from_utf8(base + (i == 0 ? "" : "_" + fmt) + ".mp4");
		if (old.contains(fmt)) { // versión anterior de este mismo clip con otro nombre
			fs::path prev = aivc::from_utf8(old[fmt].get<std::string>());
			if (prev != target)
				aivc::remove_with_sidecars(prev);
		}
		if (masters) {
			fs::path mf = mdir / aivc::from_utf8("master_" + fmt + ".mp4");
			if (!aivc::move_file(dir / name, mf, err)) {
				meta["export_error"] = "No se pudo guardar el máster " + path_utf8(mf) + ": " + err;
				logln(meta["export_error"].get<std::string>());
				ok = false;
				continue;
			}
			mfiles[fmt] = path_utf8(mf);
			info[fmt] = probe_file_info(t, mf, dir);
			bool linked = false;
			{ // la versión anterior de ESTE clip con el mismo nombre se sustituye (en Windows un enlace duro no sobrescribe)
				std::error_code ec;
				if (old.contains(fmt) && aivc::from_utf8(old[fmt].get<std::string>()) == target && fs::exists(target, ec))
					fs::remove(target, ec);
			}
			if (!link_or_copy(mf, target, linked, err)) {
				meta["export_error"] = "No se pudo guardar " + path_utf8(target) + ": " + err;
				logln(meta["export_error"].get<std::string>());
				ok = false;
				continue;
			}
			info[fmt]["linked_to_master"] = linked;
		} else {
			if (!aivc::move_file(dir / name, target, err)) {
				meta["export_error"] = "No se pudo guardar " + path_utf8(target) + ": " + err;
				logln(meta["export_error"].get<std::string>());
				ok = false;
				continue;
			}
			info[fmt] = probe_file_info(t, target, dir);
		}
		files[fmt] = path_utf8(target);
		info[fmt]["profile"] = "original";
		aivc::write_sidecars(target, meta, fmt);
	}
	for (auto &[fmt, v] : old.items()) // formatos que ya no se producen
		if (!files.contains(fmt))
			aivc::remove_with_sidecars(aivc::from_utf8(v.get<std::string>()));
	for (auto &[fmt, v] : old_masters.items())
		if (!mfiles.contains(fmt)) {
			std::error_code ec;
			fs::remove(aivc::from_utf8(v.get<std::string>()), ec);
		}
	meta["files"] = files;
	meta["files_info"] = info;
	if (masters)
		meta["masters"] = mfiles;
	else
		meta.erase("masters");
	meta["file_base"] = base;
	meta["export_dir"] = path_utf8(exportdir);
	if (ok) {
		meta.erase("export_error");
		logln("Exportado como " + base + ".mp4 en " + path_utf8(exportdir) + (masters ? " (máster en " + path_utf8(mdir) + ")" : ""));
	}
	return ok;
}

// ---------------------------------------------------------------------------
// Exportar con un perfil (TikTok, Reels, Shorts, personalizado) a partir del máster, sin volver a procesar
// ---------------------------------------------------------------------------
static int export_profile_main(const fs::path &dir0, const json &prof, const std::string &fmt_req)
{
	fs::path dir = fs::absolute(dir0);
	json meta;
	try {
		meta = json::parse(read_file(dir / "meta.json"));
	} catch (...) {
		std::cerr << "meta.json ilegible\n";
		return 2;
	}
	g_log.open(dir / "engine.log", std::ios::app);
	Tools t = find_tools();
	std::string fmt = fmt_req.empty() ? (meta.value("formats", json::array()).empty() ? "9x16" : meta["formats"][0].get<std::string>()) : fmt_req;
	fs::path src;
	if (meta.contains("masters") && meta["masters"].contains(fmt))
		src = aivc::from_utf8(meta["masters"][fmt].get<std::string>());
	if (src.empty() || !fs::exists(src)) { // sin máster: desde el vídeo exportado
		if (meta.contains("files") && meta["files"].contains(fmt))
			src = aivc::from_utf8(meta["files"][fmt].get<std::string>());
	}
	if (src.empty() || !fs::exists(src)) {
		logln("Exportar con perfil: no hay máster ni vídeo de " + fmt);
		std::cout << "sin_fuente\n";
		return 3;
	}
	std::string pid = prof.value("id", "personalizado"), pname = prof.value("name", pid);
	int W = prof.value("width", 1080), H = prof.value("height", 1920);
	double fps = prof.value("fps", 30.0);
	int vk = prof.value("video_kbps", 0), mk = prof.value("max_kbps", 0), ak = prof.value("audio_kbps", 192);
	int quality = prof.value("quality", 20); // calidad constante si no hay bitrate fijo
	double max_mb = prof.value("max_mb", 0.0);
	json srcinfo = probe_file_info(t, src, dir);
	double dur = srcinfo.value("duration", 0.0);
	if (max_mb > 0 && dur > 0) { // ajustar el bitrate para no pasar del tamaño máximo
		int fit = (int)(max_mb * 8192.0 / dur * 0.94) - ak;
		if (fit > 300 && (vk == 0 || fit < vk))
			vk = fit;
	}
	double sfps = srcinfo.value("fps", 30.0);
	if (fps > sfps + 0.5)
		fps = sfps; // no se inventan fotogramas
	std::string folder = prof.value("folder", "");
	fs::path outdir = folder.empty() ? aivc::from_utf8(meta.value("export_dir", path_utf8(dir.parent_path().parent_path() / "Exportados"))) : aivc::from_utf8(folder);
	std::string err;
	if (!aivc::writable_dir(outdir, err)) {
		logln("Exportar con perfil: " + err);
		std::cout << "sin_carpeta\n";
		return 4;
	}
	std::string slug = aivc::safe_base(pid, "perfil");
	std::string base0 = aivc::safe_base(meta.value("title", ""), aivc::fallback_base(meta.value("created", ""), meta.value("id", "")));
	std::string suffix = "_" + slug;
	std::string base = aivc::unique_base(outdir, base0, suffix, meta.value("id", ""));
	fs::path target = outdir / aivc::from_utf8(base + suffix + ".mp4");
	// encuadre: misma relación → escalar; distinta → recortar al centro (un reencuadre real exige volver a producir)
	std::string vf = "scale=" + std::to_string(W) + ":" + std::to_string(H) + ":force_original_aspect_ratio=increase:flags=lanczos,crop=" +
			 std::to_string(W) + ":" + std::to_string(H) + ",setsar=1,fps=" + fx3(fps) + ",format=yuv420p";
	std::vector<std::vector<std::string>> encs;
	if (vk > 0) {
		std::string b = std::to_string(vk) + "k", m = std::to_string(mk > 0 ? mk : (int)(vk * 1.5)) + "k", buf = std::to_string(vk * 2) + "k";
		encs = {{"-c:v", "h264_nvenc", "-preset", "p6", "-rc", "vbr", "-b:v", b, "-maxrate", m, "-bufsize", buf, "-profile:v", "high"},
			{"-c:v", "h264_amf", "-rc", "vbr_peak", "-b:v", b, "-maxrate", m},
			{"-c:v", "h264_qsv", "-b:v", b, "-maxrate", m},
			{"-c:v", "libx264", "-preset", "medium", "-b:v", b, "-maxrate", m, "-bufsize", buf, "-profile:v", "high"}};
	} else {
		std::string q = std::to_string(quality);
		encs = {{"-c:v", "h264_nvenc", "-preset", "p6", "-rc", "vbr", "-cq", q, "-b:v", "0", "-profile:v", "high"},
			{"-c:v", "h264_amf", "-rc", "cqp", "-qp_i", q, "-qp_p", std::to_string(quality + 2)},
			{"-c:v", "h264_qsv", "-global_quality", q},
			{"-c:v", "libx264", "-preset", "medium", "-crf", q, "-profile:v", "high"}};
	}
	int gop = std::max(1, (int)std::lround(fps / 2)); // GOP de medio segundo, como piden YouTube e Instagram
	bool done = false;
	for (auto &enc : encs) {
		std::vector<std::string> args = {"-y", "-hide_banner", "-loglevel", "error", "-i", path_utf8(src), "-vf", vf};
		args.insert(args.end(), enc.begin(), enc.end());
		std::vector<std::string> tail = {"-g", std::to_string(gop), "-bf", "2", "-c:a", "aac", "-b:a", std::to_string(ak) + "k", "-ar", "48000",
						 "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709", "-movflags", "+faststart",
						 path_utf8(target)};
		args.insert(args.end(), tail.begin(), tail.end());
		if (run(t.ffmpeg, args, dir, dir / ("ffmpeg_export_" + slug + ".log")) == 0 && fs::exists(target) && fs::file_size(target) > 1000) {
			done = true;
			logln("Exportado con perfil «" + pname + "» (" + enc[1] + "): " + path_utf8(target));
			break;
		}
	}
	if (!done) {
		logln("Exportar con perfil «" + pname + "» falló; ver ffmpeg_export_" + slug + ".log");
		return 5;
	}
	json info = probe_file_info(t, target, dir);
	json exps = meta.value("exports", json::array()), keep = json::array();
	for (auto &e : exps) { // sustituir la exportación anterior del mismo perfil
		if (e.value("profile", "") == pid && e.value("format", "") == fmt) {
			fs::path old = aivc::from_utf8(e.value("path", ""));
			if (old != target)
				aivc::remove_with_sidecars(old);
			continue;
		}
		keep.push_back(e);
	}
	info["profile"] = pid;
	info["profile_name"] = pname;
	info["format"] = fmt;
	info["path"] = path_utf8(target);
	info["at"] = now_stamp("%Y-%m-%d %H:%M:%S");
	keep.push_back(info);
	meta["exports"] = keep;
	aivc::write_sidecars(target, meta, fmt, pid);
	write_meta(dir, meta);
	std::cout << path_utf8(target) << "\n";
	return 0;
}

#include "react.hpp"
#include "master.hpp"

static int rerender_main(const fs::path &dir0, bool preview = false, const json &edit_override = json())
{
	fs::path dir = fs::absolute(dir0);
	json meta;
	try {
		meta = json::parse(read_file(dir / "meta.json"));
	} catch (...) {
		std::cerr << "meta.json ilegible en " << path_utf8(dir) << "\n";
		return 2;
	}
	const json original = meta; // la vista previa no cambia la ficha del clip
	g_preview = preview;
	g_log.open(dir / "engine.log", std::ios::app);
	logln(std::string("aivc-engine ") + ENGINE_VERSION + (preview ? " · vista previa de " : " · re-producción de ") + path_utf8(dir));
	if (!preview) {
		meta["status"] = "procesando";
		write_meta(dir, meta);
	}
	Tools t = find_tools();
	Analysis an;
	an.input = utf8_path(meta.value("source_clip", ""));
	if (!fs::exists(an.input)) {
		logln("El vídeo original ya no existe: " + path_utf8(an.input));
		if (!preview) {
			meta["status"] = "error";
			meta["error"] = "Falta el vídeo original";
			write_meta(dir, meta);
		}
		return 3;
	}
	an.duration = probe_duration(t, an.input, dir, an.sw, an.sh);
	if (!load_energy(t, an, dir)) {
		if (!preview) {
			meta["status"] = "error";
			write_meta(dir, meta);
		}
		return 4;
	}
	try {
		an.words = words_from_json(json::parse(read_file(dir / "words.json")));
	} catch (...) {
		an.words = parse_whisper_json(dir / "transcript.json");
	}
	EditOpts ed;
	ed.from_json(meta.value("edit", json::object()));
	if (edit_override.is_object())
		ed.from_json(edit_override);
	if (edit_override.is_object())
		meta["edit"] = ed.to_json();
	Moment m;
	m.start = meta["moment"].value("start", 0.0);
	m.end = meta["moment"].value("end", an.duration);
	m.peak = meta["moment"].value("peak", (m.start + m.end) / 2);
	std::vector<std::string> formats = meta.value("formats", std::vector<std::string>{"9x16"});
	if (preview && formats.size() > 1)
		formats.resize(1);
	auto t0 = std::chrono::steady_clock::now();
	bool ok = produce_clip(t, an, dir, m, ed, formats, profile_for(meta.value("category", "gaming")), meta);
	std::error_code ec;
	fs::remove(dir / "audio16k.wav", ec);
	fs::remove(dir / "probe.json", ec);
	if (preview) {
		json out = original;
		out["preview"] = {{"file", "preview_" + formats[0] + ".mp4"}, {"at", now_stamp("%Y-%m-%d %H:%M:%S")}, {"ok", ok},
				  {"seconds", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count()}};
		write_meta(dir, out);
		logln(ok ? "Vista previa lista" : "Vista previa falló");
		std::cout << (ok ? "preview_" + formats[0] + ".mp4" : "error") << "\n";
		return ok ? 0 : 5;
	}
	if (ok) {
		std::string ed_dir = meta.value("export_dir", "");
		fs::path xd = ed_dir.empty() ? dir.parent_path().parent_path() / "Exportados" : utf8_path(ed_dir);
		ok = export_outputs(dir, meta, xd);
		if (meta.contains("exports")) // las exportaciones con perfil se hicieron con el máster anterior
			for (auto &e : meta["exports"])
				e["stale"] = true;
	}
	meta["processing_seconds"] = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	meta["status"] = ok ? "listo" : "error";
	write_meta(dir, meta);
	update_library(dir.parent_path().parent_path(), meta);
	logln(ok ? "Re-producción lista" : "Re-producción falló");
	return ok ? 0 : 5;
}

// ---------------------------------------------------------------------------
// Repuntuar la biblioteca (v2) sin tocar las grabaciones: usa source.mp4 y words.json de cada proyecto.
// Sin --apply solo informa. Con --apply guarda una copia meta.v1.json y actualiza puntuación, razones,
// tipo de los clips manuales y los títulos genéricos (renombrando el vídeo exportado y sus fichas).
// ---------------------------------------------------------------------------
static void rename_exports(json &meta, const std::string &new_title)
{
	std::string id = meta.value("id", "");
	json files = meta.value("files", json::object()), out = json::object();
	auto formats = meta.value("formats", json::array());
	std::string base_used;
	for (auto &[fmt, v] : files.items()) {
		fs::path cur = aivc::from_utf8(v.get<std::string>());
		if (!fs::exists(cur)) {
			out[fmt] = v;
			continue;
		}
		bool first = !formats.empty() && formats[0].get<std::string>() == fmt;
		std::string suffix = first ? "" : "_" + fmt;
		std::string base0 = aivc::safe_base(new_title, aivc::fallback_base(meta.value("created", ""), id));
		std::string base = aivc::unique_base(cur.parent_path(), base0, suffix, id);
		fs::path target = cur.parent_path() / aivc::from_utf8(base + suffix + ".mp4");
		std::string err;
		if (target != cur && !aivc::move_with_sidecars(cur, target, err)) {
			logln("No se pudo renombrar " + path_utf8(cur) + ": " + err);
			out[fmt] = v;
			continue;
		}
		out[fmt] = path_utf8(target);
		if (first)
			base_used = base;
	}
	meta["files"] = out;
	if (!base_used.empty())
		meta["file_base"] = base_used;
	for (auto &[fmt, v] : out.items()) {
		fs::path f = aivc::from_utf8(v.get<std::string>());
		if (fs::exists(f))
			aivc::write_sidecars(f, meta, fmt);
	}
}

static int rescore_main(const fs::path &root0, bool apply)
{
	fs::path root = fs::absolute(root0);
	Tools t = find_tools();
	fs::path work = root / "clips" / "_rescore_tmp";
	std::error_code ec;
	fs::create_directories(work, ec);
	g_log.open(root / "rescore.log", std::ios::app);
	logln(std::string("aivc-engine ") + ENGINE_VERSION + " · repuntuar biblioteca " + path_utf8(root) + (apply ? " (aplicar)" : " (solo informe)"));
	struct Item {
		fs::path dir;
		json meta;
		Analysis an;
		Features F;
		std::vector<double> mraw, luma;
		bool src = false;
		double floor = 0, loud = 0;
	};
	std::vector<Item> items;
	for (auto &d : fs::directory_iterator(root / "clips", ec)) {
		std::string name = path_utf8(d.path().filename());
		if (!d.is_directory() || name == "_papelera" || name == "_rescore_tmp" || (name.size() > 4 && name.substr(name.size() - 4) == "_tmp"))
			continue;
		Item it;
		it.dir = d.path();
		try {
			it.meta = json::parse(read_file(d.path() / "meta.json"));
		} catch (...) {
			continue;
		}
		items.push_back(std::move(it));
	}
	std::sort(items.begin(), items.end(), [](const Item &x, const Item &y) { return x.meta.value("id", "") < y.meta.value("id", ""); });
	// títulos usados (para no repetir) y repetidos
	std::map<std::string, int> title_count;
	for (auto &it : items)
		title_count[title_key(it.meta.value("title", ""))]++;
	std::set<std::string> used;
	for (auto &[k, c] : title_count)
		used.insert(k);

	// 1ª pasada: análisis de audio y vídeo de cada source.mp4
	std::map<std::string, std::vector<double>> day_floor, day_loud;
	int k = 0;
	for (auto &it : items) {
		k++;
		fs::path src = it.dir / "source.mp4";
		if (!fs::exists(src)) { // clips manuales: su fuente es la grabación del búfer (no se toca)
			fs::path sc = aivc::from_utf8(it.meta.value("source_clip", ""));
			if (!sc.empty() && fs::exists(sc))
				src = sc;
		}
		try {
			it.an.words = words_from_json(json::parse(read_file(it.dir / "words.json")));
		} catch (...) {
		}
		it.an.asr = it.meta.value("asr", "sin_modelo");
		if (!fs::exists(src))
			continue;
		it.an.input = src;
		it.an.duration = probe_duration(t, src, work, it.an.sw, it.an.sh);
		if (it.an.duration <= 0.5 || !load_energy(t, it.an, work))
			continue;
		it.F.e = it.an.e;
		it.F.laugh = it.an.laugh;
		it.F.music = it.an.music;
		it.F.motion = video_motion(t.ffmpeg, src, it.an.duration, work, it.an.e.size(), &it.mraw, &it.luma);
		it.src = true;
		it.floor = percentile(it.an.e, 0.2);
		it.loud = percentile(it.an.e, 0.97);
		std::string day = it.meta.value("id", "").substr(0, 8);
		day_floor[day].push_back(it.floor);
		day_loud[day].push_back(it.loud);
		std::cout << "analizado " << k << "/" << items.size() << " " << it.meta.value("id", "") << "\n" << std::flush;
	}
	fs::remove(work / "audio16k.wav", ec);

	// 2ª pasada: puntuación v2 con la línea base de cada día (sesión)
	json report = json::array();
	int changed_titles = 0, rescored = 0;
	for (auto &it : items) {
		json &m = it.meta;
		std::string id = m.value("id", "");
		json row = {{"id", id}, {"old_score", m.value("score", 0.0)}, {"trigger", m.value("trigger", "")}, {"old_title", m.value("title", "")},
			    {"source", it.src}};
		std::string trig = m.value("trigger", "");
		bool manual = trig == "hotkey" || trig == "manual" || trig == "panel" || trig == "gesto";
		bool classic = manual || trig == "auto"; // sin detección por tipos: el tipo se decide ahora
		json upd = json::object();
		int tyi = -1;
		if (!classic)
			for (int q = 0; q < 5; q++)
				if (m.value("type", "") == TYPES[q].type)
					tyi = q;
		double a = m["moment"].value("start", 0.0), b = m["moment"].value("end", 0.0), pk = m["moment"].value("peak", (a + b) / 2);
		if (it.src && b > a) {
			std::string day = id.substr(0, 8);
			SessionStats S;
			auto med = [](std::vector<double> v) {
				std::sort(v.begin(), v.end());
				return v.empty() ? 0.0 : v[v.size() / 2];
			};
			S.floor = med(day_floor[day]);
			S.loud = med(day_loud[day]);
			S.n = (int)day_floor[day].size();
			ScoreInput SI = prepare_score(it.F, it.an.clip, it.mraw, it.luma, it.an.words, it.an.asr, it.an.duration, S);
			ScoreResult R = score_v2(SI, a, b, pk, tyi);
			upd = score_meta_fields(R, manual);
			if (tyi < 0) {
				upd["type"] = TYPES[R.type].type;
				upd["type_label"] = TYPES[R.type].label;
			}
			tyi = R.type;
			row["new_score"] = R.score;
			row["factors"] = R.factors;
			row["type"] = TYPES[R.type].type;
			rescored++;
		} else {
			// sin source.mp4 no se puede volver a medir: se corrige solo el texto erróneo del modelo de voz
			json rs = m.value("reasons", json::array());
			bool words = it.an.words.size() >= 2;
			for (auto &r : rs)
				if (!words && r.value("factor", "") == "voz") {
					std::string asr = m.value("asr", "");
					r["explicacion"] = asr == "ok" ? "No se detectó voz en el clip"
								      : (asr == "fallo" ? "La transcripción falló" : "Falta el modelo de voz");
				}
			upd["reasons"] = rs;
			row["new_score"] = m.value("score", 0.0);
			row["note"] = "sin source.mp4: puntuación sin cambios";
			if (tyi < 0)
				for (int q = 0; q < 5; q++)
					if (m.value("type", "") == TYPES[q].type)
						tyi = q;
		}
		// título genérico → título por contenido
		std::string title = m.value("title", "");
		if (is_generic_title(title)) {
			used.erase(title_key(title));
			std::string nt = make_title_v2(it.an.words, a, b, pk, tyi < 0 ? 4 : tyi, used, id);
			used.insert(title_key(title)); // el antiguo sigue ocupado por los demás clips repetidos
			used.insert(title_key(nt));
			if (nt != title) {
				upd["title"] = nt;
				row["new_title"] = nt;
				changed_titles++;
			}
		}
		report.push_back(row);
		if (apply && !upd.empty()) {
			if (!fs::exists(it.dir / "meta.v1.json"))
				fs::copy_file(it.dir / "meta.json", it.dir / "meta.v1.json", ec);
			std::string new_title = upd.value("title", "");
			m.update(upd);
			if (!new_title.empty())
				rename_exports(m, new_title);
			m["rescored"] = now_stamp("%Y-%m-%d %H:%M:%S");
			write_meta(it.dir, m);
			update_library(root, m);
		}
	}
	fs::remove_all(work, ec);

	// --- agrupar acontecimientos repetidos de la biblioteca (no se borra nada) ---
	auto raw_duration = [&](const Item &it) -> double {
		std::string id15 = it.meta.value("id", "").substr(0, 15);
		std::vector<fs::path> logs = {it.dir / "engine.log"};
		for (auto &o2 : items)
			if (o2.meta.value("id", "").substr(0, 15) == id15 && o2.dir != it.dir)
				logs.push_back(o2.dir / "engine.log");
		for (auto &lp : logs) {
			std::string txt = read_file(lp);
			size_t p = txt.find("] Duración ");
			if (p != std::string::npos)
				return std::atof(txt.c_str() + p + 11);
		}
		return 0;
	};
	struct G {
		size_t idx;
		double s, e, pk;
	};
	std::vector<G> gs;
	for (size_t i = 0; i < items.size(); i++) {
		json &m = items[i].meta;
		if (m.value("trigger", "") == "import" || !m.contains("moment"))
			continue;
		double rd = raw_duration(items[i]);
		if (rd <= 0)
			continue;
		double src0 = id_secs(m.value("id", "")) - rd + m.value("source_offset", 0.0);
		gs.push_back({i, src0 + m["moment"].value("start", 0.0), src0 + m["moment"].value("end", 0.0), src0 + m["moment"].value("peak", 0.0)});
	}
	std::sort(gs.begin(), gs.end(), [](const G &x, const G &y) { return x.pk < y.pk; });
	json evs = json::array();
	std::vector<std::vector<size_t>> members;
	std::vector<std::string> whys(items.size());
	for (auto &g : gs) {
		const Item &it = items[g.idx];
		auto ws = word_sig(it.an.words, it.meta["moment"].value("start", 0.0), it.meta["moment"].value("end", 0.0));
		std::string why;
		int ei = find_event(evs, g.s, g.e, g.pk, ws, why);
		if (ei < 0) {
			json words = json::array();
			for (auto &w : ws)
				words.push_back(w);
			evs.push_back({{"id", "ev-" + it.meta.value("id", "")}, {"start", g.s}, {"end", g.e}, {"peak", g.pk},
				       {"type", it.meta.value("type", "")}, {"words", words}, {"clips", json::array()}, {"skipped", json::array()}});
			members.push_back({g.idx});
		} else {
			members[ei].push_back(g.idx);
			whys[g.idx] = why;
		}
	}
	int grouped = 0;
	for (size_t ei = 0; ei < members.size(); ei++) {
		auto &mem = members[ei];
		size_t best = mem[0];
		for (size_t x : mem)
			if (items[x].meta.value("score", 0.0) > items[best].meta.value("score", 0.0))
				best = x;
		json &ev = evs[ei];
		ev["best"] = items[best].meta.value("id", "");
		ev["best_score"] = items[best].meta.value("score", 0.0);
		for (size_t x : mem) {
			json &m = items[x].meta;
			std::string role = "principal", reason;
			if (x != best) {
				std::string what;
				double len = m["moment"].value("end", 0.0) - m["moment"].value("start", 0.0);
				json probe = {{"type", items[best].meta.value("type", "")},
					      {"start", 0.0},
					      {"end", items[best].meta["moment"].value("end", 0.0) - items[best].meta["moment"].value("start", 0.0)}};
				bool creative = creative_difference(probe, m.value("type", ""), len, what);
				role = creative ? "versión" : "duplicado";
				reason = (creative ? what + "; " : std::string()) + "mismo momento que " + items[best].meta.value("id", "") +
					 (whys[x].empty() ? "" : " (" + whys[x] + ")");
				grouped++;
			}
			ev["clips"].push_back({{"id", m.value("id", "")}, {"score", m.value("score", 0.0)}, {"trigger", m.value("trigger", "")}, {"role", role}});
			for (auto &row : report)
				if (row.value("id", "") == m.value("id", "")) {
					row["event_id"] = ev["id"];
					row["event_role"] = role;
				}
			if (apply) {
				m["event_id"] = ev["id"];
				m["event_role"] = role;
				if (reason.empty())
					m.erase("event_reason");
				else
					m["event_reason"] = reason;
				write_meta(items[x].dir, m);
				update_library(root, m);
			}
		}
	}
	if (apply)
		events_save(root, evs);
	logln("Acontecimientos: " + std::to_string(members.size()) + " distintos; " + std::to_string(grouped) + " clip(s) agrupados como duplicado o versión");
	std::cout << "acontecimientos " << members.size() << ", agrupados " << grouped << "\n";
	{
		std::ofstream f(root / "rescore_report.json", std::ios::binary);
		f << report.dump(2);
	}
	logln("Repuntuados " + std::to_string(rescored) + " de " + std::to_string(items.size()) + "; títulos nuevos: " + std::to_string(changed_titles));
	std::cout << "repuntuados " << rescored << " de " << items.size() << ", titulos nuevos " << changed_titles << "\n";
	return 0;
}

static int engine_main(const std::vector<std::string> &args)
{
	Options o;
	bool check = false;
	int max_clips = 1;
	double min_score = 0;
	double skip_before = 0;
	double window_s = 0; // captura continua: analizar solo los últimos N s del búfer
	fs::path exportdir;
	bool smart_force = false;
	std::string notify;
	fs::path director_path; // registro del Viral Moments Director (efectos dirigidos con gestos)
	EditOpts ed;
	for (size_t i = 0; i < args.size(); i++) {
		auto next = [&]() { return i + 1 < args.size() ? args[++i] : std::string(); };
		const std::string &a = args[i];
		if (a == "--input")
			o.input = utf8_path(next());
		else if (a == "--outdir")
			o.outdir = utf8_path(next());
		else if (a == "--formats")
			o.formats = split(next(), ',');
		else if (a == "--category")
			o.category = next();
		else if (a == "--lang")
			o.lang = next();
		else if (a == "--trigger")
			o.trigger = next();
		else if (a == "--transcript")
			o.transcript_override = utf8_path(next());
		else if (a == "--keep-temp")
			o.keep_temp = true;
		else if (a == "--check")
			check = true;
		else if (a == "--download-model")
			return download_model(next());
		else if (a == "--model-size")
			o.model_size = next();
		else if (a == "--notify")
			notify = next();
		else if (a == "--director")
			director_path = utf8_path(next());
		else if (a == "--exportdir")
			exportdir = utf8_path(next());
		else if (a == "--skip-before")
			skip_before = std::atof(next().c_str());
		else if (a == "--window")
			window_s = std::atof(next().c_str());
		else if (a == "--min-len")
			g_len_min = std::clamp(std::atof(next().c_str()), 5.0, 180.0);
		else if (a == "--max-len")
			g_len_max = std::clamp(std::atof(next().c_str()), 10.0, 600.0);
		else if (a == "--smart")
			smart_force = true;
		else if (a == "--min-score")
			min_score = std::atof(next().c_str());
		else if (a == "--max-clips")
			max_clips = std::clamp(std::atoi(next().c_str()), 1, 20);
		else if (a == "--edit") {
			try {
				ed.from_json(json::parse(next()));
			} catch (...) {
				std::cerr << "--edit: JSON no válido\n";
				return 2;
			}
		} else if (a == "--rerender") {
			fs::path d = utf8_path(next());
			bool pv = false;
			json eo;
			for (size_t q = 0; q < args.size(); q++) {
				if (args[q] == "--preview")
					pv = true;
				if (args[q] == "--edit" && q + 1 < args.size()) {
					try {
						fs::path ef = utf8_path(args[q + 1]);
						eo = fs::exists(ef) ? json::parse(read_file(ef)) : json::parse(args[q + 1]);
					} catch (...) {
					}
				}
			}
			return rerender_main(d, pv, eo);
		} else if (a == "--master") { /* Render PRO bajo demanda */
			fs::path in = utf8_path(next());
			fs::path od, st;
			json pr = json::object();
			for (size_t q = 0; q + 1 < args.size(); q++) {
				if (args[q] == "--out")
					od = utf8_path(args[q + 1]);
				else if (args[q] == "--status")
					st = utf8_path(args[q + 1]);
				else if (args[q] == "--preset") {
					try {
						fs::path pf = utf8_path(args[q + 1]);
						pr = fs::exists(pf) ? json::parse(read_file(pf)) : json::parse(args[q + 1]);
					} catch (...) {
						std::cerr << "--preset: JSON no válido\n";
						return 2;
					}
				}
			}
			return master_main(in, od, pr, st);
		} else if (a == "--export-profile") {
			fs::path d = utf8_path(next());
			std::string pj = next(), fmt;
			for (size_t q = 0; q < args.size(); q++)
				if (args[q] == "--format" && q + 1 < args.size())
					fmt = args[q + 1];
			json prof;
			try {
				prof = fs::exists(utf8_path(pj)) ? json::parse(read_file(utf8_path(pj))) : json::parse(pj);
			} catch (...) {
				std::cerr << "perfil ilegible\n";
				return 2;
			}
			return export_profile_main(d, prof, fmt);
		} else if (a == "--react") {
			react::Opts ro;
			auto val = [&](const char *k) {
				for (size_t q = 0; q + 1 < args.size(); q++)
					if (args[q] == k)
						return args[q + 1];
				return std::string();
			};
			ro.content = utf8_path(val("--content"));
			ro.camera = utf8_path(val("--camera"));
			ro.outdir = val("--outdir").empty() ? fs::path() : utf8_path(val("--outdir"));
			ro.exportdir = val("--exportdir").empty() ? fs::path() : utf8_path(val("--exportdir"));
			ro.project = val("--project").empty() ? fs::path() : utf8_path(val("--project"));
			if (!val("--format").empty())
				ro.format = val("--format");
			if (!val("--layout").empty())
				ro.layout = val("--layout");
			if (!val("--corner").empty())
				ro.corner = val("--corner");
			if (!val("--lang").empty())
				ro.lang = val("--lang");
			if (!val("--offset").empty())
				ro.offset = std::atof(val("--offset").c_str());
			if (!val("--start").empty())
				ro.start = std::atof(val("--start").c_str());
			if (!val("--end").empty())
				ro.end = std::atof(val("--end").c_str());
			ro.subs = val("--subs") != "0";
			return react::main_react(ro);
		} else if (a == "--masterdir") {
			g_masterdir_override = utf8_path(next());
		} else if (a == "--rescore-all") {
			fs::path r = utf8_path(next());
			bool ap = false;
			for (auto &x : args)
				if (x == "--apply")
					ap = true;
			return rescore_main(r, ap);
		}
		else if (a == "--version") {
			std::cout << ENGINE_VERSION << "\n";
			return 0;
		}
	}

	Tools t = find_tools();
	if (!o.input.empty())
		o.input = fs::absolute(o.input);
	if (!o.outdir.empty())
		o.outdir = fs::absolute(o.outdir);
	if (exportdir.empty() && !o.outdir.empty())
		exportdir = o.outdir / "Exportados";
	if (!exportdir.empty())
		exportdir = fs::absolute(exportdir);
	if (check) {
		std::cout << "ffmpeg:  " << path_utf8(t.ffmpeg) << "\nffprobe: " << path_utf8(t.ffprobe)
			  << "\nwhisper: " << path_utf8(t.whisper) << "\nmodelo:  "
			  << (t.model.empty() ? "(ninguno: sin subtítulos)" : path_utf8(t.model)) << "\n";
		return 0;
	}
	if (o.input.empty() || o.outdir.empty() || !fs::exists(o.input)) {
		usage();
		return 2;
	}

	auto t0 = std::chrono::steady_clock::now();
	std::string stamp = now_stamp("%Y%m%d-%H%M%S");
	fs::create_directories(o.outdir / "clips");
	fs::path work = o.outdir / "clips" / (stamp + "_tmp");
	fs::create_directories(work);
	g_log.open(work / "engine.log", std::ios::app);
	logln(std::string("aivc-engine ") + ENGINE_VERSION + " · entrada: " + path_utf8(o.input));
	for (const fs::path &chk : {o.outdir, exportdir}) {
		long long mb = aivc::free_mb(chk);
		if (mb >= 0 && mb < 800) {
			logln("Espacio insuficiente en " + path_utf8(chk) + ": " + std::to_string(mb) + " MB libres (mínimo 800 MB)");
			std::cout << "sin_espacio\n";
			return 6;
		}
	}

	Analysis an;
	an.input = o.input;
	an.duration = probe_duration(t, o.input, work, an.sw, an.sh);
	if (an.duration <= 0.5) {
		logln("No se pudo leer la duración del clip (¿ffprobe disponible?)");
		return 3;
	}
	logln("Duración " + fx3(an.duration) + " s, " + std::to_string(an.sw) + "x" + std::to_string(an.sh));
	fs::path original_input; // búfer completo (captura continua): se borra al final como antes
	if (window_s > 0 && an.duration > window_s + 5) {
		// solo la parte nueva + contexto: transcribir y analizar 2–3 min en vez de 5 acelera cada ventana
		fs::path win = o.outdir / "clips" / (stamp + "_ventana.mp4"); // fuera de la carpeta de trabajo (se renombra por clip)
		auto t0w = std::chrono::steady_clock::now();
		int rc = run(t.ffmpeg, {"-y", "-hide_banner", "-loglevel", "error", "-ss", fx3(an.duration - window_s), "-i", path_utf8(o.input), "-map", "0",
					"-c", "copy", "-avoid_negative_ts", "make_zero", path_utf8(win)},
			     {}, work / "ffmpeg_window.log");
		int ww = 0, wh = 0;
		double wd = rc == 0 && fs::exists(win) ? probe_duration(t, win, work, ww, wh) : 0;
		if (wd > 1.0) {
			original_input = o.input;
			o.input = win;
			an.input = win;
			an.duration = wd;
			logln("Ventana de análisis: últimos " + fx3(wd) + " s del búfer (" +
			      fx3(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0w).count()) + " s en cortarla)");
		} else
			logln("No se pudo cortar la ventana; se analiza el búfer completo");
	}
	if (!load_energy(t, an, work)) {
		logln("Extracción de audio falló");
		return 4;
	}
	logln("Audio analizado: " + std::to_string(an.e.size()) + " ventanas de 100 ms");

	if (!o.transcript_override.empty()) {
		an.words = parse_whisper_json(o.transcript_override);
		an.asr = "transcripcion_externa";
	} else if (t.model.empty() && o.model_size != "none") {
		logln("No hay modelo de voz; se descarga '" + o.model_size + "' una sola vez");
		if (download_model(o.model_size) == 0)
			t = find_tools();
	}
	if (o.transcript_override.empty() && !t.model.empty()) {
		std::vector<std::string> wargs = {"-m", path_utf8(t.model), "-f", path_utf8(work / "audio16k.wav"), "-ml", "1",
						  "-sow", "-oj", "-of", path_utf8(work / "transcript"), "-np", "-l",
						  o.lang == "" ? "auto" : o.lang};
		int rc = run(t.whisper, wargs, {}, work / "whisper.log");
		if (rc == 0 && fs::exists(work / "transcript.json")) {
			an.words = parse_whisper_json(work / "transcript.json");
			an.asr = "ok";
		} else {
			an.asr = "fallo";
			logln("Transcripción falló (código " + std::to_string(rc) + "); se continúa sin subtítulos");
		}
	}
	logln("Palabras transcritas: " + std::to_string(an.words.size()) + " (" + an.asr + ")");

	CategoryProfile pr = profile_for(o.category);
	// --- análisis común para detectar y puntuar (v2) ---
	Features F;
	F.e = an.e;
	F.laugh = an.laugh;
	F.music = an.music;
	std::vector<double> motion_raw, luma;
	F.motion = video_motion(t.ffmpeg, an.input, an.duration, work, an.e.size(), &motion_raw, &luma);
	SessionStats S = session_blend(o.outdir, an.e, true);
	logln("Línea base de la sesión: fondo " + fx3(S.floor) + " dB, fuerte " + fx3(S.loud) + " dB (" + std::to_string(S.n) +
	      " ventana(s))");
	ScoreInput SI = prepare_score(F, an.clip, motion_raw, luma, an.words, an.asr, an.duration, S);
	SmartScorer scorer = [&](double a, double b, double pk, int ty, double &sc, json &rs) {
		ScoreResult R = score_v2(SI, a, b, pk, ty);
		sc = R.score;
		rs = R.reasons;
	};
	// pedido por el usuario (se conserva siempre); «auto» es la detección por audio y sí se deduplica
	bool manual_trigger = o.trigger == "hotkey" || o.trigger == "manual" || o.trigger == "panel" || o.trigger == "gesto" ||
			      o.trigger == "director";
	// --- elegir momentos ---
	std::vector<SmartMoment> picks;
	bool smart = o.trigger == "continuo" || o.trigger == "import" || smart_force;
	if (smart) {
		picks = select_smart(F, an.words, an.duration, max_clips + (o.trigger == "continuo" ? 2 : 0), skip_before, scorer);
		logln("Detección inteligente: " + std::to_string(picks.size()) + " momentos candidatos");
	}
	if (picks.empty() && !(smart && o.trigger == "continuo")) {
		std::vector<double> e_masked = an.e;
		double floor_db = percentile(an.e, 0.1);
		std::vector<Word> words_masked = an.words;
		for (int ci = 0; ci < max_clips; ci++) {
			Moment m = select_moment(e_masked, words_masked, an.duration, pr, ci == 0 ? o.trigger : "import");
			ScoreResult R = score_v2(SI, m.start, m.end, m.peak, -1);
			m.score = R.score;
			m.reasons = R.reasons;
			if (ci > 0 && m.score < 35)
				break;
			for (size_t i = (size_t)std::max(0.0, m.start / 0.1); i < e_masked.size() && i * 0.1 < m.end; i++)
				e_masked[i] = floor_db - 20;
			words_masked.erase(std::remove_if(words_masked.begin(), words_masked.end(),
							  [&](const Word &w) { return w.start >= m.start && w.end <= m.end; }),
					   words_masked.end());
			picks.push_back({m, TYPES[R.type].type, TYPES[R.type].label});
		}
	}
	// --- Viral Moments Director: el clip debe contener el momento y todos los efectos que dirigiste ---
	json dir_meta;
	int dir_pick = -1;
	if (!director_path.empty() && fs::exists(director_path)) {
		try {
			json dj = json::parse(read_file(director_path));
			double det = an.duration - dj.value("detect_before_save", 0.0);
			json fx = json::array();
			double f0 = 1e9, f1 = -1e9;
			for (auto &f : dj.value("fx", json::array())) {
				double ts = an.duration - f.value("before_save", 0.0);
				if (ts < -1 || ts > an.duration + 1)
					continue;
				ts = std::clamp(ts, 0.0, an.duration);
				json e = f;
				e.erase("before_save");
				e["t"] = ts;
				e["enabled"] = true;
				if (f.contains("cam") && f["cam"].is_array()) { // [{v:..}] de obs_data → [x,y,w,h]
					json c = json::array();
					for (auto &v : f["cam"])
						c.push_back(v.is_object() ? v.value("v", 0.0) : v.get<double>());
					e["cam"] = c;
				}
				fx.push_back(e);
				f0 = std::min(f0, ts);
				f1 = std::max(f1, ts + f.value("dur", 1.0));
			}
			json cam = json::array();
			for (auto &v : dj.value("cam", json::array()))
				cam.push_back(v.is_object() ? v.value("v", 0.0) : v.get<double>());
			dir_meta = {{"moment_id", dj.value("id", "")},     {"file", path_utf8(director_path)}, {"trigger", dj.value("trigger", "")},
				    {"level", dj.value("level", 0.0)},     {"detected_at", std::clamp(det, 0.0, an.duration)},
				    {"reaction", dj.value("reaction", json::object())}, {"cam", cam},
				    {"history", dj.value("history", json::array())}, {"fx", fx}};
			if (!fx.empty() && !picks.empty()) {
				// el momento que más se solapa con los efectos; se amplía para cubrirlos (máx. 60 s)
				double lo = std::max(0.0, std::min(f0 - 2.5, det - 3.0)), hi = std::min(an.duration, f1 + 0.8);
				int best = 0;
				double best_ov = -1e9;
				for (size_t pi = 0; pi < picks.size(); pi++) {
					double ov = std::min(hi, picks[pi].m.end) - std::max(lo, picks[pi].m.start);
					if (ov > best_ov)
						best_ov = ov, best = (int)pi;
				}
				Moment &m = picks[best].m;
				double a = std::min(m.start, lo), b = std::max(m.end, hi);
				if (b - a > 60) // demasiado largo: priorizar los efectos y el momento detectado
					a = std::max(0.0, std::min(lo, b - 60)), b = std::min(an.duration, a + 60);
				if (a != m.start || b != m.end)
					logln("Viral Moments Director: el corte pasa de " + fx3(m.start) + "–" + fx3(m.end) + " a " + fx3(a) + "–" + fx3(b) +
					      " s para incluir tus efectos");
				m.start = a;
				m.end = b;
				if (m.peak < a || m.peak > b)
					m.peak = std::clamp(det, a, b);
				if (best != 0)
					std::swap(picks[0], picks[best]);
				dir_pick = 0;
			} else if (!picks.empty())
				dir_pick = 0;
			logln("Viral Moments Director: momento " + dir_meta.value("moment_id", "") + " con " + std::to_string(fx.size()) +
			      " efecto(s)");
		} catch (const std::exception &ex) {
			logln(std::string("Viral Moments Director: registro ilegible (") + ex.what() + ")");
		}
	}
	if (o.trigger == "continuo") { // captura continua: solo lo que llega al mínimo
		picks.erase(std::remove_if(picks.begin(), picks.end(), [&](const SmartMoment &p) { return p.m.score < min_score; }),
			    picks.end());
		if (picks.empty()) {
			logln("Captura continua: ningún momento llega al mínimo " + std::to_string((int)min_score) + "; se descarta");
			g_log.close();
			std::error_code ec;
			if (!original_input.empty())
				fs::remove(original_input, ec);
			fs::remove_all(work, ec);
			fs::remove(o.input, ec);
			std::cout << "descartado\n";
			return 0;
		}
	}
	// --- acontecimientos: no producir el mismo momento dos veces (etapa 2) ---
	std::unique_ptr<EventsLock> ev_lock(new EventsLock(o.outdir));
	json events = events_load(o.outdir);
	std::vector<json> ev_info(picks.size()); // por pick: event_id, role, reason
	bool live = o.trigger != "import";
	if (live) {
		double src_start = id_secs(stamp) - an.duration; // el búfer termina cuando se lanzó el motor
		std::vector<SmartMoment> kept;
		std::vector<json> kept_info;
		for (size_t pi = 0; pi < picks.size(); pi++) {
			const Moment &m = picks[pi].m;
			double s0 = src_start + m.start, e0 = src_start + m.end, p0 = src_start + m.peak;
			auto ws = word_sig(an.words, m.start, m.end);
			std::string why, what;
			int ei = find_event(events, s0, e0, p0, ws, why);
			json info;
			if (ei < 0) {
				std::string evid = "ev-" + stamp + "-" + std::to_string(pi + 1);
				json words = json::array();
				for (auto &w : ws)
					words.push_back(w);
				events.push_back({{"id", evid}, {"start", s0}, {"end", e0}, {"peak", p0}, {"type", picks[pi].type}, {"words", words},
						  {"best_score", m.score}, {"clips", json::array()}, {"skipped", json::array()}});
				info = {{"event_id", evid}, {"event_role", "principal"}};
			} else {
				json &ev = events[ei];
				double best = ev.value("best_score", 0.0);
				bool creative = creative_difference(ev, picks[pi].type, m.end - m.start, what);
				if (manual_trigger) {
					info = {{"event_id", ev["id"]}, {"event_role", "versión"}, {"event_reason", "pedido por ti; mismo momento (" + why + ")"}};
				} else if (creative) {
					info = {{"event_id", ev["id"]}, {"event_role", "versión"}, {"event_reason", what + "; mismo momento (" + why + ")"}};
				} else if (m.score >= best + 10) {
					info = {{"event_id", ev["id"]}, {"event_role", "principal"},
						{"event_reason", "mejor que la versión anterior (" + std::to_string((int)m.score) + " frente a " + std::to_string((int)best) + ")"}};
				} else {
					logln("Duplicado omitido: " + picks[pi].type + " " + fx3(m.start) + "–" + fx3(m.end) + " s (puntuación " +
					      std::to_string((int)m.score) + ") es el mismo momento que " + ev.value("id", "") + " (" + why + ")");
					ev["skipped"].push_back({{"score", m.score}, {"trigger", o.trigger}, {"at", stamp}, {"why", why}});
					continue;
				}
				if (m.score > best)
					ev["best_score"] = m.score;
			}
			kept.push_back(picks[pi]);
			kept_info.push_back(info);
		}
		if (kept.size() < picks.size())
			logln("Acontecimientos: " + std::to_string(picks.size() - kept.size()) + " duplicado(s) omitido(s)");
		picks = kept;
		ev_info = kept_info;
	}
	if ((int)picks.size() > max_clips) {
		picks.resize(max_clips);
		ev_info.resize(max_clips);
	}
	if (live) {
		for (size_t ci = 0; ci < picks.size(); ci++) { // registrar los clips que se van a producir
			std::string cid = picks.size() > 1 ? stamp + "-" + std::to_string(ci + 1) : stamp;
			for (auto &ev : events)
				if (ev_info[ci].is_object() && ev.value("id", "") == ev_info[ci].value("event_id", "")) {
					ev["clips"].push_back({{"id", cid}, {"score", picks[ci].m.score}, {"trigger", o.trigger},
							       {"role", ev_info[ci].value("event_role", "")}});
					if (ev_info[ci].value("event_role", "") == "principal")
						ev["best"] = cid;
				}
		}
		events_save(o.outdir, events);
	}
	ev_lock.reset();
	if (picks.empty() && o.trigger == "continuo") { // todo lo bueno de esta ventana ya estaba en otros clips
		logln("Captura continua: los momentos de esta ventana ya están en clips anteriores; se descarta");
		g_log.close();
		std::error_code ec;
		fs::remove_all(work, ec);
		fs::remove(o.input, ec);
		if (!original_input.empty())
			fs::remove(original_input, ec);
		std::cout << "descartado\n";
		return 0;
	}
	int made = 0;
	std::string first_dir;
	for (int ci = 0; ci < (int)picks.size(); ci++) {
		Moment m = picks[ci].m;
		logln("Momento " + std::to_string(ci + 1) + " [" + picks[ci].type + "]: " + fx3(m.start) + "–" + fx3(m.end) +
		      " s (pico " + fx3(m.peak) + "), puntuación " + std::to_string((int)m.score));

		std::string cstamp = picks.size() > 1 ? stamp + "-" + std::to_string(ci + 1) : stamp;
		fs::path cdir = ci == 0 ? work : o.outdir / "clips" / (cstamp + "_tmp");
		fs::create_directories(cdir);
		if (ci > 0) {
			g_log.close();
			g_log.open(cdir / "engine.log", std::ios::app);
		}
		json meta = {{"id", cstamp},
			     {"created", now_stamp("%Y-%m-%d %H:%M:%S")},
			     {"source_clip", path_utf8(o.input)},
			     {"trigger", o.trigger},
			     {"category", o.category},
			     {"language", o.lang},
			     {"type", picks[ci].type},
			     {"type_label", picks[ci].label},
			     {"asr", an.asr},
			     {"status", "procesando"}};
		{
			int tyi = 4;
			for (int k = 0; k < 5; k++)
				if (picks[ci].type == TYPES[k].type)
					tyi = k;
			ScoreResult R = score_v2(SI, m.start, m.end, m.peak, tyi);
			meta.update(score_meta_fields(R, manual_trigger));
			if (manual_trigger)
				meta["manual"] = true;
			if (ci < (int)ev_info.size() && ev_info[ci].is_object())
				meta.update(ev_info[ci]);
		}
		if (ci == dir_pick && dir_meta.is_object())
			meta["director"] = dir_meta;
		bool ok = produce_clip(t, an, cdir, m, ed, o.formats, pr, meta);
		std::string folder = cstamp + "_" + slugify(meta.value("title", "clip"));
		fs::path final_dir = o.outdir / "clips" / folder;
		g_log.close();
		std::error_code ec;
		fs::rename(cdir, final_dir, ec);
		if (ec)
			final_dir = cdir, folder = cdir.filename().string();
		g_log.open(final_dir / "engine.log", std::ios::app);
		if (!o.keep_temp) {
			fs::remove(final_dir / "audio16k.wav", ec);
			fs::remove(final_dir / "probe.json", ec);
		}
		meta["folder"] = folder;
		meta["status"] = ok ? "listo" : "error";
		meta["processing_seconds"] = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		if (ok && o.trigger == "continuo")
			trim_source(t, final_dir, meta, an.duration);
		if (ok)
			ok = export_outputs(final_dir, meta, exportdir);
		write_meta(final_dir, meta);
		update_library(o.outdir, meta);
		if (ci == dir_pick && !director_path.empty()) { // estado del momento: procesado y en qué clip quedó
			try {
				json dj = json::parse(read_file(director_path));
				dj["status"] = ok ? "procesado" : "error";
				dj["clip_id"] = meta.value("id", "");
				dj["clip_folder"] = folder;
				dj["clip_start"] = meta.contains("moment") ? meta["moment"].value("start", 0.0) : 0.0;
				std::ofstream fo(director_path, std::ios::binary);
				fo << dj.dump(2);
			} catch (...) {
			}
		}
		logln("Clip listo: " + path_utf8(final_dir));
		std::cout << path_utf8(final_dir / "meta.json") << "\n";
		if (ok)
			made++;
		if (first_dir.empty())
			first_dir = path_utf8(final_dir);
		if (ci + 1 < max_clips) { // el audio se comparte; copiar el wav no es necesario (energía en memoria)
		}
	}
#ifdef _WIN32
	if (made && !notify.empty()) { // aviso sonoro: clip listo en la biblioteca
		std::wstring w = utf8_path(notify).wstring();
		PlaySoundW(w.c_str(), NULL, SND_FILENAME | SND_SYNC | SND_NODEFAULT);
	}
#endif
	if (o.trigger == "continuo" && made) { // el original de 2 minutos ya no hace falta
		std::error_code ec;
		fs::remove(o.input, ec);
		if (!original_input.empty())
			fs::remove(original_input, ec);
	}
	if (!original_input.empty()) { // la copia de la ventana nunca se queda
		std::error_code ec;
		fs::remove(o.input, ec);
	}
	return made ? 0 : 5;
}

#ifdef _WIN32
int wmain(int argc, wchar_t **argv)
{
	std::vector<std::string> args;
	for (int i = 1; i < argc; i++) {
		int n = WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, nullptr, 0, nullptr, nullptr);
		std::string s(n > 0 ? n - 1 : 0, '\0');
		WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, s.data(), n, nullptr, nullptr);
		args.push_back(s);
	}
	SetConsoleOutputCP(CP_UTF8);
	try {
		return engine_main(args);
	} catch (const std::exception &ex) {
		logln(std::string("Error: ") + ex.what());
		return 10;
	}
}
#else
int main(int argc, char **argv)
{
	std::vector<std::string> args(argv + 1, argv + argc);
	try {
		return engine_main(args);
	} catch (const std::exception &ex) {
		logln(std::string("Error: ") + ex.what());
		return 10;
	}
}
#endif
