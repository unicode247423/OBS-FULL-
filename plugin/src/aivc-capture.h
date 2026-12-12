/* SPDX-License-Identifier: GPL-2.0-or-later — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
/* PRO para OBS Studio — herramientas de captura (GPL-2.0-or-later) */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void aivc_capture_register(void);
void aivc_capture_unload(void);
void aivc_capture_tick(float seconds);
void aivc_capture_set_hide(bool on);
bool aivc_capture_get_hide(void);
bool aivc_add_youtube(const char *url);
void aivc_optimize_cameras(char *report, size_t len);
void aivc_enhance_mic(char *report, size_t len);
void aivc_play_sound(const char *name);
void aivc_request_save(const char *trigger); /* implementado en aivc-plugin.c */
void aivc_keep_awake(void);
/* AI Reaction Studio */
char *aivc_shared_path(const char *name);
char *aivc_find_engine(void);
void aivc_mic_levels(float *short_db, float *base_db);
void aivc_reaction_register(void);
void aivc_reaction_unload(void);
void aivc_reaction_tick(void *param, float seconds);
/* Viral Moments Director (aivc-reaction.c / aivc-plugin.c) */
bool aivc_trigger_moment(const char *trigger); /* marcar un momento como si lo hubiera detectado el audio */
bool aivc_reaction_vmd_active(void);
void aivc_reaction_moment_begin(uint64_t t_ns, float level, const char *trigger);
bool aivc_reaction_moment_hold(uint64_t now_ns);
const char *aivc_reaction_moment_close(uint64_t save_ns, const char *clip_dir);
