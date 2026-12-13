// AI Game Booster — nombres legibles del modelo. Copyright (C) 2026 Nathanael Diaz.
#include "model.h"

namespace agb {

const char *status_name(Status s)
{
	switch (s) {
	case Status::Real: return "real";
	case Status::Estimated: return "estimada";
	default: return "no disponible";
	}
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
