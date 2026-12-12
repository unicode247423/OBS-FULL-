/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — nombres de archivo a partir del título de la IA y archivos complementarios.
// Compartido por el motor (aivc-engine) y el Panel del Creador (aivc-studio).
#pragma once
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include "json.hpp"

namespace aivc {
namespace fs = std::filesystem;
using json = nlohmann::json;

inline std::string path_str(const fs::path &p)
{
	auto s = p.u8string();
	return std::string(s.begin(), s.end());
}

inline fs::path from_utf8(const std::string &s)
{
#if defined(__cpp_char8_t)
	return fs::path(std::u8string(s.begin(), s.end()));
#else
	return fs::u8path(s);
#endif
}

// "á"→"a", "ñ"→"n", "Ü"→"U"… (UTF-8 latino); lo demás que no sea ASCII se descarta
inline std::string fold_latin(const std::string &s)
{
	static const char *map_lo = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
	std::string o;
	for (size_t i = 0; i < s.size(); i++) {
		unsigned char c = (unsigned char)s[i];
		if (c < 0x80) {
			o += (char)c;
		} else if (c == 0xC3 && i + 1 < s.size()) {
			unsigned char d = (unsigned char)s[i + 1];
			if (d >= 0x80 && d <= 0xBF)
				o += map_lo[d - 0x80];
			i++;
		} else if ((c & 0xE0) == 0xC0) {
			i += 1;
		} else if ((c & 0xF0) == 0xE0) {
			i += 2;
		} else if ((c & 0xF8) == 0xF0) {
			i += 3;
		}
	}
	return o;
}

// Título → nombre válido en Windows: palabras unidas con "_", sin acentos ni signos, ≤ 80 caracteres
inline std::string safe_base(const std::string &title, const std::string &fallback)
{
	std::string f = fold_latin(title), o;
	bool sep = false;
	for (char ch : f) {
		unsigned char c = (unsigned char)ch;
		if (std::isalnum(c) || c == '-') {
			if (sep && !o.empty())
				o += '_';
			o += (char)c;
			sep = false;
		} else {
			sep = true; // espacios, signos y caracteres prohibidos (<>:"/\|?*) separan palabras
		}
	}
	if (o.size() > 80) { // cortar en el último separador antes del límite
		size_t cut = o.rfind('_', 80);
		o = o.substr(0, cut != std::string::npos && cut > 20 ? cut : 80);
	}
	while (!o.empty() && (o.back() == '_' || o.back() == '-' || o.back() == '.'))
		o.pop_back();
	static const char *reserved[] = {"CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6",
					 "COM7", "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7",
					 "LPT8", "LPT9"};
	std::string up = o;
	for (auto &ch : up)
		ch = (char)std::toupper((unsigned char)ch);
	for (auto r : reserved)
		if (up == r)
			o = "Clip_" + o;
	if (o.size() < 3)
		o = fallback;
	return o;
}

inline std::string fallback_base(const std::string &created, const std::string &id)
{
	std::string d = created.substr(0, 10), t = created.size() >= 19 ? created.substr(11, 8) : "";
	for (auto &c : t)
		if (c == ':')
			c = '-';
	return "Clip_" + d + (t.empty() ? "" : "_" + t) + "_" + id;
}

// ¿Este archivo es de otro clip? (su .json complementario dice otro id)
inline bool owned_by_other(const fs::path &video, const std::string &id)
{
	std::error_code ec;
	if (!fs::exists(video, ec))
		return false;
	fs::path side = video;
	side.replace_extension(".json");
	try {
		std::ifstream f(side, std::ios::binary);
		if (!f)
			return true; // existe un vídeo ajeno sin ficha: no se toca
		json j = json::parse(f);
		return j.value("id", "") != id;
	} catch (...) {
		return true;
	}
}

// Nombre único en 'dir': base, base_2, base_3… sin pisar vídeos de otros clips
inline std::string unique_base(const fs::path &dir, const std::string &base, const std::string &suffix,
			       const std::string &id)
{
	for (int n = 1; n < 1000; n++) {
		std::string b = n == 1 ? base : base + "_" + std::to_string(n);
		if (!owned_by_other(dir / from_utf8(b + suffix + ".mp4"), id))
			return b;
	}
	return base + "_" + id;
}

// Ficha complementaria: <base>.json (datos completos) y <base>.txt (para copiar y pegar)
inline void write_sidecars(const fs::path &video, const json &meta, const std::string &fmt, const std::string &profile = "original")
{
	json side = {{"id", meta.value("id", "")},
		     {"title", meta.value("title", "")},
		     {"description", meta.value("description", "")},
		     {"hashtags", meta.value("hashtags", "")},
		     {"created", meta.value("created", "")},
		     {"category", meta.value("category", "")},
		     {"type", meta.value("type", "")},
		     {"type_label", meta.value("type_label", "")},
		     {"score", meta.value("score", 0.0)},
		     {"duration_seconds", meta.value("duration_final", 0.0)},
		     {"format", fmt},
		     {"video", path_str(video.filename())},
		     {"project_folder", meta.value("project_dir", "")},
		     {"profile", profile},
		     {"generated_by", "PRO para OBS Studio"}};
	fs::path j = video, t = video;
	j.replace_extension(".json");
	t.replace_extension(".txt");
	{
		std::ofstream f(j, std::ios::binary);
		f << side.dump(2);
	}
	{
		std::ofstream f(t, std::ios::binary);
		f << meta.value("title", "") << "\r\n\r\n" << meta.value("description", "") << "\r\n";
		std::string tags = meta.value("hashtags", "");
		if (!tags.empty() && meta.value("description", "").find(tags) == std::string::npos)
			f << "\r\n" << tags << "\r\n";
	}
}

inline void remove_with_sidecars(const fs::path &video)
{
	std::error_code ec;
	fs::path j = video, t = video;
	j.replace_extension(".json");
	t.replace_extension(".txt");
	fs::remove(video, ec);
	fs::remove(j, ec);
	fs::remove(t, ec);
}

inline bool move_file(const fs::path &from, const fs::path &to, std::string &err)
{
	std::error_code ec;
	fs::create_directories(to.parent_path(), ec);
	fs::rename(from, to, ec);
	if (!ec)
		return true;
	ec.clear(); // otro disco: copiar y borrar
	fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
	if (ec) {
		err = ec.message();
		return false;
	}
	fs::remove(from, ec);
	return true;
}

// Mueve un vídeo y sus fichas a otro nombre/carpeta
inline bool move_with_sidecars(const fs::path &from, const fs::path &to, std::string &err)
{
	if (!move_file(from, to, err))
		return false;
	for (const char *ext : {".json", ".txt"}) {
		fs::path a = from, b = to;
		a.replace_extension(ext);
		b.replace_extension(ext);
		std::error_code ec;
		if (fs::exists(a, ec)) {
			std::string e2;
			move_file(a, b, e2);
		}
	}
	return true;
}

// Espacio libre en MB (−1 si no se puede saber)
inline long long free_mb(const fs::path &p)
{
	std::error_code ec;
	fs::path q = p;
	while (!q.empty() && !fs::exists(q, ec))
		q = q.parent_path();
	auto sp = fs::space(q.empty() ? fs::path(".") : q, ec);
	return ec ? -1 : (long long)(sp.available / (1024 * 1024));
}

inline bool writable_dir(const fs::path &dir, std::string &err)
{
	std::error_code ec;
	fs::create_directories(dir, ec);
	if (ec) {
		err = "No se pudo crear la carpeta: " + ec.message();
		return false;
	}
	fs::path probe = dir / ".aivc_write_test";
	{
		std::ofstream f(probe, std::ios::binary);
		if (!f) {
			err = "La carpeta no permite escribir";
			return false;
		}
		f << "ok";
	}
	fs::remove(probe, ec);
	return true;
}

// Configuración de almacenamiento compartida por plugin, motor y panel
inline fs::path storage_file(const fs::path &data_dir)
{
	return data_dir / "storage.json";
}

} // namespace aivc
