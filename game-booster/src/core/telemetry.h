// AI Game Booster — motor de telemetría: reúne CPU, memoria, procesos y GPU en una instantánea.
// Copyright (C) 2026 Nathanael Diaz. Todos los derechos reservados.
// Solo lectura. Un fallo en un motor o adaptador se registra como aviso y no detiene a los demás.
#pragma once
#include "model.h"
#include <memory>
#include <string>
#include <vector>

namespace agb {

class CpuEngine;
class ProcessEngine;
class GpuAdapter;
class StorageEngine;
class SystemFanEngine;

struct AdapterStatus {
	std::string name, status;
	bool available = false;
};

class Telemetry {
public:
	Telemetry();
	~Telemetry();
	Snapshot sample(size_t top_n = 10);
	std::vector<AdapterStatus> adapters() const;

private:
	std::unique_ptr<CpuEngine> cpu_;
	std::unique_ptr<ProcessEngine> procs_;
	std::vector<std::unique_ptr<GpuAdapter>> gpus_;
	std::unique_ptr<StorageEngine> storage_;
	std::unique_ptr<SystemFanEngine> sysfans_;
};

// texto JSON (UTF-8) de una instantánea; lo usan la sonda, el registro y la integración con JARVIS
std::string to_json(const Snapshot &s, const std::vector<AdapterStatus> &adapters);

// registro en %LOCALAPPDATA%\AIGameBooster\logs\agb-AAAAMMDD.log
void log_line(const std::string &level, const std::string &msg);
void set_trace(bool on);           // imprime en la consola cada paso de los motores (diagnóstico)
void trace(const char *step);
std::string log_dir();

} // namespace agb
