// AI Game Booster — motor de telemetría, JSON y registro. Copyright (C) 2026 Nathanael Diaz.
#include "telemetry.h"
#include "../hw/adapters.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <exception>
#include <fstream>
#include <mutex>
#include <sstream>
#include <filesystem>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace agb {

static bool g_trace = false;
void set_trace(bool on) { g_trace = on; }
void trace(const char *step)
{
	if (g_trace) {
		printf("· %s\n", step);
		fflush(stdout);
	}
}

Telemetry::Telemetry()
{
	trace("creando motor de CPU");
	try {
		cpu_ = CpuEngine::create();
	} catch (const std::exception &e) {
		log_line("ERROR", std::string("motor de CPU: ") + e.what());
	}
	try {
		procs_ = ProcessEngine::create();
	} catch (const std::exception &e) {
		log_line("ERROR", std::string("motor de procesos: ") + e.what());
	}
	// orden: el genérico primero (enumera todas las GPU), luego cada fabricante completa las suyas
	for (auto make : {make_generic_dxgi_adapter, make_nvidia_nvml_adapter, make_amd_adlx_adapter, make_intel_igcl_adapter}) {
		trace("creando adaptador de GPU");
		try {
			gpus_.push_back(make());
			log_line("INFO", std::string(gpus_.back()->name()) + ": " + gpus_.back()->status());
		} catch (const std::exception &e) {
			log_line("ERROR", std::string("adaptador de GPU: ") + e.what());
		}
	}
}

Telemetry::~Telemetry() = default;

std::vector<AdapterStatus> Telemetry::adapters() const
{
	std::vector<AdapterStatus> out;
	for (auto &a : gpus_)
		out.push_back({a->name(), a->status(), a->available()});
	return out;
}

Snapshot Telemetry::sample(size_t top_n)
{
	Snapshot s;
	s.t_ms = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	auto guard = [&](const char *what, auto fn) {
		try {
			fn();
		} catch (const std::exception &e) {
			s.warnings.push_back(std::string(what) + ": " + e.what());
		} catch (...) {
			s.warnings.push_back(std::string(what) + ": error desconocido");
		}
	};
	trace("muestra: CPU");
	if (cpu_)
		guard("CPU", [&] { cpu_->sample(s.cpu); });
	trace("muestra: memoria");
	guard("memoria", [&] { MemEngine::sample(s.mem); });
	trace("muestra: procesos");
	if (procs_)
		guard("procesos", [&] {
			procs_->sample(s.top_cpu, s.top_mem, top_n);
			procs_->self_usage(s.booster_cpu_pct, s.booster_mem_mb);
		});
	for (auto &a : gpus_) {
		trace(a->name());
		guard(a->name(), [&] { a->sample(s.gpus); });
	}
	trace("muestra completa");
	return s;
}

// ------------------------------------------------------------------ JSON
static std::string esc(const std::string &in)
{
	std::string o;
	for (unsigned char c : in) {
		switch (c) {
		case '"': o += "\\\""; break;
		case '\\': o += "\\\\"; break;
		case '\n': o += "\\n"; break;
		case '\r': o += "\\r"; break;
		case '\t': o += "\\t"; break;
		default:
			if (c < 0x20) {
				char b[8];
				snprintf(b, sizeof b, "\\u%04x", c);
				o += b;
			} else
				o += (char)c;
		}
	}
	return o;
}
static std::string num(double v)
{
	char b[32];
	snprintf(b, sizeof b, "%.6g", v);
	return b;
}
static std::string rd(const Reading &r)
{
	std::string o = "{\"estado\":\"" + std::string(status_name(r.status)) + "\"";
	if (r.ok())
		o += ",\"valor\":" + num(r.value) + ",\"unidad\":\"" + esc(r.unit) + "\"";
	if (!r.source.empty())
		o += ",\"origen\":\"" + esc(r.source) + "\"";
	if (!r.note.empty())
		o += ",\"nota\":\"" + esc(r.note) + "\"";
	return o + "}";
}
static std::string rds(const std::vector<Reading> &v)
{
	std::string o = "[";
	for (size_t i = 0; i < v.size(); i++)
		o += (i ? "," : "") + rd(v[i]);
	return o + "]";
}
static std::string procs(const std::vector<ProcInfo> &v)
{
	std::string o = "[";
	for (size_t i = 0; i < v.size(); i++) {
		auto &p = v[i];
		o += (i ? "," : "") + std::string("{\"pid\":") + std::to_string(p.pid) + ",\"nombre\":\"" + esc(p.name) + "\",\"cpu_pct\":" +
		     num(p.cpu_pct) + ",\"privada_mb\":" + std::to_string(p.private_mb) + ",\"working_set_mb\":" + std::to_string(p.working_mb) +
		     ",\"lectura_bps\":" + std::to_string(p.io_read_bps) + ",\"escritura_bps\":" + std::to_string(p.io_write_bps) +
		     ",\"categoria\":\"" + esc(p.category) + "\",\"protegido\":" + (p.protected_proc ? "true" : "false") + "}";
	}
	return o + "]";
}

std::string to_json(const Snapshot &s, const std::vector<AdapterStatus> &adapters)
{
	std::ostringstream o;
	o << "{\"producto\":\"AI Game Booster\",\"t_ms\":" << s.t_ms;
	o << ",\"cpu\":{\"modelo\":\"" << esc(s.cpu.brand) << "\",\"fabricante\":\"" << esc(s.cpu.vendor) << "\",\"nucleos\":" << s.cpu.cores
	  << ",\"hilos\":" << s.cpu.threads << ",\"paquetes\":" << s.cpu.packages << ",\"frecuencia_nominal_mhz\":" << s.cpu.nominal_mhz
	  << ",\"uso\":" << rd(s.cpu.util) << ",\"frecuencia_efectiva\":" << rd(s.cpu.effective_mhz) << ",\"limite_rendimiento\":"
	  << rd(s.cpu.perf_limit_pct) << ",\"temperatura\":" << rd(s.cpu.temp) << ",\"consumo\":" << rd(s.cpu.power_w)
	  << ",\"zonas_termicas_acpi\":" << rds(s.cpu.thermal_zones) << ",\"por_nucleo\":[";
	for (size_t i = 0; i < s.cpu.per_core.size(); i++)
		o << (i ? "," : "") << "{\"uso\":" << rd(s.cpu.per_core[i].util) << ",\"mhz\":" << rd(s.cpu.per_core[i].mhz) << "}";
	o << "]}";
	o << ",\"memoria\":{\"total_mb\":" << s.mem.total_mb << ",\"usada_mb\":" << s.mem.used_mb << ",\"disponible_mb\":" << s.mem.available_mb
	  << ",\"carga_pct\":" << s.mem.load_pct << ",\"comprometida_mb\":" << s.mem.commit_mb << ",\"limite_comprometida_mb\":"
	  << s.mem.commit_limit_mb << ",\"cache_mb\":" << s.mem.cache_mb << ",\"paginada_kernel_mb\":" << s.mem.paged_pool_mb
	  << ",\"no_paginada_kernel_mb\":" << s.mem.nonpaged_pool_mb << "}";
	o << ",\"gpus\":[";
	for (size_t i = 0; i < s.gpus.size(); i++) {
		auto &g = s.gpus[i];
		o << (i ? "," : "") << "{\"id\":\"" << esc(g.id) << "\",\"modelo\":\"" << esc(g.name) << "\",\"fabricante\":\"" << esc(g.vendor)
		  << "\",\"adaptador\":\"" << esc(g.adapter) << "\",\"arquitectura\":\"" << esc(g.architecture) << "\",\"controlador\":\""
		  << esc(g.driver) << "\",\"vram_total_mb\":" << g.vram_total_mb << ",\"temperatura\":" << rd(g.temp)
		  << ",\"temperatura_memoria\":" << rd(g.temp_mem) << ",\"temperatura_hotspot\":" << rd(g.temp_hotspot) << ",\"uso\":" << rd(g.util)
		  << ",\"frecuencia_nucleo\":" << rd(g.core_mhz) << ",\"frecuencia_memoria\":" << rd(g.mem_mhz) << ",\"vram_usada\":"
		  << rd(g.vram_used_mb) << ",\"consumo\":" << rd(g.power_w) << ",\"limite_potencia\":" << rd(g.power_limit_w)
		  << ",\"limite_potencia_fabrica\":" << rd(g.power_limit_default_w) << ",\"estado_rendimiento\":" << rd(g.perf_state)
		  << ",\"temp_ralentizacion\":" << rd(g.slowdown_temp) << ",\"temp_apagado\":" << rd(g.shutdown_temp)
		  << ",\"ventiladores_pct\":" << rds(g.fan_pct) << ",\"ventiladores_rpm\":" << rds(g.fan_rpm) << ",\"limitaciones\":[";
		for (size_t k = 0; k < g.throttle.size(); k++)
			o << (k ? "," : "") << "\"" << esc(g.throttle[k]) << "\"";
		o << "],\"capacidades\":{";
		bool first = true;
		for (auto &c : g.caps) {
			o << (first ? "" : ",") << "\"" << cap_name(c.first) << "\":\"" << support_name(c.second) << "\"";
			first = false;
		}
		o << "}}";
	}
	o << "],\"procesos_cpu\":" << procs(s.top_cpu) << ",\"procesos_memoria\":" << procs(s.top_mem);
	o << ",\"adaptadores\":[";
	for (size_t i = 0; i < adapters.size(); i++)
		o << (i ? "," : "") << "{\"nombre\":\"" << esc(adapters[i].name) << "\",\"disponible\":" << (adapters[i].available ? "true" : "false")
		  << ",\"estado\":\"" << esc(adapters[i].status) << "\"}";
	o << "],\"avisos\":[";
	for (size_t i = 0; i < s.warnings.size(); i++)
		o << (i ? "," : "") << "\"" << esc(s.warnings[i]) << "\"";
	o << "],\"booster\":{\"cpu_pct\":" << num(s.booster_cpu_pct) << ",\"memoria_mb\":" << s.booster_mem_mb << "}}";
	return o.str();
}

// ------------------------------------------------------------------ registro
std::string log_dir()
{
#ifdef _WIN32
	wchar_t w[MAX_PATH];
	DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", w, MAX_PATH);
	if (n && n < MAX_PATH) {
		std::filesystem::path p = std::filesystem::path(w) / L"AIGameBooster" / L"logs";
		std::error_code ec;
		std::filesystem::create_directories(p, ec);
		return p.u8string();
	}
#endif
	return ".";
}

void log_line(const std::string &level, const std::string &msg)
{
	static std::mutex mx;
	std::lock_guard<std::mutex> lk(mx);
	std::time_t t = std::time(nullptr);
	std::tm tm{};
#ifdef _WIN32
	localtime_s(&tm, &t);
#else
	localtime_r(&t, &tm);
#endif
	char day[16], ts[16];
	std::strftime(day, sizeof day, "%Y%m%d", &tm);
	std::strftime(ts, sizeof ts, "%H:%M:%S", &tm);
	std::filesystem::path p = std::filesystem::u8path(log_dir()) / (std::string("agb-") + day + ".log");
	std::ofstream f(p, std::ios::app | std::ios::binary);
	if (f)
		f << ts << " [" << level << "] " << msg << "\n";
}

} // namespace agb
