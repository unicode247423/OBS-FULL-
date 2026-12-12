/* SPDX-License-Identifier: GPL-2.0-or-later — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
/* PRO para OBS Studio — lienzo vertical 9:16 a la vez que el horizontal (GPL-2.0-or-later) */
#pragma once
#include <obs-frontend-api.h>

void aivc_vcanvas_init(void);
void aivc_vcanvas_unload(void);
void aivc_vcanvas_tick(float seconds);
void aivc_vcanvas_event(enum obs_frontend_event e);
void aivc_vcanvas_command(const char *text); /* «vc_…» separado por tabuladores; se ejecuta en el hilo de la interfaz */
