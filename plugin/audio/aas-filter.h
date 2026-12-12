// SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
// AI Audio Studio · filtro de canal para fuentes de audio de OBS (micrófono, escritorio, juego…).
#pragma once
#include <atomic>
#include <string>
#include <vector>
#include <cstdint>
extern "C" {
#include <obs.h>
}

struct AasMeters { // escritos por el hilo de audio, leídos por el panel
	std::atomic<float> in_peak_db{-150}, out_peak_db{-150}, out_rms_db{-150};
	std::atomic<float> comp_gr_db{0}, lim_gr_db{0}, agc_gain_db{0};
	std::atomic<float> lufs_m{-150}, lufs_s{-150}, lufs_i{-150};
	std::atomic<bool> gate_open{true};
	std::atomic<uint32_t> clip_in_count{0}, clip_out_count{0}, updates{0};
};

struct AasMeterSnap {
	float in_peak_db = -150, out_peak_db = -150, out_rms_db = -150, comp_gr_db = 0, lim_gr_db = 0, agc_gain_db = 0;
	float lufs_m = -150, lufs_s = -150, lufs_i = -150;
	bool gate_open = true;
	uint32_t clip_in = 0, clip_out = 0, updates = 0;
};

struct AasChannelView {
	obs_weak_source_t *filter = nullptr; // referencia débil: el que la recibe la libera (obs_weak_source_release)
	std::string source_name;
	bool enabled = false;
	AasMeterSnap m;
};

void aas_filter_register(void);
std::vector<AasChannelView> aas_filter_list(void);
bool aas_filter_apply_preset(obs_source_t *filter, const char *preset_id);
