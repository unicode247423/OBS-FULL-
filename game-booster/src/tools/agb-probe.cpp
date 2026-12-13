// AI Game Booster — sonda de SOLO LECTURA. Toma muestras durante unos segundos y escribe el JSON de la última,
// más un resumen legible. No cambia nada del sistema (no toca ventiladores, frecuencias, procesos ni servicios).
// Uso: agb-probe.exe [segundos] [archivo.json]
#include "../core/telemetry.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
// si algo falla en un controlador o API, dejar constancia de dónde (módulo y desplazamiento) antes de salir
static LONG WINAPI crash_filter(EXCEPTION_POINTERS *ep)
{
	void *addr = ep->ExceptionRecord->ExceptionAddress;
	HMODULE mod = nullptr;
	char name[MAX_PATH] = "?";
	if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)addr, &mod))
		GetModuleFileNameA(mod, name, MAX_PATH);
	printf("\nFALLO 0x%08lX en %s + 0x%llX\n", (unsigned long)ep->ExceptionRecord->ExceptionCode, name,
	       (unsigned long long)((char *)addr - (char *)mod));
	fflush(stdout);
	return EXCEPTION_EXECUTE_HANDLER;
}
#endif

using namespace agb;

static std::string show(const Reading &r)
{
	if (!r.ok())
		return std::string(status_name(r.status)) + " (" + r.note + ")";
	char b[64];
	if (r.unit == "P")
		snprintf(b, sizeof b, "P%d", (int)r.value);
	else
		snprintf(b, sizeof b, "%.1f %s", r.value, r.unit.c_str());
	return std::string(b) + " [" + r.source + "]";
}

int main(int argc, char **argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0); // sin búfer: si algo falla, lo impreso hasta ahí queda en el informe
#ifdef _WIN32
	SetUnhandledExceptionFilter(crash_filter);
#endif
	if (getenv("AGB_TRACE"))
		agb::set_trace(true);
	int secs = argc > 1 ? atoi(argv[1]) : 3;
	if (secs < 2)
		secs = 2;
	const char *out = argc > 2 ? argv[2] : "agb-probe.json";
	auto t0 = std::chrono::steady_clock::now();
	Telemetry tel;
	double init_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	Snapshot s;
	double sample_ms = 0;
	for (int i = 0; i < secs; i++) {
		std::this_thread::sleep_for(std::chrono::seconds(1));
		auto a = std::chrono::steady_clock::now();
		s = tel.sample(12);
		sample_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
	}
	auto ad = tel.adapters();
	std::ofstream(out, std::ios::binary) << to_json(s, ad);

	printf("AI Game Booster — sonda de solo lectura\n");
	printf("arranque %.0f ms · una muestra completa %.1f ms · el booster usa %.2f %% CPU y %llu MB\n\n", init_ms, sample_ms, s.booster_cpu_pct,
	       (unsigned long long)s.booster_mem_mb);
	printf("CPU: %s (%s) · %u núcleos / %u hilos · nominal %u MHz\n", s.cpu.brand.c_str(), s.cpu.vendor.c_str(), s.cpu.cores, s.cpu.threads,
	       s.cpu.nominal_mhz);
	printf("  uso %s\n  frecuencia efectiva %s\n  límite de rendimiento %s\n  temperatura %s\n", show(s.cpu.util).c_str(),
	       show(s.cpu.effective_mhz).c_str(), show(s.cpu.perf_limit_pct).c_str(), show(s.cpu.temp).c_str());
	for (auto &z : s.cpu.thermal_zones)
		printf("  %s · %s\n", show(z).c_str(), z.note.c_str());
	printf("  por núcleo:");
	for (size_t i = 0; i < s.cpu.per_core.size(); i++)
		printf(" %zu:%.0f%%/%.0fMHz", i, s.cpu.per_core[i].util.value, s.cpu.per_core[i].mhz.value);
	printf("\n\nRAM: %llu MB total · %llu usada · %llu disponible (%u %%) · comprometida %llu/%llu · caché %llu MB\n\n",
	       (unsigned long long)s.mem.total_mb, (unsigned long long)s.mem.used_mb, (unsigned long long)s.mem.available_mb, s.mem.load_pct,
	       (unsigned long long)s.mem.commit_mb, (unsigned long long)s.mem.commit_limit_mb, (unsigned long long)s.mem.cache_mb);
	for (auto &g : s.gpus) {
		printf("GPU: %s · %s · %s · %s\n  id %s · VRAM %llu MB · controlador %s\n", g.name.c_str(), g.vendor.c_str(), g.architecture.c_str(),
		       g.adapter.c_str(), g.id.c_str(), (unsigned long long)g.vram_total_mb, g.driver.c_str());
		printf("  temperatura %s\n  uso %s\n  núcleo %s · memoria %s\n  VRAM usada %s\n  consumo %s · límite %s (fábrica %s)\n  estado %s\n",
		       show(g.temp).c_str(), show(g.util).c_str(), show(g.core_mhz).c_str(), show(g.mem_mhz).c_str(), show(g.vram_used_mb).c_str(),
		       show(g.power_w).c_str(), show(g.power_limit_w).c_str(), show(g.power_limit_default_w).c_str(), show(g.perf_state).c_str());
		printf("  umbrales: ralentización %s · apagado %s\n", show(g.slowdown_temp).c_str(), show(g.shutdown_temp).c_str());
		for (size_t f = 0; f < g.fan_pct.size(); f++)
			printf("  ventilador %zu: %s%s\n", f + 1, show(g.fan_pct[f]).c_str(), f < g.fan_rpm.size() ? (" · " + show(g.fan_rpm[f])).c_str() : "");
		printf("  limitaciones activas:");
		if (!g.throttle_known)
			printf(" (no disponible)");
		for (auto &t : g.throttle)
			printf(" [%s]", t.c_str());
		printf("\n  capacidades:");
		for (auto &c : g.caps)
			printf(" %s=%s;", cap_name(c.first), support_name(c.second));
		printf("\n\n");
	}
	printf("Discos:\n");
	if (s.disks.empty())
		printf("  (ninguno detectado)\n");
	for (auto &d : s.disks) {
		printf("  [%d] %s · %s · bus %s · %llu GB · %s\n", d.index, d.model.c_str(), d.kind.c_str(), d.bus.c_str(),
		       (unsigned long long)d.size_gb, d.letters.empty() ? "sin letra" : d.letters.c_str());
		printf("      temperatura %s", show(d.temp).c_str());
		if (d.temp_warning.ok())
			printf(" · aviso %s", show(d.temp_warning).c_str());
		if (d.temp_critical.ok())
			printf(" · crítica %s", show(d.temp_critical).c_str());
		printf("\n      salud %s%s\n      SMART completo: %s\n      actividad %s\n", d.health.ok() ? d.health_text.c_str() : "",
		       d.health.ok() ? (" [" + d.health.source + "]").c_str() : show(d.health).c_str(), show(d.smart_detail).c_str(),
		       show(d.active_pct).c_str());
	}
	printf("\nVentiladores con lectura:\n");
	for (auto &f : s.fans)
		printf("  %s · %s · %s · RPM %s · %% %s · control: %s (%s)\n", fan_location_name(f.location), f.name.c_str(), f.device_id.c_str(),
		       show(f.rpm).c_str(), show(f.pct).c_str(), support_name(f.control), f.control_note.c_str());
	for (auto &c : s.fan_categories)
		printf("  %s: %s — %s\n", fan_location_name(c.location), status_label(c.status), c.why.c_str());
	printf("\nProcesos con más CPU:\n");
	for (auto &p : s.top_cpu)
		printf("  %-34s pid %-6u %5.1f %%  %6llu MB  %s%s\n", p.name.c_str(), p.pid, p.cpu_pct, (unsigned long long)p.private_mb,
		       p.category.c_str(), p.protected_proc ? " (protegido)" : "");
	printf("Procesos con más memoria privada:\n");
	for (auto &p : s.top_mem)
		printf("  %-34s pid %-6u %6llu MB  %5.1f %%  %s%s\n", p.name.c_str(), p.pid, (unsigned long long)p.private_mb, p.cpu_pct,
		       p.category.c_str(), p.protected_proc ? " (protegido)" : "");
	printf("\nAdaptadores:\n");
	for (auto &a : ad)
		printf("  %-48s %s · %s\n", a.name.c_str(), a.available ? "disponible" : "no disponible", a.status.c_str());
	for (auto &w : s.warnings)
		printf("AVISO: %s\n", w.c_str());
	printf("\nJSON completo: %s · registro: %s\n", out, log_dir().c_str());
	return 0;
}
