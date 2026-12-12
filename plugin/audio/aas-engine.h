// AI Audio Studio — motor de audio de Windows (modo usuario, APIs oficiales Core Audio / WASAPI).
// Copyright (C) 2026 Nathanael Diaz. GPL-2.0 (parte de AI Viral Clips).
//
// Responsabilidad: conocer los dispositivos de Windows y las sesiones de audio de cada aplicación, medir su nivel
// y cambiar SU volumen/silencio (lo mismo que hace el Mezclador de volumen de Windows, por la API pública
// ISimpleAudioVolume). No cambia dispositivos predeterminados ni la configuración global: eso exige APIs no
// documentadas (IPolicyConfig) que este proyecto no usa.
#pragma once
#include <string>
#include <vector>
#include <cstdint>

namespace aas {

struct AppInfo {
	std::string key;   // identificador estable: ruta del ejecutable en minúsculas, o "#system"
	std::string name;  // nombre legible (descripción del ejecutable o nombre de la sesión)
	std::string path;  // ruta completa del .exe (vacía para Sonidos del sistema)
	std::vector<uint32_t> pids;
	std::vector<std::string> devices; // nombres de los dispositivos donde suena
	float volume = 1.f;  // 0..1 (escala de Windows)
	bool mute = false;
	float peak = 0.f;    // 0..1, medido por Windows después del volumen de la sesión
	bool active = false; // reproduciendo ahora
	int sessions = 0;
};

struct DeviceInfo {
	std::string id, name;
	bool capture = false;     // false = reproducción
	bool default_console = false, default_comms = false;
	float volume = 1.f;       // volumen maestro del dispositivo (escalar 0..1)
	bool mute = false;
	float peak = 0.f;
	uint32_t channels = 0, sample_rate = 0, bits = 0; // formato de mezcla compartido
};

struct EngineStatus {
	bool running = false;
	std::string error;         // último error de COM, si lo hubo
	uint64_t refreshes = 0;    // número de enumeraciones completas
	double last_refresh_ms = 0;
	double meter_tick_ms = 0;  // coste medio de una lectura de medidores
};

// ciclo de vida (hilo propio con COM en modo MTA)
void engine_start();
void engine_stop();

// instantáneas copiadas (seguras desde cualquier hilo)
std::vector<AppInfo> engine_apps();
std::vector<DeviceInfo> engine_devices();
EngineStatus engine_status();

// órdenes (asíncronas: las aplica el hilo del motor). Devuelven false si la clave no existe ahora mismo.
bool engine_set_app_volume(const std::string &key, float vol01);
bool engine_set_app_mute(const std::string &key, bool mute);
bool engine_set_device_volume(const std::string &id, float vol01);
bool engine_set_device_mute(const std::string &id, bool mute);

// búsqueda por texto («discord», «juego», «navegador»...) para JARVIS y el panel. Vacía si no hay coincidencia.
std::string engine_find_app(const std::string &words);

} // namespace aas
