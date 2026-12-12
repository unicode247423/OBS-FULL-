/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
/* Pruebas del Director en Vivo: sesiones simuladas paso a paso (250 ms). cc -std=c11 -I shared/live tests/live/test_live.c */
#include "aivc_live_logic.h"
#include <stdio.h>

static int fails = 0, oks = 0;
#define CHECK(c, m)                                                     \
	do {                                                            \
		if (c) {                                                \
			oks++;                                          \
			printf("  ok   %s\n", m);                       \
		} else {                                                \
			fails++;                                        \
			printf("  FALLA %s (línea %d)\n", m, __LINE__); \
		}                                                       \
	} while (0)

typedef struct {
	live_cfg c;
	live_state s;
	double t;
	int switches;
	double min_shot_seen;
	live_role last_to;
	live_transition last_tr;
	char last_reason[160];
	int memes, sounds, zooms;
	char last_emotion[16];
} sim;

static void sim_init(sim *m, live_profile p, live_role start)
{
	memset(m, 0, sizeof(*m));
	live_cfg_defaults(&m->c);
	m->c.profile = p;
	live_state_init(&m->s, 0);
	live_applied(&m->s, start, 0);
	m->min_shot_seen = 1e9;
	m->last_to = LR_NONE;
}

/* avanza 'secs' con las mismas señales; aplica las decisiones como lo haría el plugin */
static void run(sim *m, double secs, live_signals g)
{
	for (double k = 0; k < secs; k += 0.25) {
		m->t += 0.25;
		live_decision d;
		live_step(&m->c, &m->s, &g, m->t, 0.25, &d);
		g.peak = false; /* un pico dura un paso */
		if (d.meme)
			m->memes++;
		if (d.sound)
			m->sounds++;
		if (d.zoom)
			m->zooms++;
		if (d.emotion[0])
			snprintf(m->last_emotion, sizeof(m->last_emotion), "%s", d.emotion);
		if (d.switch_to != LR_NONE) {
			double shot = m->t - m->s.since;
			if (shot < m->min_shot_seen && m->switches > 0)
				m->min_shot_seen = shot;
			m->switches++;
			m->last_to = d.switch_to;
			m->last_tr = d.transition;
			snprintf(m->last_reason, sizeof(m->last_reason), "%s", d.reason);
			live_applied(&m->s, d.switch_to, m->t);
		}
	}
}

static live_signals S(bool live, bool talk, float content, bool face)
{
	live_signals g = {0};
	g.live = live;
	g.talking = talk;
	g.content = content;
	g.vision = true;
	g.face = face;
	return g;
}

int main(void)
{
	sim m;
	printf("1) Sin grabar ni transmitir no hace nada\n");
	sim_init(&m, LP_GAMING, LR_JUEGO);
	run(&m, 30, S(false, true, 0.1f, true));
	CHECK(m.switches == 0 && m.sounds == 0, "ningún cambio fuera de directo");

	printf("2) Videojuegos: hablar a cámara con el juego tranquilo\n");
	sim_init(&m, LP_GAMING, LR_JUEGO);
	run(&m, 3, S(true, false, 0.2f, true));
	CHECK(m.sounds == 1 && strcmp(m.last_emotion, "saludo") == 0, "saludo al empezar a grabar");
	run(&m, 5, S(true, true, 0.1f, true));
	CHECK(m.switches == 0, "5 s hablando: todavía en Juego");
	run(&m, 2, S(true, true, 0.1f, true));
	CHECK(m.s.role == LR_CAMARA && m.last_tr == LT_FADE, "a los 6 s: fundido a Cámara");
	printf("     razón: %s\n", m.last_reason);
	run(&m, 2, S(true, false, 0.1f, true));
	CHECK(m.s.role == LR_CAMARA, "2 s callado: sigue en Cámara (plano mínimo)");
	run(&m, 2, S(true, false, 0.1f, true));
	CHECK(m.s.role == LR_JUEGO, "callado 3 s y plano mínimo cumplido: vuelta a Juego");
	CHECK(m.min_shot_seen >= m.c.min_shot_s - 0.01, "ningún plano dura menos del mínimo");

	printf("3) Hablar con el juego intenso no quita el juego\n");
	sim_init(&m, LP_GAMING, LR_JUEGO);
	run(&m, 20, S(true, true, 0.8f, true));
	CHECK(m.s.role == LR_JUEGO, "con acción en pantalla se queda en Juego");

	printf("4) Pico de emoción: meme, sonido, zoom y reacción a cámara\n");
	sim_init(&m, LP_GAMING, LR_JUEGO);
	run(&m, 6, S(true, false, 0.3f, true));
	live_signals pk = S(true, true, 0.3f, true);
	pk.peak = true;
	pk.peak_level = 0.8f;
	pk.smile = 0.7f;
	run(&m, 0.25, pk);
	CHECK(m.memes == 1 && m.zooms == 1 && strcmp(m.last_emotion, "risa") == 0, "risa: meme de risa y zoom");
	CHECK(m.s.role == LR_CAMARA && m.last_tr == LT_CUT, "corte a la cámara para la reacción");
	run(&m, 5, S(true, false, 0.3f, true));
	CHECK(m.s.role == LR_JUEGO && m.last_tr == LT_CUT, "a los 4 s, corte de vuelta al juego");
	run(&m, 10, S(true, false, 0.3f, true));
	pk.smile = 0;
	pk.surprise = 0.6f;
	run(&m, 0.25, pk);
	CHECK(m.memes == 1, "segundo pico antes de 45 s: sin meme (mesura)");
	CHECK(m.zooms == 2, "pero sí el zoom");

	printf("5) Cambio manual: el Director se aparta 30 s\n");
	sim_init(&m, LP_GAMING, LR_JUEGO);
	run(&m, 2, S(true, false, 0.1f, true));
	live_manual(&m.s, LR_JUEGO, m.t, &m.c);
	int before = m.switches;
	run(&m, 25, S(true, true, 0.1f, true));
	CHECK(m.switches == before, "25 s hablando tras un cambio manual: no toca la escena");
	run(&m, 10, S(true, true, 0.1f, true));
	CHECK(m.s.role == LR_CAMARA, "pasado el plazo vuelve a dirigir");
	live_manual(&m.s, LR_NONE, m.t, &m.c);
	run(&m, 80, S(true, true, 0.1f, true));
	CHECK(m.s.role == LR_NONE, "en una escena sin rol (p. ej. tu intro) nunca cambia");

	printf("6) Pausa automática y regreso\n");
	sim_init(&m, LP_GAMING, LR_JUEGO);
	run(&m, 44, S(true, false, 0.05f, false));
	CHECK(m.s.role == LR_JUEGO, "44 s sin nadie: aún no");
	run(&m, 2, S(true, false, 0.05f, false));
	CHECK(m.s.role == LR_PAUSA, "45 s sin voz ni cara: Pausa");
	run(&m, 2, S(true, true, 0.05f, true));
	CHECK(m.s.role == LR_JUEGO, "vuelves: de Pausa al plano de antes");

	printf("7) Podcast y charla\n");
	sim_init(&m, LP_PODCAST, LR_CHARLA);
	run(&m, 6, S(true, true, 0.0f, true));
	CHECK(m.s.role == LR_CAMARA, "podcast: hablas 4 s → tu plano");
	run(&m, 6, S(true, false, 0.0f, true));
	CHECK(m.s.role == LR_CHARLA, "podcast: callas → plano general");
	sim_init(&m, LP_CHARLA, LR_CAMARA);
	run(&m, 10, S(true, false, 0.6f, true));
	CHECK(m.s.role == LR_JUEGO, "charla: callas y hay acción → pantalla");
	run(&m, 6, S(true, true, 0.6f, true));
	CHECK(m.s.role == LR_CAMARA, "charla: vuelves a hablar → cámara");

	printf("8) Roles que no existen no se usan\n");
	sim_init(&m, LP_GAMING, LR_JUEGO);
	m.c.has_role[LR_CAMARA] = false;
	run(&m, 20, S(true, true, 0.1f, true));
	CHECK(m.s.role == LR_JUEGO, "sin escena de Cámara asignada se queda en Juego");
	m.c.has_role[LR_PAUSA] = false;
	run(&m, 60, S(true, false, 0.0f, false));
	CHECK(m.s.role == LR_JUEGO, "sin escena de Pausa no pausa");

	printf("9) Sin motor de visión (solo audio)\n");
	sim_init(&m, LP_GAMING, LR_JUEGO);
	live_signals na = S(true, true, 0.1f, false);
	na.vision = false;
	run(&m, 8, na);
	CHECK(m.s.role == LR_CAMARA, "la voz basta para pasar a Cámara");

	printf("%s (%d ok, %d fallos)\n", fails ? "HAY FALLOS" : "Todo correcto", oks, fails);
	return fails ? 1 : 0;
}
