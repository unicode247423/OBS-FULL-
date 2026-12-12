/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — detección inteligente de momentos (v0.3)
// Busca varios tipos de contenido y ajusta la duración a cada uno (10 s – 4 min):
//   risas · pelea/escándalo · consejo/frase · baile · momento épico
// Señales: energía, risa (modulación rítmica de 4–7 Hz + "jaja"), música (pulso estable),
// movimiento de la imagen, ritmo de habla, léxico en español/inglés y estructura de frases.
// Todo es heurístico y explicable; no promete visualizaciones.
#pragma once

struct Sentence {
	double a, b;
	std::string text;
	int nw;
};

static std::vector<Sentence> build_sentences(const std::vector<Word> &words)
{
	std::vector<Sentence> out;
	Sentence cur{0, 0, "", 0};
	for (size_t i = 0; i < words.size(); i++) {
		auto &w = words[i];
		std::string t = trim(w.text);
		if (t.empty())
			continue;
		bool gap = cur.nw && w.start - cur.b > 1.2;
		if (gap) {
			out.push_back(cur);
			cur = {0, 0, "", 0};
		}
		if (!cur.nw)
			cur.a = w.start;
		cur.text += (cur.text.empty() ? "" : " ") + t;
		cur.b = w.end;
		cur.nw++;
		char last = t.back();
		if (last == '.' || last == '?' || last == '!' || cur.nw >= 40) {
			out.push_back(cur);
			cur = {0, 0, "", 0};
		}
	}
	if (cur.nw)
		out.push_back(cur);
	return out;
}

static int lex_hits(const std::string &text, const std::vector<std::string> &lex)
{
	std::string t = " " + lower(text) + " ";
	int n = 0;
	for (auto &k : lex) {
		size_t p = 0;
		while ((p = t.find(k, p)) != std::string::npos) {
			n++;
			p += k.size();
		}
	}
	return n;
}

static const std::vector<std::string> LEX_LAUGH = {"jaja", "jeje", "jiji", "haha", "jsjs", "risas", "(risa", "[risa", "lol", "jajaj", "ajaja"};
static const std::vector<std::string> LEX_CONFLICT = {
	"cállate", "callate", "respeta", "respétame", "mentira", "mentiroso", "mentirosa", "no me hables", "qué te pasa",
	"que te pasa", "estás loco", "estas loco", "estás loca", "basta", "vete", "fuera de aquí", "no me grites",
	"cómo que", "eso es mentira", "falso", "falsa", "tú no", "a mí no", "me da igual", "no te metas", "déjame",
	"dejame", "idiota", "estúpido", "estupido", "imbécil", "maldito", "maldita", "coño", "carajo", "mierda",
	"diablo", "qué te crees", "que te crees", "quién te crees", "pelea", "problema", "shut up", "liar", "what's your problem",
	"stop it", "don't talk", "fight"};
static const std::vector<std::string> LEX_ADVICE = {
	"tienes que", "hay que", "nunca ", "siempre ", "la vida", "el secreto", "la clave", "aprende", "aprendí", "consejo",
	"si quieres", "lo importante", "el éxito", "exito", "disciplina", "sueños", "no te rindas", "cree en", "la verdad es",
	"yo pienso", "en la vida", "lección", "leccion", "el problema es", "lo que pasa es", "te voy a decir", "escúchame",
	"escuchame", "la gente", "dinero", "familia", "respeto", "humildad", "trabaja", "dios", "valor", "you have to",
	"the key", "never ", "always ", "life ", "success", "the truth", "the secret", "listen", "lesson"};
static const std::vector<std::string> LEX_EPIC = {"no puede ser", "increíble", "increible", "qué fue eso", "vamos",
						  "dale", "wow", "dios mío", "dios mio", "mira eso", "oh my god",
						  "let's go", "no way", "brutal", "épico", "epico", "golazo"};

struct Features {
	std::vector<double> e;      // dB por 100 ms
	std::vector<double> laugh;  // 0..1 por 100 ms
	std::vector<double> music;  // 0..1 por 100 ms
	std::vector<double> motion; // 0..1 por 100 ms
	std::vector<double> wps;    // palabras por segundo (ventana 3 s) por 100 ms
};

static std::vector<double> smooth_v(const std::vector<double> &v, int half)
{
	std::vector<double> o(v.size(), 0.0), pre(v.size() + 1, 0.0);
	for (size_t i = 0; i < v.size(); i++)
		pre[i + 1] = pre[i] + v[i];
	for (size_t i = 0; i < v.size(); i++) {
		size_t a = i >= (size_t)half ? i - half : 0, b = std::min(v.size(), i + half + 1);
		o[i] = (pre[b] - pre[a]) / std::max<size_t>(1, b - a);
	}
	return o;
}

// risa y música a partir de la envolvente de 20 ms
static void audio_rhythm(const std::vector<float> &pcm, int rate, size_t n100, std::vector<double> &laugh,
			 std::vector<double> &music)
{
	int hop = std::max(1, rate / 50); // 20 ms
	size_t ne = pcm.size() / hop;
	std::vector<double> env(ne, 0.0), onset(ne, 0.0);
	for (size_t i = 0; i < ne; i++) {
		double s = 0;
		for (int k = 0; k < hop; k++) {
			double x = pcm[i * hop + k];
			s += x * x;
		}
		env[i] = std::sqrt(s / hop);
	}
	for (size_t i = 1; i < ne; i++)
		onset[i] = std::max(0.0, env[i] - env[i - 1]);
	auto acorr = [&](const std::vector<double> &x, long c, int half, int lag0, int lag1) {
		long a = c - half, b = c + half;
		if (a < 0 || b + lag1 >= (long)x.size())
			return 0.0;
		double mean = 0;
		for (long i = a; i < b; i++)
			mean += x[i];
		mean /= (b - a);
		double den = 0;
		for (long i = a; i < b; i++)
			den += (x[i] - mean) * (x[i] - mean);
		if (den < 1e-12)
			return 0.0;
		double best = 0;
		for (int L = lag0; L <= lag1; L++) {
			double num = 0;
			for (long i = a; i < b; i++)
				num += (x[i] - mean) * (x[i + L] - mean);
			best = std::max(best, num / den);
		}
		return best;
	};
	laugh.assign(n100, 0.0);
	music.assign(n100, 0.0);
	for (size_t i = 0; i < n100; i++) {
		long c = (long)(i * 5); // 100 ms = 5 tramos de 20 ms
		// risa: ráfagas muy regulares a 4–7 Hz (lag 140–240 ms) durante ~1,5 s
		laugh[i] = std::clamp((acorr(env, c, 38, 7, 12) - 0.30) / 0.45, 0.0, 1.0);
		// música: pulso estable a 80–180 BPM (lag 0,33–0,75 s) durante ~6 s
		if (i % 5 == 0)
			music[i] = std::clamp((acorr(onset, c, 150, 17, 37) - 0.15) / 0.35, 0.0, 1.0);
		else
			music[i] = music[i - i % 5];
	}
}

// movimiento normalizado (0..1); opcionalmente movimiento sin normalizar (0..255) y brillo medio por 100 ms
static std::vector<double> video_motion(const fs::path &ffmpeg, const fs::path &in, double duration, const fs::path &work,
					size_t n100, std::vector<double> *raw_out = nullptr, std::vector<double> *luma_out = nullptr)
{
	std::vector<double> m(n100, 0.0);
	fs::path raw = work / "motion.raw";
	const int MW = 96, MH = 54;
	if (run(ffmpeg, {"-y", "-hide_banner", "-loglevel", "error", "-i", path_utf8(in), "-an", "-vf", "fps=4,scale=96:54",
			 "-pix_fmt", "gray", "-f", "rawvideo", path_utf8(raw)},
		{}, work / "ffmpeg_motion.log") != 0)
		return m;
	std::string d = read_file(raw);
	std::error_code ec;
	fs::remove(raw, ec);
	size_t fsz = MW * MH, nf = d.size() / fsz;
	std::vector<double> diff(nf, 0.0);
	for (size_t f = 1; f < nf; f++) {
		double s = 0;
		for (size_t k = 0; k < fsz; k++)
			s += std::abs((int)(unsigned char)d[f * fsz + k] - (int)(unsigned char)d[(f - 1) * fsz + k]);
		diff[f] = s / fsz;
	}
	if (raw_out || luma_out) {
		std::vector<double> lum(nf, 0.0);
		for (size_t f = 0; f < nf; f++) {
			double s = 0;
			for (size_t k = 0; k < fsz; k++)
				s += (unsigned char)d[f * fsz + k];
			lum[f] = s / fsz;
		}
		if (raw_out)
			raw_out->assign(n100, 0.0);
		if (luma_out)
			luma_out->assign(n100, 0.0);
		for (size_t i = 0; i < n100 && nf; i++) {
			size_t f = std::min(nf - 1, (size_t)(i * 0.4));
			if (raw_out)
				(*raw_out)[i] = diff[std::max<size_t>(f, 1)];
			if (luma_out)
				(*luma_out)[i] = lum[f];
		}
	}
	double p95 = std::max(1.0, percentile(diff, 0.95));
	for (size_t i = 0; i < n100; i++) {
		size_t f = std::min(nf ? nf - 1 : 0, (size_t)(i * 0.4)); // 4 fps
		m[i] = nf ? std::clamp(diff[f] / p95, 0.0, 1.0) : 0.0;
	}
	(void)duration;
	return m;
}

struct SmartMoment {
	Moment m;
	std::string type, label;
};

struct TypeSpec {
	const char *type, *label;
	double min_len, max_len, pre;
};

// Duraciones pensadas para vídeos cortos (Shorts/TikTok/Reels): con contexto antes del pico y sin pasar de ~1,5 min.
// (v0.9: los mínimos de 10–12 s dejaban clips de 6–17 s y «pelea» llegaba a 4 min.)
static const TypeSpec TYPES[] = {{"risas", "😂 Risas", 20, 60, 12},
				 {"pelea", "🔥 Pelea / escándalo", 30, 90, 14},
				 {"consejo", "💡 Consejo / frase", 18, 75, 2},
				 {"baile", "💃 Baile / música", 18, 60, 5},
				 {"epico", "⚡ Momento épico", 20, 60, 12}};

// Preferencia del creador (panel): 0 = la de cada tipo
static double g_len_min = 0, g_len_max = 0;

// Ajusta [a, b] a la duración deseada alrededor del pico: el contexto se añade sobre todo antes (40 %) y después (60 %)
static void fit_length(double &a, double &b, double peak, double mn, double mx, double duration)
{
	if (mx > 0 && mn > mx)
		mn = mx;
	if (b - a < mn) {
		double need = mn - (b - a);
		double before = std::min(a, need * 0.4);
		a -= before;
		b = std::min(duration, b + (need - before));
		if (b - a < mn) // final del vídeo: lo que falte, antes
			a = std::max(0.0, b - mn);
	}
	if (mx > 0 && b - a > mx) { // centrar en el pico: 35 % antes, 65 % después
		double na = std::max(a, peak - mx * 0.35);
		double nb = std::min(b, na + mx);
		if (nb - na < mx)
			na = std::max(a, nb - mx);
		a = na;
		b = nb;
	}
}

struct TypeSignals {
	std::vector<std::vector<double>> sig; // 0 risas, 1 pelea, 2 consejo (vacío), 3 baile, 4 épico
	std::vector<double> en3, en10, mot, wps, laugh, lexe, lexl;
};

// Señales por tipo a partir de una energía normalizada 0..1 (por ventana para detectar, por sesión para puntuar)
static TypeSignals type_signals(const Features &F, const std::vector<Word> &words, const std::vector<Sentence> &sents,
				const std::vector<double> &en)
{
	size_t n = en.size();
	TypeSignals T;
	std::vector<double> lexl(n, 0.0), lexc(n, 0.0), lexe(n, 0.0), wps(n, 0.0);
	for (auto &w : words) {
		if (n == 0)
			break;
		size_t i = std::min(n - 1, (size_t)(std::max(0.0, w.start) / 0.1));
		wps[i] += 1;
		if (lex_hits(w.text, LEX_LAUGH))
			lexl[i] += 1;
	}
	for (auto &s : sents) {
		int c = lex_hits(s.text, LEX_CONFLICT), e = lex_hits(s.text, LEX_EPIC);
		int excl = (int)std::count(s.text.begin(), s.text.end(), '!') + (int)std::count(s.text.begin(), s.text.end(), '?');
		for (size_t i = (size_t)(std::max(0.0, s.a) / 0.1); i < n && i * 0.1 <= s.b; i++) {
			lexc[i] += c * 0.5 + excl * 0.15;
			lexe[i] += e * 0.6;
		}
	}
	wps = smooth_v(wps, 15);
	for (auto &x : wps)
		x *= 10; // palabras por segundo
	T.en3 = smooth_v(en, 15);
	T.en10 = smooth_v(en, 50);
	std::vector<double> motion = F.motion;
	motion.resize(n, 0.0);
	std::vector<double> laugh = F.laugh, music = F.music;
	laugh.resize(n, 0.0);
	music.resize(n, 0.0);
	T.mot = smooth_v(motion, 10);
	T.sig.assign(5, std::vector<double>(n, 0.0));
	auto ll = smooth_v(lexl, 15), lc = smooth_v(lexc, 30), le = smooth_v(lexe, 15), lg = smooth_v(laugh, 5);
	for (size_t i = 0; i < n; i++) {
		T.sig[0][i] = 0.7 * lg[i] * (0.4 + T.en3[i]) + std::min(1.0, ll[i] * 8);
		T.sig[1][i] = 0.45 * T.en10[i] + 0.25 * std::clamp((wps[i] - 2.2) / 2.5, 0.0, 1.0) + std::min(0.8, lc[i] * 4);
		T.sig[3][i] = music[i] * (0.3 + 0.7 * T.mot[i]) * (wps[i] < 1.2 ? 1.0 : 0.4);
		T.sig[4][i] = 0.6 * std::pow(T.en3[i], 2) + std::min(0.8, le[i] * 6) + 0.2 * T.mot[i];
	}
	T.wps = wps;
	T.laugh = lg;
	T.lexe = le;
	T.lexl = ll;
	return T;
}

// Puntuación externa (scoring.hpp): fija score y razones de cada candidato
using SmartScorer = std::function<void(double a, double b, double peak, int type, double &score, json &reasons)>;

static std::vector<SmartMoment> select_smart(const Features &F, const std::vector<Word> &words, double duration,
					     int max_clips, double skip_before, const SmartScorer &scorer = nullptr)
{
	size_t n = F.e.size();
	std::vector<SmartMoment> out;
	if (n < 50)
		return out;
	auto sents = build_sentences(words);
	double floor_db = percentile(F.e, 0.2), loud_db = percentile(F.e, 0.97);
	double span = std::max(6.0, loud_db - floor_db);
	std::vector<double> en(n);
	for (size_t i = 0; i < n; i++)
		en[i] = std::clamp((F.e[i] - floor_db) / span, 0.0, 1.0);
	TypeSignals TS = type_signals(F, words, sents, en);
	auto &sig = TS.sig;
	auto &en3 = TS.en3;
	struct Cand {
		double a, b, peak, score;
		int type;
		json reasons;
	};
	std::vector<Cand> cands;

	auto snap_start = [&](double t) {
		for (auto &s : sents)
			if (s.a <= t && s.b >= t)
				return s.a;
		return t;
	};
	auto snap_end = [&](double t) {
		for (auto &s : sents)
			if (s.a <= t && s.b >= t)
				return std::min(duration, s.b + 0.4);
		return t;
	};

	// tipos basados en señal: picos locales y extensión mientras se mantiene el interés
	for (int ty : {0, 1, 3, 4}) {
		auto &v = sig[ty];
		auto vs = smooth_v(v, 20);
		double p90 = percentile(vs, 0.90), thr = std::max(0.18, p90);
		const TypeSpec &T = TYPES[ty];
		for (size_t i = 25; i + 25 < n; i++) {
			if (vs[i] < thr || vs[i] < vs[i - 1] || vs[i] < vs[i + 1])
				continue;
			bool lmax = true;
			for (size_t k = i > 60 ? i - 60 : 0; k < std::min(n, i + 60) && lmax; k++)
				if (vs[k] > vs[i])
					lmax = false;
			if (!lmax)
				continue;
			double peak = i * 0.1;
			// extender mientras la señal siga por encima del 45 % del pico
			size_t j = i;
			while (j + 1 < n && (j - i) * 0.1 < T.max_len && vs[j + 1] > vs[i] * 0.45)
				j++;
			size_t k0 = i;
			while (k0 > 0 && (i - k0) * 0.1 < T.max_len * 0.5 && vs[k0 - 1] > vs[i] * 0.45)
				k0--;
			double a = std::max(0.0, std::min(k0 * 0.1, peak - T.pre));
			double b = std::min(duration, std::max(j * 0.1 + 2.0, a + T.min_len));
			double mn = std::max(T.min_len, g_len_min), mx = g_len_max > 0 ? std::min(T.max_len, g_len_max) : T.max_len;
			if (g_len_min > 0 && g_len_min < T.min_len)
				mn = g_len_min; // el creador prefiere clips más cortos
			fit_length(a, b, peak, mn, mx, duration);
			a = snap_start(a);
			b = snap_end(b);
			if (mx > 0 && b - a > mx + 4) // la frase de cierre no puede alargarlo demasiado
				b = a + mx;
			double strength = std::clamp(vs[i] / std::max(0.25, p90 * 1.4), 0.0, 1.2);
			json rs = json::array();
			rs.push_back({{"factor", T.type}, {"valor", (int)std::lround(strength * 100)}, {"explicacion", std::string(T.label) + " detectado"}});
			cands.push_back({a, b, peak, 0, ty, rs});
		}
	}
	// consejos / frases: por frase (léxico + frase completa + tono tranquilo)
	for (size_t si = 0; si < sents.size(); si++) {
		auto &s = sents[si];
		int adv = lex_hits(s.text, LEX_ADVICE);
		if (adv < 1 || s.nw < 6)
			continue;
		double a = s.a, b = s.b;
		std::string text = s.text;
		size_t sj = si;
		while (sj + 1 < sents.size() && sents[sj + 1].a - b < 1.5 && b - a < TYPES[2].max_len - 10) {
			sj++;
			b = sents[sj].b;
			adv += lex_hits(sents[sj].text, LEX_ADVICE);
		}
		{
			double mn = g_len_min > 0 ? g_len_min : TYPES[2].min_len, mx = g_len_max > 0 ? g_len_max : TYPES[2].max_len;
			fit_length(a, b, a, mn, mx, duration);
		}
		double strength = std::clamp(0.35 + adv * 0.18, 0.0, 1.2);
		json rs = json::array();
		rs.push_back({{"factor", "consejo"}, {"valor", adv}, {"explicacion", "Frase con consejo o reflexión"}});
		cands.push_back({std::max(0.0, a - 0.3), std::min(duration, b + 0.5), a, 0, 2, rs});
		cands.back().score = strength;
		si = sj;
	}
	// puntuación: v2 (scoring.hpp) si se proporciona; si no, la heurística v0.3
	if (scorer) {
		for (auto &c : cands) {
			json rs = json::array();
			double sc = 0;
			scorer(c.a, c.b, c.peak, c.type, sc, rs);
			c.score = sc;
			c.reasons = rs;
		}
	} else {
	// puntuación común
		for (auto &c : cands) {
			size_t ia = (size_t)(c.a / 0.1), ib = std::min(n, (size_t)(c.b / 0.1));
			double mx = 0, hook = 0;
			for (size_t i = ia; i < ib; i++)
				mx = std::max(mx, c.type == 2 ? 0.0 : sig[c.type][i]);
			for (size_t i = ia; i < std::min(ib, ia + 30); i++)
				hook = std::max(hook, en3[i]);
			double strength = c.type == 2 ? c.score : std::clamp(mx, 0.0, 1.2);
			bool ends_clean = false;
			for (auto &s : sents)
				if (std::fabs(s.b + 0.4 - c.b) < 0.6)
					ends_clean = true;
			double sc = 55 * std::min(1.0, strength) + 20 * hook + (ends_clean ? 10 : 0) + 15 * std::min(1.0, (c.b - c.a) / 30.0);
			c.score = std::clamp(sc, 0.0, 100.0);
			c.reasons.push_back({{"factor", "gancho"}, {"valor", (int)std::lround(hook * 100)}, {"explicacion", "Fuerza de los primeros 3 segundos"}});
			if (ends_clean)
				c.reasons.push_back({{"factor", "cierre"}, {"valor", 1}, {"explicacion", "Termina al final de una frase"}});
		}
	}
	std::sort(cands.begin(), cands.end(), [](const Cand &x, const Cand &y) { return x.score > y.score; });
	// variedad: un segundo clip del mismo tipo solo entra si sigue siendo de los mejores (sin tocar su puntuación)
	std::map<int, int> per_type;
	for (auto &c : cands) {
		if ((int)out.size() >= max_clips)
			break;
		if (c.peak < skip_before) // ya analizado en la ventana anterior (captura continua)
			continue;
		bool overlap = false;
		for (auto &o : out) {
			double inter = std::min(o.m.end, c.b) - std::max(o.m.start, c.a);
			if (inter > 0.35 * std::min(o.m.end - o.m.start, c.b - c.a))
				overlap = true;
		}
		if (overlap)
			continue;
		if (per_type[c.type] > 0 && c.score - 8.0 * per_type[c.type] < (out.empty() ? 0 : out.back().m.score - 15))
			continue;
		double sc = c.score;
		SmartMoment sm;
		sm.m.start = c.a;
		sm.m.end = c.b;
		sm.m.peak = c.peak;
		sm.m.score = std::max(0.0, sc);
		sm.m.reasons = c.reasons;
		sm.type = TYPES[c.type].type;
		sm.label = TYPES[c.type].label;
		per_type[c.type]++;
		out.push_back(sm);
	}
	return out;
}
