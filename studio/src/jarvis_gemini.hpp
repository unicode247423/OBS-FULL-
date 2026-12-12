/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// Adaptador Gemini Live (nivel gratuito de Google) para el núcleo de JARVIS.
// El núcleo habla el protocolo de eventos de OpenAI Realtime; este adaptador lo traduce al protocolo
// BidiGenerateContent de Gemini Live sobre el mismo WebSocket, en las dos direcciones. Así el resto del
// núcleo (estudio, turnos, herramientas de OBS, voz por canales) no cambia.
#pragma once
#include "jarvis_platform.hpp"
#include <memory>
#include <string>

struct GeminiOpts {
	std::string model = "gemini-3.1-flash-live-preview";
	bool listen = true; // sesión principal (escucha el micrófono); los presentadores solo reciben texto
	bool search = false; // búsqueda de Google integrada (presentadores, que no tienen otras herramientas)
};

// envuelve una conexión WebSocket ya abierta con generativelanguage.googleapis.com
std::unique_ptr<WsConn> gemini_bridge(std::unique_ptr<WsConn> raw, const GeminiOpts &o);

// voz de Gemini para un nombre de voz de OpenAI (o la misma si ya es de Gemini)
std::string gemini_voice_for(const std::string &voice);

constexpr const char *GEMINI_HOST = "generativelanguage.googleapis.com";
constexpr const char *GEMINI_WS_PATH = "/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent";
