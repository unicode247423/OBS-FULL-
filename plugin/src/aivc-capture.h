/* AI Viral Clips — herramientas de captura (GPL-2.0-or-later) */
#pragma once
#include <stdbool.h>
#include <stddef.h>

void aivc_capture_register(void);
void aivc_capture_unload(void);
void aivc_capture_tick(float seconds);
void aivc_capture_set_hide(bool on);
bool aivc_add_youtube(const char *url);
void aivc_optimize_cameras(char *report, size_t len);
void aivc_enhance_mic(char *report, size_t len);
void aivc_play_sound(const char *name);
void aivc_request_save(const char *trigger); /* implementado en aivc-plugin.c */
void aivc_keep_awake(void);
