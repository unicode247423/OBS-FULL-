/* SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
 * PRO Vertical · salidas: grabación y transmisión del lienzo vertical con codificadores propios. */
#pragma once
#include <obs.h>
#include <obs-frontend-api.h>

#ifdef __cplusplus
extern "C" {
#endif

struct pv_out_settings {
	int rec_kbps;      /* 0 = calidad constante (CQP/CRF) */
	int str_kbps;
	bool with_main_rec; /* grabar en vertical al pulsar «Iniciar grabación» de OBS */
	bool with_main_str; /* transmitir en vertical al pulsar «Iniciar transmisión» de OBS */
	char server[512];
	bool has_key; /* hay clave guardada (cifrada); la clave nunca sale de aquí */
	char rec_dir[1024]; /* vacío = la carpeta de grabación de OBS */
};

void pv_outputs_init(void);
void pv_outputs_event(enum obs_frontend_event event);
void pv_outputs_shutdown(void); /* para y libera todo (salida de OBS o lienzo soltado) */

void pv_out_get(struct pv_out_settings *s);
void pv_out_set(const struct pv_out_settings *s);
bool pv_out_set_key(const char *key); /* cifrada con DPAPI; "" la borra */

bool pv_rec_start(void);
void pv_rec_stop(void);
bool pv_rec_active(void);
const char *pv_rec_file(void);
bool pv_str_start(void);
void pv_str_stop(void);
bool pv_str_active(void);
uint64_t pv_rec_elapsed_ns(void);
uint64_t pv_str_elapsed_ns(void);
const char *pv_out_message(void); /* último aviso para el creador */
const char *pv_out_encoder(void);

#ifdef __cplusplus
}
#endif
