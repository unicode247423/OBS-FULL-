/* SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
 * Monitor PRO: monitorización de AI Game Booster dentro de la interfaz de OBS (solo lectura). */
#pragma once
#include <obs-frontend-api.h>
#ifdef __cplusplus
extern "C" {
#endif
void pm_init(void);                           /* hilo de telemetría, panel acoplable y opción en Herramientas */
void pm_event(enum obs_frontend_event event); /* barras junto a la vista previa, colocación del panel, salida limpia */
void pm_unload(void);
#ifdef __cplusplus
}
#endif
