/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — acontecimientos y duplicados (etapa 2)
// Cada clip se sitúa en la hora real del directo (hora en que se guardó el búfer − su duración + posición).
// Dos candidatos son el MISMO acontecimiento si sus intervalos se solapan ≥ 40 % (sobre la unión) o sus picos
// están a ≤ 8 s y se tocan; la huella de palabras solo desempata cuando las horas ya están cerca (≤ 30 s).
// No se borra nada: los repetidos no se producen o quedan agrupados como «duplicado» o «versión».
#pragma once

static double id_secs(const std::string &id) // «20261205-234737» → segundos (hora local sin zona, comparable entre clips)
{
	if (id.size() < 15)
		return 0;
	std::tm tm{};
	tm.tm_year = std::atoi(id.substr(0, 4).c_str()) - 1900;
	tm.tm_mon = std::atoi(id.substr(4, 2).c_str()) - 1;
	tm.tm_mday = std::atoi(id.substr(6, 2).c_str());
	tm.tm_hour = std::atoi(id.substr(9, 2).c_str());
	tm.tm_min = std::atoi(id.substr(11, 2).c_str());
	tm.tm_sec = std::atoi(id.substr(13, 2).c_str());
	// días desde la época (algoritmo civil) para no depender de la zona horaria del sistema
	int y = tm.tm_year + 1900, m = tm.tm_mon + 1, d = tm.tm_mday;
	y -= m <= 2;
	long era = (y >= 0 ? y : y - 399) / 400;
	long yoe = y - era * 400;
	long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	long days = era * 146097 + doe - 719468;
	return days * 86400.0 + tm.tm_hour * 3600.0 + tm.tm_min * 60.0 + tm.tm_sec;
}

static std::set<std::string> word_sig(const std::vector<Word> &words, double a, double b)
{
	std::set<std::string> s;
	for (auto &w : words)
		if (w.start >= a - 0.2 && w.end <= b + 0.2) {
			std::string t;
			for (char c : lower(aivc::fold_latin(w.text)))
				if (std::isalnum((unsigned char)c))
					t += c;
			if (t.size() >= 4)
				s.insert(t);
		}
	return s;
}

static double jaccard(const std::set<std::string> &x, const json &y)
{
	if (x.empty() || !y.is_array() || y.empty())
		return 0;
	int inter = 0;
	for (auto &w : y)
		if (x.count(w.get<std::string>()))
			inter++;
	return inter / (double)(x.size() + y.size() - inter);
}

static json events_load(const fs::path &root)
{
	try {
		json j = json::parse(read_file(root / "events.json"));
		if (j.is_array())
			return j;
	} catch (...) {
	}
	return json::array();
}

static void events_save(const fs::path &root, json evs)
{
	double newest = 0;
	for (auto &e : evs)
		newest = std::max(newest, e.value("peak", 0.0));
	json keep = json::array();
	for (auto &e : evs) // solo las últimas 48 h de directo
		if (newest - e.value("peak", 0.0) < 48 * 3600)
			keep.push_back(e);
	fs::path tmp = root / "events.json.tmp";
	{
		std::ofstream f(tmp, std::ios::binary);
		f << keep.dump(1);
	}
	std::error_code ec;
	fs::rename(tmp, root / "events.json", ec);
}

// índice del acontecimiento igual, o -1; why explica la coincidencia
static int find_event(const json &evs, double s, double e, double pk, const std::set<std::string> &ws, std::string &why)
{
	int best = -1;
	double best_q = 0;
	for (int i = 0; i < (int)evs.size(); i++) {
		const json &ev = evs[i];
		double es = ev.value("start", 0.0), ee = ev.value("end", 0.0), ep = ev.value("peak", 0.0);
		double inter = std::max(0.0, std::min(e, ee) - std::max(s, es));
		double uni = std::max(e, ee) - std::min(s, es);
		double iou = uni > 0 ? inter / uni : 0;
		double dpk = std::fabs(pk - ep);
		double jac = jaccard(ws, ev.value("words", json::array()));
		double q = 0;
		std::string w;
		if (iou >= 0.4) {
			q = 1 + iou;
			w = "se solapan un " + std::to_string((int)std::lround(iou * 100)) + " %";
		} else if (dpk <= 8 && inter > 0) {
			q = 1;
			w = "picos a " + std::to_string((int)std::lround(dpk)) + " s";
		} else if (jac >= 0.6 && dpk <= 30 && ws.size() >= 5) {
			q = 0.9;
			w = "mismas palabras a " + std::to_string((int)std::lround(dpk)) + " s";
		}
		if (q > best_q) {
			best_q = q;
			best = i;
			why = w;
		}
	}
	return best;
}

// diferencia creativa real entre dos clips del mismo acontecimiento
static bool creative_difference(const json &ev, const std::string &type, double len, std::string &what)
{
	(void)type; // el tipo lo pone la heurística de cada detector: no es una diferencia creativa
	double el = ev.value("end", 0.0) - ev.value("start", 0.0);
	if (el > 0 && std::fabs(len - el) / std::max(len, el) > 0.4) {
		what = "duración muy distinta (" + std::to_string((int)std::lround(len)) + " s frente a " + std::to_string((int)std::lround(el)) + " s)";
		return true;
	}
	return false;
}

// Cerrojo entre procesos del motor (captura continua y detección por audio pueden coincidir)
struct EventsLock {
	fs::path dir;
	bool held = false;
	explicit EventsLock(const fs::path &root) : dir(root / "events.lock")
	{
		std::error_code ec;
		for (int i = 0; i < 300; i++) { // hasta 30 s
			if (fs::create_directory(dir, ec)) {
				held = true;
				return;
			}
			auto age = fs::file_time_type::clock::now() - fs::last_write_time(dir, ec);
			if (!ec && age > std::chrono::seconds(60)) // cerrojo abandonado por un proceso que terminó mal
				fs::remove(dir, ec);
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
	}
	~EventsLock()
	{
		std::error_code ec;
		if (held)
			fs::remove(dir, ec);
	}
};
