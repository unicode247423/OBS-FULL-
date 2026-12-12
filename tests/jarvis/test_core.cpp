/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// Prueba del JARVIS AI Core sin red ni OBS: un servidor Realtime simulado (protocolo GA de OpenAI)
// y un plugin simulado que ejecuta las acciones y devuelve el resultado marcado IA#<petición>.
//   g++ -std=c++17 -O1 -I studio/src tests/jarvis/test_core.cpp studio/src/jarvis_ai.cpp studio/src/jarvis_platform.cpp studio/src/net.cpp -lpthread
#include <cassert>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <fstream>
#include <mutex>
#include <thread>

#include "jarvis_ai.hpp"

using namespace std::chrono_literals;
namespace fs = std::filesystem;

static int fails = 0;
#define CHECK(c, msg)                                             \
	do {                                                      \
		if (c)                                            \
			printf("  ok   %s\n", msg);               \
		else {                                            \
			printf("  FALLA %s\n", msg);              \
			fails++;                                  \
		}                                                 \
	} while (0)

// ------------------------------------------------------------ servidor Realtime simulado
static std::vector<std::string> g_hosts;
struct FakeWs : WsConn {
	std::mutex mx;
	std::condition_variable cv;
	std::deque<std::string> to_client;
	std::vector<json> from_client;
	bool closed = false;
	bool send_text(const std::string &s) override
	{
		std::lock_guard<std::mutex> lk(mx);
		from_client.push_back(json::parse(s));
		cv.notify_all();
		return !closed;
	}
	bool recv(std::string &msg, std::string &err) override
	{
		std::unique_lock<std::mutex> lk(mx);
		cv.wait(lk, [&] { return !to_client.empty() || closed; });
		if (closed) {
			err = "cerrada";
			return false;
		}
		msg = to_client.front();
		to_client.pop_front();
		return true;
	}
	void close() override
	{
		std::lock_guard<std::mutex> lk(mx);
		closed = true;
		cv.notify_all();
	}
	void push(const json &j)
	{
		std::lock_guard<std::mutex> lk(mx);
		to_client.push_back(j.dump());
		cv.notify_all();
	}
	int count(const std::string &type)
	{
		std::lock_guard<std::mutex> lk(mx);
		int n = 0;
		for (auto &j : from_client)
			if (j.value("type", "") == type)
				n++;
		return n;
	}
	json last(const std::string &type)
	{
		std::lock_guard<std::mutex> lk(mx);
		for (auto it = from_client.rbegin(); it != from_client.rend(); ++it)
			if (it->value("type", "") == type)
				return *it;
		return json();
	}
	bool wait_count(const std::string &type, int n, int ms = 3000)
	{
		for (int i = 0; i < ms / 20; i++) {
			if (count(type) >= n)
				return true;
			std::this_thread::sleep_for(20ms);
		}
		return false;
	}
};

static FakeWs *g_ws = nullptr;
static std::vector<FakeWs *> g_all; // cada conexión: [0] JARVIS, luego un agente por sesión
static std::string g_auth;

// ------------------------------------------------------------ plugin simulado
static std::mutex pmx;
static std::vector<std::pair<std::string, uint32_t>> actions;
static json cmds = json::array();

static bool fake_cmd(const json &b, std::string &err)
{
	std::lock_guard<std::mutex> lk(pmx);
	if (b.value("type", "") == "moment") {
		actions.push_back({"moment", 0});
		return true;
	}
	if (b.value("type", "") != "jarvis_action") {
		err = "?";
		return false;
	}
	std::string a = b.value("text", "");
	uint32_t req = b.value("a", 0u);
	actions.push_back({a, req});
	std::string res = a.rfind("scene:", 0) == 0 ? "escena activa: " + a.substr(6) : a.rfind("volume:", 0) == 0 ? "volumen -9.0 dB (antes -6.0 dB)" : "hecho";
	cmds.insert(cmds.begin(), json{{"id", (int)cmds.size() + 1}, {"trigger", "IA#" + std::to_string(req)}, {"action", a}, {"status", 1}, {"result", res}, {"target", ""}});
	return true;
}
static json fake_live(uint32_t)
{
	std::lock_guard<std::mutex> lk(pmx);
	return {{"online", true}, {"jarvis", {{"obs_ok", true}, {"cmds", cmds}, {"mic_db", -30.0}, {"mic_base_db", -60.0}}}, {"plugin", {{"cam_source", "Cámara web"}}}, {"moment", {{"open", false}}}};
}
static std::string last_action()
{
	std::lock_guard<std::mutex> lk(pmx);
	return actions.empty() ? "" : actions.back().first;
}
static size_t n_actions()
{
	std::lock_guard<std::mutex> lk(pmx);
	return actions.size();
}

static json wait_tr(const std::string &role, const std::string &contains, int ms = 3000)
{
	for (int i = 0; i < ms / 20; i++) {
		for (auto &t : jarvis_transcript(0))
			if (t.value("role", "") == role && t.value("text", "").find(contains) != std::string::npos)
				return t;
		std::this_thread::sleep_for(20ms);
	}
	return json();
}

int main()
{
	fs::path dir = fs::temp_directory_path() / "jarvis_test";
	fs::remove_all(dir);
	fs::create_directories(dir);
	{ // estado de OBS como lo escribe el plugin
		json st = {{"scene", "Escena"},
			   {"scenes", json::array({json{{"name", "Escena"}}, json{{"name", "Juego principal"}}, json{{"name", "Pausa / Descanso"}}})},
			   {"transitions", json::array({json{{"name", "Corte"}}, json{{"name", "Desvanecimiento"}}})},
			   {"items", json::array({json{{"name", "Cámara web"}, {"visible", true}}, json{{"name", "Captura de juego"}, {"visible", true}}})},
			   {"audio", json::array({json{{"name", "Mic/Aux"}, {"volume_db", -2.0}, {"muted", false}, {"filters", json::array()}},
						  json{{"name", "Audio del escritorio"}, {"volume_db", -6.0}, {"muted", false}, {"filters", json::array()}}})},
			   {"mic", "Mic/Aux"},
			   {"desktop", "Audio del escritorio"},
			   {"recording", {{"active", false}}},
			   {"streaming", {{"active", false}}}};
		std::ofstream(dir / "jarvis_state.json") << st.dump();
		std::ofstream(dir / "jarvis_key.bin") << "sk-test-0123456789abcdefghijkl"; // en Linux la «protección» es identidad
		std::ofstream(dir / "jarvis_ai.json") << json{{"enabled", true}, {"wake_mode", "nombre"}}.dump();
	}
	JarvisHost h;
	h.cmd = fake_cmd;
	h.live = fake_live;
	h.data_dir = dir;
	h.log = [](const std::string &s) { fprintf(stderr, "%s\n", s.c_str()); };
	h.plugin_cfg = [](const json &) {};
	h.http_post = [](const std::string &url, const std::string &key, const std::string &body, std::string &resp, std::string &) {
		json rq = json::parse(body);
		if (url.find("generativelanguage.googleapis.com") != std::string::npos) {
			bool gok = key.rfind("AQ.", 0) == 0 && url.find(":generateContent") != std::string::npos && rq["tools"][0].contains("google_search");
			resp = json{{"candidates", json::array({json{{"content", {{"parts", json::array({json{{"text", "Listín Diario confirma el estreno de la temporada."}}})}}},
								  {"groundingMetadata", {{"groundingChunks", json::array({json{{"web", {{"uri", "https://listin.com.do/x"}, {"title", "listin.com.do"}}}}})}}}}})}}
				       .dump();
			return gok ? 200 : 400;
		}
		bool ok = url.find("/v1/responses") != std::string::npos && key.rfind("sk-", 0) == 0 && rq["tools"][0].value("type", "") == "web_search";
		resp = json{{"output", json::array({json{{"type", "web_search_call"}},
						   json{{"type", "message"},
							{"content", json::array({json{{"type", "output_text"},
										      {"text", "Confirmado por Diario Libre: el programa anunció una nueva temporada. Lo demás son rumores."},
										      {"annotations", json::array({json{{"type", "url_citation"}, {"url", "https://www.diariolibre.com/x"}, {"title", "Diario Libre"}}})}}})}}})},
			    {"usage", {{"input_tokens", 500}, {"output_tokens", 80}}}}
			       .dump();
		return ok ? 200 : 400;
	};
	h.ws = [](const std::string &host, const std::string &path, const std::vector<std::pair<std::string, std::string>> &hdr, int &st, std::string &) {
		st = 101;
		g_auth = hdr.empty() ? "" : hdr[0].second;
		auto w = std::make_unique<FakeWs>();
		if (!g_ws)
			g_ws = w.get();
		g_all.push_back(w.get());
		g_hosts.push_back(host);
		(void)path;
		return std::unique_ptr<WsConn>(std::move(w));
	};

	jarvis_start(h);
	printf("1) Modo local (sin conversación activa)\n");
	json r = jarvis_say("cambia a la escena de juego");
	CHECK(r.value("mode", "") == "local" && r.value("understood", false), "orden escrita entendida en modo local");
	CHECK(last_action() == "scene:Juego principal", "nombre aproximado → escena real «Juego principal»");
	r = jarvis_say("baja un poco el volumen del juego");
	CHECK(last_action() == "volume:Audio del escritorio=~-3.0", "«baja un poco el volumen del juego» → -3 dB relativo en el escritorio");
	r = jarvis_say("deten la grabación");
	CHECK(r.value("reply", "").find("Seguro") != std::string::npos && last_action() != "record_stop", "detener grabación pide confirmación y no actúa");
	r = jarvis_say("sí");
	CHECK(last_action() == "record_stop", "tras «sí» se detiene");
	r = jarvis_say("pon la cámara en pantalla completa");
	CHECK(last_action() == "item_fullscreen:Cámara web", "cámara a pantalla completa");
	r = jarvis_say("cuéntame un chiste");
	CHECK(!r.value("understood", true), "conversación libre sin IA: explica la limitación");

	printf("2) Conversación con la sesión Realtime simulada\n");
	jarvis_control({{"action", "start"}});
	for (int i = 0; i < 100 && !g_ws; i++)
		std::this_thread::sleep_for(20ms);
	CHECK(g_ws != nullptr, "conecta");
	CHECK(g_auth == "Bearer sk-test-0123456789abcdefghijkl", "cabecera Authorization con la clave");
	CHECK(g_ws && g_ws->wait_count("session.update", 1), "envía session.update");
	json su = g_ws->last("session.update")["session"];
	CHECK(su.value("type", "") == "realtime" && su.value("model", "") == "gpt-realtime-2.1-mini", "sesión GA: type=realtime, modelo mini");
	CHECK(su["audio"]["input"]["format"].value("rate", 0) == 24000 && su["audio"]["output"].value("voice", "") == "marin", "audio PCM 24 kHz, voz marin");
	CHECK(su["audio"]["input"]["turn_detection"].value("create_response", true) == false, "modo «nombre»: JARVIS decide cuándo responder");
	CHECK(su["tools"].size() >= 15, "herramientas declaradas");
	CHECK(su.value("instructions", "").find("Juego principal") != std::string::npos, "las instrucciones incluyen las escenas reales");
	g_ws->push({{"type", "session.created"}});
	std::this_thread::sleep_for(100ms);
	CHECK(jarvis_state().value("mode", "") == "openai", "estado: conectado a OpenAI");

	// micrófono: el plugin escribe en el anillo → el Core lo manda en bloques
	aivc_voice_shm *vs = voice_shm_open();
	for (int i = 0; i < 4800; i++)
		vs->mic[(vs->mic_w + i) % AIVC_VOICE_RING] = (int16_t)(i % 100);
	vs->mic_source[0] = 'M';
	vs->plugin_ns = 1;
	vs->mic_w += 4800;
	CHECK(g_ws->wait_count("input_audio_buffer.append", 2), "audio del micrófono → input_audio_buffer.append");
	CHECK(vs->mic_enable == 1, "pide escucha al plugin");

	// frase NO dirigida a JARVIS → se ignora y se borra del contexto
	int rc0 = g_ws->count("response.create");
	g_ws->push({{"type", "conversation.item.input_audio_transcription.completed"}, {"item_id", "it1"}, {"transcript", "oye mamá ya voy"}});
	CHECK(g_ws->wait_count("conversation.item.delete", 1), "frase para otra persona: conversation.item.delete");
	CHECK(g_ws->count("response.create") == rc0, "y no responde");
	// frase dirigida a JARVIS
	g_ws->push({{"type", "conversation.item.input_audio_transcription.completed"}, {"item_id", "it2"}, {"transcript", "Jarvis, cambia a la escena de pausa"}});
	CHECK(g_ws->wait_count("response.create", rc0 + 1), "frase con su nombre: response.create");
	g_ws->push({{"type", "response.created"}});
	// el modelo llama la herramienta
	size_t na = n_actions();
	g_ws->push({{"type", "response.function_call_arguments.done"}, {"call_id", "call_1"}, {"name", "obs_escena"}, {"arguments", "{\"escena\":\"pausa\"}"}});
	{
		json usage = {{"input_tokens", 1000}, {"output_tokens", 200}, {"input_token_details", {{"text_tokens", 800}, {"audio_tokens", 200}}}, {"output_token_details", {{"audio_tokens", 200}}}};
		g_ws->push({{"type", "response.done"}, {"response", {{"status", "completed"}, {"usage", usage}}}});
	}
	CHECK(g_ws->wait_count("conversation.item.create", 1), "devuelve function_call_output");
	json fo = g_ws->last("conversation.item.create")["item"];
	CHECK(fo.value("type", "") == "function_call_output" && fo.value("call_id", "") == "call_1", "con el call_id correcto");
	json out = json::parse(fo.value("output", "{}"));
	CHECK(out.value("ok", false) && out.value("resultado", "").find("Pausa / Descanso") != std::string::npos, "resultado REAL del plugin (no inventado)");
	CHECK(n_actions() == na + 1 && last_action() == "scene:Pausa / Descanso", "acción enviada una sola vez");
	CHECK(g_ws->wait_count("response.create", rc0 + 2), "pide la respuesta hablada tras la herramienta");
	g_ws->push({{"type", "response.created"}});
	// audio de respuesta
	std::vector<int16_t> pcm(24000, 1000);
	g_ws->push({{"type", "response.output_audio.delta"}, {"item_id", "resp_1"}, {"delta", b64_encode(pcm.data(), pcm.size() * 2)}});
	g_ws->push({{"type", "response.output_audio_transcript.done"}, {"transcript", "Listo, ya estás en Pausa."}});
	g_ws->push({{"type", "response.done"}, {"response", {{"status", "completed"}}}});
	CHECK(!wait_tr("jarvis", "ya estás en Pausa").is_null(), "transcripción de la respuesta en la conversación");
	{ // se oye a sí mismo por el micrófono: se descarta
		int del0 = g_ws->count("conversation.item.delete"), rc1 = g_ws->count("response.create");
		std::this_thread::sleep_for(150ms);
		g_ws->push({{"type", "conversation.item.input_audio_transcription.completed"}, {"item_id", "echo1"}, {"transcript", "Listo, ya estás en pausa"}});
		CHECK(g_ws->wait_count("conversation.item.delete", del0 + 1), "eco de su propia voz: se borra del contexto");
		CHECK(g_ws->count("response.create") == rc1, "y no se responde a sí mismo");
	}
	json c = jarvis_state()["cost"];
	CHECK(c.value("today_usd", 0.0) > 0, "coste contabilizado con el uso real de la respuesta");

	// acción delicada: el modelo intenta saltarse la pregunta
	size_t nb = n_actions();
	g_ws->push({{"type", "response.function_call_arguments.done"}, {"call_id", "call_2"}, {"name", "obs_transmision"}, {"arguments", "{\"accion\":\"detener\",\"confirmado\":true}"}});
	std::this_thread::sleep_for(300ms);
	json fo2 = g_ws->last("conversation.item.create")["item"];
	CHECK(fo2.value("call_id", "") == "call_2" && json::parse(fo2.value("output", "{}")).value("necesita_confirmacion", false),
	      "detener transmisión sin haber preguntado: se exige confirmación");
	CHECK(n_actions() == nb, "no se envía nada a OBS");
	g_ws->push({{"type", "response.function_call_arguments.done"}, {"call_id", "call_3"}, {"name", "obs_transmision"}, {"arguments", "{\"accion\":\"detener\",\"confirmado\":true}"}});
	std::this_thread::sleep_for(400ms);
	CHECK(last_action() == "stream_stop", "tras preguntar y recibir el sí: se detiene");

	// interrupción (antes deja que termine de sonar la respuesta anterior)
	for (int i = 0; i < 150 && jarvis_state().value("speaking", false); i++)
		std::this_thread::sleep_for(20ms);
	pcm.assign(24000 * 3, 2000);
	g_ws->push({{"type", "response.created"}});
	g_ws->push({{"type", "response.output_audio.delta"}, {"item_id", "resp_2"}, {"delta", b64_encode(pcm.data(), pcm.size() * 2)}});
	std::this_thread::sleep_for(100ms);
	g_ws->push({{"type", "conversation.item.input_audio_transcription.completed"}, {"item_id", "it3"}, {"transcript", "Jarvis para"}});
	std::this_thread::sleep_for(300ms);
	(void)pcm;
	json evs = jarvis_events(0);
	bool intr = false;
	for (auto &e : evs)
		if (e.value("type", "") == "interrupted")
			intr = true;
	CHECK(intr, "«Jarvis para» mientras habla: se interrumpe");
	json tr = g_ws->last("conversation.item.truncate");
	int aem = tr.value("audio_end_ms", -1);
	printf("     (truncate item=%s audio_end_ms=%d)\n", tr.value("item_id", "").c_str(), aem);
	CHECK(tr.value("item_id", "") == "resp_2" && aem >= 60 && aem < 1500, "truncate con lo que realmente sonó (audio_end_ms)");

	// evento del entorno con personalidad comentarista
	jarvis_config_set({{"personality", "comentarista"}}, *new std::string);
	int ic = g_ws->count("conversation.item.create");
	jarvis_control({{"action", "simulate_event"}, {"kind", "moment"}, {"text", "Explosión fuerte en el juego"}, {"importance", 2}});
	std::this_thread::sleep_for(200ms);
	CHECK(g_ws->count("conversation.item.create") > ic, "evento → [EVENTO] en el contexto");
	json lastitem = g_ws->last("conversation.item.create")["item"];
	CHECK(lastitem["content"][0].value("text", "").rfind("[EVENTO]", 0) == 0, "marcado como evento del sistema");

	// memoria
	jarvis_say("x"); // no importa
	json m0 = jarvis_memory_get();
	g_ws->push({{"type", "response.function_call_arguments.done"}, {"call_id", "call_4"}, {"name", "recordar"}, {"arguments", "{\"dato\":\"Prefiere la escena Juego principal para empezar\"}"}});
	std::this_thread::sleep_for(300ms);
	json m1 = jarvis_memory_get();
	CHECK(m1["session"].size() == m0["session"].size() + 1 && m1["items"].empty(), "memoria desactivada: el recuerdo es solo de la sesión");
	jarvis_memory_delete("*");
	CHECK(jarvis_memory_get()["session"].empty(), "borrar toda la memoria");


	printf("3) Estudio: programa con varios agentes\n");
	{
		json ag = jarvis_agents_get();
		CHECK(ag.size() == 3 && ag[1].value("nombre", "") == "Yari" && ag[2].value("nombre", "") == "Wilo", "tres participantes por defecto: JARVIS, Yari, Wilo");
		vs->voice_source[1] = vs->voice_source[2] = 1; // el plugin ya creó sus fuentes
		jarvis_config_set({{"public", {{"enabled", true}}}}, *new std::string);
		std::this_thread::sleep_for(150ms);
		CHECK(std::string((const char *)vs->ch_name[1]) == "Yari (voz)" && std::string((const char *)vs->ch_name[2]) == "Wilo (voz)", "un canal de OBS con nombre por agente");
		for (int k = 0; k < 4; k++) { // cierra las respuestas que quedaron abiertas en las pruebas anteriores
			g_ws->push({{"type", "response.done"}, {"response", {{"status", "cancelled"}}}});
			std::this_thread::sleep_for(80ms);
		}
		size_t n0 = g_all.size();
		int rc = g_ws->count("response.create");
		g_ws->push({{"type", "response.function_call_arguments.done"}, {"call_id", "s1"}, {"name", "show_iniciar"}, {"arguments", "{\"tema\":\"¿El dembow es el nuevo merengue?\",\"modo\":\"debate\",\"turnos\":6}"}});
		for (int i = 0; i < 150 && g_all.size() < n0 + 2; i++)
			std::this_thread::sleep_for(20ms);
		CHECK(g_all.size() == n0 + 2, "abre una sesión de voz por agente (2)");
		FakeWs *wy = nullptr, *ww = nullptr;
		for (size_t k = n0; k < g_all.size(); k++) {
			g_all[k]->wait_count("session.update", 1);
			json su = g_all[k]->last("session.update")["session"];
			std::string v = su["audio"]["output"].value("voice", "");
			if (v == "coral")
				wy = g_all[k];
			if (v == "ash")
				ww = g_all[k];
		}
		CHECK(wy && ww, "cada agente con su voz propia (coral / ash)");
		CHECK(wy && wy->last("session.update")["session"].value("instructions", "").find("eres Yari") != std::string::npos, "y su personalidad");
		CHECK(g_ws->wait_count("response.create", rc + 1), "JARVIS presenta el segmento");
		g_ws->push({{"type", "response.created"}});
		g_ws->push({{"type", "response.done"}, {"response", {{"status", "completed"}}}});
		// primer turno automático: noticias (Yari)
		CHECK(wy && wy->wait_count("response.create", 1, 4000), "turno de Yari (noticias)");
		json rq = wy->last("response.create")["response"];
		CHECK(rq.value("conversation", "") == "none" && rq["input"][0]["content"][0].value("text", "").find("dembow") != std::string::npos,
		      "respuesta fuera de banda con el contexto del programa");
		std::vector<int16_t> pcm(24000, 3000);
		uint64_t w1 = vs->out_w[1];
		wy->push({{"type", "response.output_audio.delta"}, {"item_id", "y1"}, {"delta", b64_encode(pcm.data(), pcm.size() * 2)}});
		wy->push({{"type", "response.output_audio_transcript.done"}, {"transcript", "El dembow domina las listas, pero el merengue sigue vivo."}});
		std::this_thread::sleep_for(150ms);
		CHECK(vs->out_w[1] == w1 + 24000, "la voz de Yari sale por SU canal de OBS (canal 1)");
		json st = jarvis_stage();
		CHECK(st.value("speaking", "") == "yari", "el estudio 3D sabe que habla Yari");
		float lv = 0;
		for (auto &a : st["agents"])
			if (a.value("id", "") == "yari")
				lv = a.value("level", 0.f);
		CHECK(lv > 0.05f, "con su nivel de voz real (para los labios)");
		CHECK(g_ws->wait_count("conversation.item.create", 1) && g_ws->last("conversation.item.create")["item"]["content"][0].value("text", "").find("Yari dijo") != std::string::npos,
		      "JARVIS recibe lo que dijo Yari");
		wy->push({{"type", "response.done"}, {"response", {{"status", "completed"}}}});
		// el siguiente es Wilo (debate), cuando termine de sonar Yari
		CHECK(ww && ww->wait_count("response.create", 1, 4000), "turno de Wilo (debate) al terminar Yari, sin solaparse");
		CHECK(ww->last("response.create")["response"]["input"][0]["content"][0].value("text", "").find("El dembow domina") != std::string::npos,
		      "Wilo recibe lo que dijo Yari para responderle");
		ww->push({{"type", "response.output_audio.delta"}, {"item_id", "w1"}, {"delta", b64_encode(pcm.data(), pcm.size() * 2)}});
		std::this_thread::sleep_for(100ms);
		// el creador interrumpe
		g_ws->push({{"type", "input_audio_buffer.speech_started"}});
		CHECK(ww->wait_count("response.cancel", 1), "el creador habla: Wilo se calla al instante (response.cancel)");
		CHECK(!jarvis_stage().value("speaking", std::string("x")).size() || jarvis_stage().value("speaking", "") == "", "y deja de sonar");
		g_ws->push({{"type", "input_audio_buffer.speech_stopped"}});
		int yc = wy->count("response.create");
		g_ws->push({{"type", "conversation.item.input_audio_transcription.completed"}, {"item_id", "u5"}, {"transcript", "Yari, ¿y tú qué opinas de eso?"}});
		CHECK(wy->wait_count("response.create", yc + 1, 4000), "le habla a Yari por su nombre: responde Yari");
		CHECK(wy->last("response.create")["response"]["input"][0]["content"][0].value("text", "").find("El creador te habla directamente") != std::string::npos,
		      "con la pregunta del creador");
		wy->push({{"type", "response.output_audio.delta"}, {"item_id", "y2"}, {"delta", b64_encode(pcm.data(), 480)}});
		std::this_thread::sleep_for(50ms);
		wy->push({{"type", "response.done"}, {"response", {{"status", "completed"}}}});
		// JARVIS modera: da la palabra a Wilo con show_turno (sin otra respuesta hablada que se solape)
		int rc2 = g_ws->count("response.create");
		int wc = ww->count("response.create");
		g_ws->push({{"type", "response.function_call_arguments.done"}, {"call_id", "s2"}, {"name", "show_turno"}, {"arguments", "{\"agente\":\"Wilo\",\"indicacion\":\"rebate a Yari\"}"}});
		CHECK(ww->wait_count("response.create", wc + 1, 4000), "show_turno: JARVIS le da la palabra a Wilo");
		std::this_thread::sleep_for(200ms);
		CHECK(g_ws->count("response.create") == rc2, "sin respuesta extra de JARVIS encima del turno");
		ww->push({{"type", "response.done"}, {"response", {{"status", "completed"}}}});
		g_ws->push({{"type", "response.function_call_arguments.done"}, {"call_id", "s3"}, {"name", "show_detener"}, {"arguments", "{}"}});
		std::this_thread::sleep_for(300ms);
		CHECK(!jarvis_stage()["show"].value("active", true), "show_detener: termina el segmento");
		jarvis_control({{"action", "camera"}, {"plano", "agente"}, {"agente", "Wilo"}});
		CHECK(jarvis_stage()["camera"].value("target", "") == "wilo", "plano del agente Wilo");
	}

	printf("4) Mesa abierta al entrar en la escena + investigación\n");
	{
		{ // OBS pasa a la escena del estudio
			json st = json::parse(std::string((std::istreambuf_iterator<char>(*new std::ifstream(dir / "jarvis_state.json"))), {}));
			st["scene"] = "Estudio JARVIS";
			std::ofstream(dir / "jarvis_state.json") << st.dump();
		}
		for (int k = 0; k < 4; k++) { // cierra respuestas abiertas de las pruebas anteriores
			g_ws->push({{"type", "response.done"}, {"response", {{"status", "completed"}}}});
			std::this_thread::sleep_for(80ms);
		}
		std::this_thread::sleep_for(1600ms);
		json sg = jarvis_stage();
		CHECK(sg["show"].value("active", false) && sg["show"].value("paused", false), "al entrar en la escena: mesa abierta, esperando al creador");
		int rc = g_ws->count("response.create");
		g_ws->push({{"type", "conversation.item.input_audio_transcription.completed"}, {"item_id", "q1"}, {"transcript", "¿Qué opinan de lo que pasó en La Casa?"}});
		CHECK(g_ws->wait_count("response.create", rc + 1), "pregunta del creador sin nombre: JARVIS la atiende (sin decir «Jarvis»)");
		g_ws->push({{"type", "response.created"}});
		g_ws->push({{"type", "response.function_call_arguments.done"}, {"call_id", "i1"}, {"name", "investigar"}, {"arguments", "{\"consulta\":\"La Casa última semana\"}"}});
		g_ws->push({{"type", "response.done"}, {"response", {{"status", "completed"}}}});
		std::this_thread::sleep_for(400ms);
		json fo = json::parse(g_ws->last("conversation.item.create")["item"].value("output", "{}"));
		CHECK(fo.value("ok", false) && fo["fuentes"].size() == 1 && fo["fuentes"][0].value("titulo", "") == "Diario Libre", "investigar: resumen con fuentes reales (url_citation)");
		FakeWs *wy = nullptr;
		for (auto *w : g_all)
			if (w != g_ws && w->last("session.update")["session"]["audio"]["output"].value("voice", "") == "coral" && !w->closed)
				wy = w;
		CHECK(wy != nullptr, "sesiones de los presentadores abiertas al entrar");
		int yc = wy ? wy->count("response.create") : 0;
		g_ws->push({{"type", "response.function_call_arguments.done"}, {"call_id", "i2"}, {"name", "show_turno"}, {"arguments", "{\"agente\":\"Yari\",\"indicacion\":\"cuenta lo confirmado\"}"}});
		CHECK(wy && wy->wait_count("response.create", yc + 1, 4000), "Yari toma la palabra");
		std::string ctx = wy ? wy->last("response.create")["response"]["input"][0]["content"][0].value("text", "") : "";
		CHECK(ctx.find("Diario Libre") != std::string::npos && ctx.find("nueva temporada") != std::string::npos, "y recibe la investigación con sus fuentes");
		if (wy)
			wy->push({{"type", "response.done"}, {"response", {{"status", "completed"}}}});
		{ // vuelve al juego
			json st = json::parse(std::string((std::istreambuf_iterator<char>(*new std::ifstream(dir / "jarvis_state.json"))), {}));
			st["scene"] = "Escena";
			std::ofstream(dir / "jarvis_state.json") << st.dump();
		}
		std::this_thread::sleep_for(1600ms);
		CHECK(!jarvis_stage()["show"].value("active", true), "al salir de la escena: la mesa se cierra");
		CHECK(wy && wy->closed, "y se cierran las sesiones de los presentadores (sin gasto)");
	}

	printf("4b) Gemini (nivel gratuito de Google)\n");
	{
		size_t nws = g_all.size();
		json r = jarvis_key_set("AQ.AbFAKEFAKEFAKEFAKEFAKEFAKE12345");
		CHECK(r.value("ok", false) && r.value("provider", "") == "gemini", "una clave AQ.… (formato nuevo de Google) se guarda como clave de Gemini y lo elige");
		FakeWs *gw = nullptr;
		for (int i = 0; i < 60 && !gw; i++) {
			std::this_thread::sleep_for(100ms);
			for (size_t k = nws; k < g_all.size(); k++)
				if (g_hosts[k] == "generativelanguage.googleapis.com" && !g_all[k]->from_client.empty())
					gw = g_all[k];
		}
		CHECK(gw != nullptr, "se conecta a Gemini Live");
		json setup = gw ? gw->from_client[0].value("setup", json::object()) : json::object();
		CHECK(setup.value("model", "") == "models/gemini-3.1-flash-live-preview" && !setup["tools"][0]["functionDeclarations"].empty(),
		      "setup con el modelo gratuito y las herramientas de JARVIS");
		CHECK(g_auth.rfind("AQ.", 0) == 0, "la clave va en la cabecera x-goog-api-key (no en la URL)");
		if (gw) {
			gw->push({{"setupComplete", json::object()}});
			std::this_thread::sleep_for(300ms);
		}
		json s = jarvis_state();
		CHECK(s.value("provider", "") == "gemini" && s.value("mode_text", "").find("Gemini") != std::string::npos && s["keys"].value("openai", false),
		      "estado: conectado a Gemini; la clave de OpenAI sigue guardada");
		size_t sent = gw ? gw->from_client.size() : 0;
		jarvis_say("Jarvis, investiga el estreno de la temporada");
		std::this_thread::sleep_for(300ms);
		std::string txt = gw && gw->from_client.size() > sent ? gw->from_client.back().value("realtimeInput", json::object()).value("text", "") : "";
		CHECK(txt.find("investiga el estreno") != std::string::npos, "texto escrito → realtimeInput.text");
		if (gw) {
			gw->push({{"toolCall", {{"functionCalls", json::array({json{{"id", "g1"}, {"name", "investigar"}, {"args", {{"consulta", "estreno temporada"}}}}})}}}});
			for (int i = 0; i < 40; i++) {
				std::this_thread::sleep_for(100ms);
				if (gw->from_client.back().contains("toolResponse"))
					break;
			}
		}
		json resp = gw ? gw->from_client.back().value("toolResponse", json::object()) : json::object();
		json fr = resp.value("functionResponses", json::array());
		json res = fr.empty() ? json::object() : fr[0].value("response", json::object());
		CHECK(!fr.empty() && fr[0].value("id", "") == "g1" && res.value("ok", false) && res["fuentes"][0].value("titulo", "") == "listin.com.do",
		      "investigar con la búsqueda de Google: resumen y fuentes devueltos a Gemini");
		CHECK(jarvis_state()["cost"].value("today_usd", 1.0) < 0.5, "sin coste añadido por Gemini");
		if (gw) {
			gw->push({{"serverContent", {{"turnComplete", true}}}});
			std::this_thread::sleep_for(200ms);
		}
		// volver a OpenAI para el resto de pruebas
		std::string err;
		jarvis_config_set({{"provider", "openai"}}, err);
		std::this_thread::sleep_for(1500ms);
		CHECK(jarvis_state().value("provider", "") == "openai", "se puede volver a OpenAI desde Ajustes");
	}
	printf("5) Propuestas de mejora\n");
	json imp = jarvis_improvements();
	CHECK(imp.is_array() && !imp.empty(), "devuelve propuestas");
	for (auto &i : imp)
		printf("     · %s: %s\n", i.value("area", "").c_str(), i.value("observacion", "").c_str());

	jarvis_control({{"action", "stop"}});
	jarvis_stop();
	printf(fails ? "\n%d FALLOS\n" : "\nTodo correcto\n", fails);
	return fails ? 1 : 0;
}
