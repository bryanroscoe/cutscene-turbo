#pragma once
#include <windows.h>
#include <gdiplus.h>
#include <stdio.h>

// Zero-asset GDI+ speed badge HUD (works identically on Windows 10/11 and Steam Deck Gamescope).
// - Pre-renders crisp rounded pill bitmaps ("1.5x" .. "4.0x") plus a 100% transparent blank DIB.
// - Maps g_hwndOSD ONCE per game window with SourceConstantAlpha=255 always (never toggles X11
//   map state or _NET_WM_WINDOW_OPACITY, preventing Gamescope from dropping KeyRelease events).
// - M4 fix: if a splash screen previously owned g_hwndOSD and closes (destroying the owned HUD),
//   automatically recreates g_hwndOSD and attaches to the new main game window.

namespace TurboHud {

static constexpr int kPillW = 92;
static constexpr int kPillH = 30;
static constexpr int kNumPresets = 6;

static HINSTANCE g_hInst = NULL;
static ULONG_PTR g_gdipToken = 0;
static HWND g_hwndOSD = NULL;
static HWND g_ownerHwnd = NULL;
static HBITMAP g_pillBmps[kNumPresets] = {};
static HBITMAP g_blankBmp = NULL;
static bool g_shownOnce = false;

static HBITMAP CreateTransparentDIB(int w, int h, void** outBits) {
    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = NULL;
    HDC scr = GetDC(NULL);
    HBITMAP bmp = CreateDIBSection(scr, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (bits) memset(bits, 0, (size_t)w * (size_t)h * 4);
    ReleaseDC(NULL, scr);
    if (outBits) *outBits = bits;
    return bmp;
}

static HBITMAP RenderSpeedPillBitmap(double speed) {
    using namespace Gdiplus;
    Bitmap bmp(kPillW, kPillH, PixelFormat32bppPARGB);
    Graphics g(&bmp);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    g.Clear(Color(0, 0, 0, 0));

    // Rounded pill background (semi-transparent dark slate with subtle cyan border)
    const REAL r = 10.0f;
    const REAL x = 1.0f, y = 1.0f, w = (REAL)kPillW - 2.0f, h = (REAL)kPillH - 2.0f;
    GraphicsPath path;
    path.AddArc(x, y, r * 2, r * 2, 180, 90);
    path.AddArc(x + w - r * 2, y, r * 2, r * 2, 270, 90);
    path.AddArc(x + w - r * 2, y + h - r * 2, r * 2, r * 2, 0, 90);
    path.AddArc(x, y + h - r * 2, r * 2, r * 2, 90, 90);
    path.CloseFigure();

    SolidBrush bgBrush(Color(215, 16, 20, 28));
    Pen borderPen(Color(230, 96, 195, 255), 1.5f);
    g.FillPath(&bgBrush, &path);
    g.DrawPath(&borderPen, &path);

    wchar_t label[32];
    swprintf(label, 32, L"%.1fx", speed);

    FontFamily ff(L"Segoe UI");
    FontFamily* useFamily = ff.IsAvailable() ? &ff : (FontFamily*)FontFamily::GenericSansSerif();
    Font font(useFamily, 13.0f, FontStyleBold, UnitPoint);
    StringFormat fmt;
    fmt.SetAlignment(StringAlignmentCenter);
    fmt.SetLineAlignment(StringAlignmentCenter);
    RectF rect(0.0f, 0.0f, (REAL)kPillW, (REAL)kPillH);

    SolidBrush shadowBrush(Color(160, 0, 0, 0));
    RectF shadowRect(1.0f, 1.0f, (REAL)kPillW, (REAL)kPillH);
    g.DrawString(label, -1, &font, shadowRect, &fmt, &shadowBrush);

    SolidBrush textBrush(Color(255, 240, 248, 255));
    g.DrawString(label, -1, &font, rect, &fmt, &textBrush);

    HBITMAP hBmp = NULL;
    bmp.GetHBITMAP(Color(0, 0, 0, 0), &hBmp);
    return hBmp;
}

static LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    if (uMsg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (uMsg == WM_NCDESTROY && hwnd == g_hwndOSD) {
        g_hwndOSD = NULL;
        g_ownerHwnd = NULL;
        g_shownOnce = false;
    }
    return DefWindowProcW(hwnd, uMsg, wParam, lParam);
}

static bool CreateOverlayWindow() {
    if (g_hwndOSD && IsWindow(g_hwndOSD)) return true;
    g_hwndOSD = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        L"CutsceneTurboOSD", L"", WS_POPUP,
        0, 0, kPillW, kPillH,
        NULL, NULL, g_hInst, NULL
    );
    g_ownerHwnd = NULL;
    g_shownOnce = false;
    return g_hwndOSD != NULL;
}

static void Init(HINSTANCE hMod, const double* presets) {
    g_hInst = hMod;
    Gdiplus::GdiplusStartupInput input;
    Gdiplus::GdiplusStartup(&g_gdipToken, &input, NULL);

    g_blankBmp = CreateTransparentDIB(kPillW, kPillH, NULL);
    for (int i = 0; i < kNumPresets; ++i) {
        g_pillBmps[i] = RenderSpeedPillBitmap(presets[i]);
    }

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.lpfnWndProc = OverlayWndProc;
    wc.hInstance = hMod;
    wc.lpszClassName = L"CutsceneTurboOSD";
    RegisterClassExW(&wc);

    CreateOverlayWindow();
}

static bool NeedsRecreate(HWND game) {
    if (!g_hwndOSD || !IsWindow(g_hwndOSD)) return true;
    if (g_ownerHwnd && !IsWindow(g_ownerHwnd)) return true;
    if (g_shownOnce && game && IsWindow(game) && g_ownerHwnd && game != g_ownerHwnd && !IsWindowVisible(g_ownerHwnd))
        return true;
    return false;
}

static void Render(HWND game, bool visible, int presetIdx) {
    if (NeedsRecreate(game)) {
        if (g_hwndOSD && IsWindow(g_hwndOSD)) {
            DestroyWindow(g_hwndOSD);
        }
        g_hwndOSD = NULL;
        g_ownerHwnd = NULL;
        g_shownOnce = false;
        if (!CreateOverlayWindow()) return;
    }

    if (presetIdx < 0 || presetIdx >= kNumPresets) presetIdx = 0;
    HBITMAP bmp = (visible && g_pillBmps[presetIdx]) ? g_pillBmps[presetIdx] : g_blankBmp;
    if (!bmp) return;

    if (!g_shownOnce && game && IsWindow(game)) {
        SetWindowLongPtrW(g_hwndOSD, GWLP_HWNDPARENT, (LONG_PTR)game);
        g_ownerHwnd = game;
    }

    POINT pt = {0, 0};
    int cw = GetSystemMetrics(SM_CXSCREEN);
    int ch = GetSystemMetrics(SM_CYSCREEN);
    if (game && IsWindow(game)) {
        RECT rc = {};
        GetClientRect(game, &rc);
        pt.x = rc.left;
        pt.y = rc.top;
        ClientToScreen(game, &pt);
        int w = rc.right - rc.left;
        int h = rc.bottom - rc.top;
        if (w > 400 && h > 300) { cw = w; ch = h; }
    }

    int x = pt.x + cw - kPillW - 16;
    int y = pt.y + 16;
    HDC scr = GetDC(NULL);
    HDC mem = CreateCompatibleDC(scr);
    HGDIOBJ old = SelectObject(mem, bmp);
    BLENDFUNCTION blend = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    POINT origin = {0, 0}, dest = {x, y};
    SIZE sz = {kPillW, kPillH};
    BOOL ok = UpdateLayeredWindow(g_hwndOSD, scr, &dest, &sz, mem, &origin, 0, &blend, ULW_ALPHA);
    SelectObject(mem, old);
    DeleteDC(mem);
    ReleaseDC(NULL, scr);

    if (ok && !g_shownOnce) {
        SetWindowPos(g_hwndOSD, HWND_TOPMOST, x, y, kPillW, kPillH, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        g_shownOnce = true;
    }
}

static void Destroy() {
    if (g_hwndOSD && IsWindow(g_hwndOSD)) { DestroyWindow(g_hwndOSD); }
    g_hwndOSD = NULL;
    g_ownerHwnd = NULL;
    g_shownOnce = false;
    if (g_blankBmp) { DeleteObject(g_blankBmp); g_blankBmp = NULL; }
    for (int i = 0; i < kNumPresets; ++i) {
        if (g_pillBmps[i]) { DeleteObject(g_pillBmps[i]); g_pillBmps[i] = NULL; }
    }
    if (g_gdipToken) { Gdiplus::GdiplusShutdown(g_gdipToken); g_gdipToken = 0; }
}

} // namespace TurboHud
