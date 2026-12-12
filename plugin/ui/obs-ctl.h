/* SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
 * JARVIS · control total de OBS (canal JSON ancho). */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* ejecuta la orden JSON en el hilo de la interfaz de OBS y deja el resultado en
 * %LOCALAPPDATA%\AIViralClips\obsctl-<req>.json */
void obsctl_queue(const char *json, uint32_t req);
#ifdef __cplusplus
}
#endif
