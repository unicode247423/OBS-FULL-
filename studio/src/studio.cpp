/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — Panel del Creador (servidor local en 127.0.0.1).
// Sirve la interfaz web (carpeta web/ junto al ejecutable), la biblioteca de clips, los vídeos,
// lanza el motor para importar y volver a producir, conecta cuentas (OAuth oficial) y publica.
// Licencia del proyecto: ver LICENSE. cpp-httplib (MIT), nlohmann/json (MIT).

#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <memory>
#include <iomanip>
#include <sys/stat.h>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlobj.h>
#endif

#include "httplib.h"
#include "net.hpp"
#include "publish.hpp"
#include "jarvis_ai.hpp"
#include "../../engine/src/naming.hpp"
#include "../../shared/protocol/aivc_vision.h"

namespace fs = std::filesystem;

static const char *STUDIO_VERSION = "0.12.1";
static int g_port = 17860;
static fs::path g_clips_root; // carpeta de clips (contiene clips/, raw/)
static fs::path g_engine;
static fs::path g_data_dir;   // %LOCALAPPDATA%/AIViralClips
static fs::path g_web;
static std::mutex g_mx;       // protege meta.json, settings y tokens
static std::ofstream g_log;

static std::string u8(const fs::path &p)
{
	auto s = p.u8string();
	return std::string(s.begin(), s.end());
}

static std::string now_str()
{
	std::time_t t = std::time(nullptr);
	std::tm tm{};
#ifdef _WIN32
	localtime_s(&tm, &t);
#else
	localtime_r(&t, &tm);
#endif
	char b[32];
	std::strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S", &tm);
	return b;
}

static void logln(const std::string &s)
{
	std::string line = "[" + now_str() + "] " + s;
	std::cerr << line << "\n";
	if (g_log.is_open())
		g_log << line << "\n" << std::flush;
}

static std::string read_file(const fs::path &p)
{
	std::ifstream f(p, std::ios::binary);
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

static bool write_file_atomic(const fs::path &p, const std::string &data)
{
	fs::path tmp = p;
	tmp += ".tmp";
	{
		std::ofstream f(tmp, std::ios::binary);
		if (!f)
			return false;
		f << data;
	}
	std::error_code ec;
	fs::rename(tmp, p, ec);
	if (ec) {
		fs::remove(p, ec);
		fs::rename(tmp, p, ec);
	}
	return !ec;
}

static fs::path exe_dir()
{
#ifdef _WIN32
	wchar_t buf[MAX_PATH * 4];
	DWORD n = GetModuleFileNameW(nullptr, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
	return fs::path(std::wstring(buf, n)).parent_path();
#else
	return fs::canonical("/proc/self/exe").parent_path();
#endif
}

// ---------------------------------------------------------------------------
// Ajustes y credenciales
// ---------------------------------------------------------------------------

static json load_settings()
{
	json s = json::object();
	try {
		s = json::parse(read_file(g_data_dir / "studio.json"));
	} catch (...) {
	}
	// valores por defecto
	if (!s.contains("app"))
		s["app"] = json::object();
	if (!s.contains("defaults"))
		s["defaults"] = {{"category", "gaming"}, {"lang", "auto"}, {"formats", "9x16"}};
	return s;
}

static void save_settings(const json &s)
{
	fs::create_directories(g_data_dir);
	write_file_atomic(g_data_dir / "studio.json", s.dump(2));
}

// Credenciales de las apps: primero las incluidas en el producto (apps.json junto al exe), luego las del usuario
static json app_config()
{
	json base = json::object();
	try {
		base = json::parse(read_file(exe_dir() / "apps.json"));
	} catch (...) {
	}
	json user = load_settings()["app"];
	for (auto &[k, v] : user.items()) {
		if (!v.is_object())
			continue;
		for (auto &[kk, vv] : v.items())
			if (vv.is_string() && !vv.get<std::string>().empty())
				base[k][kk] = vv;
	}
	return base;
}

static json load_tokens()
{
	std::string blob = read_file(g_data_dir / "tokens.dat");
	if (blob.empty())
		return json::object();
	try {
		return json::parse(unprotect_data(blob));
	} catch (...) {
		return json::object();
	}
}

static void save_tokens(const json &t)
{
	fs::create_directories(g_data_dir);
	write_file_atomic(g_data_dir / "tokens.dat", protect_data(t.dump()));
}

// ---------------------------------------------------------------------------
// Biblioteca
// ---------------------------------------------------------------------------

static fs::path clip_dir_for(const std::string &id)
{
	fs::path base = g_clips_root / "clips";
	std::error_code ec;
	if (!fs::exists(base, ec))
		return {};
	for (auto &e : fs::directory_iterator(base, ec)) {
		if (!e.is_directory())
			continue;
		std::string name = u8(e.path().filename());
		if (name.rfind(id + "_", 0) == 0 || name == id)
			if (fs::exists(e.path() / "meta.json"))
				return e.path();
	}
	return {};
}

static json read_meta(const fs::path &dir)
{
	try {
		return json::parse(read_file(dir / "meta.json"));
	} catch (...) {
		return json();
	}
}

struct Job {
	std::string id, kind, label, status = "en cola", detail;
	double progress = 0;
	std::string started;
};
static std::deque<Job> g_jobs;
// un solo proceso del motor a la vez por clip (todos reescriben su meta.json)
static std::mutex g_clipmx_guard;
static std::map<std::string, std::unique_ptr<std::mutex>> g_clipmx;
static std::mutex &clip_mutex(const fs::path &dir)
{
	std::lock_guard<std::mutex> lk(g_clipmx_guard);
	auto &p = g_clipmx[dir.filename().string()];
	if (!p)
		p.reset(new std::mutex);
	return *p;
}
static std::atomic<int> g_job_seq{0};

static std::string add_job(const std::string &kind, const std::string &label)
{
	std::lock_guard<std::mutex> lk(g_mx);
	Job j;
	j.id = std::to_string(++g_job_seq);
	j.kind = kind;
	j.label = label;
	j.started = now_str();
	g_jobs.push_front(j);
	while (g_jobs.size() > 40)
		g_jobs.pop_back();
	return j.id;
}

static void set_job(const std::string &id, const std::string &status, double progress, const std::string &detail = "")
{
	std::lock_guard<std::mutex> lk(g_mx);
	for (auto &j : g_jobs)
		if (j.id == id) {
			j.status = status;
			j.progress = progress;
			if (!detail.empty())
				j.detail = detail;
		}
}

// ---------------------------------------------------------------------------
// Almacenamiento (storage.json compartido con el plugin y el motor)
// ---------------------------------------------------------------------------

static json load_storage()
{
	json s = json::object();
	try {
		s = json::parse(read_file(aivc::storage_file(g_data_dir)));
	} catch (...) {
	}
	return s;
}

static fs::path exports_dir()
{
	json s = load_storage();
	std::string e = s.value("exports", "");
	fs::path p = e.empty() ? g_clips_root / "Exportados" : aivc::from_utf8(e);
	return p.make_preferred();
}

static json dir_status(const fs::path &p)
{
	std::error_code ec;
	bool exists = fs::exists(p, ec) && fs::is_directory(p, ec);
	std::string err;
	bool writable = exists && aivc::writable_dir(p, err);
	long long mb = aivc::free_mb(p);
	std::string warn;
	if (!exists)
		warn = "La carpeta no existe o el disco está desconectado";
	else if (!writable)
		warn = err.empty() ? "Sin permiso de escritura" : err;
	else if (mb >= 0 && mb < 2048)
		warn = "Queda poco espacio: " + std::to_string(mb) + " MB";
	return {{"path", u8(fs::path(p).make_preferred())}, {"exists", exists}, {"writable", writable}, {"free_mb", mb},
		{"warning", warn}};
}

// Ruta real de un formato del clip (exportado por el motor ≥ 0.3.1, o el antiguo dentro del proyecto)
static fs::path clip_file(const fs::path &dir, const json &m, const std::string &fmt)
{
	if (m.contains("files") && m["files"].contains(fmt))
		return aivc::from_utf8(m["files"][fmt].get<std::string>()).make_preferred();
	std::string legacy = "clip_" + fmt + ".mp4";
	return (dir / legacy).make_preferred();
}

static std::string first_fmt(const json &m)
{
	if (m.contains("files") && m["files"].is_object() && !m["files"].empty()) {
		auto outs = m.value("outputs", json::array());
		if (!outs.empty()) {
			std::string n = outs[0].get<std::string>();
			std::string f = n.size() > 9 ? n.substr(5, n.size() - 9) : "9x16";
			if (m["files"].contains(f))
				return f;
		}
		return m["files"].begin().key();
	}
	auto outs = m.value("outputs", json::array());
	if (!outs.empty()) {
		std::string n = outs[0].get<std::string>();
		return n.size() > 9 ? n.substr(5, n.size() - 9) : "9x16";
	}
	return "9x16";
}

// Busca en la carpeta de exportados un vídeo movido o renombrado por su ficha .json (mismo id)
static bool relink_scan(const fs::path &dir, json &m, const std::string &fmt)
{
	fs::path xd = m.contains("export_dir") ? aivc::from_utf8(m["export_dir"].get<std::string>()) : exports_dir();
	std::error_code ec;
	if (!fs::exists(xd, ec))
		return false;
	for (auto &e : fs::directory_iterator(xd, ec)) {
		if (e.path().extension() != ".json")
			continue;
		try {
			json side = json::parse(read_file(e.path()));
			if (side.value("id", "") != m.value("id", "") || side.value("format", "") != fmt || side.value("profile", "original") != "original")
				continue; // las exportaciones con perfil (TikTok, Reels...) no son el vídeo principal
			fs::path v = e.path();
			v.replace_extension(".mp4");
			if (fs::exists(v, ec)) {
				m["files"][fmt] = u8(v);
				write_file_atomic(dir / "meta.json", m.dump(2));
				logln("Biblioteca: vídeo reencontrado en " + u8(v));
				return true;
			}
		} catch (...) {
		}
	}
	return false;
}

// Si el vídeo exportado se borró pero queda el máster, se vuelve a crear (enlace duro o copia)
static bool restore_from_master(const fs::path &dir, json &m, const std::string &fmt)
{
	if (!m.contains("masters") || !m["masters"].contains(fmt) || !m.contains("files") || !m["files"].contains(fmt))
		return false;
	fs::path mf = aivc::from_utf8(m["masters"][fmt].get<std::string>()), target = aivc::from_utf8(m["files"][fmt].get<std::string>());
	std::error_code ec;
	if (!fs::exists(mf, ec) || fs::exists(target, ec))
		return false;
	fs::create_directories(target.parent_path(), ec);
	fs::create_hard_link(mf, target, ec);
	if (ec) {
		ec.clear();
		fs::copy_file(mf, target, ec);
	}
	if (ec)
		return false;
	aivc::write_sidecars(target, m, fmt);
	logln("Biblioteca: vídeo restaurado desde el máster en " + u8(target));
	return true;
}
static bool relink(const fs::path &dir, json &m, const std::string &fmt)
{
	return relink_scan(dir, m, fmt) || restore_from_master(dir, m, fmt);
}

static fs::path masters_dir()
{
	std::string mp = load_storage().value("masters", "");
	fs::path p = mp.empty() ? g_clips_root / "Masters" : aivc::from_utf8(mp);
	return p.make_preferred();
}

static json list_clips()
{
	json arr = json::array();
	fs::path base = g_clips_root / "clips";
	std::error_code ec;
	if (!fs::exists(base, ec))
		return arr;
	for (auto &e : fs::directory_iterator(base, ec)) {
		if (!e.is_directory())
			continue;
		std::string name = u8(e.path().filename());
		if (name.empty() || name[0] == '_' || name.find("_tmp") != std::string::npos)
			continue;
		json m = read_meta(e.path());
		if (!m.is_object())
			continue;
		m["folder"] = name;
		if (!m.contains("status"))
			m["status"] = "listo";
		std::error_code e2;
		auto thumb = e.path() / "thumb.jpg";
		m["thumb_v"] = fs::exists(thumb, e2) ? (long long)fs::last_write_time(thumb, e2).time_since_epoch().count() % 1000000007LL : 0;
		// ubicación real de cada vídeo y detección de movidos/borrados
		json paths = json::object(), missing = json::array();
		std::vector<std::string> fmts;
		if (m.contains("files") && m["files"].is_object())
			for (auto &[k, v] : m["files"].items())
				fmts.push_back(k);
		else
			for (auto &o : m.value("outputs", json::array())) {
				std::string n = o.get<std::string>();
				if (n.size() > 9)
					fmts.push_back(n.substr(5, n.size() - 9));
			}
		for (auto &f : fmts) {
			fs::path fp = clip_file(e.path(), m, f);
			if (!fs::exists(fp, e2) && m.value("status", "") != "procesando" && relink(e.path(), m, f))
				fp = clip_file(e.path(), m, f);
			paths[f] = u8(fp);
			if (!fs::exists(fp, e2) && m.value("status", "") != "procesando")
				missing.push_back(f);
		}
		m["paths"] = paths;
		m["missing"] = missing;
		json mok = json::object();
		if (m.contains("masters") && m["masters"].is_object())
			for (auto &[k, v] : m["masters"].items())
				mok[k] = fs::exists(aivc::from_utf8(v.get<std::string>()), e2);
		m["masters_ok"] = mok;
		m["main_fmt"] = first_fmt(m);
		m.erase("transcript_words");
		arr.push_back(m);
	}
	std::sort(arr.begin(), arr.end(), [](const json &a, const json &b) { return a.value("id", "") > b.value("id", ""); });
	return arr;
}

// ---------------------------------------------------------------------------
// Procesos
// ---------------------------------------------------------------------------

static int run_engine(const std::vector<std::string> &args, const fs::path &log_file)
{
	std::string cmd = "\"" + u8(g_engine) + "\"";
	for (auto &a : args) {
		std::string q = "\"";
		for (char c : a)
			q += c == '"' ? std::string("\\\"") : std::string(1, c);
		cmd += " " + q + "\"";
	}
#ifdef _WIN32
	int wl = MultiByteToWideChar(CP_UTF8, 0, cmd.c_str(), -1, nullptr, 0);
	std::wstring w(wl, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, cmd.c_str(), -1, w.data(), wl);
	SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
	HANDLE h = CreateFileW(log_file.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, nullptr);
	STARTUPINFOW si{};
	si.cb = sizeof(si);
	if (h != INVALID_HANDLE_VALUE) {
		si.dwFlags = STARTF_USESTDHANDLES;
		si.hStdOutput = si.hStdError = h;
	}
	PROCESS_INFORMATION pi{};
	BOOL ok = CreateProcessW(nullptr, w.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS,
				 nullptr, nullptr, &si, &pi);
	if (h != INVALID_HANDLE_VALUE)
		CloseHandle(h);
	if (!ok)
		return -1;
	WaitForSingleObject(pi.hProcess, INFINITE);
	DWORD code = 1;
	GetExitCodeProcess(pi.hProcess, &code);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return (int)code;
#else
	int rc = std::system((cmd + " > \"" + u8(log_file) + "\" 2>&1").c_str());
	return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
#endif
}

// «Copiar vídeo»: el archivo real en el portapapeles (CF_HDROP + efecto copiar), como Copiar en el Explorador.
// Probado en la etapa 0: los datos quedan aunque el programa que copió siga o no abierto.
static bool copy_file_to_clipboard(const fs::path &p)
{
#ifdef _WIN32
	std::wstring w = fs::path(p).make_preferred().wstring();
	HGLOBAL hd = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + (w.size() + 2) * sizeof(wchar_t));
	if (!hd)
		return false;
	DROPFILES *df = (DROPFILES *)GlobalLock(hd);
	df->pFiles = sizeof(DROPFILES);
	df->fWide = TRUE;
	memcpy((char *)df + sizeof(DROPFILES), w.c_str(), w.size() * sizeof(wchar_t));
	GlobalUnlock(hd);
	HGLOBAL he = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
	*(DWORD *)GlobalLock(he) = DROPEFFECT_COPY;
	GlobalUnlock(he);
	bool ok = false;
	for (int i = 0; i < 20 && !ok; i++) {
		if (OpenClipboard(nullptr)) {
			EmptyClipboard();
			ok = SetClipboardData(CF_HDROP, hd) != nullptr;
			SetClipboardData((UINT)RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT), he);
			CloseClipboard();
		} else {
			Sleep(50);
		}
	}
	if (!ok) {
		GlobalFree(hd);
		GlobalFree(he);
	}
	return ok;
#else
	(void)p;
	return false;
#endif
}

// ventana nativa de arrastre (aivc-dragtile.exe, junto al motor): entrega el archivo original como el Explorador
static bool launch_drag_tile(const fs::path &video, std::string &err)
{
	fs::path exe = g_engine.parent_path() / "aivc-dragtile.exe";
	if (!fs::exists(exe)) {
		err = "falta aivc-dragtile.exe junto al motor";
		return false;
	}
#ifdef _WIN32
	std::wstring cmd = L"\"" + exe.wstring() + L"\" \"" + fs::path(video).make_preferred().wstring() + L"\"";
	STARTUPINFOW si{};
	si.cb = sizeof si;
	PROCESS_INFORMATION pi{};
	std::vector<wchar_t> buf(cmd.begin(), cmd.end());
	buf.push_back(0);
	if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
		err = "no se pudo abrir la ventana de arrastre";
		return false;
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return true;
#else
	err = "solo en Windows";
	return false;
#endif
}


// ======================================================================
// Producción en vivo: biblioteca de memes y sonidos, cola de la capa en vivo
// (el Director vive en el plugin y escribe live_state.json / live_events.json)
// ======================================================================
static std::string mime_for(const fs::path &p);
static std::mutex g_live_mx;
static std::deque<json> g_live_items;   // memes y sonidos ya resueltos a un archivo
static uint64_t g_live_seq = 0;
static int64_t g_live_plugin_seen = -1; // último evento del plugin atendido (-1 = aún no leído)
static std::map<std::string, std::deque<std::string>> g_live_recent;
static const char *const LIVE_TAGS[] = {"risa",      "sorpresa", "epico",    "fail",  "enojo", "saludo",
					"despedida", "aplausos", "suspenso", "triste", "intro", "transiciones"};

static fs::path live_root() { return g_clips_root.parent_path() / "biblioteca"; }

static bool live_ext_ok(const std::string &kind, const fs::path &p)
{
	std::string e = u8(p.extension());
	std::transform(e.begin(), e.end(), e.begin(), ::tolower);
	if (kind == "memes")
		return e == ".png" || e == ".jpg" || e == ".jpeg" || e == ".gif" || e == ".webp" || e == ".webm" || e == ".mp4";
	return e == ".mp3" || e == ".wav" || e == ".ogg";
}

// crea las carpetas y siembra sonidos propios (sintetizados) solo en carpetas vacías; nunca toca lo del creador
static void live_ensure_library()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	std::error_code ec;
	fs::path root = live_root();
	for (const char *k : {"memes", "sonidos"})
		for (const char *t : LIVE_TAGS)
			fs::create_directories(root / k / t, ec);
	static const std::map<std::string, std::vector<std::string>> seed = {
		{"risa", {"ac_boing", "ac_rimshot", "ac_scratch"}}, {"sorpresa", {"hk_ding", "tr_zap", "hk_bloop"}},
		{"epico", {"ac_bassdrop", "im_hit", "im_boom"}},   {"fail", {"tr_glitch", "ac_scratch"}},
		{"enojo", {"ac_sting", "im_clang"}},               {"saludo", {"hk_chime", "hk_pop"}},
		{"despedida", {"tr_whoosh_down", "hk_chime"}},     {"suspenso", {"ri_reverse", "ri_noise", "ri_tone"}},
		{"triste", {"ac_bell"}},
		{"intro", {"ri_tone", "im_hit"}},
		{"transiciones", {"tr_swoosh_in", "tr_swipe", "tr_whoosh_up", "tr_air", "tr_shutter"}}};
	fs::path sfx = exe_dir() / "sfx";
	for (auto &[tag, names] : seed) {
		fs::path dir = root / "sonidos" / tag;
		bool empty = true;
		for (auto &e : fs::directory_iterator(dir, ec))
			if (e.is_regular_file())
				empty = false;
		if (!empty)
			continue;
		for (auto &n : names)
			fs::copy_file(sfx / (n + ".wav"), dir / ("aivc-" + n + ".wav"), fs::copy_options::skip_existing, ec);
	}
	fs::path leeme = root / "LEEME.txt";
	if (!fs::exists(leeme, ec))
		write_file_atomic(leeme, "Biblioteca de Producción en vivo de PRO para OBS Studio\r\n\r\n"
					 "memes\\<emoción>: imágenes (PNG, JPG, GIF, WEBP) o vídeos cortos (WEBM, MP4).\r\n"
					 "sonidos\\<emoción>: MP3, WAV u OGG.\r\n"
					 "Una carpeta nueva es una etiqueta nueva con su botón en el panel.\r\n"
					 "Los archivos aivc-*.wav son sonidos propios del programa; puedes borrarlos o añadir los tuyos.\r\n");
}

static json live_library()
{
	live_ensure_library();
	json out = {{"root", u8(live_root())}, {"memes", json::object()}, {"sonidos", json::object()}};
	std::error_code ec;
	for (const char *k : {"memes", "sonidos"})
		for (auto &d : fs::directory_iterator(live_root() / k, ec)) {
			if (!d.is_directory())
				continue;
			json files = json::array();
			for (auto &f : fs::directory_iterator(d.path(), ec))
				if (f.is_regular_file() && live_ext_ok(k, f.path()))
					files.push_back(u8(f.path().filename()));
			out[k][u8(d.path().filename())] = files;
		}
	return out;
}

static std::string live_url(const std::string &rel)
{
	std::string o = "/biblioteca/";
	for (unsigned char c : rel) {
		if (isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.')
			o += (char)c;
		else {
			char b[4];
			snprintf(b, sizeof(b), "%%%02X", c);
			o += b;
		}
	}
	return o;
}

// elige un archivo de la carpeta sin repetir los últimos; con g_live_mx tomado
static json live_resolve(const std::string &kind, const std::string &tag, const std::string &reason, const std::string &src,
			 const json &extra = json::object())
{
	std::string folder = kind == "meme" ? "memes" : "sonidos";
	std::vector<std::string> files;
	std::error_code ec;
	fs::path dir = live_root() / folder / fs::u8path(tag);
	for (auto &f : fs::directory_iterator(dir, ec))
		if (f.is_regular_file() && live_ext_ok(folder, f.path()))
			files.push_back(u8(f.path().filename()));
	std::sort(files.begin(), files.end());
	json it = {{"id", ++g_live_seq}, {"kind", kind}, {"tag", tag}, {"reason", reason}, {"src", src}, {"t", (double)time(nullptr)}};
	for (auto &[k, v] : extra.items())
		it[k] = v;
	if (files.empty()) {
		it["url"] = "";
		it["note"] = "la carpeta " + folder + "\\" + tag + " está vacía";
	} else {
		auto &recent = g_live_recent[folder + "/" + tag];
		std::vector<std::string> pool;
		for (auto &f : files)
			if (std::find(recent.begin(), recent.end(), f) == recent.end())
				pool.push_back(f);
		if (pool.empty())
			pool = files;
		static std::mt19937 rng((unsigned)time(nullptr));
		std::string pick = pool[rng() % pool.size()];
		recent.push_back(pick);
		while (recent.size() > std::min<size_t>(5, files.size() > 1 ? files.size() - 1 : 0))
			recent.pop_front();
		std::string rel = folder + "/" + tag + "/" + pick;
		it["file"] = pick;
		it["url"] = live_url(rel);
		it["mime"] = mime_for(fs::u8path(pick));
	}
	g_live_items.push_back(it);
	while (g_live_items.size() > 60)
		g_live_items.pop_front();
	return it;
}

// eventos nuevos del Director (plugin); con g_live_mx tomado
static void live_poll_plugin()
{
	try {
		std::error_code ec;
		fs::path f = g_data_dir / "live_events.json";
		if (!fs::exists(f, ec))
			return;
		json j = json::parse(read_file(f));
		int64_t seq = j.value("seq", (int64_t)0);
		if (g_live_plugin_seen < 0 || seq < g_live_plugin_seen) { // primera lectura u OBS reiniciado: no repetir lo antiguo
			g_live_plugin_seen = seq;
			return;
		}
		for (auto &e : j.value("events", json::array())) {
			int64_t id = e.value("id", (int64_t)0);
			if (id <= g_live_plugin_seen)
				continue;
			g_live_plugin_seen = id;
			live_resolve(e.value("kind", "sound"), e.value("tag", "sorpresa"), e.value("reason", ""), "director",
				     {{"style", e.value("style", "")}, {"phase", e.value("phase", "")}});
		}
	} catch (...) {
	}
}

static void open_in_shell(const fs::path &p0, bool select)
{
#ifdef _WIN32
	fs::path p = p0;
	p.make_preferred(); // el Explorador no entiende "C:/..." al seleccionar
	if (select) {
		// abre la carpeta exacta y resalta el archivo
		CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
		PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(p.wstring().c_str());
		HRESULT hr = E_FAIL;
		if (pidl) {
			hr = SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
			ILFree(pidl);
		}
		if (FAILED(hr)) {
			std::wstring args = L"/select,\"" + p.wstring() + L"\"";
			ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
		}
		CoUninitialize();
	} else
		ShellExecuteW(nullptr, L"open", p.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
	(void)select;
	std::system(("xdg-open \"" + u8(p0) + "\" &").c_str());
#endif
}

static std::string pick_video_file()
{
#ifdef _WIN32
	wchar_t file[4096] = L"";
	OPENFILENAMEW of{};
	of.lStructSize = sizeof(of);
	of.lpstrFilter = L"Vídeos\0*.mp4;*.mkv;*.mov;*.flv;*.webm;*.ts;*.m4v\0Todos los archivos\0*.*\0";
	of.lpstrFile = file;
	of.nMaxFile = 4096;
	of.lpstrTitle = L"PRO para OBS Studio — Importar vídeo";
	of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
	HWND fg = GetForegroundWindow();
	of.hwndOwner = fg;
	if (!GetOpenFileNameW(&of))
		return "";
	return u8(fs::path(file));
#else
	return "";
#endif
}

// ---------------------------------------------------------------------------
// Servir archivos con soporte de Range (vídeos)
// ---------------------------------------------------------------------------

// estado que el plugin escribe cada 2 s en %LOCALAPPDATA%/AIViralClips/obs_status.json
static json obs_status()
{
	json o = json::object();
	try {
		o = json::parse(read_file(g_data_dir / "obs_status.json"));
	} catch (...) {
		o = json::object();
	}
	long long t = o.value("time", 0LL);
	long long now = (long long)std::time(nullptr);
	o["online"] = t > 0 && now - t <= 8;
	return o;
}

static std::string mime_for(const fs::path &p)
{
	std::string e = u8(p.extension());
	std::transform(e.begin(), e.end(), e.begin(), ::tolower);
	if (e == ".mp4" || e == ".m4v")
		return "video/mp4";
	if (e == ".mkv")
		return "video/x-matroska";
	if (e == ".webm")
		return "video/webm";
	if (e == ".mov")
		return "video/quicktime";
	if (e == ".jpg" || e == ".jpeg")
		return "image/jpeg";
	if (e == ".gif")
		return "image/gif";
	if (e == ".webp")
		return "image/webp";
	if (e == ".mp3")
		return "audio/mpeg";
	if (e == ".wav")
		return "audio/wav";
	if (e == ".ogg")
		return "audio/ogg";
	if (e == ".png")
		return "image/png";
	if (e == ".json")
		return "application/json";
	if (e == ".html")
		return "text/html; charset=utf-8";
	if (e == ".js")
		return "application/javascript; charset=utf-8";
	if (e == ".css")
		return "text/css; charset=utf-8";
	if (e == ".svg")
		return "image/svg+xml";
	if (e == ".ass" || e == ".txt" || e == ".log")
		return "text/plain; charset=utf-8";
	return "application/octet-stream";
}

static void serve_file(const fs::path &p, httplib::Response &res)
{
	std::error_code ec;
	if (!fs::exists(p, ec) || fs::is_directory(p, ec)) {
		res.status = 404;
		return;
	}
	uint64_t size = fs::file_size(p, ec);
	auto path = std::make_shared<fs::path>(p);
	res.set_header("Cache-Control", "no-cache");
	res.set_content_provider((size_t)size, mime_for(p),
				 [path](size_t offset, size_t length, httplib::DataSink &sink) {
					 std::ifstream f(*path, std::ios::binary);
					 if (!f)
						 return false;
					 f.seekg((std::streamoff)offset);
					 std::vector<char> buf(256 * 1024);
					 size_t left = length;
					 while (left > 0 && f) {
						 size_t n = std::min(left, buf.size());
						 f.read(buf.data(), (std::streamsize)n);
						 size_t got = (size_t)f.gcount();
						 if (got == 0)
							 break;
						 if (!sink.write(buf.data(), got))
							 return false;
						 left -= got;
					 }
					 return true;
				 });
}

static bool safe_name(const std::string &s)
{
	return !s.empty() && s.find("..") == std::string::npos && s.find('/') == std::string::npos &&
	       s.find('\\') == std::string::npos && s.find(':') == std::string::npos;
}

// ---------------------------------------------------------------------------
// OAuth (PKCE + estado por plataforma)
// ---------------------------------------------------------------------------

struct Pending {
	std::string verifier, state;
};
static std::map<std::string, Pending> g_oauth;

static std::string redirect_uri(const std::string &p)
{
	std::string host = p == "youtube" ? "127.0.0.1" : "localhost";
	return "http://" + host + ":" + std::to_string(g_port) + "/oauth/" + p + "/callback";
}

static const char *PLATFORM_OF[][2] = {{"youtube", "youtube"}, {"tiktok", "tiktok"}, {"facebook", "meta"}, {"instagram", "meta"}};

static std::string account_key(const std::string &platform)
{
	for (auto &p : PLATFORM_OF)
		if (platform == p[0])
			return p[1];
	return platform;
}

static json accounts_status()
{
	json app = app_config(), tok;
	{
		std::lock_guard<std::mutex> lk(g_mx);
		tok = load_tokens();
	}
	auto has = [&](const char *k, std::initializer_list<const char *> fields) {
		auto c = app.value(k, json::object());
		for (auto f : fields)
			if (c.value(f, "").empty())
				return false;
		return true;
	};
	json out = json::object();
	out["youtube"] = {{"configured", has("youtube", {"client_id", "client_secret"})},
			  {"connected", tok.contains("youtube")},
			  {"account", tok.value("youtube", json::object()).value("account", "")},
			  {"redirect", redirect_uri("youtube")}};
	out["tiktok"] = {{"configured", has("tiktok", {"client_key", "client_secret"})},
			 {"connected", tok.contains("tiktok")},
			 {"account", tok.value("tiktok", json::object()).value("account", "")},
			 {"redirect", redirect_uri("tiktok")}};
	json m = tok.value("meta", json::object());
	json pages = json::array();
	for (auto &p : m.value("pages", json::array()))
		pages.push_back({{"id", p.value("id", "")}, {"name", p.value("name", "")},
				 {"ig", p.contains("ig") ? p["ig"].value("username", "") : ""}});
	out["meta"] = {{"configured", has("meta", {"app_id", "app_secret"})},
		       {"connected", tok.contains("meta")},
		       {"account", m.value("account", "")},
		       {"pages", pages},
		       {"selected_page", m.value("selected_page", "")},
		       {"redirect", redirect_uri("meta")}};
	return out;
}

// ---------------------------------------------------------------------------
// Publicación en segundo plano
// ---------------------------------------------------------------------------

static void update_publish(const fs::path &dir, const std::string &platform, const json &st)
{
	std::lock_guard<std::mutex> lk(g_mx);
	json m = read_meta(dir);
	if (!m.is_object())
		return;
	if (!m.contains("publish") || !m["publish"].is_object())
		m["publish"] = json::object();
	json cur = m["publish"].value(platform, json::object());
	for (auto &[k, v] : st.items())
		cur[k] = v;
	m["publish"][platform] = cur;
	write_file_atomic(dir / "meta.json", m.dump(2));
}

// ---------------------------------------------------------------------------
// Espacio ocupado (los enlaces duros se cuentan una sola vez)
// ---------------------------------------------------------------------------
static std::string file_key(const fs::path &p)
{
#ifdef _WIN32
	HANDLE h = CreateFileW(p.wstring().c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
			       FILE_FLAG_BACKUP_SEMANTICS, nullptr);
	if (h == INVALID_HANDLE_VALUE)
		return u8(p);
	BY_HANDLE_FILE_INFORMATION fi{};
	std::string k = u8(p);
	if (GetFileInformationByHandle(h, &fi))
		k = std::to_string(fi.dwVolumeSerialNumber) + ":" + std::to_string(((unsigned long long)fi.nFileIndexHigh << 32) | fi.nFileIndexLow);
	CloseHandle(h);
	return k;
#else
	struct stat st;
	if (stat(p.c_str(), &st) != 0)
		return u8(p);
	return std::to_string((unsigned long long)st.st_dev) + ":" + std::to_string((unsigned long long)st.st_ino);
#endif
}

struct DirUse {
	long long bytes = 0, unique = 0;
	int files = 0;
};
static DirUse walk_use(const fs::path &root, std::set<std::string> &seen, const std::set<std::string> &skip_names = {}, bool videos_only = false)
{
	DirUse u;
	std::error_code ec;
	if (!fs::exists(root, ec))
		return u;
	for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec); it != fs::recursive_directory_iterator();
	     it.increment(ec)) {
		if (ec)
			break;
		if (it->is_directory(ec)) {
			if (skip_names.count(u8(it->path().filename())))
				it.disable_recursion_pending();
			continue;
		}
		if (!it->is_regular_file(ec))
			continue;
		if (videos_only) {
			std::string ext = u8(it->path().extension());
			if (ext != ".mp4" && ext != ".mkv" && ext != ".mov")
				continue;
		}
		long long sz = (long long)it->file_size(ec);
		u.bytes += sz;
		u.files++;
		if (seen.insert(file_key(it->path())).second)
			u.unique += sz;
	}
	return u;
}
static json use_json(const DirUse &u, const fs::path &p)
{
	return {{"path", u8(fs::path(p).make_preferred())}, {"bytes", u.bytes}, {"unique_bytes", u.unique}, {"files", u.files}, {"free_mb", aivc::free_mb(p)}};
}

static json storage_usage()
{
	std::set<std::string> seen;
	fs::path raw = g_clips_root / "raw", proj = g_clips_root / "clips", mast = masters_dir(), xd = exports_dir();
	// orden: másteres primero, así lo exportado que es enlace del máster no vuelve a contar
	DirUse um = walk_use(mast, seen);
	DirUse ux = walk_use(xd, seen, {}, false);
	DirUse ur = walk_use(raw, seen, {"_papelera"});
	DirUse urt = walk_use(raw / "_papelera", seen);
	DirUse up = walk_use(proj, seen, {"_papelera"});
	DirUse ut = walk_use(proj / "_papelera", seen);
	long long total = um.unique + ux.unique + ur.unique + urt.unique + up.unique + ut.unique;
	return {{"masters", use_json(um, mast)},	{"exports", use_json(ux, xd)},	   {"raw", use_json(ur, raw)},
		{"raw_trash", use_json(urt, raw / "_papelera")}, {"projects", use_json(up, proj)}, {"trash", use_json(ut, proj / "_papelera")},
		{"total_bytes", total},		{"keep_masters", load_storage().value("keep_masters", true)},
		{"note", "Los vídeos exportados con el perfil Original son enlaces al máster: ocupan el espacio una sola vez."}};
}

// Grabaciones del búfer: cuáles usa algún clip. Nunca se borran; solo se pueden mover a raw/_papelera a petición.
static json raw_report()
{
	std::map<std::string, std::vector<std::string>> used;
	auto scan = [&](const fs::path &base) {
		std::error_code ec;
		if (!fs::exists(base, ec))
			return;
		for (auto &e : fs::directory_iterator(base, ec)) {
			if (!e.is_directory())
				continue;
			json m = read_meta(e.path());
			if (!m.is_object())
				continue;
			std::string sc = m.value("source_clip", "");
			if (!sc.empty())
				used[u8(aivc::from_utf8(sc).filename())].push_back(m.value("id", ""));
		}
	};
	scan(g_clips_root / "clips");
	scan(g_clips_root / "clips" / "_papelera");
	json files = json::array();
	long long unused_bytes = 0;
	std::error_code ec;
	auto now = fs::file_time_type::clock::now();
	for (auto &e : fs::directory_iterator(g_clips_root / "raw", ec)) {
		if (!e.is_regular_file())
			continue;
		std::string name = u8(e.path().filename());
		long long sz = (long long)e.file_size(ec);
		double age_min = std::chrono::duration<double>(now - e.last_write_time(ec)).count() / 60.0;
		auto it = used.find(name);
		json f = {{"name", name}, {"bytes", sz}, {"age_hours", std::round(age_min / 6.0) / 10.0}, {"clips", it == used.end() ? json::array() : json(it->second)}};
		f["in_use"] = age_min < 15; // podría estar escribiéndose todavía
		if (it == used.end() && !f["in_use"].get<bool>())
			unused_bytes += sz;
		files.push_back(f);
	}
	return {{"files", files}, {"unused_bytes", unused_bytes},
		{"note", "Solo informa. Las grabaciones no se borran: «Mover a la papelera» las pasa a raw\\_papelera y se pueden devolver."}};
}

// ---------------- biblioteca: papelera compartida por el panel y JARVIS ----------------
static json clip_to_trash(const fs::path &d) // mueve el proyecto (con sus vídeos exportados) a clips/_papelera
{
	fs::path trash = g_clips_root / "clips" / "_papelera";
	std::error_code ec;
	fs::create_directories(trash, ec);
	std::lock_guard<std::mutex> lk(g_mx);
	json m = read_meta(d);
	fs::path dest = trash / d.filename();
	if (m.contains("files") && m["files"].is_object())
		for (auto &[fmt, v] : m["files"].items()) {
			fs::path f = aivc::from_utf8(v.get<std::string>());
			std::string err;
			if (fs::exists(f, ec))
				aivc::move_with_sidecars(f, d / f.filename(), err); // el vídeo viaja con su proyecto
		}
	for (auto &e : m.value("exports", json::array())) { // y las exportaciones con perfil
		fs::path f = aivc::from_utf8(e.value("path", ""));
		std::string err;
		if (!f.empty() && fs::exists(f, ec))
			aivc::move_with_sidecars(f, d / f.filename(), err);
	}
	ec.clear();
	fs::rename(d, dest, ec);
	logln("Clip a la papelera: " + u8(dest));
	return {{"ok", !ec}, {"error", ec ? ec.message() : ""}, {"trash", u8(dest)}, {"id", m.value("id", "")}, {"titulo", m.value("title", "")}};
}

static json clip_restore(const std::string &folder)
{
	if (!safe_name(folder))
		return {{"ok", false}, {"error", "nombre no válido"}};
	fs::path from = g_clips_root / "clips" / "_papelera" / fs::u8path(folder), to = g_clips_root / "clips" / fs::u8path(folder);
	std::error_code ec;
	if (!fs::exists(from / "meta.json", ec))
		return {{"ok", false}, {"error", "no está en la papelera"}};
	if (fs::exists(to, ec))
		return {{"ok", false}, {"error", "ya existe un clip con esa carpeta"}};
	std::lock_guard<std::mutex> lk(g_mx);
	fs::rename(from, to, ec);
	if (ec)
		return {{"ok", false}, {"error", ec.message()}};
	json m = read_meta(to), errors = json::array();
	if (m.contains("files") && m["files"].is_object()) // devolver cada vídeo a su carpeta de exportación
		for (auto &[fmt, v] : m["files"].items()) {
			fs::path target = aivc::from_utf8(v.get<std::string>()), inproj = to / target.filename();
			std::string err;
			if (fs::exists(inproj, ec) && !fs::exists(target, ec) && !aivc::move_with_sidecars(inproj, target, err))
				errors.push_back(err);
		}
	for (auto &e : m.value("exports", json::array())) {
		fs::path target = aivc::from_utf8(e.value("path", "")), inproj = to / target.filename();
		std::string err;
		if (!target.empty() && fs::exists(inproj, ec) && !fs::exists(target, ec) && !aivc::move_with_sidecars(inproj, target, err))
			errors.push_back(err);
	}
	logln("Clip restaurado de la papelera: " + folder);
	return {{"ok", errors.empty()}, {"errors", errors}};
}

static json raw_to_trash(const json &names)
{
	json moved = json::array(), errors = json::array();
	json rep = raw_report();
	fs::path trash = g_clips_root / "raw" / "_papelera";
	std::error_code ec;
	fs::create_directories(trash, ec);
	for (auto &n : names) {
		std::string name = n.get<std::string>();
		if (!safe_name(name)) {
			errors.push_back(name + ": nombre no válido");
			continue;
		}
		json info;
		for (auto &f : rep["files"])
			if (f["name"] == name)
				info = f;
		if (info.is_null()) {
			errors.push_back(name + ": no está en raw");
			continue;
		}
		if (!info["clips"].empty() || info.value("in_use", false)) {
			errors.push_back(name + ": la usa algún clip o se está grabando; no se mueve");
			continue;
		}
		fs::rename(g_clips_root / "raw" / fs::u8path(name), trash / fs::u8path(name), ec);
		if (ec)
			errors.push_back(name + ": " + ec.message());
		else
			moved.push_back(name);
		ec.clear();
	}
	logln("Grabaciones movidas a raw/_papelera: " + moved.dump());
	return {{"moved", moved}, {"errors", errors}};
}

static long long dir_bytes(const fs::path &p)
{
	long long t = 0;
	std::error_code ec;
	if (fs::is_regular_file(p, ec))
		return (long long)fs::file_size(p, ec);
	for (auto it = fs::recursive_directory_iterator(p, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
		if (it->is_regular_file(ec))
			t += (long long)it->file_size(ec);
	return t;
}

// Borrado DEFINITIVO de las dos papeleras (y de los másteres de esos clips, que son el mismo vídeo enlazado).
static json trash_empty()
{
	long long freed = 0;
	int clips = 0, raws = 0;
	json errors = json::array();
	std::error_code ec;
	std::lock_guard<std::mutex> lk(g_mx);
	fs::path ct = g_clips_root / "clips" / "_papelera", rt = g_clips_root / "raw" / "_papelera";
	if (fs::exists(ct, ec))
		for (auto &e : fs::directory_iterator(ct, ec)) {
			json m = read_meta(e.path());
			std::string id = m.is_object() ? m.value("id", "") : "";
			long long b = dir_bytes(e.path());
			std::error_code e2;
			fs::remove_all(e.path(), e2);
			if (e2) {
				errors.push_back(u8(e.path().filename()) + ": " + e2.message());
				continue;
			}
			freed += b;
			clips++;
			if (!id.empty() && safe_name(id)) {
				fs::path ms = g_clips_root / "clips" / "Masters" / fs::u8path(id);
				if (fs::exists(ms, e2)) {
					freed += dir_bytes(ms);
					fs::remove_all(ms, e2);
				}
			}
		}
	if (fs::exists(rt, ec))
		for (auto &e : fs::directory_iterator(rt, ec)) {
			long long b = dir_bytes(e.path());
			std::error_code e2;
			fs::remove_all(e.path(), e2);
			if (e2)
				errors.push_back(u8(e.path().filename()) + ": " + e2.message());
			else
				freed += b, raws++;
		}
	logln("Papelera vaciada: " + std::to_string(clips) + " clips, " + std::to_string(raws) + " grabaciones, " + std::to_string(freed) + " bytes");
	return {{"ok", errors.empty()}, {"clips", clips}, {"grabaciones", raws}, {"bytes_liberados", freed}, {"errors", errors}};
}

static json list_clips(); // definida antes; declaración para la biblioteca de JARVIS

// operaciones de la biblioteca para JARVIS. Todo borrado exige "confirmado": true (JARVIS pregunta antes).
static json library_op(const json &a)
{
	std::string ac = a.value("accion", "listar");
	bool conf = a.value("confirmado", false);
	json clips = list_clips();
	std::sort(clips.begin(), clips.end(), [](const json &x, const json &y) { return x.value("id", "") > y.value("id", ""); });
	auto brief = [](const json &m) {
		return json{{"id", m.value("id", "")}, {"titulo", m.value("title", "")}, {"creado", m.value("created", "")},
			    {"duracion_s", m.value("duration_final", m.value("duration_seconds", 0.0))}, {"puntuacion", m.value("score", 0.0)}};
	};
	auto trash_info = []() {
		fs::path ct = g_clips_root / "clips" / "_papelera", rt = g_clips_root / "raw" / "_papelera";
		std::error_code ec;
		int n = 0, r = 0;
		if (fs::exists(ct, ec))
			for (auto &e : fs::directory_iterator(ct, ec))
				n += e.is_directory() ? 1 : 0;
		if (fs::exists(rt, ec))
			for (auto &e : fs::directory_iterator(rt, ec))
				r += e.is_regular_file() ? 1 : 0;
		return json{{"clips_en_papelera", n}, {"grabaciones_en_papelera", r}, {"bytes_papelera", dir_bytes(ct) + dir_bytes(rt)}};
	};
	if (ac == "listar") {
		int n = std::max(1, std::min(50, a.value("cantidad", 10)));
		json out = json::array();
		for (size_t i = 0; i < clips.size() && (int)i < n; i++)
			out.push_back(brief(clips[i]));
		json r = {{"ok", true}, {"total_clips", clips.size()}, {"clips", out}};
		r.update(trash_info());
		return r;
	}
	if (ac == "ver_papelera") {
		json r = trash_info();
		r["ok"] = true;
		return r;
	}
	// elegir clips
	std::vector<json> sel;
	if (ac == "borrar") {
		std::string ids = a.value("ids", "");
		std::stringstream ss(ids);
		std::string tok;
		while (std::getline(ss, tok, ',')) {
			while (!tok.empty() && tok.front() == ' ') tok.erase(tok.begin());
			while (!tok.empty() && tok.back() == ' ') tok.pop_back();
			if (tok.empty())
				continue;
			std::string lt = tok;
			std::transform(lt.begin(), lt.end(), lt.begin(), ::tolower);
			for (auto &c : clips) {
				std::string t = c.value("title", "");
				std::transform(t.begin(), t.end(), t.begin(), ::tolower);
				if (c.value("id", "") == tok || (!lt.empty() && t.find(lt) != std::string::npos)) {
					sel.push_back(c);
					break;
				}
			}
		}
		if (sel.empty())
			return {{"ok", false}, {"resultado", "no encuentro esos clips (usa «listar» para ver ids y títulos)"}};
	} else if (ac == "borrar_ultimos") {
		int n = std::max(1, std::min(500, a.value("cantidad", 1)));
		for (size_t i = 0; i < clips.size() && (int)i < n; i++)
			sel.push_back(clips[i]);
	} else if (ac == "borrar_todos") {
		for (auto &c : clips)
			sel.push_back(c);
	} else if (ac == "borrar_grabaciones") {
		json rep = raw_report(), names = json::array();
		long long b = 0;
		for (auto &f : rep["files"])
			if (f["clips"].empty() && !f.value("in_use", false)) {
				names.push_back(f["name"]);
				b += f.value("bytes", 0LL);
			}
		if (names.empty())
			return {{"ok", true}, {"resultado", "no hay grabaciones sin usar que mover"}};
		if (!conf)
			return {{"ok", false}, {"necesita_confirmacion", true},
				{"resultado", "pregunta al creador: mover a la papelera " + std::to_string(names.size()) + " grabaciones sin usar (" +
						      std::to_string(b / 1048576) + " MB); repite con confirmado=true"}};
		json r = raw_to_trash(names);
		r["ok"] = r["errors"].empty();
		r["resultado"] = std::to_string(r["moved"].size()) + " grabaciones movidas a la papelera (se pueden recuperar)";
		return r;
	} else if (ac == "vaciar_papelera") {
		json t = trash_info();
		if (!conf)
			return {{"ok", false}, {"necesita_confirmacion", true},
				{"resultado", "pregunta al creador: borrar PARA SIEMPRE " + std::to_string(t["clips_en_papelera"].get<int>()) + " clips y " +
						      std::to_string(t["grabaciones_en_papelera"].get<int>()) + " grabaciones de la papelera (" +
						      std::to_string(t["bytes_papelera"].get<long long>() / 1048576) +
						      " MB). No se podrá deshacer. Repite con confirmado=true"}};
		json r = trash_empty();
		r["resultado"] = "papelera vaciada: " + std::to_string(r["clips"].get<int>()) + " clips y " + std::to_string(r["grabaciones"].get<int>()) +
				 " grabaciones borrados, " + std::to_string(r["bytes_liberados"].get<long long>() / 1048576) + " MB liberados";
		return r;
	} else if (ac == "restaurar") {
		std::string ids = a.value("ids", "");
		fs::path ct = g_clips_root / "clips" / "_papelera";
		std::error_code ec;
		json done = json::array(), errors = json::array();
		std::stringstream ss(ids);
		std::string tok;
		while (std::getline(ss, tok, ',')) {
			while (!tok.empty() && tok.front() == ' ') tok.erase(tok.begin());
			while (!tok.empty() && tok.back() == ' ') tok.pop_back();
			bool found = false;
			if (!tok.empty() && fs::exists(ct, ec))
				for (auto &e : fs::directory_iterator(ct, ec)) {
					std::string f = u8(e.path().filename());
					json m = read_meta(e.path());
					std::string t = m.is_object() ? m.value("title", "") : "";
					if (f.rfind(tok, 0) == 0 || (m.is_object() && m.value("id", "") == tok) || t == tok) {
						json r = clip_restore(f);
						(r.value("ok", false) ? done : errors).push_back(t.empty() ? f : t);
						found = true;
						break;
					}
				}
			if (!found && !tok.empty())
				errors.push_back(tok + ": no está en la papelera");
		}
		return {{"ok", errors.empty()}, {"restaurados", done}, {"errores", errors}};
	} else
		return {{"ok", false}, {"resultado", "acción desconocida"}};
	// borrar (a la papelera) los clips elegidos
	if (!conf) {
		json t = json::array();
		for (size_t i = 0; i < sel.size() && i < 8; i++)
			t.push_back(sel[i].value("title", sel[i].value("id", "")));
		return {{"ok", false}, {"necesita_confirmacion", true}, {"clips", t},
			{"resultado", "pregunta al creador: mover " + std::to_string(sel.size()) +
					      " clip(s) a la papelera (se pueden recuperar); repite con confirmado=true"}};
	}
	json done = json::array(), errors = json::array();
	for (auto &c : sel) {
		fs::path d = clip_dir_for(c.value("id", ""));
		if (d.empty()) {
			errors.push_back(c.value("title", "") + ": no encontrado");
			continue;
		}
		json r = clip_to_trash(d);
		(r.value("ok", false) ? done : errors).push_back(c.value("title", c.value("id", "")));
	}
	return {{"ok", errors.empty()}, {"movidos_a_papelera", done.size()}, {"errores", errors},
		{"resultado", std::to_string(done.size()) + " clip(s) movidos a la papelera; se pueden restaurar o vaciar la papelera para borrarlos del todo"}};
}

// ---------------------------------------------------------------------------
// Perfiles de exportación
// ---------------------------------------------------------------------------
static json default_profiles()
{
	return json::array({
		{{"id", "tiktok"}, {"name", "TikTok"}, {"width", 1080}, {"height", 1920}, {"fps", 60}, {"video_kbps", 10000}, {"audio_kbps", 192}, {"max_seconds", 600}, {"folder", ""}, {"builtin", true}},
		{{"id", "instagram"}, {"name", "Instagram Reels"}, {"width", 1080}, {"height", 1920}, {"fps", 30}, {"video_kbps", 8000}, {"audio_kbps", 192}, {"max_seconds", 900}, {"folder", ""}, {"builtin", true}},
		{{"id", "facebook"}, {"name", "Facebook Reels"}, {"width", 1080}, {"height", 1920}, {"fps", 30}, {"video_kbps", 8000}, {"audio_kbps", 192}, {"max_seconds", 90}, {"min_seconds", 3}, {"folder", ""}, {"builtin", true}},
		{{"id", "youtube"}, {"name", "YouTube Shorts"}, {"width", 1080}, {"height", 1920}, {"fps", 60}, {"video_kbps", 12000}, {"audio_kbps", 256}, {"max_seconds", 180}, {"folder", ""}, {"builtin", true}},
		{{"id", "personalizado"}, {"name", "Personalizado"}, {"width", 720}, {"height", 1280}, {"fps", 30}, {"video_kbps", 0}, {"quality", 22}, {"audio_kbps", 160}, {"max_mb", 0}, {"folder", ""}, {"builtin", false}},
	});
}
static json load_profiles()
{
	try {
		json j = json::parse(read_file(g_data_dir / "profiles.json"));
		if (j.is_array() && !j.empty())
			return j;
	} catch (...) {
	}
	return default_profiles();
}
static bool clean_profile(json &p, std::string &err)
{
	std::string id = aivc::safe_base(p.value("id", p.value("name", "")), "");
	for (auto &c : id)
		c = (char)std::tolower((unsigned char)c);
	if (id.empty()) {
		err = "El perfil necesita un nombre";
		return false;
	}
	p["id"] = id;
	auto clampi = [&](const char *k, int lo, int hi, int def) { p[k] = std::max(lo, std::min(hi, p.value(k, def))); };
	clampi("width", 240, 3840, 1080);
	clampi("height", 240, 3840, 1920);
	p["width"] = p["width"].get<int>() / 2 * 2;
	p["height"] = p["height"].get<int>() / 2 * 2;
	clampi("video_kbps", 0, 80000, 0);
	clampi("audio_kbps", 64, 512, 192);
	clampi("quality", 14, 32, 20);
	p["fps"] = std::max(12.0, std::min(120.0, p.value("fps", 30.0)));
	if (p.contains("folder") && p["folder"].is_string() && !p["folder"].get<std::string>().empty()) {
		fs::path f = aivc::from_utf8(p["folder"].get<std::string>());
		if (!f.is_absolute()) {
			err = "La carpeta del perfil debe ser una ruta completa";
			return false;
		}
	}
	return true;
}

// ---------------------------------------------------------------------------
// Publicación automática (preparada): cola, límites por plataforma y protección contra duplicados
// ---------------------------------------------------------------------------
// Límites oficiales conocidos (24 h móviles). El usuario puede bajar el suyo, nunca subir por encima de éstos.
static json platform_policies()
{
	return {
		{"youtube", {{"name", "YouTube Shorts"}, {"cap_24h", 100}, {"default_limit", 6}, {"min_gap_min", 30}, {"auto_allowed", true},
			     {"note", "Cuota por defecto: 100 llamadas videos.insert al día por proyecto. Los proyectos sin verificar suben los vídeos como privados."}}},
		{"tiktok", {{"name", "TikTok"}, {"cap_24h", 15}, {"default_limit", 3}, {"min_gap_min", 60}, {"auto_allowed", false},
			    {"note", "Las directrices de TikTok exigen que el creador revise cada publicación (vista previa, privacidad y declaraciones). Se pone en cola, pero hay que confirmarla a mano. Sin auditoría, solo cuentas privadas."}}},
		{"instagram", {{"name", "Instagram Reels"}, {"cap_24h", 50}, {"default_limit", 6}, {"min_gap_min", 30}, {"auto_allowed", true},
			       {"note", "Meta limita las publicaciones por API en 24 h móviles (50 en la referencia de media_publish)."}}},
		{"facebook", {{"name", "Facebook Reels"}, {"cap_24h", 30}, {"default_limit", 6}, {"min_gap_min", 30}, {"auto_allowed", true}, {"min_seconds", 3}, {"max_seconds", 90},
			      {"note", "La API de Reels admite 30 publicaciones en 24 h móviles por página y vídeos de 3 a 90 segundos."}}},
	};
}
static std::mutex g_pub_mx; // cola y registro de publicaciones

static json load_json_file(const fs::path &p, const json &def)
{
	try {
		return json::parse(read_file(p));
	} catch (...) {
		return def;
	}
}
static json load_autopub()
{
	json s = load_json_file(g_data_dir / "autopublish.json", json::object());
	json pol = platform_policies();
	if (!s.contains("enabled"))
		s["enabled"] = false; // apagada hasta que el usuario la active
	if (!s.contains("dry_run"))
		s["dry_run"] = true; // primero, simulación
	if (!s.contains("min_score"))
		s["min_score"] = 80;
	if (!s.contains("platforms") || !s["platforms"].is_object())
		s["platforms"] = json::object();
	for (auto &[k, v] : pol.items()) {
		json cur = s["platforms"].value(k, json::object());
		if (!cur.contains("enabled"))
			cur["enabled"] = false;
		cur["daily_limit"] = std::max(0, std::min(v["cap_24h"].get<int>(), cur.value("daily_limit", v["default_limit"].get<int>())));
		cur["min_gap_min"] = std::max(v["min_gap_min"].get<int>(), cur.value("min_gap_min", v["min_gap_min"].get<int>()));
		s["platforms"][k] = cur;
	}
	return s;
}

// Huella del contenido: tamaño + primeros y últimos 4 MB (FNV-1a 64). Detecta el mismo vídeo aunque cambie de nombre.
static std::string content_fingerprint(const fs::path &f)
{
	std::ifstream in(f, std::ios::binary);
	if (!in)
		return "";
	std::error_code ec;
	unsigned long long sz = (unsigned long long)fs::file_size(f, ec), h = 1469598103934665603ULL;
	auto mix = [&](const char *b, size_t n) {
		for (size_t i = 0; i < n; i++) {
			h ^= (unsigned char)b[i];
			h *= 1099511628211ULL;
		}
	};
	mix((const char *)&sz, sizeof sz);
	std::vector<char> buf(4 << 20);
	in.read(buf.data(), (std::streamsize)buf.size());
	mix(buf.data(), (size_t)in.gcount());
	if (sz > buf.size() * 2) {
		in.clear();
		in.seekg((std::streamoff)(sz - buf.size()));
		in.read(buf.data(), (std::streamsize)buf.size());
		mix(buf.data(), (size_t)in.gcount());
	}
	char out[17];
	snprintf(out, sizeof out, "%016llx", h);
	return out;
}

static long long epoch_now()
{
	return (long long)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// registro de publicaciones (reales y simuladas)
static json pub_log_load()
{
	return load_json_file(g_data_dir / "publish_log.json", json::array());
}
static void pub_log_add(json e)
{
	std::lock_guard<std::mutex> lk(g_pub_mx);
	json l = pub_log_load();
	e["ts"] = epoch_now();
	e["at"] = now_str();
	l.push_back(e);
	if (l.size() > 2000)
		l.erase(l.begin(), l.begin() + (l.size() - 2000));
	write_file_atomic(g_data_dir / "publish_log.json", l.dump(1));
}

// ¿Ya se publicó (o se está publicando) este contenido o este clip en la plataforma?
static json find_duplicate(const std::string &platform, const std::string &clip_id, const std::string &fp)
{
	json l = pub_log_load();
	long long now = epoch_now();
	for (auto it = l.rbegin(); it != l.rend(); ++it) { // la entrada más reciente de ese contenido decide
		auto &e = *it;
		if (e.value("platform", "") != platform || e.value("simulated", false))
			continue;
		if (!((!fp.empty() && e.value("fingerprint", "") == fp) || e.value("clip_id", "") == clip_id))
			continue;
		std::string st = e.value("status", "");
		if (st == "publicado" || (st == "subiendo" && now - e.value("ts", 0LL) < 7200))
			return e;
		return nullptr; // el último intento falló: se puede reintentar
	}
	return nullptr;
}

// publicaciones reales en las últimas 24 h y minutos desde la última
static void pub_usage(const std::string &platform, int &count24, double &since_last_min, bool simulated)
{
	json l = pub_log_load();
	long long now = epoch_now(), last = 0;
	count24 = 0;
	for (auto &e : l) {
		if (e.value("platform", "") != platform || e.value("simulated", false) != simulated)
			continue;
		std::string st = e.value("status", "");
		if (st != "publicado" && st != "subiendo" && st != "simulado")
			continue;
		long long ts = e.value("ts", 0LL);
		if (now - ts < 86400)
			count24++;
		last = std::max(last, ts);
	}
	since_last_min = last ? (now - last) / 60.0 : 1e9;
}

// ---------------------------------------------------------------------------
// Cola (publish_queue.json): {seen:[ids], items:[...]}
// ---------------------------------------------------------------------------
static json queue_load()
{
	json q = load_json_file(g_data_dir / "publish_queue.json", json::object());
	if (!q.contains("items") || !q["items"].is_array())
		q["items"] = json::array();
	if (!q.contains("seen") || !q["seen"].is_array())
		q["seen"] = json::array();
	return q;
}
static void queue_save(const json &q)
{
	write_file_atomic(g_data_dir / "publish_queue.json", q.dump(1));
}
static std::atomic<int> g_q_seq{0};
static json queue_item(const json &m, const std::string &platform, const std::string &origin)
{
	json pt = m.value("platform_texts", json::object()).value(platform, json::object());
	char qid[48];
	snprintf(qid, sizeof qid, "q%lld-%d", epoch_now(), ++g_q_seq);
	return {{"id", qid},
		{"clip_id", m.value("id", "")},
		{"platform", platform},
		{"title", pt.value("title", m.value("title", ""))},
		{"description", pt.value("description", m.value("description", ""))},
		{"privacy", "public"},
		{"status", "pendiente"},
		{"origin", origin},
		{"score", m.value("score", 0)},
		{"added", now_str()},
		{"attempts", 0}};
}

// Decide si un elemento de la cola puede salir ahora. Devuelve "" si sí, o el motivo.
static std::string queue_gate(const json &item, const json &cfg, const json &acc, bool simulated, std::string &dup_note)
{
	std::string p = item.value("platform", "");
	json pol = platform_policies();
	if (!pol.contains(p))
		return "plataforma desconocida";
	json pc = cfg["platforms"].value(p, json::object());
	if (!pc.value("enabled", false))
		return "plataforma desactivada en la publicación automática";
	if (!simulated && !pol[p].value("auto_allowed", false) && !item.value("confirmed", false))
		return "requiere confirmación del creador";
	fs::path d = clip_dir_for(item.value("clip_id", ""));
	if (d.empty())
		return "el clip ya no existe";
	json m = read_meta(d);
	fs::path f = clip_file(d, m, "9x16");
	std::error_code ec;
	if (!fs::exists(f, ec))
		f = clip_file(d, m, first_fmt(m));
	if (!fs::exists(f, ec))
		return "el vídeo no está en el disco";
	double dur = m.value("duration", 0.0);
	if (pol[p].contains("max_seconds") && dur > pol[p]["max_seconds"].get<double>())
		return "dura " + std::to_string((int)dur) + " s y " + pol[p]["name"].get<std::string>() + " admite hasta " + std::to_string(pol[p]["max_seconds"].get<int>()) + " s";
	if (pol[p].contains("min_seconds") && dur > 0 && dur < pol[p]["min_seconds"].get<double>())
		return "demasiado corto para " + pol[p]["name"].get<std::string>();
	json dup = find_duplicate(p, m.value("id", ""), content_fingerprint(f));
	if (!dup.is_null()) {
		dup_note = dup.value("url", "");
		return "ya publicado en " + pol[p]["name"].get<std::string>() + " el " + dup.value("at", "");
	}	if (!simulated) {
		std::string ak = account_key(p);
		if (!acc.contains(ak) || !acc[ak].value("connected", false))
			return "cuenta no conectada";
	}
	int c24;
	double gap;
	pub_usage(p, c24, gap, simulated);
	int lim = pc.value("daily_limit", 0);
	if (c24 >= lim)
		return "límite diario alcanzado (" + std::to_string(c24) + "/" + std::to_string(lim) + " en 24 h)";
	if (gap < pc.value("min_gap_min", 30))
		return "espera mínima entre publicaciones (" + std::to_string((int)gap) + "/" + std::to_string(pc.value("min_gap_min", 30)) + " min)";

	return "";
}

// ---------------------------------------------------------------------------
// AI Reaction Studio: memoria compartida con el plugin y el motor de visión
// ---------------------------------------------------------------------------
struct ReactionShm {
	aivc_live_shm *live = nullptr;
	aivc_state_shm *st = nullptr;
	aivc_control_shm *ctl = nullptr;
#ifdef _WIN32
	HANDLE hl = nullptr, hs = nullptr, hc = nullptr;
	template <typename T> static T *open(const wchar_t *name, HANDLE &h)
	{
		if (!h)
			h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
		if (!h)
			return nullptr;
		return (T *)MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(T));
	}
	void ensure()
	{
		if (!live)
			live = open<aivc_live_shm>(AIVC_SHM_LIVE, hl);
		if (!ctl)
			ctl = open<aivc_control_shm>(AIVC_SHM_CONTROL, hc);
		if (!st)
			st = open<aivc_state_shm>(AIVC_SHM_STATE, hs);
	}
#else
	void ensure() {}
#endif
};
static ReactionShm g_rs;
static std::mutex g_rs_mx;

template <typename T> static bool seq_copy(const T *src, T &dst)
{
	for (int i = 0; i < 4; i++) {
		uint32_t s0 = src->seq;
		if (s0 & 1)
			continue;
		memcpy(&dst, (const void *)src, sizeof(T));
		if (src->seq == s0)
			return true;
	}
	return false;
}

static json studio_live(uint32_t since)
{
	std::lock_guard<std::mutex> lk(g_rs_mx);
	g_rs.ensure();
	json out = {{"online", false}};
	if (!g_rs.live || g_rs.live->magic != AIVC_VISION_MAGIC)
		return out;
	static aivc_live_shm L;
	if (!seq_copy(g_rs.live, L))
		return out;
	out["online"] = true;
	out["plugin"] = {{"gestures", L.gestures_on != 0},    {"director", L.director_on != 0}, {"calibration", L.calibration != 0},
			 {"cam_visible", L.cam_visible != 0}, {"engine", L.engine_running != 0}, {"armed", L.reserved[0] != 0},
			 {"dragging", L.reserved[1] != 0},   {"cam", {L.cam_x, L.cam_y, L.cam_w, L.cam_h}}, {"canvas", {L.canvas_w, L.canvas_h}},
			 {"cam_source", L.cam_source},	     {"content_source", L.content_source}, {"layout", L.layout},
			 {"last_action", L.last_action},     {"pending", L.pending}, {"director_reason", L.director_reason}};
	{ // Viral Moments Director
		json fx = json::array();
		uint32_t head = L.fx_head;
		for (uint32_t k = 0; k < 16 && k < head; k++) {
			auto &r = L.fx[(head - k) % 16];
			if (r.id != head - k)
				continue;
			fx.push_back({{"id", r.id}, {"age", r.age}, {"effect", r.effect}, {"gesture", r.gesture}, {"label", r.label}, {"moment", r.moment_id}});
		}
		out["moment"] = {{"vmd", L.vmd_on != 0},	 {"open", L.moment_open != 0}, {"id", L.moment_id},	   {"trigger", L.moment_trigger},
				 {"age", L.moment_age},		 {"level", L.moment_level},    {"left", L.moment_left},	   {"fx_count", L.moment_fx},
				 {"total", L.moments_total}, {"last_file", L.last_moment_file}, {"fx_head", head}, {"fx", fx}};
	}
	{ // Jarvis Hand Control: perfil, estado real de OBS y registro de órdenes
		static const char *PROF[] = {"off", "obs", "director", "composicion"};
		json cmds = json::array();
		uint32_t head = L.cmd_head;
		for (uint32_t k = 0; k < 16 && k < head; k++) {
			auto &c = L.cmd[(head - k) % 16];
			if (c.id != head - k)
				continue;
			cmds.push_back({{"id", c.id},	       {"age", std::round(c.age * 10) / 10}, {"trigger", c.trigger}, {"action", c.action},
					{"target", c.target}, {"result", c.result},		    {"status", c.status},   {"latency_ms", std::round(c.latency_ms)}});
		}
		uint64_t now = 0;
#ifdef _WIN32
		LARGE_INTEGER f, c;
		QueryPerformanceFrequency(&f);
		QueryPerformanceCounter(&c);
		now = (uint64_t)((double)c.QuadPart * 1e9 / (double)f.QuadPart);
#endif
		double state_age = now && L.obs_state_ns ? (double)(now - L.obs_state_ns) / 1e9 : -1;
		out["jarvis"] = {{"profile", L.profile < 4 ? PROF[L.profile] : "off"},
				 {"obs_ok", L.obs_ok != 0},
				 {"state_age", std::round(state_age * 10) / 10},
				 {"rec", L.rec_active != 0},
				 {"rec_paused", L.rec_paused != 0},
				 {"stream", L.stream_active != 0},
				 {"studio_mode", L.studio_mode != 0},
				 {"transitioning", L.transitioning != 0},
				 {"mic_muted", (int)L.mic_muted},
				 {"desktop_muted", (int)L.desktop_muted},
				 {"scene", L.scene},
				 {"transition", L.transition},
				 {"select_active", L.select_active != 0},
				 {"select_scene", L.select_scene},
				 {"select_left", L.select_left},
				 {"pending", L.pending_confirm},
				 {"confirm_left", L.confirm_left},
				 {"last_move", L.last_move},
				 {"last_move_age", L.last_move_age},
				 {"practice", L.practice != 0},
				 {"cmd_head", head},
				 {"cmds", cmds},
				 {"ui_queue_ms", std::round(L.ui_queue_ms)},
				 {"ui_task_ms", std::round(L.ui_task_ms * 10) / 10},
				 {"tick_gap_ms", std::round(L.tick_gap_ms)},
				 {"mic_db", L.mic_db},
				 {"mic_base_db", L.mic_base_db}};
	}
	if (!g_rs.st || g_rs.st->magic != AIVC_VISION_MAGIC) {
		out["engine"] = {{"status", L.engine_running ? "arrancando" : "detenido"}};
		return out;
	}
	static aivc_state_shm S;
	if (!seq_copy(g_rs.st, S))
		return out;
	static const char *ST[] = {"arrancando", "listo", "sin fotogramas", "error"};
	out["engine"] = {{"status", S.status < 4 ? ST[S.status] : "?"}, {"message", S.message}, {"fps", std::round(S.fps * 10) / 10},
			 {"ms_hands", std::round(S.ms_hands * 10) / 10}, {"ms_face", std::round(S.ms_face * 10) / 10},
			 {"provider", S.provider ? "GPU (DirectML)" : "CPU"}, {"cpu_pct", std::round(S.cpu_pct * 10) / 10},
			 {"mem_mb", std::round(S.mem_mb * 10) / 10}};
	json hands = json::array();
	for (int i = 0; i < 2; i++) {
		const aivc_hand &h = S.hands[i];
		if (!h.present)
			continue;
		json lm = json::array();
		for (int k = 0; k < 21; k++)
			lm.push_back({std::round(h.lm[k][0] * 1000) / 1000, std::round(h.lm[k][1] * 1000) / 1000});
		hands.push_back({{"slot", i}, {"gesture", aivc_gesture_id(h.gesture)}, {"raw", aivc_gesture_id(h.raw_gesture)}, {"pinch", h.pinch},
				 {"fingers", h.fingers}, {"right", h.right != 0}, {"score", h.score}, {"lm", lm}});
	}
	out["hands"] = hands;
	out["face"] = {{"present", S.face_present != 0}, {"box", {S.face_box[0], S.face_box[1], S.face_box[2], S.face_box[3]}}};
	static const char *EX[] = {"enfado", "asco", "miedo", "alegría", "neutral", "tristeza", "sorpresa"};
	json ex = json::object();
	for (int i = 0; i < AIVC_EXPR; i++)
		ex[EX[i]] = std::round(S.expr[i] * 100) / 100;
	out["expr"] = ex;
	out["signals"] = {{"smile", S.smile}, {"surprise", S.surprise}, {"intensity", S.intensity}, {"motion", S.motion}};
	out["content"] = {{"valid", S.content_valid != 0}, {"busy", {S.content_busy[0], S.content_busy[1], S.content_busy[2], S.content_busy[3]}}};
	json ev = json::array();
	uint32_t head = S.event_head;
	for (uint32_t id = head > 12 ? head - 12 : 1; id <= head && head; id++) {
		const aivc_event_rec &e = S.events[id % AIVC_EVENTS];
		if (e.id != id || id <= since)
			continue;
		ev.push_back({{"id", id}, {"type", aivc_event_id(e.type)}, {"gesture", e.type == AIVC_E_GESTURE ? aivc_gesture_id(e.a) : ""}});
	}
	out["events"] = ev;
	out["event_head"] = head;
	return out;
}

static bool studio_cmd(const json &b, std::string &err)
{
	static const std::map<std::string, uint32_t> T = {
		{"gestures", AIVC_C_SET_GESTURES},	  {"director", AIVC_C_SET_DIRECTOR}, {"calibration", AIVC_C_SET_CALIBRATION},
		{"recalibrate", AIVC_C_RECALIBRATE}, {"layout", AIVC_C_APPLY_LAYOUT},   {"cam_visible", AIVC_C_CAM_VISIBLE},
		{"reload", AIVC_C_RELOAD_CONFIG},    {"confirm", AIVC_C_CONFIRM},	   {"nudge", AIVC_C_NUDGE},
		{"setup_feed", AIVC_C_SETUP_FEED},   {"remove_feed", AIVC_C_REMOVE_FEED}, {"moment", AIVC_C_MOMENT},
		{"fx", AIVC_C_FX},		     {"fx_undo", AIVC_C_FX_UNDO}, {"jarvis_action", AIVC_C_JARVIS_ACTION},
		{"jarvis_refresh", AIVC_C_JARVIS_REFRESH}, {"jarvis_simulate", AIVC_C_JARVIS_SIMULATE},
		{"vcanvas", AIVC_C_VCANVAS},	     {"obs_ctl", AIVC_C_OBS_CTL}};
	auto it = T.find(b.value("type", ""));
	if (it == T.end()) {
		err = "orden desconocida";
		return false;
	}
	std::lock_guard<std::mutex> lk(g_rs_mx);
	g_rs.ensure();
	if (!g_rs.ctl || g_rs.ctl->magic != AIVC_VISION_MAGIC) {
		err = "OBS no está abierto con PRO para OBS Studio 0.5";
		return false;
	}
	uint32_t id = g_rs.ctl->head + 1;
	aivc_cmd_rec &c = g_rs.ctl->cmds[id % AIVC_CMDS];
	memset(&c, 0, sizeof(c));
	c.type = it->second;
	c.a = (uint32_t)b.value("a", 0);
	c.x = b.value("x", 0.0f);
	c.y = b.value("y", 0.0f);
	c.dx = b.value("dx", 0.0f);
	snprintf(c.text, sizeof(c.text), "%s", b.value("text", "").c_str());
	c.id = id;
#ifdef _WIN32
	MemoryBarrier();
#endif
	g_rs.ctl->head = id;
	return true;
}

static json studio_default_config()
{
	return {{"gestures_enabled", false},
		{"director_enabled", false},
		{"require_activation", true},
		{"invert_x", true},
		{"gain", 1.8},
		{"arm_seconds", 12},
		{"gpu", "cpu"},
		{"camera_source", ""},
		{"content_source", ""},
		{"gestures", {{"stable_frames", 4}, {"repeat_cooldown", 1.2}, {"swipe_distance", 0.22}, {"deadzone", 0.012}}},
		{"director", {{"small", 0.22}, {"large", 0.34}}},
		{"profile", "director"},
		{"jarvis",
		 {{"practice", false},
		  {"sensitivity", 1.0},
		  {"pre_still", 0.18},
		  {"move_min", 0.08},
		  {"move_max", 0.7},
		  {"refractory", 0.45},
		  {"zone", json::array({0.0, 0.0, 1.0, 1.0})},
		  {"cooldown", 1.0},
		  {"confirm_timeout", 4.0},
		  {"combo_window", 0.7},
		  {"select_timeout", 5.0},
		  {"scene_select", true},
		  {"confirm_key", "push"},
		  {"cancel_key", "pull"},
		  {"confirm_actions", json::array({{{"action", "record_stop"}}, {{"action", "stream_stop"}}, {{"action", "stream_start"}}, {{"action", "stream_toggle"}}})},
		  {"map",
		   {{"move_right", "scene_next"},
		    {"move_left", "scene_prev"},
		    {"move_up", "record_pause_toggle"},
		    {"move_down", "mic_toggle"},
		    {"roll_cw", "transition_next"},
		    {"roll_ccw", "transition_prev"},
		    {"open_palm", "none"},
		    {"fist", "none"},
		    {"thumbs_up", "none"},
		    {"thumbs_down", "none"},
		    {"point", "none"},
		    {"two", "none"},
		    {"three", "none"},
		    {"four", "none"}}},
		  {"patterns",
		   json::array({{{"name", "Iniciar grabación"}, {"steps", json::array({{{"key", "move_up"}}, {{"key", "move_up"}}})}, {"action", "record_start"}},
				{{"name", "Detener grabación"}, {"steps", json::array({{{"key", "move_down"}}, {{"key", "move_down"}}})}, {"action", "record_stop"}},
				{{"name", "Audio del escritorio"}, {"steps", json::array({{{"key", "roll_cw"}}, {{"key", "roll_ccw"}}})}, {"action", "desktop_toggle"}}})},
		  {"mic_source", ""},
		  {"desktop_source", ""}}},
		{"vmd",
		 {{"mode", "momentos"},
		  {"window", 12},
		  {"max_window", 25},
		  {"hold_after_fx", 2.5},
		  {"map",
		   {{"open_palm", "none"},
		    {"point", "impact_zoom"},
		    {"two", "split"},
		    {"three", "preset:Destacar momento"},
		    {"four", "glitch"},
		    {"thumbs_up", "reaction_highlight"},
		    {"thumbs_down", "freeze"},
		    {"fist", "undo"},
		    {"pinch", "none"},
		    {"swipe_left", "slide_h"},
		    {"swipe_right", "slide_h"},
		    {"swipe_up", "slide_v"},
		    {"swipe_down", "slide_v"},
		    {"spread", "cam_bigger"},
		    {"squeeze", "cam_smaller"},
		    {"hands_apart", "spin"},
		    {"hands_closer", "flash"}}},
		  {"fx", json::object()},
		  {"presets",
		   json::array({{{"name", "Destacar momento"},
				 {"steps", json::array({{{"effect", "impact_zoom"}, {"at", 0.0}, {"dur", 0.6}, {"intensity", 1.0}},
							{{"effect", "flash"}, {"at", 0.05}, {"dur", 0.35}, {"intensity", 1.0}},
							{{"effect", "reaction_highlight"}, {"at", 0.5}, {"dur", 2.2}, {"intensity", 1.0}},
							{{"effect", "slide_h"}, {"at", 2.6}, {"dur", 0.45}, {"intensity", 0.8}}})}},
				{{"name", "Locura"},
				 {"steps", json::array({{{"effect", "glitch"}, {"at", 0.0}, {"dur", 0.8}, {"intensity", 1.0}},
							{{"effect", "spin"}, {"at", 0.2}, {"dur", 0.7}, {"intensity", 1.0}},
							{{"effect", "flash"}, {"at", 0.9}, {"dur", 0.3}, {"intensity", 1.0}},
							{{"effect", "cam_bigger"}, {"at", 1.0}, {"dur", 2.5}, {"intensity", 1.0}}})}},
				{{"name", "Pausa dramática"},
				 {"steps", json::array({{{"effect", "freeze"}, {"at", 0.0}, {"dur", 1.2}, {"intensity", 1.0}},
							{{"effect", "impact_zoom"}, {"at", 0.0}, {"dur", 1.2}, {"intensity", 0.6}},
							{{"effect", "flash"}, {"at", 1.2}, {"dur", 0.3}, {"intensity", 0.8}}})}}})}}},
		{"actions",
		 {{"open_palm", "activate"},
		  {"fist", "cancel"},
		  {"thumbs_up", "confirm"},
		  {"thumbs_down", "cancel"},
		  {"point", "none"},
		  {"two", "next_layout"},
		  {"three", "save_clip"},
		  {"four", "toggle_director"},
		  {"pinch", "move_cam"},
		  {"spread", "none"},
		  {"squeeze", "none"},
		  {"swipe_left", "cam_left"},
		  {"swipe_right", "cam_right"},
		  {"swipe_up", "cam_up"},
		  {"swipe_down", "cam_down"},
		  {"two_hands", "resize_two_hands"}}},
		{"confirm", json::array({{{"action", "toggle_cam"}}, {{"action", "toggle_recording"}}, {{"action", "next_scene"}}, {{"action", "prev_scene"}}})},
		{"sequences", json::array({{{"steps", {"fist", "open_palm"}}, {"action", "toggle_cam"}}})},
		{"layouts", json::array({
				    {{"name", "PiP abajo derecha"}, {"x", 0.74}, {"y", 0.69}, {"w", 0.23}, {"shape", "rounded"}, {"opacity", 1.0}, {"border", 6}},
				    {{"name", "Cámara redonda"}, {"x", 0.78}, {"y", 0.62}, {"w", 0.19}, {"shape", "circle"}, {"opacity", 1.0}, {"border", 8}},
				    {{"name", "PiP arriba izquierda"}, {"x", 0.03}, {"y", 0.04}, {"w", 0.23}, {"shape", "rounded"}, {"opacity", 1.0}, {"border", 6}},
				    {{"name", "Cámara destacada"}, {"x", 0.58}, {"y", 0.40}, {"w", 0.39}, {"shape", "rounded"}, {"opacity", 1.0}, {"border", 6}},
				    {{"name", "Pantalla dividida"}, {"x", 0.5}, {"y", 0.0}, {"w", 0.5}, {"shape", "none"}, {"opacity", 1.0}, {"border", 0},
				     {"split", true}, {"content_x", 0.0}, {"content_y", 0.0}, {"content_w", 0.5}, {"content_h", 1.0}},
			    })}};
}

static json studio_config()
{
	json d = studio_default_config();
	try {
		json f = json::parse(read_file(g_data_dir / "reaction_studio.json"));
		for (auto &[k, v] : f.items())
			d[k] = v;
	} catch (...) {
	}
	return d;
}

static void publish_thread(fs::path dir, std::string platform, std::string file, std::string title, std::string desc,
			   std::string privacy, std::string job);

// Hilo de la publicación automática: apagado salvo que el usuario lo active; en simulación no sube nada.
static void autopublish_loop()
{
	bool first = true;
	for (;;) {
		std::this_thread::sleep_for(std::chrono::seconds(first ? 5 : 30));
		json cfg = load_autopub();
		std::lock_guard<std::mutex> lk(g_pub_mx);
		json q = queue_load();
		std::set<std::string> seen;
		for (auto &x : q["seen"])
			seen.insert(x.get<std::string>());
		bool changed = false;
		// 1) clips nuevos → a la cola (los que ya existían al arrancar no se publican nunca solos)
		json clips = list_clips();
		bool init = q.value("initialized", false) == false;
		for (auto &m : clips) {
			std::string id = m.value("id", "");
			if (id.empty() || seen.count(id) || m.value("status", "") == "procesando")
				continue;
			seen.insert(id);
			q["seen"].push_back(id);
			changed = true;
			if (init || !cfg.value("enabled", false) || m.value("status", "") != "listo")
				continue;
			if (m.value("event_role", "principal") == "duplicado" || m.value("score", 0) < cfg.value("min_score", 80))
				continue;
			for (auto &[p, pc] : cfg["platforms"].items())
				if (pc.value("enabled", false))
					q["items"].push_back(queue_item(m, p, "auto"));
		}
		if (init) {
			q["initialized"] = true;
			changed = true;
		}
		// 2) sacar como mucho un elemento por vuelta
		if (cfg.value("enabled", false)) {
			bool sim = cfg.value("dry_run", true);
			json acc = sim ? json::object() : accounts_status();
			for (auto &it : q["items"]) {
				if (it.value("status", "") != "pendiente")
					continue;
				std::string dup;
				std::string why = queue_gate(it, cfg, acc, sim, dup);
				if (!why.empty()) {
					if (why.rfind("ya publicado", 0) == 0 || why == "el clip ya no existe" || why.find("admite hasta") != std::string::npos ||
					    why.rfind("demasiado corto", 0) == 0) {
						it["status"] = "bloqueado";
						it["dup_url"] = dup;
					}
					if (it.value("reason", "") != why)
						changed = true;
					it["reason"] = why;
					continue;
				}
				fs::path d = clip_dir_for(it.value("clip_id", ""));
				json m = read_meta(d);
				fs::path f = clip_file(d, m, "9x16");
				std::error_code ec;
				if (!fs::exists(f, ec))
					f = clip_file(d, m, first_fmt(m));
				std::string p = it.value("platform", "");
				it["attempts"] = it.value("attempts", 0) + 1;
				changed = true;
				if (sim) {
					it["status"] = "simulado";
					it["reason"] = "Simulación: se habría publicado ahora";
					it["done"] = now_str();
					g_pub_mx.unlock(); // pub_log_add bloquea por su cuenta
					pub_log_add({{"platform", p}, {"clip_id", it["clip_id"]}, {"fingerprint", content_fingerprint(f)}, {"status", "simulado"},
						     {"simulated", true}, {"title", it["title"]}, {"origin", it.value("origin", "")}});
					g_pub_mx.lock();
					logln("Publicación automática (simulación): " + p + " · " + it.value("title", ""));
				} else {
					it["status"] = "enviado";
					it["reason"] = "";
					it["done"] = now_str();
					std::string job = add_job("publish", p + " · " + it.value("title", "") + " (automática)");
					std::thread(publish_thread, d, p, u8(f), it.value("title", ""), it.value("description", ""), it.value("privacy", "public"), job).detach();
					logln("Publicación automática: " + p + " · " + it.value("title", ""));
				}
				break;
			}
		}
		if (changed)
			queue_save(q);
		first = false;
	}
}

static void publish_thread(fs::path dir, std::string platform, std::string file, std::string title, std::string desc,
			   std::string privacy, std::string job)
{
	update_publish(dir, platform, {{"status", "subiendo"}, {"progress", 0.0}, {"error", ""}, {"at", now_str()}});
	set_job(job, "subiendo", 0);
	std::string clip_id = read_meta(dir).value("id", ""), fp = content_fingerprint(fs::u8path(file));
	pub_log_add({{"platform", platform}, {"clip_id", clip_id}, {"fingerprint", fp}, {"status", "subiendo"}, {"title", title}});
	json tokens, app = app_config();
	{
		std::lock_guard<std::mutex> lk(g_mx);
		tokens = load_tokens();
	}
	PublishRequest rq{platform, file, title, desc, privacy};
	double lastp = -1;
	auto res = publish_video(rq, tokens, app, [&](double p) {
		if (p - lastp >= 0.05 || p >= 1.0) {
			lastp = p;
			update_publish(dir, platform, {{"progress", p}});
			set_job(job, "subiendo", p);
		}
	});
	{
		std::lock_guard<std::mutex> lk(g_mx);
		json cur = load_tokens(); // conservar renovaciones de token
		for (auto &[k, v] : tokens.items())
			cur[k] = v;
		save_tokens(cur);
	}
	if (res.ok) {
		update_publish(dir, platform, {{"status", "publicado"}, {"progress", 1.0}, {"id", res.id}, {"url", res.url},
					       {"note", res.note}, {"at", now_str()}});
		set_job(job, "publicado", 1, res.note);
		pub_log_add({{"platform", platform}, {"clip_id", clip_id}, {"fingerprint", fp}, {"status", "publicado"}, {"title", title}, {"url", res.url}});
		logln("Publicado en " + platform + ": " + res.url + " " + res.note);
	} else {
		update_publish(dir, platform, {{"status", "error"}, {"error", res.error}, {"at", now_str()}});
		set_job(job, "error", 0, res.error);
		pub_log_add({{"platform", platform}, {"clip_id", clip_id}, {"fingerprint", fp}, {"status", "error"}, {"title", title}, {"error", res.error}});
		logln("Error al publicar en " + platform + ": " + res.error);
	}
}

// ---------------------------------------------------------------------------
// Servidor
// ---------------------------------------------------------------------------

static void json_reply(httplib::Response &res, const json &j, int status = 200)
{
	res.status = status;
	res.set_header("Cache-Control", "no-store");
	res.set_content(j.dump(), "application/json; charset=utf-8");
}

static json body_json(const httplib::Request &req)
{
	try {
		return json::parse(req.body);
	} catch (...) {
		return json::object();
	}
}

#include "studio_pro.inc.cpp"

static std::string page_msg(const std::string &title, const std::string &msg, bool ok)
{
	return "<!DOCTYPE html><html><head><meta charset='utf-8'><title>PRO para OBS Studio</title><style>body{font-family:Segoe UI,"
	       "system-ui;background:#0b0d12;color:#e9ecf2;display:grid;place-items:center;height:100vh;margin:0}"
	       ".c{background:#151924;padding:32px 40px;border-radius:16px;max-width:520px;text-align:center}"
	       "h1{font-size:22px;color:" +
	       std::string(ok ? "#3ddc97" : "#ff6b6b") + "}</style></head><body><div class='c'><h1>" + title + "</h1><p>" + msg +
	       "</p><p>Ya puedes cerrar esta pestaña y volver al Panel del Creador.</p></div>"
	       "<script>setTimeout(()=>{try{window.close()}catch(e){}},2500)</script></body></html>";
}

int studio_main(int argc, char **argv)
{
	for (int i = 1; i < argc; i++) {
		std::string a = argv[i];
		auto next = [&]() { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
		if (a == "--clips")
			g_clips_root = fs::u8path(next());
		else if (a == "--engine")
			g_engine = fs::u8path(next());
		else if (a == "--port")
			g_port = std::atoi(next().c_str());
		else if (a == "--version") {
			std::cout << STUDIO_VERSION << "\n";
			return 0;
		}
	}
#ifdef _WIN32
	wchar_t *la = nullptr;
	if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &la))) {
		g_data_dir = fs::path(la) / L"AIViralClips";
		CoTaskMemFree(la);
	}
#else
	g_data_dir = fs::path(getenv("HOME") ? getenv("HOME") : "/tmp") / ".aiviralclips";
#endif
	fs::create_directories(g_data_dir);
	g_log.open(g_data_dir / "studio.log", std::ios::app);
	json st = load_settings();
	if (g_clips_root.empty())
		g_clips_root = fs::u8path(st.value("clips_root", ""));
	if (g_clips_root.empty())
		g_clips_root = g_data_dir / "clips";
	fs::create_directories(g_clips_root / "clips");
	if (g_engine.empty()) {
		g_engine = exe_dir() / "aivc-engine.exe";
		if (!fs::exists(g_engine))
			g_engine = exe_dir() / "aivc-engine";
	}
	st["clips_root"] = u8(g_clips_root);
	save_settings(st);
	g_web = exe_dir() / "web";
	logln(std::string("PRO para OBS Studio ") + STUDIO_VERSION + " · clips: " + u8(g_clips_root) + " · motor: " + u8(g_engine));

	httplib::Server srv;
	srv.set_payload_max_length(4 * 1024 * 1024);
	srv.new_task_queue = [] { return new httplib::ThreadPool(12); }; // + vistas previas verticales en directo (MJPEG)

	// interfaz
	srv.Get("/", [](const httplib::Request &, httplib::Response &res) { serve_file(g_web / "index.html", res); });
	srv.Get(R"(/web/([A-Za-z0-9_.\-]+))", [](const httplib::Request &req, httplib::Response &res) {
		std::string n = req.matches[1];
		if (!safe_name(n)) {
			res.status = 400;
			return;
		}
		serve_file(g_web / n, res);
	});

	// reproductor oficial de YouTube incrustado (para la fuente de navegador de OBS)
	srv.Get("/player", [](const httplib::Request &, httplib::Response &res) { serve_file(g_web / "player.html", res); });

	// vídeo real de un clip (dondequiera que esté guardado)
	srv.Get(R"(/file/([A-Za-z0-9\-]+)/([0-9x]+))", [](const httplib::Request &req, httplib::Response &res) {
		fs::path d = clip_dir_for(req.matches[1]);
		if (d.empty()) {
			res.status = 404;
			return;
		}
		serve_file(clip_file(d, read_meta(d), req.matches[2]), res);
	});

	srv.Get("/api/storage", [](const httplib::Request &, httplib::Response &res) {
		json s = load_storage();
		json_reply(res, {{"root", dir_status(g_clips_root)},
				 {"raw", dir_status(g_clips_root / "raw")},
				 {"projects", dir_status(g_clips_root / "clips")},
				 {"exports", dir_status(exports_dir())},
				 {"masters", dir_status(masters_dir())},
				 {"keep_masters", s.value("keep_masters", true)},
				 {"root_pending", s.value("root", "") != "" && aivc::from_utf8(s.value("root", "")).make_preferred() != fs::path(g_clips_root).make_preferred()
						  ? s.value("root", "") : ""}});
	});
	srv.Post("/api/storage", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req), s = load_storage();
		if (b.contains("keep_masters") && b["keep_masters"].is_boolean())
			s["keep_masters"] = b["keep_masters"];
		for (auto k : {"exports", "root", "masters"}) {
			if (!b.contains(k) || !b[k].is_string() || b[k].get<std::string>().empty())
				continue;
			fs::path p = aivc::from_utf8(b[k].get<std::string>()).make_preferred();
			std::string err;
			if (!p.is_absolute())
				return json_reply(res, {{"error", "Usa una ruta completa, por ejemplo D:\\Clips"}}, 400);
			if (!aivc::writable_dir(p, err))
				return json_reply(res, {{"error", err + " (" + u8(p) + ")"}}, 400);
			s[k] = u8(p);
		}
		{
			std::lock_guard<std::mutex> lk(g_mx);
			fs::create_directories(g_data_dir);
			write_file_atomic(aivc::storage_file(g_data_dir), s.dump(2));
		}
		logln("Almacenamiento actualizado: " + s.dump());
		json_reply(res, {{"ok", true}, {"storage", s}});
	});
	srv.Post("/api/storage/pick", [](const httplib::Request &, httplib::Response &res) {
#ifdef _WIN32
		CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
		BROWSEINFOW bi{};
		bi.lpszTitle = L"PRO para OBS Studio — Elige la carpeta";
		bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
		bi.hwndOwner = GetForegroundWindow();
		PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
		std::string path;
		if (pidl) {
			wchar_t buf[MAX_PATH * 2];
			if (SHGetPathFromIDListW(pidl, buf))
				path = u8(fs::path(buf));
			CoTaskMemFree(pidl);
		}
		CoUninitialize();
		json_reply(res, {{"path", path}});
#else
		json_reply(res, {{"path", ""}});
#endif
	});
	srv.Post("/api/open-browser", [](const httplib::Request &req, httplib::Response &res) {
		std::string frag = body_json(req).value("hash", "");
		std::string url = "http://127.0.0.1:" + std::to_string(g_port) + "/" + (frag.empty() ? "" : "#" + frag);
#ifdef _WIN32
		std::wstring w(url.begin(), url.end());
		ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#endif
		json_reply(res, {{"ok", true}});
	});

	// archivos de clips
	srv.Get(R"(/media/([^/]+)/([^/]+))", [](const httplib::Request &req, httplib::Response &res) {
		std::string folder = req.matches[1], file = req.matches[2];
		if (!safe_name(folder) || !safe_name(file)) {
			res.status = 400;
			return;
		}
		serve_file(g_clips_root / "clips" / fs::u8path(folder) / fs::u8path(file), res);
	});
	srv.Get(R"(/trash-media/([^/]+)/([^/]+))", [](const httplib::Request &req, httplib::Response &res) {
		std::string folder = req.matches[1], file = req.matches[2];
		if (!safe_name(folder) || !safe_name(file)) {
			res.status = 400;
			return;
		}
		serve_file(g_clips_root / "clips" / "_papelera" / fs::u8path(folder) / fs::u8path(file), res);
	});
	srv.Get(R"(/source/([A-Za-z0-9\-]+))", [](const httplib::Request &req, httplib::Response &res) {
		fs::path d = clip_dir_for(req.matches[1]);
		json m = d.empty() ? json() : read_meta(d);
		if (!m.is_object()) {
			res.status = 404;
			return;
		}
		serve_file(fs::u8path(m.value("source_clip", "")), res);
	});

	// API
	// Repuntuar la biblioteca con la puntuación v2 (no toca grabaciones; guarda meta.v1.json antes de cambiar)
	srv.Post("/api/rescore", [](const httplib::Request &req, httplib::Response &res) {
		bool apply = body_json(req).value("apply", false);
		{
			std::lock_guard<std::mutex> lk(g_mx);
			for (auto &j : g_jobs)
				if (j.kind == "rescore" && j.status != "listo" && j.status != "error")
					return json_reply(res, {{"error", "Ya se está repuntuando la biblioteca"}}, 409);
		}
		std::string job = add_job("rescore", apply ? "Repuntuar biblioteca (v2)" : "Informe de puntuación v2");
		std::thread([job, apply]() {
			set_job(job, "procesando", 0.1, "analizando cada clip");
			std::vector<std::string> args = {"--rescore-all", u8(g_clips_root)};
			if (apply)
				args.push_back("--apply");
			int rc = run_engine(args, g_data_dir / "rescore_run.log");
			set_job(job, rc == 0 ? "listo" : "error", 1, rc == 0 ? "ver rescore_report.json" : "ver rescore.log");
		}).detach();
		json_reply(res, {{"ok", true}, {"job", job}});
	});
	srv.Get("/api/rescore/report", [](const httplib::Request &, httplib::Response &res) {
		try {
			json_reply(res, json::parse(read_file(g_clips_root / "rescore_report.json")));
		} catch (...) {
			json_reply(res, {{"error", "Aún no hay informe"}}, 404);
		}
	});
	srv.Post("/api/capture/save", [](const httplib::Request &, httplib::Response &res) {
		json o = obs_status();
		if (!o.value("online", false))
			return json_reply(res, {{"error", "OBS no está abierto con PRO para OBS Studio"}}, 409);
		if (!o.value("ring_active", false))
			return json_reply(res, {{"error", "El búfer de captura no está activo (Herramientas > PRO para OBS Studio)"}}, 409);
		if (!write_file_atomic(g_data_dir / "save_request", now_str()))
			return json_reply(res, {{"error", "No se pudo enviar la petición a OBS"}}, 500);
		logln("Clip pedido desde el panel");
		json_reply(res, {{"ok", true}});
	});
	srv.Get("/api/status", [](const httplib::Request &, httplib::Response &res) {
		json jobs = json::array();
		{
			std::lock_guard<std::mutex> lk(g_mx);
			for (auto &j : g_jobs)
				jobs.push_back({{"id", j.id}, {"kind", j.kind}, {"label", j.label}, {"status", j.status},
						{"progress", j.progress}, {"detail", j.detail}, {"started", j.started}});
		}
		json_reply(res, {{"version", STUDIO_VERSION},
				 {"clips_root", u8(g_clips_root)},
				 {"engine", u8(g_engine)},
				 {"engine_found", fs::exists(g_engine)},
				 {"jobs", jobs},
				 {"obs", obs_status()},
				 {"defaults", load_settings()["defaults"]}});
	});
	srv.Get("/api/clips", [](const httplib::Request &, httplib::Response &res) { json_reply(res, list_clips()); });

	srv.Post(R"(/api/clips/([A-Za-z0-9\-]+)/meta)", [](const httplib::Request &req, httplib::Response &res) {
		fs::path d = clip_dir_for(req.matches[1]);
		if (d.empty())
			return json_reply(res, {{"error", "clip no encontrado"}}, 404);
		json b = body_json(req);
		std::lock_guard<std::mutex> lk(g_mx);
		json m = read_meta(d);
		std::string old_title = m.value("title", "");
		for (auto k : {"title", "description", "hashtags"})
			if (b.contains(k) && b[k].is_string())
				m[k] = b[k];
		if (b.contains("platform_texts") && b["platform_texts"].is_object())
			m["platform_texts"] = b["platform_texts"]; // los textos originales no se tocan
		json renamed = json::object(), errors = json::array();
		if (m.contains("files") && m["files"].is_object() && !m["files"].empty()) {
			std::string id = m.value("id", "");
			fs::path xd = clip_file(d, m, first_fmt(m)).parent_path();
			std::string base0 = aivc::safe_base(m.value("title", ""), aivc::fallback_base(m.value("created", ""), id));
			std::string base = m.value("file_base", "");
			if (m.value("title", "") != old_title || base.empty())
				base = aivc::unique_base(xd, base0, "", id);
			std::string mainf = first_fmt(m);
			json files = m["files"];
			for (auto &[fmt, v] : m["files"].items()) {
				fs::path from = aivc::from_utf8(v.get<std::string>());
				fs::path to = from.parent_path() / aivc::from_utf8(base + (fmt == mainf ? "" : "_" + fmt) + ".mp4");
				std::error_code ec;
				if (from != to && fs::exists(from, ec)) {
					std::string err;
					if (aivc::move_with_sidecars(from, to, err)) {
						files[fmt] = u8(to);
						renamed[fmt] = u8(to.filename());
					} else
						errors.push_back("No se pudo renombrar " + u8(from.filename()) + ": " + err);
				}
				if (fs::exists(aivc::from_utf8(files[fmt].get<std::string>()), ec))
					aivc::write_sidecars(aivc::from_utf8(files[fmt].get<std::string>()), m, fmt);
			}
			m["files"] = files;
			m["file_base"] = base;
		}
		write_file_atomic(d / "meta.json", m.dump(2));
		json_reply(res, {{"ok", errors.empty()}, {"renamed", renamed}, {"errors", errors}});
	});

	srv.Post(R"(/api/clips/([A-Za-z0-9\-]+)/edit)", [](const httplib::Request &req, httplib::Response &res) {
		std::string id = req.matches[1];
		fs::path d = clip_dir_for(id);
		if (d.empty())
			return json_reply(res, {{"error", "clip no encontrado"}}, 404);
		json b = body_json(req);
		{
			std::lock_guard<std::mutex> lk(g_mx);
			json m = read_meta(d);
			if (m.value("status", "") == "procesando")
				return json_reply(res, {{"error", "el clip ya se está procesando"}}, 409);
			json ed = m.value("edit", json::object());
			if (b.contains("edit") && b["edit"].is_object())
				for (auto &[k, v] : b["edit"].items())
					ed[k] = v;
			m["edit"] = ed;
			if (b.contains("formats") && b["formats"].is_array() && b["formats"].size())
				m["formats"] = b["formats"];
			for (auto k : {"title", "description", "hashtags"})
				if (b.contains(k) && b[k].is_string())
					m[k] = b[k];
			// Clips antiguos (sin carpeta de exportación): usar la carpeta elegida en Configuración
			if (m.value("export_dir", "").empty())
				m["export_dir"] = u8(exports_dir());
			m["status"] = "procesando";
			write_file_atomic(d / "meta.json", m.dump(2));
		}
		std::string job = add_job("render", "Volver a producir " + id);
		std::thread([d, job]() {
			std::lock_guard<std::mutex> cl(clip_mutex(d));
			set_job(job, "procesando", 0.1);
			int rc = run_engine({"--rerender", u8(d)}, d / "rerender.log");
			set_job(job, rc == 0 ? "listo" : "error", 1, rc == 0 ? "" : "ver engine.log");
		}).detach();
		json_reply(res, {{"ok", true}, {"job", job}});
	});

	srv.Post(R"(/api/clips/([A-Za-z0-9\-]+)/delete)", [](const httplib::Request &req, httplib::Response &res) {
		fs::path d = clip_dir_for(req.matches[1]);
		if (d.empty())
			return json_reply(res, {{"error", "clip no encontrado"}}, 404);
		json r = clip_to_trash(d);
		json_reply(res, {{"ok", r["ok"]}, {"error", r["error"]}, {"trash", r["trash"]}});
	});

	srv.Post(R"(/api/clips/([A-Za-z0-9\-]+)/open)", [](const httplib::Request &req, httplib::Response &res) {
		fs::path d = clip_dir_for(req.matches[1]);
		if (d.empty())
			return json_reply(res, {{"error", "clip no encontrado"}}, 404);
		json m = read_meta(d);
		std::string fmt = req.has_param("fmt") ? req.get_param_value("fmt") : first_fmt(m);
		fs::path f = clip_file(d, m, fmt);
		std::error_code ec;
		if (!fs::exists(f, ec) && !relink(d, m, fmt))
			return json_reply(res, {{"error", "El vídeo ya no está en " + u8(f) + ". Fue movido o eliminado."}, {"path", u8(f)}}, 404);
		f = clip_file(d, m, fmt);
		bool play = req.has_param("play");
		open_in_shell(f, !play);
		json_reply(res, {{"ok", true}, {"path", u8(f)}});
	});

	// copiar el vídeo al portapapeles / abrir la ventana nativa de arrastre
	srv.Post(R"(/api/clips/([A-Za-z0-9\-]+)/(copy|dragtile))", [](const httplib::Request &req, httplib::Response &res) {
		fs::path d = clip_dir_for(req.matches[1]);
		if (d.empty())
			return json_reply(res, {{"error", "clip no encontrado"}}, 404);
		json m = read_meta(d);
		std::string fmt = req.has_param("fmt") ? req.get_param_value("fmt") : first_fmt(m);
		fs::path f = clip_file(d, m, fmt);
		std::error_code ec;
		if (!fs::exists(f, ec) && !relink(d, m, fmt))
			return json_reply(res, {{"error", "El vídeo ya no está en " + u8(f) + ". Fue movido o eliminado."}}, 404);
		f = clip_file(d, m, fmt);
		if (req.matches[2] == "copy") {
			if (!copy_file_to_clipboard(f))
				return json_reply(res, {{"error", "No se pudo usar el portapapeles; inténtalo de nuevo"}}, 500);
			return json_reply(res, {{"ok", true}, {"path", u8(f)}});
		}
		std::string err;
		if (!launch_drag_tile(f, err))
			return json_reply(res, {{"error", err}}, 500);
		json_reply(res, {{"ok", true}, {"path", u8(f)}});
	});

	srv.Post(R"(/api/clips/([A-Za-z0-9\-]+)/publish)", [](const httplib::Request &req, httplib::Response &res) {
		std::string id = req.matches[1];
		fs::path d = clip_dir_for(id);
		if (d.empty())
			return json_reply(res, {{"error", "clip no encontrado"}}, 404);
		json b = body_json(req), m = read_meta(d);
		json acc = accounts_status();
		json started = json::array(), errors = json::array(), duplicates = json::array();
		for (auto &pj : b.value("platforms", json::array())) {
			std::string p = pj.get<std::string>();
			std::string ak = account_key(p);
			if (!acc.contains(ak) || !acc[ak].value("connected", false)) {
				errors.push_back(p + ": cuenta no conectada");
				continue;
			}
			std::string fmt = p == "youtube" || p == "tiktok" || p == "instagram" || p == "facebook" ? "9x16" : "9x16";
			std::error_code fe;
			fs::path fp = clip_file(d, m, fmt);
			if (!fs::exists(fp, fe))
				fp = clip_file(d, m, first_fmt(m));
			if (!fs::exists(fp, fe)) {
				errors.push_back(p + ": el vídeo no está en " + u8(fp));
				continue;
			}
			std::string file = u8(fp);
			json dupe = find_duplicate(p, m.value("id", ""), content_fingerprint(fp));
			if (!dupe.is_null() && !b.value("force", false)) {
				errors.push_back(p + ": este vídeo ya se publicó el " + dupe.value("at", "") + (dupe.value("url", "").empty() ? "" : " (" + dupe.value("url", "") + ")") +
						 ". Para publicarlo otra vez, confírmalo.");
				duplicates.push_back({{"platform", p}, {"at", dupe.value("at", "")}, {"url", dupe.value("url", "")}});
				continue;
			}
			json pt = m.value("platform_texts", json::object()).value(p, json::object());
			std::string title = pt.value("title", b.value("title", m.value("title", "")));
			std::string desc = pt.value("description", b.value("description", m.value("description", "")));
			std::string privacy = b.value("privacy", "public");
			std::string job = add_job("publish", p + " · " + title);
			std::thread(publish_thread, d, p, file, title, desc, privacy, job).detach();
			started.push_back(p);
		}
		json_reply(res, {{"started", started}, {"errors", errors}, {"duplicates", duplicates}});
	});

	// ---------------- Etapa 4: másteres y espacio ----------------
	srv.Get("/api/storage/usage", [](const httplib::Request &, httplib::Response &res) { json_reply(res, storage_usage()); });
	srv.Get("/api/storage/raw", [](const httplib::Request &, httplib::Response &res) { json_reply(res, raw_report()); });
	srv.Post("/api/storage/raw/trash", [](const httplib::Request &req, httplib::Response &res) {
		json_reply(res, raw_to_trash(body_json(req).value("names", json::array())));
	});
	srv.Post("/api/storage/raw/restore", [](const httplib::Request &req, httplib::Response &res) {
		json moved = json::array(), errors = json::array();
		std::error_code ec;
		for (auto &n : body_json(req).value("names", json::array())) {
			std::string name = n.get<std::string>();
			if (!safe_name(name))
				continue;
			fs::path from = g_clips_root / "raw" / "_papelera" / fs::u8path(name), to = g_clips_root / "raw" / fs::u8path(name);
			if (fs::exists(to, ec)) {
				errors.push_back(name + ": ya existe en raw");
				continue;
			}
			fs::rename(from, to, ec);
			if (ec)
				errors.push_back(name + ": " + ec.message());
			else
				moved.push_back(name);
			ec.clear();
		}
		json_reply(res, {{"restored", moved}, {"errors", errors}});
	});
	srv.Post("/api/masters/clean", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req);
		std::string mode = b.value("mode", "ids"); // ids | exported | older | all
		int days = std::max(0, b.value("days", 30));
		bool dry = b.value("dry_run", true);
		std::set<std::string> ids;
		for (auto &x : b.value("ids", json::array()))
			ids.insert(x.get<std::string>());
		long long freed = 0, shared = 0;
		json done = json::array(), skipped = json::array();
		std::lock_guard<std::mutex> lk(g_mx);
		for (auto &c : list_clips()) {
			std::string id = c.value("id", "");
			if (!c.contains("masters") || !c["masters"].is_object() || c["masters"].empty())
				continue;
			if (mode == "ids" && !ids.count(id))
				continue;
			if (mode == "older") {
				std::string cr = c.value("created", "");
				std::tm tm{};
				std::istringstream is(cr);
				is >> std::get_time(&tm, "%Y-%m-%dT%H:%M:%S");
				if (is.fail())
					continue;
				double age = std::difftime(std::time(nullptr), std::mktime(&tm)) / 86400.0;
				if (age < days)
					continue;
			}
			if (mode == "exported" && (!c.contains("exports") || c["exports"].empty()))
				continue;
			fs::path d = clip_dir_for(id);
			json m = read_meta(d);
			json mm = m["masters"];
			bool any = false;
			for (auto &[fmt, v] : m["masters"].items()) {
				fs::path mf = aivc::from_utf8(v.get<std::string>());
				std::error_code ec;
				if (!fs::exists(mf, ec)) {
					mm.erase(fmt);
					any = true;
					continue;
				}
				fs::path xf = clip_file(d, m, fmt);
				if (!fs::exists(xf, ec)) {
					skipped.push_back({{"id", id}, {"format", fmt}, {"reason", "es la única copia del vídeo (el exportado no está)"}});
					continue;
				}
				long long sz = (long long)fs::file_size(mf, ec);
				bool linked = fs::hard_link_count(mf, ec) > 1;
				(linked ? shared : freed) += sz;
				if (!dry) {
					fs::remove(mf, ec);
					if (!ec) {
						mm.erase(fmt);
						any = true;
					}
				}
				done.push_back({{"id", id}, {"format", fmt}, {"bytes", sz}, {"shared_with_export", linked}});
			}
			if (any && !dry) {
				if (mm.empty())
					m.erase("masters");
				else
					m["masters"] = mm;
				write_file_atomic(d / "meta.json", m.dump(2));
				std::error_code ec;
				fs::path mdir = masters_dir() / fs::u8path(id);
				if (fs::exists(mdir, ec) && fs::is_empty(mdir, ec))
					fs::remove(mdir, ec);
			}
		}
		if (!dry)
			logln("Másteres eliminados: " + std::to_string(done.size()));
		json_reply(res, {{"dry_run", dry}, {"masters", done}, {"skipped", skipped}, {"freed_bytes", freed}, {"shared_bytes", shared},
				 {"note", shared > 0 ? "Parte de los másteres son el mismo archivo que el vídeo exportado (enlace): borrarlos no libera ese espacio mientras exista el exportado." : ""}});
	});

	// ---------------- Papelera de clips ----------------
	srv.Get("/api/trash", [](const httplib::Request &, httplib::Response &res) {
		json arr = json::array();
		fs::path base = g_clips_root / "clips" / "_papelera";
		std::error_code ec;
		if (fs::exists(base, ec))
			for (auto &e : fs::directory_iterator(base, ec)) {
				if (!e.is_directory())
					continue;
				json m = read_meta(e.path());
				if (!m.is_object())
					continue;
				m["folder"] = u8(e.path().filename());
				m.erase("transcript_words");
				arr.push_back(m);
			}
		std::sort(arr.begin(), arr.end(), [](const json &a, const json &b) { return a.value("id", "") > b.value("id", ""); });
		json_reply(res, arr);
	});
	srv.Post(R"(/api/trash/([^/]+)/restore)", [](const httplib::Request &req, httplib::Response &res) {
		json r = clip_restore(req.matches[1]);
		if (!r.value("ok", false) && r.contains("error"))
			return json_reply(res, {{"error", r["error"]}}, r["error"] == "no está en la papelera" ? 404 : 409);
		json_reply(res, r);
	});

	// ---------------- Etapa 6: perfiles, vista previa y exportación ----------------
	srv.Get("/api/profiles", [](const httplib::Request &, httplib::Response &res) { json_reply(res, {{"profiles", load_profiles()}, {"defaults", default_profiles()}}); });
	srv.Post("/api/profiles", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req);
		json arr = b.value("profiles", json::array());
		if (b.value("reset", false))
			arr = default_profiles();
		if (!arr.is_array() || arr.empty())
			return json_reply(res, {{"error", "Hace falta al menos un perfil"}}, 400);
		std::set<std::string> ids;
		for (auto &p : arr) {
			std::string err;
			if (!clean_profile(p, err))
				return json_reply(res, {{"error", err}}, 400);
			if (!ids.insert(p["id"].get<std::string>()).second)
				return json_reply(res, {{"error", "Hay dos perfiles con el mismo nombre: " + p["id"].get<std::string>()}}, 400);
		}
		write_file_atomic(g_data_dir / "profiles.json", arr.dump(2));
		json_reply(res, {{"ok", true}, {"profiles", arr}});
	});
	srv.Post(R"(/api/clips/([A-Za-z0-9\-]+)/preview)", [](const httplib::Request &req, httplib::Response &res) {
		std::string id = req.matches[1];
		fs::path d = clip_dir_for(id);
		if (d.empty())
			return json_reply(res, {{"error", "clip no encontrado"}}, 404);
		json m = read_meta(d);
		if (m.value("status", "") == "procesando")
			return json_reply(res, {{"error", "el clip ya se está procesando"}}, 409);
		std::error_code ec;
		if (!fs::exists(fs::u8path(m.value("source_clip", "")), ec))
			return json_reply(res, {{"error", "Falta el vídeo original del clip: no se puede generar la vista previa"}}, 409);
		json ed = m.value("edit", json::object());
		json b = body_json(req);
		if (b.contains("edit") && b["edit"].is_object())
			for (auto &[k, v] : b["edit"].items())
				ed[k] = v;
		fs::path ef = d / "preview_edit.json";
		write_file_atomic(ef, ed.dump());
		std::string job = add_job("preview", "Vista previa " + id);
		std::thread([d, ef, job]() {
			std::lock_guard<std::mutex> cl(clip_mutex(d));
			set_job(job, "procesando", 0.2, "render rápido a media resolución");
			int rc = run_engine({"--rerender", u8(d), "--preview", "--edit", u8(ef)}, d / "preview.log");
			set_job(job, rc == 0 ? "listo" : "error", 1, rc == 0 ? "" : "ver preview.log");
		}).detach();
		json_reply(res, {{"ok", true}, {"job", job}});
	});
	srv.Post(R"(/api/clips/([A-Za-z0-9\-]+)/export)", [](const httplib::Request &req, httplib::Response &res) {
		std::string id = req.matches[1];
		fs::path d = clip_dir_for(id);
		if (d.empty())
			return json_reply(res, {{"error", "clip no encontrado"}}, 404);
		json b = body_json(req), m = read_meta(d);
		if (m.value("status", "") == "procesando")
			return json_reply(res, {{"error", "el clip se está procesando"}}, 409);
		std::string pid = b.value("profile", "");
		json prof;
		for (auto &p : load_profiles())
			if (p.value("id", "") == pid)
				prof = p;
		if (prof.is_null())
			return json_reply(res, {{"error", "perfil no encontrado"}}, 404);
		double dur = m.value("duration", 0.0);
		json warn = json::array();
		if (prof.contains("max_seconds") && dur > prof["max_seconds"].get<double>())
			warn.push_back("El clip dura " + std::to_string((int)dur) + " s; " + prof.value("name", "") + " admite hasta " + std::to_string(prof["max_seconds"].get<int>()) + " s");
		std::string fmt = b.value("format", first_fmt(m));
		fs::path pf = d / ("profile_" + pid + ".json");
		write_file_atomic(pf, prof.dump());
		std::string job = add_job("export", prof.value("name", pid) + " · " + m.value("title", id));
		std::thread([d, pf, fmt, job]() {
			std::lock_guard<std::mutex> cl(clip_mutex(d));
			set_job(job, "procesando", 0.2, "exportando desde el máster");
			int rc = run_engine({"--export-profile", u8(d), u8(pf), "--format", fmt}, d / "export.log");
			set_job(job, rc == 0 ? "listo" : "error", 1, rc == 0 ? "" : rc == 3 ? "no hay máster ni vídeo" : "ver export.log");
		}).detach();
		json_reply(res, {{"ok", true}, {"job", job}, {"warnings", warn}});
	});
	srv.Post(R"(/api/clips/([A-Za-z0-9\-]+)/export-open)", [](const httplib::Request &req, httplib::Response &res) {
		fs::path d = clip_dir_for(req.matches[1]);
		json m = d.empty() ? json() : read_meta(d);
		std::string pid = body_json(req).value("profile", "");
		for (auto &e : m.value("exports", json::array()))
			if (e.value("profile", "") == pid) {
				fs::path f = aivc::from_utf8(e.value("path", ""));
				std::error_code ec;
				if (!fs::exists(f, ec))
					return json_reply(res, {{"error", "Ese archivo ya no está en " + u8(f)}}, 404);
				std::string act = body_json(req).value("action", "folder");
				if (act == "copy") {
					if (!copy_file_to_clipboard(f))
						return json_reply(res, {{"error", "No se pudo usar el portapapeles"}}, 500);
				} else if (act == "drag") {
					std::string err;
					if (!launch_drag_tile(f, err))
						return json_reply(res, {{"error", err}}, 500);
				} else
					open_in_shell(f, act != "play");
				return json_reply(res, {{"ok", true}, {"path", u8(f)}});
			}
		json_reply(res, {{"error", "Aún no se ha exportado con ese perfil"}}, 404);
	});

	// ---------------- Etapa 7: publicación automática (preparada) ----------------
	srv.Get("/api/autopublish", [](const httplib::Request &, httplib::Response &res) {
		json cfg = load_autopub(), pol = platform_policies(), usage = json::object();
		for (auto &[p, v] : pol.items()) {
			int c, cs;
			double g, gs;
			pub_usage(p, c, g, false);
			pub_usage(p, cs, gs, true);
			usage[p] = {{"published_24h", c}, {"simulated_24h", cs}, {"minutes_since_last", g > 1e8 ? -1 : (int)g}};
		}
		json q;
		{
			std::lock_guard<std::mutex> lk(g_pub_mx);
			q = queue_load();
		}
		json log = pub_log_load();
		if (log.size() > 60)
			log = json(std::vector<json>(log.end() - 60, log.end()));
		json_reply(res, {{"settings", cfg}, {"policies", pol}, {"usage", usage}, {"queue", q["items"]}, {"log", log}});
	});
	srv.Post("/api/autopublish", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req), cur = load_autopub();
		for (auto k : {"enabled", "dry_run"})
			if (b.contains(k) && b[k].is_boolean())
				cur[k] = b[k];
		if (b.contains("min_score") && b["min_score"].is_number())
			cur["min_score"] = std::max(0, std::min(100, b["min_score"].get<int>()));
		if (b.contains("platforms") && b["platforms"].is_object())
			for (auto &[p, v] : b["platforms"].items()) {
				if (!cur["platforms"].contains(p) || !v.is_object())
					continue;
				for (auto &[k, x] : v.items())
					cur["platforms"][p][k] = x;
			}
		write_file_atomic(g_data_dir / "autopublish.json", cur.dump(2));
		cur = load_autopub(); // aplica los topes de cada plataforma
		write_file_atomic(g_data_dir / "autopublish.json", cur.dump(2));
		logln("Publicación automática: " + std::string(cur.value("enabled", false) ? (cur.value("dry_run", true) ? "simulación" : "ACTIVA") : "apagada"));
		json_reply(res, {{"ok", true}, {"settings", cur}});
	});
	srv.Post("/api/autopublish/queue", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req);
		fs::path d = clip_dir_for(b.value("clip_id", ""));
		if (d.empty())
			return json_reply(res, {{"error", "clip no encontrado"}}, 404);
		json m = read_meta(d), added = json::array(), errors = json::array();
		std::lock_guard<std::mutex> lk(g_pub_mx);
		json q = queue_load();
		for (auto &pj : b.value("platforms", json::array())) {
			std::string p = pj.get<std::string>();
			if (!platform_policies().contains(p)) {
				errors.push_back(p + ": plataforma desconocida");
				continue;
			}
			bool dup = false;
			for (auto &it : q["items"])
				if (it["clip_id"] == m.value("id", "") && it["platform"] == p && (it["status"] == "pendiente" || it["status"] == "enviado"))
					dup = true;
			if (dup) {
				errors.push_back(p + ": ya está en la cola");
				continue;
			}
			json it = queue_item(m, p, "panel");
			if (b.value("confirmed", false))
				it["confirmed"] = true; // confirmado por el creador en el panel
			q["items"].push_back(it);
			added.push_back(it);
		}
		queue_save(q);
		json_reply(res, {{"added", added}, {"errors", errors}});
	});
	srv.Post(R"(/api/autopublish/queue/([A-Za-z0-9\-]+)/(remove|retry|confirm))", [](const httplib::Request &req, httplib::Response &res) {
		std::string qid = req.matches[1], act = req.matches[2];
		std::lock_guard<std::mutex> lk(g_pub_mx);
		json q = queue_load(), keep = json::array();
		bool found = false;
		for (auto &it : q["items"]) {
			if (it.value("id", "") != qid) {
				keep.push_back(it);
				continue;
			}
			found = true;
			if (act == "remove")
				continue;
			if (act == "retry") {
				it["status"] = "pendiente";
				it["reason"] = "";
			}
			if (act == "confirm")
				it["confirmed"] = true;
			keep.push_back(it);
		}
		q["items"] = keep;
		queue_save(q);
		json_reply(res, {{"ok", found}});
	});

	// ---------------- AI Reaction Studio ----------------
	srv.Get("/api/studio/live", [](const httplib::Request &req, httplib::Response &res) {
		uint32_t since = req.has_param("since") ? (uint32_t)std::atoll(req.get_param_value("since").c_str()) : 0;
		json_reply(res, studio_live(since));
	});
	srv.Post("/api/studio/cmd", [](const httplib::Request &req, httplib::Response &res) {
		std::string err;
		if (!studio_cmd(body_json(req), err))
			return json_reply(res, {{"error", err}}, 409);
		json_reply(res, {{"ok", true}});
	});
	srv.Get("/api/studio/config", [](const httplib::Request &, httplib::Response &res) { json_reply(res, studio_config()); });
	srv.Post("/api/studio/config", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req), cur = studio_config();
		for (auto &[k, v] : b.items()) {
			// «jarvis» y «vmd» se fusionan por claves: guardar un ajuste suelto no borra el mapeo ni los patrones
			if ((k == "jarvis" || k == "vmd") && v.is_object() && cur.contains(k) && cur[k].is_object())
				for (auto &[k2, v2] : v.items())
					cur[k][k2] = v2;
			else
				cur[k] = v;
		}
		// límites seguros
		cur["gain"] = std::max(0.5, std::min(4.0, cur.value("gain", 1.8)));
		cur["arm_seconds"] = std::max(3.0, std::min(120.0, cur.value("arm_seconds", 12.0)));
		std::string prof = cur.value("profile", "director");
		if (prof != "off" && prof != "obs" && prof != "director" && prof != "composicion")
			cur["profile"] = "director";
		std::string gpu = cur.value("gpu", "cpu");
		if (gpu != "cpu" && gpu != "dml")
			cur["gpu"] = "cpu";
		if (cur["layouts"].is_array() && cur["layouts"].size() > 16)
			return json_reply(res, {{"error", "Máximo 16 diseños"}}, 400);
		write_file_atomic(g_data_dir / "reaction_studio.json", cur.dump(2));
		std::string err;
		studio_cmd({{"type", "reload"}, {"a", 1}}, err); // si OBS está abierto, aplicar ya
		json_reply(res, {{"ok", true}, {"config", cur}});
	});
	srv.Get("/api/studio/sources", [](const httplib::Request &, httplib::Response &res) {
		try {
			json_reply(res, json::parse(read_file(g_data_dir / "studio_sources.json")));
		} catch (...) {
			json_reply(res, json::array());
		}
	});


	// ---------------- Producción en vivo ----------------
	pro_routes(srv); // Render PRO y Control de espacio
	srv.Get("/api/live/state", [](const httplib::Request &, httplib::Response &res) {
		json st = json::object();
		try {
			std::error_code ec;
			fs::path f = g_data_dir / "live_state.json";
			if (fs::exists(f, ec)) {
				st = json::parse(read_file(f));
				auto age = std::chrono::duration_cast<std::chrono::seconds>(fs::file_time_type::clock::now() - fs::last_write_time(f, ec)).count();
				st["online"] = age <= 4;
			}
		} catch (...) {
		}
		std::lock_guard<std::mutex> lk(g_live_mx);
		live_poll_plugin();
		json recent = json::array();
		for (auto it = g_live_items.rbegin(); it != g_live_items.rend() && recent.size() < 12; ++it)
			recent.push_back(*it);
		st["recent"] = recent;
		json_reply(res, st);
	});
	srv.Get("/api/live/overlay", [](const httplib::Request &req, httplib::Response &res) {
		uint64_t since = req.has_param("since") ? std::strtoull(req.get_param_value("since").c_str(), nullptr, 10) : 0;
		std::lock_guard<std::mutex> lk(g_live_mx);
		live_poll_plugin();
		json items = json::array();
		if (req.has_param("since"))
			for (auto &it : g_live_items)
				if (it.value("id", (uint64_t)0) > since && (!it.value("url", "").empty() || it.value("kind", "") == "intro" ||
									      it.value("kind", "") == "trans" || it.value("kind", "") == "outro"))
					items.push_back(it);
		json cfg = json::object();
		try {
			cfg = json::parse(read_file(g_data_dir / "reaction_studio.json")).value("live", json::object());
		} catch (...) {
		}
		json_reply(res, {{"seq", g_live_seq},
				 {"items", items},
				 {"corner", cfg.value("meme_corner", "tr")},
				 {"meme_size", cfg.value("meme_size", 0.34)},
				 {"volume", cfg.value("volume", 0.8)},
				 {"fx_color", cfg.value("fx_color", "#7c5cff")},
				 {"fx_color2", cfg.value("fx_color2", "#ff3d7f")},
				 {"fx_intro_text", cfg.value("fx_intro_text", "")},
				 {"fx_intro_sub", cfg.value("fx_intro_sub", "")},
				 {"fx_outro_text", cfg.value("fx_outro_text", "")},
				 {"fx_trans_ms", cfg.value("fx_trans_ms", 800)}});
	});
	srv.Get("/api/live/library", [](const httplib::Request &, httplib::Response &res) { json_reply(res, live_library()); });
	srv.Post("/api/live/fire", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req);
		std::string kind = b.value("kind", "sound"), tag = b.value("tag", "");
		if ((kind != "meme" && kind != "sound") || !safe_name(tag))
			return json_reply(res, {{"error", "petición no válida"}}, 400);
		live_ensure_library();
		std::lock_guard<std::mutex> lk(g_live_mx);
		json it = live_resolve(kind, tag, "lanzado desde el panel", "panel");
		json_reply(res, it);
	});
	srv.Post("/api/live/open", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req);
		std::string kind = b.value("kind", ""), tag = b.value("tag", "");
		live_ensure_library();
		fs::path p = live_root();
		if ((kind == "memes" || kind == "sonidos"))
			p /= kind;
		if (!tag.empty() && safe_name(tag))
			p /= fs::u8path(tag);
		open_in_shell(p, false);
		json_reply(res, {{"ok", true}, {"path", u8(p)}});
	});
	srv.Get("/api/live/config", [](const httplib::Request &, httplib::Response &res) {
		json c = json::object();
		try {
			c = json::parse(read_file(g_data_dir / "reaction_studio.json")).value("live", json::object());
		} catch (...) {
		}
		json_reply(res, c);
	});
	srv.Post("/api/live/config", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req), cur = json::object();
		try {
			cur = json::parse(read_file(g_data_dir / "reaction_studio.json"));
		} catch (...) {
		}
		if (!cur.is_object())
			cur = json::object();
		json lv = cur.value("live", json::object());
		for (auto &[k, v] : b.items()) {
			if ((k == "roles" || k == "vroles") && v.is_object() && lv.contains(k) && lv[k].is_object())
				for (auto &[k2, v2] : v.items())
					lv[k][k2] = v2;
			else
				lv[k] = v;
		}
		std::string mode = lv.value("mode", "ensayo");
		if (mode != "ensayo" && mode != "activo")
			lv["mode"] = "ensayo";
		auto clampv = [&](const char *k, double lo, double hi, double def) { lv[k] = std::max(lo, std::min(hi, lv.value(k, def))); };
		clampv("min_shot_s", 2, 60, 5);
		clampv("manual_pause_s", 5, 600, 30);
		clampv("talk_to_cam_s", 2, 60, 6);
		clampv("idle_pause_s", 10, 900, 45);
		clampv("meme_cooldown_s", 5, 600, 45);
		clampv("sound_cooldown_s", 3, 600, 20);
		clampv("volume", 0, 1, 0.8);
		clampv("meme_size", 0.15, 0.6, 0.34);
		clampv("fx_trans_ms", 400, 1600, 800);
		cur["live"] = lv;
		write_file_atomic(g_data_dir / "reaction_studio.json", cur.dump(2));
		std::string err;
		studio_cmd({{"type", "reload"}, {"a", 1}}, err);
		json_reply(res, {{"ok", true}, {"config", lv}});
	});
	srv.Get(R"(/biblioteca/(.+))", [](const httplib::Request &req, httplib::Response &res) {
		std::string rel = req.matches[1];
		std::string dec;
		for (size_t i = 0; i < rel.size(); i++) {
			if (rel[i] == '%' && i + 2 < rel.size()) {
				dec += (char)std::strtol(rel.substr(i + 1, 2).c_str(), nullptr, 16);
				i += 2;
			} else
				dec += rel[i];
		}
		if (dec.find("..") != std::string::npos || dec.find(':') != std::string::npos || dec.find('\\') != std::string::npos) {
			res.status = 400;
			return;
		}
		serve_file(live_root() / fs::u8path(dec), res);
	});

	// ---------------- JARVIS AI (agente con voz, visión, memoria y control de OBS) ----------------
	srv.Get("/api/jarvis/ai/state", [](const httplib::Request &, httplib::Response &res) { json_reply(res, jarvis_state()); });
	srv.Get("/api/jarvis/ai/events", [](const httplib::Request &req, httplib::Response &res) {
		uint64_t since = req.has_param("since") ? std::strtoull(req.get_param_value("since").c_str(), nullptr, 10) : 0;
		json_reply(res, jarvis_events(since));
	});
	srv.Get("/api/jarvis/ai/transcript", [](const httplib::Request &req, httplib::Response &res) {
		uint64_t since = req.has_param("since") ? std::strtoull(req.get_param_value("since").c_str(), nullptr, 10) : 0;
		json_reply(res, jarvis_transcript(since));
	});
	srv.Get("/api/jarvis/ai/config", [](const httplib::Request &, httplib::Response &res) { json_reply(res, jarvis_config_get()); });
	srv.Post("/api/jarvis/ai/config", [](const httplib::Request &req, httplib::Response &res) {
		std::string err;
		json c = jarvis_config_set(body_json(req), err);
		if (!err.empty())
			return json_reply(res, {{"error", err}}, 400);
		json_reply(res, {{"ok", true}, {"config", c}});
	});
	srv.Get("/api/jarvis/ai/personality", [](const httplib::Request &, httplib::Response &res) { json_reply(res, jarvis_personality_get()); });
	srv.Post("/api/jarvis/ai/personality", [](const httplib::Request &req, httplib::Response &res) {
		std::string err;
		if (!jarvis_personality_set(body_json(req), err))
			return json_reply(res, {{"error", err}}, 400);
		json_reply(res, {{"ok", true}});
	});
	srv.Post("/api/jarvis/ai/key", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req);
		json r = b.value("clear", false) ? jarvis_key_clear() : jarvis_key_set(b.value("key", ""), b.value("provider", ""));
		json_reply(res, r, r.value("ok", false) ? 200 : 400); // la clave nunca vuelve al panel ni al registro
	});
	srv.Post("/api/jarvis/ai/key/test", [](const httplib::Request &, httplib::Response &res) { json_reply(res, jarvis_key_test()); });
	srv.Post("/api/jarvis/ai/say", [](const httplib::Request &req, httplib::Response &res) { json_reply(res, jarvis_say(body_json(req).value("text", ""))); });
	srv.Post("/api/jarvis/ai/control", [](const httplib::Request &req, httplib::Response &res) { json_reply(res, jarvis_control(body_json(req))); });
	srv.Get("/api/jarvis/ai/memory", [](const httplib::Request &, httplib::Response &res) { json_reply(res, jarvis_memory_get()); });
	srv.Post("/api/jarvis/ai/memory/delete", [](const httplib::Request &req, httplib::Response &res) {
		json_reply(res, jarvis_memory_delete(body_json(req).value("id", "")));
	});
	srv.Get("/api/jarvis/ai/improvements", [](const httplib::Request &, httplib::Response &res) { json_reply(res, jarvis_improvements()); });
	srv.Get("/api/jarvis/ai/snapshot.jpg", [](const httplib::Request &, httplib::Response &res) {
		std::string j = jarvis_last_snapshot();
		if (j.empty()) {
			res.status = 404;
			return;
		}
		res.set_header("Cache-Control", "no-store");
		res.set_content(j, "image/jpeg");
	});
	srv.Get("/api/jarvis/ai/stage", [](const httplib::Request &, httplib::Response &res) { json_reply(res, jarvis_stage()); });
	srv.Post("/api/jarvis/ai/stage/stats", [](const httplib::Request &req, httplib::Response &res) {
		static std::mutex m;
		std::lock_guard<std::mutex> lk(m);
		write_file_atomic(g_data_dir / "stage_stats.json", body_json(req).dump()); // FPS reales del estudio 3D dentro de OBS
		json_reply(res, {{"ok", true}});
	});
	srv.Get("/api/jarvis/ai/stage/stats", [](const httplib::Request &, httplib::Response &res) {
		std::ifstream f(g_data_dir / "stage_stats.json");
		std::string b((std::istreambuf_iterator<char>(f)), {});
		res.set_content(b.empty() ? "{}" : b, "application/json");
	});
	srv.Get("/api/jarvis/ai/agents", [](const httplib::Request &, httplib::Response &res) { json_reply(res, jarvis_agents_get()); });
	srv.Post("/api/jarvis/ai/agents", [](const httplib::Request &req, httplib::Response &res) {
		std::string err;
		json r = jarvis_agents_set(body_json(req), err);
		if (!err.empty())
			return json_reply(res, {{"error", err}}, 400);
		json_reply(res, {{"ok", true}, {"agents", r}});
	});
	srv.Get("/api/jarvis/ai/devices", [](const httplib::Request &, httplib::Response &res) { json_reply(res, jarvis_devices()); });

	// ---------------- Jarvis Hand Control ----------------
	srv.Get("/api/jarvis/state", [](const httplib::Request &, httplib::Response &res) {
		json lists = json::object();
		try {
			fs::path f = g_data_dir / "jarvis_state.json";
			std::error_code ec;
			if (fs::exists(f, ec))
				lists = json::parse(read_file(f));
		} catch (...) {
		}
		json_reply(res, lists);
	});
	srv.Get("/api/jarvis/log", [](const httplib::Request &, httplib::Response &res) {
		std::string txt;
		try {
			txt = read_file(g_data_dir / "jarvis.log");
		} catch (...) {
		}
		std::vector<std::string> lines;
		std::istringstream is(txt);
		for (std::string l; std::getline(is, l);)
			if (!l.empty())
				lines.push_back(l.back() == '\r' ? l.substr(0, l.size() - 1) : l);
		if (lines.size() > 200)
			lines.erase(lines.begin(), lines.end() - 200);
		json_reply(res, lines);
	});

	// ---------------- Viral Moments Director ----------------
	srv.Get("/api/director/moments", [](const httplib::Request &, httplib::Response &res) {
		json out = json::array();
		fs::path dir = g_clips_root / "director";
		std::error_code ec;
		std::vector<fs::path> files;
		if (fs::exists(dir, ec))
			for (auto &e : fs::directory_iterator(dir, ec))
				if (e.path().extension() == ".json")
					files.push_back(e.path());
		std::sort(files.begin(), files.end(), [](const fs::path &a, const fs::path &b) { return a.filename() > b.filename(); });
		if (files.size() > 60)
			files.resize(60);
		for (auto &f : files) {
			try {
				json j = json::parse(read_file(f));
				json fx = json::array();
				for (auto &e : j.value("fx", json::array()))
					fx.push_back({{"effect", e.value("effect", "")}, {"label", e.value("label", "")}, {"preset", e.value("preset", "")},
						      {"gesture", e.value("gesture", "")}, {"age", e.value("moment_age", 0.0)}, {"dur", e.value("dur", 0.0)}});
				out.push_back({{"id", j.value("id", "")},	    {"trigger", j.value("trigger", "")}, {"status", j.value("status", "")},
					       {"saved", j.value("saved", "")},	    {"level", j.value("level", 0.0)},	  {"reaction", j.value("reaction", json::object())},
					       {"clip_id", j.value("clip_id", "")}, {"fx", fx},			  {"history", j.value("history", json::array())}});
			} catch (...) {
			}
		}
		json_reply(res, out);
	});
	srv.Get(R"(/api/clips/([A-Za-z0-9\-]+)/fx)", [](const httplib::Request &req, httplib::Response &res) {
		fs::path d = clip_dir_for(req.matches[1]);
		if (d.empty())
			return json_reply(res, {{"error", "clip no encontrado"}}, 404);
		json m = read_meta(d);
		json dir = m.value("director", json::object());
		json mo = m.value("moment", json::object());
		json_reply(res, {{"id", m.value("id", "")},
				 {"title", m.value("title", "")},
				 {"status", m.value("status", "")},
				 {"start", mo.value("start", 0.0)},
				 {"end", mo.value("end", 0.0)},
				 {"director", dir}});
	});
	// Guardar la línea temporal de efectos y volver a producir el clip (o solo una vista previa rápida)
	srv.Post(R"(/api/clips/([A-Za-z0-9\-]+)/fx)", [](const httplib::Request &req, httplib::Response &res) {
		std::string id = req.matches[1];
		fs::path d = clip_dir_for(id);
		if (d.empty())
			return json_reply(res, {{"error", "clip no encontrado"}}, 404);
		static const std::set<std::string> KNOWN = {"impact_zoom", "reaction_highlight", "cam_bigger", "cam_smaller", "split",
							    "freeze",	   "flash",		 "glitch",     "slide_h",     "slide_v",
							    "spin",	   "intro",		 "outro"};
		json b = body_json(req);
		if (!b.contains("fx") || !b["fx"].is_array() || b["fx"].size() > 80)
			return json_reply(res, {{"error", "lista de efectos no válida"}}, 400);
		bool preview = b.value("preview", false);
		{
			std::lock_guard<std::mutex> lk(g_mx);
			json m = read_meta(d);
			if (m.value("status", "") == "procesando")
				return json_reply(res, {{"error", "el clip ya se está procesando"}}, 409);
			std::error_code ec;
			if (!fs::exists(fs::u8path(m.value("source_clip", "")), ec))
				return json_reply(res, {{"error", "Falta el vídeo original del clip: los efectos no se pueden reconstruir"}}, 409);
			json dir = m.value("director", json::object());
			json fx = json::array();
			int n = 0;
			for (auto &f : b["fx"]) {
				if (!f.is_object() || !KNOWN.count(f.value("effect", "")))
					continue;
				json e = f;
				e["t"] = std::max(0.0, f.value("t", 0.0));
				e["dur"] = std::clamp(f.value("dur", 1.0), 0.1, 10.0);
				e["intensity"] = std::clamp(f.value("intensity", 1.0), 0.1, 2.0);
				e["enabled"] = f.value("enabled", true);
				if (e.value("id", "").empty())
					e["id"] = "fx-p" + std::to_string(++n) + "-" + std::to_string(std::time(nullptr) % 100000);
				fx.push_back(e);
			}
			dir["fx"] = fx;
			json hist = dir.value("history", json::array());
			hist.push_back({{"age", -1}, {"what", "Línea temporal editada en el panel (" + std::to_string(fx.size()) + " efectos)"}});
			dir["history"] = hist;
			m["director"] = dir;
			if (!preview) {
				if (m.value("export_dir", "").empty())
					m["export_dir"] = u8(exports_dir());
				m["status"] = "procesando";
			}
			write_file_atomic(d / "meta.json", m.dump(2));
		}
		std::string job = add_job(preview ? "preview" : "render", (preview ? "Vista previa de efectos " : "Efectos del clip ") + id);
		std::thread([d, job, preview]() {
			std::lock_guard<std::mutex> cl(clip_mutex(d));
			set_job(job, "procesando", 0.1, preview ? "render rápido a media resolución" : "reconstruyendo tus efectos");
			int rc = preview ? run_engine({"--rerender", u8(d), "--preview"}, d / "preview.log") : run_engine({"--rerender", u8(d)}, d / "rerender.log");
			set_job(job, rc == 0 ? "listo" : "error", 1, rc == 0 ? "" : "ver engine.log");
		}).detach();
		json_reply(res, {{"ok", true}, {"job", job}});
	});

	// ---------------- AI Reaction Studio: edición posterior ----------------
	srv.Post("/api/pick-video", [](const httplib::Request &, httplib::Response &res) { json_reply(res, {{"path", pick_video_file()}}); });
	srv.Post("/api/react", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req);
		std::vector<std::string> args = {"--react", "--outdir", u8(g_clips_root), "--exportdir", u8(exports_dir())};
		std::string project = b.value("project", "");
		if (!project.empty()) {
			fs::path d = clip_dir_for(project);
			if (d.empty())
				return json_reply(res, {{"error", "proyecto no encontrado"}}, 404);
			args.push_back("--project");
			args.push_back(u8(d));
		} else {
			std::string c = b.value("content", ""), k = b.value("camera", "");
			std::error_code ec;
			if (c.empty() || k.empty() || !fs::exists(fs::u8path(c), ec) || !fs::exists(fs::u8path(k), ec))
				return json_reply(res, {{"error", "Elige el vídeo original y la grabación de tu cámara"}}, 400);
			args.insert(args.end(), {"--content", c, "--camera", k});
		}
		for (auto k : {"format", "layout", "corner", "lang"})
			if (b.contains(k) && b[k].is_string() && !b[k].get<std::string>().empty()) {
				args.push_back(std::string("--") + k);
				args.push_back(b[k].get<std::string>());
			}
		for (auto k : {"offset", "start", "end"})
			if (b.contains(k) && b[k].is_number()) {
				args.push_back(std::string("--") + k);
				args.push_back(std::to_string(b[k].get<double>()));
			}
		args.push_back("--subs");
		args.push_back(b.value("subs", true) ? "1" : "0");
		std::string job = add_job("react", project.empty() ? "Reacción nueva" : "Volver a componer " + project);
		std::thread([args, job]() {
			set_job(job, "procesando", 0.2, "sincronizando, analizando y componiendo");
			int rc = run_engine(args, g_data_dir / "react_run.log");
			set_job(job, rc == 0 ? "listo" : "error", 1, rc == 0 ? "" : rc == 4 ? "las fuentes no coinciden en el tiempo" : "ver engine.log del proyecto");
		}).detach();
		json_reply(res, {{"ok", true}, {"job", job}});
	});

	srv.Post("/api/import", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req);
		std::string path = b.value("path", "");
		if (path.empty())
			path = pick_video_file();
		if (path.empty())
			return json_reply(res, {{"cancelled", true}});
		if (!fs::exists(fs::u8path(path)))
			return json_reply(res, {{"error", "el archivo no existe"}}, 400);
		json def = load_settings()["defaults"];
		std::string cat = b.value("category", def.value("category", "gaming"));
		std::string lang = b.value("lang", def.value("lang", "auto"));
		std::string formats = b.value("formats", def.value("formats", "9x16"));
		int max_clips = b.value("max_clips", 5);
		std::string label = u8(fs::u8path(path).filename());
		std::string job = add_job("import", "Importar " + label);
		std::thread([=]() {
			set_job(job, "analizando", 0.1, "transcripción, momentos, rostros y render");
			fs::path log = g_data_dir / ("import_" + job + ".log");
			std::vector<std::string> args = {"--input", path, "--outdir", u8(g_clips_root), "--exportdir", u8(exports_dir()), "--formats", formats,
							 "--category", cat, "--lang", lang, "--trigger", "import",
							 "--max-clips", std::to_string(max_clips)};
			if (b.contains("edit"))
				args.insert(args.end(), {"--edit", b["edit"].dump()});
			int rc = run_engine(args, log);
			set_job(job, rc == 0 ? "listo" : "error", 1, rc == 0 ? "" : "ver " + u8(log));
		}).detach();
		json_reply(res, {{"ok", true}, {"job", job}, {"file", label}});
	});

	srv.Post("/api/open-library", [](const httplib::Request &, httplib::Response &res) {
		fs::path xd = exports_dir();
		std::error_code ec;
		fs::create_directories(xd, ec);
		open_in_shell(xd, false);
		json_reply(res, {{"ok", true}});
	});

	srv.Get("/api/settings", [](const httplib::Request &, httplib::Response &res) {
		json s = load_settings();
		// no devolver secretos completos
		json app = s["app"];
		for (auto &[k, v] : app.items())
			if (v.is_object())
				for (auto &[kk, vv] : v.items())
					if (kk.find("secret") != std::string::npos && vv.is_string() && !vv.get<std::string>().empty())
						vv = "••••••••";
		s["app"] = app;
		s["builtin_apps"] = fs::exists(exe_dir() / "apps.json");
		json_reply(res, s);
	});
	srv.Post("/api/settings", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req);
		std::lock_guard<std::mutex> lk(g_mx);
		json s = load_settings();
		if (b.contains("defaults") && b["defaults"].is_object())
			for (auto &[k, v] : b["defaults"].items())
				s["defaults"][k] = v;
		if (b.contains("app") && b["app"].is_object())
			for (auto &[k, v] : b["app"].items())
				if (v.is_object())
					for (auto &[kk, vv] : v.items())
						if (vv.is_string() && vv.get<std::string>() != "••••••••")
							s["app"][k][kk] = vv;
		save_settings(s);
		json_reply(res, {{"ok", true}});
	});

	srv.Get("/api/accounts", [](const httplib::Request &, httplib::Response &res) { json_reply(res, accounts_status()); });
	srv.Post(R"(/api/accounts/(youtube|tiktok|meta)/disconnect)", [](const httplib::Request &req, httplib::Response &res) {
		std::lock_guard<std::mutex> lk(g_mx);
		json t = load_tokens();
		t.erase(req.matches[1].str());
		save_tokens(t);
		json_reply(res, {{"ok", true}});
	});
	srv.Post("/api/accounts/meta/page", [](const httplib::Request &req, httplib::Response &res) {
		json b = body_json(req);
		std::lock_guard<std::mutex> lk(g_mx);
		json t = load_tokens();
		if (t.contains("meta"))
			t["meta"]["selected_page"] = b.value("page", "");
		save_tokens(t);
		json_reply(res, {{"ok", true}});
	});

	srv.Get(R"(/oauth/(youtube|tiktok|meta)/start)", [](const httplib::Request &req, httplib::Response &res) {
		std::string p = req.matches[1];
		json app = app_config();
		Pending pd;
		pd.verifier = base64url(random_token(48));
		pd.state = base64url(random_token(18));
		std::string challenge = base64url(sha256_bin(pd.verifier));
		std::string url = oauth_start_url(p, app, redirect_uri(p), pd.state, challenge);
		{
			std::lock_guard<std::mutex> lk(g_mx);
			g_oauth[p] = pd;
		}
		res.set_redirect(url);
	});
	srv.Get(R"(/oauth/(youtube|tiktok|meta)/callback/?)", [](const httplib::Request &req, httplib::Response &res) {
		std::string p = req.matches[1];
		Pending pd;
		{
			std::lock_guard<std::mutex> lk(g_mx);
			pd = g_oauth[p];
			g_oauth.erase(p);
		}
		if (req.has_param("error")) {
			res.set_content(page_msg("Conexión cancelada", req.get_param_value("error_description").empty()
									    ? req.get_param_value("error")
									    : req.get_param_value("error_description"),
						 false),
					"text/html; charset=utf-8");
			return;
		}
		if (pd.state.empty() || req.get_param_value("state") != pd.state) {
			res.set_content(page_msg("Error de seguridad", "El estado de la conexión no coincide. Vuelve a intentarlo.", false),
					"text/html; charset=utf-8");
			return;
		}
		json tokens;
		{
			std::lock_guard<std::mutex> lk(g_mx);
			tokens = load_tokens();
		}
		std::string err = oauth_finish(p, req.get_param_value("code"), redirect_uri(p), pd.verifier, app_config(), tokens);
		{
			std::lock_guard<std::mutex> lk(g_mx);
			if (tokens.contains(p))
				save_tokens(tokens);
		}
		logln("OAuth " + p + ": " + (err.empty() ? "conectado" : err));
		res.set_content(err.empty() ? page_msg("¡Cuenta conectada!", "La conexión con " + p + " está lista.", true)
					    : page_msg("No se pudo conectar", err, false),
				"text/html; charset=utf-8");
	});

	// solo escucha en el equipo local
	if (!srv.bind_to_port("127.0.0.1", g_port)) {
		logln("El puerto " + std::to_string(g_port) + " está ocupado (¿el panel ya está abierto?)");
		return 3;
	}
	logln("Panel del Creador en http://127.0.0.1:" + std::to_string(g_port) + "/");
	{ // JARVIS AI Core: fuera de OBS, habla con el plugin por memoria compartida
		JarvisHost h;
		h.cmd = [](const json &b, std::string &err) { return studio_cmd(b, err); };
		h.live = [](uint32_t since) { return studio_live(since); };
		h.plugin_cfg = [](const json &part) {
			json cur = studio_config();
			for (auto &[k, v] : part.items())
				cur[k] = v;
			write_file_atomic(g_data_dir / "reaction_studio.json", cur.dump(2));
			std::string err;
			studio_cmd({{"type", "reload"}, {"a", 1}}, err);
		};
		h.data_dir = g_data_dir;
		h.library = [](const json &a) { return library_op(a); };
		h.log = [](const std::string &s) { logln(s); };
		jarvis_start(h);
	}
	std::thread(autopublish_loop).detach(); // apagada por defecto; solo vigila clips nuevos
	srv.listen_after_bind();
	return 0;
}

#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
	int argc = 0;
	wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
	std::vector<std::string> args;
	std::vector<char *> argv;
	for (int i = 0; i < argc; i++) {
		int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
		std::string s(n > 0 ? n - 1 : 0, '\0');
		WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, s.data(), n, nullptr, nullptr);
		args.push_back(s);
	}
	for (auto &s : args)
		argv.push_back(s.data());
	LocalFree(wargv);
	return studio_main((int)argv.size(), argv.data());
}
#else
int main(int argc, char **argv)
{
	return studio_main(argc, argv);
}
#endif
