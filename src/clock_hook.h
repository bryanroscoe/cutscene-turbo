#pragma once
#include <windows.h>
#include <stdint.h>
#include <wchar.h>
#include <wctype.h>
#include <atomic>
#include "MinHook.h"

// Game-scoped monotonic clock hooks shared in lockstep with WASAPI audio stretch.
//
// Caller classification (H5 fix):
//   - Main game .exe image -> ALWAYS accelerated (lock-free fast path).
//   - Non-system DLLs inside the game's install tree (e.g. bink2w64.dll,
//     UnityPlayer.dll, GameAssembly.dll, CRI/Wwise/FMOD DLLs, UE Engine/ThirdParty
//     DLLs) -> accelerated, cached in a lock-free append-only range table.
//   - Self (version.dll), %SystemRoot% / Wine builtins, DXVK/vkd3d/Vulkan,
//     Steam/EOS/Discord/OBS overlays, and audio/windowing services -> real clock.

namespace ClockHook {

typedef BOOL (WINAPI* PFN_QueryPerformanceCounter)(LARGE_INTEGER*);
typedef ULONGLONG (WINAPI* PFN_GetTickCount64)(void);
typedef DWORD (WINAPI* PFN_GetTickCount)(void);
typedef DWORD (WINAPI* PFN_timeGetTime)(void);

static PFN_QueryPerformanceCounter fpQpc = NULL;
static PFN_GetTickCount64 fpTick64 = NULL;
static PFN_GetTickCount fpTick32 = NULL;
static PFN_timeGetTime fpTimeGetTime = NULL;

static uintptr_t g_gameStart = 0;
static uintptr_t g_gameEnd = 0;
static uintptr_t g_selfStart = 0;
static uintptr_t g_selfEnd = 0;
static wchar_t g_gameRootDir[MAX_PATH] = {};
static size_t g_gameRootLen = 0;
static wchar_t g_sysRootDir[MAX_PATH] = {};
static size_t g_sysRootLen = 0;

struct CachedModuleRange {
    uintptr_t start;
    uintptr_t end;
    bool isGame;
};
static constexpr int kMaxCachedModules = 128;
static CachedModuleRange g_modCache[kMaxCachedModules] = {};
static std::atomic<int> g_modCacheCount{0};
static SRWLOCK g_modCacheLock = SRWLOCK_INIT;

static SRWLOCK g_lock = SRWLOCK_INIT;
static std::atomic<double> g_activeSpeed{1.0};
static LARGE_INTEGER g_lastRealQpc = {};
static LARGE_INTEGER g_baseVirtualQpc = {};
static ULONGLONG g_lastRealTick = 0;
static ULONGLONG g_baseVirtualTick = 0;
static LONGLONG g_qpcFreq = 10000000LL;
static bool g_initialized = false;

static std::atomic<bool> g_qpcHooked{false};
static std::atomic<bool> g_tickHooked{false};

static void LowerCopy(const wchar_t* src, wchar_t* dst, size_t cap) {
    size_t i = 0;
    for (; src && src[i] && i + 1 < cap; ++i) {
        wchar_t c = src[i];
        if (c == L'/') c = L'\\';
        dst[i] = (wchar_t)towlower(c);
    }
    dst[i] = L'\0';
}

static bool StartsWithW(const wchar_t* str, const wchar_t* prefix, size_t prefixLen) {
    if (!str || !prefix || prefixLen == 0) return false;
    return wcsncmp(str, prefix, prefixLen) == 0;
}

static bool StartsWithLiteralW(const wchar_t* str, const wchar_t* prefix) {
    if (!str || !prefix) return false;
    size_t len = wcslen(prefix);
    return wcsncmp(str, prefix, len) == 0;
}

static bool IsDeniedDllName(const wchar_t* baseLower) {
    static const wchar_t* kDeniedPrefixes[] = {
        L"dxgi", L"d3d9", L"d3d10", L"d3d11", L"d3d12", L"vulkan-1", L"opengl32",
        L"nvapi", L"nvcuda", L"nvngx", L"amdxc", L"ati", L"igc", L"igdum",
        L"gameoverlayrenderer", L"steamclient", L"steam_api", L"tier0_s", L"vstdlib_s",
        L"crashhandler", L"version.dll", L"dwmapi.dll", L"winmm.dll", L"audioses", L"mmdevapi",
        L"winepulse", L"winealsa", L"winegstreamer", L"reshade", L"specialk",
        L"optiscaler", L"eosovh", L"eossdk", L"discord", L"rtss", L"obs",
        L"graphics-hook", L"fraps", L"mangohud", L"vkbasalt"
    };
    for (size_t i = 0; i < sizeof(kDeniedPrefixes) / sizeof(kDeniedPrefixes[0]); ++i) {
        if (StartsWithLiteralW(baseLower, kDeniedPrefixes[i])) return true;
    }
    return false;
}

static bool GetModuleRange(HMODULE mod, uintptr_t* outStart, uintptr_t* outEnd) {
    if (!mod) return false;
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)mod;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew >= 0x100000)
        return false;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)((BYTE*)mod + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.SizeOfImage == 0)
        return false;
    *outStart = (uintptr_t)mod;
    *outEnd = *outStart + nt->OptionalHeader.SizeOfImage;
    return true;
}

static bool ClassifyModuleSlow(void* retAddr) {
    HMODULE mod = NULL;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            (LPCWSTR)retAddr, &mod) || !mod) {
        return false;
    }

    uintptr_t start = 0, end = 0;
    if (!GetModuleRange(mod, &start, &end)) return false;

    bool isGame = false;
    if (start == g_gameStart) {
        isGame = true;
    } else if (start == g_selfStart) {
        isGame = false;
    } else {
        wchar_t rawPath[MAX_PATH] = {};
        DWORD len = GetModuleFileNameW(mod, rawPath, MAX_PATH);
        if (len > 0 && len < MAX_PATH) {
            wchar_t lowerPath[MAX_PATH] = {};
            LowerCopy(rawPath, lowerPath, MAX_PATH);
            const wchar_t* slash = wcsrchr(lowerPath, L'\\');
            const wchar_t* base = slash ? (slash + 1) : lowerPath;

            if (g_sysRootLen > 0 && StartsWithW(lowerPath, g_sysRootDir, g_sysRootLen)) {
                isGame = false;
            } else if (IsDeniedDllName(base)) {
                isGame = false;
            } else if (g_gameRootLen > 0 && StartsWithW(lowerPath, g_gameRootDir, g_gameRootLen)) {
                isGame = true;
            }
        }
    }

    AcquireSRWLockExclusive(&g_modCacheLock);
    int n = g_modCacheCount.load(std::memory_order_relaxed);
    bool exists = false;
    for (int i = 0; i < n; ++i) {
        if (g_modCache[i].start == start) {
            exists = true;
            break;
        }
    }
    if (!exists && n < kMaxCachedModules) {
        g_modCache[n].start = start;
        g_modCache[n].end = end;
        g_modCache[n].isGame = isGame;
        g_modCacheCount.store(n + 1, std::memory_order_release);
    }
    ReleaseSRWLockExclusive(&g_modCacheLock);
    return isGame;
}

static inline bool IsGameCaller(void* retAddr) {
    uintptr_t a = (uintptr_t)retAddr;
    if (g_gameEnd > g_gameStart && a >= g_gameStart && a < g_gameEnd) return true;
    if (g_selfEnd > g_selfStart && a >= g_selfStart && a < g_selfEnd) return false;

    int n = g_modCacheCount.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i) {
        if (a >= g_modCache[i].start && a < g_modCache[i].end)
            return g_modCache[i].isGame;
    }
    return ClassifyModuleSlow(retAddr);
}

static inline BOOL RealQpc(LARGE_INTEGER* out) {
    return fpQpc ? fpQpc(out) : QueryPerformanceCounter(out);
}

static inline ULONGLONG RealTick64(void) {
    return fpTick64 ? fpTick64() : GetTickCount64();
}

static inline uint64_t QpcToScaledUnits(LONGLONG q, LONGLONG freq, LONGLONG scale) {
    if (freq <= 0 || q <= 0) return 0;
    LONGLONG whole = q / freq;
    LONGLONG rem = q % freq;
    return (uint64_t)(whole * scale + (rem * scale) / freq);
}

static inline uint64_t RealMicros(void) {
    LARGE_INTEGER now = {};
    if (!RealQpc(&now)) return RealTick64() * 1000ULL;
    return QpcToScaledUnits(now.QuadPart, g_qpcFreq, 1000000LL);
}

static inline double GetActiveSpeed(void) {
    return g_activeSpeed.load(std::memory_order_relaxed);
}

static void InitTimingLocked(LARGE_INTEGER qpc, ULONGLONG tick) {
    g_lastRealQpc = qpc;
    g_baseVirtualQpc = qpc;
    g_lastRealTick = tick;
    g_baseVirtualTick = tick;
    g_initialized = true;
}

static void SetSpeed(double newSpeed) {
    if (newSpeed < 1.0) newSpeed = 1.0;
    if (newSpeed > 4.0) newSpeed = 4.0;

    AcquireSRWLockExclusive(&g_lock);
    LARGE_INTEGER nowQpc = {};
    RealQpc(&nowQpc);
    ULONGLONG nowTick = RealTick64();
    double prevSpeed = g_activeSpeed.load(std::memory_order_relaxed);
    if (!g_initialized) {
        InitTimingLocked(nowQpc, nowTick);
    } else {
        LONGLONG qd = nowQpc.QuadPart - g_lastRealQpc.QuadPart;
        if (qd < 0) qd = 0;
        g_baseVirtualQpc.QuadPart += (LONGLONG)((double)qd * prevSpeed);
        g_lastRealQpc = nowQpc;

        LONGLONG td = (LONGLONG)nowTick - (LONGLONG)g_lastRealTick;
        if (td < 0) td = 0;
        g_baseVirtualTick += (ULONGLONG)((double)td * prevSpeed);
        g_lastRealTick = nowTick;
    }
    g_activeSpeed.store(newSpeed, std::memory_order_release);
    ReleaseSRWLockExclusive(&g_lock);
}

// Translate a real QPC timestamp expressed in 100-nanosecond units (as returned by
// IAudioClock::GetPosition / IAudioClock2::GetDevicePosition) into virtual 100-ns time.
static uint64_t TranslateRealHnsToVirtual(uint64_t realHns) {
    if (g_qpcFreq <= 0) return realHns;
    AcquireSRWLockShared(&g_lock);
    if (!g_initialized) {
        ReleaseSRWLockShared(&g_lock);
        return realHns;
    }
    LONGLONG lastRealHns = (LONGLONG)QpcToScaledUnits(g_lastRealQpc.QuadPart, g_qpcFreq, 10000000LL);
    LONGLONG baseVirtHns = (LONGLONG)QpcToScaledUnits(g_baseVirtualQpc.QuadPart, g_qpcFreq, 10000000LL);
    double spd = g_activeSpeed.load(std::memory_order_relaxed);
    ReleaseSRWLockShared(&g_lock);

    LONGLONG delta = (LONGLONG)realHns - lastRealHns;
    LONGLONG virt = baseVirtHns + (LONGLONG)((double)delta * spd);
    return virt > 0 ? (uint64_t)virt : 0ULL;
}

static ULONGLONG ScaledTick64(void) {
    ULONGLONG real = RealTick64();
    AcquireSRWLockShared(&g_lock);
    if (!g_initialized) {
        ReleaseSRWLockShared(&g_lock);
        AcquireSRWLockExclusive(&g_lock);
        if (!g_initialized) {
            LARGE_INTEGER realQpc = {};
            RealQpc(&realQpc);
            InitTimingLocked(realQpc, real);
        }
        ReleaseSRWLockExclusive(&g_lock);
        AcquireSRWLockShared(&g_lock);
    }
    LONGLONG delta = (LONGLONG)real - (LONGLONG)g_lastRealTick;
    if (delta < 0) delta = 0;
    double spd = g_activeSpeed.load(std::memory_order_relaxed);
    ULONGLONG scaled = g_baseVirtualTick + (ULONGLONG)((double)delta * spd);
    ReleaseSRWLockShared(&g_lock);
    return scaled;
}

static BOOL WINAPI Hook_Qpc(LARGE_INTEGER* out) {
    if (!out) return FALSE;
    LARGE_INTEGER real;
    if (!RealQpc(&real)) return FALSE;
    if (!IsGameCaller(__builtin_return_address(0))) {
        *out = real;
        return TRUE;
    }
    AcquireSRWLockShared(&g_lock);
    if (!g_initialized) {
        ReleaseSRWLockShared(&g_lock);
        AcquireSRWLockExclusive(&g_lock);
        if (!g_initialized) InitTimingLocked(real, RealTick64());
        ReleaseSRWLockExclusive(&g_lock);
        AcquireSRWLockShared(&g_lock);
    }
    LONGLONG delta = real.QuadPart - g_lastRealQpc.QuadPart;
    if (delta < 0) delta = 0;
    double spd = g_activeSpeed.load(std::memory_order_relaxed);
    out->QuadPart = g_baseVirtualQpc.QuadPart + (LONGLONG)((double)delta * spd);
    ReleaseSRWLockShared(&g_lock);
    return TRUE;
}

static ULONGLONG WINAPI Hook_Tick64(void) {
    if (!IsGameCaller(__builtin_return_address(0))) return RealTick64();
    return ScaledTick64();
}

static DWORD WINAPI Hook_Tick32(void) {
    if (!IsGameCaller(__builtin_return_address(0)))
        return fpTick32 ? fpTick32() : GetTickCount();
    return (DWORD)ScaledTick64();
}

static DWORD WINAPI Hook_TimeGetTime(void) {
    if (!IsGameCaller(__builtin_return_address(0)))
        return fpTimeGetTime ? fpTimeGetTime() : (DWORD)RealTick64();
    return (DWORD)ScaledTick64();
}

static void DetectImageAndPaths(HMODULE selfMod) {
    HMODULE game = GetModuleHandleW(NULL);
    GetModuleRange(game, &g_gameStart, &g_gameEnd);
    GetModuleRange(selfMod, &g_selfStart, &g_selfEnd);

    wchar_t winDir[MAX_PATH] = {};
    UINT wlen = GetWindowsDirectoryW(winDir, MAX_PATH);
    if (wlen > 0 && wlen + 2 < MAX_PATH) {
        LowerCopy(winDir, g_sysRootDir, MAX_PATH);
        g_sysRootLen = wcslen(g_sysRootDir);
        if (g_sysRootLen > 0 && g_sysRootDir[g_sysRootLen - 1] != L'\\') {
            g_sysRootDir[g_sysRootLen++] = L'\\';
            g_sysRootDir[g_sysRootLen] = L'\0';
        }
    }

    wchar_t exePath[MAX_PATH] = {};
    DWORD elen = GetModuleFileNameW(NULL, exePath, MAX_PATH);
    if (elen > 0 && elen < MAX_PATH) {
        LowerCopy(exePath, g_gameRootDir, MAX_PATH);
        // Strip exe filename.
        wchar_t* slash = wcsrchr(g_gameRootDir, L'\\');
        if (slash) slash[1] = L'\0';

        // Unreal Engine layout: <GameRoot>\<Project>\Binaries\Win64\Game.exe
        // Walk up past \<Project>\Binaries\ so Engine\Binaries\ThirdParty\ (Bink, CRI, etc.)
        // is also recognized as part of the game tree.
        wchar_t* bin = wcsstr(g_gameRootDir, L"\\binaries\\");
        if (bin && bin > g_gameRootDir + 3) {
            *bin = L'\0';
            wchar_t* parentSlash = wcsrchr(g_gameRootDir, L'\\');
            if (parentSlash && parentSlash > g_gameRootDir + 2) {
                parentSlash[1] = L'\0';
            } else {
                *bin = L'\\';
                bin[1] = L'\0';
            }
        }
        g_gameRootLen = wcslen(g_gameRootDir);
    }
}

static bool Install(HMODULE selfMod, bool scaleTickCount32 = false) {
    LARGE_INTEGER freq = {};
    if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
        g_qpcFreq = freq.QuadPart;
    }
    DetectImageAndPaths(selfMod);
    if (MH_Initialize() != MH_OK) return false;
    bool qpcOk = (MH_CreateHookApi(L"kernel32.dll", "QueryPerformanceCounter", (LPVOID)&Hook_Qpc, (LPVOID*)&fpQpc) == MH_OK);
    bool t64Ok = (MH_CreateHookApi(L"kernel32.dll", "GetTickCount64", (LPVOID)&Hook_Tick64, (LPVOID*)&fpTick64) == MH_OK);
    if (scaleTickCount32) {
        MH_CreateHookApi(L"kernel32.dll", "GetTickCount", (LPVOID)&Hook_Tick32, (LPVOID*)&fpTick32);
    }
    if (GetModuleHandleW(L"winmm.dll")) {
        MH_CreateHookApi(L"winmm.dll", "timeGetTime", (LPVOID)&Hook_TimeGetTime, (LPVOID*)&fpTimeGetTime);
    }
    if (MH_EnableHook(MH_ALL_HOOKS) == MH_OK) {
        g_qpcHooked.store(qpcOk, std::memory_order_relaxed);
        g_tickHooked.store(t64Ok, std::memory_order_relaxed);
        return qpcOk;
    }
    return false;
}

static void Shutdown(void) {
    MH_DisableHook(MH_ALL_HOOKS);
    MH_Uninitialize();
}

} // namespace ClockHook
