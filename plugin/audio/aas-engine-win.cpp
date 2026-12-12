// AI Audio Studio — motor de audio de Windows. Copyright (C) 2026 Nathanael Diaz. GPL-2.0.
// Solo APIs públicas de Core Audio: IMMDeviceEnumerator, IAudioSessionManager2, ISimpleAudioVolume,
// IAudioMeterInformation, IAudioEndpointVolume, IAudioClient::GetMixFormat.
#include "aas-engine.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <audioclient.h>
#include <wrl/client.h>
#if defined(__MINGW32__) && !defined(__IAudioMeterInformation_INTERFACE_DEFINED__)
// MinGW (solo para la comprobación de compilación) no define esta interfaz pública de endpointvolume.h
MIDL_INTERFACE("C02216F6-8C67-4B5B-9D00-D008E73E0064")
IAudioMeterInformation : public IUnknown
{
	virtual HRESULT STDMETHODCALLTYPE GetPeakValue(float *pfPeak) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetMeteringChannelCount(UINT *pnChannelCount) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetChannelsPeakValues(UINT32 u32ChannelCount, float *afPeakValues) = 0;
	virtual HRESULT STDMETHODCALLTYPE QueryHardwareSupport(DWORD *pdwHardwareSupportMask) = 0;
};
__CRT_UUID_DECL(IAudioMeterInformation, 0xC02216F6, 0x8C67, 0x4B5B, 0x9D, 0x00, 0xD0, 0x08, 0xE7, 0x3E, 0x00, 0x64)
#endif
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#include <cwctype>

namespace aas {

#ifdef _WIN32
using Microsoft::WRL::ComPtr;
// PKEY_Device_FriendlyName (valor público de functiondiscoverykeys_devpkey.h), definido aquí para no depender de INITGUID
static const PROPERTYKEY kFriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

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
static std::string lower(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
	return s;
}

// descripción del ejecutable («Discord», «Google Chrome», «Spotify»), en caché por ruta
static std::string file_description(const std::wstring &path)
{
	static std::mutex mx;
	static std::map<std::wstring, std::string> cache;
	{
		std::lock_guard<std::mutex> lk(mx);
		auto it = cache.find(path);
		if (it != cache.end())
			return it->second;
	}
	std::string out;
	DWORD h = 0, sz = GetFileVersionInfoSizeW(path.c_str(), &h);
	if (sz) {
		std::vector<BYTE> buf(sz);
		if (GetFileVersionInfoW(path.c_str(), 0, sz, buf.data())) {
			struct LANGCP {
				WORD lang, cp;
			} *tr = nullptr;
			UINT n = 0;
			if (VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation", (LPVOID *)&tr, &n) && n >= sizeof(LANGCP)) {
				wchar_t q[80];
				swprintf(q, 80, L"\\StringFileInfo\\%04x%04x\\FileDescription", tr[0].lang, tr[0].cp);
				wchar_t *d = nullptr;
				UINT dn = 0;
				if (VerQueryValueW(buf.data(), q, (LPVOID *)&d, &dn) && d && dn > 1)
					out = u8(d);
			}
		}
	}
	while (!out.empty() && (out.back() == ' ' || out.back() == '.'))
		out.pop_back();
	std::lock_guard<std::mutex> lk(mx);
	cache[path] = out;
	return out;
}

static std::wstring process_path(DWORD pid)
{
	HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (!p)
		return {};
	wchar_t buf[MAX_PATH * 2];
	DWORD n = (DWORD)(sizeof(buf) / sizeof(buf[0]));
	std::wstring r;
	if (QueryFullProcessImageNameW(p, 0, buf, &n))
		r.assign(buf, n);
	CloseHandle(p);
	return r;
}

struct SessionRef {
	ComPtr<IAudioSessionControl2> ctl;
	ComPtr<ISimpleAudioVolume> vol;
	ComPtr<IAudioMeterInformation> meter;
	std::string key, device;
	DWORD pid = 0;
};
struct DeviceRef {
	DeviceInfo info;
	ComPtr<IAudioEndpointVolume> epv;
	ComPtr<IAudioMeterInformation> meter;
};

enum class CmdType { AppVol, AppMute, DevVol, DevMute };
struct Cmd {
	CmdType t;
	std::string key;
	float v = 0;
	bool b = false;
};

static struct {
	std::mutex mx;                  // protege apps, devices, status, cmds
	std::condition_variable cv;
	std::vector<AppInfo> apps;
	std::vector<DeviceInfo> devices;
	EngineStatus status;
	std::vector<Cmd> cmds;
	std::thread th;
	std::atomic<bool> stop{false};
} E;

// ------------------------------------------------------------------ hilo del motor
class Worker {
public:
	void run()
	{
		HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		const bool com = SUCCEEDED(hr);
		hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enm_));
		if (FAILED(hr)) {
			set_error("no se pudo crear IMMDeviceEnumerator", hr);
		} else {
			auto last_full = std::chrono::steady_clock::now() - std::chrono::seconds(5);
			double meter_ms_avg = 0;
			while (!E.stop) {
				auto now = std::chrono::steady_clock::now();
				if (now - last_full >= std::chrono::milliseconds(1000)) {
					full_refresh();
					last_full = now;
				}
				apply_commands();
				auto t0 = std::chrono::steady_clock::now();
				read_meters();
				double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
				meter_ms_avg = meter_ms_avg * 0.95 + ms * 0.05;
				{
					std::lock_guard<std::mutex> lk(E.mx);
					E.status.meter_tick_ms = meter_ms_avg;
				}
				std::unique_lock<std::mutex> lk(E.mx);
				E.cv.wait_for(lk, std::chrono::milliseconds(50), [] { return E.stop.load() || !E.cmds.empty(); });
			}
		}
		sessions_.clear();
		devs_.clear();
		enm_.Reset();
		if (com)
			CoUninitialize();
		std::lock_guard<std::mutex> lk(E.mx);
		E.status.running = false;
	}

private:
	ComPtr<IMMDeviceEnumerator> enm_;
	std::vector<SessionRef> sessions_;
	std::vector<DeviceRef> devs_;
	std::map<std::string, DeviceInfo> fmt_cache_; // formato de mezcla por id de dispositivo

	void set_error(const char *what, HRESULT hr)
	{
		char b[160];
		snprintf(b, sizeof b, "%s (0x%08lx)", what, (unsigned long)hr);
		std::lock_guard<std::mutex> lk(E.mx);
		E.status.error = b;
	}

	std::string default_id(EDataFlow flow, ERole role)
	{
		ComPtr<IMMDevice> d;
		LPWSTR id = nullptr;
		std::string r;
		if (SUCCEEDED(enm_->GetDefaultAudioEndpoint(flow, role, &d)) && SUCCEEDED(d->GetId(&id))) {
			r = u8(id);
			CoTaskMemFree(id);
		}
		return r;
	}

	void full_refresh()
	{
		auto t0 = std::chrono::steady_clock::now();
		std::vector<DeviceRef> devs;
		std::vector<SessionRef> sess;
		for (int flow = 0; flow < 2; flow++) {
			const EDataFlow df = flow ? eCapture : eRender;
			const std::string dcon = default_id(df, eConsole), dcom = default_id(df, eCommunications);
			ComPtr<IMMDeviceCollection> col;
			if (FAILED(enm_->EnumAudioEndpoints(df, DEVICE_STATE_ACTIVE, &col)))
				continue;
			UINT n = 0;
			col->GetCount(&n);
			for (UINT i = 0; i < n; i++) {
				ComPtr<IMMDevice> dev;
				if (FAILED(col->Item(i, &dev)))
					continue;
				DeviceRef dr;
				LPWSTR wid = nullptr;
				if (SUCCEEDED(dev->GetId(&wid))) {
					dr.info.id = u8(wid);
					CoTaskMemFree(wid);
				}
				ComPtr<IPropertyStore> ps;
				if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps))) {
					PROPVARIANT pv;
					PropVariantInit(&pv);
					if (SUCCEEDED(ps->GetValue(kFriendlyName, &pv)) && pv.vt == VT_LPWSTR)
						dr.info.name = u8(pv.pwszVal);
					PropVariantClear(&pv);
				}
				dr.info.capture = flow == 1;
				dr.info.default_console = dr.info.id == dcon;
				dr.info.default_comms = dr.info.id == dcom;
				dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void **)dr.epv.GetAddressOf());
				dev->Activate(__uuidof(IAudioMeterInformation), CLSCTX_ALL, nullptr, (void **)dr.meter.GetAddressOf());
				auto fc = fmt_cache_.find(dr.info.id);
				if (fc == fmt_cache_.end()) { // formato de mezcla: solo la primera vez que se ve el dispositivo
					DeviceInfo f;
					ComPtr<IAudioClient> ac;
					if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)ac.GetAddressOf()))) {
						WAVEFORMATEX *wf = nullptr;
						if (SUCCEEDED(ac->GetMixFormat(&wf)) && wf) {
							f.channels = wf->nChannels;
							f.sample_rate = wf->nSamplesPerSec;
							f.bits = wf->wBitsPerSample;
							CoTaskMemFree(wf);
						}
					}
					fc = fmt_cache_.emplace(dr.info.id, f).first;
				}
				dr.info.channels = fc->second.channels;
				dr.info.sample_rate = fc->second.sample_rate;
				dr.info.bits = fc->second.bits;
				if (flow == 0)
					enum_sessions(dev.Get(), dr.info.name, sess);
				devs.push_back(std::move(dr));
			}
		}
		devs_.swap(devs);
		sessions_.swap(sess);
		read_meters(); // publica enseguida la lista nueva
		double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		std::lock_guard<std::mutex> lk(E.mx);
		E.status.running = true;
		E.status.refreshes++;
		E.status.last_refresh_ms = ms;
	}

	void enum_sessions(IMMDevice *dev, const std::string &devname, std::vector<SessionRef> &out)
	{
		ComPtr<IAudioSessionManager2> mgr;
		if (FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, (void **)mgr.GetAddressOf())))
			return;
		ComPtr<IAudioSessionEnumerator> en;
		if (FAILED(mgr->GetSessionEnumerator(&en)))
			return;
		int n = 0;
		en->GetCount(&n);
		for (int i = 0; i < n; i++) {
			ComPtr<IAudioSessionControl> c;
			if (FAILED(en->GetSession(i, &c)))
				continue;
			SessionRef s;
			if (FAILED(c.As(&s.ctl)))
				continue;
			AudioSessionState st = AudioSessionStateInactive;
			s.ctl->GetState(&st);
			if (st == AudioSessionStateExpired)
				continue;
			s.ctl->GetProcessId(&s.pid);
			if (s.ctl->IsSystemSoundsSession() == S_OK)
				s.key = "#system";
			else {
				std::wstring p = process_path(s.pid);
				if (p.empty()) // proceso protegido o ya cerrado: se identifica por pid
					s.key = "#pid:" + std::to_string(s.pid);
				else
					s.key = lower(u8(p.c_str()));
			}
			c.As(&s.vol);
			c.As(&s.meter);
			s.device = devname;
			out.push_back(std::move(s));
		}
	}

	void read_meters()
	{
		std::map<std::string, AppInfo> apps;
		std::vector<std::string> order;
		for (auto &s : sessions_) {
			auto it = apps.find(s.key);
			if (it == apps.end()) {
				AppInfo a;
				a.key = s.key;
				if (s.key == "#system")
					a.name = "Sonidos del sistema";
				else if (s.key.rfind("#pid:", 0) == 0)
					a.name = "Proceso " + std::to_string(s.pid);
				else {
					std::wstring wp = process_path(s.pid);
					a.path = u8(wp.c_str());
					a.name = file_description(wp);
					if (a.name.empty()) {
						LPWSTR dn = nullptr;
						if (SUCCEEDED(s.ctl->GetDisplayName(&dn)) && dn) {
							if (dn[0] && dn[0] != L'@')
								a.name = u8(dn);
							CoTaskMemFree(dn);
						}
					}
					if (a.name.empty()) {
						size_t sl = a.path.find_last_of("\\/");
						a.name = a.path.substr(sl == std::string::npos ? 0 : sl + 1);
						if (a.name.size() > 4 && lower(a.name.substr(a.name.size() - 4)) == ".exe")
							a.name.resize(a.name.size() - 4);
					}
				}
				if (s.vol) {
					s.vol->GetMasterVolume(&a.volume);
					BOOL m = FALSE;
					s.vol->GetMute(&m);
					a.mute = m != FALSE;
				}
				it = apps.emplace(s.key, a).first;
				order.push_back(s.key);
			}
			AppInfo &a = it->second;
			a.sessions++;
			if (std::find(a.pids.begin(), a.pids.end(), s.pid) == a.pids.end())
				a.pids.push_back(s.pid);
			if (std::find(a.devices.begin(), a.devices.end(), s.device) == a.devices.end())
				a.devices.push_back(s.device);
			AudioSessionState st = AudioSessionStateInactive;
			s.ctl->GetState(&st);
			a.active = a.active || st == AudioSessionStateActive;
			float pk = 0;
			if (s.meter && SUCCEEDED(s.meter->GetPeakValue(&pk)))
				a.peak = std::max(a.peak, pk);
		}
		std::vector<AppInfo> list;
		for (auto &k : order)
			list.push_back(apps[k]);
		std::vector<DeviceInfo> dl;
		for (auto &d : devs_) {
			DeviceInfo i = d.info;
			if (d.epv) {
				d.epv->GetMasterVolumeLevelScalar(&i.volume);
				BOOL m = FALSE;
				d.epv->GetMute(&m);
				i.mute = m != FALSE;
			}
			if (d.meter)
				d.meter->GetPeakValue(&i.peak);
			dl.push_back(i);
		}
		std::lock_guard<std::mutex> lk(E.mx);
		E.apps.swap(list);
		E.devices.swap(dl);
	}

	void apply_commands()
	{
		std::vector<Cmd> cmds;
		{
			std::lock_guard<std::mutex> lk(E.mx);
			cmds.swap(E.cmds);
		}
		for (auto &c : cmds) {
			if (c.t == CmdType::AppVol || c.t == CmdType::AppMute) {
				for (auto &s : sessions_)
					if (s.key == c.key && s.vol) {
						if (c.t == CmdType::AppVol)
							s.vol->SetMasterVolume(std::clamp(c.v, 0.f, 1.f), nullptr);
						else
							s.vol->SetMute(c.b ? TRUE : FALSE, nullptr);
					}
			} else {
				for (auto &d : devs_)
					if (d.info.id == c.key && d.epv) {
						if (c.t == CmdType::DevVol)
							d.epv->SetMasterVolumeLevelScalar(std::clamp(c.v, 0.f, 1.f), nullptr);
						else
							d.epv->SetMute(c.b ? TRUE : FALSE, nullptr);
					}
			}
		}
	}
};

void engine_start()
{
	if (E.th.joinable())
		return;
	E.stop = false;
	{
		std::lock_guard<std::mutex> lk(E.mx);
		E.status = EngineStatus{};
	}
	E.th = std::thread([] { Worker().run(); });
}
void engine_stop()
{
	if (!E.th.joinable())
		return;
	E.stop = true;
	E.cv.notify_all();
	E.th.join();
}
std::vector<AppInfo> engine_apps()
{
	std::lock_guard<std::mutex> lk(E.mx);
	return E.apps;
}
std::vector<DeviceInfo> engine_devices()
{
	std::lock_guard<std::mutex> lk(E.mx);
	return E.devices;
}
EngineStatus engine_status()
{
	std::lock_guard<std::mutex> lk(E.mx);
	return E.status;
}
static bool push(CmdType t, const std::string &key, float v, bool b, bool app)
{
	std::lock_guard<std::mutex> lk(E.mx);
	bool found = false;
	if (app) {
		for (auto &a : E.apps)
			if (a.key == key)
				found = true;
	} else {
		for (auto &d : E.devices)
			if (d.id == key)
				found = true;
	}
	if (!found)
		return false;
	E.cmds.push_back(Cmd{t, key, v, b});
	E.cv.notify_all();
	return true;
}
bool engine_set_app_volume(const std::string &key, float v)
{
	return push(CmdType::AppVol, key, v, false, true);
}
bool engine_set_app_mute(const std::string &key, bool m)
{
	return push(CmdType::AppMute, key, 0, m, true);
}
bool engine_set_device_volume(const std::string &id, float v)
{
	return push(CmdType::DevVol, id, v, false, false);
}
bool engine_set_device_mute(const std::string &id, bool m)
{
	return push(CmdType::DevMute, id, 0, m, false);
}

#else // no Windows: el motor no tiene nada que enumerar (compilación de pruebas en Linux)
void engine_start() {}
void engine_stop() {}
std::vector<AppInfo> engine_apps() { return {}; }
std::vector<DeviceInfo> engine_devices() { return {}; }
EngineStatus engine_status() { return {}; }
bool engine_set_app_volume(const std::string &, float) { return false; }
bool engine_set_app_mute(const std::string &, bool) { return false; }
bool engine_set_device_volume(const std::string &, float) { return false; }
bool engine_set_device_mute(const std::string &, bool) { return false; }
static std::string lower(std::string s)
{
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
	return s;
}
#endif

// ------------------------------------------------------------------ búsqueda por palabras (JARVIS y panel)
static std::string fold(const std::string &in)
{
	// minúsculas y sin tildes (UTF-8 de las vocales españolas más comunes)
	std::string s = lower(in), o;
	for (size_t i = 0; i < s.size(); i++) {
		unsigned char c = (unsigned char)s[i];
		if (c == 0xC3 && i + 1 < s.size()) {
			unsigned char d = (unsigned char)s[i + 1];
			const char *map = nullptr;
			switch (d) {
			case 0xA1: case 0x81: map = "a"; break;
			case 0xA9: case 0x89: map = "e"; break;
			case 0xAD: case 0x8D: map = "i"; break;
			case 0xB3: case 0x93: map = "o"; break;
			case 0xBA: case 0x9A: case 0xBC: map = "u"; break;
			case 0xB1: case 0x91: map = "n"; break;
			}
			if (map) {
				o += map;
				i++;
				continue;
			}
		}
		o += (char)c;
	}
	return o;
}

std::string engine_find_app(const std::string &words)
{
	const std::string w = fold(words);
	auto apps = engine_apps();
	if (apps.empty() || w.empty())
		return {};
	auto has = [&](const char *x) { return w.find(x) != std::string::npos; };
	// 1) nombre o ejecutable mencionado directamente
	for (auto &a : apps) {
		std::string n = fold(a.name), p = fold(a.path);
		size_t sl = p.find_last_of("\\/");
		std::string exe = sl == std::string::npos ? p : p.substr(sl + 1);
		if (exe.size() > 4)
			exe.resize(exe.size() - 4);
		if ((!n.empty() && w.find(n) != std::string::npos) || (exe.size() >= 3 && w.find(exe) != std::string::npos))
			return a.key;
	}
	// 2) categorías habituales
	struct Cat {
		const char *word;
		std::vector<const char *> exes;
	};
	static const std::vector<Cat> cats = {
		{"navegador", {"chrome", "msedge", "firefox", "opera", "brave", "vivaldi"}},
		{"musica", {"spotify", "music", "itunes", "tidal", "deezer"}},
		{"chat", {"discord", "teams", "zoom", "skype", "telegram", "whatsapp", "slack"}},
		{"llamada", {"discord", "teams", "zoom", "skype", "whatsapp"}},
		{"sistema", {"#system"}},
	};
	for (auto &c : cats)
		if (has(c.word))
			for (const char *e : c.exes)
				for (auto &a : apps)
					if (fold(a.key).find(e) != std::string::npos)
						return a.key;
	// 3) «el juego»: el que suena desde una carpeta de juegos conocida
	if (has("juego") || has("game")) {
		static const char *dirs[] = {"steamapps", "epic games", "riot games", "\\games\\", "battle.net", "ubisoft", "ea games", "xboxgames", "gog galaxy"};
		for (auto &a : apps)
			for (const char *d : dirs)
				if (fold(a.path).find(d) != std::string::npos)
					return a.key;
	}
	return {};
}

} // namespace aas
