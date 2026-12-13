#include "app.h"
#include <wtypes.h>
#include <gdiplus.h>
#include <algorithm>
#include <cmath>

using namespace Gdiplus;

static const int HUD_W = 272;
static const int HUD_H = 168;

static HWND g_hudHwnd = nullptr;
static bool g_hudDirty = true;
static bool g_hudDragging = false;
static POINT g_hudDragCur{0, 0};
static POINT g_hudDragWin{0, 0};

// DIB surface for UpdateLayeredWindow
static HDC g_hudDC = nullptr;
static HBITMAP g_hudBmp = nullptr;
static void* g_hudBits = nullptr;
static int g_hudBmpW = 0, g_hudBmpH = 0;

// ================= helpers =================
static Color HudFromU32(uint32_t c, BYTE alpha) {
    return Color(alpha, (BYTE)((c >> 16) & 0xFF), (BYTE)((c >> 8) & 0xFF), (BYTE)(c & 0xFF));
}

static GraphicsPath* HudRoundPath(const RectF& r, REAL rad) {
    REAL rr = std::min(rad, std::min(r.Width, r.Height) / 2.f);
    if (rr < 0.5f) rr = 0.5f;
    REAL d = rr * 2.f;
    auto* p = new GraphicsPath();
    p->AddArc(RectF(r.X, r.Y, d, d), 180, 90);
    p->AddArc(RectF(r.X + r.Width - d, r.Y, d, d), 270, 90);
    p->AddArc(RectF(r.X + r.Width - d, r.Y + r.Height - d, d, d), 0, 90);
    p->AddArc(RectF(r.X, r.Y + r.Height - d, d, d), 90, 90);
    p->CloseFigure();
    return p;
}

static void HudFillRound(Graphics* g, const RectF& r, REAL rad, const Color& c) {
    auto* p = HudRoundPath(r, rad);
    SolidBrush b(c);
    g->FillPath(&b, p);
    delete p;
}

static void HudStrokeRound(Graphics* g, const RectF& r, REAL rad, const Color& c, REAL w = 1.0f) {
    auto* p = HudRoundPath(r, rad);
    Pen pen(c, w);
    g->DrawPath(&pen, p);
    delete p;
}

static void HudText(Graphics* g, const std::wstring& s, const Font& f, const Color& c,
                    const RectF& r, int align = 1) {
    SolidBrush b(c);
    StringFormat sf;
    sf.SetAlignment(align == 1 ? StringAlignmentCenter : (align == 2 ? StringAlignmentFar : StringAlignmentNear));
    sf.SetLineAlignment(StringAlignmentCenter);
    sf.SetTrimming(StringTrimmingEllipsisCharacter);
    g->DrawString(s.c_str(), -1, &f, r, &sf, &b);
}

// ================= window management =================
static LRESULT CALLBACK HudWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_SETCURSOR:
            SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
            return TRUE;
        case WM_LBUTTONDOWN:
            g_hudDragging = true;
            SetCapture(h);
            GetCursorPos(&g_hudDragCur);
            g_hudDragWin.x = g_settings.hudX;
            g_hudDragWin.y = g_settings.hudY;
            return 0;
        case WM_MOUSEMOVE:
            if (g_hudDragging) {
                POINT c;
                GetCursorPos(&c);
                g_settings.hudX = g_hudDragWin.x + (c.x - g_hudDragCur.x);
                g_settings.hudY = g_hudDragWin.y + (c.y - g_hudDragCur.y);
                SetWindowPos(h, HWND_TOPMOST, g_settings.hudX, g_settings.hudY, 0, 0,
                             SWP_NOSIZE | SWP_NOACTIVATE);
                return 0;
            }
            break;
        case WM_LBUTTONUP:
            if (g_hudDragging) {
                g_hudDragging = false;
                ReleaseCapture();
                g_dirty = true;
                SaveAll();
                return 0;
            }
            break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void HudInit() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = HudWndProc;
    wc.hInstance = g_hInst;
    wc.lpszClassName = L"KeyMouseHud";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&wc);

    g_hudHwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                L"KeyMouseHud", L"KeyMouse Game HUD",
                                WS_POPUP, 0, 0, HUD_W, HUD_H, nullptr, nullptr, g_hInst, nullptr);
    HudSyncSettings();
}

void HudDestroy() {
    if (g_hudBmp) { DeleteObject(g_hudBmp); g_hudBmp = nullptr; }
    if (g_hudDC) { DeleteDC(g_hudDC); g_hudDC = nullptr; }
    if (g_hudHwnd) { DestroyWindow(g_hudHwnd); g_hudHwnd = nullptr; }
}

void HudSyncSettings() {
    if (!g_hudHwnd) return;
    g_hudDirty = true;
    if (g_settings.hudEnabled) {
        HudRender();
        ShowWindow(g_hudHwnd, SW_SHOWNOACTIVATE);
    } else {
        ShowWindow(g_hudHwnd, SW_HIDE);
    }
}

void HudTick(float) {
    if (!(g_settings.hudEnabled && g_hudHwnd)) return;
    // re-render only when something visible changed (or every ~300ms so the
    // LIVE glow keeps breathing) instead of on every single tick
    static long long lastSig[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
    static DWORD lastRender = 0;
    long long sig[8] = {
        g_session.keys, g_session.clicks, g_session.wheel, g_session.distance,
        g_records.bestCps, g_records.bestClicks10s, g_records.bestApm,
        (long long)(TrackerLiveCps() * 10.0) * 1000 + (long long)(TrackerLiveKps() * 10.0)
    };
    bool changed = false;
    for (int i = 0; i < 8; i++) {
        if (sig[i] != lastSig[i]) { lastSig[i] = sig[i]; changed = true; }
    }
    DWORD now = GetTickCount();
    if (!changed && now - lastRender < 300) return;
    lastRender = now;
    g_hudDirty = true;
    HudRender();
}

// ================= surface =================
static void EnsureHudSurface(int W, int H) {
    if (!g_hudDC) {
        HDC scr = GetDC(nullptr);
        g_hudDC = CreateCompatibleDC(scr);
        ReleaseDC(nullptr, scr);
    }
    if (W != g_hudBmpW || H != g_hudBmpH) {
        if (g_hudBmp) DeleteObject(g_hudBmp);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = W;
        bi.bmiHeader.biHeight = -H; // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        g_hudBmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &g_hudBits, nullptr, 0);
        SelectObject(g_hudDC, g_hudBmp);
        g_hudBmpW = W;
        g_hudBmpH = H;
    }
    if (g_hudBits) memset(g_hudBits, 0, (size_t)W * (size_t)H * 4);
}

// ================= render =================
void HudRender() {
    if (!g_hudHwnd || !g_settings.hudEnabled) return;
    g_hudDirty = false;

    const int W = HUD_W, H = HUD_H;
    EnsureHudSurface(W, H);

    Graphics g(g_hudDC);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);

    uint32_t accentU = g_settings.overlayActiveColor;
    uint32_t bgU = g_settings.overlayBgColor;
    Color accent = HudFromU32(accentU, 255);
    Color accent2 = HudFromU32(0xFF38BDF8, 255);
    Color bg = HudFromU32(bgU, 236);
    Color brd = HudFromU32(bgU, 255);
    brd = Color(255,
                (BYTE)std::min(255, brd.GetR() + 40),
                (BYTE)std::min(255, brd.GetG() + 40),
                (BYTE)std::min(255, brd.GetB() + 40));

    // panel
    RectF panel(2, 2, (REAL)W - 4, (REAL)H - 4);
    HudFillRound(&g, panel, 14, bg);
    HudStrokeRound(&g, panel, 14, brd, 1.2f);

    FontFamily fam(UiFontFamilyName());
    Font fHead(&fam, 11.0f, FontStyleBold);
    Font fBadge(&fam, 8.5f, FontStyleBold);
    Font fBig(&fam, 26.0f, FontStyleBold);
    Font fMid(&fam, 12.5f, FontStyleBold);
    Font fSmall(&fam, 9.0f, FontStyleRegular);

    // header
    HudText(&g, L"GAME HUD", fHead, Color(240, 240, 244, 252), RectF(16, 10, 110, 20), 0);

    float breath = 0.55f + 0.45f * sinf((float)GetTickCount() / 640.0f);
    RectF livePill((REAL)W - 78, 11, 62, 18);
    HudFillRound(&g, livePill, 9, Color((BYTE)(28 + 26 * breath), 52, 211, 153));
    SolidBrush dotB(Color((BYTE)(150 + 105 * breath), 52, 211, 153));
    g.FillEllipse(&dotB, RectF(livePill.X + 8, livePill.Y + 6, 6, 6));
    HudText(&g, L"LIVE", fBadge, Color(255, 110, 230, 180), RectF(livePill.X + 17, livePill.Y, 40, livePill.Height), 0);

    Pen div1(brd, 1.0f);
    g.DrawLine(&div1, PointF(14, 37.5f), PointF((REAL)W - 14, 37.5f));

    // two big live stats
    double cps = TrackerLiveCps();
    double kps = TrackerLiveKps();
    REAL colW = (W - 32 - 14) / 2.0f;

    RectF c1(16, 44, colW, 60), c2(16 + colW + 14, 44, colW, 60);
    HudText(&g, L"LIVE CPS", fBadge, Color(255, 136, 146, 168), RectF(c1.X, c1.Y, c1.Width, 14), 0);
    HudText(&g, L"KEYS / SEC", fBadge, Color(255, 136, 146, 168), RectF(c2.X, c2.Y, c2.Width, 14), 0);

    wchar_t buf[64];
    swprintf(buf, 64, L"%.1f", cps);
    HudText(&g, buf, fBig, accent, RectF(c1.X, c1.Y + 16, c1.Width, 38), 0);
    swprintf(buf, 64, L"%.1f", kps);
    HudText(&g, buf, fBig, accent2, RectF(c2.X, c2.Y + 16, c2.Width, 38), 0);

    // session totals
    RectF ses(16, 108, W - 32, 20);
    HudFillRound(&g, RectF(ses.X, ses.Y, ses.Width, ses.Height), 8, Color(36, 255, 255, 255));
    swprintf(buf, 64, L"SESSION   %s keys   ·   %s clicks",
             FormatNum(g_session.keys).c_str(), FormatNum(g_session.clicks).c_str());
    HudText(&g, buf, fMid, Color(235, 238, 244, 252), RectF(ses.X + 10, ses.Y, ses.Width - 20, ses.Height), 0);

    // records footer
    swprintf(buf, 64, L"BEST   %lld cps  ·  %lld /10s  ·  %lld apm",
             g_records.bestCps, g_records.bestClicks10s, g_records.bestApm);
    HudText(&g, buf, fSmall, Color(255, 136, 146, 168), RectF(16, H - 30, W - 32, 18), 1);

    // auto position top-left on first display, then clamp to the screen
    int scrW = GetSystemMetrics(SM_CXSCREEN);
    int scrH = GetSystemMetrics(SM_CYSCREEN);
    if (g_settings.hudX < 0) {
        g_settings.hudX = 16;
        g_settings.hudY = 16;
    }
    g_settings.hudX = std::clamp(g_settings.hudX, -W + 60, scrW - 60);
    g_settings.hudY = std::clamp(g_settings.hudY, 0, scrH - 40);

    HDC screenDC = GetDC(nullptr);
    POINT ptSrc{0, 0};
    POINT ptDst{g_settings.hudX, g_settings.hudY};
    SIZE sz{W, H};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(g_hudHwnd, screenDC, &ptDst, &sz, g_hudDC, &ptSrc, 0, &bf, ULW_ALPHA);
    ReleaseDC(nullptr, screenDC);
}
