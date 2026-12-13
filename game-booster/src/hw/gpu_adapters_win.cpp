// AI Game Booster — AI GPU Compatibility Engine (Windows).
// Copyright (C) 2026 Nathanael Diaz. Todos los derechos reservados.
//
// GenericGPUAdapter: DXGI (modelo, fabricante, VRAM, uso y presupuesto de VRAM) + contadores «GPU Engine» de Windows
//                    (la misma utilización que muestra el Administrador de tareas). Funciona con cualquier fabricante.
// NVIDIAAdapter:     NVML (nvml.dll, incluida con el controlador de NVIDIA). Solo lectura en esta fase.
// AMDAdapter/IntelAdapter: ADLX e IGCL todavía no integrados; lo dicen así y la GPU queda con la telemetría genérica.
#include "adapters.h"
#include "../core/telemetry.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dxgi1_6.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <wrl/client.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>

namespace agb {

#ifdef _WIN32
using Microsoft::WRL::ComPtr;

static std::string u8w(const wchar_t *w)
{
	if (!w || !*w)
		return {};
	int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
	std::string s(n > 0 ? n - 1 : 0, '\0');
	if (n > 1)
		WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
	return s;
}
static const char *vendor_of(uint32_t id)
{
	switch (id) {
	case 0x10DE: return "NVIDIA";
	case 0x1002: case 0x1022: return "AMD";
	case 0x8086: return "Intel";
	case 0x1414: return "Microsoft";
	default: return "Desconocido";
	}
}
static std::string luid_id(LUID l)
{
	char b[48];
	snprintf(b, sizeof b, "luid_0x%08lX_0x%08lX", (unsigned long)l.HighPart, (unsigned long)l.LowPart);
	return b;
}

// ================================================================== GenericGPUAdapter
class DxgiAdapter : public GpuAdapter {
public:
	DxgiAdapter()
	{
		ok_ = SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&f_)));
		if (PdhOpenQueryW(nullptr, 0, &q_) == ERROR_SUCCESS &&
		    PdhAddEnglishCounterW(q_, L"\\GPU Engine(*)\\Utilization Percentage", 0, &eng_) == ERROR_SUCCESS)
			PdhCollectQueryData(q_);
		else
			eng_ = nullptr;
	}
	~DxgiAdapter() override
	{
		if (q_)
			PdhCloseQuery(q_);
	}
	const char *name() const override { return "GenericGPUAdapter (DXGI + contadores de Windows)"; }
	bool available() const override { return ok_; }
	std::string status() const override { return ok_ ? "DXGI disponible" : "DXGI no disponible"; }
	void sample(std::vector<GpuInfo> &gpus) override
	{
		if (!ok_)
			return;
		auto util = engine_util();
		for (UINT i = 0;; i++) {
			ComPtr<IDXGIAdapter1> a;
			if (f_->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND)
				break;
			DXGI_ADAPTER_DESC1 d;
			if (FAILED(a->GetDesc1(&d)) || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
				continue;
			if (d.VendorId == 0x1414 && d.DeviceId == 0x8C) // «Microsoft Basic Render Driver»: renderizador por software, no es una GPU
				continue;
			GpuInfo g;
			g.id = luid_id(d.AdapterLuid);
			g.name = u8w(d.Description);
			g.vendor_id = d.VendorId;
			g.device_id = d.DeviceId;
			g.vendor = vendor_of(d.VendorId);
			g.adapter = name();
			g.vram_total_mb = d.DedicatedVideoMemory >> 20;
			ComPtr<IDXGIAdapter3> a3;
			if (SUCCEEDED(a.As(&a3))) {
				DXGI_QUERY_VIDEO_MEMORY_INFO mi;
				if (SUCCEEDED(a3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mi))) {
					g.vram_used_mb = Reading::real((double)(mi.CurrentUsage >> 20), "MB", "DXGI",
									"VRAM que usa ESTE proceso (DXGI solo informa la propia)", Quality::System);
					g.vram_budget_mb = Reading::real((double)(mi.Budget >> 20), "MB", "DXGI", "presupuesto de VRAM que Windows concede", Quality::System);
				}
			}
			auto it = util.find(g.id);
			if (it != util.end())
				g.util = Reading::real(std::min(100.0, it->second), "%", "Windows GPU Engine",
						       "motor más ocupado (como el Administrador de tareas)", Quality::System);
			else
				g.util = Reading::none("Windows GPU Engine", "sin contador para esta GPU");
			g.caps[Cap::Utilization] = g.util.ok() ? Support::Supported : Support::Unsupported;
			g.caps[Cap::VramUsage] = Support::Supported;
			for (Cap c : {Cap::Temperature, Cap::CoreClock, Cap::MemoryClock, Cap::Power, Cap::FanPercent, Cap::FanRpm})
				g.caps[c] = Support::Unsupported; // la telemetría genérica no las tiene: las aporta el adaptador del fabricante
			g.temp = Reading::unsupported("DXGI", "la telemetría genérica no da temperatura; la aporta el adaptador del fabricante");
			gpus.push_back(g);
		}
	}

private:
	ComPtr<IDXGIFactory1> f_;
	bool ok_ = false;
	PDH_HQUERY q_ = nullptr;
	PDH_HCOUNTER eng_ = nullptr;

	// por LUID: utilización del tipo de motor más ocupado (suma de los motores de ese tipo de todos los procesos)
	std::map<std::string, double> engine_util()
	{
		std::map<std::string, double> out;
		if (!eng_ || PdhCollectQueryData(q_) != ERROR_SUCCESS)
			return out;
		DWORD bytes = 0, count = 0;
		if (PdhGetFormattedCounterArrayW(eng_, PDH_FMT_DOUBLE, &bytes, &count, nullptr) != (PDH_STATUS)PDH_MORE_DATA)
			return out;
		std::vector<BYTE> buf(bytes);
		auto *it = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W *>(buf.data());
		if (PdhGetFormattedCounterArrayW(eng_, PDH_FMT_DOUBLE, &bytes, &count, it) != ERROR_SUCCESS)
			return out;
		std::map<std::string, std::map<std::string, double>> per; // luid → tipo → suma
		for (DWORD i = 0; i < count; i++) {
			if (it[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA)
				continue;
			std::string n = u8w(it[i].szName);
			size_t l = n.find("luid_"), t = n.find("engtype_");
			if (l == std::string::npos || t == std::string::npos)
				continue;
			std::string luid = n.substr(l, 26); // «luid_0x00000000_0x0000C3A1»
			per[luid][n.substr(t + 8)] += it[i].FmtValue.doubleValue;
		}
		for (auto &kv : per) {
			double m = 0;
			for (auto &t : kv.second)
				m = std::max(m, t.second);
			out[kv.first] = m;
		}
		return out;
	}
};

// ================================================================== NVIDIAAdapter (NVML)
// Prototipos de la API pública de NVML (C, estable); la DLL la instala el controlador.
typedef int nvmlReturn_t;
typedef struct nvmlDevice_st *nvmlDevice_t;
struct nvmlUtilization_t {
	unsigned gpu, memory;
};
struct nvmlMemory_t {
	unsigned long long total, free, used;
};
struct nvmlPciInfo_t { // v3
	char busIdLegacy[16];
	unsigned domain, bus, device, pciDeviceId, pciSubSystemId;
	char busId[32];
};
struct nvmlFanSpeedInfo_t { // v1
	unsigned version, fan, speed;
};

class NvmlAdapter : public GpuAdapter {
public:
	NvmlAdapter()
	{
		lib_ = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
		if (!lib_) {
			wchar_t pf[MAX_PATH];
			if (GetEnvironmentVariableW(L"ProgramW6432", pf, MAX_PATH)) {
				std::wstring p = std::wstring(pf) + L"\\NVIDIA Corporation\\NVSMI\\nvml.dll";
				lib_ = LoadLibraryW(p.c_str());
			}
		}
		if (!lib_) {
			status_ = "nvml.dll no encontrada (no hay controlador NVIDIA o no es una GPU NVIDIA)";
			return;
		}
#define NV(fn) fn = reinterpret_cast<decltype(fn)>(reinterpret_cast<void *>(GetProcAddress(lib_, #fn)))
		NV(nvmlInit_v2);
		NV(nvmlShutdown);
		NV(nvmlSystemGetDriverVersion);
		NV(nvmlDeviceGetCount_v2);
		NV(nvmlDeviceGetHandleByIndex_v2);
		NV(nvmlDeviceGetName);
		NV(nvmlDeviceGetUUID);
		NV(nvmlDeviceGetPciInfo_v3);
		NV(nvmlDeviceGetTemperature);
		NV(nvmlDeviceGetTemperatureThreshold);
		NV(nvmlDeviceGetUtilizationRates);
		NV(nvmlDeviceGetMemoryInfo);
		NV(nvmlDeviceGetClockInfo);
		NV(nvmlDeviceGetPowerUsage);
		NV(nvmlDeviceGetEnforcedPowerLimit);
		NV(nvmlDeviceGetPowerManagementDefaultLimit);
		NV(nvmlDeviceGetNumFans);
		NV(nvmlDeviceGetFanSpeed_v2);
		NV(nvmlDeviceGetFanSpeedRPM);
		NV(nvmlDeviceGetPerformanceState);
		NV(nvmlDeviceGetCurrentClocksThrottleReasons);
		NV(nvmlDeviceGetArchitecture);
#undef NV
		if (!nvmlInit_v2 || !nvmlDeviceGetCount_v2 || !nvmlDeviceGetHandleByIndex_v2) {
			status_ = "nvml.dll incompleta";
			return;
		}
		trace("NVML: init");
		int r = nvmlInit_v2();
		if (r != 0) {
			status_ = "nvmlInit falló (código " + std::to_string(r) + ")";
			return;
		}
		inited_ = true;
		char v[96] = {};
		if (nvmlSystemGetDriverVersion && nvmlSystemGetDriverVersion(v, sizeof v) == 0)
			driver_ = v;
		status_ = "NVML lista, controlador " + driver_;
	}
	~NvmlAdapter() override
	{
		if (inited_ && nvmlShutdown)
			nvmlShutdown();
		if (lib_)
			FreeLibrary(lib_);
	}
	const char *name() const override { return "NVIDIAAdapter (NVML)"; }
	bool available() const override { return inited_; }
	std::string status() const override { return status_; }

	void sample(std::vector<GpuInfo> &gpus) override
	{
		if (!inited_)
			return;
		unsigned n = 0;
		if (nvmlDeviceGetCount_v2(&n) != 0)
			return;
		for (unsigned i = 0; i < n; i++) {
			nvmlDevice_t d = nullptr;
			if (nvmlDeviceGetHandleByIndex_v2(i, &d) != 0)
				continue;
			// localizar la GPU que ya enumeró DXGI (mismo fabricante e id de dispositivo); si no, añadirla
			trace("NVML: PCI");
			unsigned devid = 0;
			nvmlPciInfo_t pci = {};
			if (nvmlDeviceGetPciInfo_v3 && nvmlDeviceGetPciInfo_v3(d, &pci) == 0)
				devid = pci.pciDeviceId >> 16;
			GpuInfo *g = nullptr;
			for (auto &x : gpus)
				if (x.vendor_id == 0x10DE && (!devid || x.device_id == devid) && x.adapter.find("NVML") == std::string::npos) {
					g = &x;
					break;
				}
			if (!g) {
				gpus.push_back(GpuInfo{});
				g = &gpus.back();
				g->vendor_id = 0x10DE;
				g->device_id = devid;
				g->vendor = "NVIDIA";
			}
			fill(d, *g, pci);
		}
	}

private:
	HMODULE lib_ = nullptr;
	bool inited_ = false;
	std::string status_, driver_;
	nvmlReturn_t (*nvmlInit_v2)() = nullptr;
	nvmlReturn_t (*nvmlShutdown)() = nullptr;
	nvmlReturn_t (*nvmlSystemGetDriverVersion)(char *, unsigned) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetCount_v2)(unsigned *) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetHandleByIndex_v2)(unsigned, nvmlDevice_t *) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetName)(nvmlDevice_t, char *, unsigned) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetUUID)(nvmlDevice_t, char *, unsigned) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetPciInfo_v3)(nvmlDevice_t, nvmlPciInfo_t *) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetTemperature)(nvmlDevice_t, int, unsigned *) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetTemperatureThreshold)(nvmlDevice_t, int, unsigned *) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetUtilizationRates)(nvmlDevice_t, nvmlUtilization_t *) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetMemoryInfo)(nvmlDevice_t, nvmlMemory_t *) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetClockInfo)(nvmlDevice_t, int, unsigned *) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetPowerUsage)(nvmlDevice_t, unsigned *) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetEnforcedPowerLimit)(nvmlDevice_t, unsigned *) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetPowerManagementDefaultLimit)(nvmlDevice_t, unsigned *) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetNumFans)(nvmlDevice_t, unsigned *) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetFanSpeed_v2)(nvmlDevice_t, unsigned, unsigned *) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetFanSpeedRPM)(nvmlDevice_t, nvmlFanSpeedInfo_t *) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetPerformanceState)(nvmlDevice_t, int *) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetCurrentClocksThrottleReasons)(nvmlDevice_t, unsigned long long *) = nullptr;
	nvmlReturn_t (*nvmlDeviceGetArchitecture)(nvmlDevice_t, unsigned *) = nullptr;

	static const char *arch_name(unsigned a)
	{
		switch (a) {
		case 2: return "Kepler";
		case 3: return "Maxwell";
		case 4: return "Pascal";
		case 5: return "Volta";
		case 6: return "Turing";
		case 7: return "Ampere";
		case 8: return "Ada Lovelace";
		case 9: return "Hopper";
		case 10: return "Blackwell";
		default: return "";
		}
	}

	void fill(nvmlDevice_t d, GpuInfo &g, const nvmlPciInfo_t &pci)
	{
		trace("NVML: nombre/uuid");
		char buf[128] = {};
		g.adapter = name();
		g.driver = driver_;
		if (nvmlDeviceGetName && nvmlDeviceGetName(d, buf, sizeof buf) == 0)
			g.name = buf;
		if (nvmlDeviceGetUUID && nvmlDeviceGetUUID(d, buf, sizeof buf) == 0)
			g.id = buf; // identificador físico estable
		if (pci.busId[0])
			g.id += std::string(" · PCI ") + pci.busId;
		unsigned u = 0;
		if (nvmlDeviceGetArchitecture && nvmlDeviceGetArchitecture(d, &u) == 0)
			g.architecture = arch_name(u);
		// resultado de cada consulta: 0 = correcto, 3 = NVML_ERROR_NOT_SUPPORTED (la GPU/controlador no lo expone),
		// otro = la consulta falló. Nunca se deja un valor por defecto: sin lectura no hay número.
		auto res = [&](Cap c, bool has_fn, int rc, Reading &out, auto make) {
			if (has_fn && rc == 0) {
				g.caps[c] = Support::Supported;
				out = make();
			} else {
				g.caps[c] = Support::Unsupported;
				if (!has_fn)
					out = Reading::none("NVML", "esta versión de NVML no tiene la función");
				else if (rc == 3)
					out = Reading::none("NVML", "la GPU o el controlador no exponen este dato (NOT_SUPPORTED)");
				else
					out = Reading::error("NVML", "la consulta falló (código NVML " + std::to_string(rc) + ")");
			}
		};
		int rc = -1;

		trace("NVML: temperatura");
		rc = nvmlDeviceGetTemperature ? nvmlDeviceGetTemperature(d, 0, &u) : -1;
		res(Cap::Temperature, nvmlDeviceGetTemperature != nullptr, rc, g.temp,
		    [&] { return Reading::real(u, "°C", "NVML", "sensor del núcleo de la GPU"); });
		if (nvmlDeviceGetTemperatureThreshold && nvmlDeviceGetTemperatureThreshold(d, 1, &u) == 0)
			g.slowdown_temp = Reading::real(u, "°C", "NVML", "a esta temperatura la GPU baja frecuencias (fabricante)", Quality::Direct, 600000);
		if (nvmlDeviceGetTemperatureThreshold && nvmlDeviceGetTemperatureThreshold(d, 0, &u) == 0)
			g.shutdown_temp = Reading::real(u, "°C", "NVML", "apagado de protección (fabricante)", Quality::Direct, 600000);
		// memoria GDDR y hotspot: la API pública de NVML no los ofrece en GeForce; no se estiman
		g.caps[Cap::MemoryTemperature] = Support::Unsupported;
		g.caps[Cap::HotspotTemperature] = Support::Unsupported;
		g.temp_mem = Reading::none("NVML", "NVML no expone la temperatura de la memoria GDDR en esta GPU");
		g.temp_hotspot = Reading::none("NVML", "NVML no expone el hotspot");

		trace("NVML: uso");
		nvmlUtilization_t ut = {};
		rc = nvmlDeviceGetUtilizationRates ? nvmlDeviceGetUtilizationRates(d, &ut) : -1;
		res(Cap::Utilization, nvmlDeviceGetUtilizationRates != nullptr, rc, g.util, [&] { return Reading::real(ut.gpu, "%", "NVML"); });
		trace("NVML: memoria");
		nvmlMemory_t mem = {};
		rc = nvmlDeviceGetMemoryInfo ? nvmlDeviceGetMemoryInfo(d, &mem) : -1;
		res(Cap::VramUsage, nvmlDeviceGetMemoryInfo != nullptr, rc, g.vram_used_mb, [&] {
			g.vram_total_mb = mem.total >> 20;
			return Reading::real((double)(mem.used >> 20), "MB", "NVML", "VRAM usada por todos los procesos");
		});
		trace("NVML: frecuencias");
		rc = nvmlDeviceGetClockInfo ? nvmlDeviceGetClockInfo(d, 0, &u) : -1;
		res(Cap::CoreClock, nvmlDeviceGetClockInfo != nullptr, rc, g.core_mhz, [&] { return Reading::real(u, "MHz", "NVML"); });
		rc = nvmlDeviceGetClockInfo ? nvmlDeviceGetClockInfo(d, 2, &u) : -1;
		res(Cap::MemoryClock, nvmlDeviceGetClockInfo != nullptr, rc, g.mem_mhz, [&] { return Reading::real(u, "MHz", "NVML"); });
		trace("NVML: consumo");
		rc = nvmlDeviceGetPowerUsage ? nvmlDeviceGetPowerUsage(d, &u) : -1;
		res(Cap::Power, nvmlDeviceGetPowerUsage != nullptr, rc, g.power_w,
		    [&] { return Reading::real(u / 1000.0, "W", "NVML", "consumo de la tarjeta"); });
		rc = nvmlDeviceGetEnforcedPowerLimit ? nvmlDeviceGetEnforcedPowerLimit(d, &u) : -1;
		res(Cap::PowerLimit, nvmlDeviceGetEnforcedPowerLimit != nullptr, rc, g.power_limit_w,
		    [&] { return Reading::real(u / 1000.0, "W", "NVML", "límite aplicado por el controlador", Quality::Direct, 60000); });
		if (nvmlDeviceGetPowerManagementDefaultLimit && nvmlDeviceGetPowerManagementDefaultLimit(d, &u) == 0)
			g.power_limit_default_w = Reading::real(u / 1000.0, "W", "NVML", "límite de fábrica", Quality::Direct, 600000);
		trace("NVML: estado P");
		int ps = 0;
		rc = nvmlDeviceGetPerformanceState ? nvmlDeviceGetPerformanceState(d, &ps) : -1;
		if (rc == 0 && (ps < 0 || ps >= 16))
			rc = 3; // NVML_PSTATE_UNKNOWN (32): no hay estado que mostrar
		res(Cap::PerfState, nvmlDeviceGetPerformanceState != nullptr, rc, g.perf_state,
		    [&] { return Reading::real(ps, "P", "NVML", "P0 = máximo rendimiento"); });
		trace("NVML: ventiladores");
		unsigned nf = 0;
		g.fan_pct.clear();
		g.fan_rpm.clear();
		if (nvmlDeviceGetNumFans && nvmlDeviceGetNumFans(d, &nf) == 0)
			for (unsigned f = 0; f < nf && f < 8; f++) {
				unsigned sp = 0;
				if (nvmlDeviceGetFanSpeed_v2 && nvmlDeviceGetFanSpeed_v2(d, f, &sp) == 0)
					g.fan_pct.push_back(Reading::real(sp, "%", "NVML", "velocidad objetivo del ventilador " + std::to_string(f + 1)));
				trace("NVML: RPM");
				nvmlFanSpeedInfo_t fi = {(unsigned)(sizeof(nvmlFanSpeedInfo_t) | (1u << 24)), f, 0};
				if (nvmlDeviceGetFanSpeedRPM && nvmlDeviceGetFanSpeedRPM(d, &fi) == 0)
					g.fan_rpm.push_back(Reading::real(fi.speed, "RPM", "NVML", "ventilador " + std::to_string(f + 1)));
			}
		g.caps[Cap::FanPercent] = g.fan_pct.empty() ? Support::Unsupported : Support::Supported;
		g.caps[Cap::FanRpm] = g.fan_rpm.empty() ? Support::Unsupported : Support::Supported;
		trace("NVML: limitaciones");
		unsigned long long tr = 0;
		g.caps[Cap::ThrottleReasons] = nvmlDeviceGetCurrentClocksThrottleReasons && nvmlDeviceGetCurrentClocksThrottleReasons(d, &tr) == 0
							 ? Support::Supported
							 : Support::Unsupported;
		g.throttle.clear();
		g.throttle_known = g.caps[Cap::ThrottleReasons] == Support::Supported;
		if (g.throttle_known) {
			struct {
				unsigned long long bit;
				const char *txt;
			} R[] = {{0x4, "límite de potencia (software)"}, {0x8, "ralentización por hardware"}, {0x20, "límite térmico (software)"},
				 {0x40, "límite térmico (hardware)"}, {0x80, "freno de potencia (hardware)"}, {0x2, "frecuencias de aplicación"},
				 {0x100, "frecuencia de pantalla"}, {0x10, "sync boost"}};
			for (auto &r : R)
				if (tr & r.bit)
					g.throttle.push_back(r.txt);
			if (tr & 0x1)
				g.throttle.push_back("GPU en reposo (normal)");
		}
		// voltaje y control: no se exponen por NVML en GeForce / no se activan en esta fase
		g.caps[Cap::Voltage] = Support::Unsupported;
		g.caps[Cap::FanControl] = Support::NotImplemented;   // fase 3, con autorización
		g.caps[Cap::ClockOffset] = Support::NotImplemented;  // fase 3, desactivado por defecto
		g.caps[Cap::VoltageControl] = Support::Unsupported;
	}
};

// ================================================================== AMD / Intel (pendientes)
class PendingAdapter : public GpuAdapter {
public:
	PendingAdapter(const char *n, uint32_t vid, const char *why) : n_(n), vid_(vid), why_(why) {}
	const char *name() const override { return n_; }
	bool available() const override { return false; }
	std::string status() const override { return why_; }
	void sample(std::vector<GpuInfo> &gpus) override
	{
		for (auto &g : gpus)
			if (g.vendor_id == vid_ || (vid_ == 0x1002 && g.vendor_id == 0x1022))
				for (Cap c : {Cap::Temperature, Cap::CoreClock, Cap::MemoryClock, Cap::Power, Cap::FanPercent, Cap::FanRpm, Cap::FanControl})
					g.caps[c] = Support::NotImplemented;
	}

private:
	const char *n_;
	uint32_t vid_;
	const char *why_;
};

std::unique_ptr<GpuAdapter> make_generic_dxgi_adapter() { return std::make_unique<DxgiAdapter>(); }
std::unique_ptr<GpuAdapter> make_nvidia_nvml_adapter() { return std::make_unique<NvmlAdapter>(); }
std::unique_ptr<GpuAdapter> make_amd_adlx_adapter()
{
	return std::make_unique<PendingAdapter>("AMDAdapter (ADLX)", 0x1002,
						"ADLX todavía no integrado: las GPU Radeon muestran solo la telemetría genérica (DXGI)");
}
std::unique_ptr<GpuAdapter> make_intel_igcl_adapter()
{
	return std::make_unique<PendingAdapter>("IntelAdapter (IGCL)", 0x8086,
						"IGCL todavía no integrado: las GPU Intel muestran solo la telemetría genérica (DXGI)");
}

#else
class NoGpu : public GpuAdapter {
public:
	const char *name() const override { return "sin GPU (no Windows)"; }
	bool available() const override { return false; }
	std::string status() const override { return "solo Windows"; }
	void sample(std::vector<GpuInfo> &) override {}
};
std::unique_ptr<GpuAdapter> make_generic_dxgi_adapter() { return std::make_unique<NoGpu>(); }
std::unique_ptr<GpuAdapter> make_nvidia_nvml_adapter() { return std::make_unique<NoGpu>(); }
std::unique_ptr<GpuAdapter> make_amd_adlx_adapter() { return std::make_unique<NoGpu>(); }
std::unique_ptr<GpuAdapter> make_intel_igcl_adapter() { return std::make_unique<NoGpu>(); }
#endif

} // namespace agb
