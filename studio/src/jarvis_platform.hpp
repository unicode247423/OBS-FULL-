/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — JARVIS AI: capa de plataforma (Windows nativo, sin dependencias externas).
// En Linux hay sustitutos mínimos para compilar y probar la lógica del Core.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "../../shared/protocol/aivc_voice.h"

// --- WebSocket seguro (WinHTTP) --------------------------------------------
struct WsConn {
	virtual ~WsConn() {}
	virtual bool send_text(const std::string &s) = 0;
	// bloquea hasta recibir un mensaje completo de texto; false = conexión cerrada o error
	virtual bool recv(std::string &msg, std::string &err) = 0;
	virtual void close() = 0;
};
std::unique_ptr<WsConn> ws_connect(const std::string &host, const std::string &path,
				   const std::vector<std::pair<std::string, std::string>> &headers, int &http_status,
				   std::string &err);

// --- canal privado: reproducción por un dispositivo de Windows (auriculares) ---
// PCM 16 bits mono 24 kHz. Mide lo que realmente ya sonó (para cortar con precisión al interrumpir).
struct AudioOut {
	AudioOut();
	~AudioOut();
	bool open(const std::string &device_name, std::string &err); // "" = dispositivo predeterminado
	void close();
	void push(const int16_t *s, size_t n);
	void flush();               // descarta lo pendiente al instante
	uint64_t played_samples();  // muestras que ya sonaron desde open()
	uint64_t queued_samples();  // muestras entregadas a Windows
	bool busy();
	void set_volume(float v);   // 0..1 (ganancia propia; no toca el volumen de Windows)
	std::string device() const;
	bool is_open() const;
	struct Impl;
	Impl *p;
};
std::vector<std::string> audio_out_devices();

// --- memoria compartida con el plugin (voz pública, micrófono, fotograma) ---
aivc_voice_shm *voice_shm_open();

// --- voz local de Windows (SAPI): funciona sin Internet -----------------------
struct LocalVoice {
	std::string id, name, lang; // lang: "es", "en"…
};
std::vector<LocalVoice> local_tts_voices();
// texto → PCM 24 kHz mono 16 bits. voice_id "" = la primera voz en español (o la predeterminada)
bool local_tts(const std::string &text, const std::string &voice_id, int rate, std::vector<int16_t> &out,
	       std::string &err);

// --- imagen: RGBA → JPEG con el codificador de Windows (WIC) -----------------
bool jpeg_encode_rgba(const uint8_t *rgba, int w, int h, int quality, std::string &out, std::string &err);

std::string b64_encode(const void *data, size_t n);
std::string b64_decode(const std::string &s);
