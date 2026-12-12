// AI Audio Studio — sonda de SOLO LECTURA del motor de Windows.
// Enumera dispositivos y aplicaciones con audio durante unos segundos y escribe el resultado. No cambia nada:
// no toca volúmenes, silencios ni dispositivos predeterminados.
#include "../../plugin/audio/aas-engine.h"
#include <chrono>
#include <cstdio>
#include <thread>

int main(int argc, char **argv)
{
	int secs = argc > 1 ? atoi(argv[1]) : 3;
	if (secs < 1) secs = 1;
	aas::engine_start();
	float maxpk[256] = {};
	for (int t = 0; t < secs * 20; t++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		auto apps = aas::engine_apps();
		for (size_t i = 0; i < apps.size() && i < 256; i++)
			if (apps[i].peak > maxpk[i]) maxpk[i] = apps[i].peak;
	}
	auto st = aas::engine_status();
	auto devs = aas::engine_devices();
	auto apps = aas::engine_apps();
	printf("AI Audio Studio — sonda (solo lectura)\n");
	printf("motor: %s, enumeraciones %llu, última %.1f ms, lectura de medidores %.3f ms%s%s\n",
	       st.running ? "en marcha" : "PARADO", (unsigned long long)st.refreshes, st.last_refresh_ms, st.meter_tick_ms,
	       st.error.empty() ? "" : ", error: ", st.error.c_str());
	printf("\nDISPOSITIVOS (%zu)\n", devs.size());
	for (auto &d : devs)
		printf("  [%s]%s%s %-50s vol %3.0f%%%s  formato %u ch %u Hz %u bits\n", d.capture ? "entrada" : "salida ",
		       d.default_console ? " [predet.]" : "", d.default_comms ? " [comunic.]" : "", d.name.c_str(), d.volume * 100,
		       d.mute ? " SILENCIADO" : "", d.channels, d.sample_rate, d.bits);
	printf("\nAPLICACIONES CON SESIÓN DE AUDIO (%zu)\n", apps.size());
	for (size_t i = 0; i < apps.size(); i++) {
		auto &a = apps[i];
		printf("  %-32s vol %3.0f%%%s %s pico máx %5.1f%%  sesiones %d  pid", a.name.c_str(), a.volume * 100, a.mute ? " SIL" : "",
		       a.active ? "SONANDO " : "inactiva", (i < 256 ? maxpk[i] : a.peak) * 100, a.sessions);
		for (auto p : a.pids) printf(" %u", p);
		printf("\n      %s\n", a.path.empty() ? a.key.c_str() : a.path.c_str());
	}
	const char *probes[] = {"baja el juego", "sube discord", "el navegador", "la musica", "sonidos del sistema"};
	printf("\nBÚSQUEDA POR PALABRAS (para JARVIS)\n");
	for (auto q : probes) {
		std::string k = aas::engine_find_app(q);
		printf("  «%s» -> %s\n", q, k.empty() ? "(sin coincidencia)" : k.c_str());
	}
	aas::engine_stop();
	return st.running ? 0 : 2;
}
