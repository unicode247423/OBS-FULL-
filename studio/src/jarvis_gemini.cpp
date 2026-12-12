/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// Adaptador Gemini Live ↔ eventos de OpenAI Realtime (ver jarvis_gemini.hpp).
//
// Diferencias que resuelve:
//  - Gemini se configura con un único mensaje «setup» al conectar: se construye con el primer session.update.
//  - Gemini responde solo a todo lo que oye (detección de voz automática). El núcleo, en modo «nombre», decide si
//    JARVIS debe contestar al ver la transcripción. Por eso el adaptador retiene el comienzo de cada respuesta no
//    pedida, entrega primero la transcripción del creador y solo deja pasar la respuesta si el núcleo la pidió
//    (response.create). Si no, la descarta (y contesta él mismo a una llamada a herramienta no autorizada).
//  - Gemini 3.1 Live no admite instrucciones por respuesta ni texto de contexto silencioso: el texto va por
//    realtimeInput.text y provoca respuesta. El contexto pendiente y las indicaciones se envían juntos al pedir turno.
//  - Las salidas de herramientas van en toolResponse; el modelo continúa solo.
#include "jarvis_gemini.hpp"
#include "../../engine/src/json.hpp"
#include <deque>
#include <map>
#include <mutex>
#include <vector>

using json = nlohmann::json;

std::string gemini_voice_for(const std::string &v)
{
	static const std::map<std::string, std::string> M = {
		{"cedar", "Charon"}, {"marin", "Kore"},	 {"ash", "Puck"},    {"coral", "Aoede"},   {"alloy", "Zephyr"},
		{"echo", "Fenrir"},  {"sage", "Leda"},	 {"shimmer", "Aoede"}, {"verse", "Orus"}, {"ballad", "Iapetus"},
	};
	auto it = M.find(v);
	if (it != M.end())
		return it->second;
	if (!v.empty() && isupper((unsigned char)v[0]))
		return v; // ya es una voz de Gemini (Charon, Kore, Puck…)
	return "Charon";
}

static void strip_schema(json &j)
{
	// Gemini acepta un subconjunto de JSON Schema
	if (j.is_object()) {
		j.erase("additionalProperties");
		j.erase("$schema");
		for (auto &it : j.items())
			strip_schema(it.value());
	} else if (j.is_array())
		for (auto &x : j)
			strip_schema(x);
}

namespace {
struct Bridge : WsConn {
	std::unique_ptr<WsConn> raw;
	GeminiOpts o;
	std::mutex mu;
	bool setup_sent = false, auto_resp = false, manual = false, activity = false;
	std::string sys;
	std::deque<json> q; // eventos listos, o {"__raw": mensaje de Gemini pendiente de traducir}
	// turno del modelo
	bool in_turn = false, allowed = false, created = false, done = false, requested = false;
	bool next_allowed = false, deciding = false, awaiting_tool = false, user_spk = false;
	std::string user_text, out_text, item;
	int n = 0;
	std::vector<json> held;
	double held_s = 0;
	bool held_after_text = false;
	json usage = json::object();
	std::map<std::string, std::string> call_names;
	std::string pending_ctx, last_user;
	int raw_pending = 0;
	int tools_pending = 0;
	bool flush_after_turn = false, user_item = false; // texto pedido mientras el modelo hablaba: se envía al terminar el turno // llamadas autorizadas cuya salida aún no envió el núcleo // mensajes retenidos aún en la cola: lo nuevo espera detrás de ellos

	Bridge(std::unique_ptr<WsConn> r, const GeminiOpts &op) : raw(std::move(r)), o(op) {}

	bool raw_send(const json &j) { return raw->send_text(j.dump()); }

	// ------------------------------------------------------------ núcleo → Gemini
	bool send_text(const std::string &s) override
	{
		json j;
		try {
			j = json::parse(s);
		} catch (...) {
			return false;
		}
		std::lock_guard<std::mutex> lk(mu);
		std::string t = j.value("type", "");
		if (t == "session.update") {
			json ses = j.value("session", json::object());
			json in = ses.value("audio", json::object()).value("input", json::object());
			if (in.contains("turn_detection")) {
				json td = in["turn_detection"];
				manual = o.listen && td.is_null();
				auto_resp = td.is_object() && td.value("create_response", false);
			}
			std::string ins = ses.value("instructions", "");
			if (!setup_sent) {
				sys = ins;
				std::string voice = gemini_voice_for(ses.value("audio", json::object()).value("output", json::object()).value("voice", "cedar"));
				json setup = {{"model", "models/" + o.model},
					      {"generationConfig", {{"responseModalities", json::array({"AUDIO"})},
								    {"speechConfig", {{"voiceConfig", {{"prebuiltVoiceConfig", {{"voiceName", voice}}}}}}}}},
					      {"systemInstruction", {{"parts", json::array({json{{"text", sys}}})}}},
					      {"outputAudioTranscription", json::object()},
					      {"contextWindowCompression", {{"slidingWindow", json::object()}}}};
				if (o.listen) {
					setup["inputAudioTranscription"] = json::object();
					setup["realtimeInputConfig"] = {{"automaticActivityDetection", {{"disabled", manual}}}};
				}
				json decl = json::array();
				for (auto &tl : ses.value("tools", json::array()))
					if (tl.value("type", "") == "function") {
						json p = tl.value("parameters", json::object());
						strip_schema(p);
						json d = {{"name", tl.value("name", "")}, {"description", tl.value("description", "")}};
						if (!p.value("properties", json::object()).empty())
							d["parameters"] = p;
						decl.push_back(d);
					}
				if (!decl.empty())
					setup["tools"] = json::array({json{{"functionDeclarations", decl}}});
				else if (o.search)
					setup["tools"] = json::array({json{{"googleSearch", json::object()}}});
				setup_sent = true;
				return raw_send({{"setup", setup}});
			}
			if (!ins.empty() && ins != sys) {
				// Gemini no cambia las instrucciones a mitad de sesión: van como contexto en el próximo turno
				pending_ctx += "[Instrucciones actualizadas del sistema; sustituyen a las anteriores]\n" + ins + "\n";
				sys = ins;
			}
			return true;
		}
		if (t == "input_audio_buffer.append") {
			if (!o.listen)
				return true;
			if (manual && !activity) {
				activity = true;
				raw_send({{"realtimeInput", {{"activityStart", json::object()}}}});
			}
			return raw_send({{"realtimeInput", {{"audio", {{"mimeType", "audio/pcm;rate=24000"}, {"data", j.value("audio", "")}}}}}});
		}
		if (t == "input_audio_buffer.commit") {
			if (manual && activity) {
				activity = false;
				return raw_send({{"realtimeInput", {{"activityEnd", json::object()}}}});
			}
			return true;
		}
		if (t == "conversation.item.create") {
			json it = j.value("item", json::object());
			if (it.value("type", "") == "function_call_output") {
				std::string id = it.value("call_id", "");
				json out;
				try {
					out = json::parse(it.value("output", "{}"));
				} catch (...) {
					out = it.value("output", "");
				}
				if (!out.is_object())
					out = json{{"resultado", out}};
				awaiting_tool = true;
				if (tools_pending > 0)
					tools_pending--;
				return raw_send({{"toolResponse", {{"functionResponses", json::array({json{{"id", id}, {"name", call_names[id]}, {"response", out}}})}}}});
			}
			for (auto &c : it.value("content", json::array()))
				if (c.contains("text")) {
					std::string tx = c.value("text", "");
					pending_ctx += tx + "\n";
					if (tx.rfind("[EVENTO]", 0) != 0)
						user_item = true; // mensaje escrito por el creador: merece su propio turno
				}
			return true;
		}
		if (t == "response.create") {
			json r = j.value("response", json::object());
			requested = true;
			std::string text = pending_ctx, ins = r.value("instructions", "");
			if (!sys.empty() && ins.rfind(sys, 0) == 0)
				ins = ins.substr(sys.size()); // las instrucciones de sistema ya las tiene la sesión
			while (!ins.empty() && (ins[0] == '\n' || ins[0] == ' '))
				ins.erase(0, 1);
			if (!ins.empty())
				text = "[Indicación de producción: síguela y no la leas en voz alta]\n" + ins + "\n\n" + text;
			for (auto &m : r.value("input", json::array()))
				for (auto &c : m.value("content", json::array()))
					text += c.value("text", "") + "\n";
			if (in_turn || deciding) {
				allowed = true; // el modelo ya está respondiendo a lo que oyó: el núcleo autoriza esa respuesta
				last_user.clear();
				if (done) {
					created = done = false;
					out_text.clear();
				}
				if (!user_item && !r.contains("input") && ins.empty())
					; // solo contexto: viaja con el próximo turno
				else if (text.find_first_not_of(" \n") != std::string::npos) {
					pending_ctx = text;
					flush_after_turn = true;
				}
				return true;
			}
			if (awaiting_tool) { // tras la salida de una herramienta Gemini continúa solo
				next_allowed = true;
				return true;
			}
			next_allowed = true;
			if (text.find_first_not_of(" \n") == std::string::npos) {
				if (manual || last_user.empty())
					return true; // el modelo responde solo al terminar de oír
				// el modelo ya cerró su turno sin hablar: se le pide que conteste a lo último que oyó
				text = "[El creador te habló a ti: «" + last_user + "». Respóndele.]";
				last_user.clear();
			}
			pending_ctx.clear();
			user_item = false;
			return raw_send({{"realtimeInput", {{"text", text}}}});
		}
		if (t == "response.cancel") {
			if (in_turn && allowed) {
				allowed = false;
				if (created && !done)
					finish_events("cancelled");
			} else
				next_allowed = false;
			requested = false;
			return true;
		}
		return true; // truncate, delete, clear: sin equivalente (Gemini corta solo al oír al creador)
	}

	// ------------------------------------------------------------ Gemini → núcleo
	void push(json e) { q.push_back(std::move(e)); }
	void ensure_created()
	{
		if (!created || done) {
			item = "g" + std::to_string(++n);
			out_text.clear();
			created = true;
			done = false;
			push({{"type", "response.created"}, {"response", {{"id", "gr" + std::to_string(n)}}}});
		}
	}
	void finish_events(const char *status)
	{
		if (!out_text.empty())
			push({{"type", "response.output_audio_transcript.done"}, {"item_id", item}, {"transcript", out_text}});
		push({{"type", "response.done"}, {"response", {{"status", status}, {"usage", usage}}}});
		usage = json::object();
		done = true;
	}
	void start_turn()
	{
		in_turn = true;
		created = done = false;
		out_text.clear();
		allowed = next_allowed || auto_resp || awaiting_tool || !o.listen;
		if (allowed)
			last_user.clear();
		next_allowed = awaiting_tool = false;
	}
	static bool is_output(const json &m)
	{
		if (m.contains("toolCall"))
			return true;
		json sc = m.value("serverContent", json::object());
		return sc.contains("modelTurn") || sc.contains("outputTranscription");
	}
	void user_done_events()
	{
		if (user_spk)
			push({{"type", "input_audio_buffer.speech_stopped"}});
		user_spk = false;
		if (!user_text.empty())
			last_user = user_text;
		if (!user_text.empty())
			push({{"type", "conversation.item.input_audio_transcription.completed"}, {"item_id", "u" + std::to_string(++n)}, {"transcript", user_text}});
		user_text.clear();
	}
	void decide()
	{
		deciding = false;
		bool had_text = !user_text.empty();
		user_done_events();
		// tras entregar la transcripción, el núcleo responde (response.create → allowed) antes de que salgan las retenidas
		(void)had_text;
		for (auto &h : held) {
			push({{"__raw", h}});
			raw_pending++;
		}
		held.clear();
		held_s = 0;
		held_after_text = false;
	}
	void handle(const json &m)
	{
		if (m.contains("setupComplete")) {
			push({{"type", "session.created"}});
			push({{"type", "session.updated"}});
			return;
		}
		if (m.contains("usageMetadata")) {
			json u = m["usageMetadata"];
			usage = {{"input_tokens", u.value("promptTokenCount", 0)}, {"output_tokens", u.value("responseTokenCount", 0)}};
		}
		json sc = m.value("serverContent", json::object());
		if (sc.contains("inputTranscription")) {
			std::string t = sc["inputTranscription"].value("text", "");
			if (!t.empty()) {
				if (!user_spk) {
					user_spk = true;
					push({{"type", "input_audio_buffer.speech_started"}});
				}
				user_text += t;
				push({{"type", "conversation.item.input_audio_transcription.delta"}, {"delta", t}});
			}
		}
		if (sc.value("interrupted", false)) {
			if (!user_spk) {
				user_spk = true;
				push({{"type", "input_audio_buffer.speech_started"}});
			}
			if (in_turn && allowed && created && !done)
				finish_events("cancelled");
			allowed = false;
		}
		bool out = is_output(m), complete = sc.value("turnComplete", false);
		if (!out && !complete)
			return;
		if (raw_pending > 0) { // mantener el orden detrás de lo retenido
			push({{"__raw", m}});
			raw_pending++;
			return;
		}
		if (deciding) {
			held.push_back(m);
			if (out && !user_text.empty())
				held_after_text = true;
			for (auto &p : sc.value("modelTurn", json::object()).value("parts", json::array()))
				if (p.contains("inlineData"))
					held_s += p["inlineData"].value("data", "").size() * 3.0 / 4 / 2 / 24000;
			if (held_after_text || held_s >= 1.2 || complete || m.contains("toolCall"))
				decide();
			return;
		}
		if (out && !in_turn) {
			start_turn();
			if (!allowed && o.listen) { // respuesta no pedida: primero la transcripción, luego la decisión del núcleo
				deciding = true;
				held.push_back(m);
				if (!user_text.empty() && (sc.contains("modelTurn") || m.contains("toolCall")))
					held_after_text = true;
				if (held_after_text || m.contains("toolCall"))
					decide();
				return;
			}
			if (allowed && auto_resp)
				user_done_events();
		}
		translate(m);
	}
	void translate(const json &m)
	{
		json sc = m.value("serverContent", json::object());
		if (!in_turn && is_output(m))
			start_turn();
		if (m.contains("toolCall")) {
			json calls = m["toolCall"].value("functionCalls", json::array());
			if (!allowed) {
				json fr = json::array();
				for (auto &c : calls)
					fr.push_back({{"id", c.value("id", "")}, {"name", c.value("name", "")}, {"response", {{"resultado", "ignorado: el creador no se dirigía a ti"}}}});
				raw_send({{"toolResponse", {{"functionResponses", fr}}}});
				return;
			}
			ensure_created();
			for (auto &c : calls) {
				std::string id = c.value("id", ""), name = c.value("name", "");
				call_names[id] = name;
				push({{"type", "response.function_call_arguments.done"}, {"call_id", id}, {"name", name}, {"arguments", c.value("args", json::object()).dump()}});
			}
			finish_events("completed");
			awaiting_tool = true;
			tools_pending += (int)calls.size();
			return;
		}
		if (awaiting_tool && tools_pending == 0 && (sc.contains("modelTurn") || sc.contains("outputTranscription") || sc.value("turnComplete", false)))
			awaiting_tool = false; // la continuación tras la herramienta ya llegó
		if (allowed) {
			for (auto &p : sc.value("modelTurn", json::object()).value("parts", json::array()))
				if (p.contains("inlineData") && p["inlineData"].value("mimeType", "").find("audio") != std::string::npos) {
					ensure_created();
					push({{"type", "response.output_audio.delta"}, {"item_id", item}, {"delta", p["inlineData"].value("data", "")}});
				}
			if (sc.contains("outputTranscription")) {
				std::string t = sc["outputTranscription"].value("text", "");
				if (!t.empty()) {
					ensure_created();
					out_text += t;
					push({{"type", "response.output_audio_transcript.delta"}, {"item_id", item}, {"delta", t}});
				}
			}
		}
		if (sc.value("turnComplete", false)) {
			if (allowed && created && !done)
				finish_events("completed");
			else if (requested && !done && !awaiting_tool && allowed) { // respuesta vacía: desbloquear al núcleo
				ensure_created();
				finish_events("completed");
			}
			if (user_spk || !user_text.empty())
				user_done_events(); // lo que dijo el creador mientras JARVIS hablaba
			in_turn = false;
			allowed = false;
			if (!awaiting_tool)
				requested = false;
			if (flush_after_turn && !awaiting_tool) {
				flush_after_turn = false;
				user_item = false;
				std::string t = pending_ctx;
				pending_ctx.clear();
				next_allowed = true;
				requested = true;
				raw_send({{"realtimeInput", {{"text", t}}}});
			}
		}
	}

	bool recv(std::string &msg, std::string &err) override
	{
		for (;;) {
			{
				std::lock_guard<std::mutex> lk(mu);
				if (!q.empty()) {
					json e = std::move(q.front());
					q.pop_front();
					if (e.contains("__raw")) {
						raw_pending--;
						std::deque<json> rest;
						rest.swap(q);
						translate(e["__raw"]);
						// lo traducido va delante del resto de la cola
						for (auto &r : rest)
							q.push_back(std::move(r));
						continue;
					}
					msg = e.dump();
					return true;
				}
			}
			std::string m;
			if (!raw->recv(m, err))
				return false;
			json j;
			try {
				j = json::parse(m);
			} catch (...) {
				continue;
			}
			std::lock_guard<std::mutex> lk(mu);
			handle(j);
		}
	}
	void close() override { raw->close(); }
};
} // namespace

std::unique_ptr<WsConn> gemini_bridge(std::unique_ptr<WsConn> raw, const GeminiOpts &o)
{
	return std::unique_ptr<WsConn>(new Bridge(std::move(raw), o));
}
