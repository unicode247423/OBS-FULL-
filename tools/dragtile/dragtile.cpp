/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — Etapa 0: prototipo de ficha nativa de arrastre y de «Copiar vídeo».
// Usa el mismo objeto de datos que el Explorador de Windows (IShellFolder::GetUIObjectOf), así el destino
// recibe el archivo real (CF_HDROP y formatos del shell) como si se arrastrara desde una carpeta.
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <ole2.h>
#include <shlobj.h>
#include <shellapi.h>
#include <string>
#include <cstdio>

static std::wstring g_path, g_log, g_name;
static IDataObject *g_data = nullptr;

static void logw(const std::wstring &line)
{
	FILE *f = _wfopen(g_log.c_str(), L"ab");
	if (!f)
		return;
	int n = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1, nullptr, 0, nullptr, nullptr);
	std::string s(n > 0 ? n - 1 : 0, 0);
	WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1, &s[0], n, nullptr, nullptr);
	SYSTEMTIME t;
	GetLocalTime(&t);
	fprintf(f, "%02d:%02d:%02d %s\r\n", t.wHour, t.wMinute, t.wSecond, s.c_str());
	fclose(f);
}

static IDataObject *shell_data(const std::wstring &path)
{
	PIDLIST_ABSOLUTE pidl = nullptr;
	if (FAILED(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr)))
		return nullptr;
	IShellFolder *parent = nullptr;
	PCUITEMID_CHILD child = nullptr;
	IDataObject *d = nullptr;
	if (SUCCEEDED(SHBindToParent(pidl, IID_IShellFolder, (void **)&parent, &child))) {
		parent->GetUIObjectOf(nullptr, 1, &child, IID_IDataObject, nullptr, (void **)&d);
		parent->Release();
	}
	CoTaskMemFree(pidl);
	return d;
}

class Source : public IDropSource {
	LONG ref = 1;

public:
	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID r, void **p) override
	{
		if (r == IID_IUnknown || r == IID_IDropSource) {
			*p = this;
			AddRef();
			return S_OK;
		}
		*p = nullptr;
		return E_NOINTERFACE;
	}
	ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref); }
	ULONG STDMETHODCALLTYPE Release() override { return InterlockedDecrement(&ref); }
	HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL esc, DWORD keys) override
	{
		if (esc)
			return DRAGDROP_S_CANCEL;
		if (!(keys & MK_LBUTTON))
			return DRAGDROP_S_DROP;
		return S_OK;
	}
	HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
};
static Source g_src;

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
	switch (msg) {
	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC dc = BeginPaint(h, &ps);
		RECT r;
		GetClientRect(h, &r);
		HBRUSH bg = CreateSolidBrush(RGB(25, 29, 37));
		FillRect(dc, &r, bg);
		DeleteObject(bg);
		RECT bar = {0, 0, 6, r.bottom};
		HBRUSH acc = CreateSolidBrush(RGB(255, 122, 26));
		FillRect(dc, &bar, acc);
		DeleteObject(acc);
		SetBkMode(dc, TRANSPARENT);
		SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
		SetTextColor(dc, RGB(255, 174, 66));
		RECT t1 = {16, 10, r.right - 8, 30};
		DrawTextW(dc, L"Arrastra este vídeo a donde quieras subirlo", -1, &t1, DT_SINGLELINE | DT_END_ELLIPSIS);
		SetTextColor(dc, RGB(236, 238, 243));
		RECT t2 = {16, 34, r.right - 8, 54};
		DrawTextW(dc, g_name.c_str(), -1, &t2, DT_SINGLELINE | DT_END_ELLIPSIS);
		SetTextColor(dc, RGB(143, 151, 168));
		RECT t3 = {16, 58, r.right - 8, 78};
		DrawTextW(dc, L"Esc o clic derecho para cerrar", -1, &t3, DT_SINGLELINE);
		EndPaint(h, &ps);
		return 0;
	}
	case WM_LBUTTONDOWN: {
		DWORD eff = 0;
		logw(L"Arrastre iniciado: " + g_path);
		HRESULT hr = DoDragDrop(g_data, &g_src, DROPEFFECT_COPY | DROPEFFECT_LINK, &eff);
		wchar_t b[96];
		swprintf(b, 96, L"Arrastre terminado: hr=0x%08lX efecto=%lu (%ls)", (unsigned long)hr, eff,
			 hr == DRAGDROP_S_DROP ? L"soltado" : hr == DRAGDROP_S_CANCEL ? L"cancelado" : L"otro");
		logw(b);
		if (hr == DRAGDROP_S_DROP && eff != DROPEFFECT_NONE)
			DestroyWindow(h);
		return 0;
	}
	case WM_RBUTTONUP:
		DestroyWindow(h);
		return 0;
	case WM_KEYDOWN:
		if (wp == VK_ESCAPE)
			DestroyWindow(h);
		return 0;
	case WM_DESTROY:
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProcW(h, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int)
{
	OleInitialize(nullptr);
	wchar_t exe[MAX_PATH];
	GetModuleFileNameW(nullptr, exe, MAX_PATH);
	std::wstring dir = exe;
	dir = dir.substr(0, dir.find_last_of(L'\\'));
	g_log = dir + L"\\dragtile.log";
	int argc = 0;
	LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	bool copy = false;
	for (int i = 1; i < argc; i++) {
		std::wstring a = argv[i];
		if (a == L"--copy")
			copy = true;
		else
			g_path = a;
	}
	if (g_path.empty() || GetFileAttributesW(g_path.c_str()) == INVALID_FILE_ATTRIBUTES) {
		logw(L"ERROR: archivo no encontrado: " + g_path);
		MessageBoxW(nullptr, (L"No se encuentra el vídeo:\n" + g_path).c_str(), L"PRO para OBS Studio", MB_ICONERROR);
		return 1;
	}
	g_name = g_path.substr(g_path.find_last_of(L'\\') + 1);
	g_data = shell_data(g_path);
	if (!g_data) {
		logw(L"ERROR: no se pudo crear el objeto de datos del shell");
		return 2;
	}
	if (copy) {
		// CF_HDROP propio + «Preferred DropEffect = copiar»: los datos quedan en el portapapeles aunque este programa se cierre
		size_t chars = g_path.size() + 2; // ruta + \0 + \0 final de la lista
		HGLOBAL hd = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + chars * sizeof(wchar_t));
		DROPFILES *df = (DROPFILES *)GlobalLock(hd);
		df->pFiles = sizeof(DROPFILES);
		df->fWide = TRUE;
		memcpy((char *)df + sizeof(DROPFILES), g_path.c_str(), g_path.size() * sizeof(wchar_t));
		GlobalUnlock(hd);
		HGLOBAL he = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
		*(DWORD *)GlobalLock(he) = DROPEFFECT_COPY;
		GlobalUnlock(he);
		bool ok = false;
		for (int i = 0; i < 10 && !ok; i++) {
			if (OpenClipboard(nullptr)) {
				EmptyClipboard();
				ok = SetClipboardData(CF_HDROP, hd) != nullptr;
				SetClipboardData((UINT)RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT), he);
				CloseClipboard();
			} else {
				Sleep(50);
			}
		}
		logw(std::wstring(ok ? L"Copiado al portapapeles (CF_HDROP): " : L"ERROR al copiar: ") + g_path);
		g_data->Release();
		OleUninitialize();
		return ok ? 0 : 3;
	}
	WNDCLASSW wc = {};
	wc.lpfnWndProc = wndproc;
	wc.hInstance = inst;
	wc.lpszClassName = L"AIVCDragTile";
	wc.hCursor = LoadCursor(nullptr, IDC_HAND);
	RegisterClassW(&wc);
	POINT pt;
	GetCursorPos(&pt);
	HWND h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"AIVCDragTile", L"PRO para OBS Studio — arrastrar", WS_POPUP | WS_BORDER | WS_VISIBLE,
				 pt.x - 160, pt.y - 44, 320, 88, nullptr, nullptr, inst, nullptr);
	SetForegroundWindow(h);
	logw(L"Ficha abierta: " + g_path);
	MSG m;
	while (GetMessageW(&m, nullptr, 0, 0)) {
		TranslateMessage(&m);
		DispatchMessageW(&m);
	}
	g_data->Release();
	OleUninitialize();
	return 0;
}
