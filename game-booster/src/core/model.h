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

// Sistema de veracidad. Estado de cada lectura:
//   Real        lectura obtenida correctamente.
//   Unavailable NO DISPONIBLE: el hardware o la API no proporcionan ese dato en este equipo.
//   Unsupported NO SOPORTADO: el adaptador de AI Game Booster no implementa esa función.
//   Error       ERROR: la consulta falló (la API respondió con un código de error).
//   Stale       OBSOLETO: la última lectura real superó su tiempo de validez (se calcula al mostrarla, ver effective()).
// Un valor ausente NUNCA se convierte en cero: sin estado Real no hay valor.
enum class Status : uint8_t { Real, Unavailable, Unsupported, Error, Stale };
const char *status_name(Status s);   // «real», «no disponible»…
const char *status_label(Status s);  // «REAL», «NO DISPONIBLE»…

// Calidad de la lectura: de dónde sale el número, no lo «buena» que es la cifra.
//   Direct   sensor del propio componente leído por la API del fabricante (NVML, NVMe…).
//   System   contador o estadística del sistema operativo (PDH, DXGI, memoria de Windows).
//   Indirect dato relacionado pero NO del componente (zonas térmicas ACPI de la placa).
enum class Quality : uint8_t { Direct, System, Indirect };
const char *quality_name(Quality q);

uint64_t now_ms(); // reloj de pared en milisegundos (UTC)

struct Reading {
	Status status = Status::Unavailable;
	double value = 0;      // solo tiene sentido con status == Real (o Stale: última lectura real)
	std::string unit;      // "°C", "%", "MHz", "W", "MB", "RPM"…
	std::string source;    // "NVML", "PDH", "DXGI", "ACPI"…
	std::string note;      // aclaración (p. ej. «zona térmica ACPI, no es la temperatura del núcleo»)
	uint64_t t_ms = 0;     // momento de la lectura (o del intento fallido)
	uint32_t valid_ms = 3000; // pasado este tiempo sin renovarse, la lectura es OBSOLETA
	Quality quality = Quality::System;

	static Reading real(double v, const char *unit, const char *src, std::string note = {}, Quality q = Quality::Direct,
			    uint32_t valid = 3000)
	{
		Reading r;
		r.status = Status::Real;
		r.value = v;
		r.unit = unit;
		r.source = src;
		r.note = std::move(note);
		r.t_ms = now_ms();
		r.valid_ms = valid;
		r.quality = q;
		return r;
	}
	static Reading none(const char *src, std::string why) { return make(Status::Unavailable, src, std::move(why)); }
	static Reading unsupported(const char *src, std::string why) { return make(Status::Unsupported, src, std::move(why)); }
	static Reading error(const char *src, std::string why) { return make(Status::Error, src, std::move(why)); }
	bool ok() const { return status == Status::Real; }

private:
	static Reading make(Status st, const char *src, std::string why)
	{
		Reading r;
		r.status = st;
		r.source = src;
		r.note = std::move(why);
		r.t_ms = now_ms();
		return r;
	}
};

// la lectura tal como debe mostrarse en el instante `now`: una lectura real caducada pasa a OBSOLETO
Reading effective(const Reading &r, uint64_t now);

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

// unidades de almacenamiento físicas (solo lectura, sin administrador)
struct DiskInfo {
	int index = -1;            // \\.\PhysicalDriveN
	std::string model, bus;    // «Samsung SSD 980 PRO 1TB», «NVMe» / «SATA» / «USB»…
	std::string kind;          // «NVMe» / «SSD» / «HDD» / «desconocido» (según bus y penalización de búsqueda)
	std::string letters;       // «C: D:»
	uint64_t size_gb = 0;
	Reading temp, temp_warning, temp_critical; // del propio disco (StorageDeviceTemperatureProperty)
	Reading health;            // estado de salud que informa Windows (Storage Management): valor 0=correcto 1=aviso 2=mal
	std::string health_text;
	Reading smart_detail;      // atributos SMART/registro NVMe completos: requieren administrador
	Reading active_pct, read_bps, write_bps; // PDH PhysicalDisk
};

// ventiladores que no son de la GPU (CPU, gabinete, placa base)
enum class FanLocation : uint8_t { Cpu, Gpu, Case, Board, Unknown };
const char *fan_location_name(FanLocation l);
struct FanInfo {
	std::string name;          // «Ventilador 1 · NVIDIA GeForce RTX 3070»
	std::string device_id;     // GPU id o identificador WMI
	FanLocation location = FanLocation::Unknown;
	Reading rpm, pct;
	Support control = Support::NotImplemented; // en esta fase nunca se habilita el control
	std::string control_note;
};
// una categoría de ventiladores que no se pudo leer (para explicarlo en vez de inventar ventiladores)
struct FanCategoryStatus {
	FanLocation location;
	Status status;             // Unavailable / Unsupported / Error cuando no hay ventiladores leídos
	std::string why;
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
	std::vector<DiskInfo> disks;
	std::vector<FanInfo> fans;             // todos los ventiladores con lectura (GPU incluidas)
	std::vector<FanCategoryStatus> fan_categories; // categorías sin ventiladores leíbles y por qué
	std::vector<ProcInfo> top_cpu, top_mem;
	std::vector<std::string> warnings; // problemas de los propios adaptadores (no bloquean el resto)
	double booster_cpu_pct = 0;        // consumo del propio booster
	uint64_t booster_mem_mb = 0;
};

} // namespace agb
