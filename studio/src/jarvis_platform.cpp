/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — JARVIS AI: capa de plataforma. Windows: WinHTTP (WebSocket), waveOut, SAPI, WIC.
#include "jarvis_platform.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string b64_encode(const void *data, size_t n)
{
	const uint8_t *d = (const uint8_t *)data;
	std::string o;
	o.reserve((n + 2) / 3 * 4);
	size_t i = 0;
	for (; i + 2 < n; i += 3) {
		uint32_t v = (d[i] << 16) | (d[i + 1] << 8) | d[i + 2];
		o += B64[v >> 18];
		o += B64[(v >> 12) & 63];
		o += B64[(v >> 6) & 63];
		o += B64[v & 63];
	}
	if (i < n) {
		uint32_t v = d[i] << 16;
		if (i + 1 < n)
			v |= d[i + 1] << 8;
		o += B64[v >> 18];
		o += B64[(v >> 12) & 63];
		o += i + 1 < n ? B64[(v >> 6) & 63] : '=';
		o += '=';
	}
	return o;
}

std::string b64_decode(const std::string &s)
{
	static int8_t T[256];
	static bool init = false;
	if (!init) {
		memset(T, -1, sizeof(T));
		for (int i = 0; i < 64; i++)
			T[(uint8_t)B64[i]] = (int8_t)i;
		init = true;
	}
	std::string o;
	o.reserve(s.size() * 3 / 4);
	uint32_t v = 0;
	int bits = 0;
	for (unsigned char c : s) {
		if (T[c] < 0)
			continue;
		v = (v << 6) | (uint32_t)T[c];
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			o += (char)((v >> bits) & 0xFF);
		}
	}
	return o;
}

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <mmsystem.h>
#include <objbase.h>
#include <sapi.h>
#include <wincodec.h>

static std::wstring w_(const std::string &s)
{
	if (s.empty())
		return L"";
	int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
	std::wstring w(n, 0);
	MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
	return w;
}
static std::string u_(const std::wstring &w)
{
	if (w.empty())
		return "";
	int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
	std::string s(n, 0);
	WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
	return s;
}

// ------------------------------- WebSocket ---------------------------------
struct WinWs : WsConn {
	HINTERNET ses = nullptr, con = nullptr, ws = nullptr;
	std::mutex send_mx;
	std::atomic<bool> closed{false};
	~WinWs() override { close(); }
	bool send_text(const std::string &s) override
	{
		std::lock_guard<std::mutex> lk(send_mx);
		if (!ws || closed)
			return false;
		return WinHttpWebSocketSend(ws, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE, (PVOID)s.data(), (DWORD)s.size()) == NO_ERROR;
	}
	bool recv(std::string &msg, std::string &err) override
	{
		msg.clear();
		std::vector<char> buf(64 * 1024);
		for (;;) {
			if (!ws || closed) {
				err = "conexión cerrada";
				return false;
			}
			DWORD rd = 0;
			WINHTTP_WEB_SOCKET_BUFFER_TYPE type;
			DWORD rc = WinHttpWebSocketReceive(ws, buf.data(), (DWORD)buf.size(), &rd, &type);
			if (rc != NO_ERROR) {
				err = "error de red " + std::to_string(rc);
				return false;
			}
			if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
				USHORT st = 0;
				BYTE reason[124];
				DWORD rl = 0;
				WinHttpWebSocketQueryCloseStatus(ws, &st, reason, sizeof(reason), &rl);
				err = "el servidor cerró la conexión (" + std::to_string(st) + (rl ? ": " + std::string((char *)reason, rl) : "") + ")";
				return false;
			}
			msg.append(buf.data(), rd);
			if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE || type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE)
				return true;
		}
	}
	void close() override
	{
		bool was = closed.exchange(true);
		if (!was && ws)
			WinHttpWebSocketClose(ws, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
		std::lock_guard<std::mutex> lk(send_mx);
		if (ws)
			WinHttpCloseHandle(ws);
		if (con)
			WinHttpCloseHandle(con);
		if (ses)
			WinHttpCloseHandle(ses);
		ws = con = ses = nullptr;
	}
};

std::unique_ptr<WsConn> ws_connect(const std::string &host, const std::string &path,
				   const std::vector<std::pair<std::string, std::string>> &headers, int &http_status,
				   std::string &err)
{
	http_status = 0;
	auto c = std::make_unique<WinWs>();
	c->ses = WinHttpOpen(L"AIViralClips-JARVIS/0.7", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	if (!c->ses)
		c->ses = WinHttpOpen(L"AIViralClips-JARVIS/0.7", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	if (!c->ses) {
		err = "WinHTTP no disponible";
		return nullptr;
	}
	WinHttpSetTimeouts(c->ses, 10000, 10000, 15000, 0); // recepción sin límite: la conexión queda abierta
	c->con = WinHttpConnect(c->ses, w_(host).c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
	HINTERNET req = c->con ? WinHttpOpenRequest(c->con, L"GET", w_(path).c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
						    WINHTTP_FLAG_SECURE)
			       : nullptr;
	if (!req) {
		err = "no se pudo preparar la conexión (" + std::to_string(GetLastError()) + ")";
		return nullptr;
	}
	WinHttpSetOption(req, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0);
	std::wstring hs;
	for (auto &h : headers)
		hs += w_(h.first) + L": " + w_(h.second) + L"\r\n";
	BOOL ok = WinHttpSendRequest(req, hs.c_str(), (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(req, nullptr);
	if (!ok) {
		DWORD e = GetLastError();
		err = e == ERROR_WINHTTP_NAME_NOT_RESOLVED || e == ERROR_WINHTTP_CANNOT_CONNECT ? "sin conexión a Internet"
			  : e == ERROR_WINHTTP_TIMEOUT					      ? "tiempo de espera agotado"
										      : "error de red " + std::to_string(e);
		WinHttpCloseHandle(req);
		return nullptr;
	}
	DWORD st = 0, sl = sizeof(st);
	WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &st, &sl, WINHTTP_NO_HEADER_INDEX);
	http_status = (int)st;
	if (st != 101) {
		std::string body;
		DWORD avail = 0;
		while (WinHttpQueryDataAvailable(req, &avail) && avail && body.size() < 8192) {
			std::string chunk(avail, 0);
			DWORD rd = 0;
			if (!WinHttpReadData(req, &chunk[0], avail, &rd) || !rd)
				break;
			body.append(chunk.data(), rd);
		}
		err = "HTTP " + std::to_string(st) + (body.empty() ? "" : ": " + body.substr(0, 400));
		WinHttpCloseHandle(req);
		return nullptr;
	}
	c->ws = WinHttpWebSocketCompleteUpgrade(req, 0);
	WinHttpCloseHandle(req);
	if (!c->ws) {
		err = "no se pudo completar el WebSocket";
		return nullptr;
	}
	return c;
}

// ------------------------------- canal privado ------------------------------
struct AudioOut::Impl {
	HWAVEOUT h = nullptr;
	std::string dev;
	static const int NB = 8, BS = 960; // 8 × 40 ms
	WAVEHDR hdr[NB];
	int16_t data[NB][BS];
	bool submitted[NB] = {};
	std::deque<int16_t> q;
	std::mutex mx;
	std::condition_variable cv;
	std::thread th;
	std::atomic<bool> run{false};
	std::atomic<float> vol{1.0f};
	uint64_t submitted_total = 0, base_played = 0;
	HANDLE ev = nullptr;
	void loop()
	{
		while (run) {
			bool any = false;
			{
				std::lock_guard<std::mutex> lk(mx);
				for (int i = 0; i < NB; i++) {
					if (submitted[i] && !(hdr[i].dwFlags & WHDR_DONE))
						continue;
					if (submitted[i]) {
						waveOutUnprepareHeader(h, &hdr[i], sizeof(WAVEHDR));
						submitted[i] = false;
					}
					if (q.empty())
						continue;
					size_t n = q.size() < (size_t)BS ? q.size() : (size_t)BS;
					float g = vol;
					for (size_t k = 0; k < n; k++) {
						float v = q.front() * g;
						q.pop_front();
						data[i][k] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
					}
					memset(&hdr[i], 0, sizeof(WAVEHDR));
					hdr[i].lpData = (LPSTR)data[i];
					hdr[i].dwBufferLength = (DWORD)(n * 2);
					waveOutPrepareHeader(h, &hdr[i], sizeof(WAVEHDR));
					waveOutWrite(h, &hdr[i], sizeof(WAVEHDR));
					submitted[i] = true;
					submitted_total += n;
					any = true;
				}
			}
			if (!any)
				WaitForSingleObject(ev, 15);
		}
	}
	uint64_t pos()
	{
		if (!h)
			return 0;
		MMTIME t;
		t.wType = TIME_SAMPLES;
		if (waveOutGetPosition(h, &t, sizeof(t)) != MMSYSERR_NOERROR)
			return 0;
		return t.wType == TIME_SAMPLES ? t.u.sample : t.wType == TIME_BYTES ? t.u.cb / 2 : 0;
	}
};

AudioOut::AudioOut() : p(new Impl) {}
AudioOut::~AudioOut()
{
	close();
	delete p;
}

std::vector<std::string> audio_out_devices()
{
	std::vector<std::string> v;
	UINT n = waveOutGetNumDevs();
	for (UINT i = 0; i < n; i++) {
		WAVEOUTCAPSW c;
		if (waveOutGetDevCapsW(i, &c, sizeof(c)) == MMSYSERR_NOERROR)
			v.push_back(u_(c.szPname));
	}
	return v;
}

bool AudioOut::open(const std::string &device_name, std::string &err)
{
	close();
	UINT id = WAVE_MAPPER;
	if (!device_name.empty()) {
		UINT n = waveOutGetNumDevs();
		for (UINT i = 0; i < n; i++) {
			WAVEOUTCAPSW c;
			if (waveOutGetDevCapsW(i, &c, sizeof(c)) == MMSYSERR_NOERROR) {
				std::string nm = u_(c.szPname);
				if (nm == device_name || (nm.size() >= 20 && device_name.compare(0, nm.size(), nm) == 0))
					id = i;
			}
		}
		if (id == WAVE_MAPPER) {
			err = "no se encontró el dispositivo «" + device_name + "»";
			return false;
		}
	}
	WAVEFORMATEX wf = {};
	wf.wFormatTag = WAVE_FORMAT_PCM;
	wf.nChannels = 1;
	wf.nSamplesPerSec = AIVC_VOICE_RATE;
	wf.wBitsPerSample = 16;
	wf.nBlockAlign = 2;
	wf.nAvgBytesPerSec = AIVC_VOICE_RATE * 2;
	p->ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	MMRESULT r = waveOutOpen(&p->h, id, &wf, (DWORD_PTR)p->ev, 0, CALLBACK_EVENT);
	if (r != MMSYSERR_NOERROR) {
		err = "Windows no abrió el dispositivo de audio (" + std::to_string(r) + ")";
		p->h = nullptr;
		return false;
	}
	p->dev = device_name.empty() ? "predeterminado de Windows" : device_name;
	p->submitted_total = p->base_played = 0;
	p->run = true;
	p->th = std::thread([this] { p->loop(); });
	return true;
}

void AudioOut::close()
{
	if (!p->h)
		return;
	p->run = false;
	SetEvent(p->ev);
	if (p->th.joinable())
		p->th.join();
	waveOutReset(p->h);
	for (int i = 0; i < Impl::NB; i++)
		if (p->submitted[i]) {
			waveOutUnprepareHeader(p->h, &p->hdr[i], sizeof(WAVEHDR));
			p->submitted[i] = false;
		}
	waveOutClose(p->h);
	p->h = nullptr;
	CloseHandle(p->ev);
	p->ev = nullptr;
	std::lock_guard<std::mutex> lk(p->mx);
	p->q.clear();
}

void AudioOut::push(const int16_t *s, size_t n)
{
	if (!p->h)
		return;
	{
		std::lock_guard<std::mutex> lk(p->mx);
		p->q.insert(p->q.end(), s, s + n);
	}
	SetEvent(p->ev);
}

void AudioOut::flush()
{
	if (!p->h)
		return;
	std::lock_guard<std::mutex> lk(p->mx);
	p->q.clear();
	uint64_t played = p->base_played + p->pos();
	waveOutReset(p->h); // devuelve todos los búferes y pone la posición a cero
	for (int i = 0; i < Impl::NB; i++)
		if (p->submitted[i]) {
			waveOutUnprepareHeader(p->h, &p->hdr[i], sizeof(WAVEHDR));
			p->submitted[i] = false;
		}
	p->base_played = played;
	p->submitted_total = played;
}

uint64_t AudioOut::played_samples()
{
	std::lock_guard<std::mutex> lk(p->mx);
	return p->base_played + p->pos();
}
uint64_t AudioOut::queued_samples()
{
	std::lock_guard<std::mutex> lk(p->mx);
	return p->submitted_total + p->q.size();
}
bool AudioOut::busy()
{
	if (!p->h)
		return false;
	return queued_samples() > played_samples() + 240;
}
void AudioOut::set_volume(float v)
{
	p->vol = v < 0 ? 0 : v > 2 ? 2 : v;
}
std::string AudioOut::device() const
{
	return p->dev;
}
bool AudioOut::is_open() const
{
	return p->h != nullptr;
}

// ------------------------------- memoria compartida -------------------------
aivc_voice_shm *voice_shm_open()
{
	static aivc_voice_shm *m = nullptr;
	if (m)
		return m;
	HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, (DWORD)sizeof(aivc_voice_shm), AIVC_SHM_VOICE);
	if (!h)
		return nullptr;
	m = (aivc_voice_shm *)MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(aivc_voice_shm));
	if (m && (m->magic != AIVC_VOICE_MAGIC || m->version != AIVC_VOICE_VERSION)) {
		memset(m, 0, offsetof(aivc_voice_shm, out));
		m->version = AIVC_VOICE_VERSION;
		m->magic = AIVC_VOICE_MAGIC;
	}
	return m;
}

// ------------------------------- voz local (SAPI) ---------------------------
static const GUID kCLSID_SpVoice = {0x96749377, 0x3391, 0x11D2, {0x9E, 0xE3, 0x00, 0xC0, 0x4F, 0x79, 0x73, 0x96}};
static const GUID kCLSID_SpStream = {0x715D9C59, 0x4442, 0x11D2, {0x96, 0x05, 0x00, 0xC0, 0x4F, 0x8E, 0xE6, 0x28}};
static const GUID kCLSID_SpObjectTokenCategory = {0xA910187F, 0x0C7A, 0x45AC, {0x92, 0xCC, 0x59, 0xED, 0xAF, 0xB7, 0x7B, 0x53}};
static const GUID kSPDFID_WaveFormatEx = {0xC31ADBAE, 0x527F, 0x4ff5, {0xA2, 0x30, 0xF6, 0x2B, 0xB6, 0x1F, 0xF7, 0x0C}};

struct ComInit {
	bool ok;
	ComInit() { ok = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)); }
	~ComInit()
	{
		if (ok)
			CoUninitialize();
	}
};

static const wchar_t *kVoiceCats[] = {L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Speech_OneCore\\Voices",
				      L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Speech\\Voices"};

static std::string lcid_lang(const std::wstring &attr)
{
	// "C0A;40A" → primer LCID; idioma principal = LCID & 0x3FF (0x0A = español, 0x09 = inglés)
	unsigned v = 0;
	swscanf(attr.c_str(), L"%x", &v);
	switch (v & 0x3FF) {
	case 0x0A:
		return "es";
	case 0x09:
		return "en";
	case 0x16:
		return "pt";
	case 0x0C:
		return "fr";
	default:
		return "";
	}
}

template <typename F> static void enum_voice_tokens(F fn)
{
	for (auto cat : kVoiceCats) {
		ISpObjectTokenCategory *c = nullptr;
		if (FAILED(CoCreateInstance(kCLSID_SpObjectTokenCategory, nullptr, CLSCTX_ALL, __uuidof(ISpObjectTokenCategory), (void **)&c)))
			continue;
		IEnumSpObjectTokens *en = nullptr;
		if (SUCCEEDED(c->SetId(cat, FALSE)) && SUCCEEDED(c->EnumTokens(nullptr, nullptr, &en)) && en) {
			ISpObjectToken *t = nullptr;
			while (en->Next(1, &t, nullptr) == S_OK) {
				fn(t);
				t->Release();
			}
			en->Release();
		}
		c->Release();
	}
}

static void token_info(ISpObjectToken *t, LocalVoice &v)
{
	LPWSTR id = nullptr, name = nullptr;
	if (SUCCEEDED(t->GetId(&id)) && id) {
		v.id = u_(id);
		CoTaskMemFree(id);
	}
	if (SUCCEEDED(t->GetStringValue(nullptr, &name)) && name) {
		v.name = u_(name);
		CoTaskMemFree(name);
	}
	ISpDataKey *a = nullptr;
	if (SUCCEEDED(t->OpenKey(L"Attributes", &a)) && a) {
		LPWSTR lang = nullptr;
		if (SUCCEEDED(a->GetStringValue(L"Language", &lang)) && lang) {
			v.lang = lcid_lang(lang);
			CoTaskMemFree(lang);
		}
		a->Release();
	}
}

std::vector<LocalVoice> local_tts_voices()
{
	ComInit com;
	std::vector<LocalVoice> out;
	enum_voice_tokens([&](ISpObjectToken *t) {
		LocalVoice v;
		token_info(t, v);
		for (auto &o : out)
			if (o.name == v.name)
				return;
		out.push_back(v);
	});
	return out;
}

bool local_tts(const std::string &text, const std::string &voice_id, int rate, std::vector<int16_t> &out, std::string &err)
{
	ComInit com;
	out.clear();
	ISpVoice *v = nullptr;
	if (FAILED(CoCreateInstance(kCLSID_SpVoice, nullptr, CLSCTX_ALL, __uuidof(ISpVoice), (void **)&v))) {
		err = "la voz de Windows (SAPI) no está disponible";
		return false;
	}
	// voz: la pedida o la primera en español
	ISpObjectToken *chosen = nullptr;
	enum_voice_tokens([&](ISpObjectToken *t) {
		if (chosen)
			return;
		LocalVoice lv;
		token_info(t, lv);
		if ((!voice_id.empty() && lv.id == voice_id) || (voice_id.empty() && lv.lang == "es")) {
			chosen = t;
			t->AddRef();
		}
	});
	if (chosen) {
		v->SetVoice(chosen);
		chosen->Release();
	}
	v->SetRate(rate < -10 ? -10 : rate > 10 ? 10 : rate);
	ISpStream *st = nullptr;
	IStream *mem = nullptr;
	WAVEFORMATEX wf = {};
	wf.wFormatTag = WAVE_FORMAT_PCM;
	wf.nChannels = 1;
	wf.nSamplesPerSec = AIVC_VOICE_RATE;
	wf.wBitsPerSample = 16;
	wf.nBlockAlign = 2;
	wf.nAvgBytesPerSec = AIVC_VOICE_RATE * 2;
	bool ok = SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &mem)) &&
		  SUCCEEDED(CoCreateInstance(kCLSID_SpStream, nullptr, CLSCTX_ALL, __uuidof(ISpStream), (void **)&st)) &&
		  SUCCEEDED(st->SetBaseStream(mem, kSPDFID_WaveFormatEx, &wf)) && SUCCEEDED(v->SetOutput(st, TRUE));
	if (ok) {
		std::wstring wt = w_(text);
		ok = SUCCEEDED(v->Speak(wt.c_str(), SPF_DEFAULT | SPF_IS_NOT_XML, nullptr));
		v->WaitUntilDone(30000);
	}
	if (ok) {
		HGLOBAL hg = nullptr;
		STATSTG ss = {};
		if (SUCCEEDED(GetHGlobalFromStream(mem, &hg)) && SUCCEEDED(mem->Stat(&ss, STATFLAG_NONAME))) {
			size_t bytes = (size_t)ss.cbSize.QuadPart;
			const int16_t *d = (const int16_t *)GlobalLock(hg);
			if (d) {
				out.assign(d, d + bytes / 2);
				GlobalUnlock(hg);
			}
		}
	} else
		err = "la voz de Windows no pudo hablar";
	if (st)
		st->Release();
	if (mem)
		mem->Release();
	v->Release();
	return ok && !out.empty();
}

// ------------------------------- JPEG (WIC) ---------------------------------
static const GUID kCLSID_WICImagingFactory = {0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}};
static const GUID kGUID_ContainerFormatJpeg = {0x19e4a5aa, 0x5662, 0x4fc5, {0xa0, 0xc0, 0x17, 0x58, 0x02, 0x8e, 0x10, 0x57}};
static const GUID kGUID_WICPixelFormat24bppBGR = {0x6fddc324, 0x4e03, 0x4bfe, {0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0c}};

bool jpeg_encode_rgba(const uint8_t *rgba, int w, int h, int quality, std::string &out, std::string &err)
{
	ComInit com;
	IWICImagingFactory *f = nullptr;
	IStream *mem = nullptr;
	IWICBitmapEncoder *enc = nullptr;
	IWICBitmapFrameEncode *fr = nullptr;
	IPropertyBag2 *props = nullptr;
	bool ok = SUCCEEDED(CoCreateInstance(kCLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, __uuidof(IWICImagingFactory), (void **)&f)) &&
		  SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &mem)) && SUCCEEDED(f->CreateEncoder(kGUID_ContainerFormatJpeg, nullptr, &enc)) &&
		  SUCCEEDED(enc->Initialize(mem, WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&fr, &props));
	if (ok) {
		PROPBAG2 opt = {};
		opt.pstrName = (LPOLESTR)L"ImageQuality";
		VARIANT var;
		VariantInit(&var);
		var.vt = VT_R4;
		var.fltVal = quality / 100.0f;
		props->Write(1, &opt, &var);
		WICPixelFormatGUID pf = kGUID_WICPixelFormat24bppBGR;
		ok = SUCCEEDED(fr->Initialize(props)) && SUCCEEDED(fr->SetSize(w, h)) && SUCCEEDED(fr->SetPixelFormat(&pf));
		if (ok) {
			UINT stride = (UINT)(w * 3 + 3) & ~3u;
			std::vector<uint8_t> bgr((size_t)stride * h);
			for (int y = 0; y < h; y++)
				for (int x = 0; x < w; x++) {
					const uint8_t *s = rgba + ((size_t)y * w + x) * 4;
					uint8_t *d = bgr.data() + (size_t)y * stride + x * 3;
					d[0] = s[2];
					d[1] = s[1];
					d[2] = s[0];
				}
			ok = SUCCEEDED(fr->WritePixels(h, stride, (UINT)bgr.size(), bgr.data())) && SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
		}
	}
	if (ok) {
		HGLOBAL hg = nullptr;
		STATSTG ss = {};
		if (SUCCEEDED(GetHGlobalFromStream(mem, &hg)) && SUCCEEDED(mem->Stat(&ss, STATFLAG_NONAME))) {
			const char *d = (const char *)GlobalLock(hg);
			if (d) {
				out.assign(d, (size_t)ss.cbSize.QuadPart);
				GlobalUnlock(hg);
			}
		}
	}
	if (!ok)
		err = "Windows no pudo codificar la imagen";
	if (props)
		props->Release();
	if (fr)
		fr->Release();
	if (enc)
		enc->Release();
	if (mem)
		mem->Release();
	if (f)
		f->Release();
	return ok && !out.empty();
}

#else // ------------------------- Linux: sustitutos para compilar y probar ---------

std::unique_ptr<WsConn> ws_connect(const std::string &, const std::string &, const std::vector<std::pair<std::string, std::string>> &,
				   int &http_status, std::string &err)
{
	http_status = 0;
	err = "WebSocket solo disponible en Windows";
	return nullptr;
}
struct AudioOut::Impl { // reproduce «en tiempo real» (24 000 muestras por segundo) para que las pruebas vean lo mismo que en Windows
	bool open = false;
	uint64_t pushed = 0, played_base = 0;
	std::chrono::steady_clock::time_point t0;
	std::string dev;
	std::mutex mx;
	uint64_t played()
	{
		double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		uint64_t p = played_base + (uint64_t)(el * AIVC_VOICE_RATE);
		return p < pushed ? p : pushed;
	}
};
AudioOut::AudioOut() : p(new Impl) {}
AudioOut::~AudioOut() { delete p; }
bool AudioOut::open(const std::string &d, std::string &)
{
	p->open = true;
	p->dev = d;
	p->t0 = std::chrono::steady_clock::now();
	return true;
}
void AudioOut::close() { p->open = false; }
void AudioOut::push(const int16_t *, size_t n)
{
	std::lock_guard<std::mutex> lk(p->mx);
	uint64_t pl = p->played();
	if (pl >= p->pushed) { // estaba en silencio: el reloj arranca ahora
		p->played_base = p->pushed;
		p->t0 = std::chrono::steady_clock::now();
	}
	p->pushed += n;
}
void AudioOut::flush()
{
	std::lock_guard<std::mutex> lk(p->mx);
	p->pushed = p->played();
	p->played_base = p->pushed;
	p->t0 = std::chrono::steady_clock::now();
}
uint64_t AudioOut::played_samples()
{
	std::lock_guard<std::mutex> lk(p->mx);
	return p->played();
}
uint64_t AudioOut::queued_samples() { return p->pushed; }
bool AudioOut::busy() { return played_samples() < p->pushed; }
void AudioOut::set_volume(float) {}
std::string AudioOut::device() const { return p->dev; }
bool AudioOut::is_open() const { return p->open; }
std::vector<std::string> audio_out_devices() { return {}; }
aivc_voice_shm *voice_shm_open()
{
	static aivc_voice_shm *m = nullptr;
	if (!m) {
		m = (aivc_voice_shm *)calloc(1, sizeof(aivc_voice_shm));
		m->magic = AIVC_VOICE_MAGIC;
		m->version = AIVC_VOICE_VERSION;
	}
	return m;
}
std::vector<LocalVoice> local_tts_voices() { return {}; }
bool local_tts(const std::string &text, const std::string &, int, std::vector<int16_t> &out, std::string &err)
{
	// prueba: un tono breve proporcional al texto
	out.assign(text.size() * 480, 0);
	for (size_t i = 0; i < out.size(); i++)
		out[i] = (int16_t)(8000 * std::sin(i * 2 * M_PI * 220 / AIVC_VOICE_RATE));
	(void)err;
	return true;
}
bool jpeg_encode_rgba(const uint8_t *, int, int, int, std::string &out, std::string &)
{
	out = "\xFF\xD8\xFF\xD9";
	return true;
}
#endif
