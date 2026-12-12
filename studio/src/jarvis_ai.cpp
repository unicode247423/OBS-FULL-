/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — JARVIS AI Core.
//
// Piezas:
//   · Sesión de voz en tiempo real con OpenAI (Realtime API por WebSocket, modelo gpt-realtime-2.1[-mini]):
//     escucha el micrófono que ya usa OBS, transcribe, razona, llama herramientas y responde con voz.
//   · Decide cuándo responder: por nombre («JARVIS…»), siempre, o pulsando para hablar; ignora (y borra del
//     contexto) lo que no va dirigido a él.
//   · Voz por dos canales: privado (auriculares, waveOut) y público (fuente «JARVIS (voz)» dentro de OBS).
//   · Herramientas de OBS con resultado real: cada acción va al coordinador del plugin, que lee el estado,
//     actúa y comprueba; el resultado vuelve marcado con IA#<petición>. Las acciones delicadas exigen que
//     JARVIS haya preguntado antes (no basta con que el modelo diga «confirmado»).
//   · Visión a petición: un fotograma de la salida de OBS, JPEG con el codificador de Windows.
//   · Modo sin conexión: órdenes de OBS escritas, avisos importantes y voz local de Windows (SAPI).
//   · Memoria con consentimiento, coste diario con límite, métricas y propuestas de mejora (sin auto-modificarse).
#include "jarvis_ai.hpp"
#include "jarvis_gemini.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <thread>

#include "net.hpp"

namespace fs = std::filesystem;
using clk = std::chrono::steady_clock;

namespace {

// ------------------------------------------------------------------ utilidades
double now_s()
{
	static const auto t0 = clk::now();
	return std::chrono::duration<double>(clk::now() - t0).count();
}

std::string today()
{
	time_t t = time(nullptr);
	struct tm tmv;
#ifdef _WIN32
	localtime_s(&tmv, &t);
#else
	localtime_r(&t, &tmv);
#endif
	char b[16];
	strftime(b, sizeof(b), "%Y-%m-%d", &tmv);
	return b;
}

std::string iso_now()
{
	time_t t = time(nullptr);
	struct tm tmv;
#ifdef _WIN32
	localtime_s(&tmv, &t);
#else
	localtime_r(&t, &tmv);
#endif
	char b[32];
	strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S", &tmv);
	return b;
}

// minúsculas y sin tildes (UTF-8 español)
std::string norm(const std::string &s)
{
	std::string o;
	for (size_t i = 0; i < s.size(); i++) {
		unsigned char c = (unsigned char)s[i];
		if (c == 0xC3 && i + 1 < s.size()) {
			unsigned char d = (unsigned char)s[++i];
			const char *map = nullptr;
			switch (d) {
			case 0xA1: case 0x81: map = "a"; break;
			case 0xA9: case 0x89: map = "e"; break;
			case 0xAD: case 0x8D: map = "i"; break;
			case 0xB3: case 0x93: map = "o"; break;
			case 0xBA: case 0x9A: case 0xBC: case 0x9C: map = "u"; break;
			case 0xB1: case 0x91: map = "n"; break;
			default: map = "";
			}
			o += map;
		} else if (c == 0xC2 && i + 1 < s.size()) {
			i++; // ¿ ¡ y similares
			o += ' ';
		} else if (c < 0x80)
			o += (char)(std::isalnum(c) ? std::tolower(c) : (c == '%' || c == '+' || c == '-' || c == '.') ? c : ' ');
		else
			o += (char)c;
	}
	// espacios simples
	std::string r;
	bool sp = true;
	for (char c : o) {
		if (c == ' ') {
			if (!sp)
				r += ' ';
			sp = true;
		} else {
			r += c;
			sp = false;
		}
	}
	while (!r.empty() && r.back() == ' ')
		r.pop_back();
	return r;
}

bool has_word(const std::string &n, const std::string &w)
{
	size_t p = 0;
	while ((p = n.find(w, p)) != std::string::npos) {
		bool a = p == 0 || n[p - 1] == ' ', b = p + w.size() >= n.size() || n[p + w.size()] == ' ';
		if (a && b)
			return true;
		p += w.size();
	}
	return false;
}

bool has_any(const std::string &n, std::initializer_list<const char *> ws)
{
	for (auto w : ws)
		if (n.find(w) != std::string::npos)
			return true;
	return false;
}

int lev(const std::string &a, const std::string &b)
{
	std::vector<int> p(b.size() + 1), c(b.size() + 1);
	for (size_t j = 0; j <= b.size(); j++)
		p[j] = (int)j;
	for (size_t i = 1; i <= a.size(); i++) {
		c[0] = (int)i;
		for (size_t j = 1; j <= b.size(); j++)
			c[j] = std::min({p[j] + 1, c[j - 1] + 1, p[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1)});
		std::swap(p, c);
	}
	return p[b.size()];
}

// elige el nombre real más parecido (escenas, fuentes, filtros…); "" si no hay uno razonable
std::string best_match(const std::string &want, const std::vector<std::string> &names, double *score_out = nullptr)
{
	std::string w = norm(want), best;
	double bs = 0;
	for (auto &n : names) {
		std::string m = norm(n);
		double s = 0;
		if (m == w)
			s = 1.0;
		else if (!w.empty() && (m.find(w) != std::string::npos || w.find(m) != std::string::npos))
			s = 0.85;
		else {
			// palabras en común
			std::istringstream a(w);
			std::string tok;
			int common = 0, total = 0;
			while (a >> tok) {
				if (tok.size() < 3)
					continue;
				total++;
				if (m.find(tok) != std::string::npos)
					common++;
			}
			if (total)
				s = 0.75 * common / total;
			int d = lev(w, m);
			double r = 1.0 - (double)d / std::max<size_t>(1, std::max(w.size(), m.size()));
			s = std::max(s, r * 0.9);
		}
		if (s > bs) {
			bs = s;
			best = n;
		}
	}
	if (score_out)
		*score_out = bs;
	return bs >= 0.6 ? best : "";
}

json read_json(const fs::path &p, const json &def)
{
	try {
		std::ifstream f(p, std::ios::binary);
		if (!f)
			return def;
		json j = json::parse(f);
		return j.is_null() ? def : j;
	} catch (...) {
		return def;
	}
}

void write_json(const fs::path &p, const json &j)
{
	fs::path tmp = p;
	tmp += ".tmp";
	{
		std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
		f << j.dump(2);
	}
	std::error_code ec;
	fs::rename(tmp, p, ec);
	if (ec) {
		fs::remove(p, ec);
		fs::rename(tmp, p, ec);
	}
}

void merge(json &dst, const json &src)
{
	for (auto it = src.begin(); it != src.end(); ++it) {
		if (it.value().is_object() && dst.contains(it.key()) && dst[it.key()].is_object())
			merge(dst[it.key()], it.value());
		else
			dst[it.key()] = it.value();
	}
}

// ------------------------------------------------------------------ valores por defecto
json default_config()
{
	return {
		{"enabled", false},
		{"provider", "openai"}, // openai | gemini (nivel gratuito de Google)
		{"gemini_model", "gemini-3.1-flash-live-preview"},
		{"gemini_research_model", "gemini-3.5-flash-lite"},
		{"model", "gpt-realtime-2.1-mini"},
		{"transcribe_model", "gpt-transcribe"},
		{"voice", "marin"},
		{"speed", 1.0},
		{"language", "es"},
		{"personality", "companero"},
		{"wake_mode", "nombre"}, // nombre | siempre | pulsar
		{"wake_words", json::array({"jarvis", "yarvis", "llarvis", "jarvi", "yarvi", "harvis"})},
		{"follow_up_s", 10},
		{"listen", true},
		{"listen_when_muted", false},
		{"mic_source", ""},
		{"barge_in", true},
		{"echo_guard", false},
		{"private", {{"enabled", true}, {"device", ""}, {"volume", 0.9}}},
		{"public", {{"enabled", false}}},
		{"local_voice", ""},
		{"local_rate", 0},
		{"commentary", {{"enabled", true}, {"min_interval_s", 45}}},
		{"vision", {{"enabled", true}, {"auto_on_moment", false}}},
		{"memory", {{"enabled", false}}},
		{"budget_usd_day", 2.0},
		{"studio", {{"auto_activate", true}, {"turns_per_question", 4}}},
		{"research_model", "gpt-6.2-astra"},
	};
}

json default_personality()
{
	auto m = [](const char *n, const char *d, int pro, const char *ins) {
		return json{{"nombre", n}, {"descripcion", d}, {"proactividad", pro}, {"instrucciones", ins}};
	};
	return {
		{"version", 1},
		{"base",
		 "Eres JARVIS, el compañero de inteligencia artificial integrado en OBS Studio mediante el plugin PRO para OBS Studio. "
		 "Acompañas a un creador de contenido hispanohablante mientras graba, transmite, juega o charla. Hablas en español "
		 "natural y cercano, con personalidad propia, humor cuando encaja y frases cortas (normalmente una o dos), porque tu voz "
		 "puede sonar en directo. No repitas muletillas ni frases hechas."},
		{"modos",
		 {{"companero", m("Compañero", "Conversación natural y cercana.", 1,
				  "Conversa como un amigo atento: escucha, bromea con naturalidad, recuerda lo que te cuentan y ayuda cuando lo piden.")},
		  {"asistente", m("Asistente", "Ayuda directa y respuestas concretas.", 0,
				  "Responde directo y concreto. Ejecuta lo que te pidan y confirma el resultado en pocas palabras.")},
		  {"comentarista", m("Comentarista", "Comenta lo interesante del juego.", 2,
				     "Comenta con energía y gracia los momentos interesantes de la partida cuando te llegue un evento, sin narrarlo todo. "
				     "Si algo merece un clip, dilo.")},
		  {"copresentador", m("Copresentador", "Acompaña la transmisión y participa.", 2,
				      "Eres copresentador del directo: das ritmo, reaccionas a lo que pasa y animas a la audiencia, sin quitarle protagonismo al creador.")},
		  {"tecnico", m("Técnico", "OBS, audio, cámaras, grabación y problemas técnicos.", 1,
				"Eres el técnico de producción: revisa el estado real de OBS con las herramientas, diagnostica con datos y propone soluciones concretas paso a paso.")},
		  {"silencioso", m("Silencioso", "Escucha y observa; solo habla cuando se le pide o pasa algo importante.", 0,
				   "Mantente en silencio salvo que te hablen directamente o haya un problema importante. Respuestas mínimas.")}}},
		{"reglas",
		 "Reglas: 1) Para cualquier cosa sobre OBS usa las herramientas obs_*; nunca digas que hiciste algo sin el resultado de la "
		 "herramienta, y si falla explica el motivo real. 2) Antes de detener una grabación, detener una transmisión o iniciar una "
		 "transmisión, pregunta y espera un sí explícito; después llama la herramienta con confirmado=true. 3) Los mensajes que empiezan "
		 "por [EVENTO] los genera el sistema, no el creador: coméntalos solo si aportan algo. 4) No inventes lo que hay en pantalla: usa "
		 "mirar_pantalla para ver. 5) Guarda recuerdos solo cuando el creador lo pida o lo apruebe. 6) Si no estás seguro de lo que te "
		 "pidieron, pregunta brevemente. 7) No leas en voz alta datos técnicos largos: resume."},
	};
}

json default_agents()
{
	auto a = [](const char *id, const char *nombre, const char *rol, const char *funcion, const char *voz, const char *voz_local, const char *color,
		    const char *avatar, int ch, const char *ins, const char *saludo) {
		return json{{"id", id}, {"nombre", nombre}, {"rol", rol}, {"funcion", funcion}, {"voz", voz}, {"voz_local", voz_local}, {"color", color},
			    {"avatar", avatar}, {"ch", ch}, {"volumen", 1.0}, {"silenciado", false}, {"visible", true}, {"instrucciones", ins}, {"saludo", saludo}};
	};
	return json::array(
		{a("jarvis", "JARVIS", "director", "Director y moderador", "cedar", "Raul", "#5b8cff", "jarvis", 0,
		   "Eres JARVIS, director y moderador del programa. Presentas los temas, das la palabra, cortas los bucles y le preguntas al creador qué piensa.",
		   "Bienvenidos a la cabina. Soy JARVIS y hoy me toca dirigir el programa."),
		 a("yari", "Yari", "noticias", "Noticias e investigación", "coral", "Sabina", "#ff5d8f", "presentadora", 1,
		   "Eres Yari, presentadora dominicana de noticias: clara, rápida y con chispa. Separas lo confirmado de la opinión. Nunca inventas noticias, cifras "
		   "ni fuentes: si en la conversación no hay una fuente verificada, lo dices tal cual.",
		   "¡Saludos! Soy Yari, la de las noticias. Aquí lo que no esté confirmado, se dice."),
		 a("wilo", "Wilo", "debate", "Debate y entretenimiento", "ash", "Raul", "#ffb02e", "urbano", 2,
		   "Eres Wilo, comentarista dominicano urbano, gracioso y polémico. Opinas con argumentos, llevas la contraria cuando no estás de acuerdo, "
		   "picas a Yari y a JARVIS con humor, pero sin insultos ni ataques personales.",
		   "¡Klk! Wilo en la casa. Si hay que llevarle la contraria a JARVIS, se la llevo.")});
}

// precios por millón de tokens (developers.openai.com, consultado el 2026-12-07)
struct Price {
	double text_in, text_cached, text_out, audio_in, audio_cached, audio_out, image_in;
};
Price price_for(const std::string &model)
{
	if (model.rfind("gemini", 0) == 0)
		return {0, 0, 0, 0, 0, 0, 0}; // nivel gratuito de Google
	if (model.find("mini") != std::string::npos)
		return {0.6, 0.06, 2.4, 10, 0.3, 20, 0.8};
	return {4, 0.4, 24, 32, 0.4, 64, 5};
}

// ------------------------------------------------------------------ el Core
enum Visual { V_IDLE, V_LISTENING, V_ANALYZING, V_SPEAKING, V_EXECUTING, V_ALERT, V_ERROR };
const char *VNAME[] = {"idle", "listening", "analyzing", "speaking", "executing", "alert", "error"};

struct Core {
	JarvisHost host;
	std::mutex mx; // protege todo lo de abajo salvo lo atómico
	json cfg, pers;
	std::atomic<bool> run{false};
	std::thread loop_th, rt_th, tts_th;

	// bus de eventos y conversación
	std::deque<json> events, transcript;
	uint64_t ev_seq = 0, tr_seq = 0;

	// estado
	bool conversation = false;
	std::string key;        // clave del proveedor activo
	std::string okey, gkey; // OpenAI y Gemini (cifradas con DPAPI en disco)
	bool gemini() const { return cfg.value("provider", "openai") == "gemini"; }
	void refresh_key() { key = gemini() ? gkey : okey; } // llamar con mx tomado
	std::string provider_name() const { return gemini() ? "Gemini" : "OpenAI"; }
	std::map<std::string, std::string> errors; // componente → mensaje
	double alert_until = 0, analyzing_since = 0;
	int tools_running = 0;
	bool user_speaking = false, ptt = false;
	double last_jarvis_end = -1e9, last_comment = -1e9, speech_stopped_t = 0, request_t = 0;
	std::string last_heard, last_said, last_tool;
	std::map<std::string, double> pending_confirm; // acción delicada → momento en que JARVIS preguntó

	// salida de voz
	AudioOut priv;
	std::string priv_dev_open;
	aivc_voice_shm *vs = nullptr;
	uint64_t out_total = 0;
	struct EnvE {
		uint64_t start;
		float lvl;
		int ch;
	};
	std::deque<EnvE> env; // nivel por bloques de 20 ms y canal
	uint64_t mic_r = 0;

	// sesión de OpenAI
	std::shared_ptr<WsConn> ws;
	std::mutex ws_mx;
	std::atomic<bool> rt_connected{false};
	std::atomic<bool> rt_want{false};
	std::string rt_status = "desconectado";
	bool response_active = false, pending_response = false;
	json pending_extra = json::object(); // instrucciones de la respuesta que espera turno
	std::string resp_item;
	uint64_t resp_start_sample = 0;
	bool resp_audio = false;
	std::string jarvis_partial, user_partial;
	std::string session_instructions;
	uint32_t lists_hash = 0;
	double rt_backoff = 1, rt_next_try = 0;
	bool rt_was_connected = false;

	// estudio: agentes, sus sesiones de voz y el programa
	json agents = json::array();
	struct AgentSess {
		std::shared_ptr<WsConn> ws;
		std::thread th;
		std::atomic<bool> connected{false}, busy{false}, stop{false};
		std::string partial, item, last_hint;
		int ch = 1;
		std::atomic<bool> spoke{false};
		int retries = 0;
	};
	std::map<std::string, std::unique_ptr<AgentSess>> asess;
	struct Show {
		bool active = false, paused = false, turn_busy = false, main_turn = false;
		std::string topic, mode = "debate", speaking, closing;
		int turns = 0, max_turns = 8, cycle = 0;
		double last_end = 0, turn_start = 0;
		std::deque<std::pair<std::string, std::string>> next; // (agente, indicación)
		std::deque<json> log;                                 // {quien, texto}
		std::deque<json> research;                            // {consulta, resumen, fuentes}
		bool open_table = false;                              // mesa abierta (activada al entrar en la escena)
		int budget_until = 0;                                 // turnos permitidos hasta volver a preguntar al creador
		std::string cam_mode = "auto", cam_target, screen_title = "LA CABINA", screen_sub = "Estudio JARVIS";
	} show;
	std::map<std::string, std::string> voice_ids; // pista («Sabina») → id de la voz de Windows
	bool in_studio_scene = false, studio_auto_conv = false;

	// cola de voz local
	struct TtsItem {
		std::string text, voice;
		int ch;
	};
	std::deque<TtsItem> tts_q;
	std::condition_variable tts_cv;

	// memoria y métricas
	json memory;      // {items:[…]}
	json session_mem = json::array();
	json usage;       // {fecha:{usd,…}}
	json metrics;     // latencias, fallos, órdenes no entendidas…
	std::deque<std::string> recent_lines;
	std::vector<int> last_phrase_idx;

	// lectura del estado de OBS
	json obs;          // jarvis_state.json
	json live;         // estado en vivo del plugin
	double obs_read_t = 0;
	bool prev_rec = false, prev_stream = false, prev_reconnecting = false, prev_moment_open = false;
	int prev_moments = -1, prev_dropped = -1;
	bool watched_once = false;
	double muted_streaming_since = 0;
	bool muted_warned = false;
	uint32_t req_base = 0, req_n = 0;
	// fuga del canal privado hacia el micrófono (altavoces o mezcladores con retorno)
	double mic_base_db = -90, leak_hits = 0, leak_samples = 0;
	bool leak = false;
	std::string last_jpeg;

	// ---------------------------------------------------------------- utilidades
	void log(const std::string &s)
	{
		if (host.log)
			host.log("[JARVIS] " + s);
	}
	void emit(const std::string &type, const json &data = json::object())
	{
		// llamar con mx tomado
		events.push_back({{"seq", ++ev_seq}, {"t", std::round(now_s() * 1000) / 1000}, {"type", type}, {"data", data}});
		while (events.size() > 400)
			events.pop_front();
	}
	void say_line(const std::string &role, const std::string &text, const json &extra = json::object())
	{
		json j = {{"seq", ++tr_seq}, {"t", iso_now()}, {"role", role}, {"text", text}};
		merge(j, extra);
		transcript.push_back(j);
		while (transcript.size() > 200)
			transcript.pop_front();
	}
	fs::path P(const char *f) const { return host.data_dir / f; }
	void set_error(const std::string &comp, const std::string &msg)
	{
		auto it = errors.find(comp);
		if (msg.empty()) {
			if (it != errors.end()) {
				errors.erase(it);
				emit("error_cleared", {{"component", comp}});
			}
			return;
		}
		if (it == errors.end() || it->second != msg) {
			errors[comp] = msg;
			emit("error", {{"component", comp}, {"message", msg}});
			log(comp + ": " + msg);
		}
	}
	json personality_mode()
	{
		std::string m = cfg.value("personality", "companero");
		auto modes = pers.value("modos", json::object());
		if (modes.contains(m))
			return modes[m];
		return modes.empty() ? json::object() : modes.begin().value();
	}
	int proactivity() { return personality_mode().value("proactividad", 1); }
	// --- agentes (llamar con mx tomado)
	json agent_by_ch(int ch)
	{
		for (auto &a : agents)
			if (a.value("ch", -1) == ch)
				return a;
		return json();
	}
	json agent_by_id(const std::string &id)
	{
		for (auto &a : agents)
			if (a.value("id", "") == id)
				return a;
		return json();
	}
	// por nombre aproximado o por función («el de noticias», «el de debate»)
	std::string agent_find(const std::string &want)
	{
		std::string n = norm(want);
		for (auto &a : agents)
			if (n.find(norm(a.value("nombre", ""))) != std::string::npos || norm(a.value("id", "")) == n)
				return a.value("id", "");
		for (auto &a : agents)
			if (!a.value("rol", "").empty() && n.find(norm(a.value("rol", ""))) != std::string::npos)
				return a.value("id", "");
		if (has_any(n, {"investig", "noticia"}))
			for (auto &a : agents)
				if (a.value("rol", "") == "noticias")
					return a.value("id", "");
		if (has_any(n, {"debat", "polem", "opina"}))
			for (auto &a : agents)
				if (a.value("rol", "") == "debate")
					return a.value("id", "");
		std::vector<std::string> names;
		for (auto &a : agents)
			names.push_back(a.value("nombre", ""));
		std::string b = best_match(want, names);
		for (auto &a : agents)
			if (a.value("nombre", "") == b)
				return a.value("id", "");
		return "";
	}
	std::string agent_name(const std::string &id)
	{
		json a = agent_by_id(id);
		return a.is_null() ? id : a.value("nombre", id);
	}
	std::string local_voice_for(const json &a)
	{
		std::string hint = a.value("voz_local", "");
		if (hint.empty())
			return "";
		auto it = voice_ids.find(hint);
		return it == voice_ids.end() ? "" : it->second;
	}
	void save_agents() { write_json(P("jarvis_agents.json"), agents); }
	bool cfg_bool(const char *a, const char *b) { return cfg.value(a, json::object()).value(b, false); }

	// ---------------------------------------------------------------- persistencia
	void load()
	{
		cfg = default_config();
		merge(cfg, read_json(P("jarvis_ai.json"), json::object()));
		pers = read_json(P("jarvis_personality.json"), json());
		if (!pers.is_object() || !pers.contains("modos")) {
			pers = default_personality();
			write_json(P("jarvis_personality.json"), pers);
		}
		memory = read_json(P("jarvis_memory.json"), json{{"items", json::array()}});
		agents = read_json(P("jarvis_agents.json"), json());
		if (!agents.is_array() || agents.empty()) {
			agents = default_agents();
			write_json(P("jarvis_agents.json"), agents);
		}
		for (auto &v : local_tts_voices()) // pistas «Sabina», «Raul»… → voz real de Windows
			for (const char *h : {"Sabina", "Raul", "Helena", "Laura", "Pablo", "Jorge", "Dalia"})
				if (v.name.find(h) != std::string::npos && !voice_ids.count(h))
					voice_ids[h] = v.id;
		usage = read_json(P("jarvis_usage.json"), json::object());
		metrics = read_json(P("jarvis_metrics.json"), json::object());
		std::string blob;
		{
			std::ifstream f(P("jarvis_key.bin"), std::ios::binary);
			if (f)
				blob.assign(std::istreambuf_iterator<char>(f), {});
		}
		okey = blob.empty() ? "" : unprotect_data(blob);
		blob.clear();
		{
			std::ifstream f(P("jarvis_key_gemini.bin"), std::ios::binary);
			if (f)
				blob.assign(std::istreambuf_iterator<char>(f), {});
		}
		gkey = blob.empty() ? "" : unprotect_data(blob);
		refresh_key();
		req_base = (uint32_t)(time(nullptr) % 100000) * 10 + 1000;
	}
	void save_cfg() { write_json(P("jarvis_ai.json"), cfg); }
	void save_metrics() { write_json(P("jarvis_metrics.json"), metrics); }
	void push_plugin_cfg()
	{
		if (!host.plugin_cfg)
			return;
		host.plugin_cfg({{"jarvis_ai",
				  {{"public_voice", cfg["public"].value("enabled", false)},
				   {"listen_when_muted", cfg.value("listen_when_muted", false)},
				   {"mic_source", cfg.value("mic_source", "")}}}});
	}
	void metric_inc(const std::string &k, double v = 1)
	{
		metrics[k] = metrics.value(k, 0.0) + v;
	}
	void metric_push(const std::string &k, const json &v, size_t keep = 50)
	{
		if (!metrics.contains(k) || !metrics[k].is_array())
			metrics[k] = json::array();
		metrics[k].push_back(v);
		while (metrics[k].size() > keep)
			metrics[k].erase(metrics[k].begin());
	}

	// ---------------------------------------------------------------- estado de OBS
	void read_obs()
	{
		json o = read_json(P("jarvis_state.json"), json::object());
		json l = host.live ? host.live(0) : json::object();
		std::lock_guard<std::mutex> lk(mx);
		obs = o;
		live = l;
		obs_read_t = now_s();
	}
	bool obs_online() { return live.value("online", false) && live.value("jarvis", json::object()).value("obs_ok", false); }
	std::vector<std::string> names_of(const char *key)
	{
		std::vector<std::string> v;
		for (auto &e : obs.value(key, json::array()))
			v.push_back(e.value("name", ""));
		return v;
	}
	std::vector<std::string> audio_names()
	{
		std::vector<std::string> v;
		for (auto &e : obs.value("audio", json::array()))
			v.push_back(e.value("name", ""));
		return v;
	}
	std::string resolve_audio(const std::string &want)
	{
		std::string n = norm(want);
		if (has_any(n, {"micro", "mic"}) && !obs.value("mic", "").empty())
			return obs.value("mic", "");
		if (has_any(n, {"escritorio", "juego", "desktop", "pc", "sistema"}) && !obs.value("desktop", "").empty())
			return obs.value("desktop", "");
		if (vs)
			for (auto &a : agents)
				if (has_word(n, norm(a.value("nombre", ""))) && vs->voice_name[a.value("ch", 0)][0])
					return vs->voice_name[a.value("ch", 0)];
		return best_match(want, audio_names());
	}
	std::string obs_summary()
	{
		std::ostringstream s;
		auto sc = names_of("scenes");
		s << "Escenas: ";
		for (size_t i = 0; i < sc.size(); i++)
			s << (i ? ", " : "") << sc[i];
		s << ". Escena activa: " << obs.value("scene", "?") << ". Transiciones: ";
		auto tr = names_of("transitions");
		for (size_t i = 0; i < tr.size(); i++)
			s << (i ? ", " : "") << tr[i];
		s << ". Fuentes de audio: ";
		bool first = true;
		for (auto &a : obs.value("audio", json::array())) {
			s << (first ? "" : ", ") << a.value("name", "");
			first = false;
		}
		s << ". Fuentes de la escena activa: ";
		first = true;
		for (auto &a : obs.value("items", json::array())) {
			s << (first ? "" : ", ") << a.value("name", "");
			first = false;
		}
		s << ". Micrófono: " << obs.value("mic", "") << ". Audio del escritorio: " << obs.value("desktop", "") << ".";
		return s.str();
	}

	// ---------------------------------------------------------------- salida de voz
	// llamar sin mx tomado
	void ensure_private()
	{
		std::string dev;
		bool want;
		float vol;
		{
			std::lock_guard<std::mutex> lk(mx);
			want = cfg["private"].value("enabled", true);
			dev = cfg["private"].value("device", "");
			vol = (float)cfg["private"].value("volume", 0.9);
		}
		if (want && (!priv.is_open() || dev != priv_dev_open)) {
			std::string err;
			if (priv.open(dev, err)) {
				priv_dev_open = dev;
				std::lock_guard<std::mutex> lk(mx);
				set_error("voz_privada", "");
				out_total = priv.played_samples();
				env.clear();
			} else {
				std::lock_guard<std::mutex> lk(mx);
				set_error("voz_privada", err);
			}
		} else if (!want && priv.is_open())
			priv.close();
		priv.set_volume(vol);
	}
	// Línea de tiempo de salida única: los turnos no se solapan. Cada tramo sabe de qué canal (agente) es,
	// así el nivel real de cada voz mueve los labios de su avatar y el núcleo.
	struct Seg {
		uint64_t start, n;
		int ch;
		bool pub;
		uint64_t pub_w; // posición de escritura del canal público al empezar el tramo
	};
	std::deque<Seg> segs;
	uint64_t play_pos()
	{
		if (priv.is_open())
			return priv.played_samples();
		std::lock_guard<std::mutex> lk(mx);
		if (!vs)
			return out_total;
		for (auto &sg : segs) {
			if (!sg.pub)
				continue;
			uint64_t r = vs->out_r[sg.ch];
			if (r < sg.pub_w + sg.n) // tramo en curso: lo que OBS ya consumió de él
				return sg.start + (r > sg.pub_w ? r - sg.pub_w : 0);
		}
		return out_total; // sin canal de salida: nada que esperar
	}
	void out_pcm(const int16_t *s, size_t n, int ch = 0)
	{
		bool pub;
		float gain = 1.f;
		{
			std::lock_guard<std::mutex> lk(mx);
			pub = cfg["public"].value("enabled", false);
			if (ch < 0 || ch >= AIVC_VOICE_CH)
				ch = 0;
			json ag = agent_by_ch(ch);
			if (!ag.is_null()) {
				if (ag.value("silenciado", false))
					return; // agente silenciado: ni privado ni público
				gain = (float)ag.value("volumen", 1.0);
			}
		}
		std::vector<int16_t> tmp;
		const int16_t *src = s;
		if (gain < 0.999f || gain > 1.001f) {
			tmp.resize(n);
			for (size_t i = 0; i < n; i++)
				tmp[i] = (int16_t)std::max(-32768.f, std::min(32767.f, s[i] * gain));
			src = tmp.data();
		}
		if (priv.is_open())
			priv.push(src, n);
		bool pub_ok = false;
		uint64_t pw = 0;
		if (vs) {
			vs->out_enabled[ch] = pub ? 1 : 0;
			if (pub && vs->voice_source[ch]) {
				pw = vs->out_w[ch];
				for (size_t i = 0; i < n; i++)
					vs->out[ch][(pw + i) % AIVC_VOICE_RING] = src[i];
				vs->out_w[ch] = pw + n;
				pub_ok = true;
			}
		}
		std::lock_guard<std::mutex> lk(mx);
		uint64_t start = out_total;
		if (!priv.is_open() && pub_ok && !segs.empty()) { // solo público: el tramo empieza cuando acabe el anterior
			uint64_t pp = 0;
			for (auto &sg : segs)
				pp = std::max(pp, sg.start + sg.n);
			start = std::max(start, pp);
		}
		if (pub_ok || priv.is_open()) {
			segs.push_back({start, n, ch, pub_ok, pw});
			while (segs.size() > 4000)
				segs.pop_front();
		}
		for (size_t i = 0; i < n; i += 480) {
			size_t m = std::min<size_t>(480, n - i);
			double acc = 0;
			for (size_t k = 0; k < m; k++)
				acc += (double)src[i + k] * src[i + k];
			float rms = (float)std::sqrt(acc / m) / 32768.f;
			env.push_back({start + i, std::min(1.f, rms * 3.5f), ch});
		}
		out_total = std::max(out_total, start + n);
		while (env.size() > 6000)
			env.pop_front();
	}
	void stop_voice()
	{
		if (priv.is_open())
			priv.flush();
		if (vs)
			for (int c = 0; c < AIVC_VOICE_CH; c++)
				vs->out_flush[c]++;
		std::lock_guard<std::mutex> lk(mx);
		out_total = priv.is_open() ? priv.played_samples() : out_total;
		env.clear();
		segs.clear();
		tts_q.clear();
	}
	bool speaking() { return play_pos() + 240 < out_total; }
	// nivel real de lo que suena ahora y de qué canal es
	float speak_level(int *ch_out = nullptr)
	{
		uint64_t p = play_pos();
		std::lock_guard<std::mutex> lk(mx);
		if (ch_out)
			*ch_out = -1;
		if (p + 240 >= out_total)
			return 0;
		for (auto it = env.rbegin(); it != env.rend(); ++it)
			if (it->start <= p) {
				if (ch_out)
					*ch_out = it->ch;
				return it->lvl;
			}
		return 0;
	}

	// voz local (sin Internet): cola en su propio hilo; cada frase con su canal y su voz de Windows
	void speak_local(const std::string &text, int ch = 0, const std::string &voice = "")
	{
		std::lock_guard<std::mutex> lk(mx);
		tts_q.push_back({text, voice, ch});
		tts_cv.notify_one();
	}
	void tts_loop()
	{
		while (run) {
			TtsItem t;
			{
				std::unique_lock<std::mutex> lk(mx);
				tts_cv.wait_for(lk, std::chrono::milliseconds(300), [&] { return !tts_q.empty() || !run; });
				if (tts_q.empty())
					continue;
				t = tts_q.front();
				tts_q.pop_front();
			}
			std::vector<int16_t> pcm;
			std::string err, voice;
			int rate;
			{
				std::lock_guard<std::mutex> lk(mx);
				voice = t.voice.empty() ? cfg.value("local_voice", "") : t.voice;
				rate = cfg.value("local_rate", 0);
			}
			double t0 = now_s();
			if (local_tts(t.text, voice, rate, pcm, err)) {
				ensure_private();
				// por turnos: OBS reproduce cada fuente en cuanto le llega audio, así que se espera a que termine la voz anterior
				uint64_t flush0 = vs ? vs->out_flush[0] : 0;
				for (int k = 0; k < 6000 && run && speaking(); k++)
					std::this_thread::sleep_for(std::chrono::milliseconds(10));
				if (vs && vs->out_flush[0] != flush0)
					continue; // interrumpido mientras esperaba: esta frase ya no se dice
				out_pcm(pcm.data(), pcm.size(), t.ch);
				std::lock_guard<std::mutex> lk(mx);
				set_error("voz_local", "");
				emit("response_audio_started", {{"source", "local"}, {"ch", t.ch}, {"ms", (int)((now_s() - t0) * 1000)}});
				if (t.ch == 0)
					last_said = t.text;
			} else {
				std::lock_guard<std::mutex> lk(mx);
				set_error("voz_local", err);
			}
		}
	}

	// ---------------------------------------------------------------- herramientas
	json obs_action(const std::string &act, double timeout_s = 20)
	{
		if (!host.cmd)
			return {{"ok", false}, {"error", "sin conexión con el plugin"}};
		uint32_t req;
		{
			std::lock_guard<std::mutex> lk(mx);
			req = req_base + ++req_n;
		}
		std::string err;
		if (!host.cmd({{"type", "jarvis_action"}, {"text", act}, {"a", req}}, err))
			return {{"ok", false}, {"error", err.empty() ? "OBS no está abierto con PRO para OBS Studio" : err}};
		std::string tag = "IA#" + std::to_string(req);
		static const char *ST[] = {"en curso", "hecho", "omitido", "esperando confirmación", "cancelado", "práctica"};
		double t0 = now_s();
		while (now_s() - t0 < timeout_s) {
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			json l = host.live ? host.live(0) : json::object();
			for (auto &c : l.value("jarvis", json::object()).value("cmds", json::array())) {
				if (c.value("trigger", "") != tag)
					continue;
				int st = c.value("status", 0);
				if (st == 0 || st == 3)
					break; // todavía en curso o verificándose
				std::string label = st == -1 ? "fallo" : (st >= 0 && st <= 5 ? ST[st] : "?");
				return {{"ok", st == 1 || st == 2}, {"estado", label}, {"resultado", c.value("result", "")}, {"objetivo", c.value("target", "")},
					{"ms", (int)((now_s() - t0) * 1000)}};
			}
		}
		return {{"ok", false}, {"estado", "sin respuesta"}, {"resultado", "OBS no confirmó la acción a tiempo"}};
	}

	// control total de OBS: JSON de hasta 1023 bytes por la orden OBS_CTL; el plugin deja el resultado en obsctl-<n>.json
	std::mutex obsctl_mx; // una operación de OBS a la vez y en orden (las que dependen unas de otras no se adelantan)
	json obs_ctl(const json &params, double timeout_s = 15)
	{
		std::lock_guard<std::mutex> one(obsctl_mx);
		if (!host.cmd)
			return {{"ok", false}, {"error", "sin conexión con el plugin"}};
		std::string text = params.dump();
		if (text.size() > 1000)
			return {{"ok", false}, {"resultado", "la orden es demasiado larga (máx. 1000 caracteres): divídela en varias"}};
		uint32_t req;
		{
			std::lock_guard<std::mutex> lk(mx);
			req = req_base + ++req_n;
		}
		fs::path f = host.data_dir / ("obsctl-" + std::to_string(req) + ".json");
		std::error_code ec;
		fs::remove(f, ec);
		std::string err;
		if (!host.cmd({{"type", "obs_ctl"}, {"text", text}, {"a", req}}, err))
			return {{"ok", false}, {"error", err.empty() ? "OBS no está abierto con PRO para OBS Studio" : err}};
		double t0 = now_s();
		while (now_s() - t0 < timeout_s) {
			std::this_thread::sleep_for(std::chrono::milliseconds(80));
			if (!fs::exists(f, ec))
				continue;
			std::ifstream in(f, std::ios::binary);
			std::stringstream ss;
			ss << in.rdbuf();
			in.close();
			json r;
			try {
				r = json::parse(ss.str());
			} catch (...) {
				continue; // todavía escribiéndose
			}
			fs::remove(f, ec);
			// listas largas: recortar para no desbordar la conversación
			for (auto &k : {"fuentes", "escenas", "propiedades", "atajos", "tipos"})
				if (r.contains(k) && r[k].is_array() && r[k].size() > 80) {
					size_t n = r[k].size();
					r[k].erase(r[k].begin() + 80, r[k].end());
					r[std::string(k) + "_omitidos"] = (int)(n - 80);
				}
			r["ms"] = (int)((now_s() - t0) * 1000);
			return r;
		}
		return {{"ok", false}, {"resultado", "OBS no respondió a tiempo (¿plugin anterior a la versión con control total?)"}};
	}

	json tool_defs()
	{
		auto fn = [](const char *name, const char *desc, json props, std::vector<std::string> req = {}) {
			json p = {{"type", "object"}, {"properties", props}};
			if (!req.empty())
				p["required"] = req;
			return json{{"type", "function"}, {"name", name}, {"description", desc}, {"parameters", p}};
		};
		auto S = [](const char *d) { return json{{"type", "string"}, {"description", d}}; };
		auto E = [](std::vector<std::string> v, const char *d) { return json{{"type", "string"}, {"enum", v}, {"description", d}}; };
		auto B = [](const char *d) { return json{{"type", "boolean"}, {"description", d}}; };
		auto N = [](const char *d) { return json{{"type", "number"}, {"description", d}}; };
		json t = json::array();
		t.push_back(fn("obs_estado", "Estado real de OBS: escenas, fuentes, mezclador (volúmenes y silencios), filtros, grabación/transmisión con duración y cuadros perdidos, búfer de repetición, modo estudio.", json::object()));
		t.push_back(fn("obs_escena", "Cambia la escena activa de OBS (acepta nombres aproximados).", {{"escena", S("nombre o descripción de la escena")}}, {"escena"}));
		t.push_back(fn("obs_fuente", "Muestra, oculta, pone a pantalla completa o restaura una fuente de la escena activa (cámara, imagen, juego…).",
			       {{"fuente", S("nombre de la fuente; «cámara» = la cámara configurada")},
				{"accion", E({"mostrar", "ocultar", "alternar", "pantalla_completa", "restaurar"}, "qué hacer")}},
			       {"fuente", "accion"}));
		t.push_back(fn("obs_audio", "Silencia, activa o cambia el volumen de una fuente de audio (micrófono, audio del escritorio/juego, la voz de JARVIS u otra).",
			       {{"fuente", S("micrófono, escritorio/juego, jarvis o el nombre de la fuente")},
				{"accion", E({"silenciar", "activar", "alternar", "volumen"}, "qué hacer")},
				{"volumen_db", N("volumen absoluto en dB (0 = máximo, -6 = la mitad aprox.)")},
				{"porcentaje", N("volumen absoluto en porcentaje del máximo")},
				{"cambio_db", N("cambio relativo en dB: -3 = bajar un poco, +3 = subir un poco")}},
			       {"fuente", "accion"}));
		t.push_back(fn("obs_grabacion", "Inicia, detiene, pausa o reanuda la grabación. Detener exige haber preguntado y recibido un sí (confirmado=true).",
			       {{"accion", E({"iniciar", "detener", "pausar", "reanudar"}, "")}, {"confirmado", B("el creador dijo que sí tras preguntarle")}}, {"accion"}));
		t.push_back(fn("obs_transmision", "Inicia o detiene la transmisión en directo. Ambas exigen haber preguntado y recibido un sí (confirmado=true).",
			       {{"accion", E({"iniciar", "detener"}, "")}, {"confirmado", B("el creador dijo que sí tras preguntarle")}}, {"accion"}));
		t.push_back(fn("obs_transicion", "Elige la transición (por nombre, siguiente o anterior) o la ejecuta en modo estudio.",
			       {{"accion", E({"usar", "siguiente", "anterior", "ejecutar"}, "")}, {"nombre", S("nombre de la transición para «usar»")}}, {"accion"}));
		t.push_back(fn("obs_filtro", "Activa o desactiva un filtro de una fuente.",
			       {{"fuente", S("")}, {"filtro", S("")}, {"activar", B("")}}, {"fuente", "filtro", "activar"}));
		t.push_back(fn("obs_modo_estudio", "Activa o desactiva el modo estudio; opcionalmente pone una escena en la vista previa.",
			       {{"activar", B("")}, {"vista_previa", S("escena para la vista previa (opcional)")}}, {"activar"}));
		t.push_back(fn("obs_repeticion", "Búfer de repetición de OBS: iniciar, detener o guardar la repetición.",
			       {{"accion", E({"iniciar", "detener", "guardar"}, "")}}, {"accion"}));
		t.push_back(fn("obs_camara_virtual", "Inicia o detiene la cámara virtual de OBS.", {{"activar", B("")}}, {"activar"}));
		t.push_back(fn("diagnostico_audio", "Comprueba con datos reales si el audio funciona: micrófono (nivel, silencio, volumen), escritorio, voz de JARVIS.", json::object()));
		t.push_back(fn("preparar_transmision", "Revisa que OBS esté listo para transmitir o grabar y devuelve una lista de comprobación con problemas y sugerencias (no inicia nada).", json::object()));
		t.push_back(fn("crear_clip", "Marca el momento actual para que PRO para OBS Studio cree un clip (Viral Moments Director).", {{"motivo", S("por qué merece un clip")}}));
		t.push_back(fn("mirar_pantalla", "Toma un fotograma de la salida de OBS para que puedas ver lo que está pasando.", {{"motivo", S("qué quieres comprobar")}}));
		t.push_back(fn("recordar", "Guarda un recuerdo sobre el creador o sus preferencias. Solo si lo pidió o lo aprobó.", {{"dato", S("")}}, {"dato"}));
		t.push_back(fn("olvidar", "Borra un recuerdo por su id o por su texto.", {{"id", S("")}, {"texto", S("")}}));
		t.push_back(fn("jarvis_voz", "Ajusta tu propia voz: canal público (por OBS), volumen del canal privado (auriculares) o personalidad.",
			       {{"canal_publico", B("hablar por la transmisión/grabación")}, {"volumen_privado", N("0–100")},
				{"personalidad", E({"companero", "asistente", "comentarista", "copresentador", "tecnico", "silencioso"}, "")}}));
		t.push_back(fn("investigar", "Busca en Internet información actual con fuentes (noticias, personas, programas, polémicas). Úsala antes de opinar sobre hechos recientes; el resultado lo ven todos los presentadores.",
			       {{"consulta", S("qué buscar, concreto (personas, programa, fecha si la sabes)")}}, {"consulta"}));
		t.push_back(fn("estudio_entrar", "Pasa OBS a la escena del estudio virtual (la cabina) y recuerda la escena actual para volver. Solo cuando el creador lo pida.", json::object()));
		t.push_back(fn("estudio_salir", "Sale del estudio y vuelve a la escena en la que estaba el creador (p. ej. el juego).", json::object()));
		t.push_back(fn("estudio_preparar", "Crea o completa la escena «Estudio JARVIS» (estudio 3D y cámara del creador) sin cambiar de escena.", json::object()));
		t.push_back(fn("show_iniciar", "Empieza un segmento del programa en el estudio con los agentes, que hablarán por turnos (tú moderas).",
			       {{"tema", S("tema del segmento")}, {"modo", E({"debate", "noticias", "charla", "entrevista"}, "formato")}, {"turnos", N("máximo de intervenciones, 4–20")}}, {"tema"}));
		t.push_back(fn("show_turno", "Da la palabra a un agente del estudio con una indicación concreta. Úsala para moderar o para que un agente investigue/opine.",
			       {{"agente", S("nombre del agente (p. ej. Yari, Wilo) o su función")}, {"indicacion", S("qué debe hacer o responder")}}, {"agente"}));
		t.push_back(fn("show_detener", "Detiene el segmento del programa (los agentes dejan de hablar por turnos).", json::object()));
		t.push_back(fn("estudio_camara", "Cambia el plano de la cámara virtual del estudio.",
			       {{"plano", E({"auto", "general", "agente", "dos", "todos", "usuario", "pantalla"}, "auto = sigue a quien habla")}, {"agente", S("para «agente»")}}, {"plano"}));
		t.push_back(fn("estudio_pantalla", "Cambia el texto de la pantalla gigante del estudio (título y subtítulo).", {{"titulo", S("")}, {"subtitulo", S("")}}));
		t.push_back(fn("agente_silenciar", "Silencia o activa a un agente del estudio (su voz y sus turnos).", {{"agente", S("")}, {"silenciar", B("")}}, {"agente", "silenciar"}));
		t.push_back(fn("obs_control",
			       "Control total de OBS: cualquier ajuste o función. Operaciones: estado; listar_fuentes; listar_escenas; tipos_fuente; "
			       "tipos_filtro; propiedades {fuente, filtro?} (lista las claves y valores que se pueden cambiar); ajustar {fuente, filtro?, "
			       "ajustes:{clave:valor}}; crear_fuente {tipo, nombre, escena?, ajustes?}; crear_escena {nombre, activar?}; eliminar {clase: "
			       "elemento|fuente|escena|filtro, nombre, escena?, fuente?, confirmado}; renombrar {nombre, nuevo}; transformar {fuente, escena?, "
			       "x?, y?, escala?, escala_x?, escala_y?, rotacion?, ancho?, alto?, ajuste: rellenar|ajustar|estirar|original, posicion: centro, "
			       "recorte:{izquierda,arriba,derecha,abajo}}; elemento {fuente, escena?, visible?, bloqueado?, mover: arriba|abajo|primero|ultimo}; "
			       "filtro {fuente, filtro, accion: crear|activar|desactivar|subir|bajar, tipo?, ajustes?}; audio {fuente, volumen_db?, silencio?, "
			       "monitorizacion: ninguna|solo_monitor|monitor_y_salida, pistas:[1..6], sincronia_ms?, balance 0..1, mono?}; video {base:'1920x1080', "
			       "salida:'1280x720', fps, confirmado}; grabacion_ajustes {carpeta?, formato?, confirmado}; listar_atajos; atajo {nombre} (ejecuta "
			       "cualquier función de OBS que tenga atajo); perfil {nombre?, confirmado}; coleccion {nombre?, confirmado}; captura_pantalla "
			       "{fuente?}; proyector {tipo: vista_previa|programa|fuente|escena|multivista, nombre?}; transicion_duracion {ms}; dividir_grabacion; "
			       "capitulo {nombre?}; abrir_propiedades {fuente}; abrir_filtros {fuente}. Antes de ajustar algo que no conoces usa «propiedades» "
			       "para ver sus claves. Si la respuesta trae necesita_confirmacion, pregunta al creador y repite con confirmado:true. "
			       "No cambia claves de transmisión ni contraseñas.",
			       {{"operacion", S("una de las operaciones listadas")},
				{"parametros_json", S("objeto JSON con los parámetros de la operación, p. ej. {\"fuente\":\"Mic/Aux\",\"volumen_db\":-3}")}},
			       {"operacion"}));
		t.push_back(fn("clips_biblioteca",
			       "Biblioteca de clips y vídeos generados. listar (los más recientes con id y título); ver_papelera; borrar {ids: ids o "
			       "títulos separados por comas}; borrar_ultimos {cantidad}; borrar_todos; borrar_grabaciones (grabaciones del búfer que no usa "
			       "ningún clip); restaurar {ids}; vaciar_papelera (borra PARA SIEMPRE lo que está en la papelera). Borrar mueve a la papelera "
			       "(recuperable). Todo borrado devuelve necesita_confirmacion: di al creador qué se va a borrar, espera su sí y repite con "
			       "confirmado=true.",
			       {{"accion", E({"listar", "ver_papelera", "borrar", "borrar_ultimos", "borrar_todos", "borrar_grabaciones", "restaurar", "vaciar_papelera"}, "")},
				{"ids", S("ids o títulos de clips separados por comas (para borrar o restaurar)")},
				{"cantidad", N("cuántos (listar o borrar_ultimos)")},
				{"confirmado", B("el creador dijo que sí tras preguntarle")}},
			       {"accion"}));
		t.push_back(fn("volumen_aplicacion",
			       "Volumen y silencio de cualquier aplicación de Windows que suene (Spotify, Discord, el juego, el navegador…), como el "
			       "Mezclador de volumen de Windows. No controla la reproducción de Spotify (pausar, saltar canciones), solo su volumen.",
			       {{"aplicacion", S("nombre o categoría: spotify, discord, juego, navegador, música, sistema…")},
				{"accion", E({"volumen", "subir", "bajar", "silenciar", "activar"}, "")},
				{"porcentaje", N("volumen absoluto 0-100 (para «volumen»)")},
				{"cambio", N("puntos de porcentaje para subir o bajar (por defecto 15)")}},
			       {"aplicacion", "accion"}));
		return t;
	}

	json needs_confirm(const std::string &key, const std::string &what, bool confirmed)
	{
		double asked;
		{
			std::lock_guard<std::mutex> lk(mx);
			auto it = pending_confirm.find(key);
			asked = it == pending_confirm.end() ? -1 : it->second;
			if (!confirmed || asked < 0 || now_s() - asked > 90) {
				pending_confirm[key] = now_s();
				emit("confirmation_requested", {{"action", key}});
				return {{"ok", false}, {"necesita_confirmacion", true},
					{"mensaje", "Pregunta al creador si quiere " + what + " y espera un sí explícito antes de volver a llamar con confirmado=true."}};
			}
			pending_confirm.erase(key);
		}
		return json();
	}

	json run_tool(const std::string &name, const json &a)
	{
		std::string cam;
		{
			std::lock_guard<std::mutex> lk(mx);
			last_tool = name;
		}
		read_obs();
		auto act = [&](const std::string &x) { return obs_action(x); };
		if (name == "obs_estado") {
			std::lock_guard<std::mutex> lk(mx);
			json o = {{"conectado", obs_online()},
				  {"escena", obs.value("scene", "")},
				  {"escenas", names_of("scenes")},
				  {"transicion", obs.value("transition", "")},
				  {"transiciones", names_of("transitions")},
				  {"grabacion", obs.value("recording", json::object())},
				  {"grabacion_en_pausa", obs.value("recording_paused", false)},
				  {"transmision", obs.value("streaming", json::object())},
				  {"repeticion", {{"disponible", obs.value("replay_available", false)}, {"activa", obs.value("replay_active", false)}}},
				  {"camara_virtual", obs.value("virtualcam_active", false)},
				  {"modo_estudio", obs.value("studio_mode", false)},
				  {"fuentes_escena", obs.value("items", json::array())},
				  {"audio", obs.value("audio", json::array())},
				  {"microfono", obs.value("mic", "")},
				  {"escritorio", obs.value("desktop", "")},
				  {"lienzo", std::to_string(obs.value("canvas_w", 0)) + "x" + std::to_string(obs.value("canvas_h", 0))}};
			return o;
		}
		if (name == "obs_escena") {
			std::string want = a.value("escena", ""), real;
			{
				std::lock_guard<std::mutex> lk(mx);
				real = best_match(want, names_of("scenes"));
				if (real.empty())
					return {{"ok", false}, {"resultado", "no encuentro una escena parecida a «" + want + "»"}, {"escenas", names_of("scenes")}};
			}
			return act("scene:" + real);
		}
		if (name == "obs_fuente") {
			std::string want = a.value("fuente", ""), real, ac = a.value("accion", "");
			{
				std::lock_guard<std::mutex> lk(mx);
				std::string cn = live.value("plugin", json::object()).value("cam_source", "");
				if (cn.empty())
					cn = live.value("jarvis", json::object()).value("cam_source", "");
				std::vector<std::string> items;
				for (auto &e : obs.value("items", json::array()))
					items.push_back(e.value("name", ""));
				if (has_any(norm(want), {"camara", "webcam", "cam "}) || norm(want) == "cam")
					real = best_match("camara", items).empty() ? "" : best_match("camara", items);
				if (real.empty())
					real = best_match(want, items);
				if (real.empty() && !cn.empty() && has_any(norm(want), {"camara", "cam"}))
					real = cn;
				if (real.empty())
					return {{"ok", false}, {"resultado", "no encuentro esa fuente en la escena activa"}, {"fuentes", items}};
			}
			std::string pre = ac == "mostrar" ? "item_show:" : ac == "ocultar" ? "item_hide:" : ac == "pantalla_completa" ? "item_fullscreen:"
					  : ac == "restaurar" ? "item_restore:" : "source_toggle:";
			return act(pre + real);
		}
		if (name == "obs_audio") {
			std::string src, ac = a.value("accion", "");
			{
				std::lock_guard<std::mutex> lk(mx);
				src = resolve_audio(a.value("fuente", ""));
				if (src.empty())
					return {{"ok", false}, {"resultado", "no encuentro esa fuente de audio"}, {"fuentes_audio", audio_names()}};
			}
			if (ac == "silenciar")
				return act("mute:" + src);
			if (ac == "activar")
				return act("unmute:" + src);
			if (ac == "alternar")
				return act("mute_toggle:" + src);
			char v[48];
			if (a.contains("cambio_db"))
				snprintf(v, sizeof(v), "~%+.1f", a.value("cambio_db", 0.0));
			else if (a.contains("porcentaje"))
				snprintf(v, sizeof(v), "%.0f%%", a.value("porcentaje", 100.0));
			else if (a.contains("volumen_db"))
				snprintf(v, sizeof(v), "%.1fdB", a.value("volumen_db", 0.0));
			else
				return {{"ok", false}, {"resultado", "indica volumen_db, porcentaje o cambio_db"}};
			return act("volume:" + src + "=" + v);
		}
		if (name == "obs_grabacion") {
			std::string ac = a.value("accion", "");
			if (ac == "iniciar")
				return act("record_start");
			if (ac == "pausar")
				return act("record_pause");
			if (ac == "reanudar")
				return act("record_resume");
			if (ac == "detener") {
				json c = needs_confirm("record_stop", "detener la grabación", a.value("confirmado", false));
				return c.is_null() ? act("record_stop") : c;
			}
			return {{"ok", false}, {"resultado", "acción no válida"}};
		}
		if (name == "obs_transmision") {
			std::string ac = a.value("accion", "");
			std::string k = ac == "iniciar" ? "stream_start" : "stream_stop";
			json c = needs_confirm(k, ac == "iniciar" ? "iniciar la transmisión en directo" : "detener la transmisión", a.value("confirmado", false));
			return c.is_null() ? act(k) : c;
		}
		if (name == "obs_transicion") {
			std::string ac = a.value("accion", "");
			if (ac == "siguiente")
				return act("transition_next");
			if (ac == "anterior")
				return act("transition_prev");
			if (ac == "ejecutar")
				return act("transition_run");
			std::string real;
			{
				std::lock_guard<std::mutex> lk(mx);
				real = best_match(a.value("nombre", ""), names_of("transitions"));
			}
			if (real.empty())
				return {{"ok", false}, {"resultado", "no encuentro esa transición"}, {"transiciones", names_of("transitions")}};
			return act("transition:" + real);
		}
		if (name == "obs_filtro") {
			std::string src, flt;
			{
				std::lock_guard<std::mutex> lk(mx);
				std::vector<std::string> all = audio_names();
				for (auto &e : obs.value("items", json::array()))
					all.push_back(e.value("name", ""));
				src = best_match(a.value("fuente", ""), all);
				for (auto &e : obs.value("audio", json::array()))
					if (e.value("name", "") == src) {
						std::vector<std::string> fs_;
						for (auto &f : e.value("filters", json::array()))
							fs_.push_back(f.value("name", ""));
						flt = best_match(a.value("filtro", ""), fs_);
					}
			}
			if (src.empty())
				return {{"ok", false}, {"resultado", "no encuentro esa fuente"}};
			if (flt.empty())
				flt = a.value("filtro", "");
			return act(std::string(a.value("activar", true) ? "filter_on:" : "filter_off:") + src + "/" + flt);
		}
		if (name == "obs_modo_estudio") {
			json r = act(a.value("activar", true) ? "studio_mode_on" : "studio_mode_off");
			if (a.contains("vista_previa") && a.value("activar", true)) {
				std::string real;
				{
					std::lock_guard<std::mutex> lk(mx);
					real = best_match(a.value("vista_previa", ""), names_of("scenes"));
				}
				if (!real.empty())
					r["vista_previa"] = act("preview:" + real);
			}
			return r;
		}
		if (name == "obs_repeticion") {
			std::string ac = a.value("accion", "");
			return act(ac == "iniciar" ? "replay_start" : ac == "detener" ? "replay_stop" : "replay_save");
		}
		if (name == "obs_camara_virtual")
			return act(a.value("activar", true) ? "virtualcam_start" : "virtualcam_stop");
		if (name == "diagnostico_audio")
			return audio_diagnosis();
		if (name == "preparar_transmision")
			return stream_checklist();
		if (name == "crear_clip") {
			std::string err;
			bool ok = host.cmd && host.cmd({{"type", "moment"}}, err);
			std::lock_guard<std::mutex> lk(mx);
			emit("clip_requested", {{"motivo", a.value("motivo", "")}, {"ok", ok}});
			return {{"ok", ok}, {"resultado", ok ? "momento marcado: PRO para OBS Studio guardará el clip al terminar la ventana del momento" : err}};
		}
		if (name == "mirar_pantalla")
			return look();
		if (name == "recordar")
			return remember(a.value("dato", ""), "jarvis");
		if (name == "olvidar") {
			std::string id = a.value("id", "");
			if (id.empty()) {
				std::lock_guard<std::mutex> lk(mx);
				for (auto &it : all_memories())
					if (norm(it.value("texto", "")).find(norm(a.value("texto", "x"))) != std::string::npos)
						id = it.value("id", "");
			}
			return id.empty() ? json{{"ok", false}, {"resultado", "no encuentro ese recuerdo"}} : forget(id);
		}
		if (name == "investigar")
			return research(a.value("consulta", ""));
		if (name == "estudio_entrar")
			return act("studio_enter");
		if (name == "estudio_salir") {
			show_stop("salida del estudio");
			return act("studio_exit");
		}
		if (name == "estudio_preparar")
			return act("studio_setup");
		if (name == "show_iniciar") {
			{
				std::lock_guard<std::mutex> lk(mx);
				if (show.active && show.open_table)
					return {{"ok", true}, {"resultado", "la mesa abierta ya está en marcha: no hace falta iniciar un segmento; da la palabra con show_turno"}};
			}
			bool online;
			{
				std::lock_guard<std::mutex> lk(mx);
				online = rt_connected && !key.empty();
				show = Show{};
				show.active = online;
				show.topic = a.value("tema", "");
				show.mode = a.value("modo", "debate");
				show.max_turns = std::max(4, std::min(20, a.value("turnos", 8)));
				show.screen_sub = show.topic;
				show.last_end = now_s() + 1.0;
				if (online)
					emit("show_started", {{"topic", show.topic}, {"mode", show.mode}, {"max_turns", show.max_turns}});
			}
			if (!online)
				return {{"ok", false}, {"resultado", "el programa con varios agentes necesita la conexión con OpenAI (cada agente piensa y habla con la IA)"}};
			ensure_agent_sessions();
			return {{"ok", true}, {"resultado", "segmento iniciado: preséntalo en una frase; los agentes hablarán por turnos y tú moderarás"}};
		}
		if (name == "show_turno") {
			std::lock_guard<std::mutex> lk(mx);
			std::string id = agent_find(a.value("agente", ""));
			if (id.empty())
				return {{"ok", false}, {"resultado", "no hay un agente con ese nombre"}};
			if (!show.active) {
				show.active = true;
				show.last_end = now_s();
			}
			show.paused = false;
			show.next.push_back({id, a.value("indicacion", "")});
			emit("show_turn_queued", {{"id", id}});
			return {{"ok", true}, {"resultado", "turno para " + agent_name(id)}, {"_sin_respuesta", true}};
		}
		if (name == "show_detener") {
			show_stop("lo pidió el moderador");
			return {{"ok", true}, {"resultado", "programa detenido"}};
		}
		if (name == "estudio_camara") {
			std::lock_guard<std::mutex> lk(mx);
			show.cam_mode = a.value("plano", "auto");
			show.cam_target = show.cam_mode == "agente" ? agent_find(a.value("agente", "")) : "";
			emit("camera_changed", {{"mode", show.cam_mode}, {"target", show.cam_target}});
			return {{"ok", true}, {"resultado", "plano: " + show.cam_mode + (show.cam_target.empty() ? "" : " (" + agent_name(show.cam_target) + ")")}, {"_sin_respuesta", show.active}};
		}
		if (name == "estudio_pantalla") {
			std::lock_guard<std::mutex> lk(mx);
			if (a.contains("titulo"))
				show.screen_title = a.value("titulo", "");
			if (a.contains("subtitulo"))
				show.screen_sub = a.value("subtitulo", "");
			return {{"ok", true}, {"resultado", "pantalla actualizada"}, {"_sin_respuesta", show.active}};
		}
		if (name == "obs_control") {
			json p = json::object();
			std::string pj = a.value("parametros_json", "");
			if (!pj.empty()) {
				try {
					p = json::parse(pj);
				} catch (...) {
					return {{"ok", false}, {"resultado", "parametros_json no es JSON válido"}};
				}
				if (!p.is_object())
					return {{"ok", false}, {"resultado", "parametros_json debe ser un objeto"}};
			}
			p["op"] = a.value("operacion", "");
			return obs_ctl(p);
		}
		if (name == "clips_biblioteca") {
			if (!host.library)
				return {{"ok", false}, {"resultado", "la biblioteca no está disponible"}};
			json q = {{"accion", a.value("accion", "listar")}, {"ids", a.value("ids", "")}, {"confirmado", a.value("confirmado", false)}};
			if (a.contains("cantidad") && a["cantidad"].is_number())
				q["cantidad"] = (int)a["cantidad"].get<double>();
			json r = host.library(q);
			if (r.value("ok", false) && q["accion"] != "listar" && q["accion"] != "ver_papelera")
				emit("library_changed", {{"accion", q["accion"]}});
			return r;
		}
		if (name == "volumen_aplicacion") {
			std::string app = a.value("aplicacion", ""), ac = a.value("accion", "");
			for (char &ch : app)
				if (ch == '=' || ch == '\n')
					ch = ' ';
			char v[32];
			if (ac == "silenciar")
				return act("app_mute:" + app + "=1");
			if (ac == "activar")
				return act("app_mute:" + app + "=0");
			if (ac == "volumen") {
				snprintf(v, sizeof(v), "%.0f%%", std::max(0.0, std::min(100.0, a.value("porcentaje", 50.0))));
				return act("app_volume:" + app + "=" + v);
			}
			double d = std::fabs(a.value("cambio", 15.0));
			snprintf(v, sizeof(v), "~%+.0f", ac == "bajar" ? -d : d);
			return act("app_volume:" + app + "=" + v);
		}
		if (name == "agente_silenciar") {
			std::lock_guard<std::mutex> lk(mx);
			std::string id = agent_find(a.value("agente", ""));
			if (id.empty())
				return {{"ok", false}, {"resultado", "no hay un agente con ese nombre"}};
			for (auto &ag : agents)
				if (ag.value("id", "") == id)
					ag["silenciado"] = a.value("silenciar", true);
			save_agents();
			emit("agent_changed", {{"id", id}});
			return {{"ok", true}, {"resultado", agent_name(id) + (a.value("silenciar", true) ? " silenciado" : " activo")}};
		}
		if (name == "jarvis_voz") {
			json part = json::object();
			if (a.contains("canal_publico"))
				part["public"] = {{"enabled", a.value("canal_publico", false)}};
			if (a.contains("volumen_privado"))
				part["private"] = {{"volume", std::max(0.0, std::min(100.0, a.value("volumen_privado", 90.0))) / 100.0}};
			if (a.contains("personalidad"))
				part["personality"] = a.value("personalidad", "companero");
			std::string err;
			set_config(part, err);
			return {{"ok", err.empty()}, {"resultado", err.empty() ? "ajuste aplicado" : err}};
		}
		return {{"ok", false}, {"resultado", "herramienta desconocida"}};
	}

	json audio_diagnosis()
	{
		std::lock_guard<std::mutex> lk(mx);
		json f = json::array();
		bool ok = true;
		auto add = [&](bool good, const std::string &txt) {
			f.push_back({{"ok", good}, {"detalle", txt}});
			ok = ok && good;
		};
		if (!obs_online())
			add(false, "OBS no está conectado con el plugin");
		std::string mic = obs.value("mic", ""), desk = obs.value("desktop", "");
		json mic_e, desk_e;
		for (auto &e : obs.value("audio", json::array())) {
			if (e.value("name", "") == mic)
				mic_e = e;
			if (e.value("name", "") == desk)
				desk_e = e;
		}
		if (mic.empty() || mic_e.is_null())
			add(false, "no hay micrófono activo en OBS");
		else {
			add(!mic_e.value("muted", false), mic_e.value("muted", false) ? "el micrófono «" + mic + "» está silenciado" : "micrófono «" + mic + "» activo");
			double v = mic_e.value("volume_db", 0.0);
			add(v > -20, "volumen del micrófono " + std::to_string((int)v) + " dB" + (v <= -20 ? " (muy bajo)" : ""));
			float lvl = live.value("jarvis", json::object()).value("mic_db", -120.0f);
			float base = live.value("jarvis", json::object()).value("mic_base_db", -120.0f);
			if (lvl > -119)
				add(lvl > -60, "nivel actual del micrófono " + std::to_string((int)lvl) + " dBFS (fondo " + std::to_string((int)base) + " dBFS)" +
							(lvl <= -60 ? ": no llega señal" : ""));
		}
		if (!desk.empty() && !desk_e.is_null())
			add(!desk_e.value("muted", false), desk_e.value("muted", false) ? "el audio del escritorio está silenciado" : "audio del escritorio activo");
		for (auto &e : obs.value("audio", json::array()))
			if (!e.value("muted", false) && e.value("volume_db", 0.0) < -40)
				add(false, "«" + e.value("name", "") + "» tiene el volumen casi a cero (" + std::to_string((int)e.value("volume_db", 0.0)) + " dB)");
		if (cfg["public"].value("enabled", false))
			add(vs && vs->voice_source[0], vs && vs->voice_source[0] ? "voz pública de JARVIS en el mezclador" : "la voz pública de JARVIS no está en OBS");
		return {{"ok", ok}, {"comprobaciones", f}};
	}

	json stream_checklist()
	{
		json d = audio_diagnosis();
		std::lock_guard<std::mutex> lk(mx);
		json f = d["comprobaciones"];
		bool ok = d.value("ok", false);
		auto add = [&](bool good, const std::string &txt) {
			f.push_back({{"ok", good}, {"detalle", txt}});
			ok = ok && good;
		};
		int ns = (int)obs.value("scenes", json::array()).size();
		add(ns > 0, std::to_string(ns) + " escenas disponibles; activa: " + obs.value("scene", "?"));
		add(!obs.value("record_path", "").empty(), "carpeta de grabación: " + obs.value("record_path", "(sin configurar)"));
		json st = obs.value("streaming", json::object());
		if (st.value("active", false))
			add(st.value("frames_dropped", 0) < 30, "ya estás en directo (" + std::to_string(st.value("seconds", 0)) + " s, " +
								    std::to_string(st.value("frames_dropped", 0)) + " cuadros perdidos)");
		add(true, "lienzo " + std::to_string(obs.value("canvas_w", 0)) + "x" + std::to_string(obs.value("canvas_h", 0)) + " a " +
				 std::to_string((int)std::round(obs.value("fps", 0.0))) + " fps");
		return {{"ok", ok}, {"comprobaciones", f},
			{"nota", "El servidor y la clave de transmisión se comprueban al iniciar: si faltan, OBS no transmite y JARVIS lo dirá."}};
	}

	json look()
	{
		bool en;
		{
			std::lock_guard<std::mutex> lk(mx);
			en = cfg_bool("vision", "enabled");
			emit("analysis_started", {{"kind", "vision"}});
		}
		if (!en)
			return {{"ok", false}, {"resultado", "la visión está desactivada en los ajustes de JARVIS"}};
		if (!vs)
			return {{"ok", false}, {"resultado", "sin conexión con el plugin"}};
		uint32_t want = vs->snap_req + 1;
		vs->snap_req = want;
		double t0 = now_s();
		while (vs->snap_done != want && now_s() - t0 < 2.0)
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		if (vs->snap_done != want)
			return {{"ok", false}, {"resultado", "OBS no entregó el fotograma (¿está abierto?)"}};
		std::string jpg, err;
		int w = (int)vs->snap_w, h = (int)vs->snap_h;
		std::vector<uint8_t> copy(vs->snap_rgba, vs->snap_rgba + (size_t)w * h * 4);
		if (!jpeg_encode_rgba(copy.data(), w, h, 72, jpg, err))
			return {{"ok", false}, {"resultado", err}};
		{
			std::lock_guard<std::mutex> lk(mx);
			last_jpeg = jpg;
		}
		std::string url = "data:image/jpeg;base64," + b64_encode(jpg.data(), jpg.size());
		bool sent = false;
		if (rt_connected) {
			json item = {{"type", "conversation.item.create"},
				     {"item",
				      {{"type", "message"},
				       {"role", "user"},
				       {"content", json::array({json{{"type", "input_image"}, {"image_url", url}},
								 json{{"type", "input_text"}, {"text", "[EVENTO] Fotograma actual de la salida de OBS (" + std::to_string(w) + "x" + std::to_string(h) + ")."}}})}}}};
			sent = send(item);
		}
		std::lock_guard<std::mutex> lk(mx);
		emit("analysis_completed", {{"kind", "vision"}, {"bytes", (int)jpg.size()}, {"w", w}, {"h", h}, {"ms", (int)((now_s() - t0) * 1000)}});
		metric_inc("vision_frames");
		return {{"ok", true}, {"resultado", sent ? "fotograma añadido a la conversación: descríbelo" : "fotograma tomado (sin sesión de IA para analizarlo)"},
			{"tamano", std::to_string(w) + "x" + std::to_string(h)}, {"kb", (int)(jpg.size() / 1024)}};
	}

	// ---------------------------------------------------------------- memoria
	json all_memories()
	{
		json v = json::array();
		for (auto &i : memory.value("items", json::array()))
			v.push_back(i);
		for (auto &i : session_mem)
			v.push_back(i);
		return v;
	}
	json remember(const std::string &txt, const std::string &origin)
	{
		std::lock_guard<std::mutex> lk(mx);
		if (txt.empty())
			return {{"ok", false}};
		json it = {{"id", "m" + std::to_string(time(nullptr)) + std::to_string(rand() % 1000)}, {"texto", txt}, {"creado", iso_now()}, {"origen", origin}};
		bool persist = cfg_bool("memory", "enabled");
		if (persist) {
			memory["items"].push_back(it);
			write_json(P("jarvis_memory.json"), memory);
		} else
			session_mem.push_back(it);
		emit("memory_saved", {{"id", it["id"]}, {"persistente", persist}});
		return {{"ok", true}, {"resultado", persist ? "recuerdo guardado" : "recuerdo guardado solo para esta sesión (la memoria persistente está desactivada)"}, {"id", it["id"]}};
	}
	json forget(const std::string &id)
	{
		std::lock_guard<std::mutex> lk(mx);
		int n = 0;
		auto rm = [&](json &arr) {
			json keep = json::array();
			for (auto &i : arr)
				if (id == "*" || i.value("id", "") == id)
					n++;
				else
					keep.push_back(i);
			arr = keep;
		};
		rm(memory["items"]);
		rm(session_mem);
		write_json(P("jarvis_memory.json"), memory);
		emit("memory_deleted", {{"id", id}, {"n", n}});
		return {{"ok", n > 0}, {"resultado", n ? "borrado" : "no existe"}, {"borrados", n}};
	}

	// ---------------------------------------------------------------- instrucciones de la sesión
	std::string instructions()
	{
		json mode = personality_mode();
		std::ostringstream s;
		s << pers.value("base", "") << "\n\nPersonalidad activa: " << mode.value("nombre", "") << ". " << mode.value("instrucciones", "") << "\n\n"
		  << pers.value("reglas", "") << "\n\n";
		std::string wm = cfg.value("wake_mode", "nombre");
		if (wm == "nombre")
			s << "Solo te llegan las frases dirigidas a ti (por tu nombre o justo después de que hables).\n";
		json mems = all_memories();
		if (!mems.empty()) {
			s << "Recuerdos del creador (id: texto):\n";
			int k = 0;
			for (auto it = mems.rbegin(); it != mems.rend() && k < 30; ++it, ++k)
				s << "- " << it->value("id", "") << ": " << it->value("texto", "") << "\n";
		}
		s << "\nTienes control total de OBS con obs_control (cualquier ajuste, fuente, filtro, escena, audio, vídeo o función con atajo) y "
		     "del volumen de cada aplicación de Windows con volumen_aplicacion (también Spotify, solo su volumen). Haz lo que te pidan; "
		     "pregunta antes de borrar algo o de cambiar vídeo, perfil, colección o carpeta de grabación, y di el resultado real que devuelve la herramienta. "
		     "Si una operación depende de otra (crear una escena y luego meter fuentes en ella), haz la primera, espera su resultado y después la siguiente. "
		     "También puedes listar, borrar (a la papelera), restaurar y vaciar la papelera de clips y vídeos con clips_biblioteca, siempre confirmando antes con el creador.\n";
		s << "\nEstado actual de OBS (puede cambiar; usa obs_estado para datos al día): " << obs_summary() << "\n";
		return s.str();
	}

	// ---------------------------------------------------------------- sesión en tiempo real
	std::shared_ptr<WsConn> conn()
	{
		std::lock_guard<std::mutex> lk(ws_mx);
		return ws;
	}
	bool send(const json &j)
	{
		auto w = conn();
		if (!w || !rt_connected)
			return false;
		return w->send_text(j.dump());
	}
	void close_ws()
	{
		auto w = conn();
		if (w)
			w->close();
	}
	json session_update(bool full)
	{
		std::lock_guard<std::mutex> lk(mx);
		std::string wm = cfg.value("wake_mode", "nombre");
		json td = nullptr;
		if (wm != "pulsar") {
			bool auto_resp = wm == "siempre";
			td = {{"type", "semantic_vad"}, {"eagerness", "auto"}, {"create_response", auto_resp}, {"interrupt_response", auto_resp && cfg.value("barge_in", true)}};
		}
		session_instructions = instructions();
		json s = {{"type", "realtime"}, {"instructions", session_instructions}};
		if (full) {
			s["model"] = cfg.value("model", "gpt-realtime-2.1-mini");
			s["output_modalities"] = json::array({"audio"});
			s["audio"] = {{"input",
				       {{"format", {{"type", "audio/pcm"}, {"rate", 24000}}},
					{"noise_reduction", {{"type", "near_field"}}},
					{"transcription", {{"model", cfg.value("transcribe_model", "gpt-transcribe")}, {"language", cfg.value("language", "es")}}},
					{"turn_detection", td}}},
				      {"output", {{"format", {{"type", "audio/pcm"}, {"rate", 24000}}}, {"voice", cfg.value("voice", "marin")}, {"speed", cfg.value("speed", 1.0)}}}};
			s["tools"] = tool_defs();
			s["tool_choice"] = "auto";
		} else
			s["audio"] = {{"input", {{"turn_detection", td}}}};
		return {{"type", "session.update"}, {"session", s}};
	}
	void request_response(const json &extra = json::object())
	{
		bool active;
		{
			std::lock_guard<std::mutex> lk(mx);
			active = response_active;
			if (active) {
				pending_response = true;
				if (!extra.empty())
					pending_extra = extra; // no perder las instrucciones (p. ej. del moderador)
				return;
			}
			response_active = true; // hasta que llegue response.created/done
			analyzing_since = now_s();
			request_t = now_s();
		}
		json r = {{"type", "response.create"}};
		if (!extra.empty())
			r["response"] = extra;
		if (!send(r)) {
			std::lock_guard<std::mutex> lk(mx);
			response_active = false;
		}
	}
	void interrupt(const char *why)
	{
		std::string item;
		uint64_t start;
		bool active;
		uint64_t pos = play_pos();
		{
			std::lock_guard<std::mutex> lk(mx);
			item = resp_item;
			start = resp_start_sample;
			active = response_active;
		}
		bool was_speaking = speaking();
		stop_voice();
		if (rt_connected) {
			if (active)
				send({{"type", "response.cancel"}});
			if (!item.empty() && was_speaking) {
				int ms = (int)(pos > start ? (pos - start) / 24 : 0);
				send({{"type", "conversation.item.truncate"}, {"item_id", item}, {"content_index", 0}, {"audio_end_ms", ms}});
			}
		}
		std::lock_guard<std::mutex> lk(mx);
		emit("interrupted", {{"reason", why}});
		last_jarvis_end = now_s();
	}
	bool addressed(const std::string &text)
	{
		std::string n = norm(text), wm = cfg.value("wake_mode", "nombre");
		if (wm != "nombre")
			return true;
		for (auto &w : cfg.value("wake_words", json::array()))
			if (n.find(norm(w.get<std::string>())) != std::string::npos)
				return true;
		return now_s() - last_jarvis_end < cfg.value("follow_up_s", 10);
	}
	static bool is_stop_cmd(const std::string &n)
	{
		return n.size() < 40 && (has_word(n, "para") || has_word(n, "callate") || has_word(n, "silencio") || has_word(n, "basta") ||
					 has_word(n, "stop") || has_word(n, "detente") || has_word(n, "calla"));
	}

	void on_event(const json &e)
	{
		std::string t = e.value("type", "");
		if (t == "session.created" || t == "session.updated") {
			std::lock_guard<std::mutex> lk(mx);
			if (t == "session.created") {
				emit(rt_was_connected ? "connection_restored" : "connected", {{"model", gemini() ? cfg.value("gemini_model", "") : cfg.value("model", "")}, {"provider", cfg.value("provider", "openai")}});
				rt_was_connected = true;
			}
			rt_status = "conectado";
			set_error("openai", "");
		} else if (t == "input_audio_buffer.speech_started") {
			bool interrupt_now;
			{
				std::lock_guard<std::mutex> lk(mx);
				user_speaking = true;
				emit("audio_input_activity", {{"speaking", true}});
				interrupt_now = cfg.value("wake_mode", "nombre") != "nombre" && cfg.value("barge_in", true);
			}
			bool in_show;
			{
				std::lock_guard<std::mutex> lk(mx);
				in_show = show.active;
			}
			if (in_show)
				show_user_barge(); // en el programa el creador siempre tiene prioridad
			else if (interrupt_now && speaking())
				interrupt("el creador empezó a hablar");
		} else if (t == "input_audio_buffer.speech_stopped") {
			std::lock_guard<std::mutex> lk(mx);
			user_speaking = false;
			speech_stopped_t = now_s();
			emit("audio_input_activity", {{"speaking", false}});
		} else if (t == "conversation.item.input_audio_transcription.delta") {
			std::lock_guard<std::mutex> lk(mx);
			user_partial += e.value("delta", "");
		} else if (t == "conversation.item.input_audio_transcription.completed") {
			std::string txt = e.value("transcript", ""), item = e.value("item_id", "");
			bool to_me, stop;
			{ // ¿se oyó a sí mismo? (texto casi igual a lo que acaba de decir)
				std::lock_guard<std::mutex> lk(mx);
				std::string a = norm(txt), b = norm(last_said);
				bool echo_txt = a.size() > 6 && !b.empty() && now_s() - last_jarvis_end < 12 &&
						(b.find(a) != std::string::npos || 1.0 - (double)lev(a, b.substr(0, std::min(b.size(), a.size() + 8))) / std::max<size_t>(1, a.size()) > 0.7);
				if (echo_txt) {
					user_partial.clear();
					metric_inc("echo_detected");
					emit("echo_ignored", {{"text", txt}});
					if (!item.empty())
						send({{"type", "conversation.item.delete"}, {"item_id", item}});
					return;
				}
			}
			{
				std::lock_guard<std::mutex> lk(mx);
				user_partial.clear();
				to_me = addressed(txt);
				stop = to_me && is_stop_cmd(norm(txt));
				say_line("user", txt, {{"para_jarvis", to_me}});
				last_heard = txt;
				emit("transcript", {{"text", txt}, {"addressed", to_me}});
				metric_inc(to_me ? "heard_addressed" : "heard_ignored");
			}
			{ // durante el programa todo lo que dice el creador va al estudio
				if (show_user_text(txt))
					return;
			}
			std::string wm = cfg.value("wake_mode", "nombre");
			if (stop && speaking()) {
				interrupt("orden de silencio");
				return;
			}
			if (wm == "nombre") {
				if (to_me) {
					if (speaking())
						interrupt("le hablaron mientras hablaba");
					request_response();
				} else if (!item.empty())
					send({{"type", "conversation.item.delete"}, {"item_id", item}}); // no era para JARVIS: fuera del contexto
			}
		} else if (t == "response.created") {
			std::lock_guard<std::mutex> lk(mx);
			response_active = true;
			resp_audio = false;
			resp_item.clear();
			jarvis_partial.clear();
		} else if (t == "response.output_audio.delta") {
			std::string pcm = b64_decode(e.value("delta", ""));
			bool first;
			{
				std::lock_guard<std::mutex> lk(mx);
				first = !resp_audio;
				if (first) {
					resp_audio = true;
					resp_item = e.value("item_id", "");
					resp_start_sample = out_total;
					double base = speech_stopped_t > request_t ? speech_stopped_t : request_t;
					int ms = base > 0 ? (int)((now_s() - base) * 1000) : 0;
					emit("response_audio_started", {{"source", "openai"}, {"latency_ms", ms}});
					if (ms > 0 && ms < 30000)
						metric_push("latency_ms", ms);
				}
			}
			if (first)
				ensure_private();
			out_pcm((const int16_t *)pcm.data(), pcm.size() / 2);
		} else if (t == "response.output_audio_transcript.delta" || t == "response.output_text.delta") {
			std::lock_guard<std::mutex> lk(mx);
			jarvis_partial += e.value("delta", "");
		} else if (t == "response.output_audio_transcript.done" || t == "response.output_text.done") {
			std::lock_guard<std::mutex> lk(mx);
			std::string txt = e.value("transcript", e.value("text", jarvis_partial));
			jarvis_partial.clear();
			if (!txt.empty()) {
				say_line("jarvis", txt);
				if (show.active)
					show_line("jarvis", txt);
				last_said = txt;
				recent_lines.push_back(norm(txt));
				while (recent_lines.size() > 20)
					recent_lines.pop_front();
			}
		} else if (t == "response.function_call_arguments.done") {
			std::string name = e.value("name", ""), call = e.value("call_id", "");
			json args = json::object();
			try {
				args = json::parse(e.value("arguments", "{}"));
			} catch (...) {
			}
			{
				std::lock_guard<std::mutex> lk(mx);
				tools_running++;
				emit("tool_execution_started", {{"tool", name}, {"args", args}});
				say_line("tool", name + " " + args.dump());
			}
			std::thread([this, name, call, args] {
				double t0 = now_s();
				json r;
				try {
					r = run_tool(name, args);
				} catch (const std::exception &ex) {
					r = {{"ok", false}, {"resultado", std::string("error interno: ") + ex.what()}};
				}
				int ms = (int)((now_s() - t0) * 1000);
				{
					std::lock_guard<std::mutex> lk(mx);
					tools_running--;
					emit("tool_execution_completed", {{"tool", name}, {"ok", r.value("ok", true)}, {"ms", ms}, {"result", r.value("resultado", "")}});
					say_line("tool_result", r.dump(), {{"tool", name}});
					metric_inc(r.value("ok", true) ? "tool_ok" : "tool_fail");
					if (!r.value("ok", true) && !r.value("necesita_confirmacion", false))
						metric_push("tool_failures", {{"tool", name}, {"result", r.value("resultado", "")}, {"t", iso_now()}});
				}
				bool quiet = r.value("_sin_respuesta", false);
				r.erase("_sin_respuesta");
				send({{"type", "conversation.item.create"}, {"item", {{"type", "function_call_output"}, {"call_id", call}, {"output", r.dump()}}}});
				if (!quiet)
					request_response();
			}).detach();
		} else if (t == "response.done") {
			bool again;
			json again_extra;
			{
				std::lock_guard<std::mutex> lk(mx);
				response_active = false;
				again = pending_response;
				pending_response = false;
				again_extra = pending_extra;
				pending_extra = json::object();
				json r = e.value("response", json::object());
				std::string st = r.value("status", "");
				if (st == "failed") {
					std::string msg = r.value("status_details", json::object()).value("error", json::object()).value("message", "respuesta fallida");
					set_error("openai", msg);
				}
				account(r.value("usage", json::object()));
				emit("response_done", {{"status", st}});
				if (show.main_turn) {
					show.main_turn = false;
					show.turn_busy = false;
					show.last_end = now_s();
				}
			}
			if (again)
				request_response(again_extra);
		} else if (t == "error") {
			json er = e.value("error", json::object());
			std::string code = er.value("code", ""), msg = er.value("message", "");
			std::lock_guard<std::mutex> lk(mx);
			if (code == "conversation_already_has_active_response") {
				pending_response = true;
				return;
			}
			if (code == "response_cancel_not_active" || code == "item_truncate_invalid_item_id")
				return;
			emit("error", {{"component", "openai"}, {"code", code}, {"message", msg}});
			set_error("openai", msg.empty() ? code : msg);
			metric_push("api_errors", {{"code", code}, {"message", msg}, {"t", iso_now()}});
		}
	}

	void account(const json &u)
	{
		// llamar con mx tomado
		if (u.empty())
			return;
		Price p = price_for(cfg.value("model", ""));
		json in = u.value("input_token_details", json::object()), out = u.value("output_token_details", json::object());
		json cached = in.value("cached_tokens_details", json::object());
		double ct = cached.value("text_tokens", 0.0), ca = cached.value("audio_tokens", 0.0);
		double usd = (std::max(0.0, in.value("text_tokens", 0.0) - ct) * p.text_in + ct * p.text_cached +
			      std::max(0.0, in.value("audio_tokens", 0.0) - ca) * p.audio_in + ca * p.audio_cached + in.value("image_tokens", 0.0) * p.image_in +
			      out.value("text_tokens", 0.0) * p.text_out + out.value("audio_tokens", 0.0) * p.audio_out) /
			     1e6;
		std::string d = today();
		json &day = usage[d];
		if (!day.is_object())
			day = json::object();
		day["usd"] = day.value("usd", 0.0) + usd;
		day["responses"] = day.value("responses", 0) + 1;
		day["input_tokens"] = day.value("input_tokens", 0) + u.value("input_tokens", 0);
		day["output_tokens"] = day.value("output_tokens", 0) + u.value("output_tokens", 0);
		write_json(P("jarvis_usage.json"), usage);
		emit("usage", {{"usd", usd}, {"today_usd", day["usd"]}});
		if (day.value("usd", 0.0) >= cfg.value("budget_usd_day", 2.0)) {
			set_error("presupuesto", "se alcanzó el límite diario de gasto: JARVIS pasa al modo local");
			rt_want = false;
		}
	}

	// conexión en tiempo real con el proveedor activo; con Gemini se envuelve en el adaptador de protocolo
	std::unique_ptr<WsConn> open_ws(const std::string &model, const std::string &k, bool listen, int &st, std::string &err, bool search = false)
	{
		bool gem;
		{
			std::lock_guard<std::mutex> lk(mx);
			gem = gemini();
		}
		if (gem) {
			std::vector<std::pair<std::string, std::string>> hdr = {{"x-goog-api-key", k}};
			auto raw = host.ws ? host.ws(GEMINI_HOST, GEMINI_WS_PATH, hdr, st, err) : ws_connect(GEMINI_HOST, GEMINI_WS_PATH, hdr, st, err);
			if (!raw)
				return nullptr;
			GeminiOpts o;
			o.model = model;
			o.listen = listen;
			o.search = search;
			return gemini_bridge(std::move(raw), o);
		}
		std::vector<std::pair<std::string, std::string>> hdr = {{"Authorization", "Bearer " + k}};
		return host.ws ? host.ws("api.openai.com", "/v1/realtime?model=" + model, hdr, st, err)
			       : ws_connect("api.openai.com", "/v1/realtime?model=" + model, hdr, st, err);
	}
	void rt_loop()
	{
		while (run) {
			bool want, have_key;
			std::string model;
			{
				std::lock_guard<std::mutex> lk(mx);
				have_key = !key.empty();
				want = cfg.value("enabled", false) && conversation && have_key &&
				       !errors.count("presupuesto");
				model = gemini() ? cfg.value("gemini_model", "gemini-3.1-flash-live-preview") : cfg.value("model", "gpt-realtime-2.1-mini");
				rt_want = want;
			}
			if (!want || now_s() < rt_next_try) {
				std::this_thread::sleep_for(std::chrono::milliseconds(200));
				continue;
			}
			{
				std::lock_guard<std::mutex> lk(mx);
				rt_status = "conectando";
				emit("connecting", {{"model", model}});
			}
			read_obs();
			int st = 0;
			std::string err, k;
			{
				std::lock_guard<std::mutex> lk(mx);
				k = key;
			}
			auto conn = open_ws(model, k, true, st, err);
			k.assign(k.size(), '\0');
			if (!conn) {
				std::lock_guard<std::mutex> lk(mx);
				std::string msg = st == 401 || st == 403 ? "la clave de " + provider_name() + " no es válida o no tiene acceso a la API"
						  : st == 429 ? provider_name() + " rechazó la conexión por límite de uso o saldo (429)"
						  : st == 404 ? "el modelo «" + model + "» no está disponible para esta clave"
							      : err;
				// el cuerpo de la respuesta puede traer detalles; nunca la clave
				set_error("openai", msg);
				rt_status = "sin conexión";
				emit(rt_was_connected ? "connection_lost" : "connection_failed", {{"message", msg}, {"http", st}});
				rt_next_try = now_s() + rt_backoff;
				rt_backoff = std::min(60.0, rt_backoff * 2);
				continue;
			}
			{
				std::lock_guard<std::mutex> lk(ws_mx);
				ws = std::shared_ptr<WsConn>(conn.release());
			}
			rt_connected = true;
			rt_backoff = 1;
			send(session_update(true));
			std::string msg;
			auto cur = this->conn();
			while (run && rt_want) {
				if (!cur->recv(msg, err))
					break;
				try {
					on_event(json::parse(msg));
				} catch (const std::exception &ex) {
					log(std::string("evento no válido: ") + ex.what());
				}
				std::lock_guard<std::mutex> lk(mx);
				if (!conversation || !cfg.value("enabled", false))
					break;
			}
			rt_connected = false;
			cur->close();
			{
				std::lock_guard<std::mutex> lk(ws_mx);
				ws.reset();
			}
			stop_voice();
			std::lock_guard<std::mutex> lk(mx);
			response_active = pending_response = false;
			rt_status = "desconectado";
			if (conversation && cfg.value("enabled", false) && rt_want) {
				emit("connection_lost", {{"message", err}});
				set_error("openai", "conexión perdida: " + err);
				rt_next_try = now_s() + rt_backoff;
			} else
				emit("disconnected", json::object());
		}
	}

	// ================================================================ estudio: programa con varios agentes
	// Cada agente (salvo JARVIS, que usa la sesión principal) tiene su propia sesión Realtime con su voz fija.
	// Las sesiones no escuchan audio: reciben el contexto del programa como texto en cada turno (respuesta fuera de
	// banda, conversation:"none") y devuelven audio por su canal. Así no hay procesos por agente ni voces mezcladas.
	std::string show_context()
	{
		// llamar con mx tomado
		std::ostringstream c;
		c << "Programa: «" << (show.topic.empty() ? "charla libre" : show.topic) << "» (formato " << show.mode << ").\nParticipantes: ";
		for (auto &a : agents)
			if (a.value("visible", true))
				c << a.value("nombre", "") << " (" << a.value("funcion", "") << "), ";
		c << "y el creador del canal (persona real; tiene prioridad).\n";
		if (!show.research.empty()) {
			c << "Investigación en Internet hecha para este programa (úsala; cita el medio cuando des un dato; lo que no aparezca aquí no está confirmado):\n";
			for (auto &r : show.research) {
				c << "- Sobre «" << r.value("consulta", "") << "»: " << r.value("resumen", "") << " Fuentes: ";
				for (auto &f : r.value("fuentes", json::array()))
					c << f.value("titulo", "") << "; ";
				c << "\n";
			}
		}
		if (show.research.empty() && gemini())
			c << "No hay investigación previa: quien dé datos debe buscarlos antes en Google y nombrar el medio; sin confirmación, nada de detalles concretos sobre personas reales.\n";
		else if (show.research.empty())
			c << "NO HAY INVESTIGACIÓN CONFIRMADA en este programa: nadie puede dar detalles concretos sobre personas reales "
			     "(peleas, motivos, salidas, acusaciones) ni presentarlos como rumor. Se puede opinar en general y decir que no se ha podido confirmar.\n";
		c << "Últimas intervenciones:\n";
		size_t from = show.log.size() > 12 ? show.log.size() - 12 : 0;
		for (size_t i = from; i < show.log.size(); i++)
			c << show.log[i].value("quien", "") << ": " << show.log[i].value("texto", "") << "\n";
		if (show.log.empty())
			c << "(todavía nadie ha hablado)\n";
		return c.str();
	}
	std::string agent_persona(const json &a)
	{
		return pers.value("base", "") + "\n\nEn este programa NO eres JARVIS: eres " + a.value("nombre", "") + ". " + a.value("instrucciones", "") +
		       "\nHablas en español dominicano natural, frases cortas para la voz (1–3 frases), sin acotaciones ni nombres delante. "
		       "No repitas lo ya dicho: aporta algo nuevo o responde a lo último. No inventes datos ni noticias. "
		       "Sobre personas reales, programas o noticias, solo das como hecho lo que aparezca en la investigación del programa; "
		       "si no hay investigación o no lo dice, di claramente que no lo has podido confirmar y opina sin inventar hechos, rumores ni acusaciones." +
		       std::string(gemini() ? " Tienes la búsqueda de Google: antes de dar un dato sobre personas reales, programas o noticias, BÚSCALO y nombra el medio. "
					      "Si no lo encuentras, dilo."
					    : "");
	}
	void show_line(const std::string &who_id, const std::string &text)
	{
		// llamar con mx tomado
		std::string who = who_id == "creador" ? "Creador" : agent_name(who_id);
		show.log.push_back({{"quien", who}, {"id", who_id}, {"texto", text}, {"t", iso_now()}});
		while (show.log.size() > 60)
			show.log.pop_front();
		if (who_id != "creador" && who_id != "jarvis")
			say_line("agent", text, {{"agente", who_id}, {"nombre", who}});
		emit("show_line", {{"id", who_id}, {"quien", who}, {"texto", text}});
	}
	void agent_session_loop(const std::string id)
	{
		AgentSess *as;
		std::string model, voice, persona, key_copy;
		{
			std::lock_guard<std::mutex> lk(mx);
			as = asess[id].get();
			json a = agent_by_id(id);
			model = gemini() ? cfg.value("gemini_model", "gemini-3.1-flash-live-preview") : cfg.value("model", "gpt-realtime-2.1-mini");
			voice = gemini() ? a.value("voz_gemini", gemini_voice_for(a.value("voz", "coral"))) : a.value("voz", "coral");
			persona = agent_persona(a);
			key_copy = key;
			as->ch = a.value("ch", 1);
		}
		int st = 0;
		std::string err, msg;
		auto c = open_ws(model, key_copy, false, st, err, true);
		key_copy.assign(key_copy.size(), '\0');
		if (!c) {
			std::lock_guard<std::mutex> lk(mx);
			set_error("agente_" + id, agent_name(id) + ": " + (st == 401 || st == 403 ? std::string("clave no válida") : err));
			return;
		}
		as->ws = std::shared_ptr<WsConn>(c.release());
		as->ws->send_text(json{{"type", "session.update"},
				       {"session",
					{{"type", "realtime"}, {"model", model}, {"output_modalities", json::array({"audio"})}, {"instructions", persona},
					 {"audio", {{"input", {{"turn_detection", nullptr}}}, {"output", {{"format", {{"type", "audio/pcm"}, {"rate", 24000}}}, {"voice", voice}}}}}}}}
					  .dump());
		as->connected = true;
		{
			std::lock_guard<std::mutex> lk(mx);
			set_error("agente_" + id, "");
			emit("agent_connected", {{"id", id}});
		}
		while (run && !as->stop) {
			if (!as->ws->recv(msg, err))
				break;
			json e;
			try {
				e = json::parse(msg);
			} catch (...) {
				continue;
			}
			std::string t = e.value("type", "");
			if (t == "response.output_audio.delta") {
				std::string pcm = b64_decode(e.value("delta", ""));
				as->spoke = true;
				if (as->item.empty()) {
					as->item = e.value("item_id", "");
					std::lock_guard<std::mutex> lk(mx);
					emit("response_audio_started", {{"source", "openai"}, {"agent", id}, {"latency_ms", (int)((now_s() - show.turn_start) * 1000)}});
					metric_push("latency_agent_ms", (int)((now_s() - show.turn_start) * 1000));
				}
				ensure_private();
				out_pcm((const int16_t *)pcm.data(), pcm.size() / 2, as->ch);
			} else if (t == "response.output_audio_transcript.delta") {
				std::lock_guard<std::mutex> lk(mx);
				as->partial += e.value("delta", "");
			} else if (t == "response.output_audio_transcript.done") {
				std::lock_guard<std::mutex> lk(mx);
				std::string txt = e.value("transcript", as->partial);
				as->partial.clear();
				if (!txt.empty()) {
					show_line(id, txt);
					// JARVIS (sesión principal) se entera de lo que dijo cada agente
					std::string nm = agent_name(id);
					std::thread([this, nm, txt] {
						send({{"type", "conversation.item.create"},
						      {"item", {{"type", "message"}, {"role", "user"}, {"content", json::array({json{{"type", "input_text"}, {"text", "[EVENTO] " + nm + " dijo: " + txt}}})}}}});
					}).detach();
				}
			} else if (t == "response.done") {
				as->busy = false;
				as->item.clear();
				bool retry = !as->spoke && as->retries == 0 && e.value("response", json::object()).value("status", "") == "completed";
				as->retries = as->spoke ? 0 : as->retries + 1;
				if (retry) { // respuesta vacía (pasa a veces con Gemini): un reintento con la misma indicación
					std::string h = as->last_hint;
					{
						std::lock_guard<std::mutex> lk(mx);
						emit("agent_retry", {{"id", id}});
						if (show.turns > 0)
							show.turns--; // el turno vacío no cuenta
					}
					std::thread([this, id, h] { agent_turn(id, h + " (contesta ahora en voz alta, 1–2 frases)"); }).detach();
					continue;
				}
				std::lock_guard<std::mutex> lk(mx);
				account(e.value("response", json::object()).value("usage", json::object()));
				if (show.speaking == id) {
					show.turn_busy = false;
					show.last_end = now_s();
				}
				emit("agent_turn_done", {{"id", id}});
			} else if (t == "error") {
				json er = e.value("error", json::object());
				std::lock_guard<std::mutex> lk(mx);
				if (er.value("code", "") == "response_cancel_not_active")
					continue;
				set_error("agente_" + id, agent_name(id) + ": " + er.value("message", ""));
				if (show.speaking == id)
					show.turn_busy = false;
			}
		}
		as->connected = false;
		as->busy = false;
		if (as->ws)
			as->ws->close();
	}
	void ensure_agent_sessions()
	{
		// sesiones para los agentes visibles (no JARVIS); llamar sin mx
		std::vector<std::string> ids;
		{
			std::lock_guard<std::mutex> lk(mx);
			if (key.empty())
				return;
			for (auto &a : agents)
				if (a.value("id", "") != "jarvis" && a.value("visible", true))
					ids.push_back(a.value("id", ""));
		}
		for (auto &id : ids) {
			std::lock_guard<std::mutex> lk(mx);
			auto &p = asess[id];
			if (p && (p->connected || p->th.joinable()))
				continue;
			if (!p)
				p = std::make_unique<AgentSess>();
			p->stop = false;
			p->th = std::thread([this, id] { agent_session_loop(id); });
		}
	}
	void close_agent_sessions()
	{
		std::vector<AgentSess *> v;
		{
			std::lock_guard<std::mutex> lk(mx);
			for (auto &p : asess)
				v.push_back(p.second.get());
		}
		for (auto *as : v) {
			as->stop = true;
			if (as->ws)
				as->ws->close();
			if (as->th.joinable())
				as->th.join();
		}
		std::lock_guard<std::mutex> lk(mx);
		asess.clear();
	}
	// un turno de un agente: respuesta fuera de banda con el contexto del programa
	bool agent_turn(const std::string &id, const std::string &hint)
	{
		AgentSess *as = nullptr;
		std::string ctx, persona;
		{
			std::lock_guard<std::mutex> lk(mx);
			auto it = asess.find(id);
			if (it == asess.end() || !it->second->connected)
				return false;
			as = it->second.get();
			json a = agent_by_id(id);
			if (a.value("silenciado", false) || !a.value("visible", true))
				return false;
			ctx = show_context() + "\nIndicación del moderador para ti: " + (hint.empty() ? "aporta tu punto de vista sobre lo último que se dijo." : hint) +
			      "\nTe toca hablar a ti (" + a.value("nombre", "") + ").";
			persona = agent_persona(a);
			show.speaking = id;
			show.turn_busy = true;
			show.turn_start = now_s();
			show.turns++;
			emit("agent_turn_started", {{"id", id}, {"hint", hint}});
		}
		as->busy = true;
		as->spoke = false;
		if (hint.find("(contesta ahora en voz alta") == std::string::npos) {
			as->last_hint = hint;
			as->retries = 0;
		}
		bool ok = as->ws->send_text(json{{"type", "response.create"},
						 {"response",
						  {{"conversation", "none"},
						   {"output_modalities", json::array({"audio"})},
						   {"instructions", persona},
						   {"input", json::array({json{{"type", "message"}, {"role", "user"}, {"content", json::array({json{{"type", "input_text"}, {"text", ctx}}})}}})}}}}
						    .dump());
		if (!ok) {
			std::lock_guard<std::mutex> lk(mx);
			show.turn_busy = false;
		}
		return ok;
	}
	// turno de JARVIS como moderador (sesión principal, con herramientas)
	bool jarvis_turn(const std::string &hint)
	{
		std::string ins;
		{
			std::lock_guard<std::mutex> lk(mx);
			if (!rt_connected)
				return false;
			ins = session_instructions + "\n\nESTÁS MODERANDO EL PROGRAMA EN DIRECTO." +
			      (show.open_table ? " Es una mesa abierta: el creador pregunta y la mesa conversa como personas normales, con opiniones propias y razonadas. "
						 "Si la pregunta es sobre algo actual (personas, programas, noticias, polémicas), primero llama investigar; luego da la palabra con show_turno "
						 "(normalmente Yari con los datos y Wilo con su opinión). Se vale discrepar con respeto; nada de insultos ni de inventar hechos sobre personas reales.\n"
					       : "\n") +
			      show_context() + "\nTu turno: " +
			      (hint.empty() ? "reacciona o resume en 1–2 frases y da la palabra con show_turno a quien corresponda, o pregunta al creador qué opina (entonces no llames herramientas)."
					    : hint);
			show.speaking = "jarvis";
			show.turn_busy = true;
			show.main_turn = true;
			show.turn_start = now_s();
			show.turns++;
			emit("agent_turn_started", {{"id", "jarvis"}, {"hint", hint}});
		}
		request_response({{"instructions", ins}});
		return true;
	}
	void show_stop(const char *why)
	{
		std::vector<AgentSess *> busy;
		{
			std::lock_guard<std::mutex> lk(mx);
			if (!show.active)
				return;
			show.active = false;
			show.next.clear();
			show.turn_busy = false;
			show.speaking.clear();
			for (auto &p : asess)
				if (p.second->busy)
					busy.push_back(p.second.get());
			emit("show_stopped", {{"reason", why}});
		}
		for (auto *as : busy)
			if (as->ws)
				as->ws->send_text(R"({"type":"response.cancel"})");
	}
	// el creador habla: todos se callan y él tiene prioridad
	void show_user_barge()
	{
		std::vector<AgentSess *> busy;
		{
			std::lock_guard<std::mutex> lk(mx);
			if (!show.active)
				return;
			show.paused = true;
			for (auto &p : asess)
				if (p.second->busy)
					busy.push_back(p.second.get());
			show.turn_busy = false;
			emit("show_paused", {{"reason", "habla el creador"}});
		}
		for (auto *as : busy) {
			if (as->ws)
				as->ws->send_text(R"({"type":"response.cancel"})");
			as->busy = false;
		}
		if (speaking())
			stop_voice();
	}
	// ¿a quién le habla el creador? (nombre de un agente al principio o en la frase)
	std::string addressed_agent(const std::string &text)
	{
		std::string n = norm(text);
		for (auto &a : agents) {
			std::string id = a.value("id", "");
			if (id == "jarvis")
				continue;
			if (has_word(n, norm(a.value("nombre", ""))))
				return id;
		}
		return "";
	}
	// programador de turnos: se llama desde el ciclo principal
	void show_step()
	{
		std::string who, hint;
		bool closing = false;
		{
			std::lock_guard<std::mutex> lk(mx);
			if (!show.active || show.paused || show.turn_busy || user_speaking || now_s() - show.last_end < 0.7)
				return;
			if (show.turn_busy && now_s() - show.turn_start > 45) // turno colgado
				show.turn_busy = false;
		}
		if (speaking())
			return;
		{
			std::lock_guard<std::mutex> lk(mx);
			if (!show.next.empty()) {
				who = show.next.front().first;
				hint = show.next.front().second;
				show.next.pop_front();
			} else if (show.open_table && show.turns >= show.budget_until) {
				show.paused = true; // ya opinaron: le toca al creador
				if (!show.closing.empty() || show.turns == 0)
					return;
				show.closing = "x";
				who = "jarvis";
				hint = "ya opinaron todos: en una frase devuelve la palabra al creador y pregúntale qué piensa él. No llames herramientas.";
			} else if (show.turns >= show.max_turns) {
				who = "jarvis";
				hint = "el segmento llega a su fin: cierra en 1–2 frases, agradece a los participantes y pregunta al creador si quiere seguir con otro tema. No llames herramientas.";
				closing = true;
			} else {
				// rotación según el formato: los agentes intervienen y JARVIS modera cada dos turnos
				std::vector<std::string> order;
				std::string news, debate;
				for (auto &a : agents)
					if (a.value("visible", true) && !a.value("silenciado", false)) {
						if (a.value("rol", "") == "noticias" && news.empty())
							news = a.value("id", "");
						if (a.value("rol", "") == "debate" && debate.empty())
							debate = a.value("id", "");
					}
				if (show.mode == "charla")
					order = {debate, news, "jarvis"};
				else
					order = {news, debate, "jarvis"};
				order.erase(std::remove(order.begin(), order.end(), std::string()), order.end());
				if (order.empty())
					order = {"jarvis"};
				who = order[show.cycle % order.size()];
				show.cycle++;
			}
		}
		{
			std::lock_guard<std::mutex> lk(mx);
			if (who != "jarvis" || hint.find("devuelve la palabra") == std::string::npos)
				show.closing.clear();
		}
		bool ok = who == "jarvis" ? jarvis_turn(hint) : agent_turn(who, hint);
		std::lock_guard<std::mutex> lk(mx);
		if (!ok) {
			emit("agent_turn_skipped", {{"id", who}, {"reason", "sin sesión conectada"}});
			show.last_end = now_s();
			if (++show.cycle > 50)
				show.active = false;
		}
		if (closing)
			show.active = false;
	}
	// el creador habla durante el programa (voz o texto): va al estudio. Devuelve true si lo atendió el programa.
	bool show_user_text(const std::string &txt)
	{
		std::string target;
		bool in_show, resume = false;
		{
			std::lock_guard<std::mutex> lk(mx);
			in_show = show.active;
			if (in_show) {
				show_line("creador", txt);
				target = addressed_agent(txt);
				std::string n = norm(txt);
				resume = n.size() < 40 && (has_word(n, "sigan") || has_word(n, "continuen") || has_word(n, "sigue") || has_word(n, "dale"));
				show.budget_until = show.turns + 1 + cfg.value("studio", json::object()).value("turns_per_question", 4);
				if (!target.empty()) {
					show.next.push_front({target, "El creador te habla directamente: «" + txt + "». Respóndele a él."});
					show.paused = false;
				} else if (resume)
					show.paused = false;
			}
		}
		if (in_show && target.empty() && !resume) // JARVIS modera: investiga si hace falta y reparte la palabra
			jarvis_turn("el creador acaba de decir: «" + txt + "». Si pregunta por algo actual (personas, programas, noticias), llama primero investigar. "
				    "Luego responde en una frase y da la palabra con show_turno (Yari con los datos, Wilo con su opinión). Si solo saluda o comenta algo breve, contéstale tú.");
		return in_show;
	}

	// investigación en Internet: Responses API con la herramienta web_search (fuentes reales con URL)
	json research(const std::string &q)
	{
		std::string k, model;
		{
			std::lock_guard<std::mutex> lk(mx);
			k = key;
			model = cfg.value("research_model", "gpt-6.2-astra");
			emit("analysis_started", {{"kind", "web_search"}, {"query", q}});
		}
		bool gem;
		{
			std::lock_guard<std::mutex> lk(mx);
			gem = gemini();
			if (gem)
				model = cfg.value("gemini_research_model", "gemini-3.5-flash-lite");
		}
		if (k.empty())
			return {{"ok", false}, {"resultado", "investigar en Internet necesita la clave de la IA"}};
		if (gem)
			return research_gemini(q, k, model);
		json req = {{"model", model},
			    {"tools", json::array({json{{"type", "web_search"}, {"search_context_size", "medium"}, {"user_location", {{"type", "approximate"}, {"country", "DO"}}}}})},
			    {"include", json::array({"web_search_call.action.sources"})},
			    {"input", "Investiga en Internet, con fuentes actuales, para un programa de conversación dominicano: " + q +
					      "\nResponde en español, en 120 palabras como máximo: 1) qué está confirmado y por quién (nombra el medio), "
					      "2) qué es rumor o no está confirmado, 3) qué opina el público o los protagonistas si hay declaraciones. No inventes nada."}};
		double t0 = now_s();
		std::string err;
		int st = 0;
		std::string body;
		if (host.http_post) {
			st = host.http_post("https://api.openai.com/v1/responses", k, req.dump(), body, err);
		} else {
			HttpResponse r = http_request("POST", "https://api.openai.com/v1/responses", {{"Authorization", "Bearer " + k}, {"Content-Type", "application/json"}}, req.dump(), 90);
			st = r.status;
			body = r.body;
			err = r.error;
		}
		k.assign(k.size(), '\0');
		json out = {{"ok", false}};
		try {
			json j = json::parse(body);
			if (st != 200) {
				out["resultado"] = "la búsqueda falló (HTTP " + std::to_string(st) + "): " + j.value("error", json::object()).value("message", err);
			} else {
				std::string text;
				json fuentes = json::array();
				std::set<std::string> seen;
				for (auto &it : j.value("output", json::array())) {
					if (it.value("type", "") != "message")
						continue;
					for (auto &c : it.value("content", json::array())) {
						text += c.value("text", "");
						for (auto &a : c.value("annotations", json::array()))
							if (a.value("type", "") == "url_citation" && !seen.count(a.value("url", ""))) {
								seen.insert(a.value("url", ""));
								fuentes.push_back({{"titulo", a.value("title", "")}, {"url", a.value("url", "")}});
							}
					}
				}
				out = {{"ok", !text.empty()}, {"consulta", q}, {"resumen", text}, {"fuentes", fuentes}, {"ms", (int)((now_s() - t0) * 1000)}};
				if (text.empty())
					out["resultado"] = "la búsqueda no devolvió texto";
				std::lock_guard<std::mutex> lk(mx);
				account(j.value("usage", json::object())); // tokens (el coste por búsqueda se suma aparte en la factura de OpenAI)
			}
		} catch (...) {
			out["resultado"] = st ? "respuesta no válida de la búsqueda" : "sin conexión: " + err;
		}
		std::lock_guard<std::mutex> lk(mx);
		emit("analysis_completed", {{"kind", "web_search"}, {"ok", out.value("ok", false)}, {"fuentes", out.value("fuentes", json::array()).size()}});
		metric_inc("web_searches");
		if (out.value("ok", false)) {
			show.research.push_back(out);
			while (show.research.size() > 3)
				show.research.pop_front();
			say_line("tool_result", json{{"ok", true}, {"resultado", "Investigación: " + out.value("resumen", "")}, {"fuentes", out["fuentes"]}}.dump(), {{"tool", "investigar"}});
		}
		return out;
	}
	// investigación con Gemini: generateContent con la búsqueda de Google (gratis dentro del límite diario)
	json research_gemini(const std::string &q, std::string k, const std::string &model, bool retry = true)
	{
		std::string prompt = "Investiga en Internet, con fuentes actuales, para un programa de conversación dominicano: " + q +
				     "\nResponde en español, en 120 palabras como máximo: 1) qué está confirmado y por quién (nombra el medio), "
				     "2) qué es rumor o no está confirmado, 3) qué opina el público o los protagonistas si hay declaraciones. No inventes nada.";
		json part = {{"text", prompt}};
		json content = {{"role", "user"}, {"parts", json::array({part})}};
		json gs = {{"google_search", json::object()}};
		json req = {{"contents", json::array({content})}, {"tools", json::array({gs})}};
		std::string url = "https://generativelanguage.googleapis.com/v1beta/models/" + model + ":generateContent";
		double t0 = now_s();
		std::string err, body;
		int st = 0;
		if (host.http_post)
			st = host.http_post(url, k, req.dump(), body, err);
		else {
			HttpResponse r = http_request("POST", url, {{"x-goog-api-key", k}, {"Content-Type", "application/json"}}, req.dump(), 90);
			st = r.status;
			body = r.body;
			err = r.error;
		}
		if (st == 404 && retry) { // modelo retirado: Google indica cuál usar («use models/X»)
			std::string m;
			try {
				m = json::parse(body)["error"].value("message", "");
			} catch (...) {
			}
			size_t p = m.find("use models/");
			if (p != std::string::npos) {
				std::string nm = m.substr(p + 11);
				nm = nm.substr(0, nm.find_first_of(" ,;"));
				while (!nm.empty() && (nm.back() == '.' || nm.back() == ')'))
					nm.pop_back();
				if (!nm.empty() && nm != model) {
					{
						std::lock_guard<std::mutex> lk(mx);
						cfg["gemini_research_model"] = nm;
						save_cfg();
						log("investigación: el modelo " + model + " ya no está disponible; se usa " + nm);
					}
					return research_gemini(q, k, nm, false);
				}
			}
		}
		std::string live_err;
		if (st != 200 && st != 0) { // sin búsqueda en el nivel gratuito para ese modelo (429/403…): por Gemini Live
			json lv = live_search(q, k, t0);
			if (lv.value("ok", false)) {
				k.assign(k.size(), '\0');
				return finish_research(lv);
			}
			log("investigación por Gemini Live: " + lv.value("resultado", ""));
			live_err = lv.value("resultado", "");
		}
		k.assign(k.size(), '\0');
		json out = {{"ok", false}};
		try {
			json j = json::parse(body);
			if (st != 200)
				out["resultado"] = "la búsqueda falló (HTTP " + std::to_string(st) + "): " + j.value("error", json::object()).value("message", err);
			else {
				std::string text;
				json fuentes = json::array();
				std::set<std::string> seen;
				json cand = j.value("candidates", json::array());
				if (!cand.empty()) {
					for (auto &p : cand[0].value("content", json::object()).value("parts", json::array()))
						text += p.value("text", "");
					for (auto &ch : cand[0].value("groundingMetadata", json::object()).value("groundingChunks", json::array())) {
						json w = ch.value("web", json::object());
						std::string u = w.value("uri", "");
						if (!u.empty() && !seen.count(u)) {
							seen.insert(u);
							fuentes.push_back({{"titulo", w.value("title", "")}, {"url", u}});
						}
					}
				}
				out = {{"ok", !text.empty()}, {"consulta", q}, {"resumen", text}, {"fuentes", fuentes}, {"ms", (int)((now_s() - t0) * 1000)}};
				if (text.empty())
					out["resultado"] = "la búsqueda no devolvió texto";
			}
		} catch (...) {
			out["resultado"] = st ? "respuesta no válida de la búsqueda" : "sin conexión: " + err;
		}
		if (!live_err.empty())
			out["resultado"] = "no pude buscar desde aquí (límite del nivel gratuito). Yari y Wilo SÍ tienen la búsqueda de Google: "
					   "dale la palabra a Yari con show_turno y pídele que lo busque y cuente lo confirmado con el medio.";
		return finish_research(out);
	}
	json finish_research(const json &out)
	{
		std::lock_guard<std::mutex> lk(mx);
		emit("analysis_completed", {{"kind", "web_search"}, {"ok", out.value("ok", false)}, {"fuentes", out.value("fuentes", json::array()).size()}, {"via", out.value("via", "")}});
		metric_inc("web_searches");
		if (out.value("ok", false)) {
			show.research.push_back(out);
			while (show.research.size() > 3)
				show.research.pop_front();
			say_line("tool_result", json{{"ok", true}, {"resultado", "Investigación: " + out.value("resumen", "")}, {"fuentes", out["fuentes"]}}.dump(), {{"tool", "investigar"}});
		}
		return out;
	}
	// búsqueda de Google a través de una sesión corta de Gemini Live (la búsqueda está incluida en su nivel gratuito)
	json live_search(const std::string &q, const std::string &k, double t0)
	{
		std::string model;
		{
			std::lock_guard<std::mutex> lk(mx);
			model = cfg.value("gemini_model", "gemini-3.1-flash-live-preview");
		}
		int st = 0;
		std::string err;
		std::vector<std::pair<std::string, std::string>> hdr = {{"x-goog-api-key", k}};
		auto c = host.ws ? host.ws(GEMINI_HOST, GEMINI_WS_PATH, hdr, st, err) : ws_connect(GEMINI_HOST, GEMINI_WS_PATH, hdr, st, err);
		if (!c)
			return {{"ok", false}, {"resultado", "no se pudo abrir la búsqueda: " + err}};
		std::shared_ptr<WsConn> ws(c.release());
		std::atomic<bool> fin{false};
		std::thread guard([ws, &fin] { // tope de tiempo: 45 s
			for (int i = 0; i < 450 && !fin; i++)
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
			if (!fin)
				ws->close();
		});
		std::string sys = "Eres un investigador para un programa de conversación dominicano. Busca SIEMPRE en Google antes de responder. "
				  "Responde en español, en 100 palabras como máximo: qué está confirmado y por qué medio, qué es rumor, y qué dicen los protagonistas. "
				  "Si no encuentras información fiable, dilo. No inventes nada.";
		json setup = {{"setup",
			       {{"model", "models/" + model},
				{"generationConfig", {{"responseModalities", json::array({"AUDIO"})}}},
				{"systemInstruction", {{"parts", json::array({json{{"text", sys}}})}}},
				{"tools", json::array({json{{"googleSearch", json::object()}}})},
				{"outputAudioTranscription", json::object()}}}};
		std::string text, msg;
		json fuentes = json::array();
		std::set<std::string> seen;
		bool ok_setup = false, done = false;
		ws->send_text(setup.dump());
		while (!done && ws->recv(msg, err)) {
			json m;
			try {
				m = json::parse(msg);
			} catch (...) {
				continue;
			}
			if (m.contains("setupComplete") && !ok_setup) {
				ok_setup = true;
				ws->send_text(json{{"realtimeInput", {{"text", "Investiga: " + q}}}}.dump());
				continue;
			}
			json sc = m.value("serverContent", json::object());
			if (sc.contains("outputTranscription"))
				text += sc["outputTranscription"].value("text", "");
			json gm = sc.value("groundingMetadata", json::object());
			for (auto &ch : gm.value("groundingChunks", json::array())) {
				json w = ch.value("web", json::object());
				std::string u = w.value("uri", "");
				if (!u.empty() && !seen.count(u)) {
					seen.insert(u);
					fuentes.push_back({{"titulo", w.value("title", "")}, {"url", u}});
				}
			}
			if (sc.value("turnComplete", false))
				done = true;
		}
		fin = true;
		ws->close();
		guard.join();
		if (!done)
			return {{"ok", false}, {"resultado", ok_setup ? "la búsqueda no terminó: " + err : "Gemini rechazó la búsqueda: " + err}};
		if (text.empty())
			return {{"ok", false}, {"resultado", "la búsqueda no devolvió texto"}};
		return {{"ok", true}, {"consulta", q}, {"resumen", text}, {"fuentes", fuentes}, {"via", "gemini_live"}, {"ms", (int)((now_s() - t0) * 1000)}};
	}

	// mesa abierta: al entrar en la escena del estudio los presentadores se activan y esperan al creador
	void studio_scene_changed(bool inside)
	{
		bool start_conv = false, stop_conv = false;
		{
			std::lock_guard<std::mutex> lk(mx);
			if (inside == in_studio_scene)
				return;
			in_studio_scene = inside;
			bool autoact = cfg.value("studio", json::object()).value("auto_activate", true);
			emit(inside ? "studio_entered" : "studio_left", json::object());
			if (inside && autoact && cfg.value("enabled", false)) {
				show = Show{};
				show.active = true;
				show.open_table = true;
				show.paused = true; // espera a que el creador hable
				show.mode = "charla";
				show.topic = "mesa abierta";
				show.max_turns = 1000;
				show.screen_sub = "Mesa abierta · habla con nosotros";
				if (!conversation) {
					conversation = true;
					studio_auto_conv = true;
					start_conv = true;
				}
			} else if (!inside && show.open_table) {
				stop_conv = studio_auto_conv;
				studio_auto_conv = false;
			}
		}
		if (inside) {
			ensure_private();
			ensure_agent_sessions();
			bool nokey;
			{
				std::lock_guard<std::mutex> lk(mx);
				nokey = key.empty();
			}
			if (nokey && start_conv)
				speak_local("Estamos en la cabina, pero para conversar e investigar necesito una clave de inteligencia artificial en los ajustes. La de Gemini es gratis.", 0);
		} else {
			show_stop("salida de la escena del estudio");
			close_agent_sessions();
			if (stop_conv) {
				std::lock_guard<std::mutex> lk(mx);
				conversation = false;
			}
		}
	}

	// prueba local sin gasto: cada agente se presenta con su saludo configurado y su voz de Windows, por su canal
	void studio_presentation()
	{
		std::lock_guard<std::mutex> lk(mx);
		for (auto &a : agents) {
			if (!a.value("visible", true) || a.value("silenciado", false))
				continue;
			say_line(a.value("id", "") == "jarvis" ? "jarvis" : "agent", a.value("saludo", ""),
				 {{"agente", a.value("id", "")}, {"nombre", a.value("nombre", "")}, {"local", true}, {"prueba", true}});
			tts_q.push_back({a.value("saludo", ""), local_voice_for(a), a.value("ch", 0)});
		}
		emit("studio_presentation", json::object());
		tts_cv.notify_one();
	}
	// estado del escenario para el estudio 3D (se consulta ~30 veces por segundo)
	json stage()
	{
		int ch = -1;
		float lvl = speak_level(&ch);
		bool sp = speaking();
		std::lock_guard<std::mutex> lk(mx);
		json ag = json::array();
		std::string speaking_id;
		for (auto &a : agents) {
			int c = a.value("ch", 0);
			bool talking = sp && c == ch;
			if (talking)
				speaking_id = a.value("id", "");
			ag.push_back({{"id", a.value("id", "")}, {"nombre", a.value("nombre", "")}, {"funcion", a.value("funcion", "")}, {"color", a.value("color", "#888")},
				      {"avatar", a.value("avatar", "")}, {"visible", a.value("visible", true)}, {"silenciado", a.value("silenciado", false)},
				      {"speaking", talking}, {"level", talking ? lvl : 0.f}});
		}
		bool listening = vs && vs->mic_enable && vs->mic_source[0];
		float mic = listening ? std::max(0.f, std::min(1.f, (vs->mic_db + 58.f) / 42.f)) : 0.f;
		return {{"agents", ag},
			{"speaking", speaking_id},
			{"user", {{"speaking", user_speaking}, {"mic", mic}}},
			{"camera", {{"mode", show.cam_mode}, {"target", show.cam_target}}},
			{"screen", {{"title", show.screen_title}, {"sub", show.active ? show.topic : show.screen_sub}, {"live", show.active}}},
			{"show", {{"active", show.active}, {"paused", show.paused}, {"topic", show.topic}, {"mode", show.mode}, {"turns", show.turns}, {"max_turns", show.max_turns}}},
			{"t", now_s()}};
	}

	// ---------------------------------------------------------------- modo local (sin conexión)
	std::string phrase(const std::vector<std::string> &opts)
	{
		// variedad: nunca la misma que una de las dos últimas
		static std::mt19937 rng((unsigned)time(nullptr));
		for (int tries = 0; tries < 8; tries++) {
			size_t i = rng() % opts.size();
			std::string p = opts[i];
			bool recent = false;
			for (auto &l : recent_lines)
				if (l == norm(p))
					recent = true;
			if (!recent || tries == 7) {
				recent_lines.push_back(norm(p));
				while (recent_lines.size() > 20)
					recent_lines.pop_front();
				return p;
			}
		}
		return opts[0];
	}
	std::string result_sentence(const json &r)
	{
		std::string res = r.value("resultado", r.value("error", ""));
		if (r.value("ok", false))
			return phrase({"Hecho: ", "Listo, ", "Ya está: "}) + res + ".";
		return "No pude: " + res + ".";
	}
	// devuelve true si entendió la orden
	bool local_command(const std::string &text, std::string &reply)
	{
		std::string n = norm(text);
		for (auto &w : cfg.value("wake_words", json::array()))
			if (n.find(norm(w.get<std::string>())) == 0)
				n = n.substr(norm(w.get<std::string>()).size());
		while (!n.empty() && n[0] == ' ')
			n.erase(0, 1);
		auto call = [&](const char *tool, const json &args) {
			json r = run_tool(tool, args);
			std::lock_guard<std::mutex> lk(mx);
			emit("tool_execution_completed", {{"tool", tool}, {"ok", r.value("ok", true)}, {"source", "local"}});
			say_line("tool_result", r.dump(), {{"tool", tool}});
			return r;
		};
		std::string pend_key;
		{
			std::lock_guard<std::mutex> lk(mx);
			for (auto &p : pending_confirm)
				if (now_s() - p.second < 90)
					pend_key = p.first;
		}
		bool yes = n == "si" || n.rfind("si ", 0) == 0 || has_word(n, "confirmo") || has_word(n, "adelante") || n == "vale";
		if (!pend_key.empty() && yes) {
			json r = pend_key == "record_stop" ? call("obs_grabacion", {{"accion", "detener"}, {"confirmado", true}})
							   : call("obs_transmision", {{"accion", pend_key == "stream_start" ? "iniciar" : "detener"}, {"confirmado", true}});
			reply = result_sentence(r);
			return true;
		}
		if (!pend_key.empty() && (n == "no" || has_word(n, "cancela"))) {
			std::lock_guard<std::mutex> lk(mx);
			pending_confirm.clear();
			reply = "Cancelado, no toco nada.";
			return true;
		}
		auto ask = [&](const json &r) { reply = r.value("necesita_confirmacion", false) ? "¿Seguro? Escribe «sí» para confirmar." : result_sentence(r); };
		// estudio virtual
		if (has_any(n, {"cabina", "estudio"}) && has_any(n, {"vamos", "entra", "pasa", "ve a", "llevame", "abre"}))
			return reply = result_sentence(call("estudio_entrar", json::object())), true;
		if ((has_any(n, {"cabina", "estudio"}) && has_any(n, {"sal", "salir", "cierra"})) || has_any(n, {"vuelve al juego", "volvamos al juego", "regresa al juego", "vuelve a la escena"}))
			return reply = result_sentence(call("estudio_salir", json::object())), true;
		if (has_any(n, {"prepara el estudio", "prepara la cabina", "prepara el estudio para"}))
			return reply = result_sentence(call("estudio_preparar", json::object())), true;
		if (has_any(n, {"enfoca", "camara a", "plano"})) {
			std::string id;
			{
				std::lock_guard<std::mutex> lk(mx);
				id = agent_find(n);
			}
			json r = !id.empty() ? call("estudio_camara", {{"plano", "agente"}, {"agente", id}})
			       : has_any(n, {"todos", "mesa"}) ? call("estudio_camara", {{"plano", "todos"}})
			       : has_any(n, {"general", "abierto"}) ? call("estudio_camara", {{"plano", "general"}})
			       : has_any(n, {"pantalla"}) ? call("estudio_camara", {{"plano", "pantalla"}})
			       : has_any(n, {"mi ", "a mi", "usuario"}) ? call("estudio_camara", {{"plano", "usuario"}}) : call("estudio_camara", {{"plano", "auto"}});
			reply = result_sentence(r);
			return true;
		}
		if (has_any(n, {"silencia a", "calla a", "mutea a", "activa a", "desmutea a"})) {
			std::string id;
			{
				std::lock_guard<std::mutex> lk(mx);
				id = agent_find(n);
			}
			if (!id.empty())
				return reply = result_sentence(call("agente_silenciar", {{"agente", id}, {"silenciar", !has_any(n, {"activa a", "desmutea a"})}})), true;
		}
		if (has_any(n, {"presentense", "presentacion", "saluden", "prueba de voces"})) {
			studio_presentation();
			reply = "Prueba de presentación: cada agente saluda con su voz local y por su canal.";
			return true;
		}
		// grabación y transmisión
		if (has_any(n, {"grab"})) {
			if (has_any(n, {"pausa"}) && !has_any(n, {"quita"}))
				return reply = result_sentence(call("obs_grabacion", {{"accion", "pausar"}})), true;
			if (has_any(n, {"reanuda", "continua", "sigue"}))
				return reply = result_sentence(call("obs_grabacion", {{"accion", "reanudar"}})), true;
			if (has_any(n, {"deten", "para ", "parar", "termina", "corta", "stop", "finaliza"}))
				return ask(call("obs_grabacion", {{"accion", "detener"}})), true;
			if (has_any(n, {"inicia", "empieza", "comienza", "graba", "arranca", "start"}))
				return reply = result_sentence(call("obs_grabacion", {{"accion", "iniciar"}})), true;
		}
		if (has_any(n, {"transmision", "directo", "stream"})) {
			if (has_any(n, {"deten", "para ", "parar", "termina", "corta", "finaliza"}))
				return ask(call("obs_transmision", {{"accion", "detener"}})), true;
			if (has_any(n, {"inicia", "empieza", "comienza", "arranca", "abre"}))
				return ask(call("obs_transmision", {{"accion", "iniciar"}})), true;
			if (has_any(n, {"prepara", "lista", "listo"})) {
				json r = call("preparar_transmision", json::object());
				int bad = 0;
				std::string first_bad;
				for (auto &c : r["comprobaciones"])
					if (!c.value("ok", true)) {
						if (!bad)
							first_bad = c.value("detalle", "");
						bad++;
					}
				reply = bad ? "Hay " + std::to_string(bad) + " cosa(s) por revisar. La primera: " + first_bad + "."
					    : "Todo listo para transmitir según lo que veo en OBS.";
				return true;
			}
		}
		// escena
		if (has_any(n, {"escena"})) {
			size_t p = n.find("escena");
			std::string rest = n.substr(p + 6);
			for (const char *pre : {" de ", " del ", " llamada ", " "})
				if (rest.rfind(pre, 0) == 0) {
					rest = rest.substr(strlen(pre));
					break;
				}
			if (rest.empty() && (has_any(n, {"siguiente"})))
				return reply = result_sentence(obs_action("scene_next")), true;
			if (!rest.empty())
				return reply = result_sentence(call("obs_escena", {{"escena", rest}})), true;
		}
		// audio
		bool is_mic = has_any(n, {"micro", "mic "}) || n == "mic", is_desk = has_any(n, {"escritorio", "juego", "musica"});
		if (is_mic || is_desk || has_any(n, {"volumen", "audio de"})) {
			std::string src = is_mic ? "micrófono" : is_desk ? "escritorio" : "";
			if (src.empty()) {
				size_t p = n.find(" de ");
				if (p != std::string::npos)
					src = n.substr(p + 4);
			}
			if (!src.empty()) {
				if (has_any(n, {"silencia", "mutea", "apaga", "quita el sonido", "mute"}))
					return reply = result_sentence(call("obs_audio", {{"fuente", src}, {"accion", "silenciar"}})), true;
				if (has_any(n, {"activa", "desmutea", "enciende", "quita el silencio", "unmute"}))
					return reply = result_sentence(call("obs_audio", {{"fuente", src}, {"accion", "activar"}})), true;
				double step = has_any(n, {"mucho", "bastante"}) ? 8 : 3;
				if (has_any(n, {"baja", "menos"}))
					return reply = result_sentence(call("obs_audio", {{"fuente", src}, {"accion", "volumen"}, {"cambio_db", -step}})), true;
				if (has_any(n, {"sube", "mas alto", "aumenta"}))
					return reply = result_sentence(call("obs_audio", {{"fuente", src}, {"accion", "volumen"}, {"cambio_db", step}})), true;
				size_t pc = n.find('%');
				if (pc != std::string::npos) {
					size_t b = n.find_last_not_of("0123456789", pc - 1);
					double v = atof(n.substr(b == std::string::npos ? 0 : b + 1, pc).c_str());
					return reply = result_sentence(call("obs_audio", {{"fuente", src}, {"accion", "volumen"}, {"porcentaje", v}})), true;
				}
			}
			if (has_any(n, {"funciona", "va bien", "se escucha", "oye", "problema", "revisa"})) {
				json r = call("diagnostico_audio", json::object());
				std::string bad;
				for (auto &c : r["comprobaciones"])
					if (!c.value("ok", true) && bad.empty())
						bad = c.value("detalle", "");
				reply = bad.empty() ? "El audio se ve bien: micrófono activo y con señal." : "Encontré algo: " + bad + ".";
				return true;
			}
		}
		// cámara y fuentes
		if (has_any(n, {"camara", "webcam"})) {
			if (has_any(n, {"pantalla completa", "grande", "completa"}))
				return reply = result_sentence(call("obs_fuente", {{"fuente", "cámara"}, {"accion", "pantalla_completa"}})), true;
			if (has_any(n, {"restaura", "como estaba", "normal"}))
				return reply = result_sentence(call("obs_fuente", {{"fuente", "cámara"}, {"accion", "restaurar"}})), true;
			if (has_any(n, {"oculta", "apaga", "quita", "esconde", "desactiva"}))
				return reply = result_sentence(call("obs_fuente", {{"fuente", "cámara"}, {"accion", "ocultar"}})), true;
			if (has_any(n, {"activa", "muestra", "enciende", "pon", "ensena"}))
				return reply = result_sentence(call("obs_fuente", {{"fuente", "cámara"}, {"accion", "mostrar"}})), true;
		}
		if (has_any(n, {"clip"}) && has_any(n, {"crea", "haz", "guarda", "marca", "clipea"}))
			return reply = result_sentence(call("crear_clip", {{"motivo", text}})), true;
		if (has_any(n, {"repeticion", "replay"}) && has_any(n, {"guarda"}))
			return reply = result_sentence(call("obs_repeticion", {{"accion", "guardar"}})), true;
		if (has_any(n, {"modo estudio"}))
			return reply = result_sentence(call("obs_modo_estudio", {{"activar", !has_any(n, {"quita", "desactiva", "apaga", "sal"})}})), true;
		if (has_any(n, {"transicion"})) {
			if (has_any(n, {"siguiente", "otra", "cambia"}) && !has_any(n, {" a "}))
				return reply = result_sentence(call("obs_transicion", {{"accion", "siguiente"}})), true;
			size_t p = n.find(" a ");
			if (p != std::string::npos)
				return reply = result_sentence(call("obs_transicion", {{"accion", "usar"}, {"nombre", n.substr(p + 3)}})), true;
		}
		if (has_any(n, {"estado", "como va", "como esta", "que tal va"})) {
			std::lock_guard<std::mutex> lk(mx);
			json rec = obs.value("recording", json::object()), st = obs.value("streaming", json::object());
			reply = std::string(rec.value("active", false) ? "Grabando (" + std::to_string(rec.value("seconds", 0)) + " s)" : "Sin grabar") + ", " +
				(st.value("active", false) ? "en directo" : "sin directo") + ", escena " + obs.value("scene", "?") + ".";
			return true;
		}
		if (has_any(n, {"recuerda que", "acuerdate de que"})) {
			size_t p = n.find("que ");
			std::string fact = text.substr(std::min(text.size(), text.find("que ") == std::string::npos ? 0 : text.find("que ") + 4));
			(void)p;
			reply = result_sentence(remember(fact, "creador"));
			return true;
		}
		return false;
	}

	// ---------------------------------------------------------------- eventos del entorno (proactividad)
	void notable(const std::string &kind, const std::string &event_text, const std::string &local_line, int importance)
	{
		// importance: 1 = curioso, 2 = interesante, 3 = importante (problema)
		bool connected = rt_connected;
		bool can_talk;
		{
			std::lock_guard<std::mutex> lk(mx);
			emit("important_event_detected", {{"kind", kind}, {"text", event_text}, {"importance", importance}});
			if (importance >= 3)
				alert_until = now_s() + 3.0;
			int pro = proactivity();
			bool active = cfg.value("enabled", false) && conversation;
			bool comm = cfg.value("commentary", json::object()).value("enabled", true);
			double gap = cfg.value("commentary", json::object()).value("min_interval_s", 45.0);
			// silencioso (0) solo problemas; compañero (1) problemas y lo muy interesante; comentarista/copresentador (2) todo
			bool wants = importance >= 3 || (comm && pro >= 2 && importance >= 1) || (comm && pro >= 1 && importance >= 2);
			can_talk = active && wants && !user_speaking && (importance >= 3 || now_s() - last_comment > gap);
			if (can_talk)
				last_comment = now_s();
		}
		if (connected) {
			send({{"type", "conversation.item.create"},
			      {"item", {{"type", "message"}, {"role", "user"}, {"content", json::array({json{{"type", "input_text"}, {"text", "[EVENTO] " + event_text}}})}}}});
			if (can_talk && !speaking())
				request_response({{"instructions", session_instructions + "\nAcaba de ocurrir un evento: coméntalo en una sola frase breve y natural, "
										       "acorde a tu personalidad, sin repetir frases anteriores."}});
		} else if (can_talk && !local_line.empty()) {
			{
				std::lock_guard<std::mutex> lk(mx);
				say_line("jarvis", local_line, {{"local", true}});
			}
			speak_local(local_line);
		}
	}

	void watch_obs()
	{
		json o, l;
		{
			std::lock_guard<std::mutex> lk(mx);
			o = obs;
			l = live;
		}
		json rec = o.value("recording", json::object()), st = o.value("streaming", json::object());
		bool r = rec.value("active", false), s = st.value("active", false), recon = st.value("reconnecting", false);
		if (!watched_once && !o.empty()) { // primer estado: se adopta sin anunciar nada
			watched_once = true;
			prev_rec = r;
			prev_stream = s;
			prev_reconnecting = recon;
			prev_moment_open = l.value("moment", json::object()).value("open", false);
			return;
		}
		if (prev_rec && !r)
			notable("recording_stopped", "La grabación de OBS se ha detenido.", phrase({"La grabación se detuvo.", "Ojo, la grabación ya no está activa."}), 2);
		if (!prev_rec && r)
			notable("recording_started", "La grabación de OBS ha empezado.", "", 1);
		if (!prev_stream && s)
			notable("stream_started", "La transmisión en directo ha empezado.", phrase({"¡Estamos en directo!", "Directo en marcha."}), 2);
		if (prev_stream && !s)
			notable("stream_stopped", "La transmisión en directo ha terminado.", "La transmisión terminó.", 2);
		if (!prev_reconnecting && recon)
			notable("stream_reconnecting", "La transmisión está reconectando: hay problemas de red.", "La transmisión está reconectando, revisa la conexión.", 3);
		int dropped = st.value("frames_dropped", 0);
		if (s && prev_dropped >= 0 && dropped - prev_dropped > 60)
			notable("frames_dropped", "Se han perdido " + std::to_string(dropped - prev_dropped) + " cuadros de la transmisión en el último momento.",
				"Se están perdiendo cuadros en la transmisión.", 3);
		prev_dropped = s ? dropped : -1;
		prev_rec = r;
		prev_stream = s;
		prev_reconnecting = recon;
		// micrófono silenciado durante el directo
		std::string mic = o.value("mic", "");
		bool muted = false;
		for (auto &e : o.value("audio", json::array()))
			if (e.value("name", "") == mic)
				muted = e.value("muted", false);
		if (s && muted) {
			if (!muted_streaming_since)
				muted_streaming_since = now_s();
			if (!muted_warned && now_s() - muted_streaming_since > 30) {
				muted_warned = true;
				notable("mic_muted_live", "El micrófono lleva más de 30 segundos silenciado durante el directo.", "Tu micrófono lleva un rato silenciado en el directo.", 3);
			}
		} else {
			muted_streaming_since = 0;
			muted_warned = false;
		}
		// momentos detectados por PRO para OBS Studio (audio, reacciones) — reutiliza el detector existente
		json mo = l.value("moment", json::object());
		bool open = mo.value("open", false);
		int total = mo.value("total", 0);
		if (open && !prev_moment_open)
			notable("moment", "PRO para OBS Studio detectó un posible momento destacado (disparador: " + mo.value("trigger", std::string("?")) +
						  ", intensidad " + std::to_string((int)(mo.value("level", 0.0) * 100)) + "%). Podría ser un buen clip.",
				phrase({"¡Eso pinta a clip!", "Momentazo detectado.", "Esto merece un clip."}), 2);
		if (open && !prev_moment_open && cfg_bool("vision", "auto_on_moment") && rt_connected)
			std::thread([this] { look(); }).detach();
		prev_moment_open = open;
		prev_moments = total;
	}

	// ---------------------------------------------------------------- ciclo principal
	void loop()
	{
		double last_obs = 0;
		std::vector<int16_t> chunk;
		while (run) {
			std::this_thread::sleep_for(std::chrono::milliseconds(40));
			if (!vs)
				vs = voice_shm_open();
			bool listen, active, pub, echo, pulsar, connected = rt_connected;
			{
				std::lock_guard<std::mutex> lk(mx);
				active = cfg.value("enabled", false) && conversation;
				listen = active && cfg.value("listen", true);
				pub = cfg["public"].value("enabled", false);
				echo = cfg.value("echo_guard", false);
				pulsar = cfg.value("wake_mode", "nombre") == "pulsar";
			}
			if (vs) {
				{ // un canal y una fuente de OBS por agente visible
					std::lock_guard<std::mutex> lk(mx);
					for (int c = 0; c < AIVC_VOICE_CH; c++) {
						json ag = agent_by_ch(c);
						std::string nm = !ag.is_null() && ag.value("visible", true) ? ag.value("nombre", "") + " (voz)" : (c == 0 ? "JARVIS (voz)" : "");
						if (nm.size() > 63)
							nm.resize(63);
						if (strcmp((const char *)vs->ch_name[c], nm.c_str()) != 0)
							snprintf((char *)vs->ch_name[c], sizeof(vs->ch_name[c]), "%s", nm.c_str());
						vs->out_enabled[c] = pub && !(ag.is_object() && ag.value("silenciado", false)) ? 1 : 0;
					}
				}
				vs->mic_enable = listen ? 1 : 0;
				// audio del micrófono → OpenAI (bloques de 100 ms)
				uint64_t w = vs->mic_w;
				if (!listen || mic_r > w || w - mic_r > AIVC_VOICE_RING)
					mic_r = w;
				bool sp_now = speaking();
				{ // detector de fuga: el micrófono sube mucho justo mientras JARVIS habla por el canal privado
					std::lock_guard<std::mutex> lk(mx);
					float db = vs->mic_db;
					if (listen && vs->mic_source[0] && priv.is_open()) {
						if (!sp_now && !user_speaking)
							mic_base_db = mic_base_db * 0.97 + db * 0.03;
						else if (sp_now && !user_speaking) {
							leak_samples++;
							if (db > mic_base_db + 15 && db > -45)
								leak_hits++;
							if (leak_samples >= 40 && !leak) { // ~1,6 s de voz observada
								if (leak_hits / leak_samples > 0.6) {
									leak = true;
									set_error("eco", "la voz del canal privado se cuela por el micrófono (altavoces o retorno del mezclador): "
											 "se activa el antieco; usa auriculares o quita el retorno para que sea privada de verdad");
									emit("echo_leak_detected", {{"mic_db", db}, {"base_db", mic_base_db}});
								}
								leak_samples = leak_hits = 0;
							}
						}
					}
				}
				bool gate = ((echo || leak) && sp_now) || (pulsar && !ptt);
				while (w - mic_r >= 2400) {
					chunk.resize(2400);
					for (int i = 0; i < 2400; i++)
						chunk[i] = vs->mic[(mic_r + i) % AIVC_VOICE_RING];
					mic_r += 2400;
					if (connected && !gate)
						send({{"type", "input_audio_buffer.append"}, {"audio", b64_encode(chunk.data(), chunk.size() * 2)}});
				}
				std::lock_guard<std::mutex> lk(mx);
				if (listen && vs->plugin_ns == 0)
					set_error("microfono", "el plugin no está escuchando (¿OBS cerrado?)");
				else if (listen && vs->mic_source[0] == 0 && vs->plugin_ns)
					set_error("microfono", "no se encontró el micrófono en OBS");
				else
					set_error("microfono", "");
				if (pub && !vs->voice_source[0])
					set_error("voz_publica", "la fuente «JARVIS (voz)» todavía no está en OBS");
				else
					set_error("voz_publica", "");
			}
			if (now_s() - last_obs > 1.0) {
				last_obs = now_s();
				read_obs();
				bool online;
				{
					std::lock_guard<std::mutex> lk(mx);
					online = obs_online();
					if (active)
						set_error("obs", online ? "" : "OBS no está conectado");
					else
						set_error("obs", "");
				}
				watch_obs();
				{
					std::string sc;
					{
						std::lock_guard<std::mutex> lk(mx);
						sc = obs.value("scene", "");
					}
					studio_scene_changed(sc == "Estudio JARVIS");
				}
				// lista de escenas cambiada → instrucciones al día
				uint32_t h = 0;
				{
					std::lock_guard<std::mutex> lk(mx);
					std::string sum = obs_summary();
					for (char c : sum)
						h = h * 31 + (uint8_t)c;
				}
				if (connected && h != lists_hash) {
					lists_hash = h;
					send(session_update(false));
				}
				if (active && !priv.is_open())
					ensure_private();
			}
			show_step(); // turnos del programa del estudio
			// fin de habla → ventana de seguimiento
			static bool was_speaking = false;
			bool sp = speaking();
			if (was_speaking && !sp) {
				std::lock_guard<std::mutex> lk(mx);
				last_jarvis_end = now_s();
				emit("response_audio_finished", json::object());
			}
			was_speaking = sp;
		}
	}

	// ---------------------------------------------------------------- estado para el panel
	json state()
	{
		float sl = speak_level();
		bool sp = speaking();
		std::lock_guard<std::mutex> lk(mx);
		bool active = cfg.value("enabled", false) && conversation;
		float mic_db = vs ? vs->mic_db : -120.f;
		bool mic_on = vs && vs->mic_enable && vs->mic_source[0];
		Visual v = V_IDLE;
		bool critical = errors.count("openai") && rt_want;
		if (!cfg.value("enabled", false))
			v = V_IDLE;
		else if ((errors.count("obs") && active) || critical || errors.count("presupuesto"))
			v = V_ERROR;
		else if (now_s() < alert_until)
			v = V_ALERT;
		else if (tools_running > 0)
			v = V_EXECUTING;
		else if (sp)
			v = V_SPEAKING;
		else if (response_active && now_s() - analyzing_since < 20)
			v = V_ANALYZING;
		else if (active && mic_on && (user_speaking || mic_db > -45))
			v = V_LISTENING;
		json errs = json::array();
		for (auto &e : errors)
			errs.push_back({{"component", e.first}, {"message", e.second}});
		std::string d = today();
		double usd = usage.value(d, json::object()).value("usd", 0.0);
		bool online_mode = rt_connected;
		json caps = {
			{"conversacion_por_voz", online_mode},
			{"comprension_libre", online_mode},
			{"vision_con_analisis", online_mode && cfg_bool("vision", "enabled")},
			{"ordenes_de_obs", true},
			{"voz_local", true},
			{"avisos_importantes", true},
		};
		std::string mode_txt = online_mode ? "conectado a " + provider_name() + " (" + (gemini() ? cfg.value("gemini_model", "") : cfg.value("model", "")) + ")"
				       : key.empty()     ? "modo local: sin clave de " + provider_name()
				       : !active	 ? "en reposo"
							 : "modo local: " + rt_status;
		return {
			{"enabled", cfg.value("enabled", false)},
			{"conversation", conversation},
			{"visual", VNAME[v]},
			{"mode", online_mode ? "openai" : "local"},
			{"mode_text", mode_txt},
			{"rt_status", rt_status},
			{"key_configured", !key.empty()},
			{"provider", cfg.value("provider", "openai")},
			{"keys", {{"openai", !okey.empty()}, {"gemini", !gkey.empty()}}},
			{"key_hint", key.size() > 8 ? "…" + key.substr(key.size() - 4) : ""},
			{"model", cfg.value("model", "")},
			{"personality", cfg.value("personality", "")},
			{"wake_mode", cfg.value("wake_mode", "")},
			{"mic", {{"listening", mic_on}, {"db", mic_db}, {"source", vs ? std::string(vs->mic_source) : ""}, {"muted", vs && vs->mic_muted}, {"user_speaking", user_speaking}, {"ptt", ptt}}},
			{"speak_level", sl},
			{"speaking", sp},
			{"tools_running", tools_running},
			{"channels",
			 {{"private", {{"enabled", cfg["private"].value("enabled", true)}, {"open", priv.is_open()}, {"device", priv.device()}, {"volume", cfg["private"].value("volume", 0.9)}}},
			  {"public", {{"enabled", cfg["public"].value("enabled", false)}, {"present", vs && vs->voice_source[0]}, {"channel", vs ? vs->voice_channel[0] : 0},
				      {"name", vs ? std::string(vs->voice_name[0]) : ""}, {"db", vs ? vs->out_db[0] : -120.f}}},
			  {"agents", [&] {
				   json a = json::array();
				   for (int c = 0; vs && c < AIVC_VOICE_CH; c++)
					   if (vs->voice_source[c])
						   a.push_back({{"ch", c}, {"name", std::string(vs->voice_name[c])}, {"obs_channel", vs->voice_channel[c]}, {"db", vs->out_db[c]}});
				   return a;
			   }()}}},
			{"show", {{"active", show.active}, {"paused", show.paused}, {"topic", show.topic}, {"turns", show.turns}, {"max_turns", show.max_turns}, {"speaking", show.speaking}}},
			{"plugin_alive", vs && vs->plugin_ns != 0},
			{"errors", errs},
			{"capabilities", caps},
			{"cost", {{"today_usd", std::round(usd * 10000) / 10000}, {"budget_usd", cfg.value("budget_usd_day", 2.0)}}},
			{"last", {{"heard", last_heard}, {"said", last_said}, {"tool", last_tool}, {"partial_user", user_partial}, {"partial_jarvis", jarvis_partial}}},
			{"pending_confirm", [&] {
				 json a = json::array();
				 for (auto &p : pending_confirm)
					 if (now_s() - p.second < 90)
						 a.push_back(p.first);
				 return a;
			 }()},
			{"ev_seq", ev_seq},
			{"tr_seq", tr_seq},
		};
	}

	json set_config(const json &part, std::string &err)
	{
		bool restart_rt = false, plugin = false;
		{
			std::lock_guard<std::mutex> lk(mx);
			json c = cfg;
			merge(c, part);
			// validación
			static const std::set<std::string> MODELS = {"gpt-realtime-2.1-mini", "gpt-realtime-2.1", "gpt-realtime-2"};
			static const std::set<std::string> VOICES = {"alloy", "ash", "ballad", "coral", "echo", "sage", "shimmer", "verse", "marin", "cedar"};
			static const std::set<std::string> WAKE = {"nombre", "siempre", "pulsar"};
			if (!MODELS.count(c.value("model", "")))
				c["model"] = "gpt-realtime-2.1-mini";
			if (!VOICES.count(c.value("voice", "")))
				c["voice"] = "marin";
			if (!WAKE.count(c.value("wake_mode", "")))
				c["wake_mode"] = "nombre";
			if (!pers.value("modos", json::object()).contains(c.value("personality", "")))
				c["personality"] = "companero";
			c["speed"] = std::max(0.25, std::min(1.5, c.value("speed", 1.0)));
			c["budget_usd_day"] = std::max(0.0, std::min(100.0, c.value("budget_usd_day", 2.0)));
			c["private"]["volume"] = std::max(0.0, std::min(1.0, c["private"].value("volume", 0.9)));
			if (c.value("provider", "") != "gemini")
				c["provider"] = "openai";
			restart_rt = c.value("provider", "") != cfg.value("provider", "") || c.value("gemini_model", "") != cfg.value("gemini_model", "") ||
				     c.value("model", "") != cfg.value("model", "") || c.value("voice", "") != cfg.value("voice", "") ||
				     c.value("transcribe_model", "") != cfg.value("transcribe_model", "") || c.value("language", "") != cfg.value("language", "");
			bool mode_or_pers = c.value("wake_mode", "") != cfg.value("wake_mode", "") || c.value("personality", "") != cfg.value("personality", "");
			plugin = c["public"].value("enabled", false) != cfg["public"].value("enabled", false) ||
				 c.value("listen_when_muted", false) != cfg.value("listen_when_muted", false) || c.value("mic_source", "") != cfg.value("mic_source", "");
			if (c.value("budget_usd_day", 2.0) > cfg.value("budget_usd_day", 2.0))
				errors.erase("presupuesto");
			if (c["private"].value("device", "") != cfg["private"].value("device", "")) { // dispositivo nuevo: volver a medir la fuga
				leak = false;
				leak_hits = leak_samples = 0;
				errors.erase("eco");
			}
			cfg = c;
			refresh_key();
			if (restart_rt) {
				errors.erase("openai");
				rt_next_try = 0;
			}
			save_cfg();
			emit("config_changed", part);
			if (mode_or_pers && rt_connected && !restart_rt)
				lists_hash = 0; // se reenvía la sesión con las instrucciones nuevas en el siguiente ciclo
		}
		if (restart_rt && rt_connected)
			close_ws(); // se vuelve a conectar con la configuración nueva
		if (plugin)
			push_plugin_cfg();
		ensure_private();
		err.clear();
		std::lock_guard<std::mutex> lk(mx);
		return cfg;
	}
};

Core *g = nullptr;
} // namespace

// ============================================================================= API pública

void jarvis_start(const JarvisHost &h)
{
	if (g)
		return;
	g = new Core();
	g->host = h;
	g->load();
	g->run = true;
	g->vs = voice_shm_open();
	g->push_plugin_cfg();
	g->loop_th = std::thread([] { g->loop(); });
	g->rt_th = std::thread([] { g->rt_loop(); });
	g->tts_th = std::thread([] { g->tts_loop(); });
	g->log("JARVIS AI listo (" + std::string(g->key.empty() ? "sin clave de OpenAI: modo local" : "clave de OpenAI configurada") + ")");
}

void jarvis_stop()
{
	if (!g)
		return;
	g->run = false;
	g->rt_want = false;
	g->close_ws();
	g->tts_cv.notify_all();
	if (g->vs) {
		g->vs->mic_enable = 0;
		for (int c = 0; c < AIVC_VOICE_CH; c++)
			g->vs->out_enabled[c] = 0;
	}
	for (auto *t : {&g->loop_th, &g->rt_th, &g->tts_th})
		if (t->joinable())
			t->join();
	g->show_stop("cierre");
	g->close_agent_sessions();
	g->priv.close();
	g->save_metrics();
}

json jarvis_state()
{
	return g ? g->state() : json{{"enabled", false}};
}

json jarvis_events(uint64_t since)
{
	json a = json::array();
	if (!g)
		return a;
	std::lock_guard<std::mutex> lk(g->mx);
	for (auto &e : g->events)
		if (e.value("seq", 0ull) > since)
			a.push_back(e);
	return a;
}

json jarvis_transcript(uint64_t since)
{
	json a = json::array();
	if (!g)
		return a;
	std::lock_guard<std::mutex> lk(g->mx);
	for (auto &e : g->transcript)
		if (e.value("seq", 0ull) > since)
			a.push_back(e);
	return a;
}

json jarvis_config_get()
{
	if (!g)
		return json::object();
	std::lock_guard<std::mutex> lk(g->mx);
	return g->cfg;
}

json jarvis_config_set(const json &part, std::string &err)
{
	if (!g) {
		err = "JARVIS no está iniciado";
		return json::object();
	}
	return g->set_config(part, err);
}

json jarvis_personality_get()
{
	if (!g)
		return json::object();
	std::lock_guard<std::mutex> lk(g->mx);
	return g->pers;
}

bool jarvis_personality_set(const json &p, std::string &err)
{
	if (!g)
		return false;
	if (!p.is_object() || !p.contains("modos") || !p["modos"].is_object() || p["modos"].empty()) {
		err = "la personalidad necesita un objeto «modos» con al menos un modo";
		return false;
	}
	for (auto &m : p["modos"].items())
		if (!m.value().is_object() || !m.value().contains("instrucciones")) {
			err = "el modo «" + m.key() + "» necesita «instrucciones»";
			return false;
		}
	std::lock_guard<std::mutex> lk(g->mx);
	g->pers = p;
	write_json(g->P("jarvis_personality.json"), p);
	g->lists_hash = 0; // instrucciones nuevas a la sesión
	g->emit("config_changed", {{"personality_file", true}});
	return true;
}

json jarvis_key_set(const std::string &k, const std::string &provider_hint)
{
	if (!g)
		return {{"ok", false}};
	std::string key = k;
	key.erase(0, key.find_first_not_of(" \t\r\n"));
	key.erase(key.find_last_not_of(" \t\r\n") + 1);
	// Google AI Studio emite claves «AQ.…» (formato nuevo) o «AIza…» (antiguo); OpenAI, «sk-…».
	// Si el formato no lo dice, manda el proveedor elegido en el panel.
	bool gem = key.rfind("AIza", 0) == 0 || key.rfind("AQ.", 0) == 0 || (key.rfind("sk-", 0) != 0 && provider_hint == "gemini");
	if (key.size() < 20 || key.find_first_of(" \t\r\n") != std::string::npos)
		return {{"ok", false}, {"error", "la clave parece incompleta: cópiala entera, sin espacios"}};
	if (!gem && key.rfind("sk-", 0) != 0)
		return {{"ok", false}, {"error", "no parece una clave de OpenAI (sk-…); si es de Gemini, elige «Gemini» en Proveedor"}};
	std::string blob = protect_data(key);
	if (blob.empty())
		return {{"ok", false}, {"error", "Windows no pudo cifrar la clave"}};
	{
		std::ofstream f(g->P(gem ? "jarvis_key_gemini.bin" : "jarvis_key.bin"), std::ios::binary | std::ios::trunc);
		f << blob;
	}
	bool switched;
	{
		std::lock_guard<std::mutex> lk(g->mx);
		(gem ? g->gkey : g->okey) = key;
		switched = g->cfg.value("provider", "openai") != (gem ? "gemini" : "openai");
		g->cfg["provider"] = gem ? "gemini" : "openai"; // la clave nueva elige el proveedor
		g->save_cfg();
		g->refresh_key();
		g->errors.erase("openai");
		for (auto it = g->errors.begin(); it != g->errors.end();)
			it = it->first.rfind("agente_", 0) == 0 ? g->errors.erase(it) : std::next(it);
		g->rt_next_try = 0;
		g->emit("key_configured", {{"provider", gem ? "gemini" : "openai"}});
	}
	if (switched)
		g->close_ws();
	return {{"ok", true}, {"provider", gem ? "gemini" : "openai"}, {"hint", "…" + key.substr(key.size() - 4)}};
}

json jarvis_key_clear()
{
	if (!g)
		return {{"ok", false}};
	std::error_code ec;
	{
		std::lock_guard<std::mutex> lk(g->mx);
		bool gem = g->gemini();
		fs::remove(g->P(gem ? "jarvis_key_gemini.bin" : "jarvis_key.bin"), ec);
		std::string &k = gem ? g->gkey : g->okey;
		k.assign(k.size(), '\0');
		k.clear();
		g->key.assign(g->key.size(), '\0');
		g->key.clear();
		g->emit("key_removed", json::object());
	}
	g->close_ws();
	return {{"ok", true}};
}

json jarvis_key_test()
{
	if (!g)
		return {{"ok", false}};
	std::string k;
	{
		std::lock_guard<std::mutex> lk(g->mx);
		k = g->key;
	}
	if (k.empty())
		return {{"ok", false}, {"error", "no hay clave configurada"}};
	std::string err;
	int st;
	bool gem;
	std::string gmodel;
	{
		std::lock_guard<std::mutex> lk(g->mx);
		gem = g->gemini();
		gmodel = g->cfg.value("gemini_model", "gemini-3.1-flash-live-preview");
	}
	if (gem) {
		HttpResponse r = http_request("GET", "https://generativelanguage.googleapis.com/v1beta/models/" + gmodel, {{"x-goog-api-key", k}}, "", 20);
		k.assign(k.size(), '\0');
		st = r.status;
		err = r.error;
		if (st >= 400) {
			try {
				err = json::parse(r.body)["error"].value("message", err);
			} catch (...) {
			}
		}
		std::string msg = st == 200 ? "la clave de Gemini funciona y el modelo " + gmodel + " está disponible (nivel gratuito)"
				  : st == 400 || st == 403 ? "clave de Gemini no válida: " + err
				  : st == 404 ? "la clave funciona pero el modelo " + gmodel + " no está disponible"
				  : st == 429 ? "límite de uso gratuito de Gemini alcanzado; vuelve a intentarlo más tarde"
				  : st == 0   ? "sin conexión: " + err
					      : "HTTP " + std::to_string(st) + (err.empty() ? "" : ": " + err);
		std::lock_guard<std::mutex> lk(g->mx);
		g->emit("key_tested", {{"ok", st == 200}, {"http", st}});
		return {{"ok", st == 200}, {"http", st}, {"message", msg}, {"provider", "gemini"}};
	}
	if (g->host.key_check)
		st = g->host.key_check(k, err);
	else {
		HttpResponse r = http_request("GET", "https://api.openai.com/v1/models/" + std::string("gpt-realtime-2.1-mini"), {{"Authorization", "Bearer " + k}}, "", 20);
		st = r.status;
		err = r.error;
		if (st >= 400) {
			try {
				err = json::parse(r.body)["error"].value("message", err);
			} catch (...) {
			}
		}
	}
	k.assign(k.size(), '\0');
	std::string msg = st == 200 ? "la clave funciona y el modelo gpt-realtime-2.1-mini está disponible"
			  : st == 401 ? "clave no válida"
			  : st == 404 ? "la clave funciona pero el modelo no está disponible para esta cuenta"
			  : st == 429 ? "límite de uso o saldo agotado en la cuenta de OpenAI"
			  : st == 0   ? "sin conexión: " + err
				      : "HTTP " + std::to_string(st) + (err.empty() ? "" : ": " + err);
	std::lock_guard<std::mutex> lk(g->mx);
	g->emit("key_tested", {{"http", st}});
	return {{"ok", st == 200}, {"http", st}, {"message", msg}};
}

json jarvis_say(const std::string &text)
{
	if (!g || text.empty())
		return {{"ok", false}};
	{
		std::lock_guard<std::mutex> lk(g->mx);
		g->say_line("user", text, {{"escrito", true}});
		g->last_heard = text;
		g->emit("transcript", {{"text", text}, {"typed", true}});
	}
	if (g->rt_connected) {
		g->send({{"type", "conversation.item.create"},
			 {"item", {{"type", "message"}, {"role", "user"}, {"content", json::array({json{{"type", "input_text"}, {"text", text}}})}}}});
		if (g->speaking())
			g->interrupt("nuevo mensaje escrito");
		if (!g->show_user_text(text))
			g->request_response();
		return {{"ok", true}, {"mode", "openai"}};
	}
	// modo local
	std::string reply;
	{
		std::lock_guard<std::mutex> lk(g->mx);
		g->emit("analysis_started", {{"kind", "local"}});
	}
	bool understood = g->local_command(text, reply);
	{
		std::lock_guard<std::mutex> lk(g->mx);
		if (!understood) {
			reply = g->key.empty() ? "Sin conexión con la IA solo entiendo órdenes de OBS (escenas, grabación, audio, cámara, clips…). "
						 "Para conversar, añade tu clave de OpenAI en Ajustes."
					       : "Ahora mismo no tengo conexión con la IA; solo entiendo órdenes de OBS. Activa la conversación para charlar.";
			g->metric_push("not_understood", {{"text", text}, {"t", iso_now()}});
		}
		g->say_line("jarvis", reply, {{"local", true}});
		g->last_said = reply;
		g->emit("analysis_completed", {{"kind", "local"}, {"understood", understood}});
	}
	bool active;
	{
		std::lock_guard<std::mutex> lk(g->mx);
		active = g->cfg.value("enabled", false);
	}
	if (active)
		g->speak_local(reply);
	return {{"ok", true}, {"mode", "local"}, {"understood", understood}, {"reply", reply}};
}

json jarvis_control(const json &c)
{
	if (!g)
		return {{"ok", false}};
	std::string a = c.value("action", "");
	if (a == "start" || a == "stop") {
		{
			std::lock_guard<std::mutex> lk(g->mx);
			g->conversation = a == "start";
			if (a == "start" && !g->cfg.value("enabled", false)) {
				g->cfg["enabled"] = true;
				g->save_cfg();
			}
			g->emit(a == "start" ? "conversation_started" : "conversation_stopped", json::object());
			g->rt_next_try = 0;
		}
		if (a == "stop") {
			g->close_ws();
			g->stop_voice();
		} else
			g->ensure_private();
		return {{"ok", true}};
	}
	if (a == "interrupt") {
		g->interrupt("desde el panel");
		return {{"ok", true}};
	}
	if (a == "ptt_down" || a == "ptt_up") {
		bool down = a == "ptt_down";
		{
			std::lock_guard<std::mutex> lk(g->mx);
			g->ptt = down;
		}
		if (down && g->speaking())
			g->interrupt("pulsar para hablar");
		if (!down && g->rt_connected) {
			g->send({{"type", "input_audio_buffer.commit"}});
			g->request_response();
		}
		return {{"ok", true}};
	}
	if (a == "test_voice") {
		std::string txt = c.value("text", "Hola, soy JARVIS. Así sueno por este canal.");
		{
			std::lock_guard<std::mutex> lk(g->mx);
			g->say_line("jarvis", txt, {{"local", true}, {"prueba", true}});
		}
		g->ensure_private();
		g->speak_local(txt);
		return {{"ok", true}};
	}
	if (a == "look") {
		return g->look();
	}
	if (a == "presentation") {
		g->ensure_private();
		g->studio_presentation();
		return {{"ok", true}};
	}
	if (a == "show_start") {
		json r = g->run_tool("show_iniciar", {{"tema", c.value("tema", "")}, {"modo", c.value("modo", "debate")}, {"turnos", c.value("turnos", 8)}});
		if (r.value("ok", false))
			g->jarvis_turn("presenta el tema «" + c.value("tema", std::string()) + "» en una frase y da la palabra con show_turno al primer agente.");
		return r;
	}
	if (a == "show_stop") {
		g->show_stop("desde el panel");
		return {{"ok", true}};
	}
	if (a == "studio" || a == "camera" || a == "screen") {
		json r = a == "studio" ? g->run_tool(c.value("enter", true) ? "estudio_entrar" : c.value("setup", false) ? "estudio_preparar" : "estudio_salir", json::object())
		       : a == "camera" ? g->run_tool("estudio_camara", {{"plano", c.value("plano", "auto")}, {"agente", c.value("agente", "")}})
				       : g->run_tool("estudio_pantalla", {{"titulo", c.value("titulo", "")}, {"subtitulo", c.value("subtitulo", "")}});
		r.erase("_sin_respuesta");
		return r;
	}
	if (a == "simulate_event") { // solo para desarrollo y pruebas visuales
		std::string k = c.value("kind", "alert");
		g->notable(k, c.value("text", "Evento de prueba"), c.value("line", ""), c.value("importance", 3));
		return {{"ok", true}};
	}
	return {{"ok", false}, {"error", "acción desconocida"}};
}

json jarvis_memory_get()
{
	if (!g)
		return json::object();
	std::lock_guard<std::mutex> lk(g->mx);
	return {{"enabled", g->cfg_bool("memory", "enabled")}, {"items", g->memory.value("items", json::array())}, {"session", g->session_mem}};
}

json jarvis_memory_delete(const std::string &id)
{
	return g ? g->forget(id) : json{{"ok", false}};
}

json jarvis_improvements()
{
	if (!g)
		return json::array();
	std::lock_guard<std::mutex> lk(g->mx);
	json out = json::array();
	auto add = [&](const std::string &area, const std::string &obs, const std::string &prop) {
		out.push_back({{"area", area}, {"observacion", obs}, {"propuesta", prop}});
	};
	json lat = g->metrics.value("latency_ms", json::array());
	if (lat.size() >= 3) {
		double s = 0;
		for (auto &v : lat)
			s += v.get<double>();
		double avg = s / lat.size();
		if (avg > 1500)
			add("latencia", "La voz tarda de media " + std::to_string((int)avg) + " ms en empezar.",
			    g->cfg.value("model", "").find("mini") == std::string::npos ? "Prueba gpt-realtime-2.1-mini, que responde más rápido y cuesta menos."
											 : "Revisa la conexión a Internet; en modo «nombre» la transcripción añade espera: el modo «siempre» responde antes.");
	}
	double ok = g->metrics.value("tool_ok", 0.0), fail = g->metrics.value("tool_fail", 0.0);
	if (fail >= 3 && fail / std::max(1.0, ok + fail) > 0.2) {
		std::map<std::string, int> by;
		for (auto &f : g->metrics.value("tool_failures", json::array()))
			by[f.value("tool", "")]++;
		std::string worst;
		int wn = 0;
		for (auto &b : by)
			if (b.second > wn) {
				worst = b.first;
				wn = b.second;
			}
		add("herramientas", std::to_string((int)fail) + " de " + std::to_string((int)(ok + fail)) + " acciones fallaron (más: " + worst + ").",
		    "Revisa en el registro el motivo real de esos fallos (nombres de escenas/fuentes, ajustes de salida de OBS).");
	}
	json nu = g->metrics.value("not_understood", json::array());
	if (!nu.empty()) {
		std::string ex;
		for (size_t i = nu.size() > 3 ? nu.size() - 3 : 0; i < nu.size(); i++)
			ex += "«" + nu[i].value("text", "") + "» ";
		add("órdenes", std::to_string(nu.size()) + " órdenes escritas sin entender en modo local: " + ex,
		    "Si son frecuentes, se pueden añadir como órdenes locales nuevas o usar el modo conectado.");
	}
	std::map<std::string, int> rep;
	for (auto &l : g->recent_lines)
		rep[l]++;
	for (auto &r : rep)
		if (r.second >= 3)
			add("variedad", "JARVIS repitió «" + r.first + "» " + std::to_string(r.second) + " veces.", "Ajusta las instrucciones del modo de personalidad para pedir más variedad.");
	double ign = g->metrics.value("heard_ignored", 0.0), adr = g->metrics.value("heard_addressed", 0.0);
	if (ign + adr >= 10 && adr / (ign + adr) < 0.1)
		add("escucha", "Casi todo lo que oye no va dirigido a JARVIS.", "Usa «pulsar para hablar» si hay más personas cerca, o añade variantes de su nombre en Ajustes.");
	json errs = g->metrics.value("api_errors", json::array());
	if (errs.size() >= 3)
		add("conexión", std::to_string(errs.size()) + " errores recientes de la API (último: " + errs.back().value("message", "") + ").",
		    "Comprueba la clave, el saldo de la cuenta y el modelo elegido con «Probar clave».");
	std::string d = today();
	double usd = g->usage.value(d, json::object()).value("usd", 0.0), bud = g->cfg.value("budget_usd_day", 2.0);
	if (bud > 0 && usd > 0.7 * bud)
		add("coste", "Hoy se lleva " + std::to_string(usd).substr(0, 5) + " USD de un límite de " + std::to_string(bud).substr(0, 4) + " USD.",
		    "El modelo mini cuesta unas 3 veces menos en audio; el modo «nombre» evita respuestas innecesarias.");
	if (out.empty())
		add("general", "Sin problemas detectados con los datos actuales.", "Sigue usándolo; las propuestas aparecen con el uso real.");
	return out;
}

std::string jarvis_last_snapshot()
{
	if (!g)
		return "";
	std::lock_guard<std::mutex> lk(g->mx);
	return g->last_jpeg;
}

json jarvis_devices()
{
	json o = {{"outputs", audio_out_devices()}, {"local_voices", json::array()}};
	for (auto &v : local_tts_voices())
		o["local_voices"].push_back({{"id", v.id}, {"name", v.name}, {"lang", v.lang}});
	return o;
}

json jarvis_stage()
{
	return g ? g->stage() : json::object();
}

json jarvis_agents_get()
{
	if (!g)
		return json::array();
	std::lock_guard<std::mutex> lk(g->mx);
	return g->agents;
}

json jarvis_agents_set(const json &list, std::string &err)
{
	if (!g)
		return json::array();
	if (!list.is_array() || list.empty() || list.size() > AIVC_VOICE_CH) {
		err = "entre 1 y " + std::to_string(AIVC_VOICE_CH) + " participantes";
		return json::array();
	}
	json out = json::array();
	std::set<std::string> ids;
	int next_ch = 1;
	for (auto &a : list) {
		std::string id = norm(a.value("id", a.value("nombre", "")));
		id.erase(std::remove(id.begin(), id.end(), ' '), id.end());
		if (id.empty() || ids.count(id)) {
			err = "cada participante necesita un nombre distinto";
			return json::array();
		}
		ids.insert(id);
		json b = default_agents()[std::min<size_t>(2, out.size())];
		merge(b, a);
		b["id"] = id;
		b["ch"] = id == "jarvis" ? 0 : next_ch++;
		b["volumen"] = std::max(0.0, std::min(2.0, b.value("volumen", 1.0)));
		if (b.value("nombre", "").empty())
			b["nombre"] = id;
		out.push_back(b);
	}
	if (!ids.count("jarvis")) {
		err = "JARVIS tiene que estar: es el director";
		return json::array();
	}
	std::lock_guard<std::mutex> lk(g->mx);
	g->agents = out;
	g->save_agents();
	g->emit("agents_changed", {{"n", (int)out.size()}});
	return out;
}
