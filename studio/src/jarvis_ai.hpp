/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — JARVIS AI Core: el agente que escucha, habla, ve, recuerda y maneja OBS.
// Vive en el Panel del Creador (fuera de OBS). Habla con el plugin por la orden JARVIS_ACTION (resultado real
// en el registro del coordinador) y por la memoria compartida de voz (aivc_voice.h).
#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

#include "../../engine/src/json.hpp"
#include "jarvis_platform.hpp"

using json = nlohmann::json;

struct JarvisHost {
	std::function<bool(const json &, std::string &)> cmd; // orden al plugin (studio_cmd)
	std::function<json(uint32_t)> live;                    // estado en vivo del plugin (studio_live)
	std::function<void(const json &)> plugin_cfg;          // fusiona claves en la configuración del plugin y la recarga
	std::filesystem::path data_dir;                        // %LOCALAPPDATA%\AIViralClips
	std::function<json(const json &)> library;             // biblioteca de clips: listar, papelera, restaurar, vaciar
	std::function<void(const std::string &)> log;
	// puntos de prueba (si están vacíos se usa la implementación real)
	std::function<std::unique_ptr<WsConn>(const std::string &, const std::string &,
					      const std::vector<std::pair<std::string, std::string>> &, int &, std::string &)>
		ws;
	std::function<int(const std::string &key, std::string &err)> key_check; // GET /v1/models → estado HTTP
	std::function<int(const std::string &url, const std::string &key, const std::string &body, std::string &resp, std::string &err)> http_post; // pruebas
};

void jarvis_start(const JarvisHost &h);
void jarvis_stop();

json jarvis_state();                      // estado compacto para el panel y el Visual Core (se consulta a menudo)
json jarvis_events(uint64_t since);       // bus de eventos (audio_input_activity, tool_execution_started…)
json jarvis_transcript(uint64_t since);
json jarvis_config_get();
json jarvis_config_set(const json &part, std::string &err);
json jarvis_personality_get();
bool jarvis_personality_set(const json &p, std::string &err);
json jarvis_key_set(const std::string &key, const std::string &provider_hint = "");   // se guarda cifrado con DPAPI; nunca se devuelve
json jarvis_key_clear();
json jarvis_key_test();
json jarvis_say(const std::string &text);      // texto escrito desde el panel
json jarvis_control(const json &c);            // conversación, interrumpir, pulsar para hablar, probar voz…
json jarvis_memory_get();
json jarvis_memory_delete(const std::string &id); // "*" = todo
json jarvis_improvements();
json jarvis_devices();
std::string jarvis_last_snapshot();
json jarvis_stage();                                   // estado del estudio 3D (agentes, quién habla y su nivel real, cámara, pantalla)
json jarvis_agents_get();
json jarvis_agents_set(const json &list, std::string &err); // último fotograma de «mirar pantalla» (JPEG) para comprobarlo en el panel
