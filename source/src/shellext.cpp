// 3D Model Preview for Windows Explorer - COM shell extension.
//
//  * Preview handler (IPreviewHandler): interactive orbit/zoom/pan view in Explorer's preview pane.
//  * Thumbnail provider (IThumbnailProvider): rendered icons for .fbx / .obj / .stl files.
//
// Self-registers per-user (HKCU, no admin needed) with `regsvr32 ModelPreview.dll`.
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <windowsx.h>
#include <ole2.h>
#include <ocidl.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <thumbcache.h>
#include <propsys.h>

#include <atomic>
#include <cstdarg>
#include <cwchar>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <new>
#include <string>
#include <vector>

#include "model.h"
#include "render.h"

// ---------------------------------------------------------------------------------------------
// GUIDs
// ---------------------------------------------------------------------------------------------

// {6A221071-183C-4B98-BE7F-A9BAFC92137A}
static const GUID CLSID_ModelPreviewHandler = {0x6a221071, 0x183c, 0x4b98, {0xbe, 0x7f, 0xa9, 0xba, 0xfc, 0x92, 0x13, 0x7a}};
// {6B3343D6-7176-456B-8B7F-D61DFD79F8FA}
static const GUID CLSID_ModelThumbnailProvider = {0x6b3343d6, 0x7176, 0x456b, {0x8b, 0x7f, 0xd6, 0x1d, 0xfd, 0x79, 0xf8, 0xfa}};
static const wchar_t* kPreviewClsidStr = L"{6A221071-183C-4B98-BE7F-A9BAFC92137A}";
static const wchar_t* kThumbClsidStr = L"{6B3343D6-7176-456B-8B7F-D61DFD79F8FA}";

static const GUID kIID_IPreviewHandler = {0x8895b1c6, 0xb41f, 0x4c1c, {0xa5, 0x62, 0x0d, 0x56, 0x42, 0x50, 0x83, 0x6f}};
static const GUID kIID_IPreviewHandlerFrame = {0xfec87aaf, 0x35f9, 0x447a, {0xad, 0xb7, 0x20, 0x23, 0x44, 0x91, 0x40, 0x1a}};
static const GUID kIID_IPreviewHandlerVisuals = {0x196bf9a5, 0xb346, 0x4ef0, {0xaa, 0x1e, 0x5d, 0xcd, 0xb7, 0x67, 0x68, 0xb1}};
static const GUID kIID_IThumbnailProvider = {0xe357fccd, 0xa995, 0x4576, {0xb0, 0x1f, 0x23, 0x46, 0x30, 0x15, 0x4e, 0x96}};
static const GUID kIID_IInitializeWithStream = {0xb824b49d, 0x22ac, 0x4161, {0xac, 0x8a, 0x99, 0x16, 0xe8, 0xfa, 0x3f, 0x7f}};
static const GUID kIID_IInitializeWithFile = {0xb7d14566, 0x0509, 0x4cce, {0xa7, 0x1f, 0x0a, 0x55, 0x42, 0x33, 0xbd, 0x9b}};
static const GUID kIID_IInitializeWithItem = {0x7f73be3f, 0xfb79, 0x493c, {0xa6, 0xc7, 0x7e, 0xe1, 0x4e, 0x24, 0x58, 0x41}};
static const GUID kBHID_Stream = {0x1cebb3ab, 0x7c10, 0x499a, {0xa4, 0x17, 0x92, 0xca, 0x16, 0xc4, 0xcb, 0x83}};
static const GUID kIID_IStream = {0x0000000c, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const GUID kIID_IObjectWithSite = {0xfc4801a3, 0x2ba9, 0x11cf, {0xa2, 0x29, 0x00, 0xaa, 0x00, 0x3d, 0x73, 0x52}};
static const GUID kIID_IOleWindow = {0x00000114, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const GUID kIID_IUnknown = {0x00000000, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const GUID kIID_IClassFactory = {0x00000001, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

static const wchar_t* kShellExPreview = L"{8895b1c6-b41f-4c1c-a562-0d564250836f}";
static const wchar_t* kShellExThumb = L"{e357fccd-a995-4576-b01f-234630154e96}";
static const wchar_t* kPrevhostAppId = L"{6d2b5079-2f0b-48dd-ab7f-97cec514d30b}";
static const wchar_t* kExtensions[] = {L".fbx", L".obj", L".stl", L".gltf", L".glb", L".dae"};

static HINSTANCE g_hInst = nullptr;
static std::atomic<long> g_dllRefs{0};
static const wchar_t* kVersion = L"1.3.0";

// ---------------------------------------------------------------------------------------------
// Diagnostic log: %LOCALAPPDATA%\ModelPreview\log.txt (or ...\AppData\LocalLow\ModelPreview\log.txt
// when running at low integrity). Kernel32 only, so it is safe to call from DllMain.
// ---------------------------------------------------------------------------------------------

static void LogWrite(const std::wstring& line) {
    static const wchar_t* subs[] = {L"LOCALAPPDATA", nullptr};
    (void)subs;
    wchar_t base[MAX_PATH] = {}, prof[MAX_PATH] = {};
    std::wstring candidates[2];
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH)) candidates[0] = std::wstring(base) + L"\\ModelPreview";
    if (GetEnvironmentVariableW(L"USERPROFILE", prof, MAX_PATH)) candidates[1] = std::wstring(prof) + L"\\AppData\\LocalLow\\ModelPreview";
    // UTF-8 encode
    int n = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), (int)line.size(), nullptr, 0, nullptr, nullptr);
    std::string u((size_t)std::max(0, n), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, line.c_str(), (int)line.size(), &u[0], n, nullptr, nullptr);
    u += "\r\n";
    for (const std::wstring& dir : candidates) {
        if (dir.empty()) continue;
        CreateDirectoryW(dir.c_str(), nullptr);
        std::wstring file = dir + L"\\log.txt";
        WIN32_FILE_ATTRIBUTE_DATA fa;
        bool big = GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &fa) && (fa.nFileSizeHigh || fa.nFileSizeLow > 2u * 1024 * 1024);
        HANDLE h = CreateFileW(file.c_str(), big ? GENERIC_WRITE : FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, big ? CREATE_ALWAYS : OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        if (big) SetFilePointer(h, 0, nullptr, FILE_END);
        DWORD w = 0;
        WriteFile(h, u.data(), (DWORD)u.size(), &w, nullptr);
        CloseHandle(h);
        return;
    }
}

static void Log(const wchar_t* fmt, ...) {
    DWORD savedErr = GetLastError();
    wchar_t msg[2048];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(msg, 2047, fmt, ap);
    va_end(ap);
    msg[2047] = 0;
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t exe[MAX_PATH] = L"?";
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const wchar_t* exeName = wcsrchr(exe, L'\\');
    exeName = exeName ? exeName + 1 : exe;
    wchar_t head[256];
    _snwprintf(head, 255, L"%04u-%02u-%02u %02u:%02u:%02u.%03u [%ls pid=%lu tid=%lu] ", t.wYear, t.wMonth, t.wDay, t.wHour,
               t.wMinute, t.wSecond, t.wMilliseconds, exeName, GetCurrentProcessId(), GetCurrentThreadId());
    head[255] = 0;
    LogWrite(std::wstring(head) + msg);
    SetLastError(savedErr);
}

static std::wstring GuidStr(REFGUID g) {
    wchar_t buf[64];
    _snwprintf(buf, 63, L"{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", (unsigned long)g.Data1, g.Data2, g.Data3,
               g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
    buf[63] = 0;
    return buf;
}

static const wchar_t* IntegrityLevel() {
    HANDLE tok;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return L"?";
    BYTE buf[256];
    DWORD len = 0;
    const wchar_t* r = L"?";
    if (GetTokenInformation(tok, TokenIntegrityLevel, buf, sizeof(buf), &len)) {
        auto* til = (TOKEN_MANDATORY_LABEL*)buf;
        DWORD rid = *GetSidSubAuthority(til->Label.Sid, (DWORD)(UCHAR)(*GetSidSubAuthorityCount(til->Label.Sid) - 1));
        r = rid < 0x2000 ? L"low" : rid < 0x3000 ? L"medium" : rid < 0x4000 ? L"high" : L"system";
    }
    CloseHandle(tok);
    return r;
}

// ---------------------------------------------------------------------------------------------
// Utilities
// ---------------------------------------------------------------------------------------------

static std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)std::max(0, n), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
static std::wstring ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)std::max(0, n), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

static bool LooksLikeFullPath(const wchar_t* p) {
    if (!p || !p[0]) return false;
    if (p[1] == L':' && (p[2] == L'\\' || p[2] == L'/')) return true;
    if (p[0] == L'\\' && p[1] == L'\\') return true;
    return false;
}

// Reads the whole stream into memory. Also returns a full path if the stream exposes one.
static HRESULT ReadStream(IStream* s, std::vector<uint8_t>& out, std::wstring* pathHint) {
    out.clear();
    STATSTG st = {};
    if (SUCCEEDED(s->Stat(&st, pathHint ? STATFLAG_DEFAULT : STATFLAG_NONAME))) {
        if (st.cbSize.QuadPart > 0 && st.cbSize.QuadPart < ((ULONGLONG)3 << 30)) out.reserve((size_t)st.cbSize.QuadPart);
        if (st.pwcsName) {
            if (pathHint && LooksLikeFullPath(st.pwcsName)) *pathHint = st.pwcsName;
            CoTaskMemFree(st.pwcsName);
        }
    }
    LARGE_INTEGER zero = {};
    s->Seek(zero, STREAM_SEEK_SET, nullptr);
    std::vector<uint8_t> buf(1 << 20);
    for (;;) {
        ULONG got = 0;
        HRESULT hr = s->Read(buf.data(), (ULONG)buf.size(), &got);
        if (got > 0) out.insert(out.end(), buf.data(), buf.data() + got);
        if (FAILED(hr)) return out.empty() ? hr : S_OK;
        if (hr == S_FALSE || got == 0) break;
        if (out.size() > ((size_t)3 << 30)) return E_OUTOFMEMORY;
    }
    return out.empty() ? E_FAIL : S_OK;
}

static std::wstring FormatCount(size_t v) {
    wchar_t raw[32];
    swprintf(raw, 32, L"%llu", (unsigned long long)v);
    std::wstring s = raw, out;
    int n = 0;
    for (int i = (int)s.size() - 1; i >= 0; i--) {
        out.insert(out.begin(), s[i]);
        if (++n % 3 == 0 && i > 0) out.insert(out.begin(), L',');
    }
    return out;
}

static std::wstring FormatSize(const Model& m) {
    float dx = m.bmax.x - m.bmin.x, dy = m.bmax.y - m.bmin.y, dz = m.bmax.z - m.bmin.z;
    wchar_t buf[160];
    if (m.unitScale > 0) {
        float mx = std::max(dx, std::max(dy, dz));
        const wchar_t* unit = L"m";
        float k = 1;
        if (mx < 0.01f) { unit = L"mm"; k = 1000; }
        else if (mx < 2.0f) { unit = L"cm"; k = 100; }
        swprintf(buf, 160, L"%.3g × %.3g × %.3g %ls  (W × H × D)", dx * k, dy * k, dz * k, unit);
    } else {
        swprintf(buf, 160, L"%.4g × %.4g × %.4g units  (W × H × D)", dx, dy, dz);
    }
    return buf;
}

typedef UINT(WINAPI* GetDpiForWindowFn)(HWND);
static UINT WindowDpi(HWND hwnd) {
    static GetDpiForWindowFn fn = (GetDpiForWindowFn)(void*)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    UINT dpi = fn ? fn(hwnd) : 0;
    if (!dpi) {
        HDC dc = GetDC(hwnd);
        dpi = (UINT)GetDeviceCaps(dc, LOGPIXELSY);
        ReleaseDC(hwnd, dc);
    }
    return dpi ? dpi : 96;
}

// ---------------------------------------------------------------------------------------------
// Preview handler
// ---------------------------------------------------------------------------------------------

static const wchar_t* kWndClass = L"ModelPreviewHandlerWindow_1";

// Supports all three initialisation interfaces. With a file path or shell item we know where the
// file lives (external textures, .mtl); with a stream we still render the geometry.
class PreviewHandler : public IPreviewHandler,
                       public IInitializeWithStream,
                       public IInitializeWithFile,
                       public IInitializeWithItem,
                       public IObjectWithSite,
                       public IOleWindow,
                       public IPreviewHandlerVisuals {
public:
    PreviewHandler() { g_dllRefs++; }
    virtual ~PreviewHandler() {
        Cleanup();
        if (site_) site_->Release();
        if (frame_) frame_->Release();
        g_dllRefs--;
    }

    // IUnknown
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, kIID_IUnknown) || IsEqualIID(riid, kIID_IPreviewHandler)) *ppv = static_cast<IPreviewHandler*>(this);
        else if (IsEqualIID(riid, kIID_IInitializeWithStream)) *ppv = static_cast<IInitializeWithStream*>(this);
        else if (IsEqualIID(riid, kIID_IInitializeWithFile)) *ppv = static_cast<IInitializeWithFile*>(this);
        else if (IsEqualIID(riid, kIID_IInitializeWithItem)) *ppv = static_cast<IInitializeWithItem*>(this);
        else if (IsEqualIID(riid, kIID_IObjectWithSite)) *ppv = static_cast<IObjectWithSite*>(this);
        else if (IsEqualIID(riid, kIID_IOleWindow)) *ppv = static_cast<IOleWindow*>(this);
        else if (IsEqualIID(riid, kIID_IPreviewHandlerVisuals)) *ppv = static_cast<IPreviewHandlerVisuals*>(this);
        if (!*ppv) {
            // Standard marshalling probes (IMarshal etc.) are expected to fail; log the rest.
            Log(L"Preview: QueryInterface %ls -> E_NOINTERFACE", GuidStr(riid).c_str());
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    IFACEMETHODIMP_(ULONG) Release() override {
        long r = --refs_;
        if (r == 0) delete this;
        return (ULONG)r;
    }

    // IInitializeWithStream
    IFACEMETHODIMP Initialize(IStream* stream, DWORD) override {
        Log(L"Preview: IInitializeWithStream::Initialize");
        if (!stream) return E_INVALIDARG;
        if (stream_ || !path_.empty()) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        stream_ = stream;
        stream_->AddRef();
        return S_OK;
    }
    // IInitializeWithItem
    IFACEMETHODIMP Initialize(IShellItem* item, DWORD) override {
        Log(L"Preview: IInitializeWithItem::Initialize");
        if (!item) return E_INVALIDARG;
        if (stream_ || !path_.empty()) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        PWSTR p = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) {
            path_ = p;
            CoTaskMemFree(p);
            return S_OK;
        }
        // Not a plain file (e.g. inside a .zip): read it through a stream.
        if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &p)) && p) {
            fileName_ = p;
            CoTaskMemFree(p);
        }
        return item->BindToHandler(nullptr, kBHID_Stream, kIID_IStream, (void**)&stream_);
    }
    // IInitializeWithFile
    IFACEMETHODIMP Initialize(LPCWSTR path, DWORD) override {
        Log(L"Preview: IInitializeWithFile::Initialize(%ls)", path ? path : L"(null)");
        if (!path) return E_INVALIDARG;
        if (stream_ || !path_.empty()) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        path_ = path;
        return S_OK;
    }

    // IObjectWithSite
    IFACEMETHODIMP SetSite(IUnknown* site) override {
        if (site_) { site_->Release(); site_ = nullptr; }
        if (frame_) { frame_->Release(); frame_ = nullptr; }
        site_ = site;
        if (site_) {
            site_->AddRef();
            site_->QueryInterface(kIID_IPreviewHandlerFrame, (void**)&frame_);
        }
        return S_OK;
    }
    IFACEMETHODIMP GetSite(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        return site_ ? site_->QueryInterface(riid, ppv) : E_FAIL;
    }

    // IOleWindow
    IFACEMETHODIMP GetWindow(HWND* phwnd) override {
        if (!phwnd) return E_INVALIDARG;
        *phwnd = parent_;
        return S_OK;
    }
    IFACEMETHODIMP ContextSensitiveHelp(BOOL) override { return E_NOTIMPL; }

    // IPreviewHandlerVisuals
    IFACEMETHODIMP SetBackgroundColor(COLORREF c) override {
        int lum = (GetRValue(c) * 30 + GetGValue(c) * 59 + GetBValue(c) * 11) / 100;
        bool dark = lum < 128;
        if (dark != dark_) { dark_ = dark; Invalidate(false); }
        return S_OK;
    }
    IFACEMETHODIMP SetFont(const LOGFONTW*) override { return S_OK; }
    IFACEMETHODIMP SetTextColor(COLORREF) override { return S_OK; }

    // IPreviewHandler
    IFACEMETHODIMP SetWindow(HWND hwnd, const RECT* prc) override {
        Log(L"Preview: SetWindow(hwnd=%p, rect=%ld,%ld,%ld,%ld)", (void*)hwnd, prc ? prc->left : 0, prc ? prc->top : 0,
            prc ? prc->right : 0, prc ? prc->bottom : 0);
        if (!hwnd || !prc) return E_INVALIDARG;
        parent_ = hwnd;
        rc_ = *prc;
        if (hwnd_) {
            ::SetParent(hwnd_, parent_);
            ::SetWindowPos(hwnd_, nullptr, rc_.left, rc_.top, rc_.right - rc_.left, rc_.bottom - rc_.top,
                           SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return S_OK;
    }
    IFACEMETHODIMP SetRect(const RECT* prc) override {
        if (!prc) return E_INVALIDARG;
        rc_ = *prc;
        if (hwnd_)
            ::SetWindowPos(hwnd_, nullptr, rc_.left, rc_.top, rc_.right - rc_.left, rc_.bottom - rc_.top,
                           SWP_NOZORDER | SWP_NOACTIVATE);
        return S_OK;
    }
    IFACEMETHODIMP DoPreview() override {
        Log(L"Preview: DoPreview (path=%ls, stream=%p, parent=%p)", path_.c_str(), (void*)stream_, (void*)parent_);
        if (hwnd_) return S_OK;
        if (!parent_) return E_FAIL;
        DWORD t0 = GetTickCount();
        try {
            Load();
        } catch (...) {
            model_.reset();
            error_ = L"Unexpected error while loading the model.";
        }
        if (model_)
            Log(L"Preview: loaded %ls, %zu triangles, %zu/%zu textures, in %lu ms", ToWide(model_->format).c_str(),
                model_->triCount(), model_->numTexturesFound, model_->numTextures, GetTickCount() - t0);
        else
            Log(L"Preview: load failed: %ls", error_.c_str());
        if (!CreateWnd()) {
            DWORD e = GetLastError();
            Log(L"Preview: CreateWindowEx FAILED, error %lu", e);
            return HRESULT_FROM_WIN32(e ? e : ERROR_GEN_FAILURE);
        }
        Log(L"Preview: window %p created OK", (void*)hwnd_);
        return S_OK;
    }
    IFACEMETHODIMP Unload() override {
        Log(L"Preview: Unload");
        Cleanup();
        return S_OK;
    }
    IFACEMETHODIMP SetFocus() override {
        if (hwnd_) ::SetFocus(hwnd_);
        return S_OK;
    }
    IFACEMETHODIMP QueryFocus(HWND* phwnd) override {
        if (!phwnd) return E_INVALIDARG;
        *phwnd = ::GetFocus();
        return *phwnd ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }
    IFACEMETHODIMP TranslateAccelerator(MSG* pmsg) override {
        if (frame_) return frame_->TranslateAccelerator(pmsg);
        return S_FALSE;
    }

private:
    std::atomic<long> refs_{1};
    IStream* stream_ = nullptr;
    std::wstring path_;
    IUnknown* site_ = nullptr;
    IPreviewHandlerFrame* frame_ = nullptr;
    HWND parent_ = nullptr, hwnd_ = nullptr;
    RECT rc_ = {};

    std::unique_ptr<Model> model_;
    std::wstring error_, fileName_;
    Camera cam_, home_;
    bool homeValid_ = false;
    Renderer renderer_;
    std::vector<uint32_t> pixels_;

    // UI state
    bool dark_ = true, wire_ = false, grid_ = true, tex_ = true, info_ = true;
    int drag_ = 0;  // 0 none, 1 orbit, 2 pan
    POINT last_ = {};
    bool interactive_ = false;
    float dragScale_ = 1.0f;
    int lastAspectW_ = 0, lastAspectH_ = 0;

    // Back buffer
    HDC memDC_ = nullptr;
    HBITMAP dib_ = nullptr, oldBmp_ = nullptr;
    void* dibBits_ = nullptr;
    int dibW_ = 0, dibH_ = 0;
    HFONT font_ = nullptr, fontBold_ = nullptr;
    UINT fontDpi_ = 0;

    static const UINT_PTR kRefineTimer = 1;

    void Cleanup() {
        if (hwnd_) {
            SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
        FreeBackBuffer();
        if (font_) { DeleteObject(font_); font_ = nullptr; }
        if (fontBold_) { DeleteObject(fontBold_); fontBold_ = nullptr; }
        if (stream_) { stream_->Release(); stream_ = nullptr; }
        path_.clear();
        model_.reset();
        pixels_.clear();
        pixels_.shrink_to_fit();
        homeValid_ = false;
    }

    void Load() {
        std::vector<uint8_t> data;
        std::wstring hint;
        if (!path_.empty()) {
            hint = path_;
            if (!ReadWholeFile(ToUtf8(path_), data)) { error_ = L"Could not read the file."; return; }
        } else if (stream_) {
            HRESULT hr = ReadStream(stream_, data, &hint);
            if (FAILED(hr)) { error_ = L"Could not read the file."; return; }
        } else {
            error_ = L"Nothing to preview.";
            return;
        }
        if (!hint.empty()) {
            const wchar_t* b = PathFindFileNameW(hint.c_str());
            if (b && *b) fileName_ = b;
        }
        LoadOptions opt;
        opt.path = ToUtf8(hint);
        opt.maxTextureSize = 2048;
        std::unique_ptr<Model> m(new Model());
        std::string err;
        if (LoadModel(data.data(), data.size(), opt, *m, err)) {
            model_ = std::move(m);
            error_.clear();
        } else {
            error_ = ToWide(err);
        }
    }

    static void RegisterWndClass() {
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        if (GetClassInfoExW(g_hInst, kWndClass, &wc)) return;
        wc.style = CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = &PreviewHandler::WndProc;
        wc.hInstance = g_hInst;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.lpszClassName = kWndClass;
        RegisterClassExW(&wc);
    }

    bool CreateWnd() {
        RegisterWndClass();
        hwnd_ = CreateWindowExW(0, kWndClass, L"3D Model Preview", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                                rc_.left, rc_.top, rc_.right - rc_.left, rc_.bottom - rc_.top, parent_, nullptr, g_hInst, this);
        return hwnd_ != nullptr;
    }

    void Invalidate(bool interactive) {
        interactive_ = interactive;
        if (hwnd_) {
            InvalidateRect(hwnd_, nullptr, FALSE);
            if (interactive) {
                UpdateWindow(hwnd_);
                SetTimer(hwnd_, kRefineTimer, 150, nullptr);
            }
        }
    }

    void FreeBackBuffer() {
        if (memDC_) {
            if (oldBmp_) SelectObject(memDC_, oldBmp_);
            DeleteDC(memDC_);
            memDC_ = nullptr;
        }
        if (dib_) { DeleteObject(dib_); dib_ = nullptr; }
        oldBmp_ = nullptr;
        dibBits_ = nullptr;
        dibW_ = dibH_ = 0;
    }

    bool EnsureBackBuffer(HDC ref, int w, int h) {
        if (dib_ && dibW_ == w && dibH_ == h) return true;
        FreeBackBuffer();
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        memDC_ = CreateCompatibleDC(ref);
        dib_ = CreateDIBSection(ref, &bi, DIB_RGB_COLORS, &dibBits_, nullptr, 0);
        if (!memDC_ || !dib_ || !dibBits_) { FreeBackBuffer(); return false; }
        oldBmp_ = (HBITMAP)SelectObject(memDC_, dib_);
        dibW_ = w; dibH_ = h;
        return true;
    }

    void EnsureFonts() {
        UINT dpi = WindowDpi(hwnd_);
        if (font_ && dpi == fontDpi_) return;
        if (font_) DeleteObject(font_);
        if (fontBold_) DeleteObject(fontBold_);
        int h = -MulDiv(9, (int)dpi, 72);
        font_ = CreateFontW(h, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                            CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        fontBold_ = CreateFontW(h, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        fontDpi_ = dpi;
    }

    void DrawLine(HDC dc, int x, int y, const std::wstring& s, bool bold, int* lineH) {
        SelectObject(dc, bold ? fontBold_ : font_);
        SIZE sz = {};
        GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &sz);
        // soft shadow for readability over the model
        ::SetTextColor(dc, dark_ ? RGB(0, 0, 0) : RGB(255, 255, 255));
        TextOutW(dc, x + 1, y + 1, s.c_str(), (int)s.size());
        ::SetTextColor(dc, dark_ ? (bold ? RGB(240, 242, 245) : RGB(200, 204, 210)) : (bold ? RGB(20, 22, 26) : RGB(70, 74, 80)));
        TextOutW(dc, x, y, s.c_str(), (int)s.size());
        if (lineH) *lineH = sz.cy;
    }

    void DrawOverlay(HDC dc, int w, int h) {
        EnsureFonts();
        SetBkMode(dc, TRANSPARENT);
        int pad = MulDiv(8, (int)fontDpi_, 96);
        int x = pad, y = pad, lh = 0;
        if (!model_) {
            std::wstring title = fileName_.empty() ? L"3D model preview" : fileName_;
            DrawLine(dc, x, y, title, true, &lh);
            y += lh + 2;
            DrawLine(dc, x, y, error_.empty() ? L"Unable to preview this file." : error_, false, &lh);
            return;
        }
        if (!info_) return;
        const Model& m = *model_;
        std::wstring l1 = ToWide(m.format);
        if (!m.creator.empty()) l1 += L"  ·  " + ToWide(m.creator);
        DrawLine(dc, x, y, l1, true, &lh); y += lh + 1;
        std::wstring l2 = FormatCount(m.triCount()) + L" triangles  ·  " + FormatCount(m.numSourceVerts) + L" vertices";
        DrawLine(dc, x, y, l2, false, &lh); y += lh + 1;
        std::wstring l3 = FormatCount(m.numMeshes) + (m.numMeshes == 1 ? L" mesh" : L" meshes");
        if (m.numMaterials) l3 += L"  ·  " + FormatCount(m.numMaterials) + (m.numMaterials == 1 ? L" material" : L" materials");
        if (m.numTextures) {
            l3 += L"  ·  textures " + FormatCount(m.numTexturesFound) + L"/" + FormatCount(m.numTextures);
        }
        DrawLine(dc, x, y, l3, false, &lh); y += lh + 1;
        DrawLine(dc, x, y, FormatSize(m), false, &lh); y += lh + 1;
        if (m.numBones || m.numAnims) {
            std::wstring l5;
            if (m.numBones) l5 += FormatCount(m.numBones) + L" bones";
            if (m.numAnims) l5 += (l5.empty() ? L"" : L"  ·  ") + FormatCount(m.numAnims) + (m.numAnims == 1 ? L" animation" : L" animations");
            DrawLine(dc, x, y, l5, false, &lh); y += lh + 1;
        }
        if (m.numHiddenCollision || m.numHiddenLods) {
            std::wstring l6 = L"Hidden: ";
            if (m.numHiddenCollision) l6 += FormatCount(m.numHiddenCollision) + L" collision";
            if (m.numHiddenLods) l6 += (m.numHiddenCollision ? L", " : L"") + FormatCount(m.numHiddenLods) + L" LOD meshes";
            DrawLine(dc, x, y, l6, false, &lh); y += lh + 1;
        }
        std::wstring hint = L"Drag: rotate  ·  Right-drag: pan  ·  Wheel: zoom  ·  Double-click: reset  ·  W G T I keys";
        SelectObject(dc, font_);
        SIZE sz = {};
        GetTextExtentPoint32W(dc, hint.c_str(), (int)hint.size(), &sz);
        if (sz.cx > w - 2 * pad) hint = L"Drag · Right-drag · Wheel · Dbl-click";
        DrawLine(dc, x, h - pad - sz.cy, hint, false, nullptr);
    }

    void Paint(HDC target) {
        RECT cr;
        GetClientRect(hwnd_, &cr);
        int w = cr.right - cr.left, h = cr.bottom - cr.top;
        if (w <= 0 || h <= 0) return;
        if (!EnsureBackBuffer(target, w, h)) {
            FillRect(target, &cr, (HBRUSH)GetStockObject(dark_ ? BLACK_BRUSH : WHITE_BRUSH));
            return;
        }
        if (model_) {
            if (!homeValid_ || (lastAspectW_ != w || lastAspectH_ != h)) {
                // (Re)frame when the pane is resized and the user hasn't moved the camera.
                bool userMoved = homeValid_ && memcmp(&cam_, &home_, sizeof(Camera)) != 0;
                Camera c;
                FitCamera(*model_, c, (float)w / (float)h, 0.78f);
                home_ = c;
                if (!homeValid_ || !userMoved) cam_ = c;
                homeValid_ = true;
                lastAspectW_ = w; lastAspectH_ = h;
            }
            float scale = interactive_ ? dragScale_ : 1.0f;
            int rw = std::max(1, (int)(w * scale)), rh = std::max(1, (int)(h * scale));
            RenderSettings s;
            s.width = rw; s.height = rh;
            s.ssaa = interactive_ ? 1 : ((size_t)w * h <= 1500000 ? 2 : 1);
            s.wireframe = wire_;
            s.grid = grid_;
            s.textures = tex_;
            s.darkTheme = dark_;
            pixels_.resize((size_t)rw * rh);
            auto t0 = std::chrono::steady_clock::now();
            try {
                renderer_.Render(*model_, cam_, s, pixels_.data());
            } catch (...) {
                std::fill(pixels_.begin(), pixels_.end(), 0xFF202020u);
            }
            double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (interactive_) {
                // Adapt drag-time resolution to keep rotation responsive.
                if (ms > 45 && dragScale_ > 0.3f) dragScale_ = std::max(0.3f, dragScale_ * 0.8f);
                else if (ms < 15 && dragScale_ < 1.0f) dragScale_ = std::min(1.0f, dragScale_ * 1.15f);
            }
            if (rw == w && rh == h) {
                memcpy(dibBits_, pixels_.data(), (size_t)w * h * 4);
            } else {
                BITMAPINFO bi = {};
                bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bi.bmiHeader.biWidth = rw;
                bi.bmiHeader.biHeight = -rh;
                bi.bmiHeader.biPlanes = 1;
                bi.bmiHeader.biBitCount = 32;
                bi.bmiHeader.biCompression = BI_RGB;
                SetStretchBltMode(memDC_, HALFTONE);
                SetBrushOrgEx(memDC_, 0, 0, nullptr);
                StretchDIBits(memDC_, 0, 0, w, h, 0, 0, rw, rh, pixels_.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
            }
        } else {
            // Background only (error / empty)
            uint32_t* px = (uint32_t*)dibBits_;
            for (int y = 0; y < h; y++) {
                float t = (float)y / std::max(1, h - 1);
                int r = dark_ ? (int)(60 - 32 * t) : (int)(246 - 33 * t);
                int g = dark_ ? (int)(63 - 33 * t) : (int)(247 - 30 * t);
                int b = dark_ ? (int)(69 - 36 * t) : (int)(249 - 27 * t);
                uint32_t c = (uint32_t)b | ((uint32_t)g << 8) | ((uint32_t)r << 16) | 0xFF000000u;
                for (int x = 0; x < w; x++) px[(size_t)y * w + x] = c;
            }
        }
        GdiFlush();
        DrawOverlay(memDC_, w, h);
        BitBlt(target, 0, 0, w, h, memDC_, 0, 0, SRCCOPY);
    }

    void Orbit(int dx, int dy) {
        cam_.yaw -= dx * 0.008f;
        cam_.pitch += dy * 0.008f;
        cam_.pitch = std::max(-1.55f, std::min(1.55f, cam_.pitch));
    }
    void Pan(int dx, int dy) {
        RECT cr;
        GetClientRect(hwnd_, &cr);
        int mn = std::max(1L, std::min(cr.right, cr.bottom));
        float k = cam_.dist * 2.0f * std::tan(cam_.fov * 0.5f) / (float)mn;
        float cp = std::cos(cam_.pitch), sp = std::sin(cam_.pitch);
        Vec3 back{cp * std::sin(cam_.yaw), sp, cp * std::cos(cam_.yaw)};
        Vec3 f{-back.x, -back.y, -back.z};
        Vec3 r{-f.z, 0, f.x};  // cross(f, up)
        float rl = std::sqrt(r.x * r.x + r.z * r.z);
        if (rl > 1e-6f) { r.x /= rl; r.z /= rl; }
        Vec3 u{r.y * f.z - r.z * f.y, r.z * f.x - r.x * f.z, r.x * f.y - r.y * f.x};
        cam_.target.x += (-r.x * dx + u.x * dy) * k;
        cam_.target.y += (-r.y * dx + u.y * dy) * k;
        cam_.target.z += (-r.z * dx + u.z * dy) * k;
    }
    void Zoom(float steps) {
        cam_.dist *= std::pow(0.87f, steps);
        cam_.dist = std::max(cam_.radius * 0.02f, std::min(cam_.radius * 200.0f, cam_.dist));
    }

    LRESULT OnMessage(UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
            case WM_ERASEBKGND: return 1;
            case WM_PAINT: {
                PAINTSTRUCT ps;
                HDC dc = BeginPaint(hwnd_, &ps);
                Paint(dc);
                EndPaint(hwnd_, &ps);
                return 0;
            }
            case WM_PRINTCLIENT: Paint((HDC)wp); return 0;
            case WM_SIZE: InvalidateRect(hwnd_, nullptr, FALSE); return 0;
            case WM_LBUTTONDOWN:
            case WM_RBUTTONDOWN:
            case WM_MBUTTONDOWN: {
                ::SetFocus(hwnd_);
                if (!model_) return 0;
                SetCapture(hwnd_);
                bool pan = msg != WM_LBUTTONDOWN || (wp & (MK_SHIFT | MK_CONTROL));
                drag_ = pan ? 2 : 1;
                last_ = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                return 0;
            }
            case WM_MOUSEMOVE: {
                if (!drag_ || !model_) return 0;
                POINT p = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                int dx = p.x - last_.x, dy = p.y - last_.y;
                last_ = p;
                if (!dx && !dy) return 0;
                if (drag_ == 1) Orbit(dx, dy); else Pan(dx, dy);
                Invalidate(true);
                return 0;
            }
            case WM_LBUTTONUP:
            case WM_RBUTTONUP:
            case WM_MBUTTONUP:
                if (drag_) { drag_ = 0; ReleaseCapture(); Invalidate(true); }
                return 0;
            case WM_CAPTURECHANGED: drag_ = 0; return 0;
            case WM_MOUSEWHEEL:
                if (model_) { Zoom(GET_WHEEL_DELTA_WPARAM(wp) / 120.0f); Invalidate(true); }
                return 0;
            case WM_LBUTTONDBLCLK:
                if (model_) { cam_ = home_; Invalidate(false); }
                return 0;
            case WM_KEYDOWN:
                if (!model_) break;
                switch (wp) {
                    case 'W': wire_ = !wire_; Invalidate(false); return 0;
                    case 'G': grid_ = !grid_; Invalidate(false); return 0;
                    case 'T': tex_ = !tex_; Invalidate(false); return 0;
                    case 'I': info_ = !info_; Invalidate(false); return 0;
                    case 'R': case 'F': case VK_HOME: cam_ = home_; Invalidate(false); return 0;
                    case VK_LEFT: Orbit(-20, 0); Invalidate(true); return 0;
                    case VK_RIGHT: Orbit(20, 0); Invalidate(true); return 0;
                    case VK_UP: Orbit(0, -20); Invalidate(true); return 0;
                    case VK_DOWN: Orbit(0, 20); Invalidate(true); return 0;
                    case VK_ADD: case VK_OEM_PLUS: Zoom(1); Invalidate(true); return 0;
                    case VK_SUBTRACT: case VK_OEM_MINUS: Zoom(-1); Invalidate(true); return 0;
                }
                break;
            case WM_GETDLGCODE: return DLGC_WANTARROWS | DLGC_WANTCHARS;
            case WM_TIMER:
                if (wp == kRefineTimer) {
                    if (drag_) return 0;  // still dragging; keep fast mode
                    KillTimer(hwnd_, kRefineTimer);
                    Invalidate(false);
                    return 0;
                }
                break;
            case WM_DESTROY:
                KillTimer(hwnd_, kRefineTimer);
                break;
        }
        return DefWindowProcW(hwnd_, msg, wp, lp);
    }

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) {
            auto* cs = (CREATESTRUCTW*)lp;
            auto* self = (PreviewHandler*)cs->lpCreateParams;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)self);
            self->hwnd_ = hwnd;
        }
        auto* self = (PreviewHandler*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (self && self->hwnd_ == hwnd) {
            try {
                return self->OnMessage(msg, wp, lp);
            } catch (...) {
                return DefWindowProcW(hwnd, msg, wp, lp);
            }
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
};

// ---------------------------------------------------------------------------------------------
// Thumbnail provider
// ---------------------------------------------------------------------------------------------

class ThumbnailProvider : public IThumbnailProvider, public IInitializeWithStream {
public:
    ThumbnailProvider() { g_dllRefs++; }
    virtual ~ThumbnailProvider() {
        if (stream_) stream_->Release();
        g_dllRefs--;
    }
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, kIID_IUnknown) || IsEqualIID(riid, kIID_IThumbnailProvider)) *ppv = static_cast<IThumbnailProvider*>(this);
        else if (IsEqualIID(riid, kIID_IInitializeWithStream)) *ppv = static_cast<IInitializeWithStream*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    IFACEMETHODIMP_(ULONG) Release() override {
        long r = --refs_;
        if (r == 0) delete this;
        return (ULONG)r;
    }
    IFACEMETHODIMP Initialize(IStream* stream, DWORD) override {
        if (!stream) return E_INVALIDARG;
        if (stream_) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        stream_ = stream;
        stream_->AddRef();
        return S_OK;
    }
    IFACEMETHODIMP GetThumbnail(UINT cx, HBITMAP* phbmp, WTS_ALPHATYPE* pdwAlpha) override {
        Log(L"Thumbnail: GetThumbnail(%u)", cx);
        if (!phbmp || !pdwAlpha) return E_INVALIDARG;
        *phbmp = nullptr;
        *pdwAlpha = WTSAT_ARGB;
        if (!stream_) return E_UNEXPECTED;
        try {
            std::vector<uint8_t> data;
            std::wstring hint;
            HRESULT hr = ReadStream(stream_, data, &hint);
            if (FAILED(hr)) return hr;
            LoadOptions opt;
            opt.path = ToUtf8(hint);
            opt.maxTextureSize = cx <= 256 ? 512 : 1024;
            Model m;
            std::string err;
            if (!LoadModel(data.data(), data.size(), opt, m, err)) {
                Log(L"Thumbnail: load failed: %ls", ToWide(err).c_str());
                return E_FAIL;
            }
            data.clear();
            data.shrink_to_fit();
            int size = (int)std::max(16u, std::min(cx, 2048u));
            Camera cam;
            FitCamera(m, cam, 1.0f, 0.92f);
            RenderSettings s;
            s.width = s.height = size;
            s.ssaa = size <= 160 ? 3 : (size <= 1024 ? 2 : 1);
            s.transparent = true;
            s.grid = false;
            std::vector<uint32_t> px((size_t)size * size);
            Renderer r;
            r.Render(m, cam, s, px.data());

            BITMAPINFO bi = {};
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = size;
            bi.bmiHeader.biHeight = -size;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            void* bits = nullptr;
            HBITMAP bmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (!bmp || !bits) return E_OUTOFMEMORY;
            memcpy(bits, px.data(), px.size() * 4);
            *phbmp = bmp;
            *pdwAlpha = WTSAT_ARGB;
            Log(L"Thumbnail: OK (%zu triangles)", m.triCount());
            return S_OK;
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        } catch (...) {
            return E_FAIL;
        }
    }

private:
    std::atomic<long> refs_{1};
    IStream* stream_ = nullptr;
};

// ---------------------------------------------------------------------------------------------
// Class factory & DLL exports
// ---------------------------------------------------------------------------------------------

template <class T>
class ClassFactory : public IClassFactory {
public:
    ClassFactory() { g_dllRefs++; }
    virtual ~ClassFactory() { g_dllRefs--; }
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, kIID_IUnknown) || IsEqualIID(riid, kIID_IClassFactory)) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    IFACEMETHODIMP_(ULONG) Release() override {
        long r = --refs_;
        if (r == 0) delete this;
        return (ULONG)r;
    }
    IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        T* obj = new (std::nothrow) T();
        if (!obj) return E_OUTOFMEMORY;
        HRESULT hr = obj->QueryInterface(riid, ppv);
        obj->Release();
        return hr;
    }
    IFACEMETHODIMP LockServer(BOOL lock) override {
        if (lock) g_dllRefs++; else g_dllRefs--;
        return S_OK;
    }

private:
    std::atomic<long> refs_{1};
};

extern "C" BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hInst = hinst;
        DisableThreadLibraryCalls(hinst);
        wchar_t me[MAX_PATH] = L"";
        GetModuleFileNameW(hinst, me, MAX_PATH);
        Log(L"DLL loaded: v%ls %ls", kVersion, me);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    IClassFactory* cf = nullptr;
    if (IsEqualCLSID(rclsid, CLSID_ModelPreviewHandler)) cf = new (std::nothrow) ClassFactory<PreviewHandler>();
    else if (IsEqualCLSID(rclsid, CLSID_ModelThumbnailProvider)) cf = new (std::nothrow) ClassFactory<ThumbnailProvider>();
    else {
        Log(L"DllGetClassObject(unknown %ls)", GuidStr(rclsid).c_str());
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    if (!cf) return E_OUTOFMEMORY;
    HRESULT hr = cf->QueryInterface(riid, ppv);
    cf->Release();
    Log(L"DllGetClassObject(%ls) -> 0x%08lX [integrity: %ls]",
        IsEqualCLSID(rclsid, CLSID_ModelPreviewHandler) ? L"preview handler" : L"thumbnail provider", (unsigned long)hr,
        IntegrityLevel());
    return hr;
}

STDAPI DllCanUnloadNow() {
    if (g_dllRefs.load() != 0) return S_FALSE;
    // Our window class points into this module; drop it before COM unloads us.
    UnregisterClassW(kWndClass, g_hInst);
    return S_OK;
}

// ---------------------------------------------------------------------------------------------
// Registration
//
// Always registers for the current user (HKCU\Software\Classes). When run elevated it also
// registers machine-wide (HKLM\Software\Classes), the classic route used by Office/Adobe handlers.
// Handlers are mapped on the extension key, SystemFileAssociations\<ext> and on every ProgID that
// currently owns the extension (Explorer ignores <ext>\ShellEx when a ProgID exists).
// ---------------------------------------------------------------------------------------------

static const wchar_t* kAppKey = L"Software\\ModelPreview";
static const wchar_t* kBackupKey = L"Software\\ModelPreview\\Backup";
static const wchar_t* kTargetsKey = L"Software\\ModelPreview\\Targets";

static bool SetStr(HKEY root, const std::wstring& key, const wchar_t* name, const std::wstring& value) {
    HKEY k;
    LONG r = RegCreateKeyExW(root, key.c_str(), 0, nullptr, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &k, nullptr);
    if (r != ERROR_SUCCESS) {
        Log(L"  registry write FAILED (%ld): %ls\\%ls", r, root == HKEY_LOCAL_MACHINE ? L"HKLM" : L"HKCU", key.c_str());
        return false;
    }
    r = RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)value.c_str(), (DWORD)((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}
static bool SetDword(HKEY root, const std::wstring& key, const wchar_t* name, DWORD v) {
    HKEY k;
    if (RegCreateKeyExW(root, key.c_str(), 0, nullptr, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return false;
    LONG r = RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE*)&v, sizeof(v));
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}
static bool GetStr(HKEY root, const std::wstring& key, const wchar_t* name, std::wstring& out) {
    out.clear();
    HKEY k;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) return false;
    wchar_t buf[1024];
    DWORD type = 0, size = sizeof(buf) - sizeof(wchar_t);
    LONG r = RegQueryValueExW(k, name, nullptr, &type, (BYTE*)buf, &size);
    RegCloseKey(k);
    if (r != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return false;
    buf[size / sizeof(wchar_t)] = 0;
    out = buf;
    return true;
}
static void DeleteTree(HKEY root, const std::wstring& key) {
    RegDeleteTreeW(root, key.c_str());
    RegDeleteKeyExW(root, key.c_str(), KEY_WOW64_64KEY, 0);
}
static void DeleteValue(HKEY root, const std::wstring& key, const wchar_t* name) {
    HKEY k;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &k) == ERROR_SUCCESS) {
        RegDeleteValueW(k, name);
        RegCloseKey(k);
    }
}
// Deletes a key only if it has no values (including a default value) and no subkeys.
static void DeleteIfEmpty(HKEY root, const std::wstring& key) {
    HKEY k;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) return;
    DWORD subkeys = 1, values = 1;
    LONG r = RegQueryInfoKeyW(k, nullptr, nullptr, nullptr, &subkeys, nullptr, nullptr, &values, nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(k);
    if (r == ERROR_SUCCESS && subkeys == 0 && values == 0) RegDeleteKeyExW(root, key.c_str(), KEY_WOW64_64KEY, 0);
}

static void SetHandler(HKEY root, const std::wstring& sub, const wchar_t* iid, const wchar_t* clsid) {
    std::wstring key = L"Software\\Classes\\" + sub + L"\\ShellEx\\" + iid;
    std::wstring prev;
    if (GetStr(root, key, nullptr, prev) && _wcsicmp(prev.c_str(), clsid) != 0) {
        std::wstring dummy;
        if (!GetStr(root, kBackupKey, key.c_str(), dummy)) SetStr(root, kBackupKey, key.c_str(), prev);
        Log(L"  replacing existing handler %ls on %ls (backed up)", prev.c_str(), sub.c_str());
    }
    SetStr(root, key, nullptr, clsid);
}
static void RemoveHandler(HKEY root, const std::wstring& sub, const wchar_t* iid, const wchar_t* clsid) {
    std::wstring key = L"Software\\Classes\\" + sub + L"\\ShellEx\\" + iid;
    std::wstring cur;
    if (!GetStr(root, key, nullptr, cur) || _wcsicmp(cur.c_str(), clsid) != 0) return;
    std::wstring prev, prevPath;
    bool prevExists = GetStr(root, kBackupKey, key.c_str(), prev) &&
                      (GetStr(HKEY_CLASSES_ROOT, L"CLSID\\" + prev + L"\\InprocServer32", nullptr, prevPath) ||
                       GetStr(HKEY_CLASSES_ROOT, L"CLSID\\" + prev + L"\\LocalServer32", nullptr, prevPath));
    if (prevExists) {
        SetStr(root, key, nullptr, prev);
    } else {
        DeleteValue(root, key, nullptr);
        DeleteIfEmpty(root, key);
        // Clean up parent keys we may have created, but only if nothing else lives there.
        DeleteIfEmpty(root, L"Software\\Classes\\" + sub + L"\\ShellEx");
        DeleteIfEmpty(root, L"Software\\Classes\\" + sub);
    }
}

// All registry "classes" under which Explorer may look up handlers for an extension.
static std::vector<std::wstring> HandlerTargets(const wchar_t* ext) {
    std::vector<std::wstring> t;
    t.push_back(ext);
    t.push_back(std::wstring(L"SystemFileAssociations\\") + ext);
    auto add = [&](const std::wstring& progid) {
        if (progid.empty() || progid.size() > 200) return;
        for (auto& s : t) if (_wcsicmp(s.c_str(), progid.c_str()) == 0) return;
        t.push_back(progid);
    };
    std::wstring progid;
    std::wstring cls = std::wstring(L"Software\\Classes\\") + ext;
    if (GetStr(HKEY_CURRENT_USER, cls, nullptr, progid)) add(progid);
    if (GetStr(HKEY_LOCAL_MACHINE, cls, nullptr, progid)) add(progid);
    if (GetStr(HKEY_CLASSES_ROOT, ext, nullptr, progid)) add(progid);
    std::wstring fe = std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\") + ext;
    if (GetStr(HKEY_CURRENT_USER, fe + L"\\UserChoice", L"ProgId", progid)) add(progid);
    if (GetStr(HKEY_CURRENT_USER, fe + L"\\UserChoiceLatest", L"ProgId", progid)) add(progid);
    if (GetStr(HKEY_CURRENT_USER, fe + L"\\UserChoiceLatest\\ProgId", L"ProgId", progid)) add(progid);
    return t;
}

static bool RegisterRoot(HKEY root, const std::wstring& dllPath) {
    const wchar_t* rn = root == HKEY_LOCAL_MACHINE ? L"HKLM" : L"HKCU";
    Log(L"Registering in %ls for %ls", rn, dllPath.c_str());
    std::wstring clsP = std::wstring(L"Software\\Classes\\CLSID\\") + kPreviewClsidStr;
    std::wstring clsT = std::wstring(L"Software\\Classes\\CLSID\\") + kThumbClsidStr;
    bool ok = true;
    ok &= SetStr(root, clsP, nullptr, L"3D Model Preview Handler (FBX/OBJ/STL/glTF/DAE)");
    ok &= SetStr(root, clsP, L"DisplayName", L"3D Model Preview Handler (FBX/OBJ/STL/glTF/DAE)");
    ok &= SetStr(root, clsP, L"AppID", kPrevhostAppId);
    DeleteValue(root, clsP, L"DisableLowILProcessIsolation");  // run in the standard low-IL prevhost
    ok &= SetStr(root, clsP + L"\\InprocServer32", nullptr, dllPath);
    ok &= SetStr(root, clsP + L"\\InprocServer32", L"ThreadingModel", L"Apartment");
    ok &= SetStr(root, clsT, nullptr, L"3D Model Thumbnail Provider (FBX/OBJ/STL/glTF/DAE)");
    ok &= SetStr(root, clsT + L"\\InprocServer32", nullptr, dllPath);
    ok &= SetStr(root, clsT + L"\\InprocServer32", L"ThreadingModel", L"Apartment");
    if (!ok) { Log(L"  %ls: CLSID registration failed", rn); return false; }

    for (const wchar_t* ext : kExtensions) {
        for (const std::wstring& target : HandlerTargets(ext)) {
            SetHandler(root, target, kShellExPreview, kPreviewClsidStr);
            SetHandler(root, target, kShellExThumb, kThumbClsidStr);
            SetStr(root, kTargetsKey, (target + L"|").c_str(), L"1");
            Log(L"  %ls: handlers set on %ls", rn, target.c_str());
        }
    }
    SetStr(root, L"Software\\Microsoft\\Windows\\CurrentVersion\\PreviewHandlers", kPreviewClsidStr,
           L"3D Model Preview Handler (FBX/OBJ/STL/glTF/DAE)");
    if (root == HKEY_LOCAL_MACHINE) {
        const wchar_t* approved = L"Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved";
        SetStr(root, approved, kPreviewClsidStr, L"3D Model Preview Handler (FBX/OBJ/STL/glTF/DAE)");
        SetStr(root, approved, kThumbClsidStr, L"3D Model Thumbnail Provider (FBX/OBJ/STL/glTF/DAE)");
    }
    SetStr(root, kAppKey, L"Version", kVersion);
    SetStr(root, kAppKey, L"Path", dllPath);
    return true;
}

static void UnregisterRoot(HKEY root) {
    std::vector<std::wstring> targets;
    HKEY k;
    if (RegOpenKeyExW(root, kTargetsKey, 0, KEY_READ | KEY_WOW64_64KEY, &k) == ERROR_SUCCESS) {
        wchar_t name[1024];
        for (DWORD i = 0;; i++) {
            DWORD len = 1023;
            if (RegEnumValueW(k, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            std::wstring s(name, len);
            if (!s.empty() && s.back() == L'|') s.pop_back();
            targets.push_back(s);
        }
        RegCloseKey(k);
    }
    for (const wchar_t* ext : kExtensions)
        for (const std::wstring& t : HandlerTargets(ext)) targets.push_back(t);
    for (const std::wstring& t : targets) {
        RemoveHandler(root, t, kShellExPreview, kPreviewClsidStr);
        RemoveHandler(root, t, kShellExThumb, kThumbClsidStr);
    }
    DeleteTree(root, std::wstring(L"Software\\Classes\\CLSID\\") + kPreviewClsidStr);
    DeleteTree(root, std::wstring(L"Software\\Classes\\CLSID\\") + kThumbClsidStr);
    DeleteValue(root, L"Software\\Microsoft\\Windows\\CurrentVersion\\PreviewHandlers", kPreviewClsidStr);
    if (root == HKEY_LOCAL_MACHINE) {
        const wchar_t* approved = L"Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved";
        DeleteValue(root, approved, kPreviewClsidStr);
        DeleteValue(root, approved, kThumbClsidStr);
    }
    DeleteTree(root, kAppKey);
}

// Explorer caches per-extension decisions in HKCU\...\Shell Extensions\Cached ("{CLSID} {IID} 0xFFFF").
static void PurgeShellExtCache(const std::vector<std::wstring>& clsids) {
    const wchar_t* key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Cached";
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key, 0, KEY_READ | KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    std::vector<std::wstring> doomed;
    wchar_t name[1024];
    for (DWORD i = 0;; i++) {
        DWORD len = 1023;
        if (RegEnumValueW(k, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        for (const std::wstring& c : clsids)
            if (StrStrIW(name, c.c_str())) { doomed.push_back(name); break; }
    }
    for (const std::wstring& d : doomed) {
        RegDeleteValueW(k, d.c_str());
        Log(L"  purged Explorer shell-extension cache entry: %ls", d.c_str());
    }
    RegCloseKey(k);
}

static bool CanWriteMachine() {
    HKEY k;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, kAppKey, 0, nullptr, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return false;
    RegCloseKey(k);
    return true;
}

STDAPI DllRegisterServer() {
    wchar_t path[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(g_hInst, path, (DWORD)(sizeof(path) / sizeof(path[0])));
    if (!n || n >= sizeof(path) / sizeof(path[0])) return E_FAIL;
    Log(L"DllRegisterServer v%ls (integrity: %ls)", kVersion, IntegrityLevel());
    bool user = RegisterRoot(HKEY_CURRENT_USER, path);
    bool machine = false;
    if (CanWriteMachine()) machine = RegisterRoot(HKEY_LOCAL_MACHINE, path);
    else Log(L"  HKLM not writable (not elevated): per-user registration only");
    PurgeShellExtCache({L"6A221071-183C-4B98-BE7F-A9BAFC92137A", L"6B3343D6-7176-456B-8B7F-D61DFD79F8FA",
                        L"E70E8B17-3B5C-4B58-A9C0-67B51F6D3E8B"});
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    Log(L"DllRegisterServer done: user=%d machine=%d", (int)user, (int)machine);
    return (user || machine) ? S_OK : E_ACCESSDENIED;
}

STDAPI DllUnregisterServer() {
    Log(L"DllUnregisterServer (integrity: %ls)", IntegrityLevel());
    UnregisterRoot(HKEY_CURRENT_USER);
    if (CanWriteMachine()) UnregisterRoot(HKEY_LOCAL_MACHINE);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}
