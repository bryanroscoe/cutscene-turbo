#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include <math.h>
#include <atomic>

#include "deck_input.h"
#include "clock_hook.h"
#include "wasapi_hook.h"
#include "hud.h"

#ifndef CUTSCENE_TURBO_BUILD
#define CUTSCENE_TURBO_BUILD "0.5.0-20261217"
#endif

static HINSTANCE g_hModule = NULL;
static std::atomic<HMODULE> g_realProxy{NULL};
static std::atomic<bool> g_running{true};
static HANDLE g_hControlThread = NULL;
static HANDLE g_hHudThread = NULL;
static HANDLE g_hStatusThread = NULL;
static HANDLE g_statusEvent = NULL;

#ifndef CUTSCENE_TURBO_PROXY_DWMAPI
// ============================================================================
// version.dll Proxy (thread-safe, self-load-guarded)
// ============================================================================
static HMODULE LoadSystemProxyDll(void) {
    HMODULE mod = g_realProxy.load(std::memory_order_acquire);
    if (mod) return mod;

    wchar_t sysPath[MAX_PATH];
    if (!GetSystemDirectoryW(sysPath, MAX_PATH)) return NULL;
    wcscat_s(sysPath, MAX_PATH, L"\\version.dll");
    HMODULE loaded = LoadLibraryW(sysPath);
    if (!loaded || loaded == g_hModule) {
        if (loaded == g_hModule) FreeLibrary(loaded);
        return NULL;
    }
    HMODULE expected = NULL;
    if (!g_realProxy.compare_exchange_strong(expected, loaded, std::memory_order_acq_rel)) {
        FreeLibrary(loaded);
        return expected;
    }
    return loaded;
}

template <typename Fn>
static Fn ResolveProxy(const char* name) {
    HMODULE m = LoadSystemProxyDll();
    return m ? (Fn)GetProcAddress(m, name) : NULL;
}

extern "C" {
BOOL WINAPI Proxy_GetFileVersionInfoA(LPCSTR f, DWORD h, DWORD l, LPVOID d) {
    auto fn = ResolveProxy<decltype(&Proxy_GetFileVersionInfoA)>("GetFileVersionInfoA");
    return fn ? fn(f, h, l, d) : FALSE;
}
BOOL WINAPI Proxy_GetFileVersionInfoW(LPCWSTR f, DWORD h, DWORD l, LPVOID d) {
    auto fn = ResolveProxy<decltype(&Proxy_GetFileVersionInfoW)>("GetFileVersionInfoW");
    return fn ? fn(f, h, l, d) : FALSE;
}
int WINAPI Proxy_GetFileVersionInfoByHandle(int flags, LPCWSTR f, HINSTANCE* h, LPVOID d) {
    auto fn = ResolveProxy<decltype(&Proxy_GetFileVersionInfoByHandle)>("GetFileVersionInfoByHandle");
    return fn ? fn(flags, f, h, d) : 0;
}
BOOL WINAPI Proxy_GetFileVersionInfoExA(DWORD fl, LPCSTR f, DWORD h, DWORD l, LPVOID d) {
    auto fn = ResolveProxy<decltype(&Proxy_GetFileVersionInfoExA)>("GetFileVersionInfoExA");
    return fn ? fn(fl, f, h, l, d) : FALSE;
}
BOOL WINAPI Proxy_GetFileVersionInfoExW(DWORD fl, LPCWSTR f, DWORD h, DWORD l, LPVOID d) {
    auto fn = ResolveProxy<decltype(&Proxy_GetFileVersionInfoExW)>("GetFileVersionInfoExW");
    return fn ? fn(fl, f, h, l, d) : FALSE;
}
DWORD WINAPI Proxy_GetFileVersionInfoSizeA(LPCSTR f, LPDWORD h) {
    auto fn = ResolveProxy<decltype(&Proxy_GetFileVersionInfoSizeA)>("GetFileVersionInfoSizeA");
    return fn ? fn(f, h) : 0;
}
DWORD WINAPI Proxy_GetFileVersionInfoSizeW(LPCWSTR f, LPDWORD h) {
    auto fn = ResolveProxy<decltype(&Proxy_GetFileVersionInfoSizeW)>("GetFileVersionInfoSizeW");
    return fn ? fn(f, h) : 0;
}
DWORD WINAPI Proxy_GetFileVersionInfoSizeExA(DWORD fl, LPCSTR f, LPDWORD h) {
    auto fn = ResolveProxy<decltype(&Proxy_GetFileVersionInfoSizeExA)>("GetFileVersionInfoSizeExA");
    return fn ? fn(fl, f, h) : 0;
}
DWORD WINAPI Proxy_GetFileVersionInfoSizeExW(DWORD fl, LPCWSTR f, LPDWORD h) {
    auto fn = ResolveProxy<decltype(&Proxy_GetFileVersionInfoSizeExW)>("GetFileVersionInfoSizeExW");
    return fn ? fn(fl, f, h) : 0;
}
DWORD WINAPI Proxy_VerFindFileA(DWORD fl, LPCSTR fnm, LPCSTR wd, LPCSTR ad, LPSTR cd, PUINT cl, LPSTR dd, PUINT dl) {
    auto fn = ResolveProxy<decltype(&Proxy_VerFindFileA)>("VerFindFileA");
    return fn ? fn(fl, fnm, wd, ad, cd, cl, dd, dl) : 0;
}
DWORD WINAPI Proxy_VerFindFileW(DWORD fl, LPCWSTR fnm, LPCWSTR wd, LPCWSTR ad, LPWSTR cd, PUINT cl, LPWSTR dd, PUINT dl) {
    auto fn = ResolveProxy<decltype(&Proxy_VerFindFileW)>("VerFindFileW");
    return fn ? fn(fl, fnm, wd, ad, cd, cl, dd, dl) : 0;
}
DWORD WINAPI Proxy_VerInstallFileA(DWORD fl, LPCSTR sf, LPCSTR df, LPCSTR sd, LPCSTR dd, LPCSTR cd, LPSTR tf, PUINT tl) {
    auto fn = ResolveProxy<decltype(&Proxy_VerInstallFileA)>("VerInstallFileA");
    return fn ? fn(fl, sf, df, sd, dd, cd, tf, tl) : 0;
}
DWORD WINAPI Proxy_VerInstallFileW(DWORD fl, LPCWSTR sf, LPCWSTR df, LPCWSTR sd, LPCWSTR dd, LPCWSTR cd, LPWSTR tf, PUINT tl) {
    auto fn = ResolveProxy<decltype(&Proxy_VerInstallFileW)>("VerInstallFileW");
    return fn ? fn(fl, sf, df, sd, dd, cd, tf, tl) : 0;
}
DWORD WINAPI Proxy_VerLanguageNameA(DWORD lang, LPSTR buf, DWORD sz) {
    auto fn = ResolveProxy<decltype(&Proxy_VerLanguageNameA)>("VerLanguageNameA");
    return fn ? fn(lang, buf, sz) : 0;
}
DWORD WINAPI Proxy_VerLanguageNameW(DWORD lang, LPWSTR buf, DWORD sz) {
    auto fn = ResolveProxy<decltype(&Proxy_VerLanguageNameW)>("VerLanguageNameW");
    return fn ? fn(lang, buf, sz) : 0;
}
BOOL WINAPI Proxy_VerQueryValueA(LPCVOID b, LPCSTR s, LPVOID* p, PUINT l) {
    auto fn = ResolveProxy<decltype(&Proxy_VerQueryValueA)>("VerQueryValueA");
    return fn ? fn(b, s, p, l) : FALSE;
}
BOOL WINAPI Proxy_VerQueryValueW(LPCVOID b, LPCWSTR s, LPVOID* p, PUINT l) {
    auto fn = ResolveProxy<decltype(&Proxy_VerQueryValueW)>("VerQueryValueW");
    return fn ? fn(b, s, p, l) : FALSE;
}
} // extern "C"
#else
// ============================================================================
// dwmapi.dll Proxy (thread-safe, self-load-guarded, optional UE4SS/chain)
// ============================================================================
static HMODULE TryLoadExternalProxy(const wchar_t* path) {
    HMODULE loaded = LoadLibraryW(path);
    if (loaded == g_hModule) {
        FreeLibrary(loaded);
        return NULL;
    }
    return loaded;
}

static HMODULE LoadSystemProxyDll(void) {
    HMODULE mod = g_realProxy.load(std::memory_order_acquire);
    if (mod) return mod;

    HMODULE loaded = NULL;
    wchar_t dirPath[MAX_PATH] = {};
    if (GetModuleFileNameW(g_hModule, dirPath, MAX_PATH) || GetModuleFileNameW(NULL, dirPath, MAX_PATH)) {
        wchar_t* slash = wcsrchr(dirPath, L'\\');
        if (slash) *(slash + 1) = L'\0';
        wchar_t chainPath[MAX_PATH] = {};
        wcscpy_s(chainPath, MAX_PATH, dirPath);
        wcscat_s(chainPath, MAX_PATH, L"dwmapi_ue4ss.dll");
        if (GetFileAttributesW(chainPath) != INVALID_FILE_ATTRIBUTES) {
            loaded = TryLoadExternalProxy(chainPath);
        }
        if (!loaded) {
            wcscpy_s(chainPath, MAX_PATH, dirPath);
            wcscat_s(chainPath, MAX_PATH, L"dwmapi_chain.dll");
            if (GetFileAttributesW(chainPath) != INVALID_FILE_ATTRIBUTES) {
                loaded = TryLoadExternalProxy(chainPath);
            }
        }
    }

    if (!loaded) {
        wchar_t sysPath[MAX_PATH];
        if (!GetSystemDirectoryW(sysPath, MAX_PATH)) return NULL;
        wcscat_s(sysPath, MAX_PATH, L"\\dwmapi.dll");
        loaded = TryLoadExternalProxy(sysPath);
    }
    if (!loaded) return NULL;

    HMODULE expected = NULL;
    if (!g_realProxy.compare_exchange_strong(expected, loaded, std::memory_order_acq_rel)) {
        FreeLibrary(loaded);
        return expected;
    }
    return loaded;
}

template <typename Fn>
static Fn ResolveProxy(const char* name) {
    HMODULE m = LoadSystemProxyDll();
    return m ? (Fn)GetProcAddress(m, name) : NULL;
}

extern "C" {
HRESULT WINAPI Proxy_DwmAttachMilContent(HWND hwnd) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmAttachMilContent)>("DwmAttachMilContent");
    return fn ? fn(hwnd) : E_FAIL;
}
BOOL WINAPI Proxy_DwmDefWindowProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* plResult) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmDefWindowProc)>("DwmDefWindowProc");
    return fn ? fn(hWnd, msg, wParam, lParam, plResult) : FALSE;
}
HRESULT WINAPI Proxy_DwmDetachMilContent(HWND hwnd) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmDetachMilContent)>("DwmDetachMilContent");
    return fn ? fn(hwnd) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmEnableBlurBehindWindow(HWND hWnd, const void* pBlurBehind) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmEnableBlurBehindWindow)>("DwmEnableBlurBehindWindow");
    return fn ? fn(hWnd, pBlurBehind) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmEnableComposition(UINT uCompositionAction) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmEnableComposition)>("DwmEnableComposition");
    return fn ? fn(uCompositionAction) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmEnableMMCSS(BOOL fEnableMMCSS) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmEnableMMCSS)>("DwmEnableMMCSS");
    return fn ? fn(fEnableMMCSS) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmExtendFrameIntoClientArea(HWND hWnd, const void* pMarInset) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmExtendFrameIntoClientArea)>("DwmExtendFrameIntoClientArea");
    return fn ? fn(hWnd, pMarInset) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmFlush(void) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmFlush)>("DwmFlush");
    return fn ? fn() : E_FAIL;
}
HRESULT WINAPI Proxy_DwmGetColorizationColor(DWORD* pcrColorization, BOOL* pfOpaqueBlend) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmGetColorizationColor)>("DwmGetColorizationColor");
    return fn ? fn(pcrColorization, pfOpaqueBlend) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmGetCompositionTimingInfo(HWND hwnd, void* pTimingInfo) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmGetCompositionTimingInfo)>("DwmGetCompositionTimingInfo");
    return fn ? fn(hwnd, pTimingInfo) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmGetGraphicsStreamClient(UINT uIndex, void* pClientUuid) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmGetGraphicsStreamClient)>("DwmGetGraphicsStreamClient");
    return fn ? fn(uIndex, pClientUuid) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmGetGraphicsStreamTransformHint(UINT uIndex, void* pTransform) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmGetGraphicsStreamTransformHint)>("DwmGetGraphicsStreamTransformHint");
    return fn ? fn(uIndex, pTransform) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmGetTransportAttributes(BOOL* pfIsRemoting, BOOL* pfIsConnected, DWORD* pDwGeneration) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmGetTransportAttributes)>("DwmGetTransportAttributes");
    return fn ? fn(pfIsRemoting, pfIsConnected, pDwGeneration) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmGetWindowAttribute(HWND hwnd, DWORD dwAttribute, PVOID pvAttribute, DWORD cbAttribute) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmGetWindowAttribute)>("DwmGetWindowAttribute");
    return fn ? fn(hwnd, dwAttribute, pvAttribute, cbAttribute) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmInvalidateIconicBitmaps(HWND hwnd) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmInvalidateIconicBitmaps)>("DwmInvalidateIconicBitmaps");
    return fn ? fn(hwnd) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmIsCompositionEnabled(BOOL* pfEnabled) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmIsCompositionEnabled)>("DwmIsCompositionEnabled");
    return fn ? fn(pfEnabled) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmModifyPreviousDxFrameDuration(HWND hwnd, INT cRefreshes, BOOL fRelative) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmModifyPreviousDxFrameDuration)>("DwmModifyPreviousDxFrameDuration");
    return fn ? fn(hwnd, cRefreshes, fRelative) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmQueryThumbnailSourceSize(HANDLE hThumbnail, SIZE* pSize) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmQueryThumbnailSourceSize)>("DwmQueryThumbnailSourceSize");
    return fn ? fn(hThumbnail, pSize) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmRegisterThumbnail(HWND hwndDestination, HWND hwndSource, HANDLE* phThumbnailId) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmRegisterThumbnail)>("DwmRegisterThumbnail");
    return fn ? fn(hwndDestination, hwndSource, phThumbnailId) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmRenderGesture(DWORD gt, UINT cContacts, const DWORD* pdwPointerID, const POINT* pPoints, const POINT* pPoints2) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmRenderGesture)>("DwmRenderGesture");
    return fn ? fn(gt, cContacts, pdwPointerID, pPoints, pPoints2) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmSetDxFrameDuration(HWND hwnd, INT cRefreshes) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmSetDxFrameDuration)>("DwmSetDxFrameDuration");
    return fn ? fn(hwnd, cRefreshes) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmSetIconicLivePreviewBitmap(HWND hwnd, HBITMAP hbmp, POINT* pptClient, DWORD dwSITFlags) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmSetIconicLivePreviewBitmap)>("DwmSetIconicLivePreviewBitmap");
    return fn ? fn(hwnd, hbmp, pptClient, dwSITFlags) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmSetIconicThumbnail(HWND hwnd, HBITMAP hbmp, DWORD dwSITFlags) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmSetIconicThumbnail)>("DwmSetIconicThumbnail");
    return fn ? fn(hwnd, hbmp, dwSITFlags) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmSetPresentParameters(HWND hwnd, void* pPresentParams) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmSetPresentParameters)>("DwmSetPresentParameters");
    return fn ? fn(hwnd, pPresentParams) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmSetWindowAttribute(HWND hwnd, DWORD dwAttribute, LPCVOID pvAttribute, DWORD cbAttribute) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmSetWindowAttribute)>("DwmSetWindowAttribute");
    return fn ? fn(hwnd, dwAttribute, pvAttribute, cbAttribute) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmShowContact(DWORD dwPointerID, DWORD eShowContact) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmShowContact)>("DwmShowContact");
    return fn ? fn(dwPointerID, eShowContact) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmTetherContact(DWORD dwPointerID, BOOL fEnable, POINT ptTether) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmTetherContact)>("DwmTetherContact");
    return fn ? fn(dwPointerID, fEnable, ptTether) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmTransitionOwnedWindow(HWND hwnd, DWORD target) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmTransitionOwnedWindow)>("DwmTransitionOwnedWindow");
    return fn ? fn(hwnd, target) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmUnregisterThumbnail(HANDLE hThumbnailId) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmUnregisterThumbnail)>("DwmUnregisterThumbnail");
    return fn ? fn(hThumbnailId) : E_FAIL;
}
HRESULT WINAPI Proxy_DwmUpdateThumbnailProperties(HANDLE hThumbnailId, const void* ptnProperties) {
    auto fn = ResolveProxy<decltype(&Proxy_DwmUpdateThumbnailProperties)>("DwmUpdateThumbnailProperties");
    return fn ? fn(hThumbnailId, ptnProperties) : E_FAIL;
}
} // extern "C"
#endif

// ============================================================================
// Safety Guards: Helper / Crash-Reporter Process & Anti-Cheat Exclusion
// ============================================================================

// M8 fix: stay completely inert inside sibling helper/crash-reporter/prereq
// processes that inherit WINEDLLOVERRIDES=version=n,b in the same directory.
static bool IsHelperProcess(void) {
    wchar_t exePath[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(NULL, exePath, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return false;
    const wchar_t* slash = wcsrchr(exePath, L'\\');
    const wchar_t* base = slash ? (slash + 1) : exePath;

    wchar_t lower[MAX_PATH] = {};
    size_t i = 0;
    for (; base[i] && i + 1 < MAX_PATH; ++i) lower[i] = (wchar_t)towlower(base[i]);
    lower[i] = L'\0';

    static const wchar_t* kHelpers[] = {
        L"crashreportclient", L"ue4prereqsetup", L"ueprereqsetup",
        L"unitycrashhandler", L"steamerrorreporter", L"unrealcefsubprocess",
        L"vcredist", L"vc_redist", L"dxsetup", L"crashpad_handler",
        L"zf_game_browser", L"epicwebhelper", L"cefprocess", L"werfault"
    };
    for (const wchar_t* prefix : kHelpers) {
        if (wcsncmp(lower, prefix, wcslen(prefix)) == 0) return true;
    }
    return false;
}

static bool IsAntiCheatPresent(void) {
    static const wchar_t* kMods[] = {
        L"EasyAntiCheat.dll", L"EasyAntiCheat_x64.dll", L"EasyAntiCheat_EOS_Setup.dll",
        L"BEClient_x64.dll", L"BEClient.dll", L"BEDaisy.sys", L"vgc.dll"
    };
    for (const wchar_t* name : kMods) {
        if (GetModuleHandleW(name)) return true;
    }
    return false;
}

// ============================================================================
// Config & Shared State
// ============================================================================
static const double g_presets[TurboHud::kNumPresets] = {
    1.25, 1.5, 1.75, 2.0, 2.25, 2.5, 2.75, 3.0, 3.25, 3.5, 3.75, 4.0
};
static int g_presetIdx = 1;         // Default 1.5x (0.25x steps from 1.25x to 4.0x)
static bool g_turboEnabled = false;
static bool g_audioStretchEnabled = true; // Toggled live via F4 / Steam Deck L5
static unsigned long g_toggleCount = 0;
static unsigned g_toggleKey = VK_F1;
static unsigned g_fasterKey = VK_F2;
static unsigned g_slowerKey = VK_F3;
static unsigned g_audioToggleKey = VK_F4;
static bool g_showHud = true;
static bool g_scaleTickCount32 = false;
static AudioDspMode g_audioMode = AudioDspMode::Bungee;

static CRITICAL_SECTION g_stateLock;
static bool g_stateLockInit = false;
static TurboInput g_input;
static HHOOK g_kbHook = NULL;
static std::atomic<bool> g_kbHookActive{false};
static unsigned g_repeatGuardMs = 200;
static unsigned long g_hookEvents = 0;

struct HudSnapshot {
    bool enabled = false;
    bool audioStretchOn = true;
    int presetIdx = 0;
    unsigned rev = 0;
};
static HudSnapshot g_hudSnap;

struct StatusSnapshot {
    double activeSpeed = 1.0;
    double selectedSpeed = 1.5;
    bool enabled = false;
    bool audioStretchEnabled = true;
    unsigned long toggleCount = 0;
    bool kbHook = false;
    bool qpcHook = false;
    unsigned overflow = 0;
    unsigned long hookEvents = 0;
    unsigned stateRev = 0;
    unsigned eventRev = 0;
};
static StatusSnapshot g_statusSnap;

static void LoadConfig(void) {
    wchar_t iniPath[MAX_PATH] = {};
    if (GetModuleFileNameW(g_hModule, iniPath, MAX_PATH)) {
        wchar_t* slash = wcsrchr(iniPath, L'\\');
        if (slash) *(slash + 1) = L'\0';
        wcscat_s(iniPath, MAX_PATH, L"cutscene_turbo.ini");
    }
    if (GetFileAttributesW(iniPath) == INVALID_FILE_ATTRIBUTES) {
        if (GetModuleFileNameW(NULL, iniPath, MAX_PATH)) {
            wchar_t* slash = wcsrchr(iniPath, L'\\');
            if (slash) *(slash + 1) = L'\0';
            wcscat_s(iniPath, MAX_PATH, L"cutscene_turbo.ini");
        }
    }

    wchar_t buf[128];
    GetPrivateProfileStringW(L"CutsceneTurbo", L"SpeedMultiplier", L"1.5", buf, 128, iniPath);
    double spd = _wtof(buf);
    for (int i = 0; i < TurboHud::kNumPresets; ++i) {
        if (fabs(spd - g_presets[i]) < 0.05) { g_presetIdx = i; break; }
    }

    GetPrivateProfileStringW(L"CutsceneTurbo", L"ToggleKey", L"0x70", buf, 128, iniPath);
    unsigned k = (unsigned)wcstoul(buf, NULL, 0);
    if (k > 0 && k < 256) g_toggleKey = k;

    GetPrivateProfileStringW(L"CutsceneTurbo", L"FasterKey", L"0x71", buf, 128, iniPath);
    k = (unsigned)wcstoul(buf, NULL, 0);
    if (k > 0 && k < 256) g_fasterKey = k;

    GetPrivateProfileStringW(L"CutsceneTurbo", L"SlowerKey", L"0x72", buf, 128, iniPath);
    k = (unsigned)wcstoul(buf, NULL, 0);
    if (k > 0 && k < 256) g_slowerKey = k;

    // Support AudioToggleKey (v0.3.0+) with fallback to legacy CutscenePresetKey (0x73 = F4 / L5)
    GetPrivateProfileStringW(L"CutsceneTurbo", L"AudioToggleKey", L"", buf, 128, iniPath);
    if (buf[0] == L'\0') {
        GetPrivateProfileStringW(L"CutsceneTurbo", L"CutscenePresetKey", L"0x73", buf, 128, iniPath);
    }
    k = (unsigned)wcstoul(buf, NULL, 0);
    if (k > 0 && k < 256) g_audioToggleKey = k;

    g_showHud = (GetPrivateProfileIntW(L"CutsceneTurbo", L"ShowHud", 1, iniPath) != 0);
    g_scaleTickCount32 = (GetPrivateProfileIntW(L"CutsceneTurbo", L"ScaleTickCount32", 0, iniPath) != 0);
    g_audioStretchEnabled = (GetPrivateProfileIntW(L"CutsceneTurbo", L"AudioStretchEnabled", 1, iniPath) != 0);

    GetPrivateProfileStringW(L"CutsceneTurbo", L"AudioStretchMode", L"bungee", buf, 128, iniPath);
    if (_wcsicmp(buf, L"off") == 0 || _wcsicmp(buf, L"none") == 0) g_audioMode = AudioDspMode::Off;
    else if (_wcsicmp(buf, L"sonic") == 0 || _wcsicmp(buf, L"speech") == 0) g_audioMode = AudioDspMode::Sonic;
    else if (_wcsicmp(buf, L"signalsmith") == 0) g_audioMode = AudioDspMode::Signalsmith;
    else if (_wcsicmp(buf, L"maximum") == 0) g_audioMode = AudioDspMode::Maximum;
    else g_audioMode = AudioDspMode::Bungee;
    if (g_audioMode == AudioDspMode::Off) g_audioStretchEnabled = false;
}

static BOOL CALLBACK FindGameWindowCb(HWND hwnd, LPARAM lParam) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(hwnd) && hwnd != TurboHud::g_hwndOSD) {
        RECT rc = {};
        GetClientRect(hwnd, &rc);
        if ((rc.right - rc.left) > 400 && (rc.bottom - rc.top) > 300) {
            *(HWND*)lParam = hwnd;
            return FALSE;
        }
    }
    return TRUE;
}

static HWND FindGameWindow(void) {
    HWND found = NULL;
    EnumWindows(FindGameWindowCb, (LPARAM)&found);
    return found;
}

static const char* AudioModeName(AudioDspMode m) {
    if (m == AudioDspMode::Maximum) return "maximum";
    if (m == AudioDspMode::Bungee) return "bungee";
    if (m == AudioDspMode::Sonic) return "sonic";
    if (m == AudioDspMode::Signalsmith) return "signalsmith";
    return "off";
}

static void WriteStatusAtomic(const StatusSnapshot& s) {
    wchar_t finalPath[MAX_PATH] = {};
    if (!GetModuleFileNameW(g_hModule, finalPath, MAX_PATH)) return;
    wchar_t* slash = wcsrchr(finalPath, L'\\');
    if (!slash) return;
    *(slash + 1) = L'\0';
    wchar_t tmpPath[MAX_PATH] = {};
    wcscpy_s(tmpPath, MAX_PATH, finalPath);
    wcscat_s(finalPath, MAX_PATH, L"cutscene_turbo_status.ini");
    wcscat_s(tmpPath, MAX_PATH, L"cutscene_turbo_status.ini.tmp");

    WasapiHook::AudioTelemetry at = WasapiHook::GetTelemetry();
    char buf[1024];
    int n = snprintf(buf, sizeof(buf),
        "[CutsceneTurbo]\n"
        "ActiveSpeed=%.2f\n"
        "SelectedSpeed=%.2f\n"
        "Enabled=%d\n"
        "AudioStretchEnabled=%d\n"
        "ToggleCount=%lu\n"
        "CaptureHook=%d\n"
        "HookInputEvents=%lu\n"
        "InputOverflow=%u\n"
        "QpcHooked=%d\n"
        "AudioMode=%s\n"
        "AudioHooked=%d\n"
        "AudioRenderStreams=%d\n"
        "AudioStreams=%s\n"
        "AudioAppFrames=%llu\n"
        "AudioDevFrames=%llu\n"
        "AudioExtraWakes=%u\n"
        "AudioAutoBypasses=%u\n"
        "AudioDeviceErrors=%u\n"
        "Build=%s\n",
        s.activeSpeed, s.selectedSpeed, s.enabled ? 1 : 0, s.audioStretchEnabled ? 1 : 0,
        s.toggleCount, s.kbHook ? 1 : 0, s.hookEvents, s.overflow, s.qpcHook ? 1 : 0,
        AudioModeName(g_audioMode), at.hooked ? 1 : 0, at.renderStreams,
        at.streamsSummary[0] ? at.streamsSummary : "none",
        (unsigned long long)at.appFrames, (unsigned long long)at.devFrames,
        at.extraWakes, at.autoBypasses, at.deviceErrors, CUTSCENE_TURBO_BUILD);
    if (n <= 0 || n >= (int)sizeof(buf)) return;

    HANDLE f = CreateFileW(tmpPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        BOOL ok = WriteFile(f, buf, (DWORD)n, &written, NULL);
        CloseHandle(f);
        if (ok && written == (DWORD)n) {
            MoveFileExW(tmpPath, finalPath, MOVEFILE_REPLACE_EXISTING);
        }
    }
}

static LRESULT CALLBACK LowLevelKeyboardProc(int code, WPARAM msg, LPARAM lParam) {
    if (code == HC_ACTION) {
        const KBDLLHOOKSTRUCT* k = (const KBDLLHOOKSTRUCT*)lParam;
        bool down = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
        bool up = (msg == WM_KEYUP || msg == WM_SYSKEYUP);
        if (down || up) {
            DWORD pid = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &pid);
            EnterCriticalSection(&g_stateLock);
            if (k->vkCode == g_toggleKey || k->vkCode == g_fasterKey ||
                k->vkCode == g_slowerKey || k->vkCode == g_audioToggleKey) {
                ++g_hookEvents;
            }
            g_input.Key(k->vkCode, down, pid == GetCurrentProcessId(),
                        g_toggleKey, g_fasterKey, g_slowerKey, g_audioToggleKey,
                        (unsigned)k->time, g_repeatGuardMs);
            LeaveCriticalSection(&g_stateLock);
        }
    }
    return CallNextHookEx(g_kbHook, code, msg, lParam);
}

// M4 fix: Dedicated HUD thread with ZERO disk I/O so file writes can never stall
// an owned window's message queue, and automatic recreation if a splash window closes.
static DWORD WINAPI HudThread(LPVOID) {
    TurboHud::Init(g_hModule, g_presets);

    unsigned lastHudRev = ~0U;
    ULONGLONG lastEnumMs = 0;
    HWND cachedGame = NULL;
    RECT lastRect = {};

    while (g_running.load(std::memory_order_acquire)) {
        MSG m;
        for (int i = 0; i < 64 && PeekMessageW(&m, NULL, 0, 0, PM_REMOVE); ++i) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }

        ULONGLONG nowMs = ClockHook::RealTick64();
        if (!cachedGame || !IsWindow(cachedGame) || (!IsWindowVisible(cachedGame) && (nowMs - lastEnumMs) >= 1000)) {
            if (!cachedGame || !IsWindow(cachedGame) || (nowMs - lastEnumMs) >= 250) {
                cachedGame = FindGameWindow();
                lastEnumMs = nowMs;
            }
        }

        EnterCriticalSection(&g_stateLock);
        HudSnapshot hud = g_hudSnap;
        LeaveCriticalSection(&g_stateLock);

        if (cachedGame && IsWindow(cachedGame)) {
            RECT rc = {};
            GetWindowRect(cachedGame, &rc);
            bool geomChanged = (memcmp(&rc, &lastRect, sizeof(rc)) != 0);
            if (!TurboHud::g_shownOnce || TurboHud::NeedsRecreate(cachedGame) ||
                hud.rev != lastHudRev || geomChanged) {
                TurboHud::Render(cachedGame, hud.enabled, hud.presetIdx, hud.audioStretchOn);
                lastHudRev = hud.rev;
                lastRect = rc;
            }
        }

        MsgWaitForMultipleObjectsEx(0, NULL, 16, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }

    TurboHud::Destroy();
    return 0;
}

// Event-driven low-priority status writer: writes ONLY when state or input events
// change (no 1-second periodic SD-card write churn, never blocks HUD or game threads).
static DWORD WINAPI StatusThread(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    unsigned lastStateRev = ~0U;
    unsigned lastEventRev = ~0U;
    ULONGLONG lastWriteMs = 0;

    while (g_running.load(std::memory_order_acquire)) {
        if (g_statusEvent) {
            WaitForSingleObject(g_statusEvent, 500);
        } else {
            Sleep(250);
        }
        if (!g_running.load(std::memory_order_acquire)) break;

        EnterCriticalSection(&g_stateLock);
        StatusSnapshot st = g_statusSnap;
        LeaveCriticalSection(&g_stateLock);

        ULONGLONG nowMs = ClockHook::RealTick64();
        bool stateDirty = (st.stateRev != lastStateRev);
        bool eventDirty = (st.eventRev != lastEventRev) && ((nowMs - lastWriteMs) >= 200);
        if (stateDirty || eventDirty) {
            WriteStatusAtomic(st);
            lastStateRev = st.stateRev;
            lastEventRev = st.eventRev;
            lastWriteMs = nowMs;
        }
    }
    return 0;
}

static DWORD WINAPI ControlThread(LPVOID) {
    // M8 + anti-cheat guard: stay completely inert in helper/crash-reporter or anti-cheat processes.
    if (IsHelperProcess() || IsAntiCheatPresent()) return 0;

    // Load config (outside DllMain loader lock).
    LoadConfig();

    // H4 fix: install clock hooks and CoCreateInstance hook immediately before
    // WASAPI probe so the game cannot race past WASAPI vtable patching.
    ClockHook::Install(g_hModule, g_scaleTickCount32);
    WasapiHook::SetAudioStretchEnabled(g_audioStretchEnabled);
    if (g_audioMode != AudioDspMode::Off) {
        WasapiHook::InstallCoCreateHook(g_audioMode);
        WasapiHook::Install(g_audioMode);
    }

    DWORD delaySetting = 0;
    if (SystemParametersInfoW(SPI_GETKEYBOARDDELAY, 0, &delaySetting, 0)) {
        unsigned osDelayMs = (delaySetting <= 3 ? (delaySetting + 1) * 250U : 250U);
        g_repeatGuardMs = (osDelayMs > 50U) ? (osDelayMs - 50U) : 200U;
    }

    g_kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, g_hModule, 0);
    g_kbHookActive.store(g_kbHook != NULL, std::memory_order_release);

    g_statusEvent = CreateEventW(NULL, FALSE, TRUE, NULL);
    if (g_showHud) {
        g_hHudThread = CreateThread(NULL, 0, HudThread, NULL, 0, NULL);
    }
    g_hStatusThread = CreateThread(NULL, 0, StatusThread, NULL, 0, NULL);

    double reportedSpeed = -1.0;
    bool reportedEnabled = false;
    bool reportedAudioOn = g_audioStretchEnabled;
    unsigned long reportedToggles = ~0UL;
    unsigned long reportedEvents = ~0UL;

    // Publish initial status snapshot
    EnterCriticalSection(&g_stateLock);
    g_hudSnap.enabled = false;
    g_hudSnap.audioStretchOn = g_audioStretchEnabled && (g_audioMode != AudioDspMode::Off);
    g_hudSnap.presetIdx = g_presetIdx;
    ++g_hudSnap.rev;
    g_statusSnap.activeSpeed = 1.0;
    g_statusSnap.selectedSpeed = g_presets[g_presetIdx];
    g_statusSnap.enabled = false;
    g_statusSnap.audioStretchEnabled = g_audioStretchEnabled && (g_audioMode != AudioDspMode::Off);
    g_statusSnap.kbHook = g_kbHookActive.load(std::memory_order_relaxed);
    g_statusSnap.qpcHook = ClockHook::g_qpcHooked.load(std::memory_order_relaxed);
    ++g_statusSnap.stateRev;
    LeaveCriticalSection(&g_stateLock);
    if (g_statusEvent) SetEvent(g_statusEvent);

    while (g_running.load(std::memory_order_acquire)) {
        MSG m;
        for (int i = 0; i < 64 && PeekMessageW(&m, NULL, 0, 0, PM_REMOVE); ++i) {
            if (m.message == WM_QUIT) { g_running.store(false, std::memory_order_release); break; }
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        if (!g_running.load(std::memory_order_acquire)) break;

        bool changed = false;
        for (;;) {
            EnterCriticalSection(&g_stateLock);
            TurboAction act = g_input.Pop();
            LeaveCriticalSection(&g_stateLock);
            if (act == TurboAction::None) break;

            changed = true;
            if (act == TurboAction::Toggle) {
                g_turboEnabled = !g_turboEnabled;
                ++g_toggleCount;
            } else if (act == TurboAction::ToggleAudio) {
                if (g_audioMode != AudioDspMode::Off) {
                    g_audioStretchEnabled = !g_audioStretchEnabled;
                    WasapiHook::SetAudioStretchEnabled(g_audioStretchEnabled);
                }
            } else if (act == TurboAction::Faster) {
                if (g_presetIdx < TurboHud::kNumPresets - 1) ++g_presetIdx;
            } else if (act == TurboAction::Slower) {
                if (g_presetIdx > 0) --g_presetIdx;
            }
            ClockHook::SetSpeed(g_turboEnabled ? g_presets[g_presetIdx] : 1.0);
        }

        bool signalStatus = false;
        EnterCriticalSection(&g_stateLock);
        bool effectiveAudioOn = g_audioStretchEnabled && (g_audioMode != AudioDspMode::Off);
        if (changed) {
            g_hudSnap.enabled = g_turboEnabled;
            g_hudSnap.audioStretchOn = effectiveAudioOn;
            g_hudSnap.presetIdx = g_presetIdx;
            ++g_hudSnap.rev;
        }
        unsigned long ev = g_hookEvents;
        double sel = g_presets[g_presetIdx];
        bool stCh = (reportedSpeed != sel || reportedEnabled != g_turboEnabled ||
                     reportedAudioOn != effectiveAudioOn || reportedToggles != g_toggleCount);
        bool evCh = (reportedEvents != ev);
        if (stCh || evCh) {
            g_statusSnap.activeSpeed = ClockHook::GetActiveSpeed();
            g_statusSnap.selectedSpeed = sel;
            g_statusSnap.enabled = g_turboEnabled;
            g_statusSnap.audioStretchEnabled = effectiveAudioOn;
            g_statusSnap.toggleCount = g_toggleCount;
            g_statusSnap.kbHook = g_kbHookActive.load(std::memory_order_relaxed);
            g_statusSnap.qpcHook = ClockHook::g_qpcHooked.load(std::memory_order_relaxed);
            g_statusSnap.overflow = g_input.overflow;
            g_statusSnap.hookEvents = ev;
            if (stCh) ++g_statusSnap.stateRev;
            if (evCh) ++g_statusSnap.eventRev;
            reportedSpeed = sel;
            reportedEnabled = g_turboEnabled;
            reportedAudioOn = effectiveAudioOn;
            reportedToggles = g_toggleCount;
            reportedEvents = ev;
            signalStatus = true;
        }
        LeaveCriticalSection(&g_stateLock);

        if (signalStatus && g_statusEvent) SetEvent(g_statusEvent);

        MsgWaitForMultipleObjectsEx(0, NULL, 8, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }

    if (g_kbHook) { UnhookWindowsHookEx(g_kbHook); g_kbHook = NULL; g_kbHookActive = false; }
    if (g_statusEvent) SetEvent(g_statusEvent);
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpReserved) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_hModule = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);
        // Pin module so FreeLibrary never unmaps live COM vtable hooks.
        HMODULE pinned = NULL;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           (LPCWSTR)&DllMain, &pinned);
        InitializeCriticalSection(&g_stateLock);
        g_stateLockInit = true;
        // Do all heavy setup (config, MinHook, COM vtable bootstrap, GDI+) on ControlThread,
        // never under the Windows loader lock!
        g_hControlThread = CreateThread(NULL, 0, ControlThread, NULL, 0, NULL);
    } else if (fdwReason == DLL_PROCESS_DETACH && !lpReserved) {
        g_running.store(false, std::memory_order_release);
        if (g_statusEvent) SetEvent(g_statusEvent);
    }
    return TRUE;
}
