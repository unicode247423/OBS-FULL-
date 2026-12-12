/* SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
/* Director en Vivo — lógica de decisión (C puro, sin OBS; se prueba en tests/live).
 * Mientras se graba o se transmite decide qué rol de escena toca, con qué transición, y cuándo
 * pedir un meme, un sonido o un zoom de reacción. Cada decisión trae una razón legible. */
#pragma once
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

typedef enum { LR_NONE = -1, LR_JUEGO = 0, LR_CAMARA, LR_CHARLA, LR_PAUSA, LR_COUNT } live_role;
typedef enum { LP_GAMING = 0, LP_PODCAST, LP_NOTICIAS, LP_CHARLA } live_profile;
typedef enum { LT_NONE = 0, LT_CUT, LT_FADE } live_transition;

static const char *const LIVE_ROLE_NAMES[LR_COUNT] = {"juego", "camara", "charla", "pausa"};
static const char *const LIVE_ROLE_LABELS[LR_COUNT] = {"Juego/Contenido", "Cámara", "Charla", "Pausa"};

typedef struct live_signals {
	bool live;        /* grabando o transmitiendo */
	bool talking;     /* voz del creador por encima de su base */
	float content;    /* audio del juego/contenido sobre su base, 0..1 */
	bool vision;      /* hay datos de la cámara (motor de visión) */
	bool face;        /* cara presente */
	float smile, surprise, anger; /* 0..1 */
	bool peak;        /* pico de emoción del audio (grito, risa fuerte) en este paso */
	float peak_level; /* 0..1 */
} live_signals;

typedef struct live_cfg {
	live_profile profile;
	bool has_role[LR_COUNT];
	bool only_when_live;  /* por defecto true: solo actúa grabando o transmitiendo */
	float min_shot_s;     /* tiempo mínimo de un plano (5) */
	float manual_pause_s; /* se aparta tras un cambio manual (30) */
	float talk_to_cam_s;  /* hablar este tiempo con el contenido tranquilo → Cámara (6) */
	float back_quiet_s;   /* callado este tiempo en Cámara → vuelve (3) */
	float idle_pause_s;   /* sin voz ni cara → Pausa (45) */
	float react_s;        /* reacción a cámara completa tras un pico (4) */
	float meme_cooldown_s, sound_cooldown_s; /* 45 / 20 */
	bool memes, sounds, reactions;
} live_cfg;

typedef struct live_state {
	live_role role;       /* rol en pantalla (LR_NONE si es una escena sin rol) */
	double since;         /* cuándo empezó el plano */
	double manual_until;  /* el creador tomó el control hasta */
	double talk_s, quiet_s, idle_s, busy_s;
	double react_until;
	double last_meme, last_sound;
	bool was_live;
	live_role home;       /* a dónde volver tras una pausa o una reacción */
} live_state;

typedef struct live_decision {
	live_role switch_to;  /* LR_NONE = no cambiar */
	live_transition transition;
	int transition_ms;
	bool meme, sound, zoom;
	char emotion[16];     /* etiqueta de la biblioteca: risa, sorpresa, epico, enojo, saludo… */
	char reason[160];
} live_decision;

static inline void live_cfg_defaults(live_cfg *c)
{
	memset(c, 0, sizeof(*c));
	c->profile = LP_GAMING;
	for (int i = 0; i < LR_COUNT; i++)
		c->has_role[i] = true;
	c->only_when_live = true;
	c->min_shot_s = 5;
	c->manual_pause_s = 30;
	c->talk_to_cam_s = 6;
	c->back_quiet_s = 3;
	c->idle_pause_s = 45;
	c->react_s = 4;
	c->meme_cooldown_s = 45;
	c->sound_cooldown_s = 20;
	c->memes = c->sounds = c->reactions = true;
}

static inline live_role live_default_role(const live_cfg *c)
{
	live_role r = c->profile == LP_GAMING ? LR_JUEGO : c->profile == LP_PODCAST ? LR_CHARLA : LR_CAMARA;
	if (!c->has_role[r]) /* el que exista */
		for (int i = 0; i < LR_COUNT; i++)
			if (i != LR_PAUSA && c->has_role[i])
				return (live_role)i;
	return r;
}

static inline void live_state_init(live_state *s, double now)
{
	memset(s, 0, sizeof(*s));
	s->role = LR_NONE;
	s->since = now;
	s->last_meme = s->last_sound = -1e9;
	s->home = LR_NONE;
}

/* el creador cambió de escena a mano: el Director se aparta */
static inline void live_manual(live_state *s, live_role now_role, double now, const live_cfg *c)
{
	s->role = now_role;
	s->since = now;
	s->manual_until = now + c->manual_pause_s;
	s->react_until = 0;
}

/* el Director cambió la escena (o la escena actual se reconoció al activar) */
static inline void live_applied(live_state *s, live_role r, double now)
{
	s->role = r;
	s->since = now;
}

static inline const char *live_emotion(const live_signals *g)
{
	if (g->vision && g->face) {
		if (g->smile > 0.5f)
			return "risa";
		if (g->surprise > 0.45f)
			return "sorpresa";
		if (g->anger > 0.5f)
			return "enojo";
	}
	if (g->content > 0.55f)
		return "epico";
	return "sorpresa";
}

static inline bool live_try(const live_cfg *c, const live_state *s, live_role to, double now)
{
	return to != LR_NONE && to != s->role && c->has_role[to] && now - s->since >= c->min_shot_s;
}

static inline void live_set(live_decision *d, live_role to, live_transition t, int ms, const char *why)
{
	d->switch_to = to;
	d->transition = t;
	d->transition_ms = ms;
	snprintf(d->reason, sizeof(d->reason), "%s", why);
}

/* Un paso de decisión (cada ~250 ms). dt = segundos desde el paso anterior. */
static inline void live_step(const live_cfg *c, live_state *s, const live_signals *g, double now, double dt, live_decision *d)
{
	memset(d, 0, sizeof(*d));
	d->switch_to = LR_NONE;
	bool active = g->live || !c->only_when_live;
	/* saludo al empezar a grabar o transmitir */
	if (g->live && !s->was_live) {
		s->was_live = true;
		if (c->sounds) {
			d->sound = true;
			snprintf(d->emotion, sizeof(d->emotion), "saludo");
			s->last_sound = now;
			snprintf(d->reason, sizeof(d->reason), "empieza la grabación o la transmisión: saludo");
		}
	}
	if (!g->live)
		s->was_live = false;
	if (!active)
		return;

	/* contadores de señales */
	bool face_known = g->vision;
	bool present = g->talking || (face_known && g->face);
	s->talk_s = g->talking ? s->talk_s + dt : 0;
	s->quiet_s = g->talking ? 0 : s->quiet_s + dt;
	s->idle_s = present || g->content > 0.25f ? 0 : s->idle_s + dt;
	s->busy_s = g->content > 0.6f ? s->busy_s + dt : 0;

	/* picos: meme/sonido/zoom (no dependen del plano; sí de las pausas entre ellos) */
	if (g->peak && s->role != LR_PAUSA) {
		const char *emo = live_emotion(g);
		snprintf(d->emotion, sizeof(d->emotion), "%s", emo);
		if (c->memes && c->profile != LP_NOTICIAS && now - s->last_meme >= c->meme_cooldown_s) {
			d->meme = true;
			s->last_meme = now;
		}
		if (c->sounds && now - s->last_sound >= c->sound_cooldown_s) {
			d->sound = true;
			s->last_sound = now;
		}
		d->zoom = c->reactions;
		snprintf(d->reason, sizeof(d->reason), "pico de emoción (%s, %.0f %%)", emo, g->peak_level * 100);
	}

	if (now < s->manual_until)
		return; /* el creador manda */
	live_role home = live_default_role(c);
	if (s->role == LR_NONE) { /* escena sin rol: no tocar hasta que el creador vuelva a una con rol */
		return;
	}

	/* pausa: nadie habla, no hay cara y el contenido está quieto */
	if (s->role != LR_PAUSA && s->idle_s >= c->idle_pause_s && c->has_role[LR_PAUSA] && now - s->since >= c->min_shot_s) {
		s->home = s->role;
		live_set(d, LR_PAUSA, LT_FADE, 800, "sin voz ni cara y el contenido quieto: pausa");
		return;
	}
	if (s->role == LR_PAUSA) {
		if (present && now - s->since >= 1.0) {
			live_role back = s->home != LR_NONE && s->home != LR_PAUSA ? s->home : home;
			live_set(d, back, LT_FADE, 500, "vuelves: se acaba la pausa");
		}
		return;
	}

	/* reacción: tras un pico con la cara a la vista, plano de cámara un momento */
	if (g->peak && c->reactions && c->profile == LP_GAMING && face_known && g->face && s->role == LR_JUEGO &&
	    c->has_role[LR_CAMARA] && now - s->since >= c->min_shot_s * 0.6) {
		s->react_until = now + c->react_s;
		live_set(d, LR_CAMARA, LT_CUT, 0, "reacción fuerte: corte a tu cámara");
		return;
	}
	if (s->react_until > 0 && now >= s->react_until && s->role == LR_CAMARA) {
		s->react_until = 0;
		if (!g->talking) {
			live_set(d, LR_JUEGO, LT_CUT, 0, "fin de la reacción: vuelta al juego");
			return;
		}
	}
	if (s->react_until > now)
		return;

	switch (c->profile) {
	case LP_GAMING:
		if (s->role == LR_JUEGO && s->talk_s >= c->talk_to_cam_s && g->content < 0.35f && (!face_known || g->face) &&
		    live_try(c, s, LR_CAMARA, now)) {
			char why[160];
			snprintf(why, sizeof(why), "hablas a cámara desde hace %.0f s y el juego está tranquilo", s->talk_s);
			live_set(d, LR_CAMARA, LT_FADE, 400, why);
		} else if (s->role == LR_CAMARA && (s->quiet_s >= c->back_quiet_s || s->busy_s >= 1.5) && live_try(c, s, LR_JUEGO, now)) {
			bool action = s->busy_s >= 1.5;
			live_set(d, LR_JUEGO, action ? LT_CUT : LT_FADE, action ? 0 : 300,
				 action ? "el juego se pone intenso: vuelta al juego" : "dejas de hablar: vuelta al juego");
		} else if (s->role == LR_CHARLA && live_try(c, s, LR_JUEGO, now) && s->quiet_s >= c->back_quiet_s)
			live_set(d, LR_JUEGO, LT_FADE, 300, "vuelta al plano de juego");
		break;
	case LP_PODCAST:
		if (s->role == LR_CHARLA && s->talk_s >= 4 && live_try(c, s, LR_CAMARA, now))
			live_set(d, LR_CAMARA, LT_FADE, 300, "hablas tú: tu plano");
		else if (s->role == LR_CAMARA && s->quiet_s >= c->back_quiet_s && live_try(c, s, LR_CHARLA, now))
			live_set(d, LR_CHARLA, LT_FADE, 300, "habla tu invitado o hay silencio: plano general");
		break;
	case LP_CHARLA:
		if (s->role == LR_CAMARA && g->content > 0.4f && s->quiet_s >= 8 && live_try(c, s, LR_JUEGO, now))
			live_set(d, LR_JUEGO, LT_FADE, 400, "callas y el contenido tiene acción: pantalla");
		else if (s->role == LR_JUEGO && s->talk_s >= 1.5 && live_try(c, s, LR_CAMARA, now))
			live_set(d, LR_CAMARA, LT_FADE, 300, "vuelves a hablar: tu cámara");
		break;
	case LP_NOTICIAS:
		break; /* el presentador manda: solo pausas y lo que pida el creador */
	}
}
