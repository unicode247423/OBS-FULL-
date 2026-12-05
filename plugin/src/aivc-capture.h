/* AI Viral Clips — herramientas de captura (GPL-2.0-or-later) */
#pragma once
#include <stdbool.h>

void aivc_capture_register(void);
void aivc_capture_unload(void);
void aivc_capture_tick(float seconds);
void aivc_capture_set_hide(bool on);
bool aivc_add_youtube(const char *url);
