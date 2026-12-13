// AI Game Booster — CPU (PDH + CPUID), memoria y procesos en Windows. Solo lectura, sin administrador.
// Copyright (C) 2026 Nathanael Diaz. Todos los derechos reservados.
//
// Temperatura y consumo del procesador: Windows NO los expone por una API pública de modo usuario. Leerlos exige un
// controlador de núcleo (AMD Ryzen Master Monitoring SDK, PawnIO…). Instalar controladores no está autorizado, así que
// aquí se declaran «no disponibles» y se muestran aparte las zonas térmicas ACPI, rotuladas como lo que son.
#include "adapters.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <intrin.h>
#endif

#include <algorithm>
#include <cstring>
#include <map>
#include <set>

namespace agb {

#ifdef _WIN32
static std::string u8(const wchar_t *w)
{
	if (!w || !*w)
		return {};
	int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
	std::string s(n > 0 ? n - 1 : 0, '\0');
	if (n > 1)
		WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
	return s;
}

// ------------------------------------------------------------------ PDH con nombres en inglés (Windows en español)
struct PdhArray {
	PDH_HCOUNTER h = nullptr;
	std::map<std::wstring, double> read(DWORD fmt = PDH_FMT_DOUBLE) const
	{
		std::map<std::wstring, double> out;
		if (!h)
			return out;
		DWORD bytes = 0, count = 0;
		if (PdhGetFormattedCounterArrayW(h, fmt, &bytes, &count, nullptr) != (PDH_STATUS)PDH_MORE_DATA)
			return out;
		std::vector<BYTE> buf(bytes);
		auto *items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W *>(buf.data());
		if (PdhGetFormattedCounterArrayW(h, fmt, &bytes, &count, items) != ERROR_SUCCESS)
			return out;
		for (DWORD i = 0; i < count; i++)
			if (items[i].FmtValue.CStatus == PDH_CSTATUS_VALID_DATA || items[i].FmtValue.CStatus == PDH_CSTATUS_NEW_DATA)
				out[items[i].szName] = items[i].FmtValue.doubleValue;
		return out;
	}
};

class CpuWin : public CpuEngine {
public:
	CpuWin()
	{
		read_static();
		if (PdhOpenQueryW(nullptr, 0, &q_) != ERROR_SUCCESS) {
			q_ = nullptr;
			return;
		}
		add(L"\\Processor Information(*)\\% Processor Utility", util_);
		add(L"\\Processor Information(*)\\% Processor Performance", perf_);
		add(L"\\Processor Information(*)\\Processor Frequency", freq_);
		add(L"\\Processor Information(*)\\% Performance Limit", limit_);
		add(L"\\Thermal Zone Information(*)\\Temperature", tz_);
		PdhCollectQueryData(q_); // primera muestra: los contadores de tasa necesitan dos
	}
	~CpuWin() override
	{
		if (q_)
			PdhCloseQuery(q_);
	}
	void sample(CpuInfo &o) override
	{
		o.brand = brand_;
		o.vendor = vendor_;
		o.cores = cores_;
		o.threads = threads_;
		o.packages = packages_;
		o.temp = Reading::none("—", "Windows no expone la temperatura del procesador sin un controlador de núcleo "
					      "(p. ej. AMD Ryzen Master Monitoring SDK); no instalado");
		o.power_w = Reading::none("—", "igual que la temperatura: requiere controlador de núcleo");
		if (!q_ || PdhCollectQueryData(q_) != ERROR_SUCCESS) {
			o.util = Reading::error("PDH", "no se pudieron leer los contadores de rendimiento");
			o.effective_mhz = Reading::error("PDH", "no se pudieron leer los contadores de rendimiento");
			return;
		}
		o.util = Reading::none("PDH", "el contador % Processor Utility no está en este Windows");
		o.effective_mhz = Reading::none("PDH", "faltan los contadores de frecuencia en este Windows");
		o.perf_limit_pct = Reading::none("PDH", "el contador % Performance Limit no está en este Windows");
		auto u = util_.read(), p = perf_.read(), f = freq_.read(), l = limit_.read();
		auto clamp100 = [](double v) { return std::max(0.0, std::min(100.0, v)); };
		if (u.count(L"_Total"))
			o.util = Reading::real(clamp100(u[L"_Total"]), "%", "PDH", "% Processor Utility (igual que el Administrador de tareas)", Quality::System);
		if (f.count(L"_Total")) {
			o.nominal_mhz = (uint32_t)f[L"_Total"];
			if (p.count(L"_Total"))
				o.effective_mhz = Reading::real(f[L"_Total"] * p[L"_Total"] / 100.0, "MHz", "PDH",
								"frecuencia efectiva media = nominal × % Processor Performance", Quality::System);
		}
		if (l.count(L"_Total"))
			o.perf_limit_pct = Reading::real(l[L"_Total"], "%", "PDH",
							 "% Performance Limit: <100 indica que Windows/firmware limita la frecuencia", Quality::System);
		// por núcleo lógico: instancias «paquete,núcleo» (p. ej. «0,7»), sin los «_Total»
		std::vector<std::pair<std::pair<int, int>, std::wstring>> keys;
		for (auto &kv : u) {
			int a = -1, b = -1;
			if (swscanf(kv.first.c_str(), L"%d,%d", &a, &b) == 2)
				keys.push_back({{a, b}, kv.first});
		}
		std::sort(keys.begin(), keys.end());
		o.per_core.clear();
		for (auto &k : keys) {
			CoreInfo c;
			c.util = Reading::real(clamp100(u[k.second]), "%", "PDH", {}, Quality::System);
			if (f.count(k.second) && p.count(k.second))
				c.mhz = Reading::real(f[k.second] * p[k.second] / 100.0, "MHz", "PDH", {}, Quality::System);
			o.per_core.push_back(c);
		}
		o.thermal_zones.clear();
		for (auto &kv : tz_.read()) {
			if (kv.second <= 0)
				continue;
			o.thermal_zones.push_back(Reading::real(kv.second - 273.15, "°C", "ACPI",
								"zona térmica ACPI «" + u8(kv.first.c_str()) +
									"»: la informa la placa, NO es la temperatura del núcleo del procesador",
								Quality::Indirect, 10000));
		}
	}

private:
	PDH_HQUERY q_ = nullptr;
	PdhArray util_, perf_, freq_, limit_, tz_;
	std::string brand_, vendor_;
	uint32_t cores_ = 0, threads_ = 0, packages_ = 0;

	void add(const wchar_t *path, PdhArray &a)
	{
		if (PdhAddEnglishCounterW(q_, path, 0, &a.h) != ERROR_SUCCESS)
			a.h = nullptr;
	}
	void read_static()
	{
		int r[4] = {};
		char v[13] = {};
		__cpuid(r, 0);
		memcpy(v, &r[1], 4);
		memcpy(v + 4, &r[3], 4);
		memcpy(v + 8, &r[2], 4);
		vendor_ = strcmp(v, "AuthenticAMD") == 0 ? "AMD" : strcmp(v, "GenuineIntel") == 0 ? "Intel" : v;
		char b[49] = {};
		for (int i = 0; i < 3; i++) {
			__cpuid(r, 0x80000002 + i);
			memcpy(b + 16 * i, r, 16);
		}
		brand_ = b;
		while (!brand_.empty() && brand_.back() == ' ')
			brand_.pop_back();
		while (!brand_.empty() && brand_.front() == ' ')
			brand_.erase(brand_.begin());
		DWORD len = 0;
		GetLogicalProcessorInformationEx(RelationAll, nullptr, &len);
		std::vector<BYTE> buf(len);
		if (len && GetLogicalProcessorInformationEx(RelationAll, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf.data(), &len)) {
			for (DWORD off = 0; off < len;) {
				auto *e = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf.data() + off);
				if (e->Relationship == RelationProcessorCore) {
					cores_++;
					for (WORD g = 0; g < e->Processor.GroupCount; g++)
						threads_ += (uint32_t)__popcnt64(e->Processor.GroupMask[g].Mask);
				} else if (e->Relationship == RelationProcessorPackage)
					packages_++;
				off += e->Size;
			}
		}
	}
};

std::unique_ptr<CpuEngine> CpuEngine::create()
{
	return std::make_unique<CpuWin>();
}

// ------------------------------------------------------------------ memoria
void MemEngine::sample(MemInfo &o)
{
	MEMORYSTATUSEX ms{};
	ms.dwLength = sizeof(ms);
	if (GlobalMemoryStatusEx(&ms)) {
		o.total_mb = ms.ullTotalPhys >> 20;
		o.available_mb = ms.ullAvailPhys >> 20;
		o.used_mb = o.total_mb - o.available_mb;
		o.load_pct = ms.dwMemoryLoad;
	}
	PERFORMANCE_INFORMATION pi{};
	pi.cb = sizeof(pi);
	if (GetPerformanceInfo(&pi, sizeof(pi))) {
		const uint64_t pg = pi.PageSize;
		o.commit_mb = (pi.CommitTotal * pg) >> 20;
		o.commit_limit_mb = (pi.CommitLimit * pg) >> 20;
		o.cache_mb = (pi.SystemCache * pg) >> 20;
		o.paged_pool_mb = (pi.KernelPaged * pg) >> 20;
		o.nonpaged_pool_mb = (pi.KernelNonpaged * pg) >> 20;
	}
}

// ------------------------------------------------------------------ procesos
static std::string lower(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
	return s;
}

// clasificación por nombre de ejecutable (primera versión; ampliable)
static void classify(ProcInfo &p)
{
	static const std::set<std::string> critical = {"system", "registry", "smss.exe", "csrss.exe", "wininit.exe", "winlogon.exe",
						       "services.exe", "lsass.exe", "svchost.exe", "fontdrvhost.exe", "dwm.exe", "explorer.exe",
						       "memory compression", "secure system", "lsaiso.exe", "sihost.exe", "ctfmon.exe",
						       "audiodg.exe", "spoolsv.exe", "conhost.exe", "taskhostw.exe", "runtimebroker.exe",
						       "searchhost.exe", "startmenuexperiencehost.exe", "shellexperiencehost.exe"};
	static const std::set<std::string> security = {"msmpeng.exe", "nissrv.exe", "securityhealthservice.exe", "securityhealthsystray.exe",
						       "mpdefendercoreservice.exe", "smartscreen.exe", "egui.exe", "ekrn.exe", "avp.exe", "avgui.exe",
						       "mbam.exe", "mbamservice.exe", "vgc.exe", "vgtray.exe", "easyanticheat.exe",
						       "beservice.exe", "faceit.exe", "faceitservice.exe"};
	static const std::set<std::string> drivers = {"nvcontainer.exe", "nvdisplay.container.exe", "nvidia share.exe", "nvidia app.exe",
						      "amdrsserv.exe", "radeonsoftware.exe", "igfxem.exe", "razerappengine.exe", "apcent.exe",
						      "rtkauduservice64.exe", "atiesrxx.exe", "atieclxx.exe"};
	static const std::set<std::string> gaming = {"steam.exe", "steamwebhelper.exe", "epicgameslauncher.exe", "eadesktop.exe",
						     "upc.exe", "battle.net.exe", "galaxyclient.exe", "riotclientservices.exe", "xboxpcapp.exe",
						     "gamingservices.exe"};
	static const std::set<std::string> comms = {"discord.exe", "teams.exe", "ms-teams.exe", "zoom.exe", "slack.exe", "telegram.exe",
						    "whatsapp.exe", "skype.exe"};
	static const std::set<std::string> capture = {"obs64.exe", "obs32.exe", "streamlabs obs.exe", "xsplit.core.exe",
						      "aivc-studio.exe", "aivc-engine.exe", "aivc-vision.exe", "nvidia broadcast.exe"};
	const std::string n = lower(p.name);
	if (p.pid <= 4 || critical.count(n)) {
		p.category = "Sistema";
		p.protected_proc = true;
	} else if (security.count(n)) {
		p.category = "Seguridad";
		p.protected_proc = true;
	} else if (drivers.count(n)) {
		p.category = "Controladores";
		p.protected_proc = true;
	} else if (gaming.count(n) || lower(p.path).find("steamapps") != std::string::npos)
		p.category = "Gaming";
	else if (comms.count(n))
		p.category = "Comunicación";
	else if (capture.count(n)) {
		p.category = "Captura y streaming";
		p.protected_proc = true; // OBS y similares: imprescindibles por defecto
	} else if (lower(p.path).find("\\windows\\") != std::string::npos) {
		p.category = "Sistema";
		p.protected_proc = true;
	} else
		p.category = "Aplicación";
}

class ProcWin : public ProcessEngine {
public:
	ProcWin()
	{
		SYSTEM_INFO si;
		GetSystemInfo(&si);
		ncpu_ = si.dwNumberOfProcessors ? si.dwNumberOfProcessors : 1;
	}
	void sample(std::vector<ProcInfo> &by_cpu, std::vector<ProcInfo> &by_mem, size_t top_n) override
	{
		const uint64_t now = GetTickCount64();
		const double dt = last_ ? (double)(now - last_) / 1000.0 : 0;
		std::map<uint32_t, Prev> next;
		std::vector<ProcInfo> all;
		HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
		if (snap == INVALID_HANDLE_VALUE)
			return;
		PROCESSENTRY32W pe{};
		pe.dwSize = sizeof(pe);
		for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
			ProcInfo p;
			p.pid = pe.th32ProcessID;
			p.name = u8(pe.szExeFile);
			HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p.pid);
			if (h) {
				wchar_t path[MAX_PATH * 2];
				DWORD n = (DWORD)(sizeof(path) / sizeof(path[0]));
				if (QueryFullProcessImageNameW(h, 0, path, &n))
					p.path = u8(path);
				FILETIME c, e, k, u;
				Prev pv;
				if (GetProcessTimes(h, &c, &e, &k, &u)) {
					pv.cpu100ns = ((uint64_t)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((uint64_t)u.dwHighDateTime << 32 | u.dwLowDateTime);
					pv.created = (uint64_t)c.dwHighDateTime << 32 | c.dwLowDateTime;
				}
				IO_COUNTERS io = {};
				if (GetProcessIoCounters(h, &io)) {
					pv.rd = io.ReadTransferCount;
					pv.wr = io.WriteTransferCount;
				}
				PROCESS_MEMORY_COUNTERS_EX pm = {};
				pm.cb = sizeof(pm);
				if (GetProcessMemoryInfo(h, (PROCESS_MEMORY_COUNTERS *)&pm, sizeof(pm))) {
					p.working_mb = pm.WorkingSetSize >> 20;
					p.private_mb = pm.PrivateUsage >> 20;
				}
				CloseHandle(h);
				auto it = prev_.find(p.pid);
				if (dt > 0 && it != prev_.end() && it->second.created == pv.created) {
					p.cpu_pct = (double)(pv.cpu100ns - it->second.cpu100ns) / 1e7 / dt / ncpu_ * 100.0;
					p.io_read_bps = (uint64_t)((double)(pv.rd - it->second.rd) / dt);
					p.io_write_bps = (uint64_t)((double)(pv.wr - it->second.wr) / dt);
				}
				next[p.pid] = pv;
			}
			classify(p);
			if (p.pid != 0) // «Proceso inactivo del sistema» no consume: es el tiempo libre
				all.push_back(p);
		}
		CloseHandle(snap);
		prev_.swap(next);
		last_ = now;
		by_cpu = all;
		std::sort(by_cpu.begin(), by_cpu.end(), [](const ProcInfo &a, const ProcInfo &b) { return a.cpu_pct > b.cpu_pct; });
		if (by_cpu.size() > top_n)
			by_cpu.resize(top_n);
		by_mem = all;
		std::sort(by_mem.begin(), by_mem.end(), [](const ProcInfo &a, const ProcInfo &b) { return a.private_mb > b.private_mb; });
		if (by_mem.size() > top_n)
			by_mem.resize(top_n);
	}
	void self_usage(double &cpu_pct, uint64_t &mem_mb) override
	{
		FILETIME c, e, k, u;
		const uint64_t now = GetTickCount64();
		if (GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) {
			uint64_t t = ((uint64_t)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((uint64_t)u.dwHighDateTime << 32 | u.dwLowDateTime);
			if (self_last_)
				cpu_pct = (double)(t - self_cpu_) / 1e7 / ((double)(now - self_last_) / 1000.0) / ncpu_ * 100.0;
			self_cpu_ = t;
			self_last_ = now;
		}
		PROCESS_MEMORY_COUNTERS_EX pm = {};
		pm.cb = sizeof(pm);
		if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pm, sizeof(pm)))
			mem_mb = pm.PrivateUsage >> 20;
	}

private:
	struct Prev {
		uint64_t cpu100ns = 0, created = 0, rd = 0, wr = 0;
	};
	std::map<uint32_t, Prev> prev_;
	uint64_t last_ = 0, self_cpu_ = 0, self_last_ = 0;
	DWORD ncpu_ = 1;
};

std::unique_ptr<ProcessEngine> ProcessEngine::create()
{
	return std::make_unique<ProcWin>();
}

#else // ------------------------------------------------------------------ fuera de Windows (pruebas en Linux)
class CpuNone : public CpuEngine {
public:
	void sample(CpuInfo &o) override
	{
		o.util = Reading::none("—", "solo Windows");
	}
};
std::unique_ptr<CpuEngine> CpuEngine::create() { return std::make_unique<CpuNone>(); }
void MemEngine::sample(MemInfo &) {}
class ProcNone : public ProcessEngine {
public:
	void sample(std::vector<ProcInfo> &, std::vector<ProcInfo> &, size_t) override {}
	void self_usage(double &, uint64_t &) override {}
};
std::unique_ptr<ProcessEngine> ProcessEngine::create() { return std::make_unique<ProcNone>(); }
#endif

} // namespace agb
