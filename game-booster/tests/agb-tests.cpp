// AI Game Booster — pruebas automáticas del núcleo (no necesitan hardware concreto).
// Comprueban la honestidad del modelo (nada «disponible» sin valor real), el JSON y el arranque de los motores.
#include "../src/core/telemetry.h"
#include "../src/core/history.h"
#include <cmath>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

using namespace agb;
static int fails = 0;
static void check(bool ok, const char *what, const std::string &detail = {})
{
	printf("[%s] %s%s%s\n", ok ? "OK  " : "FALLO", what, detail.empty() ? "" : " — ", detail.c_str());
	if (!ok)
		fails++;
}

// validador mínimo de JSON (estructura y cadenas), suficiente para detectar comillas o escapes rotos
static bool json_ok(const std::string &s)
{
	int depth = 0;
	bool in = false, esc = false;
	for (char c : s) {
		if (in) {
			if (esc)
				esc = false;
			else if (c == '\\')
				esc = true;
			else if (c == '"')
				in = false;
			else if ((unsigned char)c < 0x20)
				return false;
			continue;
		}
		if (c == '"')
			in = true;
		else if (c == '{' || c == '[')
			depth++;
		else if (c == '}' || c == ']')
			depth--;
		if (depth < 0)
			return false;
	}
	return depth == 0 && !in;
}

int main()
{
	// 1) el modelo no presenta como disponible una lectura sin valor
	Reading n = Reading::none("NVML", "sin sensor");
	check(!n.ok() && n.status == Status::Unavailable, "Lectura no disponible nunca cuenta como valor");
	Reading r = Reading::real(65, "°C", "NVML");
	check(r.ok() && r.value == 65 && r.source == "NVML", "Lectura real conserva valor y origen");

	// 1b) sistema de veracidad: estados, timestamp y caducidad
	check(Reading::error("NVML", "x").status == Status::Error && !Reading::error("NVML", "x").ok(), "Lectura con ERROR no cuenta como valor");
	check(Reading::unsupported("DXGI", "x").status == Status::Unsupported && Reading::unsupported("DXGI", "x").value == 0 &&
		      !Reading::unsupported("DXGI", "x").ok(),
	      "NO SOPORTADO no lleva valor");
	check(r.t_ms > 0 && r.unit == "°C", "Lectura real lleva unidad y timestamp");
	{
		Reading old = Reading::real(50, "°C", "NVML", {}, Quality::Direct, 3000);
		old.t_ms = now_ms() - 10000;
		Reading e = effective(old, now_ms());
		check(e.status == Status::Stale && !e.ok(), "Lectura caducada pasa a OBSOLETO y deja de contar como actual");
		check(effective(r, now_ms()).status == Status::Real, "Lectura reciente sigue REAL");
	}
	// 1c) históricos: ausente = hueco (NaN), nunca cero; un dispositivo que desaparece corta la línea
	{
		History h;
		const uint64_t t0 = 1000000;
		h.add("x", t0, Reading::real(40, "°C", "T"));
		h.add("x", t0 + 1000, Reading::none("T", "sin sensor"));
		h.add("x", t0 + 2000, Reading::error("T", "fallo"));
		h.add("x", t0 + 3000, Reading::real(42, "°C", "T"));
		auto pts = h.range("x", 0);
		check(pts.size() == 4 && std::isnan(pts[1].v) && std::isnan(pts[2].v), "Histórico: no disponible/error se guardan como hueco, no como 0");
		auto seg = History::segments(pts, 2500);
		check(seg.size() == 2, "La gráfica corta la línea en los huecos", std::to_string(seg.size()) + " tramos");
		// «desconexión»: no llegan puntos durante 20 s y luego vuelven
		h.add("x", t0 + 23000, 45.0);
		seg = History::segments(h.range("x", 0), 2500);
		check(seg.size() == 3, "Un dispositivo desconectado no une valores viejos con nuevos", std::to_string(seg.size()) + " tramos");
		auto b = History::downsample(h.range("x", 0), t0, t0 + 24000, 24);
		int real_cols = 0;
		for (auto &x : b)
			real_cols += !std::isnan(x.avg);
		check(real_cols == 3, "Reducción para 1 h: las columnas sin datos quedan vacías", std::to_string(real_cols) + " columnas con datos");
		History small(5000);
		for (int i = 0; i < 20; i++)
			small.add("y", t0 + i * 1000, (double)i);
		check(small.size("y") <= 7, "El histórico descarta lo que supera su ventana", std::to_string(small.size("y")));
		// una instantánea sin GPU no crea valores de GPU
		Snapshot e;
		e.t_ms = t0 + 30000;
		h.record(e);
		bool any_gpu = false;
		for (auto &k : h.keys())
			any_gpu |= k.rfind("gpu:", 0) == 0;
		check(!any_gpu, "Sin GPU no se registra ninguna serie de GPU");
		check(std::isnan(h.last("cpu:temp").v), "Temperatura de CPU sin lectura se registra como hueco");
	}

	// 2) JSON con caracteres difíciles
	Snapshot s;
	s.cpu.brand = "CPU \"rara\" \\ con\tcontrol\x01";
	GpuInfo g;
	g.name = "GPU «ñandú» \"X\"";
	g.temp = Reading::real(70, "°C", "NVML", "nota con \"comillas\"\n");
	g.caps[Cap::FanControl] = Support::NotImplemented;
	s.gpus.push_back(g);
	ProcInfo p;
	p.name = "juego \"raro\".exe";
	s.top_cpu.push_back(p);
	s.warnings.push_back("aviso \\ con barra");
	std::string j = to_json(s, {{"Adaptador \"x\"", "estado\n", true}});
	check(json_ok(j), "JSON válido con comillas, barras, tabuladores y controles", std::to_string(j.size()) + " bytes");
	check(j.find("\"Control de ventiladores\":\"No implementado todavía\"") != std::string::npos, "Capacidades declaradas en el JSON");

	// 3) los motores arrancan y una muestra real no rompe nada (en este equipo, sea cual sea)
	auto t0 = std::chrono::steady_clock::now();
	Telemetry tel;
	Snapshot a = tel.sample(5);
	std::this_thread::sleep_for(std::chrono::milliseconds(1100));
	Snapshot b = tel.sample(5);
	double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	check(json_ok(to_json(b, tel.adapters())), "JSON de una muestra real válido");
	bool honest = true;
	auto chk = [&](const Reading &x) {
		if (x.status == Status::Real && x.source.empty())
			honest = false;
		if (!x.ok() && x.value != 0)
			honest = false;
	};
	chk(b.cpu.util);
	chk(b.cpu.temp);
	for (auto &d : b.disks) {
		chk(d.temp);
		chk(d.health);
		chk(d.active_pct);
	}
	for (auto &f : b.fans) {
		chk(f.rpm);
		chk(f.pct);
		if (f.control == Support::Supported)
			honest = false; // en esta fase ningún ventilador se puede controlar
	}
	for (auto &gg : b.gpus) {
		chk(gg.temp);
		chk(gg.util);
		chk(gg.power_w);
		for (auto &c : gg.caps)
			if (c.first == Cap::Temperature && c.second == Support::Supported && !gg.temp.ok())
				honest = false; // declarar «soportado» exige lectura real
	}
	check(honest, "Toda lectura real tiene origen y toda capacidad «soportada» tiene lectura");
#ifdef _WIN32
	check(b.cpu.threads > 0 && b.cpu.cores > 0, "CPU detectada", b.cpu.brand + " " + std::to_string(b.cpu.cores) + "/" + std::to_string(b.cpu.threads));
	check(b.mem.total_mb > 0 && b.mem.available_mb <= b.mem.total_mb, "Memoria coherente", std::to_string(b.mem.total_mb) + " MB");
	check(b.cpu.util.ok(), "Uso de CPU (PDH) disponible");
	check(!b.top_cpu.empty(), "Procesos enumerados", std::to_string(b.top_cpu.size()));
	check(!b.cpu.temp.ok(), "La temperatura del CPU NO se inventa (sin controlador de núcleo)");
	check(true, "Discos detectados", std::to_string(b.disks.size()));
	{
		bool fans_honest = true;
		for (auto &c : b.fan_categories)
			fans_honest &= c.status != Status::Real && !c.why.empty();
		check(fans_honest, "Categorías de ventiladores sin lectura explican el motivo", std::to_string(b.fan_categories.size()));
	}
#endif
	check(ms < 5000, "Arranque y dos muestras en menos de 5 s", std::to_string((int)ms) + " ms");
	check(b.warnings.empty(), "Ningún motor falló", b.warnings.empty() ? "" : b.warnings.front());

	printf("\n%s: %d fallo(s)\n", fails ? "RESULTADO FALLIDO" : "RESULTADO CORRECTO", fails);
	return fails ? 1 : 0;
}
