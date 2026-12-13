// AI Game Booster — históricos de telemetría (hasta 1 hora a 1 muestra/s).
// Copyright (C) 2026 Nathanael Diaz. Todos los derechos reservados.
//
// Las gráficas no leen sensores: piden aquí los puntos que el núcleo ya registró.
// Un dato ausente se guarda como NaN (hueco), nunca como cero. Un dispositivo que desaparece deja de recibir
// puntos: el hueco de tiempo corta la línea (segments()) en vez de unir valores viejos con nuevos.
#pragma once
#include "model.h"
#include <cmath>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace agb {

struct Point {
	uint64_t t_ms;
	double v; // NaN = sin lectura real en esa muestra
};

class History {
public:
	explicit History(uint64_t keep_ms = 3600 * 1000 + 30000) : keep_ms_(keep_ms) {}
	void add(const std::string &key, uint64_t t_ms, double v);
	void add(const std::string &key, uint64_t t_ms, const Reading &r) { add(key, t_ms, r.ok() ? r.value : NAN); }
	// puntos con t >= from_ms
	std::vector<Point> range(const std::string &key, uint64_t from_ms) const;
	// último punto registrado (t = 0 si no hay)
	Point last(const std::string &key) const;
	std::vector<std::string> keys() const;
	size_t size(const std::string &key) const;

	// tramos continuos para dibujar: se corta en cada NaN y en cada salto de tiempo mayor que max_gap_ms
	static std::vector<std::vector<Point>> segments(const std::vector<Point> &pts, uint64_t max_gap_ms);
	// reduce a `buckets` columnas (mín., máx. y media de cada una) para ventanas largas; los NaN no cuentan
	struct Bucket {
		uint64_t t_ms;
		double min, max, avg; // NaN si la columna no tiene datos reales
	};
	static std::vector<Bucket> downsample(const std::vector<Point> &pts, uint64_t from_ms, uint64_t to_ms, int buckets);

	// registra las claves estándar de una instantánea
	void record(const Snapshot &s);

private:
	uint64_t keep_ms_;
	mutable std::mutex mx_;
	std::map<std::string, std::deque<Point>> d_;
};

// claves estándar (las comparten núcleo e interfaz)
std::string key_gpu(const GpuInfo &g, const char *what);      // «gpu:<id>:temp»
std::string key_disk(const DiskInfo &d, const char *what);    // «disk:<n>:temp»
std::string key_fan(const FanInfo &f, const char *what);      // «fan:<device_id>:<nombre>:rpm»

} // namespace agb
