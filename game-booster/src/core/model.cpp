// AI Game Booster — nombres legibles del modelo. Copyright (C) 2026 Nathanael Diaz.
#include "model.h"
#include <chrono>

namespace agb {

const char *status_name(Status s)
{
	switch (s) {
	case Status::Real: return "real";
	case Status::Unavailable: return "no disponible";
	case Status::Unsupported: return "no soportado";
	case Status::Error: return "error";
	case Status::Stale: return "obsoleto";
	}
	return "?";
}
const char *status_label(Status s)
{
	switch (s) {
	case Status::Real: return "REAL";
	case Status::Unavailable: return "NO DISPONIBLE";
	case Status::Unsupported: return "NO SOPORTADO";
	case Status::Error: return "ERROR";
	case Status::Stale: return "OBSOLETO";
	}
	return "?";
}
const char *quality_name(Quality q)
{
	switch (q) {
	case Quality::Direct: return "directa (sensor del componente)";
	case Quality::System: return "del sistema operativo";
	case Quality::Indirect: return "indirecta (no es el componente)";
	}
	return "?";
}
const char *fan_location_name(FanLocation l)
{
	switch (l) {
	case FanLocation::Cpu: return "Ventilador del procesador";
	case FanLocation::Gpu: return "Ventiladores de la GPU";
	case FanLocation::Case: return "Ventiladores del gabinete";
	case FanLocation::Board: return "Ventiladores de la placa base";
	default: return "Otros ventiladores";
	}
}

uint64_t now_ms()
{
	return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

Reading effective(const Reading &r, uint64_t now)
{
	if (r.status == Status::Real && r.t_ms && now > r.t_ms + r.valid_ms) {
		Reading o = r;
		o.status = Status::Stale;
		return o;
	}
	return r;
}

const char *cap_name(Cap c)
{
	switch (c) {
	case Cap::Temperature: return "Temperatura";
	case Cap::MemoryTemperature: return "Temperatura de memoria";
	case Cap::HotspotTemperature: return "Temperatura hotspot";
	case Cap::Utilization: return "Utilización";
	case Cap::CoreClock: return "Frecuencia del núcleo";
	case Cap::MemoryClock: return "Frecuencia de memoria";
	case Cap::VramUsage: return "Uso de VRAM";
	case Cap::Power: return "Consumo";
	case Cap::PowerLimit: return "Límite de potencia";
	case Cap::Voltage: return "Voltaje";
	case Cap::FanPercent: return "Ventilador (%)";
	case Cap::FanRpm: return "Ventilador (RPM)";
	case Cap::FanControl: return "Control de ventiladores";
	case Cap::ThrottleReasons: return "Motivos de limitación";
	case Cap::PerfState: return "Estado de rendimiento";
	case Cap::ClockOffset: return "Offset de frecuencias";
	case Cap::VoltageControl: return "Control de voltaje";
	}
	return "?";
}

const char *support_name(Support s)
{
	switch (s) {
	case Support::Supported: return "Soportado";
	case Support::Unsupported: return "No soportado";
	default: return "No implementado todavía";
	}
}

} // namespace agb
