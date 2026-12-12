/* SPDX-License-Identifier: GPL-2.0-or-later — PRO para OBS Studio (Nathanael Diaz)
 * PRO Vertical: segundo lienzo de OBS (1080x1920) a la vez que el principal, dentro del mismo plugin.
 * Motor en C. Los paneles Qt (pv-ui.cpp) y el resto del plugin lo usan solo a través de estas funciones. */
#pragma once
#include <obs.h>
#include <obs-frontend-api.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PV_CANVAS_NAME "PRO Vertical"

void pv_core_init(void);
void pv_core_event(enum obs_frontend_event event);
void pv_core_unload(void);

bool pv_enabled(void);            /* el creador lo activó */
void pv_set_enabled(bool on);     /* activa/desactiva (no borra escenas) */
bool pv_ready(void);              /* lienzo conectado y con vídeo */
const char *pv_status_text(void); /* motivo si no está listo */
obs_canvas_t *pv_canvas(void);    /* referencia prestada; válida en el hilo de la interfaz */
void pv_canvas_size(uint32_t *w, uint32_t *h);
uint64_t pv_revision(void); /* sube con cada cambio de escenas, fuentes o transición: la interfaz se refresca */
void pv_touch(void);

/* escenas */
typedef bool (*pv_scene_enum_cb)(void *param, obs_source_t *scene);
void pv_enum_scenes(pv_scene_enum_cb cb, void *param);
obs_source_t *pv_scene_source(const char *name); /* prestada */
const char *pv_current_scene(void);
bool pv_switch_scene(const char *name, bool animate);
bool pv_add_scene(const char *name); /* crea y cambia a ella */
bool pv_remove_scene(const char *name);
bool pv_rename_scene(const char *from, const char *to);

/* fuentes */
obs_sceneitem_t *pv_add_source(const char *scene, obs_source_t *src, const char *layout);
void pv_layout(obs_sceneitem_t *item, const char *how); /* fill fit top bottom top3 bottom23 center pip_tl pip_tr pip_bl pip_br reset */

/* transición propia del lienzo vertical */
const char *pv_transition_id(void);
int pv_transition_ms(void);
bool pv_set_transition(const char *id, int ms);
obs_source_t *pv_transition(void); /* prestada */

/* escenas enlazadas: cuando cambia la escena principal (a mano, Director en Vivo o JARVIS), el vertical la sigue */
const char *pv_link_get(const char *main_scene); /* "" si no hay enlace */
void pv_link_set(const char *main_scene, const char *vertical_scene);
bool pv_follow_names(void);
void pv_set_follow_names(bool on);

#ifdef __cplusplus
}
#endif
