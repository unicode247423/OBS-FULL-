/* SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
 * AI Audio Studio · puente entre el plugin en C (aivc-plugin.c, JARVIS) y el módulo de audio en C++. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <obs-frontend-api.h>
#ifdef __cplusplus
extern "C" {
#endif

void aas_init(void);                                   /* registra el filtro, arranca el motor y crea el panel */
void aas_event(enum obs_frontend_event event);         /* eventos de OBS (salida limpia) */
void aas_unload(void);                                 /* para el motor */

/* Acciones de JARVIS (las ejecuta jv_run_extra en el hilo de la interfaz):
 *   app_volume:<palabras>=<valor>   valor: 50%  |  ~+10 / ~-10 (puntos de porcentaje)
 *   app_mute:<palabras>=1|0|t       silenciar, activar, alternar
 *   audio_preset:<fuente OBS>=<id>  aplica un preset de AI Audio Studio al filtro de esa fuente (lo crea si falta)
 *   audio_clip_check                revisa saturación en los canales con AI Audio Studio
 * Devuelve true si la acción era de audio (handled). *ok y why describen el resultado real comprobado. */
bool aas_jarvis_action(const char *act, bool *ok, char *why, size_t why_size);

#ifdef __cplusplus
}
#endif
