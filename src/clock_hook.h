#pragma once
#include <windows.h>
#include <stdint.h>
#include <atomic>
#include "MinHook.h"

// Game-scoped monotonic clock hooks shared in lockstep with WASAPI audio stretch.
// Only direct callers inside the game executable image see accelerated virtual
// time; Windows/Wine window management, input, and audio service clocks stay real.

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

static SRWLOCK g_lock = SRWLOCK_INIT;
static std::atomic<double> g_activeSpeed{1.0};
static LARGE_INTEGER g_lastRealQpc = {};
static LARGE_INTEGER g_baseVirtualQpc = {};
static ULONGLONG g_lastRealTick = 0;
static ULONGLONG g_baseVirtualTick = 0;
static bool g_initialized = false;

static std::atomic<bool> g_qpcHooked{false};
static std::atomic<bool> g_tickHooked{false};

static inline bool IsGameCaller(void* retAddr) {
    uintptr_t a = (uintptr_t)retAddr;
    return g_gameEnd > g_gameStart && a >= g_gameStart && a < g_gameEnd;
}

static inline BOOL RealQpc(LARGE_INTEGER* out) {
    return fpQpc ? fpQpc(out) : QueryPerformanceCounter(out);
}

static inline ULONGLONG RealTick64(void) {
    return fpTick64 ? fpTick64() : GetTickCount64();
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

static void DetectGameImageBounds(void) {
    HMODULE game = GetModuleHandleW(NULL);
    if (!game) return;
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)game;
    if (dos->e_magic == IMAGE_DOS_SIGNATURE && dos->e_lfanew > 0 && dos->e_lfanew < 0x100000) {
        IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)((BYTE*)game + dos->e_lfanew);
        if (nt->Signature == IMAGE_NT_SIGNATURE && nt->OptionalHeader.SizeOfImage > 0) {
            g_gameStart = (uintptr_t)game;
            g_gameEnd = g_gameStart + nt->OptionalHeader.SizeOfImage;
        }
    }
}

static bool Install(void) {
    DetectGameImageBounds();
    if (MH_Initialize() != MH_OK) return false;
    bool qpcOk = (MH_CreateHookApi(L"kernel32.dll", "QueryPerformanceCounter", (LPVOID)&Hook_Qpc, (LPVOID*)&fpQpc) == MH_OK);
    bool t64Ok = (MH_CreateHookApi(L"kernel32.dll", "GetTickCount64", (LPVOID)&Hook_Tick64, (LPVOID*)&fpTick64) == MH_OK);
    MH_CreateHookApi(L"kernel32.dll", "GetTickCount", (LPVOID)&Hook_Tick32, (LPVOID*)&fpTick32);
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
