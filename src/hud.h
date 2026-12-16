#pragma once
#include <windows.h>
#include <gdiplus.h>
#include <stdio.h>

// Zero-asset GDI+ speed badge HUD (works identically on Windows 10/11 and Steam Deck Gamescope).
// - Pre-renders crisp rounded pill bitmaps ("1.5x" .. "4.0x") in two states:
//     * Audio speed-up ON:  cyan border + 3-bar vector waveform icon
//     * Audio speed-up OFF: warm amber border + muted bars (native 1.0x audio)
//   plus a 100% transparent blank DIB.
// - Maps g_hwndOSD ONCE per game window with SourceConstantAlpha=255 always (never toggles X11
//   map state or _NET_WM_WINDOW_OPACITY, preventing Gamescope from dropping KeyRelease events).
// - M4 fix: if a splash screen previously owned g_hwndOSD and closes (destroying the owned HUD),
//   automatically recreates g_hwndOSD and attaches to the new main game window.

namespace TurboHud {

static constexpr int kPillW = 112;
static constexpr int kPillH = 30;
static constexpr int kNumPresets = 12;

static HINSTANCE g_hInst = NULL;
static ULONG_PTR g_gdipToken = 0;
static HWND g_hwndOSD = NULL;
static HWND g_ownerHwnd = NULL;
static HBITMAP g_pillBmpsOn[kNumPresets] = {};
static HBITMAP g_pillBmpsOff[kNumPresets] = {};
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

static HBITMAP RenderSpeedPillBitmap(double speed, bool audioStretchOn) {
    using namespace Gdiplus;
    Bitmap bmp(kPillW, kPillH, PixelFormat32bppPARGB);
    Graphics g(&bmp);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    g.Clear(Color(0, 0, 0, 0));

    // Rounded pill background: cyan accent when audio stretch is ON, amber when audio is 1.0x native
    const REAL r = 10.0f;
    const REAL x = 1.0f, y = 1.0f, w = (REAL)kPillW - 2.0f, h = (REAL)kPillH - 2.0f;
    GraphicsPath path;
    path.AddArc(x, y, r * 2, r * 2, 180, 90);
    path.AddArc(x + w - r * 2, y, r * 2, r * 2, 270, 90);
    path.AddArc(x + w - r * 2, y + h - r * 2, r * 2, r * 2, 0, 90);
    path.AddArc(x, y + h - r * 2, r * 2, r * 2, 90, 90);
    path.CloseFigure();

    SolidBrush bgBrush(Color(215, 16, 20, 28));
    Color accent = audioStretchOn ? Color(235, 96, 195, 255) : Color(230, 240, 180, 80);
    Pen borderPen(accent, 1.5f);
    g.FillPath(&bgBrush, &path);
    g.DrawPath(&borderPen, &path);

    wchar_t label[32];
    int quarters = (int)(speed * 4.0 + 0.5);
    if ((quarters % 2) != 0) {
        swprintf(label, 32, L"%.2fx", speed);
    } else {
        swprintf(label, 32, L"%.1fx", speed);
    }

    FontFamily ff(L"Segoe UI");
    FontFamily* useFamily = ff.IsAvailable() ? &ff : (FontFamily*)FontFamily::GenericSansSerif();
    Font font(useFamily, 12.5f, FontStyleBold, UnitPoint);
    StringFormat fmt;
    fmt.SetAlignment(StringAlignmentCenter);
    fmt.SetLineAlignment(StringAlignmentCenter);
    RectF rect(4.0f, 0.0f, (REAL)kPillW - 26.0f, (REAL)kPillH);

    SolidBrush shadowBrush(Color(160, 0, 0, 0));
    RectF shadowRect(5.0f, 1.0f, (REAL)kPillW - 26.0f, (REAL)kPillH);
    g.DrawString(label, -1, &font, shadowRect, &fmt, &shadowBrush);

    SolidBrush textBrush(Color(255, 240, 248, 255));
    g.DrawString(label, -1, &font, rect, &fmt, &textBrush);

    // Font-independent 3-bar vector audio icon on the right side of the pill
    REAL bx = (REAL)kPillW - 22.0f;
    REAL cy = (REAL)kPillH * 0.5f;
    if (audioStretchOn) {
        SolidBrush barBrush(accent);
        g.FillRectangle(&barBrush, bx + 0.0f, cy - 3.5f, 2.5f, 7.0f);
        g.FillRectangle(&barBrush, bx + 4.5f, cy - 6.5f, 2.5f, 13.0f);
        g.FillRectangle(&barBrush, bx + 9.0f, cy - 4.5f, 2.5f, 9.0f);
    } else {
        SolidBrush dimBrush(Color(130, 180, 175, 160));
        g.FillRectangle(&dimBrush, bx + 0.0f, cy - 3.0f, 2.5f, 6.0f);
        g.FillRectangle(&dimBrush, bx + 4.5f, cy - 5.5f, 2.5f, 11.0f);
        g.FillRectangle(&dimBrush, bx + 9.0f, cy - 4.0f, 2.5f, 8.0f);
        Pen slashPen(accent, 1.6f);
        g.DrawLine(&slashPen, bx - 1.5f, cy + 6.5f, bx + 13.0f, cy - 6.5f);
    }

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
        g_pillBmpsOn[i] = RenderSpeedPillBitmap(presets[i], true);
        g_pillBmpsOff[i] = RenderSpeedPillBitmap(presets[i], false);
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

static void Render(HWND game, bool visible, int presetIdx, bool audioStretchOn) {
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
    HBITMAP pill = audioStretchOn ? g_pillBmpsOn[presetIdx] : g_pillBmpsOff[presetIdx];
    HBITMAP bmp = (visible && pill) ? pill : g_blankBmp;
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
        if (g_pillBmpsOn[i]) { DeleteObject(g_pillBmpsOn[i]); g_pillBmpsOn[i] = NULL; }
        if (g_pillBmpsOff[i]) { DeleteObject(g_pillBmpsOff[i]); g_pillBmpsOff[i] = NULL; }
    }
    if (g_gdipToken) { Gdiplus::GdiplusShutdown(g_gdipToken); g_gdipToken = 0; }
}

} // namespace TurboHud
