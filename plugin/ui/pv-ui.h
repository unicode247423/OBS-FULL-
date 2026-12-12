/* SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
 * PRO Vertical · paneles Qt (pv-ui.cpp), llamados desde el núcleo en C. */
#pragma once
#include <obs-frontend-api.h>
#ifdef __cplusplus
extern "C" {
#endif
void pv_ui_init(void);
void pv_ui_event(enum obs_frontend_event event);
#ifdef __cplusplus
}
#endif
