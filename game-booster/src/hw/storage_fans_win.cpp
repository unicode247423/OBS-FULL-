// AI Game Booster — discos y ventiladores del sistema (Windows). Solo lectura y sin administrador.
// Copyright (C) 2026 Nathanael Diaz. Todos los derechos reservados.
//
// Discos: \\.\PhysicalDriveN abierto SIN permisos de lectura/escritura (acceso 0) para consultar propiedades:
//   StorageDeviceProperty (modelo, bus), StorageDeviceSeekPenaltyProperty (SSD/HDD), geometría (tamaño) y
//   StorageDeviceTemperatureProperty (temperatura que informa el propio disco). La salud viene del servicio de
//   almacenamiento de Windows (WMI MSFT_PhysicalDisk.HealthStatus). Los atributos SMART completos y el registro de
//   salud NVMe exigen abrir el disco con permisos de administrador: no se hace y se declara así.
// Actividad y transferencia: contadores PDH «PhysicalDisk».
// Ventiladores del sistema: WMI Win32_Fan. Las RPM de los conectores de la placa base (CPU, gabinete) las mide el
//   chip Super I/O de la placa, que solo se lee con un controlador de núcleo (no autorizado). No se inventan.
#include "adapters.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define _WIN32_DCOM
#include <windows.h>
#include <winioctl.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <comdef.h>
#include <wbemidl.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <set>

namespace agb {

#ifdef _WIN32
static std::string u8s(const wchar_t *w)
{
	if (!w || !*w)
		return {};
	int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
	std::string s(n > 0 ? n - 1 : 0, '\0');
	if (n > 1)
		WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
	return s;
}
static std::string trim(std::string s)
{
	while (!s.empty() && (s.back() == ' ' || s.back() == '\0'))
		s.pop_back();
	size_t i = 0;
	while (i < s.size() && s[i] == ' ')
		i++;
	return s.substr(i);
}
static std::string win_err(DWORD e)
{
	switch (e) {
	case ERROR_ACCESS_DENIED: return "Windows lo niega sin permisos de administrador";
	case ERROR_INVALID_FUNCTION:
	case ERROR_NOT_SUPPORTED:
	case ERROR_INVALID_PARAMETER: return "el disco o su controlador no informan este dato";
	default: return "código de Windows " + std::to_string(e);
	}
}

// ------------------------------------------------------------------ WMI mínimo (consultas de solo lectura)
class Wmi {
public:
	explicit Wmi(const wchar_t *ns)
	{
		HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		com_ = SUCCEEDED(hr); // RPC_E_CHANGED_MODE: el hilo ya tiene COM; se usa igual
		IWbemLocator *loc = nullptr;
		if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_IWbemLocator, (void **)&loc)))
			return;
		BSTR b = SysAllocString(ns);
		hr = loc->ConnectServer(b, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc_);
		SysFreeString(b);
		loc->Release();
		if (FAILED(hr)) {
			svc_ = nullptr;
			return;
		}
		CoSetProxyBlanket(svc_, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr,
				  EOAC_NONE);
	}
	~Wmi()
	{
		if (svc_)
			svc_->Release();
		if (com_)
			CoUninitialize();
	}
	bool ok() const { return svc_ != nullptr; }
	// filas como mapa propiedad → texto
	bool query(const wchar_t *wql, std::vector<std::map<std::wstring, std::wstring>> &rows)
	{
		rows.clear();
		if (!svc_)
			return false;
		IEnumWbemClassObject *en = nullptr;
		BSTR lang = SysAllocString(L"WQL"), q = SysAllocString(wql);
		HRESULT hr = svc_->ExecQuery(lang, q, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &en);
		SysFreeString(lang);
		SysFreeString(q);
		if (FAILED(hr) || !en)
			return false;
		for (;;) {
			IWbemClassObject *o = nullptr;
			ULONG n = 0;
			if (en->Next(5000, 1, &o, &n) != WBEM_S_NO_ERROR || !n)
				break;
			std::map<std::wstring, std::wstring> row;
			o->BeginEnumeration(WBEM_FLAG_NONSYSTEM_ONLY);
			BSTR name = nullptr;
			VARIANT v;
			while (o->Next(0, &name, &v, nullptr, nullptr) == WBEM_S_NO_ERROR) {
				VARIANT t;
				VariantInit(&t);
				if (v.vt != VT_NULL && v.vt != VT_EMPTY && SUCCEEDED(VariantChangeType(&t, &v, 0, VT_BSTR)) && t.bstrVal)
					row[name] = t.bstrVal;
				VariantClear(&t);
				VariantClear(&v);
				SysFreeString(name);
			}
			rows.push_back(std::move(row));
			o->Release();
		}
		en->Release();
		return true;
	}

private:
	IWbemServices *svc_ = nullptr;
	bool com_ = false;
};

// ------------------------------------------------------------------ discos
class StorageWin : public StorageEngine {
public:
	StorageWin()
	{
		if (PdhOpenQueryW(nullptr, 0, &q_) == ERROR_SUCCESS) {
			PdhAddEnglishCounterW(q_, L"\\PhysicalDisk(*)\\% Idle Time", 0, &idle_);
			PdhAddEnglishCounterW(q_, L"\\PhysicalDisk(*)\\Disk Read Bytes/sec", 0, &rd_);
			PdhAddEnglishCounterW(q_, L"\\PhysicalDisk(*)\\Disk Write Bytes/sec", 0, &wr_);
			PdhCollectQueryData(q_);
		} else
			q_ = nullptr;
	}
	~StorageWin() override
	{
		if (q_)
			PdhCloseQuery(q_);
	}

	void sample(std::vector<DiskInfo> &out) override
	{
		const uint64_t now = now_ms();
		// inventario y salud: cada 15 s (detecta conexiones y desconexiones); temperatura: cada 5 s
		if (!last_inv_ || now - last_inv_ >= 15000) {
			const size_t before = disks_.size();
			inventory();
			last_inv_ = now;
			// la salud cambia poco y la consulta WMI cuesta: cada 60 s o cuando cambia el número de discos
			if (!last_health_ || now - last_health_ >= 60000 || disks_.size() != before) {
				health();
				last_health_ = now;
			}
		}
		if (!last_temp_ || now - last_temp_ >= 5000) {
			for (auto &d : disks_)
				temperature(d);
			last_temp_ = now;
		}
		activity();
		out = disks_;
	}

private:
	std::vector<DiskInfo> disks_;
	uint64_t last_inv_ = 0, last_temp_ = 0, last_health_ = 0;
	PDH_HQUERY q_ = nullptr;
	PDH_HCOUNTER idle_ = nullptr, rd_ = nullptr, wr_ = nullptr;
	std::unique_ptr<Wmi> wmi_;
	bool wmi_tried_ = false;

	static HANDLE open_disk(int n)
	{
		wchar_t path[64];
		swprintf(path, 64, L"\\\\.\\PhysicalDrive%d", n);
		return CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
	}
	static const char *bus_name(int b)
	{
		switch (b) {
		case 17: return "NVMe";
		case 11: return "SATA";
		case 3: return "ATA";
		case 7: return "USB";
		case 10: return "SAS";
		case 8: return "RAID";
		case 1: return "SCSI";
		case 18: return "SCM";
		case 19: return "UFS";
		case 12: return "SD";
		case 13: return "MMC";
		case 15: return "Espacio de almacenamiento";
		case 14: return "Virtual";
		default: return "otro";
		}
	}

	void inventory()
	{
		std::map<int, DiskInfo> old;
		for (auto &d : disks_)
			old[d.index] = d;
		std::vector<DiskInfo> found;
		std::map<int, std::string> letters = drive_letters();
		for (int n = 0; n < 32; n++) {
			HANDLE h = open_disk(n);
			if (h == INVALID_HANDLE_VALUE)
				continue;
			DiskInfo d;
			auto o = old.find(n);
			if (o != old.end())
				d = o->second; // conserva temperatura/salud ya leídas
			d.index = n;
			STORAGE_PROPERTY_QUERY q = {};
			q.PropertyId = StorageDeviceProperty;
			q.QueryType = PropertyStandardQuery;
			BYTE buf[4096] = {};
			DWORD got = 0;
			int bus = -1;
			if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, buf, sizeof buf, &got, nullptr) &&
			    got >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
				auto *dd = reinterpret_cast<STORAGE_DEVICE_DESCRIPTOR *>(buf);
				std::string vendor = dd->VendorIdOffset && dd->VendorIdOffset < got ? trim((const char *)buf + dd->VendorIdOffset) : "";
				std::string prod = dd->ProductIdOffset && dd->ProductIdOffset < got ? trim((const char *)buf + dd->ProductIdOffset) : "";
				d.model = trim(vendor.empty() || prod.rfind(vendor, 0) == 0 ? prod : vendor + " " + prod);
				bus = dd->BusType;
				d.bus = bus_name(bus);
			}
			if (d.model.empty())
				d.model = "Disco " + std::to_string(n);
			// penalización de búsqueda: true = disco mecánico
			q.PropertyId = StorageDeviceSeekPenaltyProperty;
			DEVICE_SEEK_PENALTY_DESCRIPTOR sp = {};
			bool sp_ok = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &sp, sizeof sp, &got, nullptr) && got >= sizeof sp;
			if (bus == 17)
				d.kind = "NVMe";
			else if (sp_ok)
				d.kind = sp.IncursSeekPenalty ? "HDD" : "SSD";
			else
				d.kind = "desconocido";
			DISK_GEOMETRY_EX geo = {};
			if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0, &geo, sizeof geo, &got, nullptr))
				d.size_gb = (uint64_t)(geo.DiskSize.QuadPart / 1000000000ULL);
			auto l = letters.find(n);
			d.letters = l == letters.end() ? "" : l->second;
			d.smart_detail = Reading::none("—", "los atributos SMART completos y el registro de salud NVMe exigen ejecutar como "
							   "administrador; AI Game Booster no se eleva en esta fase");
			CloseHandle(h);
			found.push_back(d);
		}
		disks_ = std::move(found);
	}

	static std::map<int, std::string> drive_letters()
	{
		std::map<int, std::string> m;
		DWORD mask = GetLogicalDrives();
		for (int i = 0; i < 26; i++) {
			if (!(mask & (1u << i)))
				continue;
			wchar_t root[8] = {wchar_t(L'A' + i), L':', L'\\', 0};
			UINT t = GetDriveTypeW(root);
			if (t != DRIVE_FIXED && t != DRIVE_REMOVABLE)
				continue;
			wchar_t vol[16];
			swprintf(vol, 16, L"\\\\.\\%c:", L'A' + i);
			HANDLE h = CreateFileW(vol, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
			if (h == INVALID_HANDLE_VALUE)
				continue;
			BYTE buf[sizeof(VOLUME_DISK_EXTENTS) + 8 * sizeof(DISK_EXTENT)] = {};
			DWORD got = 0;
			if (DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, buf, sizeof buf, &got, nullptr)) {
				auto *e = reinterpret_cast<VOLUME_DISK_EXTENTS *>(buf);
				for (DWORD k = 0; k < e->NumberOfDiskExtents && k < 8; k++) {
					auto &s = m[(int)e->Extents[k].DiskNumber];
					s += (s.empty() ? "" : " ") + std::string(1, char('A' + i)) + ":";
				}
			}
			CloseHandle(h);
		}
		return m;
	}

	void temperature(DiskInfo &d)
	{
		HANDLE h = open_disk(d.index);
		if (h == INVALID_HANDLE_VALUE) {
			d.temp = Reading::error("Windows", "el disco ya no responde (¿desconectado?)");
			return;
		}
		STORAGE_PROPERTY_QUERY q = {};
#ifdef _MSC_VER
		q.PropertyId = StorageDeviceTemperatureProperty;
#else
		q.PropertyId = (STORAGE_PROPERTY_ID)52; // StorageDeviceTemperatureProperty
#endif
		q.QueryType = PropertyStandardQuery;
		alignas(8) BYTE buf[1024] = {};
		DWORD got = 0;
		if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, buf, sizeof buf, &got, nullptr) &&
		    got >= sizeof(STORAGE_TEMPERATURE_DATA_DESCRIPTOR)) {
			auto *t = reinterpret_cast<STORAGE_TEMPERATURE_DATA_DESCRIPTOR *>(buf);
			if (t->InfoCount > 0 && t->TemperatureInfo[0].Temperature > -100 && t->TemperatureInfo[0].Temperature < 200) {
				d.temp = Reading::real(t->TemperatureInfo[0].Temperature, "°C", "Windows (disco)",
						       "temperatura que informa el propio disco (StorageDeviceTemperatureProperty)", Quality::Direct, 15000);
				if (t->WarningTemperature > 0)
					d.temp_warning = Reading::real(t->WarningTemperature, "°C", "Windows (disco)", "umbral de aviso del fabricante",
								       Quality::Direct, 600000);
				if (t->CriticalTemperature > 0)
					d.temp_critical = Reading::real(t->CriticalTemperature, "°C", "Windows (disco)", "umbral crítico del fabricante",
									Quality::Direct, 600000);
			} else
				d.temp = Reading::none("Windows (disco)", "el disco no informa temperatura");
		} else {
			DWORD e = GetLastError();
			d.temp = e == ERROR_ACCESS_DENIED || e == ERROR_INVALID_FUNCTION || e == ERROR_NOT_SUPPORTED || e == ERROR_INVALID_PARAMETER
					 ? Reading::none("Windows (disco)", win_err(e))
					 : Reading::error("Windows (disco)", win_err(e));
		}
		CloseHandle(h);
	}

	void health()
	{
		if (!wmi_tried_) {
			wmi_tried_ = true;
			wmi_ = std::make_unique<Wmi>(L"ROOT\\Microsoft\\Windows\\Storage");
		}
		std::vector<std::map<std::wstring, std::wstring>> rows;
		const bool ok = wmi_ && wmi_->ok() && wmi_->query(L"SELECT DeviceId, HealthStatus, FriendlyName FROM MSFT_PhysicalDisk", rows);
		for (auto &d : disks_) {
			d.health = ok ? Reading::none("WMI Storage", "Windows no informa la salud de este disco")
				      : Reading::error("WMI Storage", "no se pudo consultar el servicio de almacenamiento de Windows");
			d.health_text.clear();
			for (auto &r : rows) {
				auto id = r.find(L"DeviceId");
				if (id == r.end() || _wtoi(id->second.c_str()) != d.index)
					continue;
				auto hs = r.find(L"HealthStatus");
				if (hs == r.end())
					break;
				int v = _wtoi(hs->second.c_str());
				const char *txt = v == 0 ? "correcto" : v == 1 ? "aviso" : v == 2 ? "en mal estado" : nullptr;
				if (txt) {
					d.health = Reading::real(v, "", "WMI Storage", "estado de salud según Windows (MSFT_PhysicalDisk)", Quality::System, 60000);
					d.health_text = txt;
				} else
					d.health = Reading::none("WMI Storage", "Windows informa salud «desconocida»");
				auto fn = r.find(L"FriendlyName");
				if (fn != r.end() && !fn->second.empty())
					d.model = u8s(fn->second.c_str());
				break;
			}
		}
	}

	void activity()
	{
		auto read = [](PDH_HCOUNTER c) {
			std::map<int, double> m;
			if (!c)
				return m;
			DWORD bytes = 0, count = 0;
			if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &bytes, &count, nullptr) != (PDH_STATUS)PDH_MORE_DATA)
				return m;
			std::vector<BYTE> buf(bytes);
			auto *it = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W *>(buf.data());
			if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &bytes, &count, it) != ERROR_SUCCESS)
				return m;
			for (DWORD i = 0; i < count; i++) {
				int n = -1;
				if (it[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA && it[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA)
					continue;
				if (swscanf(it[i].szName, L"%d", &n) == 1)
					m[n] = it[i].FmtValue.doubleValue;
			}
			return m;
		};
		const bool collected = q_ && PdhCollectQueryData(q_) == ERROR_SUCCESS;
		auto idle = collected ? read(idle_) : std::map<int, double>{}, rd = collected ? read(rd_) : std::map<int, double>{},
		     wr = collected ? read(wr_) : std::map<int, double>{};
		for (auto &d : disks_) {
			auto i = idle.find(d.index);
			d.active_pct = i != idle.end() ? Reading::real(std::max(0.0, std::min(100.0, 100.0 - i->second)), "%", "PDH",
								     "tiempo activo (100 − % Idle Time)", Quality::System)
						       : Reading::none("PDH", "sin contador PhysicalDisk para este disco");
			auto r = rd.find(d.index), w = wr.find(d.index);
			d.read_bps = r != rd.end() ? Reading::real(r->second, "B/s", "PDH", {}, Quality::System) : Reading::none("PDH", "sin contador");
			d.write_bps = w != wr.end() ? Reading::real(w->second, "B/s", "PDH", {}, Quality::System) : Reading::none("PDH", "sin contador");
		}
	}
};

// ------------------------------------------------------------------ ventiladores del sistema
class SystemFansWin : public SystemFanEngine {
public:
	void sample(std::vector<FanInfo> &fans, std::vector<FanCategoryStatus> &cats) override
	{
		// Win32_Fan no cambia durante la sesión: una consulta al arrancar
		if (!queried_) {
			queried_ = true;
			Wmi w(L"ROOT\\CIMV2");
			std::vector<std::map<std::wstring, std::wstring>> rows;
			wmi_ok_ = w.ok() && w.query(L"SELECT DeviceID, Name, Status FROM Win32_Fan", rows);
			for (auto &r : rows) {
				FanInfo f;
				auto id = r.find(L"DeviceID"), nm = r.find(L"Name");
				f.device_id = id != r.end() ? u8s(id->second.c_str()) : "Win32_Fan";
				f.name = nm != r.end() ? u8s(nm->second.c_str()) : f.device_id;
				f.location = FanLocation::Unknown; // el firmware no dice dónde está
				f.rpm = Reading::none("WMI Win32_Fan", "Windows solo informa que el ventilador existe, no su velocidad");
				f.pct = Reading::none("WMI Win32_Fan", "Windows solo informa que el ventilador existe, no su velocidad");
				f.control = Support::Unsupported;
				f.control_note = "Windows no ofrece control de este ventilador";
				found_.push_back(f);
			}
		}
		for (auto &f : found_)
			fans.push_back(f);
		const std::string why =
			"Estos ventiladores van conectados a la placa base; sus RPM las mide el chip Super I/O de la placa y Windows no "
			"las publica. Leerlas exige un controlador de núcleo, que no está autorizado. Por eso no se muestra ningún "
			"ventilador de esta categoría (no se inventan)." +
			std::string(wmi_ok_ ? "" : " Además, la consulta WMI de ventiladores falló.");
		for (FanLocation l : {FanLocation::Cpu, FanLocation::Case, FanLocation::Board})
			cats.push_back({l, Status::Unavailable, why});
	}

private:
	bool queried_ = false, wmi_ok_ = false;
	std::vector<FanInfo> found_;
};

std::unique_ptr<StorageEngine> StorageEngine::create() { return std::make_unique<StorageWin>(); }
std::unique_ptr<SystemFanEngine> SystemFanEngine::create() { return std::make_unique<SystemFansWin>(); }

#else
class NoStorage : public StorageEngine {
public:
	void sample(std::vector<DiskInfo> &) override {}
};
class NoFans : public SystemFanEngine {
public:
	void sample(std::vector<FanInfo> &, std::vector<FanCategoryStatus> &) override {}
};
std::unique_ptr<StorageEngine> StorageEngine::create() { return std::make_unique<NoStorage>(); }
std::unique_ptr<SystemFanEngine> SystemFanEngine::create() { return std::make_unique<NoFans>(); }
#endif

} // namespace agb
