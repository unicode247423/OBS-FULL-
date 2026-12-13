// AI Game Booster — interfaces de los motores de hardware (Windows).
// Copyright (C) 2026 Nathanael Diaz. Todos los derechos reservados.
// Cada motor es independiente: si uno falla, los demás siguen (el fallo queda en Snapshot::warnings).
#pragma once
#include "../core/model.h"
#include <memory>

namespace agb {

class CpuEngine {
public:
	virtual ~CpuEngine() = default;
	virtual void sample(CpuInfo &out) = 0;
	static std::unique_ptr<CpuEngine> create();
};

class MemEngine {
public:
	static void sample(MemInfo &out);
};

class ProcessEngine {
public:
	virtual ~ProcessEngine() = default;
	// devuelve los procesos ordenados por CPU y por memoria (top_n de cada uno)
	virtual void sample(std::vector<ProcInfo> &by_cpu, std::vector<ProcInfo> &by_mem, size_t top_n) = 0;
	virtual void self_usage(double &cpu_pct, uint64_t &mem_mb) = 0;
	static std::unique_ptr<ProcessEngine> create();
};

// Discos físicos: modelo, tipo (NVMe/SSD/HDD), temperatura y salud que Windows expone sin administrador.
class StorageEngine {
public:
	virtual ~StorageEngine() = default;
	virtual void sample(std::vector<DiskInfo> &out) = 0;
	static std::unique_ptr<StorageEngine> create();
};

// Ventiladores que no son de la GPU (CPU, gabinete, placa): solo los que Windows expone (WMI Win32_Fan).
class SystemFanEngine {
public:
	virtual ~SystemFanEngine() = default;
	virtual void sample(std::vector<FanInfo> &fans, std::vector<FanCategoryStatus> &categories) = 0;
	static std::unique_ptr<SystemFanEngine> create();
};

// AI GPU Compatibility Engine: un adaptador por fabricante + uno genérico.
class GpuAdapter {
public:
	virtual ~GpuAdapter() = default;
	virtual const char *name() const = 0;
	virtual bool available() const = 0;      // la API está presente en este equipo
	virtual std::string status() const = 0;  // texto de estado (versión, motivo de indisponibilidad…)
	virtual void sample(std::vector<GpuInfo> &gpus) = 0; // completa o añade GPU
};

std::unique_ptr<GpuAdapter> make_generic_dxgi_adapter();  // GenericGPUAdapter: DXGI + contadores de Windows
std::unique_ptr<GpuAdapter> make_nvidia_nvml_adapter();   // NVIDIAAdapter: NVML (incluida con el controlador)
std::unique_ptr<GpuAdapter> make_amd_adlx_adapter();      // AMDAdapter: ADLX (pendiente de integrar)
std::unique_ptr<GpuAdapter> make_intel_igcl_adapter();    // IntelAdapter: IGCL (pendiente de integrar)

} // namespace agb
