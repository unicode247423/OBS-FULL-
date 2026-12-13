// AI Game Booster — modelo de datos de telemetría y capacidades.
// Copyright (C) 2026 Nathanael Diaz. Todos los derechos reservados.
//
// Regla del proyecto: ningún valor se inventa. Cada lectura lleva su estado (real / estimada / no disponible)
// y su origen (API que la entregó). Los adaptadores declaran qué pueden hacer de verdad en ESTE equipo.
#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace agb {

enum class Status : uint8_t { Real, Estimated, Unavailable };
const char *status_name(Status s);

struct Reading {
	Status status = Status::Unavailable;
	double value = 0;
	std::string unit;   // "°C", "%", "MHz", "W", "MB", "RPM"…
	std::string source; // "NVML", "PDH", "DXGI", "ACPI"…
	std::string note;   // aclaración (p. ej. «zona térmica ACPI, no es la temperatura del núcleo»)
	static Reading real(double v, const char *unit, const char *src, std::string note = {})
	{
		return {Status::Real, v, unit, src, std::move(note)};
	}
	static Reading none(const char *src, std::string why)
	{
		return {Status::Unavailable, 0, "", src, std::move(why)};
	}
	bool ok() const { return status != Status::Unavailable; }
};

// capacidades que un adaptador puede declarar
enum class Cap : uint8_t {
	Temperature, MemoryTemperature, HotspotTemperature, Utilization, CoreClock, MemoryClock, VramUsage, Power,
	PowerLimit, Voltage, FanPercent, FanRpm, FanControl, ThrottleReasons, PerfState, ClockOffset, VoltageControl
};
const char *cap_name(Cap c);
enum class Support : uint8_t { Supported, Unsupported, NotImplemented };
const char *support_name(Support s);

struct GpuInfo {
	std::string id;            // identificador físico estable (UUID NVML, o LUID+PCI de DXGI)
	std::string name, vendor;  // «NVIDIA GeForce RTX 3070», «NVIDIA»
	uint32_t vendor_id = 0, device_id = 0;
	std::string adapter;       // «NVIDIAAdapter (NVML)», «GenericGPUAdapter (DXGI)»…
	std::string driver;
	std::string architecture;  // si la API lo informa
	uint64_t vram_total_mb = 0;
	std::map<Cap, Support> caps;
	// lecturas
	Reading temp, temp_mem, temp_hotspot, util, core_mhz, mem_mhz, vram_used_mb, vram_budget_mb, power_w, power_limit_w,
		power_limit_default_w, perf_state, slowdown_temp, shutdown_temp;
	std::vector<Reading> fan_pct, fan_rpm;
	std::vector<std::string> throttle; // motivos activos de limitación (si la API los da)
	bool throttle_known = false;
};

struct CoreInfo {
	Reading util, mhz;
};

struct CpuInfo {
	std::string brand, vendor;
	uint32_t cores = 0, threads = 0, packages = 0;
	uint32_t nominal_mhz = 0;
	Reading util, effective_mhz, perf_limit_pct, temp, power_w;
	std::vector<CoreInfo> per_core;
	std::vector<Reading> thermal_zones; // ACPI (no son la temperatura del procesador)
};

struct MemInfo {
	uint64_t total_mb = 0, available_mb = 0, used_mb = 0;
	uint64_t commit_mb = 0, commit_limit_mb = 0, cache_mb = 0, paged_pool_mb = 0, nonpaged_pool_mb = 0;
	uint32_t load_pct = 0;
};

struct ProcInfo {
	uint32_t pid = 0;
	std::string name, path;
	double cpu_pct = 0;        // del total de la CPU (todos los hilos = 100 %)
	uint64_t working_mb = 0, private_mb = 0;
	uint64_t io_read_bps = 0, io_write_bps = 0;
	std::string category;      // Sistema, Seguridad, Gaming, Comunicación, Captura…
	bool protected_proc = false;
};

struct Snapshot {
	uint64_t t_ms = 0;
	CpuInfo cpu;
	MemInfo mem;
	std::vector<GpuInfo> gpus;
	std::vector<ProcInfo> top_cpu, top_mem;
	std::vector<std::string> warnings; // problemas de los propios adaptadores (no bloquean el resto)
	double booster_cpu_pct = 0;        // consumo del propio booster
	uint64_t booster_mem_mb = 0;
};

} // namespace agb
