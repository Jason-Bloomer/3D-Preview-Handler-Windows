// ModelPreviewDiag.exe - checks every link in the chain Explorer uses to show a preview/thumbnail,
// and writes a report to the Desktop (ModelPreview-diagnostics.txt).
//
//   ModelPreviewDiag.exe [model-file]     (no argument: a file picker opens)
#ifndef UNICODE
#define UNICODE
#endif
#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <thumbcache.h>
#include <tlhelp32.h>
#include <winevt.h>
#include <map>
#include <set>

#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

static const GUID CLSID_P = {0x6a221071, 0x183c, 0x4b98, {0xbe, 0x7f, 0xa9, 0xba, 0xfc, 0x92, 0x13, 0x7a}};
static const GUID CLSID_T = {0x6b3343d6, 0x7176, 0x456b, {0x8b, 0x7f, 0xd6, 0x1d, 0xfd, 0x79, 0xf8, 0xfa}};
static const wchar_t* kP = L"{6A221071-183C-4B98-BE7F-A9BAFC92137A}";
static const wchar_t* kT = L"{6B3343D6-7176-456B-8B7F-D61DFD79F8FA}";
static const wchar_t* kPrevIID = L"{8895b1c6-b41f-4c1c-a562-0d564250836f}";
static const wchar_t* kThumbIID = L"{e357fccd-a995-4576-b01f-234630154e96}";
static const GUID kIID_IClassFactory = {0x00000001, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
static const GUID kIID_IPreviewHandler = {0x8895b1c6, 0xb41f, 0x4c1c, {0xa5, 0x62, 0x0d, 0x56, 0x42, 0x50, 0x83, 0x6f}};
static const GUID kIID_IThumbnailProvider = {0xe357fccd, 0xa995, 0x4576, {0xb0, 0x1f, 0x23, 0x46, 0x30, 0x15, 0x4e, 0x96}};
static const GUID kIID_IInitializeWithStream = {0xb824b49d, 0x22ac, 0x4161, {0xac, 0x8a, 0x99, 0x16, 0xe8, 0xfa, 0x3f, 0x7f}};
static const GUID kIID_IInitializeWithFile = {0xb7d14566, 0x0509, 0x4cce, {0xa7, 0x1f, 0x0a, 0x55, 0x42, 0x33, 0xbd, 0x9b}};
static const GUID kIID_IInitializeWithItem = {0x7f73be3f, 0xfb79, 0x493c, {0xa6, 0xc7, 0x7e, 0xe1, 0x4e, 0x24, 0x58, 0x41}};
static const GUID kIID_IShellItem = {0x43826d1e, 0xe718, 0x42ee, {0xbc, 0x55, 0xa1, 0xe2, 0x61, 0xc3, 0x7b, 0xfe}};
static const GUID kIID_IShellItemImageFactory = {0xbcc18b79, 0xba16, 0x442f, {0x80, 0xc4, 0x8a, 0x59, 0xc3, 0x0c, 0x46, 0x3b}};
static const GUID kIID_IQueryAssociations = {0xc46ca590, 0x3c3f, 0x11d2, {0xbe, 0xe6, 0x00, 0x00, 0xf8, 0x05, 0xca, 0x57}};
static const GUID kBHID_AssociationArray = {0xbea9ef17, 0x82f1, 0x4f60, {0x92, 0x84, 0x4f, 0x8d, 0xb7, 0x5c, 0x3b, 0xe9}};

static std::wstring g_report;
static std::vector<std::wstring> g_problems;
static HANDLE g_out = nullptr;
static bool g_console = false;

static void Out(const std::wstring& s) {
    g_report += s;
    DWORD w;
    if (g_console) {
        WriteConsoleW(g_out, s.c_str(), (DWORD)s.size(), &w, nullptr);
    } else if (g_out && g_out != INVALID_HANDLE_VALUE) {
        int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
        std::string u((size_t)n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), &u[0], n, nullptr, nullptr);
        WriteFile(g_out, u.data(), (DWORD)u.size(), &w, nullptr);
    }
}
static void P(const wchar_t* fmt, ...) {
    wchar_t buf[8192];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(buf, 8191, fmt, ap);
    va_end(ap);
    buf[8191] = 0;
    Out(std::wstring(buf) + L"\r\n");
}
static void Section(const wchar_t* t) { P(L"\r\n=== %ls ===", t); }
static void Problem(const wchar_t* fmt, ...) {
    wchar_t buf[2048];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(buf, 2047, fmt, ap);
    va_end(ap);
    buf[2047] = 0;
    P(L"  !! %ls", buf);
    g_problems.push_back(buf);
}
static std::wstring ErrText(DWORD code) {
    wchar_t* msg = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
                   (LPWSTR)&msg, 0, nullptr);
    std::wstring s = msg ? msg : L"";
    if (msg) LocalFree(msg);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ' || s.back() == L'.')) s.pop_back();
    return s;
}
static std::wstring HrText(HRESULT hr) {
    wchar_t b[32];
    _snwprintf(b, 31, L"0x%08lX", (unsigned long)hr);
    b[31] = 0;
    std::wstring t = ErrText((DWORD)hr);
    return t.empty() ? std::wstring(b) : std::wstring(b) + L" (" + t + L")";
}

static bool RegStr(HKEY root, const std::wstring& key, const wchar_t* name, std::wstring& out) {
    out.clear();
    HKEY k;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) return false;
    wchar_t buf[2048];
    DWORD type = 0, size = sizeof(buf) - sizeof(wchar_t);
    LONG r = RegQueryValueExW(k, name, nullptr, &type, (BYTE*)buf, &size);
    RegCloseKey(k);
    if (r != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return false;
    buf[size / sizeof(wchar_t)] = 0;
    out = buf;
    return true;
}
static bool RegDword(HKEY root, const std::wstring& key, const wchar_t* name, DWORD& out) {
    HKEY k;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) return false;
    DWORD type = 0, size = sizeof(out);
    LONG r = RegQueryValueExW(k, name, nullptr, &type, (BYTE*)&out, &size);
    RegCloseKey(k);
    return r == ERROR_SUCCESS && type == REG_DWORD;
}
static const wchar_t* RootName(HKEY r) {
    return r == HKEY_CURRENT_USER ? L"HKCU" : r == HKEY_LOCAL_MACHINE ? L"HKLM" : L"HKCR";
}

static std::wstring ReadAlternateStream(const std::wstring& path, const wchar_t* stream) {
    std::wstring p = path + L":" + stream;
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return L"";
    char buf[2048];
    DWORD got = 0;
    ReadFile(h, buf, sizeof(buf) - 1, &got, nullptr);
    CloseHandle(h);
    buf[got] = 0;
    std::string s(buf);
    for (auto& c : s) if (c == '\r' || c == '\n') c = ' ';
    return std::wstring(s.begin(), s.end());
}

static std::wstring FileVersion(const std::wstring& path) {
    DWORD dummy = 0, sz = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (!sz) return L"?";
    std::vector<BYTE> buf(sz);
    if (!GetFileVersionInfoW(path.c_str(), 0, sz, buf.data())) return L"?";
    VS_FIXEDFILEINFO* fi = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(buf.data(), L"\\", (void**)&fi, &len) || !fi) return L"?";
    wchar_t b[64];
    _snwprintf(b, 63, L"%u.%u.%u", HIWORD(fi->dwFileVersionMS), LOWORD(fi->dwFileVersionMS), HIWORD(fi->dwFileVersionLS));
    b[63] = 0;
    return b;
}

// --------------------------------------------------------------------------------------------

static void CheckSystem() {
    Section(L"System");
    typedef LONG(WINAPI * RtlGetVersionFn)(OSVERSIONINFOW*);
    auto rgv = (RtlGetVersionFn)(void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    OSVERSIONINFOW vi = {sizeof(vi)};
    if (rgv) rgv(&vi);
    DWORD ubr = 0;
    RegDword(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"UBR", ubr);
    std::wstring disp;
    RegStr(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"DisplayVersion", disp);
    P(L"  Windows %lu.%lu build %lu.%lu %ls", vi.dwMajorVersion, vi.dwMinorVersion, vi.dwBuildNumber, ubr, disp.c_str());
    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    const wchar_t* arch = si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? L"x64"
                          : si.wProcessorArchitecture == 12 ? L"ARM64" : L"other";
    P(L"  Architecture: %ls", arch);
    if (si.wProcessorArchitecture == 12) Problem(L"ARM64 Windows: the x64 DLL cannot load into native ARM64 Explorer/prevhost.");

    HANDLE tok;
    TOKEN_ELEVATION el = {};
    DWORD len = 0;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        GetTokenInformation(tok, TokenElevation, &el, sizeof(el), &len);
        CloseHandle(tok);
    }
    P(L"  This tool is running elevated: %ls", el.TokenIsElevated ? L"yes" : L"no");

    DWORD sac = 99;
    if (RegDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\CI\\Policy", L"VerifiedAndReputablePolicyState", sac)) {
        const wchar_t* st = sac == 0 ? L"Off" : sac == 1 ? L"ON (enforcing)" : sac == 2 ? L"Evaluation" : L"?";
        P(L"  Smart App Control: %ls", st);
        if (sac == 1) Problem(L"Smart App Control is ON: it blocks unsigned DLLs such as ModelPreview.dll from loading.");
    } else {
        P(L"  Smart App Control: not present");
    }

    DWORD v;
    if (RegDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced", L"ShowPreviewHandlers", v)) {
        P(L"  Explorer 'Show preview handlers in preview pane': %ls", v ? L"on" : L"OFF");
        if (!v) Problem(L"'Show preview handlers in preview pane' is turned off.");
    } else {
        P(L"  Explorer 'Show preview handlers in preview pane': default (on)");
    }
    if (RegDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced", L"IconsOnly", v)) {
        P(L"  Explorer 'Always show icons, never thumbnails': %ls", v ? L"ON" : L"off");
        if (v) Problem(L"'Always show icons, never thumbnails' is on, so thumbnails are disabled.");
    }
    const wchar_t* pol = L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer";
    for (HKEY r : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER}) {
        if (RegDword(r, pol, L"EnforceShellExtensionSecurity", v) && v)
            P(L"  Policy %ls EnforceShellExtensionSecurity = %lu (only HKLM 'Approved' extensions load)", RootName(r), v);
        if (RegDword(r, pol, L"NoPreviewPane", v) && v) Problem(L"Policy %ls NoPreviewPane is set.", RootName(r));
        if (RegDword(r, pol, L"NoThumbnailCache", v) && v) P(L"  Policy %ls NoThumbnailCache = %lu", RootName(r), v);
        if (RegDword(r, pol, L"DisableThumbnails", v) && v) Problem(L"Policy %ls DisableThumbnails is set.", RootName(r));
    }
}

static std::wstring g_dllPath;

static void CheckRegistration() {
    Section(L"COM registration");
    for (int which = 0; which < 2; which++) {
        const wchar_t* clsid = which == 0 ? kP : kT;
        P(L"  %ls %ls:", which == 0 ? L"Preview handler" : L"Thumbnail provider", clsid);
        bool any = false;
        for (HKEY r : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
            std::wstring base = std::wstring(L"Software\\Classes\\CLSID\\") + clsid;
            std::wstring path, tm, appid;
            if (RegStr(r, base + L"\\InprocServer32", nullptr, path)) {
                any = true;
                RegStr(r, base + L"\\InprocServer32", L"ThreadingModel", tm);
                RegStr(r, base, L"AppID", appid);
                DWORD dl = 0;
                bool hasDl = RegDword(r, base, L"DisableLowILProcessIsolation", dl);
                P(L"    %ls: %ls  [ThreadingModel=%ls%ls%ls%ls]", RootName(r), path.c_str(), tm.c_str(),
                  appid.empty() ? L"" : L", AppID=", appid.c_str(), hasDl ? L", DisableLowIL=1" : L"");
                if (g_dllPath.empty()) g_dllPath = path;
            }
        }
        std::wstring merged;
        if (RegStr(HKEY_CLASSES_ROOT, std::wstring(L"CLSID\\") + clsid + L"\\InprocServer32", nullptr, merged))
            P(L"    what COM sees (HKCR): %ls", merged.c_str());
        else if (!any)
            Problem(L"%ls is not registered at all. Run install.cmd.", which == 0 ? L"The preview handler" : L"The thumbnail provider");
    }
    std::wstring prevhost;
    HKEY ak;
    if (RegStr(HKEY_CLASSES_ROOT, L"AppID\\{6d2b5079-2f0b-48dd-ab7f-97cec514d30b}", L"DllSurrogate", prevhost))
        P(L"  prevhost surrogate AppID: DllSurrogate=%ls", prevhost.c_str());
    else if (RegOpenKeyExW(HKEY_CLASSES_ROOT, L"AppID\\{6d2b5079-2f0b-48dd-ab7f-97cec514d30b}", 0, KEY_READ, &ak) == ERROR_SUCCESS) {
        P(L"  prevhost surrogate AppID: present (no DllSurrogate value)");
        RegCloseKey(ak);
    } else
        P(L"  prevhost surrogate AppID {6d2b5079-...}: NOT FOUND");

    if (g_dllPath.empty()) return;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(g_dllPath.c_str(), GetFileExInfoStandard, &fa)) {
        Problem(L"Registered DLL does not exist: %ls  (deleted or quarantined by antivirus?)", g_dllPath.c_str());
        return;
    }
    P(L"  DLL file: %ls  (%lu bytes, version %ls)", g_dllPath.c_str(), fa.nFileSizeLow, FileVersion(g_dllPath).c_str());
    std::wstring zone = ReadAlternateStream(g_dllPath, L"Zone.Identifier");
    if (!zone.empty()) P(L"  DLL has a Mark-of-the-Web: %ls", zone.c_str());

    // Can it load at all in a normal process?
    SetLastError(0);
    HMODULE h = LoadLibraryExW(g_dllPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!h) {
        DWORD e = GetLastError();
        Problem(L"LoadLibrary of the DLL FAILED: error %lu - %ls", e, ErrText(e).c_str());
        if (e == 4551 || e == 1260 || e == 225 || e == 577)
            Problem(L"That error means Windows security (Smart App Control / App Control / Defender) blocked the DLL.");
        return;
    }
    typedef HRESULT(WINAPI * GCO)(REFCLSID, REFIID, void**);
    auto gco = (GCO)(void*)GetProcAddress(h, "DllGetClassObject");
    if (!gco) { Problem(L"DllGetClassObject export missing."); return; }
    for (int which = 0; which < 2; which++) {
        IClassFactory* cf = nullptr;
        HRESULT hr = gco(which == 0 ? CLSID_P : CLSID_T, kIID_IClassFactory, (void**)&cf);
        P(L"  In-process load + DllGetClassObject(%ls): %ls", which == 0 ? L"preview" : L"thumbnail", HrText(hr).c_str());
        if (cf) cf->Release();
    }
}

static void DumpHandlerKeys(const wchar_t* ext) {
    std::vector<std::wstring> classes = {ext, std::wstring(L"SystemFileAssociations\\") + ext};
    std::wstring v;
    std::wstring fe = std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\") + ext;
    for (HKEY r : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        if (RegStr(r, std::wstring(L"Software\\Classes\\") + ext, nullptr, v)) {
            P(L"    %ls\\Software\\Classes\\%ls default ProgID = %ls", RootName(r), ext, v.c_str());
            classes.push_back(v);
        }
    }
    if (RegStr(HKEY_CLASSES_ROOT, ext, nullptr, v)) P(L"    HKCR\\%ls (merged) ProgID = %ls", ext, v.c_str());
    if (RegStr(HKEY_CURRENT_USER, fe + L"\\UserChoice", L"ProgId", v)) {
        P(L"    UserChoice ProgId = %ls", v.c_str());
        classes.push_back(v);
    }
    if (RegStr(HKEY_CURRENT_USER, fe + L"\\UserChoiceLatest", L"ProgId", v) ||
        RegStr(HKEY_CURRENT_USER, fe + L"\\UserChoiceLatest\\ProgId", L"ProgId", v)) {
        P(L"    UserChoiceLatest ProgId = %ls", v.c_str());
        classes.push_back(v);
    }
    for (const std::wstring& c : classes) {
        for (HKEY r : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
            std::wstring a, b;
            std::wstring base = L"Software\\Classes\\" + c + L"\\ShellEx\\";
            bool ha = RegStr(r, base + kPrevIID, nullptr, a), hb = RegStr(r, base + kThumbIID, nullptr, b);
            if (ha || hb)
                P(L"    %ls\\...\\%ls\\ShellEx: preview=%ls thumbnail=%ls", RootName(r), c.c_str(), ha ? a.c_str() : L"-",
                  hb ? b.c_str() : L"-");
        }
    }
}

static std::wstring AssocShellExt(const wchar_t* assoc, const wchar_t* iid) {
    wchar_t buf[256] = L"";
    DWORD cch = 256;
    HRESULT hr = AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_SHELLEXTENSION, assoc, iid, buf, &cch);
    if (FAILED(hr)) return L"(none: " + HrText(hr) + L")";
    return buf;
}

static void CheckAssociations() {
    Section(L"Which handler Windows resolves for each extension (AssocQueryString)");
    for (const wchar_t* ext : {L".fbx", L".obj", L".stl", L".gltf", L".glb", L".dae"}) {
        std::wstring pv = AssocShellExt(ext, kPrevIID), th = AssocShellExt(ext, kThumbIID);
        bool okp = _wcsicmp(pv.c_str(), kP) == 0, okt = _wcsicmp(th.c_str(), kT) == 0;
        P(L"  %ls  preview -> %ls %ls", ext, pv.c_str(), okp ? L"[ours, OK]" : L"[NOT OURS]");
        P(L"  %ls  thumbnail -> %ls %ls", ext, th.c_str(), okt ? L"[ours, OK]" : L"[NOT OURS]");
        if (!okp) Problem(L"Windows resolves the %ls preview handler to %ls, not ours.", ext, pv.c_str());
        DumpHandlerKeys(ext);
    }
}

static IShellItem* g_item = nullptr;
static std::wstring g_model;

static void CheckModelFile() {
    Section(L"Model file");
    if (g_model.empty()) { P(L"  (no file chosen: file-specific checks skipped)"); return; }
    P(L"  %ls", g_model.c_str());
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(g_model.c_str(), GetFileExInfoStandard, &fa)) { Problem(L"File not found."); return; }
    P(L"  size: %llu bytes", ((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow);
    std::wstring zone = ReadAlternateStream(g_model, L"Zone.Identifier");
    if (!zone.empty()) {
        P(L"  Mark-of-the-Web: %ls", zone.c_str());
        if (zone.find(L"ZoneId=3") != std::wstring::npos || zone.find(L"ZoneId=4") != std::wstring::npos)
            Problem(L"This file is marked as downloaded from the internet. Since the Oct 2025 update Explorer will NOT preview it "
                    L"(use unblock-models.cmd or Properties > Unblock).");
    } else {
        P(L"  Mark-of-the-Web: none");
    }
    HRESULT hr = SHCreateItemFromParsingName(g_model.c_str(), nullptr, kIID_IShellItem, (void**)&g_item);
    if (FAILED(hr)) { Problem(L"SHCreateItemFromParsingName failed: %ls", HrText(hr).c_str()); return; }
    IQueryAssociations* qa = nullptr;
    hr = g_item->BindToHandler(nullptr, kBHID_AssociationArray, kIID_IQueryAssociations, (void**)&qa);
    if (SUCCEEDED(hr) && qa) {
        for (int k = 0; k < 2; k++) {
            wchar_t buf[256] = L"";
            DWORD cch = 256;
            HRESULT h2 = qa->GetString(ASSOCF_NONE, ASSOCSTR_SHELLEXTENSION, k == 0 ? kPrevIID : kThumbIID, buf, &cch);
            bool ours = SUCCEEDED(h2) && _wcsicmp(buf, k == 0 ? kP : kT) == 0;
            P(L"  Shell association for THIS file, %ls -> %ls %ls", k == 0 ? L"preview" : L"thumbnail",
              SUCCEEDED(h2) ? buf : HrText(h2).c_str(), ours ? L"[ours, OK]" : L"[NOT OURS]");
            if (!ours) Problem(L"For this file the shell resolves the %ls handler to something else.", k == 0 ? L"preview" : L"thumbnail");
        }
        qa->Release();
    } else {
        P(L"  (could not get association array: %ls)", HrText(hr).c_str());
    }
}

static void CheckThumbnail(const std::wstring& outDir) {
    Section(L"Thumbnail through Explorer's own pipeline (IShellItemImageFactory)");
    if (!g_item) { P(L"  skipped"); return; }
    IShellItemImageFactory* f = nullptr;
    HRESULT hr = g_item->QueryInterface(kIID_IShellItemImageFactory, (void**)&f);
    if (FAILED(hr)) { P(L"  no image factory: %ls", HrText(hr).c_str()); return; }
    HBITMAP bmp = nullptr;
    SIZE sz = {256, 256};
    DWORD t0 = GetTickCount();
    hr = f->GetImage(sz, SIIGBF_THUMBNAILONLY, &bmp);
    P(L"  GetImage(256, THUMBNAILONLY): %ls in %lu ms", HrText(hr).c_str(), GetTickCount() - t0);
    if (SUCCEEDED(hr) && bmp) {
        BITMAP bm;
        GetObject(bmp, sizeof(bm), &bm);
        BITMAPINFOHEADER bi = {sizeof(bi), bm.bmWidth, bm.bmHeight, 1, 32, BI_RGB};
        std::vector<BYTE> px((size_t)bm.bmWidth * bm.bmHeight * 4);
        HDC dc = GetDC(nullptr);
        GetDIBits(dc, bmp, 0, bm.bmHeight, px.data(), (BITMAPINFO*)&bi, DIB_RGB_COLORS);
        ReleaseDC(nullptr, dc);
        std::wstring path = outDir + L"\\ModelPreview-thumbnail-test.bmp";
        FILE* fp = _wfopen(path.c_str(), L"wb");
        if (fp) {
            BITMAPFILEHEADER fh = {0x4D42, (DWORD)(sizeof(BITMAPFILEHEADER) + sizeof(bi) + px.size()), 0, 0,
                                   (DWORD)(sizeof(BITMAPFILEHEADER) + sizeof(bi))};
            fwrite(&fh, sizeof(fh), 1, fp);
            fwrite(&bi, sizeof(bi), 1, fp);
            fwrite(px.data(), px.size(), 1, fp);
            fclose(fp);
            P(L"  saved %dx%d result to %ls", bm.bmWidth, bm.bmHeight, path.c_str());
        }
        DeleteObject(bmp);
    } else {
        Problem(L"Explorer's thumbnail pipeline produced no thumbnail for this file.");
    }
    f->Release();
}

// Window that hosts the preview handler the way Explorer's preview pane does.
static LRESULT CALLBACK HostProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_SIZE) {
        auto* ph = (IPreviewHandler*)GetWindowLongPtrW(h, GWLP_USERDATA);
        if (ph) { RECT rc = {0, 0, LOWORD(l), HIWORD(l)}; ph->SetRect(&rc); }
    }
    if (m == WM_CLOSE) { DestroyWindow(h); return 0; }
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(h, m, w, l);
}

static std::wstring ProcessName(DWORD pid) {
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return L"?";
    wchar_t buf[MAX_PATH];
    DWORD n = MAX_PATH;
    std::wstring r = QueryFullProcessImageNameW(p, 0, buf, &n) ? buf : L"?";
    CloseHandle(p);
    return r;
}

static bool TryPreview(DWORD ctx, const wchar_t* label, bool interactive) {
    IPreviewHandler* ph = nullptr;
    DWORD t0 = GetTickCount();
    HRESULT hr = CoCreateInstance(CLSID_P, nullptr, ctx, kIID_IPreviewHandler, (void**)&ph);
    P(L"  CoCreateInstance(%ls): %ls (%lu ms)", label, HrText(hr).c_str(), GetTickCount() - t0);
    if (FAILED(hr) || !ph) return false;
    // Initialise the way the preview host does: stream first, then item, then file.
    IStream* st = nullptr;
    IInitializeWithStream* iws = nullptr;
    IInitializeWithItem* iwi = nullptr;
    IInitializeWithFile* iwf = nullptr;
    if (SUCCEEDED(ph->QueryInterface(kIID_IInitializeWithStream, (void**)&iws))) {
        SHCreateStreamOnFileEx(g_model.c_str(), STGM_READ | STGM_SHARE_DENY_NONE, 0, FALSE, nullptr, &st);
        hr = iws->Initialize(st, STGM_READ);
        P(L"    IInitializeWithStream::Initialize: %ls", HrText(hr).c_str());
        iws->Release();
    } else if (g_item && SUCCEEDED(ph->QueryInterface(kIID_IInitializeWithItem, (void**)&iwi))) {
        hr = iwi->Initialize(g_item, STGM_READ);
        P(L"    IInitializeWithItem::Initialize: %ls", HrText(hr).c_str());
        iwi->Release();
    } else if (SUCCEEDED(ph->QueryInterface(kIID_IInitializeWithFile, (void**)&iwf))) {
        hr = iwf->Initialize(g_model.c_str(), STGM_READ);
        P(L"    IInitializeWithFile::Initialize: %ls", HrText(hr).c_str());
        iwf->Release();
    }
    WNDCLASSW wc = {};
    wc.lpfnWndProc = HostProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"ModelPreviewDiagHost";
    RegisterClassW(&wc);
    std::wstring title = std::wstring(L"ModelPreview test (") + label + L") - close this window to continue";
    HWND host = CreateWindowW(L"ModelPreviewDiagHost", title.c_str(), WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT,
                              CW_USEDEFAULT, 900, 650, nullptr, nullptr, wc.hInstance, nullptr);
    RECT rc;
    GetClientRect(host, &rc);
    hr = ph->SetWindow(host, &rc);
    P(L"    SetWindow: %ls", HrText(hr).c_str());
    t0 = GetTickCount();
    hr = ph->DoPreview();
    P(L"    DoPreview: %ls (%lu ms)", HrText(hr).c_str(), GetTickCount() - t0);
    SetWindowLongPtrW(host, GWLP_USERDATA, (LONG_PTR)ph);
    HWND child = GetWindow(host, GW_CHILD);
    bool ok = SUCCEEDED(hr) && child;
    if (child) {
        DWORD pid = 0;
        GetWindowThreadProcessId(child, &pid);
        P(L"    preview window created by process %lu: %ls", pid, ProcessName(pid).c_str());
    } else {
        P(L"    no preview window was created");
    }
    MSG msg;
    if (interactive) {
        P(L"    >> A test window is open. If you see your model there, rotate it, then close the window. <<");
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    } else {
        DWORD end = GetTickCount() + 800;
        while ((int)(end - GetTickCount()) > 0) {
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
            Sleep(10);
        }
        DestroyWindow(host);
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
    }
    ph->Unload();
    ph->Release();
    if (st) st->Release();
    UnregisterClassW(L"ModelPreviewDiagHost", wc.hInstance);
    return ok;
}

static void CheckPreview(bool interactive) {
    Section(L"Preview handler activation");
    if (g_model.empty()) { P(L"  skipped (no file)"); return; }
    P(L"  1) In-process (proves the DLL itself works on this PC):");
    bool inproc = TryPreview(CLSCTX_INPROC_SERVER, L"in-process", false);
    P(L"  2) Out-of-process via the prevhost.exe surrogate (how Explorer runs preview handlers):");
    bool outproc = TryPreview(CLSCTX_LOCAL_SERVER, L"prevhost surrogate", interactive);
    if (!inproc) Problem(L"The preview handler does not work even in-process (see the DLL log below).");
    if (inproc && !outproc) Problem(L"The handler works in-process but could not be started inside prevhost.exe (Explorer's preview host).");
}

static void CheckLoadedModules() {
    Section(L"Processes that currently have ModelPreview.dll loaded");
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe = {sizeof(pe)};
    int found = 0;
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (_wcsicmp(pe.szExeFile, L"prevhost.exe") && _wcsicmp(pe.szExeFile, L"dllhost.exe") && _wcsicmp(pe.szExeFile, L"explorer.exe"))
            continue;
        HANDLE ms = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pe.th32ProcessID);
        if (ms == INVALID_HANDLE_VALUE) continue;
        MODULEENTRY32W me = {sizeof(me)};
        for (BOOL m = Module32FirstW(ms, &me); m; m = Module32NextW(ms, &me)) {
            if (StrStrIW(me.szModule, L"ModelPreview")) {
                P(L"  %ls (pid %lu): %ls", pe.szExeFile, pe.th32ProcessID, me.szExePath);
                found++;
            }
        }
        CloseHandle(ms);
    }
    CloseHandle(snap);
    if (!found) P(L"  none right now");
}

static void CheckEvents() {
    Section(L"Security / crash events mentioning ModelPreview or prevhost (last 7 days)");
    HMODULE wevt = LoadLibraryW(L"wevtapi.dll");
    if (!wevt) { P(L"  event log API unavailable"); return; }
    typedef EVT_HANDLE(WINAPI * QueryFn)(EVT_HANDLE, LPCWSTR, LPCWSTR, DWORD);
    typedef BOOL(WINAPI * NextFn)(EVT_HANDLE, DWORD, EVT_HANDLE*, DWORD, DWORD, PDWORD);
    typedef BOOL(WINAPI * RenderFn)(EVT_HANDLE, EVT_HANDLE, DWORD, DWORD, PVOID, PDWORD, PDWORD);
    typedef BOOL(WINAPI * CloseFn)(EVT_HANDLE);
    auto q = (QueryFn)(void*)GetProcAddress(wevt, "EvtQuery");
    auto nx = (NextFn)(void*)GetProcAddress(wevt, "EvtNext");
    auto rd = (RenderFn)(void*)GetProcAddress(wevt, "EvtRender");
    auto cl = (CloseFn)(void*)GetProcAddress(wevt, "EvtClose");
    if (!q || !nx || !rd || !cl) return;
    const wchar_t* logs[] = {L"Microsoft-Windows-CodeIntegrity/Operational", L"Microsoft-Windows-Windows Defender/Operational",
                             L"Application", L"Microsoft-Windows-AppLocker/EXE and DLL"};
    int total = 0;
    for (const wchar_t* log : logs) {
        EVT_HANDLE h = q(nullptr, log, L"*[System[TimeCreated[timediff(@SystemTime) <= 604800000]]]",
                         EvtQueryChannelPath | EvtQueryReverseDirection);
        if (!h) continue;
        EVT_HANDLE ev[32];
        DWORD n = 0;
        int shown = 0, scanned = 0;
        while (shown < 8 && scanned < 5000 && nx(h, 32, ev, 1000, 0, &n)) {
            for (DWORD i = 0; i < n; i++) {
                scanned++;
                DWORD used = 0, props = 0;
                rd(nullptr, ev[i], EvtRenderEventXml, 0, nullptr, &used, &props);
                std::vector<wchar_t> buf(used / sizeof(wchar_t) + 2);
                if (rd(nullptr, ev[i], EvtRenderEventXml, (DWORD)(buf.size() * sizeof(wchar_t)), buf.data(), &used, &props)) {
                    std::wstring x(buf.data());
                    bool hit = StrStrIW(x.c_str(), L"ModelPreview") != nullptr ||
                               (wcscmp(log, L"Application") == 0 && StrStrIW(x.c_str(), L"prevhost.exe") != nullptr);
                    if (hit && shown < 8) {
                        std::wstring id, tm;
                        size_t a = x.find(L"<EventID"), b;
                        if (a != std::wstring::npos && (a = x.find(L'>', a)) != std::wstring::npos && (b = x.find(L'<', a)) != std::wstring::npos)
                            id = x.substr(a + 1, b - a - 1);
                        a = x.find(L"SystemTime='");
                        if (a != std::wstring::npos) tm = x.substr(a + 12, 19);
                        // Strip tags for a compact one-line summary
                        std::wstring txt;
                        bool tag = false;
                        size_t ed = x.find(L"<EventData>");
                        for (size_t k = ed == std::wstring::npos ? 0 : ed; k < x.size() && txt.size() < 400; k++) {
                            wchar_t c = x[k];
                            if (c == L'<') { tag = true; if (!txt.empty() && txt.back() != L' ') txt += L' '; }
                            else if (c == L'>') tag = false;
                            else if (!tag) txt += c;
                        }
                        P(L"  [%ls] %ls event %ls: %ls", log, tm.c_str(), id.c_str(), txt.c_str());
                        shown++;
                        total++;
                    }
                }
                cl(ev[i]);
            }
        }
        cl(h);
    }
    if (!total) P(L"  none found");
    else Problem(L"Windows logged events involving ModelPreview/prevhost (see above).");
}

static void DumpLog() {
    Section(L"ModelPreview.dll log (last 60 lines)");
    wchar_t la[MAX_PATH] = L"", up[MAX_PATH] = L"";
    GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH);
    GetEnvironmentVariableW(L"USERPROFILE", up, MAX_PATH);
    std::wstring files[2] = {std::wstring(la) + L"\\ModelPreview\\log.txt", std::wstring(up) + L"\\AppData\\LocalLow\\ModelPreview\\log.txt"};
    bool anyLog = false;
    for (const std::wstring& f : files) {
        HANDLE h = CreateFileW(f.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        LARGE_INTEGER sz;
        GetFileSizeEx(h, &sz);
        LONGLONG start = sz.QuadPart > 64 * 1024 ? sz.QuadPart - 64 * 1024 : 0;
        LARGE_INTEGER li;
        li.QuadPart = start;
        SetFilePointerEx(h, li, nullptr, FILE_BEGIN);
        std::string data((size_t)(sz.QuadPart - start), '\0');
        DWORD got = 0;
        ReadFile(h, &data[0], (DWORD)data.size(), &got, nullptr);
        CloseHandle(h);
        data.resize(got);
        std::vector<std::string> lines;
        size_t p = 0;
        while (p < data.size()) {
            size_t e = data.find('\n', p);
            if (e == std::string::npos) e = data.size();
            std::string l = data.substr(p, e - p);
            if (!l.empty() && l.back() == '\r') l.pop_back();
            lines.push_back(l);
            p = e + 1;
        }
        P(L"  %ls:", f.c_str());
        size_t from = lines.size() > 60 ? lines.size() - 60 : 0;
        for (size_t i = from; i < lines.size(); i++) {
            int n = MultiByteToWideChar(CP_UTF8, 0, lines[i].c_str(), (int)lines[i].size(), nullptr, 0);
            std::wstring w((size_t)n, L'\0');
            MultiByteToWideChar(CP_UTF8, 0, lines[i].c_str(), (int)lines[i].size(), &w[0], n);
            P(L"    %ls", w.c_str());
        }
        anyLog = true;
    }
    if (!anyLog) P(L"  (no log file found - the DLL has never been loaded by any process as this user)");
}


// --------------------------------------------------------------------------------------------
// Who else claims these file types?
// --------------------------------------------------------------------------------------------

static void DescribeClsid(const std::wstring& clsid, const wchar_t* indent) {
    std::wstring name, inproc, local, appid, surrogate;
    std::wstring base = L"CLSID\\" + clsid;
    RegStr(HKEY_CLASSES_ROOT, base, nullptr, name);
    RegStr(HKEY_CLASSES_ROOT, base + L"\\InprocServer32", nullptr, inproc);
    RegStr(HKEY_CLASSES_ROOT, base + L"\\LocalServer32", nullptr, local);
    RegStr(HKEY_CLASSES_ROOT, base, L"AppID", appid);
    if (!appid.empty()) RegStr(HKEY_CLASSES_ROOT, L"AppID\\" + appid, L"DllSurrogate", surrogate);
    P(L"%ls%ls  name='%ls'", indent, clsid.c_str(), name.c_str());
    if (!inproc.empty()) P(L"%ls  InprocServer32: %ls", indent, inproc.c_str());
    if (!local.empty()) P(L"%ls  LocalServer32: %ls", indent, local.c_str());
    if (!appid.empty()) P(L"%ls  AppID: %ls %ls", indent, appid.c_str(), surrogate.c_str());
    if (name.empty() && inproc.empty() && local.empty()) P(L"%ls  (not registered as classic COM - may be packaged/AppX COM)", indent);
}

static void CheckOtherHandlers() {
    Section(L"Other handlers / apps involved with these file types");
    {
        HKEY k;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Cached", 0, KEY_READ, &k) ==
            ERROR_SUCCESS) {
            wchar_t name[1024];
            int n = 0;
            for (DWORD i = 0;; i++) {
                DWORD len = 1023;
                if (RegEnumValueW(k, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
                if (StrStrIW(name, L"6A221071") || StrStrIW(name, L"6B3343D6") || StrStrIW(name, L"E70E8B17")) {
                    P(L"  Explorer shell-extension cache entry: %ls", name);
                    n++;
                }
            }
            RegCloseKey(k);
            if (!n) P(L"  Explorer shell-extension cache: no entries for these handlers");
        }
    }
    for (const wchar_t* c : {L"{E70E8B17-3B5C-4B58-A9C0-67B51F6D3E8B}"}) {
        std::wstring nm;
        if (RegStr(HKEY_CLASSES_ROOT, std::wstring(L"CLSID\\") + c, nullptr, nm)) {
            P(L"  Old handler still registered:");
            DescribeClsid(c, L"    ");
        } else {
            P(L"  Old FbxPreviewHandler %ls: not registered (removed)", c);
        }
    }
    for (HKEY r : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        HKEY k;
        if (RegOpenKeyExW(r, L"Software\\ModelPreview\\Backup", 0, KEY_READ | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) continue;
        wchar_t name[1024];
        BYTE data[2048];
        for (DWORD i = 0;; i++) {
            DWORD nl = 1023, dl = sizeof(data) - 2, type = 0;
            if (RegEnumValueW(k, i, name, &nl, nullptr, &type, data, &dl) != ERROR_SUCCESS) break;
            data[dl] = data[dl + 1] = 0;
            P(L"  %ls handler that was replaced at %ls:", RootName(r), name);
            DescribeClsid((const wchar_t*)data, L"    ");
        }
        RegCloseKey(k);
    }
    std::set<std::wstring> progids;
    for (const wchar_t* ext : {L".fbx", L".obj", L".stl", L".gltf", L".glb", L".dae"}) {
        std::wstring v, fe = std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\") + ext;
        if (RegStr(HKEY_CURRENT_USER, fe + L"\\UserChoice", L"ProgId", v)) progids.insert(v);
        if (RegStr(HKEY_CLASSES_ROOT, ext, nullptr, v)) progids.insert(v);
        std::wstring pt;
        if (RegStr(HKEY_CLASSES_ROOT, ext, L"PerceivedType", pt)) P(L"  %ls PerceivedType = %ls", ext, pt.c_str());
    }
    for (const std::wstring& p : progids) {
        std::wstring an, aumid, def;
        RegStr(HKEY_CLASSES_ROOT, p, nullptr, def);
        RegStr(HKEY_CLASSES_ROOT, p + L"\\Application", L"ApplicationName", an);
        RegStr(HKEY_CLASSES_ROOT, p + L"\\Application", L"AppUserModelID", aumid);
        P(L"  ProgID %ls: '%ls' %ls %ls", p.c_str(), def.c_str(), an.c_str(), aumid.c_str());
    }
}

// --------------------------------------------------------------------------------------------
// Watch what Explorer does when the file is selected
// --------------------------------------------------------------------------------------------

static std::wstring ProcessCmdLine(HANDLE h) {
    typedef LONG(NTAPI * NtQIP)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    auto fn = (NtQIP)(void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationProcess");
    if (!fn) return L"?";
    std::vector<BYTE> buf(8192);
    ULONG len = 0;
    if (fn(h, 60 /*ProcessCommandLineInformation*/, buf.data(), (ULONG)buf.size(), &len) < 0) return L"?";
    struct US { USHORT Length, MaximumLength; PWSTR Buffer; };
    US* us = (US*)buf.data();
    if (!us->Buffer) return L"";
    return std::wstring(us->Buffer, us->Length / sizeof(wchar_t));
}

static std::wstring ProcessIntegrity(HANDLE h) {
    HANDLE tok;
    if (!OpenProcessToken(h, TOKEN_QUERY, &tok)) return L"?";
    BYTE buf[256];
    DWORD len = 0;
    std::wstring r = L"?";
    if (GetTokenInformation(tok, TokenIntegrityLevel, buf, sizeof(buf), &len)) {
        auto* til = (TOKEN_MANDATORY_LABEL*)buf;
        DWORD rid = *GetSidSubAuthority(til->Label.Sid, (DWORD)(UCHAR)(*GetSidSubAuthorityCount(til->Label.Sid) - 1));
        r = rid < 0x2000 ? L"LOW" : rid < 0x3000 ? L"medium" : rid < 0x4000 ? L"high" : L"system";
    }
    CloseHandle(tok);
    return r;
}

struct HostInfo {
    std::wstring cmd, il;
    bool existedBefore = false;
    std::set<std::wstring> mods;
};

static void ScanHosts(std::map<DWORD, HostInfo>& hosts, bool baseline) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe = {sizeof(pe)};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (_wcsicmp(pe.szExeFile, L"prevhost.exe") != 0) continue;
        auto it = hosts.find(pe.th32ProcessID);
        if (it == hosts.end()) {
            HostInfo hi;
            hi.existedBefore = baseline;
            HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (h) {
                hi.cmd = ProcessCmdLine(h);
                hi.il = ProcessIntegrity(h);
                wchar_t img[MAX_PATH];
                DWORD n = MAX_PATH;
                if (QueryFullProcessImageNameW(h, 0, img, &n)) hi.cmd = std::wstring(img) + L"  |  " + hi.cmd;
                CloseHandle(h);
            } else {
                hi.cmd = L"(cannot open process: error " + std::to_wstring(GetLastError()) + L")";
            }
            it = hosts.emplace(pe.th32ProcessID, hi).first;
        }
        HANDLE ms = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pe.th32ProcessID);
        if (ms == INVALID_HANDLE_VALUE) continue;
        MODULEENTRY32W me = {sizeof(me)};
        for (BOOL m = Module32FirstW(ms, &me); m; m = Module32NextW(ms, &me)) it->second.mods.insert(me.szExePath);
        CloseHandle(ms);
    }
    CloseHandle(snap);
}

static void PrintNewLogLines(const std::wstring& since) {
    wchar_t la[MAX_PATH] = L"", up[MAX_PATH] = L"";
    GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH);
    GetEnvironmentVariableW(L"USERPROFILE", up, MAX_PATH);
    std::wstring files[2] = {std::wstring(la) + L"\\ModelPreview\\log.txt", std::wstring(up) + L"\\AppData\\LocalLow\\ModelPreview\\log.txt"};
    int shown = 0;
    for (const std::wstring& f : files) {
        HANDLE h = CreateFileW(f.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        LARGE_INTEGER sz;
        GetFileSizeEx(h, &sz);
        LONGLONG start = sz.QuadPart > 256 * 1024 ? sz.QuadPart - 256 * 1024 : 0;
        LARGE_INTEGER li;
        li.QuadPart = start;
        SetFilePointerEx(h, li, nullptr, FILE_BEGIN);
        std::string data((size_t)(sz.QuadPart - start), '\0');
        DWORD got = 0;
        ReadFile(h, &data[0], (DWORD)data.size(), &got, nullptr);
        CloseHandle(h);
        data.resize(got);
        std::string since8(since.begin(), since.end());
        size_t p = 0;
        while (p < data.size()) {
            size_t e = data.find('\n', p);
            if (e == std::string::npos) e = data.size();
            std::string l = data.substr(p, e - p);
            p = e + 1;
            if (!l.empty() && l.back() == '\r') l.pop_back();
            if (l.size() < 23 || l.compare(0, 23, since8) < 0) continue;
            if (l.find("ModelPreviewDiag.exe") != std::string::npos) continue;
            int n = MultiByteToWideChar(CP_UTF8, 0, l.c_str(), (int)l.size(), nullptr, 0);
            std::wstring w((size_t)n, L'\0');
            MultiByteToWideChar(CP_UTF8, 0, l.c_str(), (int)l.size(), &w[0], n);
            P(L"    %ls", w.c_str());
            shown++;
        }
    }
    if (!shown) P(L"    (nothing - no process other than this tool touched ModelPreview.dll during the test)");
}

static void WatchExplorer() {
    Section(L"Live test: what Explorer does when the model is selected");
    if (g_model.empty() || !g_console) { P(L"  skipped"); return; }
    std::map<DWORD, HostInfo> hosts;
    ScanHosts(hosts, true);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t since[64];
    _snwprintf(since, 63, L"%04u-%02u-%02u %02u:%02u:%02u.%03u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    since[63] = 0;

    PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(g_model.c_str());
    if (pidl) { SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0); ILFree(pidl); }
    Out(L"\r\n  >> An Explorer window has opened with your model selected.\r\n"
        L"  >> Make sure the preview pane is visible (Alt+P), click the model once or twice,\r\n"
        L"  >> look at what the preview pane shows, then come back here and press ENTER.\r\n");
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    FlushConsoleInputBuffer(in);
    DWORD end = GetTickCount() + 180000;
    while ((int)(end - GetTickCount()) > 0) {
        ScanHosts(hosts, false);
        if (WaitForSingleObject(in, 100) == WAIT_OBJECT_0) {
            INPUT_RECORD r;
            DWORD n = 0;
            if (ReadConsoleInputW(in, &r, 1, &n) && n && r.EventType == KEY_EVENT && r.Event.KeyEvent.bKeyDown &&
                r.Event.KeyEvent.wVirtualKeyCode == VK_RETURN)
                break;
        }
    }
    ScanHosts(hosts, false);

    Out(L"\r\n  What did the preview pane show? Type a few words (e.g. 'blank', 'No preview available',\r\n"
        L"  an error message, or 'my model') and press ENTER:\r\n  > ");
    FlushConsoleInputBuffer(in);
    wchar_t answer[512] = L"";
    DWORD rd = 0;
    ReadConsoleW(in, answer, 511, &rd, nullptr);
    answer[rd < 511 ? rd : 511] = 0;
    for (wchar_t* c = answer; *c; c++) if (*c == L'\r' || *c == L'\n') *c = 0;
    g_report += L"\r\n";
    P(L"  User reports the preview pane showed: \"%ls\"", answer);

    bool ourDllLoaded = false;
    P(L"  prevhost.exe processes seen during the test: %zu", hosts.size());
    for (auto& kv : hosts) {
        const HostInfo& h = kv.second;
        P(L"  - pid %lu (%ls, integrity %ls)", kv.first, h.existedBefore ? L"already running" : L"STARTED during test", h.il.c_str());
        P(L"    command line: %ls", h.cmd.c_str());
        std::wstring sysNames;
        for (const std::wstring& m : h.mods) {
            bool sys = StrStrIW(m.c_str(), L"\\Windows\\") != nullptr;
            if (StrStrIW(m.c_str(), L"ModelPreview.dll")) ourDllLoaded = true;
            if (!sys) P(L"    module: %ls", m.c_str());
            else {
                const wchar_t* b = wcsrchr(m.c_str(), L'\\');
                sysNames += (sysNames.empty() ? L"" : L", ") + std::wstring(b ? b + 1 : m.c_str());
            }
        }
        P(L"    Windows modules: %ls", sysNames.c_str());
    }
    if (hosts.empty()) Problem(L"Explorer did not start or use any prevhost.exe when the model was selected - it never tried a preview handler.");
    else if (!ourDllLoaded) Problem(L"Explorer used prevhost.exe but ModelPreview.dll was never loaded into it.");
    P(L"  ModelPreview.dll log lines written by other processes during the test:");
    PrintNewLogLines(since);
}

int wmain(int argc, wchar_t** argv) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode;
    g_console = GetConsoleMode(g_out, &mode) != 0;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool interactive = true;
    for (int i = 1; i < argc; i++) {
        if (!_wcsicmp(argv[i], L"/noninteractive")) interactive = false;
        else g_model = argv[i];
    }
    if (g_model.empty() && interactive) {
        wchar_t file[MAX_PATH * 2] = L"";
        OPENFILENAMEW of = {sizeof(of)};
        of.lpstrFilter = L"3D models (*.fbx;*.obj;*.stl;*.gltf;*.glb;*.dae)\0*.fbx;*.obj;*.stl;*.gltf;*.glb;*.dae\0All files\0*.*\0";
        of.lpstrFile = file;
        of.nMaxFile = MAX_PATH * 2;
        of.lpstrTitle = L"Pick an FBX that doesn't preview in Explorer";
        of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        if (GetOpenFileNameW(&of)) g_model = file;
    }
    if (!g_model.empty()) {
        wchar_t full[MAX_PATH * 2];
        if (GetFullPathNameW(g_model.c_str(), MAX_PATH * 2, full, nullptr)) g_model = full;
    }

    P(L"ModelPreview diagnostics");
    CheckSystem();
    CheckRegistration();
    CheckAssociations();
    CheckModelFile();
    CheckThumbnail([] {
        PWSTR d = nullptr;
        std::wstring r = L".";
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &d)) && d) { r = d; CoTaskMemFree(d); }
        return r;
    }());
    CheckOtherHandlers();
    CheckPreview(interactive);
    if (interactive) WatchExplorer();
    CheckLoadedModules();
    CheckEvents();
    DumpLog();

    Section(L"Summary");
    if (g_problems.empty()) P(L"  No problems detected by these checks.");
    for (auto& p : g_problems) P(L"  - %ls", p.c_str());

    PWSTR desk = nullptr;
    std::wstring outPath = L"ModelPreview-diagnostics.txt";
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desk)) && desk) {
        outPath = std::wstring(desk) + L"\\ModelPreview-diagnostics.txt";
        CoTaskMemFree(desk);
    }
    FILE* f = _wfopen(outPath.c_str(), L"wb");
    if (f) {
        int n = WideCharToMultiByte(CP_UTF8, 0, g_report.c_str(), (int)g_report.size(), nullptr, 0, nullptr, nullptr);
        std::string u((size_t)n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, g_report.c_str(), (int)g_report.size(), &u[0], n, nullptr, nullptr);
        fwrite("\xEF\xBB\xBF", 1, 3, f);
        fwrite(u.data(), 1, u.size(), f);
        fclose(f);
        P(L"\r\nReport saved to: %ls", outPath.c_str());
        if (interactive) ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + outPath + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
    }
    if (g_item) g_item->Release();
    CoUninitialize();
    return g_problems.empty() ? 0 : 1;
}
