// AI Viral Clips — motor de producción (v0.1)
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
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "json.hpp"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <urlmon.h>
#endif

namespace fs = std::filesystem;
using json = nlohmann::json;

static const char *ENGINE_VERSION = "0.1.0";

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
		if (trigger == "auto" || trigger == "hotkey" || trigger == "manual") {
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

// Convierte un tiempo del clip original al tiempo del clip editado
static double map_time(double t, const std::vector<std::pair<double, double>> &keep, bool &inside)
{
	double acc = 0;
	for (auto &k : keep) {
		if (t >= k.first && t <= k.second) {
			inside = true;
			return acc + (t - k.first);
		}
		acc += k.second - k.first;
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

static bool write_ass(const fs::path &file, const std::vector<Word> &words,
		      const std::vector<std::pair<double, double>> &keep, int w, int h)
{
	std::vector<Word> mapped;
	for (auto &wd : words) {
		bool in1 = false, in2 = false;
		double a = map_time(wd.start, keep, in1), b = map_time(wd.end, keep, in2);
		if (!in1 && !in2)
			continue;
		mapped.push_back({a, std::max(b, a + 0.08), wd.text});
	}
	if (mapped.empty())
		return false;

	int font = (int)(h * (w < h ? 0.045 : 0.06));
	int marginv = (int)(h * (w < h ? 0.22 : 0.08));
	std::ofstream f(file, std::ios::binary);
	f << "[Script Info]\nScriptType: v4.00+\nPlayResX: " << w << "\nPlayResY: " << h
	  << "\nWrapStyle: 0\nScaledBorderAndShadow: yes\n\n[V4+ Styles]\n"
	  << "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, "
	     "Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, "
	     "MarginL, MarginR, MarginV, Encoding\n"
	  << "Style: Clip,Arial Black," << font
	  << ",&H00FFFFFF,&H0000E1FF,&H00000000,&H64000000,1,0,0,0,100,100,0,0,1," << std::max(4, font / 12)
	  << ",2,2,60,60," << marginv << ",1\n\n[Events]\n"
	  << "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n";

	// grupos de hasta 3 palabras / 20 caracteres
	size_t i = 0;
	while (i < mapped.size()) {
		size_t j = i;
		size_t chars = 0;
		while (j < mapped.size() && j - i < 3 && chars + mapped[j].text.size() <= 20) {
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
			std::string line;
			for (size_t q = i; q < j; q++) {
				std::string t = ass_escape(mapped[q].text);
				std::transform(t.begin(), t.end(), t.begin(),
					       [](unsigned char c) { return (char)std::toupper(c); });
				if (q == k)
					line += "{\\c&H00E1FF&\\fscx110\\fscy110}" + t + "{\\c&HFFFFFF&\\fscx100\\fscy100}";
				else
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

static std::string seg_filter(const std::vector<std::pair<double, double>> &keep)
{
	std::ostringstream f;
	f << std::fixed << std::setprecision(3);
	for (size_t i = 0; i < keep.size(); i++) {
		f << "[0:v]trim=start=" << keep[i].first << ":end=" << keep[i].second << ",setpts=PTS-STARTPTS[v" << i
		  << "];";
		f << "[0:a]atrim=start=" << keep[i].first << ":end=" << keep[i].second << ",asetpts=PTS-STARTPTS[a"
		  << i << "];";
	}
	for (size_t i = 0; i < keep.size(); i++)
		f << "[v" << i << "][a" << i << "]";
	f << "concat=n=" << keep.size() << ":v=1:a=1[vc][ac];";
	return f.str();
}

static std::vector<std::string> g_encoders_tried;

static bool render_format(const Tools &t, const fs::path &in, const fs::path &dir, const std::string &fmt,
			  const std::vector<std::pair<double, double>> &keep, bool has_subs, std::string &out_name)
{
	int W = 1080, H = 1920;
	if (fmt == "1x1") {
		W = 1080;
		H = 1080;
	} else if (fmt == "16x9") {
		W = 1920;
		H = 1080;
	}
	std::ostringstream fc;
	fc << seg_filter(keep);
	if (fmt == "16x9") {
		fc << "[vc]scale=" << W << ":" << H << ":force_original_aspect_ratio=decrease,pad=" << W << ":" << H
		   << ":(ow-iw)/2:(oh-ih)/2,setsar=1[vv];";
	} else {
		fc << "[vc]split[bg][fg];[bg]scale=" << W << ":" << H << ":force_original_aspect_ratio=increase,crop="
		   << W << ":" << H << ",boxblur=24:2,eq=brightness=-0.08[bgb];[fg]scale=" << W
		   << ":-2:flags=lanczos[fgs];[bgb][fgs]overlay=(W-w)/2:(H-h)/2,setsar=1[vv];";
	}
	std::string subs = "subs_" + fmt + ".ass";
	if (has_subs)
		fc << "[vv]subtitles=" << subs << "[vout]";
	else
		fc << "[vv]null[vout]";

	out_name = "clip_" + fmt + ".mp4";
	std::vector<std::vector<std::string>> encs = {
		{"-c:v", "h264_nvenc", "-preset", "p5", "-cq", "21", "-b:v", "0"},
		{"-c:v", "h264_amf", "-quality", "quality", "-rc", "cqp", "-qp_i", "21", "-qp_p", "23"},
		{"-c:v", "h264_qsv", "-global_quality", "22"},
		{"-c:v", "libx264", "-preset", "veryfast", "-crf", "21"}};
	for (auto &enc : encs) {
		std::vector<std::string> args = {"-y", "-hide_banner", "-loglevel", "error", "-i", path_utf8(in),
						 "-filter_complex", fc.str(), "-map", "[vout]", "-map", "[ac]"};
		args.insert(args.end(), enc.begin(), enc.end());
		std::vector<std::string> tail = {"-pix_fmt", "yuv420p", "-r", "30", "-c:a", "aac", "-b:a", "160k",
						 "-movflags", "+faststart", out_name};
		args.insert(args.end(), tail.begin(), tail.end());
		int rc = run(t.ffmpeg, args, dir, dir / ("ffmpeg_" + fmt + ".log"));
		g_encoders_tried.push_back(enc[1] + (rc == 0 ? ":ok" : ":fallo"));
		if (rc == 0 && fs::exists(dir / out_name) && fs::file_size(dir / out_name) > 1000) {
			logln("Render " + fmt + " con " + enc[1]);
			return true;
		}
	}
	logln("Render " + fmt + " falló con todos los codificadores; ver ffmpeg_" + fmt + ".log");
	return false;
}

// ---------------------------------------------------------------------------
// Texto para redes
// ---------------------------------------------------------------------------

static std::string make_title(const std::vector<Word> &words, const Moment &m, const std::string &cat)
{
	// frase alrededor del pico, hasta 70 caracteres
	std::string s;
	for (auto &w : words) {
		if (w.end < m.peak - 4 || w.start > m.peak + 3)
			continue;
		if (s.size() + w.text.size() > 70)
			break;
		s += (s.empty() ? "" : " ") + w.text;
	}
	s = trim(s);
	if (s.size() >= 12) {
		s[0] = (char)std::toupper((unsigned char)s[0]);
		return s;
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
	arr.push_back(entry);
	fs::path tmp = outdir / "library.json.tmp";
	{
		std::ofstream f(tmp, std::ios::binary);
		f << arr.dump(2);
	}
	fs::rename(tmp, lib);

	// galería HTML local (abrir con doble clic)
	std::ostringstream h;
	h << "<!DOCTYPE html><html lang=\"es\"><head><meta charset=\"utf-8\"><title>AI Viral Clips — Biblioteca</title>"
	     "<style>body{font-family:Segoe UI,system-ui,sans-serif;background:#0f1115;color:#e8e8e8;margin:0;padding:24px}"
	     "h1{font-size:22px;margin:0 0 4px}p.sub{color:#9aa0a6;margin:0 0 20px}"
	     ".grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(260px,1fr));gap:18px}"
	     ".card{background:#1a1d24;border-radius:12px;padding:12px;display:flex;flex-direction:column;gap:8px}"
	     "video{width:100%;border-radius:8px;background:#000;max-height:460px}"
	     ".score{font-weight:700;font-size:13px;color:#ffd166}.t{font-weight:600}"
	     ".m{font-size:12px;color:#9aa0a6}.r{font-size:12px;color:#c7c7c7;margin:0;padding-left:16px}"
	     "button{background:#2d6cdf;color:#fff;border:0;border-radius:6px;padding:6px 10px;cursor:pointer}"
	     "a{color:#8ab4f8}</style></head><body><h1>AI Viral Clips</h1><p class=\"sub\">"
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
		     "                   [--lang auto|es|en|pt] [--trigger manual|auto|hotkey] [--keep-temp]\n"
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

static int engine_main(const std::vector<std::string> &args)
{
	Options o;
	bool check = false;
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

	int vw = 0, vh = 0;
	double duration = probe_duration(t, o.input, work, vw, vh);
	if (duration <= 0.5) {
		logln("No se pudo leer la duración del clip (¿ffprobe disponible?)");
		return 3;
	}
	logln("Duración " + std::to_string(duration) + " s, " + std::to_string(vw) + "x" + std::to_string(vh));

	// 1) audio a 16 kHz mono
	fs::path wav = work / "audio16k.wav";
	if (run(t.ffmpeg, {"-y", "-hide_banner", "-loglevel", "error", "-i", path_utf8(o.input), "-vn", "-ac", "1", "-ar",
			   "16000", "-c:a", "pcm_s16le", path_utf8(wav)},
		{}, work / "ffmpeg_audio.log") != 0) {
		logln("Extracción de audio falló");
		return 4;
	}
	int rate = 16000;
	auto pcm = read_wav_s16_mono(wav, rate);
	auto e = energy_frames(pcm, rate);
	logln("Audio analizado: " + std::to_string(e.size()) + " ventanas de 100 ms");

	// 2) transcripción local
	std::vector<Word> words;
	std::string asr_status = "sin_modelo";
	if (!o.transcript_override.empty()) {
		words = parse_whisper_json(o.transcript_override);
		asr_status = "transcripcion_externa";
	} else if (t.model.empty() && o.model_size != "none") {
		logln("No hay modelo de voz; se descarga '" + o.model_size + "' una sola vez");
		if (download_model(o.model_size) == 0)
			t = find_tools();
	}
	if (o.transcript_override.empty() && !t.model.empty()) {
		std::vector<std::string> wargs = {"-m", path_utf8(t.model), "-f", path_utf8(wav), "-ml", "1", "-sow",
						  "-oj", "-of", path_utf8(work / "transcript"), "-np"};
		if (o.lang != "auto") {
			wargs.push_back("-l");
			wargs.push_back(o.lang);
		} else {
			wargs.push_back("-l");
			wargs.push_back("auto");
		}
		int rc = run(t.whisper, wargs, {}, work / "whisper.log");
		if (rc == 0 && fs::exists(work / "transcript.json")) {
			words = parse_whisper_json(work / "transcript.json");
			asr_status = "ok";
		} else {
			asr_status = "fallo";
			logln("Transcripción falló (código " + std::to_string(rc) + "); se continúa sin subtítulos");
		}
	}
	logln("Palabras transcritas: " + std::to_string(words.size()) + " (" + asr_status + ")");

	// 3) momento, silencios, subtítulos
	CategoryProfile pr = profile_for(o.category);
	Moment m = select_moment(e, words, duration, pr, o.trigger);
	auto keep = keep_segments(e, words, m.start, m.end);
	double edited = 0;
	for (auto &k : keep)
		edited += k.second - k.first;
	if (edited < std::min(pr.min_len, m.end - m.start) * 0.6) {
		// demasiado recorte: el "silencio" probablemente es ambiente; se conserva el momento completo
		logln("Recorte de silencios descartado (dejaría solo " + std::to_string(edited) + " s)");
		keep = {{m.start, m.end}};
		edited = m.end - m.start;
	}
	logln("Momento " + std::to_string(m.start) + "–" + std::to_string(m.end) + " s (pico " + std::to_string(m.peak) +
	      "), puntuación " + std::to_string((int)m.score) + ", " + std::to_string(keep.size()) +
	      " segmentos, duración final " + std::to_string(edited) + " s");

	json outputs = json::array();
	for (auto &fmt : o.formats) {
		int W = fmt == "16x9" ? 1920 : 1080, H = fmt == "16x9" ? 1080 : (fmt == "1x1" ? 1080 : 1920);
		bool subs = !words.empty() && write_ass(work / ("subs_" + fmt + ".ass"), words, keep, W, H);
		std::string name;
		if (render_format(t, o.input, work, fmt, keep, subs, name))
			outputs.push_back(name);
	}

	// 4) miniatura en el pico
	bool inside = false;
	double peak_edit = map_time(m.peak, keep, inside);
	if (!outputs.empty()) {
		std::ostringstream ts;
		ts << std::fixed << std::setprecision(2) << std::max(0.0, peak_edit - 0.3);
		run(t.ffmpeg, {"-y", "-hide_banner", "-loglevel", "error", "-ss", ts.str(), "-i",
			       outputs[0].get<std::string>(), "-frames:v", "1", "-q:v", "3", "thumb.jpg"},
		    work, work / "ffmpeg_thumb.log");
	}

	// 5) texto para redes
	std::string title = make_title(words, m, o.category);
	std::string transcript_txt;
	for (auto &w : words)
		if (w.start >= m.start && w.end <= m.end)
			transcript_txt += (transcript_txt.empty() ? "" : " ") + w.text;
	std::string hashtags;
	for (auto &h : pr.hashtags)
		hashtags += h + " ";
	hashtags += "#viral #shorts";
	std::string description = (transcript_txt.size() > 180 ? transcript_txt.substr(0, 177) + "..." : transcript_txt);
	if (!description.empty())
		description += "\n\n";
	description += hashtags;

	// 6) carpeta final y metadatos
	std::string folder = stamp + "_" + slugify(title);
	fs::path final_dir = o.outdir / "clips" / folder;
	g_log.close();
	std::error_code ec;
	fs::rename(work, final_dir, ec);
	if (ec)
		final_dir = work, folder = work.filename().string();
	g_log.open(final_dir / "engine.log", std::ios::app);
	if (!o.keep_temp) {
		fs::remove(final_dir / "audio16k.wav", ec);
		fs::remove(final_dir / "probe.json", ec);
	}

	double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	json entry = {{"id", stamp},
		      {"folder", folder},
		      {"created", now_stamp("%Y-%m-%d %H:%M:%S")},
		      {"source_clip", path_utf8(o.input)},
		      {"trigger", o.trigger},
		      {"category", o.category},
		      {"language", o.lang},
		      {"moment", {{"start", m.start}, {"end", m.end}, {"peak", m.peak}}},
		      {"segments", keep},
		      {"duration_final", edited},
		      {"score", m.score},
		      {"score_note", "Estimación explicable basada en audio, voz y expresiones; no predice visualizaciones."},
		      {"reasons", m.reasons},
		      {"title", title},
		      {"description", description},
		      {"hashtags", hashtags},
		      {"transcript", transcript_txt},
		      {"asr", asr_status},
		      {"outputs", outputs},
		      {"encoders_tried", g_encoders_tried},
		      {"publish_status", "sin_publicar"},
		      {"engine_version", ENGINE_VERSION},
		      {"processing_seconds", secs}};
	{
		std::ofstream f(final_dir / "meta.json", std::ios::binary);
		f << entry.dump(2);
	}
	update_library(o.outdir, entry);
	logln("Listo en " + std::to_string((int)secs) + " s: " + path_utf8(final_dir));
	std::cout << path_utf8(final_dir / "meta.json") << "\n";
	return outputs.empty() ? 5 : 0;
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
