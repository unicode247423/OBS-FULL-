/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — puntuación v2 (etapa 1)
//
// Cada clip recibe 7 factores de 0 a 100, cada uno con su explicación:
//   interés · emoción · actividad de audio · cambio de intensidad · contexto · narrativa · calidad
// El total es la media ponderada de los factores que se pudieron medir. Un factor sin datos aparece
// como «sin datos» y no cuenta como 0. No hay puntos fijos por duración ni bonificaciones.
// El audio se compara con la sesión (varias ventanas seguidas del mismo directo), no solo con la
// propia ventana: un directo tranquilo da puntuaciones bajas, como debe ser.
// Es una estimación explicable; no predice visualizaciones.
#pragma once

static const char *SCORE_NOTE =
	"Puntuación v2: media ponderada de 7 factores medidos frente al resto de la sesión. Es una estimación "
	"explicable; no predice visualizaciones.";

struct FactorSpec {
	const char *key, *name;
	double weight;
};
static const FactorSpec FACTORS[] = {{"interes", "Interés del acontecimiento", 0.22}, {"emocion", "Emoción y reacciones", 0.18},
				     {"audio", "Actividad de audio", 0.14},             {"intensidad", "Cambio de intensidad", 0.12},
				     {"contexto", "Contexto", 0.10},                    {"narrativa", "Independencia narrativa", 0.14},
				     {"calidad", "Calidad del momento", 0.10}};

// ---------------------------------------------------------------------------
// Línea base de la sesión (%clips%/score_session.json)
// ---------------------------------------------------------------------------
struct SessionStats {
	double floor = -60, loud = -20; // dB: percentil 20 y 97 de la energía
	int n = 0;                      // ventanas que han formado la línea base
};

static SessionStats session_blend(const fs::path &root, const std::vector<double> &e, bool save)
{
	SessionStats w;
	if (e.empty())
		return w;
	w.floor = percentile(e, 0.2);
	w.loud = percentile(e, 0.97);
	w.n = 1;
	if (root.empty())
		return w;
	fs::path f = root / "score_session.json";
	SessionStats s = w;
	long long now = (long long)std::time(nullptr);
	try {
		if (fs::exists(f)) {
			json j = json::parse(read_file(f));
			long long t = j.value("t", 0LL);
			if (now - t < 4 * 3600) { // misma sesión: menos de 4 h desde la última ventana
				int k = std::min(j.value("n", 0), 12);
				s.floor = (j.value("floor", w.floor) * k + w.floor) / (k + 1);
				s.loud = (j.value("loud", w.loud) * k + w.loud) / (k + 1);
				s.n = j.value("n", 0) + 1;
			}
		}
	} catch (...) {
	}
	if (save) {
		try {
			std::ofstream(f, std::ios::binary) << json({{"t", now}, {"floor", s.floor}, {"loud", s.loud}, {"n", s.n}}).dump();
		} catch (...) {
		}
	}
	return s;
}

// ---------------------------------------------------------------------------
// Datos de entrada preparados una vez por análisis
// ---------------------------------------------------------------------------
struct ScoreInput {
	Features F;                          // energía, risa, música, movimiento normalizado
	std::vector<double> clip;            // fracción de muestras saturadas por 100 ms
	std::vector<double> motion_raw, luma; // diferencia media entre fotogramas (0..255) y brillo medio, por 100 ms
	std::vector<Word> words;
	std::vector<Sentence> sents;
	std::string asr = "sin_modelo";
	double duration = 0;
	SessionStats S;
	std::vector<double> en_s, en1; // energía normalizada por sesión (0..1) y suavizada 1 s
	TypeSignals TS;                // señales por tipo con energía de sesión
};

static ScoreInput prepare_score(const Features &F, const std::vector<double> &clip, const std::vector<double> &motion_raw,
				const std::vector<double> &luma, const std::vector<Word> &words, const std::string &asr,
				double duration, const SessionStats &S)
{
	ScoreInput I;
	I.F = F;
	I.clip = clip;
	I.motion_raw = motion_raw;
	I.luma = luma;
	I.words = words;
	I.sents = build_sentences(words);
	I.asr = asr;
	I.duration = duration;
	I.S = S;
	size_t n = F.e.size();
	double span = std::max(8.0, S.loud - S.floor);
	I.en_s.resize(n);
	for (size_t i = 0; i < n; i++)
		I.en_s[i] = std::clamp((F.e[i] - S.floor) / span, 0.0, 1.0);
	I.en1 = smooth_v(I.en_s, 5);
	I.TS = type_signals(F, words, I.sents, I.en_s);
	return I;
}

struct ScoreResult {
	double score = 0;
	json reasons = json::array();
	json factors = json::object();
	int type = 4;
	bool partial = false;
};

static const std::vector<std::string> STOP_EXCITE = {"no puede ser", "increíble", "increible", "qué fue eso", "que fue eso",
						     "wow", "guau", "dios", "vamos", "brutal", "locura", "jaja", "noo",
						     "omg", "oh my god", "no way", "let's go", "insane", "crazy", "clutch",
						     "imposible", "épico", "epico", "madre mía", "madre mia", "mira eso"};

static std::string pct_word(double v, const char *hi, const char *mid, const char *lo)
{
	return v >= 0.66 ? hi : (v >= 0.33 ? mid : lo);
}

// tipo: 0 risas, 1 pelea, 2 consejo, 3 baile, 4 épico; -1 = decidir por la señal más fuerte
static ScoreResult score_v2(const ScoreInput &I, double a, double b, double peak, int type_hint)
{
	ScoreResult R;
	size_t n = I.F.e.size();
	a = std::clamp(a, 0.0, I.duration);
	b = std::clamp(b, a, I.duration);
	size_t ia = std::min(n, (size_t)(a / 0.1)), ib = std::min(n, (size_t)std::ceil(b / 0.1));
	if (ib <= ia)
		ib = std::min(n, ia + 1);
	double len = std::max(0.1, b - a);
	auto maxv = [&](const std::vector<double> &v, size_t x, size_t y) {
		double m = 0;
		for (size_t i = x; i < y && i < v.size(); i++)
			m = std::max(m, v[i]);
		return m;
	};
	auto meanv = [&](const std::vector<double> &v, size_t x, size_t y) {
		double s = 0;
		size_t c = 0;
		for (size_t i = x; i < y && i < v.size(); i++, c++)
			s += v[i];
		return c ? s / c : 0.0;
	};

	// palabras y frases dentro del clip
	std::vector<const Word *> cw;
	for (auto &w : I.words)
		if (w.end > a && w.start < b)
			cw.push_back(&w);
	std::string ctext;
	for (auto *w : cw)
		ctext += " " + w->text;
	bool has_words = cw.size() >= 2;

	// ---- tipo e interés ----
	int ty = type_hint;
	double best_sig = -1;
	double sig_by_type[5] = {0, 0, 0, 0, 0};
	for (int t : {0, 1, 3, 4})
		sig_by_type[t] = maxv(I.TS.sig[t], ia, ib);
	{ // consejo: frases con léxico de consejo dentro del clip
		int adv = 0, nw = 0;
		for (auto &s : I.sents)
			if (s.b > a && s.a < b) {
				adv += lex_hits(s.text, LEX_ADVICE);
				nw += s.nw;
			}
		sig_by_type[2] = adv >= 1 && nw >= 6 ? std::clamp(0.35 + adv * 0.18, 0.0, 1.2) : 0.0;
	}
	if (ty < 0 || ty > 4) {
		for (int t = 0; t < 5; t++)
			if (sig_by_type[t] > best_sig) {
				best_sig = sig_by_type[t];
				ty = t;
			}
	}
	R.type = ty;
	double interes = std::clamp((sig_by_type[ty] - 0.15) / 1.15, 0.0, 1.0);
	std::string ilabel = TYPES[ty].label;
	if (ilabel.find(' ') != std::string::npos)
		ilabel = ilabel.substr(ilabel.find(' ') + 1);
	std::string iexp = interes >= 0.66 ? ilabel + " clara: señal fuerte"
					   : (interes >= 0.33 ? ilabel + ": señal moderada" : "Sin un acontecimiento claro (" + ilabel + " débil)");

	// ---- emoción ----
	double laugh = maxv(I.TS.laugh, ia, ib);
	int ex_hits = cw.empty() ? 0 : lex_hits(ctext, STOP_EXCITE) + lex_hits(ctext, LEX_LAUGH);
	int marks = (int)std::count(ctext.begin(), ctext.end(), '!') + (int)std::count(ctext.begin(), ctext.end(), '?');
	double lexd = std::clamp((ex_hits + 0.25 * marks) / std::max(1.0, len / 10.0) / 3.0, 0.0, 1.0);
	double burst = 0;
	for (size_t i = ia; i < ib; i++)
		if (i < I.TS.en3.size() && I.TS.en3[i] > 0.72)
			burst += 1;
	burst = std::clamp(burst / std::max<size_t>(1, ib - ia) / 0.25, 0.0, 1.0);
	double emocion = std::clamp(0.7 * std::max(laugh, lexd) + 0.3 * burst, 0.0, 1.0);
	std::string eexp;
	if (laugh > 0.5)
		eexp = "Risas detectadas en el audio";
	else if (lexd > 0.5)
		eexp = std::to_string(ex_hits + marks) + " exclamaciones o expresiones de emoción";
	else if (burst > 0.5)
		eexp = "Reacciones fuertes de voz o sonido";
	else
		eexp = has_words ? "Pocas reacciones o expresiones de emoción" : "Sin risas ni reacciones fuertes en el audio";

	// ---- actividad de audio (frente a la sesión) ----
	std::vector<double> seg(I.en1.begin() + std::min(ia, I.en1.size()), I.en1.begin() + std::min(ib, I.en1.size()));
	double level = seg.empty() ? 0 : percentile(seg, 0.75);
	double silent = 0;
	for (size_t i = ia; i < ib && i < n; i++)
		if (I.F.e[i] < I.S.floor + 3)
			silent += 1;
	silent /= std::max<size_t>(1, ib - ia);
	double audio = std::clamp(level, 0.0, 1.0);
	std::string aexp = silent > 0.8 ? "Audio casi en silencio"
					: pct_word(audio, "Volumen muy por encima de lo habitual en la sesión",
						   "Volumen normal para la sesión", "Volumen bajo para la sesión");

	// ---- cambio de intensidad ----
	double dE = 0, dM = 0;
	for (size_t i = ia; i < ib && i < n; i++) {
		size_t p0 = i > 60 ? i - 60 : 0, p1 = i > 10 ? i - 10 : 0;
		if (p1 <= p0)
			continue;
		dE = std::max(dE, I.TS.en3[i] - meanv(I.en_s, p0, p1));
		if (i < I.TS.mot.size())
			dM = std::max(dM, I.TS.mot[i] - meanv(I.TS.mot, p0, p1));
	}
	double intensidad = std::clamp(std::max(dE / 0.6, dM / 0.75), 0.0, 1.0);
	std::string iexp2 = pct_word(intensidad, dE / 0.6 >= dM / 0.75 ? "Subida brusca de volumen" : "Cambio brusco en la imagen",
				     "Cambio moderado de intensidad", "Sin cambios bruscos");

	// ---- contexto: preparación antes del pico ----
	double pre = peak - a;
	size_t ip = std::min(n ? n - 1 : 0, (size_t)(std::max(0.0, peak) / 0.1));
	double before = meanv(I.en_s, ia, ip > 10 ? ip - 10 : ia);
	double at_peak = maxv(I.TS.en3, ip > 10 ? ip - 10 : 0, std::min(n, ip + 10));
	double build = std::clamp((at_peak - before) / 0.35, 0.0, 1.0);
	double timing = pre < 1.5 ? 0.0 : (pre <= 12 ? 1.0 : std::max(0.3, 1.0 - (pre - 12) / 40.0));
	double contexto = ty == 2 ? 0.0 : std::clamp(0.6 * build + 0.4 * timing, 0.0, 1.0);
	std::string cexp = pre < 1.5 ? "Empieza justo en el momento fuerte: falta contexto"
				     : (build >= 0.5 ? "Hay calma antes del momento fuerte: se entiende lo que pasa"
						     : "Poca diferencia entre la preparación y el momento fuerte");
	bool ctx_known = true;
	if (ty == 2) { // en un consejo el contexto es empezar al principio de la idea
		bool start_ok = false;
		for (auto &s : I.sents)
			if (std::fabs(s.a - a) < 1.2)
				start_ok = true;
		contexto = start_ok ? 0.85 : 0.35;
		cexp = start_ok ? "Empieza al comienzo de la idea" : "Empieza a mitad de la idea";
		ctx_known = has_words;
	}

	// ---- narrativa ----
	double narrativa = -1;
	std::string nexp;
	if (!has_words) {
		if (I.asr == "ok" || I.asr == "transcripcion_externa")
			nexp = "No se detectó voz en el clip: no se puede valorar la narrativa";
		else if (I.asr == "fallo")
			nexp = "La transcripción falló: no se puede valorar la narrativa";
		else
			nexp = "Falta el modelo de voz: no se puede valorar la narrativa";
	} else {
		bool cut_start = false, cut_end = false;
		for (auto &w : I.words) {
			if (w.start < a - 0.05 && w.end > a + 0.15)
				cut_start = true;
			if (w.start < b - 0.15 && w.end > b + 0.05)
				cut_end = true;
		}
		bool starts_sent = false, ends_sent = false;
		int complete = 0;
		double speech = 0;
		for (auto &s : I.sents) {
			if (s.a >= a - 0.3 && s.a - a < 1.5)
				starts_sent = true;
			if (s.b <= b + 0.6 && s.b >= b - 2.0)
				ends_sent = true;
			if (s.a >= a - 0.3 && s.b <= b + 0.6 && s.nw >= 3)
				complete++;
		}
		for (auto *w : cw)
			speech += std::min(w->end, b) - std::max(w->start, a);
		double cover = std::clamp(speech / len / 0.5, 0.0, 1.0);
		narrativa = 0.3 * (starts_sent && !cut_start ? 1 : 0) + 0.3 * (ends_sent && !cut_end ? 1 : 0) +
			    0.25 * std::min(1.0, complete / 2.0) + 0.15 * cover;
		if (cut_start || cut_end)
			nexp = std::string("Corta una palabra al ") + (cut_start && cut_end ? "inicio y al final" : (cut_start ? "inicio" : "final"));
		else if (narrativa >= 0.66)
			nexp = "Frases completas de principio a fin: se entiende solo";
		else if (complete == 0)
			nexp = "No contiene una frase completa";
		else
			nexp = "Empieza o termina a mitad de una frase";
	}

	// ---- calidad ----
	double calidad = 1.0;
	std::vector<std::string> problems;
	double clipped = meanv(I.clip, ia, ib);
	if (clipped > 0.01) {
		calidad -= std::min(0.35, clipped * 6);
		problems.push_back("audio saturado");
	}
	if (silent > 0.6) {
		calidad -= 0.3;
		problems.push_back("mucho silencio");
	}
	if (!I.luma.empty()) {
		double dark = 0, still = 0;
		size_t c = 0;
		for (size_t i = ia; i < ib && i < I.luma.size(); i++, c++) {
			if (I.luma[i] < 18)
				dark += 1;
			if (i < I.motion_raw.size() && I.motion_raw[i] < 0.25)
				still += 1;
		}
		if (c) {
			dark /= c;
			still /= c;
		}
		if (dark > 0.3) {
			calidad -= std::min(0.4, dark * 0.6);
			problems.push_back("imagen en negro");
		}
		if (still > 0.85) {
			calidad -= 0.25;
			problems.push_back("imagen congelada o sin movimiento");
		}
	}
	if (len < 6) {
		calidad -= 0.2;
		problems.push_back("demasiado corto");
	} else if (len > 180) {
		calidad -= 0.1;
		problems.push_back("muy largo para un vídeo corto");
	}
	calidad = std::clamp(calidad, 0.0, 1.0);
	std::string qexp = problems.empty() ? "Imagen y audio sin problemas detectados" : "Problemas: ";
	for (size_t i = 0; i < problems.size(); i++)
		qexp += (i ? ", " : "") + problems[i];

	// ---- total ----
	double vals[7] = {interes, emocion, audio, intensidad, contexto, narrativa, calidad};
	std::string exps[7] = {iexp, eexp, aexp, iexp2, cexp, nexp, qexp};
	bool known[7] = {true, true, true, true, ctx_known, narrativa >= 0, true};
	double sum = 0, wsum = 0;
	for (int k = 0; k < 7; k++) {
		json r = {{"factor", FACTORS[k].key}, {"nombre", FACTORS[k].name}, {"peso", FACTORS[k].weight}, {"explicacion", exps[k]}};
		if (known[k]) {
			int v = (int)std::lround(vals[k] * 100);
			r["valor"] = v;
			R.factors[FACTORS[k].key] = v;
			sum += FACTORS[k].weight * vals[k];
			wsum += FACTORS[k].weight;
		} else {
			r["valor"] = "sin datos";
			R.factors[FACTORS[k].key] = nullptr;
			R.partial = true;
		}
		R.reasons.push_back(r);
	}
	R.score = wsum > 0 ? std::round(100.0 * sum / wsum) : 0;
	return R;
}

// ---------------------------------------------------------------------------
// Títulos: frase real del clip si la hay; si no, un título según lo detectado, sin repetir
// ---------------------------------------------------------------------------
static const std::vector<std::vector<std::string>> TITLE_POOLS = {
	{"No podía parar de reír", "La risa que se me escapó en directo", "Esto me hizo llorar de risa",
	 "Nadie aguantó la risa aquí", "El momento más gracioso del directo", "Cuando la risa se contagia",
	 "Me reí como nunca", "Risas aseguradas en este momento"},
	{"La discusión que nadie esperaba", "Aquí se calentó el directo", "El momento más tenso del stream",
	 "Esto se salió de control", "Nadie esperaba esta reacción", "Así empezó el problema", "Tensión total en directo",
	 "La pelea que todos comentan"},
	{"Un consejo que vale oro", "Esto tienes que escucharlo", "Palabras que te hacen pensar", "El mejor consejo del directo",
	 "Escucha esto hasta el final", "Una verdad que pocos dicen", "La lección de este momento", "Así lo veo yo"},
	{"Cuando suena la música no hay quien pare", "El baile del directo", "Ritmo total en este momento",
	 "Esto merece verse con sonido", "La música lo cambió todo", "Bailando en pleno directo", "Imposible no moverse",
	 "El momento musical del stream"},
	{"Este momento no lo vi venir", "Qué locura acaba de pasar", "No me lo puedo creer", "El momento que lo cambió todo",
	 "La reacción lo dice todo", "Mira cómo terminó esto", "Esto pasó de verdad", "La jugada más épica del directo"}};

static std::string title_key(const std::string &t)
{
	std::string s = lower(aivc::fold_latin(t)), o;
	for (char c : s)
		if (std::isalnum((unsigned char)c))
			o += c;
	return o;
}

static bool is_generic_title(const std::string &t)
{
	std::string k = title_key(t);
	static const std::vector<std::string> legacy = {"Este momento no lo vi venir", "Lo que dijo aquí lo cambia todo",
							"Momento destacado del directo"};
	for (auto &g : legacy)
		if (title_key(g) == k)
			return true;
	// frase de repuesto numerada, «… (4)»: se puede mejorar
	size_t p = t.rfind(" (");
	if (p != std::string::npos && t.size() > p + 3 && t.back() == ')') {
		bool digits = true;
		for (size_t i = p + 2; i + 1 < t.size(); i++)
			digits = digits && std::isdigit((unsigned char)t[i]);
		if (digits)
			return true;
	}
	return false;
}

// títulos ya usados en la biblioteca (para no repetir)
static std::set<std::string> library_titles(const fs::path &root, const std::string &skip_id)
{
	std::set<std::string> out;
	std::error_code ec;
	if (root.empty() || !fs::exists(root / "clips", ec))
		return out;
	for (auto &d : fs::directory_iterator(root / "clips", ec)) {
		if (!d.is_directory() || d.path().filename() == "_papelera")
			continue;
		try {
			json m = json::parse(read_file(d.path() / "meta.json"));
			if (m.value("id", "") != skip_id)
				out.insert(title_key(m.value("title", "")));
		} catch (...) {
		}
	}
	return out;
}

// Frases candidatas del clip, de mejor a peor (3–9 palabras cerca del pico)
static std::vector<std::string> title_candidates(const std::vector<Word> &words, double a, double b, double peak)
{
	struct Sent {
		std::string text;
		double t;
		int nw;
	};
	std::vector<Sent> sents;
	Sent cur{"", 0, 0};
	for (auto &w : words) {
		if (w.end < std::max(a, peak - 10) || w.start > std::min(b, peak + 6))
			continue;
		std::string t = trim(w.text);
		while (!t.empty() && (t[0] == '-' || t[0] == '"' || t[0] == '\''))
			t.erase(0, 1);
		while (!t.empty() && (t.back() == '"' || t.back() == '\''))
			t.pop_back();
		if (t.empty())
			continue;
		if (cur.nw == 0)
			cur.t = w.start;
		cur.text += (cur.text.empty() ? "" : " ") + t;
		cur.nw++;
		char last = t.back();
		if (last == '.' || last == '?' || last == '!' || cur.nw >= 9) {
			sents.push_back(cur);
			cur = {"", 0, 0};
		}
	}
	if (cur.nw)
		sents.push_back(cur);
	std::vector<std::pair<double, std::string>> scored;
	for (auto &st : sents) {
		if (st.nw < 3 || st.text.size() > 56)
			continue;
		std::set<std::string> uniq;
		std::istringstream is(lower(st.text));
		std::string tok;
		int shortw = 0;
		while (is >> tok) {
			uniq.insert(tok);
			if (tok.size() <= 2)
				shortw++;
		}
		if ((int)uniq.size() * 2 < st.nw || shortw * 2 > st.nw) // «no, no, no» o casi solo palabras sueltas
			continue;
		double sc = -std::fabs(st.nw - 5) * 1.5 - std::fabs(st.t - peak) * 0.5;
		if (st.text.find('?') != std::string::npos)
			sc += 3;
		if (st.text.find('!') != std::string::npos)
			sc += 4;
		if (lex_hits(st.text, LEX_EPIC) + lex_hits(st.text, LEX_CONFLICT) + lex_hits(st.text, LEX_ADVICE))
			sc += 3;
		std::string p = trim(st.text);
		while (!p.empty() && (p.back() == '.' || p.back() == ','))
			p.pop_back();
		if (p.size() >= 8 && (unsigned char)p[0] < 0x80)
			p[0] = (char)std::toupper((unsigned char)p[0]);
		scored.push_back({sc, p});
	}
	std::sort(scored.begin(), scored.end(), [](auto &x, auto &y) { return x.first > y.first; });
	std::vector<std::string> out;
	for (auto &s : scored)
		if (s.second.size() >= 8)
			out.push_back(s.second);
	return out;
}

static std::string make_title_v2(const std::vector<Word> &words, double a, double b, double peak, int type,
				 const std::set<std::string> &used, const std::string &seed)
{
	for (auto &c : title_candidates(words, a, b, peak))
		if (!used.count(title_key(c)) && !is_generic_title(c))
			return c;
	const auto &pool = TITLE_POOLS[std::clamp(type, 0, 4)];
	size_t h = std::hash<std::string>{}(seed);
	for (size_t k = 0; k < pool.size(); k++) {
		const std::string &t = pool[(h + k) % pool.size()];
		if (!used.count(title_key(t)))
			return t;
	}
	// todas usadas: misma frase con una palabra de lo que se dijo cerca del pico, o con un final natural
	static const std::set<std::string> STOPW = {"porque", "cuando", "donde", "entonces", "también", "tambien", "ahora", "nada", "todo", "todos",
						    "esto", "esta", "este", "estos", "estas", "pero", "como", "para", "vamos", "bueno", "verdad",
						    "mira", "oye", "sabes", "tienes", "tengo", "puedo", "puede", "quiero", "estoy", "están", "estan"};
	std::string kw;
	double best = 1e9;
	for (auto &w : words) {
		if (w.end < a || w.start > b)
			continue;
		std::string t = trim(w.text);
		while (!t.empty() && !std::isalnum((unsigned char)t.back()) && (unsigned char)t.back() < 0x80)
			t.pop_back();
		while (!t.empty() && !std::isalnum((unsigned char)t[0]) && (unsigned char)t[0] < 0x80)
			t.erase(0, 1);
		std::string low = t;
		for (auto &c : low)
			c = (char)std::tolower((unsigned char)c);
		if (t.size() < 5 || t.size() > 16 || STOPW.count(low))
			continue;
		double d = std::fabs((w.start + w.end) / 2 - peak);
		if (d < best) {
			best = d;
			kw = low;
		}
	}
	if (!kw.empty())
		for (size_t k = 0; k < pool.size(); k++) {
			std::string t = pool[(h + k) % pool.size()] + " con «" + kw + "»";
			if (!used.count(title_key(t)))
				return t;
		}
	static const std::vector<std::string> ENDS = {" en pleno directo", " sin avisar", " en el último segundo", " y nadie lo esperaba",
						      " otra vez", " de la noche", " a mitad de partida", " cuando menos lo esperaba"};
	auto repeats = [](const std::string &phrase, const std::string &end) { // «… en directo en pleno directo»
		std::string pk = title_key(phrase);
		std::istringstream is(end);
		std::string w;
		while (is >> w)
			if (w.size() >= 5 && pk.find(title_key(w)) != std::string::npos)
				return true;
		return false;
	};
	for (size_t e = 0; e < ENDS.size(); e++)
		for (size_t k = 0; k < pool.size(); k++) {
			const std::string &ph = pool[(h + k) % pool.size()], &en = ENDS[(h / 7 + e) % ENDS.size()];
			if (repeats(ph, en))
				continue;
			std::string t = ph + en;
			if (!used.count(title_key(t)))
				return t;
		}
	for (int k = 2; k < 1000; k++) { // último recurso: numerar
		std::string t = pool[h % pool.size()] + " (" + std::to_string(k) + ")";
		if (!used.count(title_key(t)))
			return t;
	}
	return pool[0];
}

static json score_meta_fields(const ScoreResult &R, bool manual)
{
	json reasons = R.reasons;
	if (manual)
		reasons.insert(reasons.begin(), json{{"factor", "origen"}, {"valor", "manual"}, {"peso", 0},
						     {"explicacion", "Clip pedido por ti: se conserva aunque la puntuación sea baja"}});
	return {{"score", R.score},
		{"score_version", 2},
		{"score_partial", R.partial},
		{"score_factors", R.factors},
		{"score_note", std::string(SCORE_NOTE) + (R.partial ? " Algún factor no se pudo medir y no cuenta." : "")},
		{"reasons", reasons}};
}
