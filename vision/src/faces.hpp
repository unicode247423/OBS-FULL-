/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — rostro (libfacedetection, BSD-3, ya incluida en el motor) y expresión facial
// (MobileFaceNet de opencv_zoo, Apache 2.0: enfado, asco, miedo, alegría, neutral, tristeza, sorpresa).
// También analiza el contenido (qué esquinas tienen rostros, texto o detalle) para no taparlo con la cámara.
#pragma once
#include <cmath>
#include <vector>
#include "facedetectcnn.h"
#include "hands.hpp"

struct FaceDet {
	bool found = false;
	float x, y, w, h; // píxeles
	float lm[5][2];
	int conf = 0;
};

static bool cpu_avx2()
{
#if defined(__GNUC__)
	return __builtin_cpu_supports("avx2");
#else
	return true;
#endif
}

// imagen RGB → BGR reducida a ancho W (libfacedetection trabaja en BGR)
static std::vector<uint8_t> to_bgr_small(const Img &im, int W, int &oh, float &scale)
{
	scale = (float)im.w / W;
	oh = std::max(1, (int)std::lround(im.h / scale));
	std::vector<uint8_t> out((size_t)W * oh * 3);
	for (int y = 0; y < oh; y++)
		for (int x = 0; x < W; x++) {
			float rgb[3];
			sample_rgb(im, (x + 0.5f) * scale, (y + 0.5f) * scale, rgb);
			uint8_t *o = &out[((size_t)y * W + x) * 3];
			o[0] = (uint8_t)rgb[2];
			o[1] = (uint8_t)rgb[1];
			o[2] = (uint8_t)rgb[0];
		}
	return out;
}

static std::vector<FaceDet> detect_faces(const Img &im, int W = 320, int min_conf = 70)
{
	std::vector<FaceDet> res;
	if (!cpu_avx2() || im.w < 16)
		return res;
	int oh;
	float sc;
	std::vector<uint8_t> bgr = to_bgr_small(im, W, oh, sc);
	static thread_local std::vector<unsigned char> buf(FACEDETECTION_RESULT_BUFFER_SIZE);
	int *r = facedetect_cnn(buf.data(), bgr.data(), W, oh, W * 3);
	int n = r ? *r : 0;
	for (int k = 0; k < n; k++) {
		short *p = ((short *)(r + 1)) + FACEDETECTION_RESULT_STRIDE_SHORTS * k;
		if (p[0] < min_conf || p[3] < 8)
			continue;
		FaceDet f;
		f.found = true;
		f.conf = p[0];
		f.x = p[1] * sc, f.y = p[2] * sc, f.w = p[3] * sc, f.h = p[4] * sc;
		for (int i = 0; i < 5; i++) {
			f.lm[i][0] = p[5 + 2 * i] * sc;
			f.lm[i][1] = p[6 + 2 * i] * sc;
		}
		res.push_back(f);
	}
	std::sort(res.begin(), res.end(), [](const FaceDet &a, const FaceDet &b) { return a.w * a.h > b.w * b.h; });
	return res;
}

// Semejanza (escala+giro+traslación) por mínimos cuadrados: plantilla 112x112 ← 5 puntos del rostro
static Affine similarity_to_template(const float lm[5][2])
{
	static const float T[5][2] = {{38.2946f, 51.6963f}, {73.5318f, 51.5014f}, {56.0252f, 71.7366f}, {41.5493f, 92.3655f}, {70.7299f, 92.2041f}};
	// resolver img = s·R·tpl + t  →  x = a·u − b·v + c ; y = b·u + a·v + d
	double su = 0, sv = 0, sx = 0, sy = 0;
	for (int i = 0; i < 5; i++)
		su += T[i][0], sv += T[i][1], sx += lm[i][0], sy += lm[i][1];
	su /= 5, sv /= 5, sx /= 5, sy /= 5;
	double num_a = 0, num_b = 0, den = 0;
	for (int i = 0; i < 5; i++) {
		double u = T[i][0] - su, v = T[i][1] - sv, x = lm[i][0] - sx, y = lm[i][1] - sy;
		num_a += u * x + v * y;
		num_b += u * y - v * x;
		den += u * u + v * v;
	}
	double a = den > 0 ? num_a / den : 1, b = den > 0 ? num_b / den : 0;
	Affine M;
	M.a = (float)a, M.b = (float)-b, M.c = (float)(sx - (a * su - b * sv));
	M.d = (float)b, M.e = (float)a, M.f = (float)(sy - (b * su + a * sv));
	return M;
}

struct Expression {
	OrtModel m;
	std::vector<float> buf;
	// probabilidades: angry, disgust, fearful, happy, neutral, sad, surprised
	bool run(const Img &im, const FaceDet &f, float probs[7])
	{
		const int N = 112;
		Affine M = similarity_to_template(f.lm);
		buf.resize((size_t)3 * N * N);
		for (int v = 0; v < N; v++)
			for (int u = 0; u < N; u++) {
				float x, y, rgb[3];
				M.map(u + 0.5f, v + 0.5f, x, y);
				sample_rgb(im, x, y, rgb);
				for (int c = 0; c < 3; c++)
					buf[(size_t)c * N * N + v * N + u] = (rgb[c] / 255.f - 0.5f) / 0.5f; // NCHW, RGB
			}
		std::vector<std::vector<float>> outs;
		if (!m.run(buf, {1, 3, N, N}, outs) || outs.empty() || outs[0].size() < 7)
			return false;
		float mx = -1e9, sum = 0;
		for (int i = 0; i < 7; i++)
			mx = std::max(mx, outs[0][i]);
		for (int i = 0; i < 7; i++)
			sum += probs[i] = std::exp(outs[0][i] - mx);
		for (int i = 0; i < 7; i++)
			probs[i] /= sum;
		return true;
	}
};

// Importancia de cada esquina del contenido (TL, TR, BL, BR): detalle (bordes), texto (bordes horizontales
// finos y densos) y rostros. La cámara debería ir a la esquina menos importante.
static void content_corners(const Img &im, float busy[4], float face_box[4])
{
	int W = im.w, H = im.h;
	std::vector<float> g((size_t)W * H, 0.f);
	for (int y = 1; y < H - 1; y++)
		for (int x = 1; x < W - 1; x++) {
			auto lum = [&](int xx, int yy) {
				const uint8_t *p = im.at(xx, yy);
				return 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2];
			};
			float gx = lum(x + 1, y) - lum(x - 1, y), gy = lum(x, y + 1) - lum(x, y - 1);
			g[(size_t)y * W + x] = std::min(255.f, std::fabs(gx) + std::fabs(gy));
		}
	auto region = [&](int x0, int y0, int x1, int y1) {
		double s = 0, strong = 0;
		long n = 0;
		for (int y = y0; y < y1; y++)
			for (int x = x0; x < x1; x++) {
				float v = g[(size_t)y * W + x];
				s += v;
				strong += v > 60;
				n++;
			}
		if (!n)
			return 0.f;
		float mean = (float)(s / n) / 40.f, dens = (float)(strong / n) / 0.12f; // ~1 = mucho detalle / texto
		return std::min(1.f, 0.5f * mean + 0.5f * dens);
	};
	int cw = W * 32 / 100, ch = H * 34 / 100;
	busy[0] = region(0, 0, cw, ch);
	busy[1] = region(W - cw, 0, W, ch);
	busy[2] = region(0, H - ch, cw, H);
	busy[3] = region(W - cw, H - ch, W, H);
	for (int i = 0; i < 4; i++)
		face_box[i] = 0;
	auto faces = detect_faces(im, std::min(320, W), 75);
	if (!faces.empty()) {
		const FaceDet &f = faces[0];
		face_box[0] = f.x / W, face_box[1] = f.y / H, face_box[2] = (f.x + f.w) / W, face_box[3] = (f.y + f.h) / H;
		float fx = (f.x + f.w / 2) / W, fy = (f.y + f.h / 2) / H;
		int c = (fx > 0.5f) + 2 * (fy > 0.5f);
		busy[c] = std::min(1.f, busy[c] + 0.6f); // un rostro en el contenido pesa mucho
	}
}
