/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// Prueba del detector de movimientos discretos (Jarvis Hand Control) con manos sintéticas.
#include <cstdio>
#include <cmath>
#include <vector>
#include <string>
#include <functional>
#include "../../vision/src/gestures.hpp"

struct Pose { float cx, cy, scale, ang, curl; }; // curl 0 = mano abierta, 1 = puño
static void make_hand(const Pose &p, float aspect, float out[21][3])
{
	// mano de referencia en «palmas»: muñeca en (0,0), dedos hacia arriba (y negativa)
	float base[21][2] = {{0, 0},
			     {-0.35f, -0.15f}, {-0.6f, -0.35f}, {-0.8f, -0.55f}, {-0.95f, -0.7f},
			     {-0.3f, -0.95f}, {-0.35f, -1.35f}, {-0.37f, -1.6f}, {-0.38f, -1.8f},
			     {0, -1.0f}, {0, -1.45f}, {0, -1.72f}, {0, -1.95f},
			     {0.25f, -0.95f}, {0.28f, -1.35f}, {0.3f, -1.6f}, {0.31f, -1.8f},
			     {0.48f, -0.85f}, {0.55f, -1.15f}, {0.58f, -1.35f}, {0.6f, -1.5f}};
	for (int i = 0; i < 21; i++) {
		float x = base[i][0], y = base[i][1];
		int f = (i - 1) / 4, k = (i - 1) % 4;
		if (i >= 5 && k >= 1) { // doblar dedos hacia la palma
			float mx = base[f * 4 + 1][0], my = base[f * 4 + 1][1];
			x = mx + (x - mx) * (1 - p.curl * 0.9f);
			y = my + (y - my) * (1 - p.curl * 1.6f);
		}
		float a = p.ang * 3.14159265f / 180.f, ca = std::cos(a), sa = std::sin(a);
		float rx = x * ca - y * sa, ry = x * sa + y * ca;
		out[i][0] = p.cx + rx * p.scale / aspect;
		out[i][1] = p.cy + ry * p.scale;
		out[i][2] = 0;
	}
}

static std::vector<std::string> run(const char *name, std::function<Pose(float)> traj, float dur, float fps = 15)
{
	GestureEngine ge;
	ge.cfg.aspect = 16.f / 9.f;
	std::vector<std::string> evs;
	float lm[21][3];
	for (float t = 0; t <= dur; t += 1.0f / fps) {
		Pose p = traj(t);
		make_hand(p, ge.cfg.aspect, lm);
		std::vector<std::pair<int, const float (*)[3]>> d{{0, lm}};
		float sc[1] = {0.9f};
		bool rt[1] = {true};
		ge.update(t, d, sc, rt);
		for (auto &e : ge.out)
			if (e.type >= AIVC_E_MOVE_LEFT)
				evs.push_back(aivc_event_id(e.type));
	}
	std::string all;
	for (auto &e : evs)
		all += e + " ";
	printf("%-44s → %s\n", name, all.empty() ? "(nada)" : all.c_str());
	return evs;
}
static float ease(float t, float a, float b) { return t <= a ? 0 : t >= b ? 1 : 0.5f - 0.5f * std::cos(3.14159265f * (t - a) / (b - a)); }

int main()
{
	const float S = 0.12f; // tamaño de la palma (fracción del alto)
	int fails = 0;
	auto expect = [&](const std::vector<std::string> &got, std::vector<std::string> want) {
		if (got != want) {
			printf("   ✗ esperaba:");
			for (auto &w : want) printf(" %s", w.c_str());
			printf("\n");
			fails++;
		}
	};
	expect(run("pausa + deslizar a la derecha (mano abierta)", [&](float t) { return Pose{0.4f + 0.13f * ease(t, 0.6f, 0.9f), 0.55f, S, 0, 0}; }, 1.8f), {"move_right"});
	expect(run("pausa + subir corto (puño)", [&](float t) { return Pose{0.5f, 0.6f - 0.16f * ease(t, 0.6f, 0.85f), S, 0, 1}; }, 1.6f), {"move_up"});
	expect(run("pausa + bajar (mano medio cerrada)", [&](float t) { return Pose{0.5f, 0.45f + 0.16f * ease(t, 0.6f, 0.9f), S, 0, 0.5f}; }, 1.6f), {"move_down"});
	expect(run("pausa + giro de muñeca 50°", [&](float t) { return Pose{0.5f, 0.55f, S, 50 * ease(t, 0.6f, 0.9f), 0.3f}; }, 1.6f), {"roll_cw"});
	expect(run("pausa + giro de muñeca −50°", [&](float t) { return Pose{0.5f, 0.55f, S, -50 * ease(t, 0.6f, 0.9f), 0.3f}; }, 1.6f), {"roll_ccw"});
	expect(run("pausa + mano hacia la cámara", [&](float t) { return Pose{0.5f, 0.55f, S * (1 + 0.4f * ease(t, 0.6f, 0.9f)), 0, 0}; }, 1.6f), {"push"});
	expect(run("pausa + mano hacia atrás", [&](float t) { return Pose{0.5f, 0.55f, S * (1 - 0.3f * ease(t, 0.6f, 0.9f)), 0, 0}; }, 1.6f), {"pull"});
	expect(run("ida y vuelta (la vuelta no cuenta)", [&](float t) { return Pose{0.4f + 0.13f * ease(t, 0.6f, 0.9f) - 0.13f * ease(t, 1.05f, 1.35f), 0.55f, S, 0, 0}; }, 2.2f), {"move_right"});
	expect(run("dos movimientos con pausa (izq, der)", [&](float t) { return Pose{0.5f - 0.13f * ease(t, 0.6f, 0.9f) + 0.13f * ease(t, 1.9f, 2.2f), 0.55f, S, 0, 0}; }, 3.0f), {"move_left", "move_right"});
	expect(run("juego: vaivén continuo 2 Hz (sin pausas)", [&](float t) { return Pose{0.5f + 0.07f * std::sin(t * 12.57f), 0.6f + 0.02f * std::sin(t * 7.f), S, 8 * std::sin(t * 5.f), 0.6f}; }, 4.0f), {});
	expect(run("deriva lenta de 2 palmas en 2 s", [&](float t) { return Pose{0.4f + 0.13f * (t / 2.5f), 0.55f, S, 0, 0}; }, 2.5f), {});
	expect(run("temblor / microajustes", [&](float t) { return Pose{0.5f + 0.004f * std::sin(t * 31.f), 0.55f + 0.004f * std::cos(t * 23.f), S, 2 * std::sin(t * 9.f), 0}; }, 3.0f), {});
	expect(run("movimiento sin pausa previa (venía moviéndose)", [&](float t) { return Pose{0.3f + 0.1f * t + 0.1f * ease(t, 0.6f, 0.9f), 0.55f, S, 0, 0}; }, 1.4f), {});
	expect(run("a 30 fps: pausa + deslizar a la izquierda", [&](float t) { return Pose{0.6f - 0.13f * ease(t, 0.6f, 0.85f), 0.55f, S, 0, 0}; }, 1.6f, 30), {"move_left"});
	expect(run("pausa + movimiento pequeño (0,5 palmas)", [&](float t) { return Pose{0.45f + 0.03f * ease(t, 0.6f, 0.9f), 0.55f, S, 0, 0}; }, 1.6f), {});
	// falsas alarmas en movimiento natural largo (aleatorio, reproducible)
	auto rnd = [](unsigned &st) { st = st * 1664525u + 1013904223u; return (st >> 8) / 16777216.0f; };
	{
		unsigned st = 7; float ph[6]; for (auto &p : ph) p = rnd(st) * 6.28f;
		auto evs = run("jugar 60 s: ratón/teclado (vaivén irregular)", [&](float t) {
			return Pose{0.5f + 0.04f * std::sin(t * 9.1f + ph[0]) + 0.03f * std::sin(t * 4.3f + ph[1]), 0.68f + 0.02f * std::sin(t * 6.7f + ph[2]), S * (1 + 0.05f * std::sin(t * 3.1f)), 10 * std::sin(t * 2.3f + ph[3]), 0.7f}; }, 60.f);
		printf("   falsas alarmas: %zu en 60 s\n", evs.size());
	}
	{
		auto evs = run("hablar 60 s: gesticular con pausas", [&](float t) {
			float k = std::fmod(t, 4.0f); float act = k < 2.5f ? 1.f : 0.f; // 2,5 s gesticulando, 1,5 s quieto
			return Pose{0.5f + act * (0.05f * std::sin(t * 3.3f) + 0.03f * std::sin(t * 5.9f)), 0.55f + act * 0.04f * std::sin(t * 4.1f), S, act * 12 * std::sin(t * 2.7f), 0.3f}; }, 60.f);
		printf("   falsas alarmas: %zu en 60 s\n", evs.size());
	}
	printf(fails ? "\nFALLOS: %d\n" : "\nTodo correcto\n", fails);
	return fails ? 1 : 0;
}
