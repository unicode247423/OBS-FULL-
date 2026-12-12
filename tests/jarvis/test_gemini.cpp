/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// Pruebas del adaptador Gemini Live ↔ eventos de OpenAI Realtime (sin red: servidor de Gemini simulado).
#include "jarvis_gemini.hpp"
#include "../../engine/src/json.hpp"
#include <cstdio>
#include <deque>
#include <functional>
#include <string>
#include <vector>

using json = nlohmann::json;
static int fails = 0, oks = 0;
#define CHECK(c, m)                                                  \
	do {                                                         \
		if (c) {                                             \
			oks++;                                       \
			printf("  ok   %s\n", m);                    \
		} else {                                             \
			fails++;                                     \
			printf("  FALLA %s  (línea %d)\n", m, __LINE__); \
		}                                                    \
	} while (0)

struct FakeRaw : WsConn {
	std::deque<std::string> in;
	std::vector<json> out;
	bool send_text(const std::string &s) override
	{
		out.push_back(json::parse(s));
		return true;
	}
	bool recv(std::string &m, std::string &err) override
	{
		if (in.empty()) {
			err = "vacío";
			return false;
		}
		m = in.front();
		in.pop_front();
		return true;
	}
	void close() override {}
	void feed(const json &j) { in.push_back(j.dump()); }
	json last_out() { return out.empty() ? json() : out.back(); }
};

static std::vector<json> drain(WsConn &b, std::function<void(const json &)> react = nullptr)
{
	std::vector<json> ev;
	std::string m, err;
	while (b.recv(m, err)) {
		json e = json::parse(m);
		ev.push_back(e);
		if (react)
			react(e);
	}
	return ev;
}
static int count(const std::vector<json> &ev, const std::string &t)
{
	int n = 0;
	for (auto &e : ev)
		n += e.value("type", "") == t;
	return n;
}
static json first(const std::vector<json> &ev, const std::string &t)
{
	for (auto &e : ev)
		if (e.value("type", "") == t)
			return e;
	return json();
}
static json audio(const char *b64 = "AAAAAAAAAAAAAAAA")
{
	return {{"serverContent", {{"modelTurn", {{"parts", json::array({json{{"inlineData", {{"mimeType", "audio/pcm;rate=24000"}, {"data", b64}}}}})}}}}}};
}
static json said(const char *t) { return {{"serverContent", {{"inputTranscription", {{"text", t}}}}}}; }
static json out_tr(const char *t) { return {{"serverContent", {{"outputTranscription", {{"text", t}}}}}}; }
static json complete() { return {{"serverContent", {{"turnComplete", true}}}, {"usageMetadata", {{"promptTokenCount", 120}, {"responseTokenCount", 40}}}}; }

int main()
{
	const std::string SYS = "Eres JARVIS, asistente del creador.";
	json tools = json::array({json{{"type", "function"},
				       {"name", "obs_escena"},
				       {"description", "Cambia la escena"},
				       {"parameters", {{"type", "object"}, {"properties", {{"nombre", {{"type", "string"}}}}}, {"required", {"nombre"}}, {"additionalProperties", false}}}},
				  json{{"type", "function"}, {"name", "mirar_pantalla"}, {"description", "Mira"}, {"parameters", {{"type", "object"}, {"properties", json::object()}}}}});
	json td = {{"type", "semantic_vad"}, {"create_response", false}};
	json audio_cfg = {{"input", {{"turn_detection", td}}}, {"output", {{"voice", "cedar"}}}};
	json ses = {{"instructions", SYS}, {"tools", tools}, {"audio", audio_cfg}};
	json su = {{"type", "session.update"}, {"session", ses}};

	printf("1) Configuración inicial (setup)\n");
	auto *raw = new FakeRaw;
	GeminiOpts o;
	auto b = gemini_bridge(std::unique_ptr<WsConn>(raw), o);
	b->send_text(su.dump());
	json st = raw->last_out()["setup"];
	CHECK(st.value("model", "") == "models/gemini-3.1-flash-live-preview", "modelo gratuito de Gemini Live");
	CHECK(st["generationConfig"]["speechConfig"]["voiceConfig"]["prebuiltVoiceConfig"].value("voiceName", "") == "Charon", "voz cedar → Charon");
	CHECK(st["systemInstruction"]["parts"][0].value("text", "") == SYS, "instrucciones de sistema");
	json fd = st["tools"][0]["functionDeclarations"];
	CHECK(fd.size() == 2 && fd[0].value("name", "") == "obs_escena" && !fd[0]["parameters"].contains("additionalProperties") && !fd[1].contains("parameters"),
	      "herramientas convertidas a functionDeclarations (esquema compatible)");
	CHECK(st.contains("inputAudioTranscription") && st.contains("outputAudioTranscription") && st["realtimeInputConfig"]["automaticActivityDetection"].value("disabled", true) == false,
	      "transcripción de entrada y salida, detección de voz automática");
	raw->feed({{"setupComplete", json::object()}});
	auto ev = drain(*b);
	CHECK(count(ev, "session.created") == 1, "setupComplete → session.created");

	printf("2) Audio del micrófono\n");
	b->send_text(json{{"type", "input_audio_buffer.append"}, {"audio", "AQID"}}.dump());
	CHECK(raw->last_out()["realtimeInput"]["audio"].value("mimeType", "") == "audio/pcm;rate=24000" && raw->last_out()["realtimeInput"]["audio"].value("data", "") == "AQID",
	      "realtimeInput.audio a 24 kHz");

	printf("3) Habla sin nombrar a JARVIS: Gemini contesta pero no se oye\n");
	raw->feed(said("oye qué buena "));
	raw->feed(said("la jugada"));
	raw->feed(audio());
	raw->feed(out_tr("¡Sí, buenísima!"));
	raw->feed(audio());
	raw->feed(complete());
	ev = drain(*b); // el núcleo no pide respuesta
	CHECK(count(ev, "input_audio_buffer.speech_started") == 1 && first(ev, "conversation.item.input_audio_transcription.completed").value("transcript", "") == "oye qué buena la jugada",
	      "el núcleo recibe la transcripción completa");
	CHECK(count(ev, "response.output_audio.delta") == 0 && count(ev, "response.done") == 0 && count(ev, "response.created") == 0, "y la respuesta no pedida se descarta");

	printf("4) Le hablan a JARVIS: el núcleo autoriza y la respuesta pasa\n");
	size_t sent0 = raw->out.size();
	raw->feed(said("Jarvis, ¿qué hora es?"));
	raw->feed(audio());
	raw->feed(out_tr("Son las nueve."));
	raw->feed(audio());
	raw->feed(complete());
	ev = drain(*b, [&](const json &e) {
		if (e.value("type", "") == "conversation.item.input_audio_transcription.completed")
			b->send_text(json{{"type", "response.create"}}.dump());
	});
	CHECK(raw->out.size() == sent0, "autorizar no envía nada a Gemini (ya está respondiendo)");
	CHECK(count(ev, "response.created") == 1 && count(ev, "response.output_audio.delta") == 2, "se entregan las dos partes de audio retenidas");
	CHECK(first(ev, "response.output_audio_transcript.done").value("transcript", "") == "Son las nueve." && first(ev, "response.done")["response"].value("status", "") == "completed",
	      "transcripción final y response.done");
	CHECK(first(ev, "response.done")["response"]["usage"].value("output_tokens", 0) == 40, "uso de tokens (gratis)");
	{
		size_t ic = 0, ia = 0;
		for (size_t i = 0; i < ev.size(); i++) {
			if (ev[i].value("type", "") == "conversation.item.input_audio_transcription.completed")
				ic = i;
			if (ev[i].value("type", "") == "response.output_audio.delta" && !ia)
				ia = i;
		}
		CHECK(ic < ia, "orden: primero lo que dijo el creador, después la voz de JARVIS");
	}

	printf("5) Herramienta autorizada\n");
	raw->feed(said("Jarvis, pon la escena juego"));
	raw->feed({{"toolCall", {{"functionCalls", json::array({json{{"id", "fc1"}, {"name", "obs_escena"}, {"args", {{"nombre", "Juego"}}}}})}}}});
	ev = drain(*b, [&](const json &e) {
		if (e.value("type", "") == "conversation.item.input_audio_transcription.completed")
			b->send_text(json{{"type", "response.create"}}.dump());
	});
	json fc = first(ev, "response.function_call_arguments.done");
	CHECK(fc.value("call_id", "") == "fc1" && fc.value("name", "") == "obs_escena" && json::parse(fc.value("arguments", "{}")).value("nombre", "") == "Juego",
	      "toolCall → function_call_arguments.done");
	CHECK(count(ev, "response.done") == 1, "y response.done para que el núcleo ejecute");
	sent0 = raw->out.size();
	b->send_text(json{{"type", "conversation.item.create"}, {"item", {{"type", "function_call_output"}, {"call_id", "fc1"}, {"output", "{\"ok\":true,\"resultado\":\"escena activa\"}"}}}}.dump());
	json tr = raw->last_out()["toolResponse"]["functionResponses"][0];
	CHECK(tr.value("id", "") == "fc1" && tr.value("name", "") == "obs_escena" && tr["response"].value("resultado", "") == "escena activa", "salida → toolResponse con id y nombre");
	b->send_text(json{{"type", "response.create"}}.dump());
	CHECK(raw->out.size() == sent0 + 1, "tras la herramienta, pedir respuesta no envía texto (Gemini sigue solo)");
	raw->feed(audio());
	raw->feed(out_tr("Listo."));
	raw->feed(complete());
	ev = drain(*b);
	CHECK(count(ev, "response.created") == 1 && count(ev, "response.output_audio.delta") == 1 && count(ev, "response.done") == 1, "la continuación se oye");

	printf("6) Herramienta no autorizada (no le hablaban a JARVIS)\n");
	raw->feed(said("cambia la escena a juego"));
	raw->feed({{"toolCall", {{"functionCalls", json::array({json{{"id", "fc2"}, {"name", "obs_escena"}, {"args", {{"nombre", "Juego"}}}}})}}}});
	raw->feed(complete());
	ev = drain(*b);
	CHECK(count(ev, "response.function_call_arguments.done") == 0, "el núcleo no la ejecuta");
	CHECK(raw->last_out()["toolResponse"]["functionResponses"][0].value("id", "") == "fc2", "el adaptador contesta «ignorado» a Gemini");

	printf("7) Texto escrito y contexto\n");
	b->send_text(json{{"type", "conversation.item.create"},
			  {"item", {{"type", "message"}, {"role", "user"}, {"content", json::array({json{{"type", "input_text"}, {"text", "[EVENTO] Yari dijo: hola"}}})}}}}
			     .dump());
	sent0 = raw->out.size();
	b->send_text(json{{"type", "response.create"}, {"response", {{"instructions", SYS + "\n\nESTÁS MODERANDO. Da la palabra a Wilo."}}}}.dump());
	std::string txt = raw->last_out().value("realtimeInput", json::object()).value("text", "");
	CHECK(raw->out.size() == sent0 + 1 && txt.find("Da la palabra a Wilo") != std::string::npos && txt.find("Yari dijo: hola") != std::string::npos &&
		      txt.find(SYS) == std::string::npos,
	      "indicación + contexto en realtimeInput.text, sin repetir las instrucciones de sistema");
	raw->feed(audio());
	raw->feed(complete());
	ev = drain(*b);
	CHECK(count(ev, "response.output_audio.delta") == 1 && count(ev, "response.done") == 1, "la respuesta pedida por texto se oye");

	printf("8) El creador interrumpe\n");
	raw->feed(said("Jarvis cuéntame"));
	raw->feed(audio());
	raw->feed(audio());
	ev = drain(*b, [&](const json &e) {
		if (e.value("type", "") == "conversation.item.input_audio_transcription.completed")
			b->send_text(json{{"type", "response.create"}}.dump());
	});
	raw->feed({{"serverContent", {{"interrupted", true}}}});
	raw->feed(audio());
	raw->feed(complete());
	ev = drain(*b);
	CHECK(first(ev, "response.done")["response"].value("status", "") == "cancelled" && count(ev, "response.output_audio.delta") == 0,
	      "interrupted → response.done cancelado y no sigue sonando");

	printf("9) Presentador (sin micrófono)\n");
	auto *ra = new FakeRaw;
	GeminiOpts oa;
	oa.listen = false;
	oa.search = true;
	auto ag = gemini_bridge(std::unique_ptr<WsConn>(ra), oa);
	std::string persona = "Eres Yari, presentadora.";
	ag->send_text(json{{"type", "session.update"}, {"session", {{"instructions", persona}, {"audio", {{"input", {{"turn_detection", nullptr}}}, {"output", {{"voice", "coral"}}}}}}}}.dump());
	json sa = ra->last_out()["setup"];
	CHECK(sa["generationConfig"]["speechConfig"]["voiceConfig"]["prebuiltVoiceConfig"].value("voiceName", "") == "Aoede" && !sa.contains("inputAudioTranscription") &&
		      !sa.contains("realtimeInputConfig"),
	      "voz coral → Aoede; sin micrófono");
	CHECK(sa["tools"][0].contains("googleSearch"), "el presentador tiene la búsqueda de Google integrada");
	ag->send_text(json{{"type", "response.create"},
			   {"response",
			    {{"conversation", "none"},
			     {"instructions", persona},
			     {"input", json::array({json{{"type", "message"}, {"role", "user"}, {"content", json::array({json{{"type", "input_text"}, {"text", "Programa: mesa abierta. Te toca."}}})}}})}}}}
			      .dump());
	std::string at = ra->last_out().value("realtimeInput", json::object()).value("text", "");
	CHECK(at.find("Te toca.") != std::string::npos && at.find(persona) == std::string::npos, "turno del presentador por texto");
	ra->feed(out_tr("Mira, lo confirmado es "));
	ra->feed(audio());
	ra->feed(out_tr("esto."));
	ra->feed(complete());
	ev = drain(*ag);
	CHECK(count(ev, "response.output_audio.delta") == 1 && first(ev, "response.output_audio_transcript.done").value("transcript", "") == "Mira, lo confirmado es esto." &&
		      count(ev, "response.done") == 1,
	      "su voz y su texto llegan al núcleo");

	printf("10) Modo «pulsar para hablar»\n");
	auto *rp = new FakeRaw;
	auto bp = gemini_bridge(std::unique_ptr<WsConn>(rp), o);
	json sup = su;
	sup["session"]["audio"]["input"]["turn_detection"] = nullptr;
	bp->send_text(sup.dump());
	CHECK(rp->last_out()["setup"]["realtimeInputConfig"]["automaticActivityDetection"].value("disabled", false), "detección automática desactivada");
	bp->send_text(json{{"type", "input_audio_buffer.append"}, {"audio", "AQID"}}.dump());
	CHECK(rp->out[rp->out.size() - 2]["realtimeInput"].contains("activityStart"), "activityStart al empezar a hablar");
	bp->send_text(json{{"type", "input_audio_buffer.commit"}}.dump());
	CHECK(rp->last_out()["realtimeInput"].contains("activityEnd"), "activityEnd al soltar");


	printf("11) Escribe mientras JARVIS habla\n");
	{
		auto *rw = new FakeRaw;
		auto bw = gemini_bridge(std::unique_ptr<WsConn>(rw), o);
		bw->send_text(su.dump());
		bw->send_text(json{{"type", "response.create"}, {"response", {{"instructions", SYS + "\nSaluda."}}}}.dump());
		rw->feed(audio());
		drain(*bw);
		size_t n0 = rw->out.size();
		bw->send_text(json{{"type", "conversation.item.create"}, {"item", {{"type", "message"}, {"role", "user"}, {"content", json::array({json{{"type", "input_text"}, {"text", "Jarvis, investiga X"}}})}}}}.dump());
		bw->send_text(json{{"type", "response.create"}}.dump());
		CHECK(rw->out.size() == n0, "no se envía mientras el modelo habla");
		rw->feed(complete());
		drain(*bw);
		std::string t = rw->last_out().value("realtimeInput", json::object()).value("text", "");
		CHECK(t.find("investiga X") != std::string::npos, "al terminar su turno, el mensaje escrito sale y obtiene respuesta");
		rw->feed(audio());
		rw->feed(complete());
		auto e2 = drain(*bw);
		CHECK(count(e2, "response.output_audio.delta") == 1, "y esa respuesta se oye");
	}
	printf("%s (%d ok, %d fallos)\n", fails ? "HAY FALLOS" : "Todo correcto", oks, fails);
	return fails ? 1 : 0;
}
