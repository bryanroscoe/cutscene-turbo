#pragma once
#include <windows.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <stdio.h>
#include <atomic>
#include "MinHook.h"
#include "wasapi_controller.h"
#include "clock_hook.h"

// Zero-pump-thread COM vtable hooks for WASAPI render streams.
// Works identically on native Windows 10/11 (AudioSes.dll) and Proton/Wine
// (mmdevapi.dll + winepulse.drv) with zero hardcoded RVAs, zero COM wrapper
// objects, zero event replacement, and 100% passthrough at 1.0x.

namespace WasapiHook {

static constexpr int kMaxStreams = 64;

struct StreamEntry {
    void* client = NULL;
    void* renderClient = NULL;
    void* audioClock = NULL;
    void* audioClock2 = NULL;
    HANDLE eventDup = NULL;
    std::atomic<uint64_t> clockFrequency{0};
    CRITICAL_SECTION streamLock;
    bool lockInit = false;
    bool active = false;
    bool isRender = false;
    WasapiStreamController ctrl;
};

static INIT_ONCE g_tableOnce = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_tableLock;
static SRWLOCK g_installLock = SRWLOCK_INIT;
static StreamEntry* g_entries[kMaxStreams] = {};
static std::atomic<AudioDspMode> g_dspMode{AudioDspMode::Signalsmith};
static std::atomic<bool> g_audioStretchEnabled{true};
static std::atomic<bool> g_hooksInstalled{false};
static std::atomic<int> g_renderStreamCount{0};
static std::atomic<uint64_t> g_lastInstallFailMs{0};

static inline void SetAudioStretchEnabled(bool enabled) {
    g_audioStretchEnabled.store(enabled, std::memory_order_release);
}
static inline bool IsAudioStretchEnabled() {
    return g_audioStretchEnabled.load(std::memory_order_acquire);
}

typedef ULONG   (STDMETHODCALLTYPE* PFN_Release)(IUnknown*);
typedef HRESULT (STDMETHODCALLTYPE* PFN_Initialize)(IAudioClient*, AUDCLNT_SHAREMODE, DWORD, REFERENCE_TIME, REFERENCE_TIME, const WAVEFORMATEX*, LPCGUID);
typedef HRESULT (STDMETHODCALLTYPE* PFN_GetBufferSize)(IAudioClient*, UINT32*);
typedef HRESULT (STDMETHODCALLTYPE* PFN_GetCurrentPadding)(IAudioClient*, UINT32*);
typedef HRESULT (STDMETHODCALLTYPE* PFN_GetDevicePeriod)(IAudioClient*, REFERENCE_TIME*, REFERENCE_TIME*);
typedef HRESULT (STDMETHODCALLTYPE* PFN_Stop)(IAudioClient*);
typedef HRESULT (STDMETHODCALLTYPE* PFN_Reset)(IAudioClient*);
typedef HRESULT (STDMETHODCALLTYPE* PFN_SetEventHandle)(IAudioClient*, HANDLE);
typedef HRESULT (STDMETHODCALLTYPE* PFN_GetService)(IAudioClient*, REFIID, void**);
typedef HRESULT (STDMETHODCALLTYPE* PFN_GetBuffer)(IAudioRenderClient*, UINT32, BYTE**);
typedef HRESULT (STDMETHODCALLTYPE* PFN_ReleaseBuffer)(IAudioRenderClient*, UINT32, DWORD);
typedef HRESULT (STDMETHODCALLTYPE* PFN_GetFrequency)(IAudioClock*, UINT64*);
typedef HRESULT (STDMETHODCALLTYPE* PFN_GetPosition)(IAudioClock*, UINT64*, UINT64*);
typedef HRESULT (STDMETHODCALLTYPE* PFN_GetDevicePosition)(IAudioClock2*, UINT64*, UINT64*);
typedef HRESULT (WINAPI* PFN_CoCreateInstance)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*);

static PFN_Release origClientRelease = NULL;
static PFN_Initialize origInitialize = NULL;
static PFN_GetBufferSize origGetBufferSize = NULL;
static PFN_GetCurrentPadding origGetCurrentPadding = NULL;
static PFN_GetDevicePeriod origGetDevicePeriod = NULL;
static PFN_Stop origStop = NULL;
static PFN_Reset origReset = NULL;
static PFN_SetEventHandle origSetEventHandle = NULL;
static PFN_GetService origGetService = NULL;
static PFN_GetBuffer origGetBuffer = NULL;
static PFN_ReleaseBuffer origReleaseBuffer = NULL;
static PFN_GetFrequency origGetFrequency = NULL;
static PFN_GetPosition origGetPosition = NULL;
static PFN_GetDevicePosition origGetDevicePosition = NULL;
static PFN_CoCreateInstance fpCoCreateInstance = NULL;

static BOOL CALLBACK InitTableLockCb(PINIT_ONCE, PVOID, PVOID*) {
    InitializeCriticalSection(&g_tableLock);
    return TRUE;
}

static inline void EnsureTableLock() {
    InitOnceExecuteOnce(&g_tableOnce, InitTableLockCb, NULL, NULL);
}

static void* PatchVtableSlot(void** vtable, size_t slot, void* replacement) {
    if (!vtable || !replacement) return NULL;
    if (vtable[slot] == replacement) return vtable[slot];
    DWORD oldProt = 0;
    if (!VirtualProtect(&vtable[slot], sizeof(void*), PAGE_EXECUTE_READWRITE, &oldProt))
        return NULL;
    void* prev = InterlockedExchangePointer(&vtable[slot], replacement);
    DWORD dummy = 0;
    VirtualProtect(&vtable[slot], sizeof(void*), oldProt, &dummy);
    return prev;
}

static SampleFormat ClassifyFormat(const WAVEFORMATEX* fmt) {
    if (!fmt) return SampleFormat::Unsupported;
    if (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT && fmt->wBitsPerSample == 32)
        return SampleFormat::Float32;
    if (fmt->wFormatTag == WAVE_FORMAT_PCM && fmt->wBitsPerSample == 16)
        return SampleFormat::Int16;
    if (fmt->wFormatTag == WAVE_FORMAT_PCM && fmt->wBitsPerSample == 32)
        return SampleFormat::Int32;
    if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && fmt->cbSize >= 22) {
        const WAVEFORMATEXTENSIBLE* ext = (const WAVEFORMATEXTENSIBLE*)fmt;
        static const GUID SUB_FLOAT = {0x00000003, 0x0000, 0x0010, {0x80,0x00,0x00,0xaa,0x00,0x38,0x9b,0x71}};
        static const GUID SUB_PCM   = {0x00000001, 0x0000, 0x0010, {0x80,0x00,0x00,0xaa,0x00,0x38,0x9b,0x71}};
        if (IsEqualGUID(ext->SubFormat, SUB_FLOAT) && fmt->wBitsPerSample == 32)
            return SampleFormat::Float32;
        if (IsEqualGUID(ext->SubFormat, SUB_PCM) && fmt->wBitsPerSample == 16)
            return SampleFormat::Int16;
        if (IsEqualGUID(ext->SubFormat, SUB_PCM) && fmt->wBitsPerSample == 32)
            return SampleFormat::Int32;
    }
    return SampleFormat::Unsupported;
}

static StreamEntry* FindByClientLocked(void* p) {
    for (int i = 0; i < kMaxStreams; ++i)
        if (g_entries[i] && g_entries[i]->active && g_entries[i]->client == p)
            return g_entries[i];
    return NULL;
}

static StreamEntry* FindByRenderLocked(void* p) {
    for (int i = 0; i < kMaxStreams; ++i)
        if (g_entries[i] && g_entries[i]->active && g_entries[i]->renderClient == p)
            return g_entries[i];
    return NULL;
}

static StreamEntry* FindByClockLocked(void* p) {
    for (int i = 0; i < kMaxStreams; ++i)
        if (g_entries[i] && g_entries[i]->active &&
            (g_entries[i]->audioClock == p || g_entries[i]->audioClock2 == p))
            return g_entries[i];
    return NULL;
}

// H3 fix: never hijack a live slot when the table is full; return NULL so
// overflow streams remain in safe native passthrough.
static StreamEntry* AllocOrReuseClientLocked(void* client) {
    StreamEntry* existing = FindByClientLocked(client);
    if (existing) return existing;
    for (int i = 0; i < kMaxStreams; ++i) {
        if (!g_entries[i]) {
            StreamEntry* e = new StreamEntry();
            InitializeCriticalSection(&e->streamLock);
            e->lockInit = true;
            e->client = client;
            e->active = true;
            g_entries[i] = e;
            return e;
        }
        if (!g_entries[i]->active) {
            g_entries[i]->client = client;
            g_entries[i]->active = true;
            return g_entries[i];
        }
    }
    return NULL;
}

static void ClearDuplicateServicePtrsLocked(StreamEntry* owner, void* ptr) {
    if (!ptr) return;
    for (int i = 0; i < kMaxStreams; ++i) {
        StreamEntry* e = g_entries[i];
        if (!e || e == owner) continue;
        if (e->renderClient == ptr) e->renderClient = NULL;
        if (e->audioClock == ptr) e->audioClock = NULL;
        if (e->audioClock2 == ptr) e->audioClock2 = NULL;
    }
}

static int CountRenderStreamsLocked() {
    int n = 0;
    for (int i = 0; i < kMaxStreams; ++i)
        if (g_entries[i] && g_entries[i]->active && g_entries[i]->isRender && g_entries[i]->renderClient)
            ++n;
    return n;
}

// H3 fix: release stream slot and close duplicated event handle when IAudioClient
// refcount hits 0. Lock order is always g_tableLock -> streamLock.
static ULONG STDMETHODCALLTYPE Hook_ClientRelease(IUnknown* self) {
    ULONG refs = origClientRelease(self);
    if (refs == 0) {
        HANDLE dupToClose = NULL;
        EnsureTableLock();
        EnterCriticalSection(&g_tableLock);
        StreamEntry* e = FindByClientLocked(self);
        if (e) {
            EnterCriticalSection(&e->streamLock);
            dupToClose = e->eventDup;
            e->eventDup = NULL;
            e->client = NULL;
            e->renderClient = NULL;
            e->audioClock = NULL;
            e->audioClock2 = NULL;
            e->isRender = false;
            e->active = false;
            e->clockFrequency.store(0, std::memory_order_relaxed);
            e->ctrl.ResetAll();
            LeaveCriticalSection(&e->streamLock);
            g_renderStreamCount.store(CountRenderStreamsLocked(), std::memory_order_relaxed);
        }
        LeaveCriticalSection(&g_tableLock);
        if (dupToClose) CloseHandle(dupToClose);
    }
    return refs;
}

static HRESULT STDMETHODCALLTYPE Hook_Initialize(
    IAudioClient* self, AUDCLNT_SHAREMODE shareMode, DWORD streamFlags,
    REFERENCE_TIME hnsBufDur, REFERENCE_TIME hnsPeriod,
    const WAVEFORMATEX* pFormat, LPCGUID sessionGuid)
{
    HRESULT hr = origInitialize(self, shareMode, streamFlags, hnsBufDur, hnsPeriod, pFormat, sessionGuid);
    if (FAILED(hr) || !pFormat) return hr;

    // Never wrap exclusive streams or loopback streams.
    bool eligible = (shareMode == AUDCLNT_SHAREMODE_SHARED)
                 && ((streamFlags & AUDCLNT_STREAMFLAGS_LOOPBACK) == 0)
                 && (pFormat->nChannels >= 1 && pFormat->nChannels <= AudioStretcher::kMaxChannels)
                 && (pFormat->nSamplesPerSec >= 8000 && pFormat->nSamplesPerSec <= 192000);
    SampleFormat fmt = eligible ? ClassifyFormat(pFormat) : SampleFormat::Unsupported;

    UINT32 bufFrames = 0;
    REFERENCE_TIME defPeriod = 0, minPeriod = 0;
    if (origGetBufferSize) origGetBufferSize(self, &bufFrames);
    if (origGetDevicePeriod) origGetDevicePeriod(self, &defPeriod, &minPeriod);
    uint32_t perFrames = (defPeriod > 0)
        ? (uint32_t)(((uint64_t)pFormat->nSamplesPerSec * (uint64_t)defPeriod) / 10000000ULL)
        : (pFormat->nSamplesPerSec / 100);
    if (perFrames == 0) perFrames = 480;
    if (bufFrames == 0) bufFrames = perFrames * 3;

    HANDLE dupToClose = NULL;
    EnsureTableLock();
    EnterCriticalSection(&g_tableLock);
    StreamEntry* e = AllocOrReuseClientLocked(self);
    if (e) {
        EnterCriticalSection(&e->streamLock);
        dupToClose = e->eventDup;
        e->eventDup = NULL;
        e->renderClient = NULL;
        e->audioClock = NULL;
        e->audioClock2 = NULL;
        e->clockFrequency.store(0, std::memory_order_relaxed);
        e->isRender = false; // Becomes true only when GetService(IID_IAudioRenderClient) succeeds!
        bool initOk = false;
        if (eligible && fmt != SampleFormat::Unsupported) {
            initOk = e->ctrl.Init(pFormat->nSamplesPerSec, pFormat->nChannels, fmt,
                                  pFormat->nBlockAlign, bufFrames, perFrames,
                                  g_dspMode.load(std::memory_order_relaxed));
        }
        if (!initOk) {
            e->ctrl.dspMode = AudioDspMode::Off;
            e->ctrl.ResetAll();
        }
        e->ctrl.hasEvent = false;
        LeaveCriticalSection(&e->streamLock);
    }
    LeaveCriticalSection(&g_tableLock);
    if (dupToClose) CloseHandle(dupToClose);
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_SetEventHandle(IAudioClient* self, HANDLE hEvent) {
    HRESULT hr = origSetEventHandle(self, hEvent);
    if (FAILED(hr)) return hr;

    HANDLE dupToClose = NULL;
    EnsureTableLock();
    EnterCriticalSection(&g_tableLock);
    StreamEntry* e = FindByClientLocked(self);
    if (e) {
        EnterCriticalSection(&e->streamLock);
        if (e->active && e->client == self) {
            dupToClose = e->eventDup;
            e->eventDup = NULL;
            if (hEvent) {
                HANDLE dup = NULL;
                if (DuplicateHandle(GetCurrentProcess(), hEvent, GetCurrentProcess(), &dup,
                                    EVENT_MODIFY_STATE, FALSE, 0)) {
                    e->eventDup = dup;
                    e->ctrl.hasEvent = true;
                } else {
                    e->ctrl.hasEvent = false;
                }
            } else {
                e->ctrl.hasEvent = false;
            }
        }
        LeaveCriticalSection(&e->streamLock);
    }
    LeaveCriticalSection(&g_tableLock);
    if (dupToClose) CloseHandle(dupToClose);
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_Stop(IAudioClient* self) {
    HRESULT hr = origStop(self);
    EnsureTableLock();
    EnterCriticalSection(&g_tableLock);
    StreamEntry* e = FindByClientLocked(self);
    if (e) {
        EnterCriticalSection(&e->streamLock);
        if (e->active && e->client == self) e->ctrl.OnStop();
        LeaveCriticalSection(&e->streamLock);
    }
    LeaveCriticalSection(&g_tableLock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_Reset(IAudioClient* self) {
    HRESULT hr = origReset(self);
    EnsureTableLock();
    EnterCriticalSection(&g_tableLock);
    StreamEntry* e = FindByClientLocked(self);
    if (e) {
        EnterCriticalSection(&e->streamLock);
        if (e->active && e->client == self) e->ctrl.OnReset();
        LeaveCriticalSection(&e->streamLock);
    }
    LeaveCriticalSection(&g_tableLock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_GetPosition(IAudioClock* self, UINT64* pos, UINT64* qpc) {
    HRESULT hr = origGetPosition(self, pos, qpc);
    if (FAILED(hr) || !pos) return hr;

    EnsureTableLock();
    EnterCriticalSection(&g_tableLock);
    StreamEntry* e = FindByClockLocked(self);
    bool shouldTranslate = (e && e->active && e->isRender && e->ctrl.everStretched.load(std::memory_order_acquire));
    LeaveCriticalSection(&g_tableLock);

    if (shouldTranslate) {
        UINT64 freq = e->clockFrequency.load(std::memory_order_relaxed);
        if (freq == 0 && origGetFrequency) {
            if (SUCCEEDED(origGetFrequency(self, &freq)) && freq > 0) {
                e->clockFrequency.store(freq, std::memory_order_relaxed);
            }
        }
        if (freq > 0) {
            *pos = e->ctrl.TranslateClockPosition(*pos, freq);
        }
        if (qpc && ClockHook::IsGameCaller(__builtin_return_address(0))) {
            *qpc = e->ctrl.TranslateClockQpc(ClockHook::TranslateRealHnsToVirtual(*qpc));
        }
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_GetDevicePosition(IAudioClock2* self, UINT64* devPos, UINT64* qpc) {
    HRESULT hr = origGetDevicePosition(self, devPos, qpc);
    if (FAILED(hr) || !devPos) return hr;

    EnsureTableLock();
    EnterCriticalSection(&g_tableLock);
    StreamEntry* e = FindByClockLocked(self);
    bool shouldTranslate = (e && e->active && e->isRender && e->ctrl.everStretched.load(std::memory_order_acquire));
    uint32_t sr = shouldTranslate ? e->ctrl.sampleRate : 0;
    LeaveCriticalSection(&g_tableLock);

    if (shouldTranslate && sr > 0) {
        // IAudioClock2::GetDevicePosition is always in device frames (freq = sampleRate).
        *devPos = e->ctrl.TranslateClockPosition(*devPos, sr);
        if (qpc && ClockHook::IsGameCaller(__builtin_return_address(0))) {
            *qpc = e->ctrl.TranslateClockQpc(ClockHook::TranslateRealHnsToVirtual(*qpc));
        }
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_GetBuffer(IAudioRenderClient* self, UINT32 numFrames, BYTE** ppData) {
    HRESULT hr = origGetBuffer(self, numFrames, ppData);
    if (FAILED(hr) || !ppData || !*ppData) return hr;

    EnsureTableLock();
    EnterCriticalSection(&g_tableLock);
    StreamEntry* e = FindByRenderLocked(self);
    if (e && e->isRender) {
        EnterCriticalSection(&e->streamLock);
        if (e->active && e->renderClient == self) {
            e->ctrl.OnGetBuffer(numFrames, *ppData);
        }
        LeaveCriticalSection(&e->streamLock);
    }
    LeaveCriticalSection(&g_tableLock);
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_ReleaseBuffer(IAudioRenderClient* self, UINT32 numFrames, DWORD flags) {
    // H6 fix + live audio-stretch toggle: bypass stretching if QPC hook is inactive
    // OR the user toggled audio speed-up OFF (F4 / L5).
    double speed = (ClockHook::g_qpcHooked.load(std::memory_order_relaxed) &&
                    g_audioStretchEnabled.load(std::memory_order_relaxed))
        ? ClockHook::GetActiveSpeed()
        : 1.0;

    EnsureTableLock();
    EnterCriticalSection(&g_tableLock);
    StreamEntry* e = FindByRenderLocked(self);
    LeaveCriticalSection(&g_tableLock);

    if (!e) return origReleaseBuffer(self, numFrames, flags);

    HANDLE eventToSignal = NULL;
    EnterCriticalSection(&e->streamLock);
    if (!e->active || !e->isRender || e->renderClient != self) {
        LeaveCriticalSection(&e->streamLock);
        return origReleaseBuffer(self, numFrames, flags);
    }

    IAudioClient* client = (IAudioClient*)e->client;
    HANDLE dup = e->eventDup;
    uint64_t nowUs = ClockHook::RealMicros();

    HRESULT hr = (HRESULT)e->ctrl.OnReleaseBuffer(
        numFrames, flags, speed, nowUs,
        [self](uint32_t commitFrames, uint32_t outFlags) -> int32_t {
            return (int32_t)origReleaseBuffer(self, commitFrames, outFlags);
        },
        [client](uint32_t* outPad) -> int32_t {
            if (!client || !origGetCurrentPadding) return (int32_t)E_FAIL;
            UINT32 p = 0;
            HRESULT phr = origGetCurrentPadding(client, &p);
            if (SUCCEEDED(phr) && outPad) *outPad = p;
            return (int32_t)phr;
        },
        [&eventToSignal, dup]() {
            eventToSignal = dup;
        }
    );
    LeaveCriticalSection(&e->streamLock);

    // Always call SetEvent outside streamLock!
    if (eventToSignal) {
        SetEvent(eventToSignal);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_GetService(IAudioClient* self, REFIID riid, void** ppv) {
    HRESULT hr = origGetService(self, riid, ppv);
    if (FAILED(hr) || !ppv || !*ppv) return hr;

    static const GUID IID_IAudioRenderClient_L = {0xf294acfc, 0x3146, 0x4483, {0xa7,0xbf,0xad,0xdc,0xa7,0xc2,0x60,0xe2}};
    static const GUID IID_IAudioClock_L        = {0xcd63314f, 0x3fba, 0x4a1b, {0x81,0x2c,0xef,0x96,0x35,0x87,0x28,0xe7}};
    static const GUID IID_IAudioClock2_L       = {0x6f49ff73, 0x6727, 0x49ac, {0xa0,0x08,0xd9,0x8c,0xf5,0xe7,0x00,0x48}};

    if (IsEqualIID(riid, IID_IAudioRenderClient_L)) {
        EnsureTableLock();
        EnterCriticalSection(&g_tableLock);
        StreamEntry* e = FindByClientLocked(self);
        if (e) {
            ClearDuplicateServicePtrsLocked(e, *ppv);
            e->renderClient = *ppv;
            e->isRender = true;
            g_renderStreamCount.store(CountRenderStreamsLocked(), std::memory_order_relaxed);
        }
        LeaveCriticalSection(&g_tableLock);
    } else if (IsEqualIID(riid, IID_IAudioClock_L)) {
        EnsureTableLock();
        EnterCriticalSection(&g_tableLock);
        StreamEntry* e = FindByClientLocked(self);
        if (e) {
            ClearDuplicateServicePtrsLocked(e, *ppv);
            e->audioClock = *ppv;
        }
        LeaveCriticalSection(&g_tableLock);
    } else if (IsEqualIID(riid, IID_IAudioClock2_L)) {
        EnsureTableLock();
        EnterCriticalSection(&g_tableLock);
        StreamEntry* e = FindByClientLocked(self);
        if (e) {
            ClearDuplicateServicePtrsLocked(e, *ppv);
            e->audioClock2 = *ppv;
        }
        LeaveCriticalSection(&g_tableLock);
    }
    return hr;
}

static bool Install(AudioDspMode mode);

// H4 fix: intercept the game's first CoCreateInstance(CLSID_MMDeviceEnumerator)
// so WASAPI vtable hooks are guaranteed installed BEFORE the game can create
// an IAudioClient, and automatically retried if no audio device existed at boot.
static HRESULT WINAPI Hook_CoCreateInstance(
    REFCLSID rclsid, LPUNKNOWN pUnkOuter, DWORD dwClsContext, REFIID riid, LPVOID* ppv)
{
    static const GUID CLSID_MMDevEnum_L = {0xbcde0395, 0xe52f, 0x467c, {0x8e,0x3d,0xc4,0x57,0x92,0x91,0x69,0x2e}};
    if (IsEqualCLSID(rclsid, CLSID_MMDevEnum_L) &&
        !g_hooksInstalled.load(std::memory_order_acquire) &&
        g_dspMode.load(std::memory_order_relaxed) != AudioDspMode::Off)
    {
        uint64_t nowMs = ClockHook::RealTick64();
        uint64_t lastFail = g_lastInstallFailMs.load(std::memory_order_relaxed);
        if (lastFail == 0 || (nowMs - lastFail) >= 1000ULL) {
            Install(g_dspMode.load(std::memory_order_relaxed));
        }
    }
    return fpCoCreateInstance
        ? fpCoCreateInstance(rclsid, pUnkOuter, dwClsContext, riid, ppv)
        : CoCreateInstance(rclsid, pUnkOuter, dwClsContext, riid, ppv);
}

static bool InstallCoCreateHook(AudioDspMode mode) {
    g_dspMode.store(mode, std::memory_order_relaxed);
    EnsureTableLock();
    if (mode == AudioDspMode::Off) return false;
    if (fpCoCreateInstance) return true;
    // Load ole32 if not yet loaded so CoCreateInstance can be hooked before the game calls it.
    if (!GetModuleHandleW(L"ole32.dll")) LoadLibraryW(L"ole32.dll");
    if (MH_CreateHookApi(L"ole32.dll", "CoCreateInstance", (LPVOID)&Hook_CoCreateInstance, (LPVOID*)&fpCoCreateInstance) == MH_OK) {
        MH_EnableHook(MH_ALL_HOOKS);
        return true;
    }
    return false;
}

// Discover live COM vtables on both Windows 10/11 (AudioSes) and Proton/Wine (mmdevapi)
// by creating one temporary default render client, patching its static vtable slots,
// and releasing the temporary objects immediately. Serialized by g_installLock.
static bool Install(AudioDspMode mode) {
    g_dspMode.store(mode, std::memory_order_relaxed);
    if (mode == AudioDspMode::Off) return false;
    if (g_hooksInstalled.load(std::memory_order_acquire)) return true;

    EnsureTableLock();

    AcquireSRWLockExclusive(&g_installLock);
    if (g_hooksInstalled.load(std::memory_order_acquire)) {
        ReleaseSRWLockExclusive(&g_installLock);
        return true;
    }

    HRESULT coHr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    bool needUninit = SUCCEEDED(coHr);

    static const GUID CLSID_MMDevEnum_L       = {0xbcde0395, 0xe52f, 0x467c, {0x8e,0x3d,0xc4,0x57,0x92,0x91,0x69,0x2e}};
    static const GUID IID_IMMDevEnum_L        = {0xa95664d2, 0x9614, 0x4f35, {0xa7,0x46,0xde,0x8d,0xb6,0x36,0x17,0xe6}};
    static const GUID IID_IAudioClient_L      = {0x1cb9ad4c, 0xdbfa, 0x4c32, {0xb1,0x78,0xc2,0xf5,0x68,0xa7,0x03,0xb2}};
    static const GUID IID_IAudioRenderClient_L= {0xf294acfc, 0x3146, 0x4483, {0xa7,0xbf,0xad,0xdc,0xa7,0xc2,0x60,0xe2}};
    static const GUID IID_IAudioClock_L       = {0xcd63314f, 0x3fba, 0x4a1b, {0x81,0x2c,0xef,0x96,0x35,0x87,0x28,0xe7}};
    static const GUID IID_IAudioClock2_L      = {0x6f49ff73, 0x6727, 0x49ac, {0xa0,0x08,0xd9,0x8c,0xf5,0xe7,0x00,0x48}};

    IMMDeviceEnumerator* enumerator = NULL;
    IMMDevice* device = NULL;
    IAudioClient* client = NULL;
    IAudioRenderClient* render = NULL;
    IAudioClock* clock = NULL;
    IAudioClock2* clock2 = NULL;
    WAVEFORMATEX* mixFmt = NULL;
    bool ok = false;

    HRESULT enumHr = fpCoCreateInstance
        ? fpCoCreateInstance(CLSID_MMDevEnum_L, NULL, CLSCTX_ALL, IID_IMMDevEnum_L, (void**)&enumerator)
        : CoCreateInstance(CLSID_MMDevEnum_L, NULL, CLSCTX_ALL, IID_IMMDevEnum_L, (void**)&enumerator);

    if (SUCCEEDED(enumHr) && enumerator) {
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) && device) {
            if (SUCCEEDED(device->Activate(IID_IAudioClient_L, CLSCTX_ALL, NULL, (void**)&client)) && client) {
                if (SUCCEEDED(client->GetMixFormat(&mixFmt)) && mixFmt) {
                    if (SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 0, mixFmt, NULL))) {
                        client->GetService(IID_IAudioRenderClient_L, (void**)&render);
                        client->GetService(IID_IAudioClock_L, (void**)&clock);
                        if (clock) clock->QueryInterface(IID_IAudioClock2_L, (void**)&clock2);

                        if (render) {
                            void** acVt = *(void***)client;
                            origClientRelease     = (PFN_Release)acVt[2];
                            origInitialize        = (PFN_Initialize)acVt[3];
                            origGetBufferSize     = (PFN_GetBufferSize)acVt[4];
                            origGetCurrentPadding = (PFN_GetCurrentPadding)acVt[6];
                            origGetDevicePeriod   = (PFN_GetDevicePeriod)acVt[9];
                            origStop              = (PFN_Stop)acVt[11];
                            origReset             = (PFN_Reset)acVt[12];
                            origSetEventHandle    = (PFN_SetEventHandle)acVt[13];
                            origGetService        = (PFN_GetService)acVt[14];

                            void** rcVt = *(void***)render;
                            origGetBuffer         = (PFN_GetBuffer)rcVt[3];
                            origReleaseBuffer     = (PFN_ReleaseBuffer)rcVt[4];

                            if (clock) {
                                void** clkVt = *(void***)clock;
                                origGetFrequency = (PFN_GetFrequency)clkVt[3];
                                origGetPosition  = (PFN_GetPosition)clkVt[4];
                            }
                            if (clock2) {
                                void** clk2Vt = *(void***)clock2;
                                origGetDevicePosition = (PFN_GetDevicePosition)clk2Vt[3];
                            }

                            // Ensure all orig* pointers are globally visible BEFORE any vtable slot is patched.
                            std::atomic_thread_fence(std::memory_order_release);

                            bool acOk = PatchVtableSlot(acVt, 2,  (void*)&Hook_ClientRelease) != NULL
                                     && PatchVtableSlot(acVt, 3,  (void*)&Hook_Initialize) != NULL
                                     && PatchVtableSlot(acVt, 11, (void*)&Hook_Stop) != NULL
                                     && PatchVtableSlot(acVt, 12, (void*)&Hook_Reset) != NULL
                                     && PatchVtableSlot(acVt, 13, (void*)&Hook_SetEventHandle) != NULL
                                     && PatchVtableSlot(acVt, 14, (void*)&Hook_GetService) != NULL;
                            bool rcOk = PatchVtableSlot(rcVt, 3,  (void*)&Hook_GetBuffer) != NULL
                                     && PatchVtableSlot(rcVt, 4,  (void*)&Hook_ReleaseBuffer) != NULL;
                            if (clock) {
                                void** clkVt = *(void***)clock;
                                PatchVtableSlot(clkVt, 4, (void*)&Hook_GetPosition);
                            }
                            if (clock2) {
                                void** clk2Vt = *(void***)clock2;
                                PatchVtableSlot(clk2Vt, 3, (void*)&Hook_GetDevicePosition);
                            }

                            ok = acOk && rcOk;
                            g_hooksInstalled.store(ok, std::memory_order_release);
                        }
                    }
                    CoTaskMemFree(mixFmt);
                }
            }
        }
    }

    if (!ok) {
        g_lastInstallFailMs.store(ClockHook::RealTick64(), std::memory_order_relaxed);
    }

    if (clock2) clock2->Release();
    if (clock) clock->Release();
    if (render) render->Release();
    if (client) client->Release();
    if (device) device->Release();
    if (enumerator) enumerator->Release();
    if (needUninit) CoUninitialize();
    ReleaseSRWLockExclusive(&g_installLock);
    return ok;
}

struct AudioTelemetry {
    bool hooked = false;
    int renderStreams = 0;
    uint64_t appFrames = 0;
    uint64_t devFrames = 0;
    uint32_t extraWakes = 0;
    uint32_t autoBypasses = 0;
    uint32_t deviceErrors = 0;
    char streamsSummary[256] = {};
};

static AudioTelemetry GetTelemetry() {
    AudioTelemetry t;
    t.hooked = g_hooksInstalled.load(std::memory_order_relaxed);
    t.renderStreams = g_renderStreamCount.load(std::memory_order_relaxed);
    EnsureTableLock();
    EnterCriticalSection(&g_tableLock);
    size_t off = 0;
    int idx = 0;
    for (int i = 0; i < kMaxStreams; ++i) {
        StreamEntry* e = g_entries[i];
        if (e && e->active && e->isRender) {
            uint64_t af = e->ctrl.appFramesWritten.load(std::memory_order_relaxed);
            uint64_t df = e->ctrl.devFramesCommitted.load(std::memory_order_relaxed);
            t.appFrames    += af;
            t.devFrames    += df;
            t.extraWakes   += e->ctrl.extraWakesSent.load(std::memory_order_relaxed);
            t.autoBypasses += e->ctrl.autoBypassEvents.load(std::memory_order_relaxed);
            t.deviceErrors += e->ctrl.deviceErrorEvents.load(std::memory_order_relaxed);
            if (off + 48 < sizeof(t.streamsSummary)) {
                int w = snprintf(t.streamsSummary + off, sizeof(t.streamsSummary) - off,
                                 "%ss%d:%uch@%uHz(app=%llu)",
                                 idx > 0 ? ";" : "", idx,
                                 e->ctrl.channels, e->ctrl.sampleRate,
                                 (unsigned long long)af);
                if (w > 0) off += (size_t)w;
            }
            ++idx;
        }
    }
    LeaveCriticalSection(&g_tableLock);
    return t;
}

} // namespace WasapiHook
