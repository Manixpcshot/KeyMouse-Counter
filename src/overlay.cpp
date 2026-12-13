#include "app.h"
#include <wtypes.h>
#include <gdiplus.h>
#include <algorithm>
#include <cmath>

using namespace Gdiplus;

static std::map<int, bool> g_keyDown;
static std::map<int, float> g_keyAnim;
static float g_wheelAnim = 0.0f; // scroll / middle-click flash for the mouse panel
static bool g_overlayDirty = true;
static bool g_ovDragging = false;
static POINT g_ovDragCur{0, 0};
static POINT g_ovDragWin{0, 0};
static int g_ovW = 0, g_ovH = 0;

// DIB surface for UpdateLayeredWindow
static HDC g_ovDC = nullptr;
static HBITMAP g_ovBmp = nullptr;
static void* g_ovBits = nullptr;
static int g_ovBmpW = 0, g_ovBmpH = 0;

const std::vector<KeyDef>& OverlayKeyLayout() {
    static std::vector<KeyDef> layout;
    if (layout.empty()) {
        // Row 0: Function row
        layout.push_back({VK_ESCAPE, L"Esc", 0, 1.15f, 0.0f});
        layout.push_back({VK_F1, L"F1", 0, 1.0f, 0.35f});
        layout.push_back({VK_F2, L"F2", 0, 1.0f, 0.0f});
        layout.push_back({VK_F3, L"F3", 0, 1.0f, 0.0f});
        layout.push_back({VK_F4, L"F4", 0, 1.0f, 0.0f});
        layout.push_back({VK_F5, L"F5", 0, 1.0f, 0.25f});
        layout.push_back({VK_F6, L"F6", 0, 1.0f, 0.0f});
        layout.push_back({VK_F7, L"F7", 0, 1.0f, 0.0f});
        layout.push_back({VK_F8, L"F8", 0, 1.0f, 0.0f});
        layout.push_back({VK_F9, L"F9", 0, 1.0f, 0.25f});
        layout.push_back({VK_F10, L"F10", 0, 1.0f, 0.0f});
        layout.push_back({VK_F11, L"F11", 0, 1.0f, 0.0f});
        layout.push_back({VK_F12, L"F12", 0, 1.0f, 0.0f});
        layout.push_back({VK_DELETE, L"Del", 0, 1.15f, 0.35f});

        // Row 1: Numbers (14.8u)
        layout.push_back({VK_OEM_3, L"`", 1, 1.0f, 0.0f});
        for (int i = '1'; i <= '9'; i++) {
            static const wchar_t* nums[] = {L"1",L"2",L"3",L"4",L"5",L"6",L"7",L"8",L"9"};
            layout.push_back({i, nums[i - '1'], 1, 1.0f, 0.0f});
        }
        layout.push_back({'0', L"0", 1, 1.0f, 0.0f});
        layout.push_back({VK_OEM_MINUS, L"-", 1, 1.0f, 0.0f});
        layout.push_back({VK_OEM_PLUS, L"=", 1, 1.0f, 0.0f});
        layout.push_back({VK_BACK, L"Back", 1, 1.8f, 0.0f});

        // Row 2: QWERTY (14.8u)
        layout.push_back({VK_TAB, L"Tab", 2, 1.4f, 0.0f});
        const wchar_t* r2[] = {L"Q",L"W",L"E",L"R",L"T",L"Y",L"U",L"I",L"O",L"P"};
        const int k2[] = {'Q','W','E','R','T','Y','U','I','O','P'};
        for (int i = 0; i < 10; i++) layout.push_back({k2[i], r2[i], 2, 1.0f, 0.0f});
        layout.push_back({VK_OEM_4, L"[", 2, 1.0f, 0.0f});
        layout.push_back({VK_OEM_6, L"]", 2, 1.0f, 0.0f});
        layout.push_back({VK_OEM_5, L"\\", 2, 1.4f, 0.0f});

        // Row 3: ASDF (14.8u)
        layout.push_back({VK_CAPITAL, L"Caps", 3, 1.65f, 0.0f});
        const wchar_t* r3[] = {L"A",L"S",L"D",L"F",L"G",L"H",L"J",L"K",L"L"};
        const int k3[] = {'A','S','D','F','G','H','J','K','L'};
        for (int i = 0; i < 9; i++) layout.push_back({k3[i], r3[i], 3, 1.0f, 0.0f});
        layout.push_back({VK_OEM_1, L";", 3, 1.0f, 0.0f});
        layout.push_back({VK_OEM_7, L"'", 3, 1.0f, 0.0f});
        layout.push_back({VK_RETURN, L"Enter", 3, 2.15f, 0.0f});

        // Row 4: ZXCV + Up + PrtSc (14.8u)
        layout.push_back({VK_SHIFT, L"Shift", 4, 2.15f, 0.0f});
        const wchar_t* r4[] = {L"Z",L"X",L"C",L"V",L"B",L"N",L"M"};
        const int k4[] = {'Z','X','C','V','B','N','M'};
        for (int i = 0; i < 7; i++) layout.push_back({k4[i], r4[i], 4, 1.0f, 0.0f});
        layout.push_back({VK_OEM_COMMA, L",", 4, 1.0f, 0.0f});
        layout.push_back({VK_OEM_PERIOD, L".", 4, 1.0f, 0.0f});
        layout.push_back({VK_OEM_2, L"/", 4, 1.0f, 0.0f});
        layout.push_back({VK_UP, L"↑", 4, 1.0f, 0.0f});
        layout.push_back({VK_SNAPSHOT, L"Prt", 4, 1.65f, 0.0f});

        // Row 5: Bottom + Arrows + Optional Mouse
        layout.push_back({VK_CONTROL, L"Ctrl", 5, 1.35f, 0.0f});
        layout.push_back({VK_LWIN, L"Win", 5, 1.15f, 0.0f});
        layout.push_back({VK_MENU, L"Alt", 5, 1.15f, 0.0f});
        layout.push_back({VK_SPACE, L"Space", 5, 5.4f, 0.0f});
        layout.push_back({VK_LEFT, L"←", 5, 1.0f, 0.15f});
        layout.push_back({VK_DOWN, L"↓", 5, 1.0f, 0.0f});
        layout.push_back({VK_RIGHT, L"→", 5, 1.0f, 0.0f});
        layout.push_back({VK_LBUTTON, L"LMB", 5, 1.2f, 0.25f});
        layout.push_back({VK_RBUTTON, L"RMB", 5, 1.2f, 0.0f});
    }
    return layout;
}

void ApplyOverlayPreset(int preset) {
    g_settings.overlayKeys.clear();
    const auto& lay = OverlayKeyLayout();
    if (preset == 0) { // 60% compact + arrows (no F-row, no LMB/RMB)
        for (auto& k : lay) {
            if (k.row == 0 && k.vk != VK_ESCAPE) continue;
            if (k.vk == VK_SNAPSHOT || k.vk == VK_LBUTTON || k.vk == VK_RBUTTON) continue;
            g_settings.overlayKeys.insert(k.vk);
        }
    } else if (preset == 1) { // 75% + F-row + arrows
        for (auto& k : lay) {
            if (k.vk == VK_LBUTTON || k.vk == VK_RBUTTON) continue;
            g_settings.overlayKeys.insert(k.vk);
        }
    } else if (preset == 2) { // Gaming WASD + Mouse
        const int gkeys[] = {
            VK_ESCAPE, '1', '2', '3', '4',
            'Q', 'W', 'E', 'R',
            'A', 'S', 'D', 'F',
            VK_SHIFT, 'C', 'V',
            VK_CONTROL, VK_MENU, VK_SPACE,
            VK_LBUTTON, VK_RBUTTON
        };
        for (int vk : gkeys) g_settings.overlayKeys.insert(vk);
    } else if (preset == 3) { // All keys
        for (auto& k : lay) g_settings.overlayKeys.insert(k.vk);
    }
    // preset == 4 => Clear (keep empty)
    g_overlayDirty = true;
}

// ================= color helpers =================
static Color FromU32(uint32_t c, BYTE alpha) {
    return Color(alpha, (BYTE)((c >> 16) & 0xFF), (BYTE)((c >> 8) & 0xFF), (BYTE)(c & 0xFF));
}
static Color LerpC(const Color& a, const Color& b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return Color(
        (BYTE)(a.GetA() + (b.GetA() - a.GetA()) * t),
        (BYTE)(a.GetR() + (b.GetR() - a.GetR()) * t),
        (BYTE)(a.GetG() + (b.GetG() - a.GetG()) * t),
        (BYTE)(a.GetB() + (b.GetB() - a.GetB()) * t)
    );
}
static Color DarkenC(const Color& c, float factor) {
    return Color(c.GetA(), (BYTE)(c.GetR() * factor), (BYTE)(c.GetG() * factor), (BYTE)(c.GetB() * factor));
}
static Color LightenC(const Color& c, float amt) {
    return Color(c.GetA(),
        (BYTE)std::min(255.0f, c.GetR() + (255.0f - c.GetR()) * amt),
        (BYTE)std::min(255.0f, c.GetG() + (255.0f - c.GetG()) * amt),
        (BYTE)std::min(255.0f, c.GetB() + (255.0f - c.GetB()) * amt));
}

static GraphicsPath* OvRoundPath(const RectF& r, REAL rad) {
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
static void OvFillRound(Graphics* g, const RectF& r, REAL rad, const Color& c) {
    auto* p = OvRoundPath(r, rad); SolidBrush b(c); g->FillPath(&b, p); delete p;
}
static void OvStrokeRound(Graphics* g, const RectF& r, REAL rad, const Color& c, REAL w = 1.0f) {
    auto* p = OvRoundPath(r, rad); Pen pen(c, w); g->DrawPath(&pen, p); delete p;
}

// ================= key events & tick =================
void OverlayKeyEvent(int vk, bool down) {
    g_keyDown[vk] = down;
    if (down) g_keyAnim[vk] = 1.0f;
    g_overlayDirty = true;
}

bool OverlayIsKeyDown(int vk) {
    auto it = g_keyDown.find(vk);
    return it != g_keyDown.end() && it->second;
}

float OverlayGetKeyAnim(int vk) {
    auto it = g_keyAnim.find(vk);
    return it == g_keyAnim.end() ? 0.0f : it->second;
}

void OverlayWheelPulse() {
    g_wheelAnim = 1.0f;
    g_overlayDirty = true;
}

void OverlayTick(float dt) {
    bool animating = false;
    if (g_wheelAnim > 0.0f) {
        g_wheelAnim -= dt * 3.0f;
        if (g_wheelAnim < 0.0f) g_wheelAnim = 0.0f;
        animating = true;
    }
    for (auto it = g_keyAnim.begin(); it != g_keyAnim.end(); ) {
        if (OverlayIsKeyDown(it->first)) {
            it->second = 1.0f;
            ++it;
        } else {
            it->second -= dt * 5.2f;
            if (it->second <= 0.0f) {
                it = g_keyAnim.erase(it);
                animating = true;
            } else {
                animating = true;
                ++it;
            }
        }
    }
    if (g_settings.overlayEnabled && (g_overlayDirty || animating)) {
        OverlayRender();
    }
}

// ================= window management =================
static LRESULT CALLBACK OverlayWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_SETCURSOR:
            if (!g_settings.overlayClickThrough) {
                SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
                return TRUE;
            }
            break;
        case WM_LBUTTONDOWN:
            if (!g_settings.overlayClickThrough) {
                g_ovDragging = true;
                SetCapture(h);
                GetCursorPos(&g_ovDragCur);
                g_ovDragWin.x = g_settings.overlayX;
                g_ovDragWin.y = g_settings.overlayY;
                return 0;
            }
            break;
        case WM_MOUSEMOVE:
            if (g_ovDragging) {
                POINT c;
                GetCursorPos(&c);
                g_settings.overlayX = g_ovDragWin.x + (c.x - g_ovDragCur.x);
                g_settings.overlayY = g_ovDragWin.y + (c.y - g_ovDragCur.y);
                SetWindowPos(h, HWND_TOPMOST, g_settings.overlayX, g_settings.overlayY, 0, 0,
                             SWP_NOSIZE | SWP_NOACTIVATE);
                return 0;
            }
            break;
        case WM_LBUTTONUP:
            if (g_ovDragging) {
                g_ovDragging = false;
                ReleaseCapture();
                g_dirty = true;
                SaveAll();
                return 0;
            }
            break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void OverlayInit() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = OverlayWndProc;
    wc.hInstance = g_hInst;
    wc.lpszClassName = L"KeyMouseOverlay";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&wc);

    DWORD ex = WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    if (g_settings.overlayClickThrough) ex |= WS_EX_TRANSPARENT;

    g_overlayHwnd = CreateWindowExW(ex, L"KeyMouseOverlay", L"KeyMouse Overlay",
                                    WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, g_hInst, nullptr);
    OverlaySyncSettings();
}

void OverlayDestroy() {
    if (g_ovBmp) { DeleteObject(g_ovBmp); g_ovBmp = nullptr; }
    if (g_ovDC) { DeleteDC(g_ovDC); g_ovDC = nullptr; }
    if (g_overlayHwnd) { DestroyWindow(g_overlayHwnd); g_overlayHwnd = nullptr; }
}

void OverlayResetPosition() {
    g_settings.overlayX = -1;
    g_settings.overlayY = 18;
    g_overlayDirty = true;
    g_dirty = true;
    OverlayRender();
    SaveAll();
}

void OverlaySyncSettings() {
    if (!g_overlayHwnd) return;
    LONG_PTR ex = GetWindowLongPtrW(g_overlayHwnd, GWL_EXSTYLE);
    if (g_settings.overlayClickThrough) ex |= WS_EX_TRANSPARENT;
    else ex &= ~WS_EX_TRANSPARENT;
    SetWindowLongPtrW(g_overlayHwnd, GWL_EXSTYLE, ex);

    g_overlayDirty = true;
    if (g_settings.overlayEnabled) {
        OverlayRender();
        ShowWindow(g_overlayHwnd, SW_SHOWNOACTIVATE);
    } else {
        ShowWindow(g_overlayHwnd, SW_HIDE);
    }
}

static void EnsureOverlaySurface(int W, int H) {
    if (!g_ovDC) {
        HDC scr = GetDC(nullptr);
        g_ovDC = CreateCompatibleDC(scr);
        ReleaseDC(nullptr, scr);
    }
    if (W != g_ovBmpW || H != g_ovBmpH) {
        if (g_ovBmp) DeleteObject(g_ovBmp);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = W;
        bi.bmiHeader.biHeight = -H; // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        g_ovBmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &g_ovBits, nullptr, 0);
        SelectObject(g_ovDC, g_ovBmp);
        g_ovBmpW = W;
        g_ovBmpH = H;
    }
    if (g_ovBits) memset(g_ovBits, 0, (size_t)W * (size_t)H * 4);
}

// Floating mouse visual: left/right buttons + scroll wheel that light up
// exactly like the keycaps (same palette, glow and press animation).
static void DrawOverlayMouse(Graphics* g, REAL bx, REAL by, REAL sc,
                             const Color& baseKey, const Color& actKey,
                             const Color& lipBase, const Color& brdBase,
                             float keyOpacity, bool softShadow) {
    REAL bw = 64.0f * sc, bh = 98.0f * sc;
    float la = OverlayGetKeyAnim(VK_LBUTTON);
    float ra = OverlayGetKeyAnim(VK_RBUTTON);
    float wa = std::max(g_wheelAnim, OverlayGetKeyAnim(VK_MBUTTON));

    if (softShadow)
        OvFillRound(g, RectF(bx - 0.5f, by + 3.0f * sc, bw + 1.0f, bh + 1.5f * sc),
                    24.0f * sc, Color((BYTE)(65 * keyOpacity), 0, 0, 0));

    // glow auras while pressed / scrolling
    if (la > 0.04f)
        OvFillRound(g, RectF(bx + 1.0f * sc, by + 1.0f * sc, bw / 2 - 4.0f * sc, 42.0f * sc),
                    12.0f * sc, FromU32(g_settings.overlayActiveColor, (BYTE)(95 * la)));
    if (ra > 0.04f)
        OvFillRound(g, RectF(bx + bw / 2 + 4.0f * sc, by + 1.0f * sc, bw / 2 - 4.0f * sc, 42.0f * sc),
                    12.0f * sc, FromU32(g_settings.overlayActiveColor, (BYTE)(95 * ra)));
    if (wa > 0.04f)
        OvFillRound(g, RectF(bx + bw / 2 - 8.5f * sc, by + 4.0f * sc, 17.0f * sc, 36.0f * sc),
                    8.5f * sc, FromU32(g_settings.overlayActiveColor, (BYTE)(95 * wa)));

    // body with 3D lip
    OvFillRound(g, RectF(bx, by + 2.2f * sc, bw, bh), 24.0f * sc, lipBase);
    RectF body(bx, by, bw, bh);
    OvFillRound(g, body, 24.0f * sc, baseKey);
    OvStrokeRound(g, body, 24.0f * sc, brdBase, 0.9f);

    // palm rest detail
    OvFillRound(g, RectF(bx + 8.0f * sc, by + bh - 30.0f * sc, bw - 16.0f * sc, 20.0f * sc),
                10.0f * sc, DarkenC(baseKey, 0.86f));
    {
        SolidBrush dot(LightenC(baseKey, 0.35f));
        g->FillEllipse(&dot, RectF(bx + bw / 2 - 2.5f * sc, by + bh - 21.0f * sc,
                                   5.0f * sc, 5.0f * sc));
    }

    // left / right buttons (shift down while pressed)
    REAL btnH = 36.0f * sc, btnW = bw / 2 - 10.0f * sc;
    REAL ls = la * 1.6f * sc, rs = ra * 1.6f * sc;
    RectF lb(bx + 4.0f * sc, by + 4.0f * sc + ls, btnW, btnH);
    OvFillRound(g, lb, 10.0f * sc, LerpC(baseKey, actKey, la));
    OvStrokeRound(g, lb, 10.0f * sc, LerpC(brdBase, LightenC(actKey, 0.45f), la),
                  la > 0.05f ? 1.35f : 0.9f);
    RectF rb(bx + bw / 2 + 6.0f * sc, by + 4.0f * sc + rs, btnW, btnH);
    OvFillRound(g, rb, 10.0f * sc, LerpC(baseKey, actKey, ra));
    OvStrokeRound(g, rb, 10.0f * sc, LerpC(brdBase, LightenC(actKey, 0.45f), ra),
                  ra > 0.05f ? 1.35f : 0.9f);

    // scroll wheel between the buttons
    RectF wh(bx + bw / 2 - 4.5f * sc, by + 8.0f * sc, 9.0f * sc, 28.0f * sc);
    OvFillRound(g, wh, 4.5f * sc, LerpC(lipBase, actKey, std::clamp(wa, 0.0f, 1.0f)));
    OvStrokeRound(g, wh, 4.5f * sc, LerpC(brdBase, LightenC(actKey, 0.5f), wa),
                  wa > 0.05f ? 1.3f : 0.8f);
    if (wa > 0.05f)
        OvFillRound(g, RectF(wh.X + 1.5f * sc, wh.Y + wh.Height * 0.45f,
                             wh.Width - 3.0f * sc, 2.0f * sc),
                    1.0f * sc, Color((BYTE)(200 * wa), 255, 255, 255));
}

void OverlayRender() {
    if (!g_overlayHwnd || !g_settings.overlayEnabled) return;
    g_overlayDirty = false;

    const auto& lay = OverlayKeyLayout();
    std::vector<const KeyDef*> rows[6];
    for (auto& k : lay) {
        if (g_settings.overlayKeys.count(k.vk)) rows[k.row].push_back(&k);
    }

    float sc = std::clamp(g_settings.overlayScale, 0.55f, 1.60f);
    REAL unit = 30.0f * sc;
    REAL keyH = 29.0f * sc;
    REAL gapX = 4.0f * sc;
    REAL gapY = 5.0f * sc;
    REAL padX = (g_settings.overlayBgMode == 0 ? 10.0f : 14.0f) * sc;
    REAL padY = (g_settings.overlayBgMode == 0 ? 10.0f : 14.0f) * sc;

    int activeRows = 0;
    REAL maxRowW = 0.0f;
    REAL rowWidths[6] = {0};

    for (int r = 0; r < 6; r++) {
        if (rows[r].empty()) continue;
        activeRows++;
        REAL w = 0.0f;
        for (size_t i = 0; i < rows[r].size(); i++) {
            if (i > 0) w += gapX + rows[r][i]->gapBefore * unit * 0.45f;
            w += rows[r][i]->width * unit;
        }
        rowWidths[r] = w;
        maxRowW = std::max(maxRowW, w);
    }

    bool showKb = activeRows > 0;
    bool showMs = g_settings.overlayMouse;
    REAL kbW = 0.0f, kbH = 0.0f;
    if (showKb) {
        kbW = maxRowW + padX * 2.0f;
        kbH = activeRows * keyH + (activeRows - 1) * gapY + padY * 2.0f + 4.0f * sc;
    }
    REAL gapMid = (showKb && showMs) ? 16.0f * sc : 0.0f;
    REAL msW = showMs ? (64.0f * sc + padX * 2.0f) : 0.0f;
    REAL msH = showMs ? (98.0f * sc + padY * 2.0f) : 0.0f;

    int W = 220, H = 56;
    if (showKb || showMs) {
        W = (int)ceilf((showKb ? kbW : 0.0f) + gapMid + (showMs ? msW : 0.0f));
        H = (int)ceilf(std::max(showKb ? kbH : 0.0f, showMs ? msH : 0.0f));
    }
    W = std::max(W, 120);
    H = std::max(H, 46);
    g_ovW = W;
    g_ovH = H;

    EnsureOverlaySurface(W, H);

    Graphics g(g_ovDC);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAlias);

    // Optional backdrop (0 = None / background-free!)
    if (g_settings.overlayBgMode > 0) {
        BYTE bgA = g_settings.overlayBgMode == 2
            ? (BYTE)std::clamp((int)(std::max(0.84f, g_settings.overlayBgOpacity) * 255.0f), 0, 255)
            : (BYTE)std::clamp((int)(g_settings.overlayBgOpacity * 255.0f), 12, 245);
        Color bgCol = FromU32(g_settings.overlayBgColor, bgA);
        RectF bgR(1.0f, 1.0f, (REAL)W - 2.0f, (REAL)H - 2.0f);
        OvFillRound(&g, bgR, 14.0f * sc, bgCol);
        Color brd = LightenC(FromU32(g_settings.overlayBgColor, (BYTE)std::min(255, (int)bgA + 45)), 0.25f);
        OvStrokeRound(&g, bgR, 14.0f * sc, brd, 1.1f);
    }

    if (!showKb && !showMs) {
        FontFamily fam(UiFontFamilyName());
        Font f(&fam, 10.5f * sc, FontStyleBold);
        OvFillRound(&g, RectF(4, 4, (REAL)W - 8, (REAL)H - 8), 10, Color(165, 20, 24, 34));
        SolidBrush tb(Color(230, 220, 226, 238));
        StringFormat sf; sf.SetAlignment(StringAlignmentCenter); sf.SetLineAlignment(StringAlignmentCenter);
        g.DrawString(L"No keys selected", -1, &f, RectF(0, 0, (REAL)W, (REAL)H), &sf, &tb);
    } else {
        FontFamily fam(UiFontFamilyName());
        Font fBig(&fam, std::max(7.5f, 10.5f * sc), FontStyleBold);
        Font fSmall(&fam, std::max(6.5f, 8.8f * sc), FontStyleBold);
        FontFamily segFam(L"Segoe UI"); // arrow glyphs (↑←↓→) only exist in the system font
        Font fArrow(&segFam, std::max(7.5f, 10.5f * sc), FontStyleBold);
        StringFormat sf;
        sf.SetAlignment(StringAlignmentCenter);
        sf.SetLineAlignment(StringAlignmentCenter);

        BYTE keyA = (BYTE)std::clamp((int)(g_settings.overlayKeyOpacity * 255.0f), 40, 255);
        Color baseKey = FromU32(g_settings.overlayKeyColor, keyA);
        Color actKey  = FromU32(g_settings.overlayActiveColor, std::max(keyA, (BYTE)230));
        Color txtCol  = FromU32(g_settings.overlayTextColor, std::max(keyA, (BYTE)220));
        Color lipBase = DarkenC(baseKey, 0.58f);
        Color brdBase = LightenC(baseKey, 0.22f);

        REAL y = showKb ? ((H - kbH) * 0.5f + padY) : 0.0f;
        if (showKb)
        for (int r = 0; r < 6; r++) {
            if (rows[r].empty()) continue;
            REAL x = padX + (maxRowW - rowWidths[r]) * 0.5f;
            for (size_t i = 0; i < rows[r].size(); i++) {
                const KeyDef* kd = rows[r][i];
                if (i > 0) x += gapX + kd->gapBefore * unit * 0.45f;
                REAL kw = kd->width * unit;
                float anim = OverlayGetKeyAnim(kd->vk);
                REAL pressShift = anim * 1.6f * sc;

                // Soft shadow when background-free so keys pop cleanly over any app
                if (g_settings.overlayBgMode == 0) {
                    OvFillRound(&g, RectF(x - 0.5f, y + 3.0f * sc, kw + 1.0f, keyH + 1.5f * sc),
                                7.0f * sc, Color((BYTE)(65 * g_settings.overlayKeyOpacity), 0, 0, 0));
                }

                // Glowing aura when pressed
                if (anim > 0.04f) {
                    OvFillRound(&g, RectF(x - 2.5f * sc, y - 2.0f * sc + pressShift, kw + 5.0f * sc, keyH + 4.0f * sc),
                                8.5f * sc, FromU32(g_settings.overlayActiveColor, (BYTE)(95 * anim)));
                }

                // 3D bottom lip
                Color lip = LerpC(lipBase, DarkenC(actKey, 0.65f), anim);
                OvFillRound(&g, RectF(x, y + 2.2f * sc, kw, keyH), 6.5f * sc, lip);

                // Keycap top face
                RectF face(x, y + pressShift, kw, keyH);
                Color fc = LerpC(baseKey, actKey, anim);
                OvFillRound(&g, face, 6.5f * sc, fc);

                Color brd = LerpC(brdBase, LightenC(actKey, 0.45f), anim);
                OvStrokeRound(&g, face, 6.5f * sc, brd, anim > 0.05f ? 1.35f : 0.9f);

                // Label
                Color tc = LerpC(txtCol, Color(255, 255, 255, 255), anim * 0.65f);
                SolidBrush tb(tc);
                bool isLong = wcslen(kd->label) > 2;
                Font* useF = (kd->label[0] > 127) ? &fArrow : (isLong ? &fSmall : &fBig);
                g.DrawString(kd->label, -1, useF, face, &sf, &tb);

                x += kw;
            }
            y += keyH + gapY;
        }

        if (showMs) {
            DrawOverlayMouse(&g,
                             showKb ? (kbW + gapMid + padX) : ((W - 64.0f * sc) * 0.5f),
                             (H - 98.0f * sc) * 0.5f,
                             sc, baseKey, actKey, lipBase, brdBase,
                             g_settings.overlayKeyOpacity, g_settings.overlayBgMode == 0);
        }
    }

    // Auto position top-center on first display
    int scrW = GetSystemMetrics(SM_CXSCREEN);
    int scrH = GetSystemMetrics(SM_CYSCREEN);
    if (g_settings.overlayX < 0) {
        g_settings.overlayX = (scrW - W) / 2;
    }
    g_settings.overlayX = std::clamp(g_settings.overlayX, -W + 40, scrW - 40);
    g_settings.overlayY = std::clamp(g_settings.overlayY, 0, scrH - 40);

    HDC screenDC = GetDC(nullptr);
    POINT ptSrc{0, 0};
    POINT ptDst{g_settings.overlayX, g_settings.overlayY};
    SIZE sz{W, H};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(g_overlayHwnd, screenDC, &ptDst, &sz, g_ovDC, &ptSrc, 0, &bf, ULW_ALPHA);
    ReleaseDC(nullptr, screenDC);
}
