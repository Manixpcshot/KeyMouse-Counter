#include "app.h"
#include "icon_app.h"
#include "icon_nav.h"
#include "font_embed.h" // embedded Vazirmatn (SIL OFL) — Latin + Persian subset
#include <wtypes.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <objbase.h>
#include <cstring>
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <ctime>

using namespace Gdiplus;

// generated icon artwork (loaded once, lives for the whole process)
static Bitmap* g_navImg[6] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
static Bitmap* g_titleIcon = nullptr;

static Bitmap* LoadPng(const unsigned char* data, size_t len) {
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, len);
    if (!hg) return nullptr;
    void* p = GlobalLock(hg);
    if (!p) { GlobalFree(hg); return nullptr; }
    memcpy(p, data, len);
    GlobalUnlock(hg);
    IStream* stm = nullptr;
    if (FAILED(CreateStreamOnHGlobal(hg, FALSE, &stm))) { GlobalFree(hg); return nullptr; }
    Bitmap* b = Bitmap::FromStream(stm);
    if (!b || b->GetLastStatus() != Ok) {
        if (b) delete b;
        stm->Release();
        GlobalFree(hg);
        return nullptr;
    }
    // stm/hg intentionally leak: GDI+ may read from the stream later
    return b;
}

static const int TITLE_H = 50;
static const int SIDE_W = 220;

static int g_tab = 0;   // 0 dashboard, 1 details, 2 history, 3 lab, 4 overlay, 5 settings
static int g_scope = 0; // 0 session, 1 all time
static POINT g_mouse{-1, -1};
static bool g_mouseIn = false;
static bool g_tracked = false;
static bool g_dragging = false;
static POINT g_dragCur{0, 0};
static POINT g_dragWin{0, 0};
static bool g_resetArmed = false;
static DWORD g_resetArmTick = 0;

// Overlay editor state
static int g_colorTarget = 0; // 0=active, 1=keycap, 2=text, 3=backdrop
static float g_curHue = 238.0f;
static float g_curShade = 0.65f; // 0=black, 0.5=vivid, 1=white
static int g_activeSlider = -1;
static RECT g_sliderRects[6]{}; // hue, shade, scale, keyOp, bgOp, daily goal

// ---------------- animation state ----------------
static float g_time = 0.0f;
static float g_darkAnim = 1.0f;
static float g_navPillY = 0.0f;
static float g_navHover[6] = {0, 0, 0, 0, 0, 0};
static float g_pageAnim = 1.0f;
static float g_scopeAnim = 0.0f;
static int g_histView = 0;           // History tab: 0 overview … 4 records
static float g_histSegAnim = 0.0f;   // eased position of the History pill
static DWORD g_updCheckTick = 0;     // Settings: manual-check "Checking…" feedback
static float g_goalAnim = 0.0f;      // eased daily-goal progress bar
static float g_ovBgAnim = 0.0f;

static float g_cardHover[4] = {0, 0, 0, 0};
static float g_cardPulse[4] = {0, 0, 0, 0};
static double g_dispKeys = 0, g_dispClicks = 0, g_dispWheel = 0, g_dispDist = 0;

static int g_lastKeyVk = 0;
static float g_lastKeyPulse = 0.0f;
static float g_mousePulse[6] = {0}; // 1..5
static std::map<int, float> g_keyPulse;
static std::map<int, float> g_keyBarAnim;
static float g_mouseBarAnim[6] = {0};

static const float TEST_SECONDS_UI = 5.0f;

static const int SPARK_N = 30;
static float g_sparkRaw[SPARK_N] = {0};
static float g_sparkDisp[SPARK_N] = {0};
static float g_sparkCurSec = 0.0f;
static float g_sparkTick = 0.0f;

static float g_scroll = 0.0f;
static float g_scrollTarget = 0.0f;
static float g_maxScroll = 0.0f;

static float g_togAnim[5] = {1, 0, 0, 1, 1};
static float g_ovTogEnable = 1.0f;
static float g_ovTogLock = 0.0f;
static float g_ovTogMouse = 1.0f;
static float g_rowHover[6] = {0};
static float g_titleHover[3] = {0};
static float g_btnHover[3] = {0};
static float g_copyHover = 0.0f; // Dashboard → Copy summary pill
static DWORD g_copyTick = 0;     // "Copied!" feedback timestamp (0 = idle)
static float g_resetAnim = 0.0f;
static float g_hudTogAnim = 0.0f;
static bool g_mouseMoved = false; // set on WM_MOUSEMOVE, consumed by UiTick

struct Hot { RECT r; int id; };
static std::vector<Hot> g_hots;
enum {
    H_NAV0 = 1, H_NAV1, H_NAV2, H_NAV3, H_NAV4, H_NAV5,
    H_THEME, H_MIN, H_CLOSE,
    H_CPS_START, H_TYPE_START, H_HUD_TOGGLE,
    H_TOG_DARK, H_TOG_AUTO, H_TOG_STARTMIN, H_TOG_CLOSETRAY, H_TOG_AUTOUPD,
    H_RESET, H_OPENFOLDER, H_SCOPE0, H_SCOPE1,
    H_HIST0, H_HIST1, H_HIST2, H_HIST3, H_HIST4, // History segmented views
    H_HIST_LAB,                                  // Records view → CPS/typing lab
    H_CHECKUPD,                                  // Settings → manual update check
    H_GOALSET,                                   // Dashboard goal card → Settings
    H_EXPORTCSV,                                 // Records view → export CSV
    H_COPYSUM,                                   // Dashboard → copy summary to clipboard
    H_OV_ENABLE, H_OV_RESETPOS, H_OV_CLICKTHROUGH, H_OV_MOUSE,
    H_OV_PRESET0, H_OV_PRESET1, H_OV_PRESET2, H_OV_PRESET3, H_OV_PRESET4,
    H_OV_CTARGET0, H_OV_CTARGET1, H_OV_CTARGET2, H_OV_CTARGET3,
    H_OV_BG0, H_OV_BG1, H_OV_BG2,
    H_SLIDER_HUE, H_SLIDER_VAL, H_SLIDER_SCALE, H_SLIDER_KOP, H_SLIDER_BOP, H_SLIDER_GOAL,
    H_OV_SWATCH_BASE = 200,
    H_THEME_SW_BASE = 300, // 300..305 = Settings theme swatches
    H_OV_KEY_BASE = 1000
};

// ================= math & color helpers =================
static float Clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
static float LerpF(float a, float b, float t) { return a + (b - a) * t; }
// Eases `cur` toward `target` and records the motion so UiTick can decide
// whether the frame actually changed (repaint) or the UI is idle (skip).
static float g_motion = 0.0f;
static float ExpEase(float cur, float target, float speed, float dt) {
    float nv = cur + (target - cur) * (1.0f - expf(-speed * dt));
    float d = nv - cur;
    if (d < 0.0f) d = -d;
    if (d > 0.0004f) g_motion += d;
    return nv;
}
static float EaseOutCubic(float t) {
    t = Clamp01(t);
    float u = 1.0f - t;
    return 1.0f - u * u * u;
}
static Color LerpColor(const Color& a, const Color& b, float t) {
    t = Clamp01(t);
    BYTE A = (BYTE)(a.GetA() + (b.GetA() - a.GetA()) * t);
    BYTE R = (BYTE)(a.GetR() + (b.GetR() - a.GetR()) * t);
    BYTE G = (BYTE)(a.GetG() + (b.GetG() - a.GetG()) * t);
    BYTE B = (BYTE)(a.GetB() + (b.GetB() - a.GetB()) * t);
    return Color(A, R, G, B);
}
static Color WithAlpha(const Color& c, BYTE a) {
    return Color(a, c.GetR(), c.GetG(), c.GetB());
}
static Color U32ToColor(uint32_t c, BYTE a = 255) {
    return Color(a, (BYTE)((c >> 16) & 0xFF), (BYTE)((c >> 8) & 0xFF), (BYTE)(c & 0xFF));
}

// Hue (0..360) + Shade (0=black .. 0.5=vivid .. 1=white) -> 0xFFRRGGBB
static uint32_t HueShadeToRgb(float hue, float shade) {
    float h = fmodf(std::max(0.0f, hue), 360.0f) / 60.0f;
    int i = (int)floorf(h);
    float f = h - i;
    float q = 1.0f - f;
    float r = 0, g = 0, b = 0;
    switch (i % 6) {
        case 0: r = 1; g = f; b = 0; break;
        case 1: r = q; g = 1; b = 0; break;
        case 2: r = 0; g = 1; b = f; break;
        case 3: r = 0; g = q; b = 1; break;
        case 4: r = f; g = 0; b = 1; break;
        case 5: r = 1; g = 0; b = q; break;
    }
    shade = Clamp01(shade);
    if (shade < 0.5f) {
        float k = shade * 2.0f;
        r *= k; g *= k; b *= k;
    } else {
        float k = (shade - 0.5f) * 2.0f;
        r = r + (1.0f - r) * k;
        g = g + (1.0f - g) * k;
        b = b + (1.0f - b) * k;
    }
    return 0xFF000000u | ((uint32_t)lroundf(r * 255) << 16) | ((uint32_t)lroundf(g * 255) << 8) | (uint32_t)lroundf(b * 255);
}

static void RgbToHueShade(uint32_t col, float& outH, float& outShade) {
    float r = ((col >> 16) & 0xFF) / 255.0f;
    float g = ((col >> 8) & 0xFF) / 255.0f;
    float b = (col & 0xFF) / 255.0f;
    float mx = std::max({r, g, b}), mn = std::min({r, g, b});
    float d = mx - mn;
    if (d < 0.001f) {
        outH = g_curHue;
        outShade = mx;
        return;
    }
    if (mx == r) outH = 60.0f * fmodf(((g - b) / d + 6.0f), 6.0f);
    else if (mx == g) outH = 60.0f * ((b - r) / d + 2.0f);
    else outH = 60.0f * ((r - g) / d + 4.0f);

    if (mn > 0.001f && mx > 0.99f) outShade = 0.5f + mn * 0.5f;
    else outShade = mx * 0.5f + mn * 0.5f;
    outShade = Clamp01(outShade);
}

static uint32_t* GetTargetColorPtr() {
    switch (g_colorTarget) {
        case 0: return &g_settings.overlayActiveColor;
        case 1: return &g_settings.overlayKeyColor;
        case 2: return &g_settings.overlayTextColor;
        default: return &g_settings.overlayBgColor;
    }
}

static void SyncHueShadeFromTarget() {
    RgbToHueShade(*GetTargetColorPtr(), g_curHue, g_curShade);
}

// ================= theme =================
static const int kThemeCount = 7; // Dark, Light, Ocean, Violet, Forest, Rose, Sunset
static const wchar_t* ThemeName(int i) {
    static const wchar_t* names[kThemeCount] = {
        L"Dark", L"Light", L"Ocean", L"Violet", L"Forest", L"Rose", L"Sunset"};
    return (i >= 0 && i < kThemeCount) ? names[i] : names[0];
}
struct Theme {
    Color bg, bgGlow1, bgGlow2, sidebar, card, cardHighlight, shadow;
    Color border, text, muted, accent, accent2, accentSoft, danger;
    Color cap, capLip, capBorder, hover, trackOff;
    Color kb1, kb2, ms1, ms2, wh1, wh2, dt1, dt2, green;
};
static Theme T;

static Theme MakeDark() {
    Theme d;
    d.bg            = Color(255, 13, 16, 23);
    d.bgGlow1       = Color(26, 99, 102, 241);
    d.bgGlow2       = Color(20, 16, 185, 129);
    d.sidebar       = Color(255, 18, 22, 31);
    d.card          = Color(255, 24, 29, 40);
    d.cardHighlight = Color(18, 255, 255, 255);
    d.shadow        = Color(60, 0, 0, 0);
    d.border        = Color(255, 38, 46, 62);
    d.text          = Color(255, 238, 241, 248);
    d.muted         = Color(255, 136, 146, 168);
    d.accent        = Color(255, 99, 132, 255);
    d.accent2       = Color(255, 56, 189, 248);
    d.accentSoft    = Color(38, 99, 132, 255);
    d.danger        = Color(255, 244, 91, 105);
    d.cap           = Color(255, 33, 40, 54);
    d.capLip        = Color(255, 18, 22, 31);
    d.capBorder     = Color(255, 52, 61, 82);
    d.hover         = Color(255, 32, 39, 53);
    d.trackOff      = Color(255, 50, 58, 76);
    d.kb1           = Color(255, 99, 102, 241);
    d.kb2           = Color(255, 56, 189, 248);
    d.ms1           = Color(255, 16, 185, 129);
    d.ms2           = Color(255, 45, 212, 191);
    d.wh1           = Color(255, 139, 92, 246);
    d.wh2           = Color(255, 236, 72, 153);
    d.dt1           = Color(255, 245, 158, 11);
    d.dt2           = Color(255, 251, 146, 60);
    d.green         = Color(255, 52, 211, 153);
    return d;
}

static Theme MakeLight() {
    Theme l;
    l.bg            = Color(255, 244, 246, 251);
    l.bgGlow1       = Color(20, 99, 102, 241);
    l.bgGlow2       = Color(16, 16, 185, 129);
    l.sidebar       = Color(255, 255, 255, 255);
    l.card          = Color(255, 255, 255, 255);
    l.cardHighlight = Color(180, 255, 255, 255);
    l.shadow        = Color(18, 15, 23, 42);
    l.border        = Color(255, 226, 232, 242);
    l.text          = Color(255, 20, 28, 46);
    l.muted         = Color(255, 100, 112, 134);
    l.accent        = Color(255, 79, 98, 240);
    l.accent2       = Color(255, 14, 165, 233);
    l.accentSoft    = Color(28, 79, 98, 240);
    l.danger        = Color(255, 225, 56, 72);
    l.cap           = Color(255, 245, 247, 252);
    l.capLip        = Color(255, 212, 219, 232);
    l.capBorder     = Color(255, 218, 225, 237);
    l.hover         = Color(255, 238, 242, 250);
    l.trackOff      = Color(255, 203, 211, 224);
    l.kb1           = Color(255, 79, 70, 229);
    l.kb2           = Color(255, 14, 165, 233);
    l.ms1           = Color(255, 5, 150, 105);
    l.ms2           = Color(255, 20, 184, 166);
    l.wh1           = Color(255, 124, 58, 237);
    l.wh2           = Color(255, 219, 39, 119);
    l.dt1           = Color(255, 217, 119, 6);
    l.dt2           = Color(255, 234, 88, 12);
    l.green         = Color(255, 16, 185, 129);
    return l;
}

// ---- extra color themes (all dark-style) ----
static Theme MakeOcean() {
    Theme d = MakeDark();
    d.bg            = Color(255, 8, 17, 26);
    d.bgGlow1       = Color(30, 100, 200, 250);
    d.bgGlow2       = Color(18, 150, 160, 130);
    d.sidebar       = Color(255, 11, 22, 34);
    d.card          = Color(255, 14, 28, 42);
    d.border        = Color(255, 30, 52, 74);
    d.text          = Color(255, 232, 244, 252);
    d.muted         = Color(255, 130, 158, 184);
    d.accent        = Color(255, 56, 189, 248);
    d.accent2       = Color(255, 45, 212, 191);
    d.accentSoft    = Color(38, 56, 189, 248);
    d.danger        = Color(255, 251, 113, 133);
    d.cap           = Color(255, 19, 36, 52);
    d.capLip        = Color(255, 11, 22, 34);
    d.capBorder     = Color(255, 40, 66, 92);
    d.hover         = Color(255, 21, 40, 58);
    d.trackOff      = Color(255, 42, 66, 90);
    d.kb1           = Color(255, 56, 189, 248);
    d.kb2           = Color(255, 34, 211, 238);
    d.ms1           = Color(255, 16, 185, 129);
    d.ms2           = Color(255, 45, 212, 191);
    d.wh1           = Color(255, 59, 130, 246);
    d.wh2           = Color(255, 139, 92, 246);
    d.dt1           = Color(255, 250, 204, 21);
    d.dt2           = Color(255, 245, 158, 11);
    d.green         = Color(255, 52, 211, 153);
    return d;
}

static Theme MakeViolet() {
    Theme d = MakeDark();
    d.bg            = Color(255, 15, 10, 26);
    d.bgGlow1       = Color(38, 90, 220, 255);
    d.bgGlow2       = Color(160, 60, 220, 255);
    d.sidebar       = Color(255, 21, 14, 37);
    d.card          = Color(255, 28, 20, 48);
    d.border        = Color(255, 50, 38, 82);
    d.text          = Color(255, 242, 238, 252);
    d.muted         = Color(255, 152, 144, 180);
    d.accent        = Color(255, 168, 85, 247);
    d.accent2       = Color(255, 236, 72, 153);
    d.accentSoft    = Color(44, 168, 85, 247);
    d.danger        = Color(255, 251, 113, 133);
    d.cap           = Color(255, 38, 27, 62);
    d.capLip        = Color(255, 21, 14, 37);
    d.capBorder     = Color(255, 66, 50, 104);
    d.hover         = Color(255, 38, 28, 62);
    d.trackOff      = Color(255, 62, 50, 94);
    d.kb1           = Color(255, 139, 92, 246);
    d.kb2           = Color(255, 236, 72, 153);
    d.ms1           = Color(255, 16, 185, 129);
    d.ms2           = Color(255, 45, 212, 191);
    d.wh1           = Color(255, 99, 102, 241);
    d.wh2           = Color(255, 217, 70, 239);
    d.dt1           = Color(255, 250, 204, 21);
    d.dt2           = Color(255, 244, 114, 182);
    d.green         = Color(255, 52, 211, 153);
    return d;
}

static Theme MakeForest() {
    Theme d = MakeDark();
    d.bg            = Color(255, 8, 20, 15);
    d.bgGlow1       = Color(24, 160, 120, 200);
    d.bgGlow2       = Color(90, 200, 80, 160);
    d.sidebar       = Color(255, 12, 27, 20);
    d.card          = Color(255, 16, 36, 27);
    d.border        = Color(255, 30, 60, 46);
    d.text          = Color(255, 234, 248, 240);
    d.muted         = Color(255, 132, 168, 152);
    d.accent        = Color(255, 52, 211, 153);
    d.accent2       = Color(255, 163, 230, 53);
    d.accentSoft    = Color(38, 52, 211, 153);
    d.danger        = Color(255, 251, 113, 133);
    d.cap           = Color(255, 21, 44, 33);
    d.capLip        = Color(255, 12, 27, 20);
    d.capBorder     = Color(255, 42, 76, 58);
    d.hover         = Color(255, 23, 48, 36);
    d.trackOff      = Color(255, 44, 72, 58);
    d.kb1           = Color(255, 52, 211, 153);
    d.kb2           = Color(255, 74, 222, 128);
    d.ms1           = Color(255, 16, 185, 129);
    d.ms2           = Color(255, 74, 222, 128);
    d.wh1           = Color(255, 16, 185, 129);
    d.wh2           = Color(255, 163, 230, 53);
    d.dt1           = Color(255, 250, 204, 21);
    d.dt2           = Color(255, 132, 204, 22);
    d.green         = Color(255, 74, 222, 128);
    return d;
}

static Theme MakeRose() {
    Theme d = MakeDark();
    d.bg            = Color(255, 24, 11, 17);
    d.bgGlow1       = Color(220, 70, 110, 220);
    d.bgGlow2       = Color(250, 140, 80, 140);
    d.sidebar       = Color(255, 32, 15, 23);
    d.card          = Color(255, 44, 20, 30);
    d.border        = Color(255, 74, 36, 50);
    d.text          = Color(255, 252, 238, 242);
    d.muted         = Color(255, 184, 146, 158);
    d.accent        = Color(255, 251, 113, 133);
    d.accent2       = Color(255, 251, 191, 36);
    d.accentSoft    = Color(46, 251, 113, 133);
    d.danger        = Color(255, 248, 113, 113);
    d.cap           = Color(255, 56, 27, 38);
    d.capLip        = Color(255, 32, 15, 23);
    d.capBorder     = Color(255, 92, 48, 64);
    d.hover         = Color(255, 54, 26, 38);
    d.trackOff      = Color(255, 84, 50, 64);
    d.kb1           = Color(255, 244, 63, 94);
    d.kb2           = Color(255, 251, 146, 60);
    d.ms1           = Color(255, 244, 63, 94);
    d.ms2           = Color(255, 251, 113, 133);
    d.wh1           = Color(255, 217, 70, 239);
    d.wh2           = Color(255, 244, 63, 94);
    d.dt1           = Color(255, 251, 191, 36);
    d.dt2           = Color(255, 249, 115, 22);
    d.green         = Color(255, 52, 211, 153);
    return d;
}

static Theme MakeSunset() {
    Theme d = MakeDark();
    d.bg            = Color(255, 24, 14, 12);
    d.bgGlow1       = Color(34, 249, 115, 22);
    d.bgGlow2       = Color(22, 234, 179, 8);
    d.sidebar       = Color(255, 30, 18, 15);
    d.card          = Color(255, 40, 24, 19);
    d.border        = Color(255, 72, 44, 34);
    d.text          = Color(255, 254, 244, 234);
    d.muted         = Color(255, 186, 150, 134);
    d.accent        = Color(255, 251, 146, 60);
    d.accent2       = Color(255, 250, 204, 21);
    d.accentSoft    = Color(46, 251, 146, 60);
    d.danger        = Color(255, 248, 113, 113);
    d.cap           = Color(255, 54, 33, 26);
    d.capLip        = Color(255, 30, 18, 15);
    d.capBorder     = Color(255, 92, 58, 46);
    d.hover         = Color(255, 52, 31, 24);
    d.trackOff      = Color(255, 82, 54, 44);
    d.kb1           = Color(255, 249, 115, 22);
    d.kb2           = Color(255, 250, 204, 21);
    d.ms1           = Color(255, 244, 63, 94);
    d.ms2           = Color(255, 251, 146, 60);
    d.wh1           = Color(255, 236, 72, 153);
    d.wh2           = Color(255, 251, 146, 60);
    d.dt1           = Color(255, 250, 204, 21);
    d.dt2           = Color(255, 245, 158, 11);
    d.green         = Color(255, 163, 230, 53);
    return d;
}

// 0=Dark 1=Light 2=Ocean 3=Violet 4=Forest 5=Rose 6=Sunset
static const Theme* Palettes() {
    static Theme p[kThemeCount] = {MakeDark(), MakeLight(), MakeOcean(), MakeViolet(),
                                   MakeForest(), MakeRose(), MakeSunset()};
    return p;
}
static const Theme& Palette(int i) {
    if (i < 0 || i >= kThemeCount) i = 0;
    return Palettes()[i];
}

static Theme LerpTheme(const Theme& a, const Theme& b, float t) {
    Theme o;
    o.bg            = LerpColor(a.bg, b.bg, t);
    o.bgGlow1       = LerpColor(a.bgGlow1, b.bgGlow1, t);
    o.bgGlow2       = LerpColor(a.bgGlow2, b.bgGlow2, t);
    o.sidebar       = LerpColor(a.sidebar, b.sidebar, t);
    o.card          = LerpColor(a.card, b.card, t);
    o.cardHighlight = LerpColor(a.cardHighlight, b.cardHighlight, t);
    o.shadow        = LerpColor(a.shadow, b.shadow, t);
    o.border        = LerpColor(a.border, b.border, t);
    o.text          = LerpColor(a.text, b.text, t);
    o.muted         = LerpColor(a.muted, b.muted, t);
    o.accent        = LerpColor(a.accent, b.accent, t);
    o.accent2       = LerpColor(a.accent2, b.accent2, t);
    o.accentSoft    = LerpColor(a.accentSoft, b.accentSoft, t);
    o.danger        = LerpColor(a.danger, b.danger, t);
    o.cap           = LerpColor(a.cap, b.cap, t);
    o.capLip        = LerpColor(a.capLip, b.capLip, t);
    o.capBorder     = LerpColor(a.capBorder, b.capBorder, t);
    o.hover         = LerpColor(a.hover, b.hover, t);
    o.trackOff      = LerpColor(a.trackOff, b.trackOff, t);
    o.kb1           = LerpColor(a.kb1, b.kb1, t);
    o.kb2           = LerpColor(a.kb2, b.kb2, t);
    o.ms1           = LerpColor(a.ms1, b.ms1, t);
    o.ms2           = LerpColor(a.ms2, b.ms2, t);
    o.wh1           = LerpColor(a.wh1, b.wh1, t);
    o.wh2           = LerpColor(a.wh2, b.wh2, t);
    o.dt1           = LerpColor(a.dt1, b.dt1, t);
    o.dt2           = LerpColor(a.dt2, b.dt2, t);
    o.green         = LerpColor(a.green, b.green, t);
    return o;
}

// animated transition state
static Theme g_thFrom, g_thTo;
static float g_themeAnim = 1.0f;

static void UpdateTheme() {
    T = LerpTheme(g_thFrom, g_thTo, Clamp01(g_themeAnim));
}

// switch the palette with a smooth cross-fade (persisted)
static void SetTheme(int idx) {
    if (idx < 0 || idx >= kThemeCount) return;
    if (idx == g_settings.theme) return;
    g_thFrom = T;          // fade from whatever is on screen right now
    g_thTo = Palette(idx);
    g_themeAnim = 0.0f;
    g_settings.theme = idx;
    g_dirty = true;
    SaveAll();
}

// ================= fonts =================
static FontFamily* g_fam = nullptr;
static bool g_fontOk = false; // embedded Vazirmatn registered & usable
static Font *fTitle, *fMark, *fNav, *fHead, *fLabel, *fValue, *fSub, *fSmall, *fBtn, *fCap, *fCapNum, *fBadge, *fKeyMini, *fSec, *fNum;

const wchar_t* UiFontFamilyName() {
    return g_fontOk ? kmcFontFamilyName : L"Segoe UI";
}

void UiInit() {
    // Register the embedded Vazirmatn memory fonts (data stays valid for the
    // whole process — the arrays in font_embed.h are static).
    {
        static bool memFontsAdded = false;
        if (!memFontsAdded) {
            memFontsAdded = true;
            // AddFontMemResourceEx(buf, size, designvector-or-NULL, &count) —
            // signature verified against Wine's gdi32 implementation.
            DWORD n1 = 0, n2 = 0;
            HANDLE h1 = AddFontMemResourceEx((PVOID)kmcFontRegular, (DWORD)kmcFontRegularLen,
                                             nullptr, &n1);
            HANDLE h2 = AddFontMemResourceEx((PVOID)kmcFontBold, (DWORD)kmcFontBoldLen,
                                             nullptr, &n2);
            (void)h1; (void)h2; (void)n1; (void)n2;
        }
    }
    g_fam = new FontFamily(kmcFontFamilyName);
    g_fontOk = (g_fam->GetLastStatus() == Ok);
    if (!g_fontOk) { // never ship a broken UI — fall back to the system font
        delete g_fam;
        g_fam = new FontFamily(L"Segoe UI");
    }
    fTitle   = new Font(g_fam, 14.5f, FontStyleBold);
    fMark    = new Font(g_fam, 13.5f, FontStyleBold);
    fNav     = new Font(g_fam, 13.5f, FontStyleRegular);
    fHead    = new Font(g_fam, 22, FontStyleBold);
    fLabel   = new Font(g_fam, 10.5f, FontStyleBold);
    fValue   = new Font(g_fam, 33, FontStyleBold);
    fSub     = new Font(g_fam, 11.5f, FontStyleRegular);
    fSmall   = new Font(g_fam, 10.0f, FontStyleRegular);
    fBtn     = new Font(g_fam, 12.0f, FontStyleBold);
    fCap     = new Font(g_fam, 10.5f, FontStyleBold);
    fCapNum  = new Font(g_fam, 11.0f, FontStyleRegular);
    fBadge   = new Font(g_fam, 9.0f, FontStyleBold);
    fKeyMini = new Font(g_fam, 8.8f, FontStyleBold);
    fSec     = new Font(g_fam, 16.0f, FontStyleBold); // section titles
    fNum     = new Font(g_fam, 26.0f, FontStyleBold); // medium stat numbers

    g_thFrom = g_thTo = Palette(g_settings.theme);
    g_themeAnim = 1.0f;
    g_darkAnim = (g_settings.theme == 1) ? 0.0f : 1.0f;
    g_togAnim[0] = 0.0f; // row 0 is the theme swatch row (no toggle)
    g_togAnim[1] = g_settings.autostart ? 1.0f : 0.0f;
    g_togAnim[2] = g_settings.startMinimized ? 1.0f : 0.0f;
    g_togAnim[3] = g_settings.closeToTray ? 1.0f : 0.0f;
    g_togAnim[4] = g_settings.updateAuto ? 1.0f : 0.0f;
    g_ovTogEnable = g_settings.overlayEnabled ? 1.0f : 0.0f;
    g_ovTogLock = g_settings.overlayClickThrough ? 1.0f : 0.0f;
    g_ovTogMouse = g_settings.overlayMouse ? 1.0f : 0.0f;
    g_ovBgAnim = (float)g_settings.overlayBgMode;
    g_navPillY = (REAL)(TITLE_H + 16);
    SyncHueShadeFromTarget();
    UpdateTheme();

    // generated icon artwork
    g_titleIcon = LoadPng(kmc_app_icon_png, kmc_app_icon_png_len);
    const unsigned char* navs[6] = {kmc_nav0_png, kmc_nav1_png, kmc_nav2_png,
                                    kmc_nav3_png, kmc_nav4_png, kmc_nav5_png};
    const size_t navl[6] = {kmc_nav0_png_len, kmc_nav1_png_len, kmc_nav2_png_len,
                            kmc_nav3_png_len, kmc_nav4_png_len, kmc_nav5_png_len};
    for (int i = 0; i < 6; i++) g_navImg[i] = LoadPng(navs[i], navl[i]);
}

void UiOnShow() {
    g_pageAnim = 0.0f;
    g_dispKeys = (double)g_session.keys * 0.7;
    g_dispClicks = (double)g_session.clicks * 0.7;
    g_dispWheel = (double)g_session.wheel * 0.7;
    g_dispDist = (double)g_session.distance * 0.7;
}

void UiNotifyActivity(int kind, int code) {
    if (kind == ACT_KEY) {
        g_cardPulse[0] = 1.0f;
        g_lastKeyVk = code;
        g_lastKeyPulse = 1.0f;
        g_keyPulse[code] = 1.0f;
        g_sparkCurSec += 1.0f;
    } else if (kind == ACT_CLICK) {
        g_cardPulse[1] = 1.0f;
        if (code >= 1 && code <= 5) g_mousePulse[code] = 1.0f;
        g_sparkCurSec += 1.0f;
    } else if (kind == ACT_WHEEL) {
        g_cardPulse[2] = 1.0f;
        g_sparkCurSec += 0.4f;
    } else if (kind == ACT_MOVE) {
        // only the dashboard has a "movement" visual — don't wake the UI
        // from other tabs just because the mouse is moving elsewhere
        if (g_tab == 0) g_cardPulse[3] = std::max(g_cardPulse[3], 0.65f);
    }
}

static bool Hover(const RectF& r) {
    return g_mouseIn && g_mouse.x >= r.X && g_mouse.x < r.X + r.Width && g_mouse.y >= r.Y && g_mouse.y < r.Y + r.Height;
}

bool UiTick(float dt) {
    g_motion = 0.0f;
    g_time += dt;

    // remember test/reset state transitions so a single frame of change is
    // never missed by the idle detection
    static int prevTest = -1;
    int testNow = (g_clickTest.state != 0 ? 1 : 0) | (g_typeTest.state != 0 ? 2 : 0);
    if (prevTest != -1 && testNow != prevTest) g_motion += 1.0f;
    prevTest = testNow;
    if (g_tab == 3 && (testNow & 1) && g_clickTest.state == 1) g_motion += dt * 8.0f;
    if (g_tab == 3 && (testNow & 2) && g_typeTest.state == 1) g_motion += dt * 8.0f;

    TrackerTestTick(dt);
    g_themeAnim = ExpEase(g_themeAnim, 1.0f, 9.0f, dt);
    g_darkAnim = ExpEase(g_darkAnim, (g_settings.theme == 1) ? 0.0f : 1.0f, 10.0f, dt);
    if (g_pageAnim < 1.0f) {
        g_pageAnim = std::min(1.0f, g_pageAnim + dt * 4.2f);
        g_motion += dt * 4.2f;
    }
    g_scopeAnim = ExpEase(g_scopeAnim, g_scope ? 1.0f : 0.0f, 14.0f, dt);
    g_histSegAnim = ExpEase(g_histSegAnim, (float)g_histView, 16.0f, dt);
    {
        long long tk = 0;
        for (int i = 0; i < 24; i++) tk += g_histHourKeys[i];
        float gt = g_settings.dailyGoal > 0
            ? Clamp01((float)((double)tk / (double)g_settings.dailyGoal)) : 0.0f;
        g_goalAnim = ExpEase(g_goalAnim, gt, 6.0f, dt);
    }
    g_ovBgAnim = ExpEase(g_ovBgAnim, (float)g_settings.overlayBgMode, 14.0f, dt);
    g_navPillY = ExpEase(g_navPillY, (float)(TITLE_H + 16 + g_tab * 52), 16.0f, dt);

    for (int i = 0; i < 4; i++) g_cardPulse[i] = std::max(0.0f, g_cardPulse[i] - dt * 2.4f);
    g_lastKeyPulse = std::max(0.0f, g_lastKeyPulse - dt * 2.2f);
    for (int i = 0; i < 6; i++) g_mousePulse[i] = std::max(0.0f, g_mousePulse[i] - dt * 2.6f);
    for (auto it = g_keyPulse.begin(); it != g_keyPulse.end(); ) {
        it->second -= dt * 2.6f;
        if (it->second <= 0.0f) it = g_keyPulse.erase(it);
        else ++it;
    }

    double b;
    b = g_dispKeys;   g_dispKeys   += ((double)g_session.keys     - g_dispKeys)   * (1.0 - exp(-18.0 * dt));
    if (g_dispKeys - b > 0.0005 || b - g_dispKeys > 0.0005) g_motion += 1.0f;
    b = g_dispClicks; g_dispClicks += ((double)g_session.clicks   - g_dispClicks) * (1.0 - exp(-18.0 * dt));
    if (g_dispClicks - b > 0.0005 || b - g_dispClicks > 0.0005) g_motion += 1.0f;
    b = g_dispWheel;  g_dispWheel  += ((double)g_session.wheel    - g_dispWheel)  * (1.0 - exp(-18.0 * dt));
    if (g_dispWheel - b > 0.0005 || b - g_dispWheel > 0.0005) g_motion += 1.0f;
    b = g_dispDist;   g_dispDist   += ((double)g_session.distance - g_dispDist)   * (1.0 - exp(-14.0 * dt));
    if ((g_dispDist - b > 0.0005 || b - g_dispDist > 0.0005) && g_tab <= 1) g_motion += 1.0f;

    g_sparkTick += dt;
    while (g_sparkTick >= 1.0f) {
        g_sparkTick -= 1.0f;
        for (int i = 0; i < SPARK_N - 1; i++) g_sparkRaw[i] = g_sparkRaw[i + 1];
        g_sparkRaw[SPARK_N - 1] = g_sparkCurSec;
        g_sparkCurSec = 0.0f;
    }
    for (int i = 0; i < SPARK_N - 1; i++) g_sparkDisp[i] = ExpEase(g_sparkDisp[i], g_sparkRaw[i], 10.0f, dt);
    g_sparkDisp[SPARK_N - 1] = ExpEase(g_sparkDisp[SPARK_N - 1], std::max(g_sparkRaw[SPARK_N - 1], g_sparkCurSec), 14.0f, dt);

    if (g_scrollTarget < 0.0f) g_scrollTarget = 0.0f;
    if (g_scrollTarget > g_maxScroll) g_scrollTarget = g_maxScroll;
    g_scroll = ExpEase(g_scroll, g_scrollTarget, 18.0f, dt);

    bool tvals[5] = {false, g_settings.autostart, g_settings.startMinimized,
                     g_settings.closeToTray, g_settings.updateAuto};
    for (int i = 0; i < 5; i++) g_togAnim[i] = ExpEase(g_togAnim[i], tvals[i] ? 1.0f : 0.0f, 16.0f, dt);
    g_ovTogEnable = ExpEase(g_ovTogEnable, g_settings.overlayEnabled ? 1.0f : 0.0f, 16.0f, dt);
    g_ovTogLock   = ExpEase(g_ovTogLock, g_settings.overlayClickThrough ? 1.0f : 0.0f, 16.0f, dt);
    g_ovTogMouse  = ExpEase(g_ovTogMouse, g_settings.overlayMouse ? 1.0f : 0.0f, 16.0f, dt);
    g_hudTogAnim  = ExpEase(g_hudTogAnim, g_settings.hudEnabled ? 1.0f : 0.0f, 16.0f, dt);

    if (g_resetArmed && GetTickCount() - g_resetArmTick > 3000) g_resetArmed = false;
    if (g_resetArmed && g_tab == 5) g_motion += dt * 20.0f; // progress bar animates
    g_resetAnim = ExpEase(g_resetAnim, g_resetArmed ? 1.0f : 0.0f, 14.0f, dt);

    for (int i = 0; i < 6; i++) {
        RectF item(12, (REAL)(TITLE_H + 16 + i * 52), SIDE_W - 24, 44);
        g_navHover[i] = ExpEase(g_navHover[i], Hover(item) ? 1.0f : 0.0f, 15.0f, dt);
    }

    if (g_hwnd) {
        RECT rc; GetClientRect(g_hwnd, &rc);
        int W = rc.right - rc.left;
        RectF tb0((REAL)(W - 126), 10, 30, 30);
        RectF tb1((REAL)(W - 88), 10, 30, 30);
        RectF tb2((REAL)(W - 50), 10, 30, 30);
        g_titleHover[0] = ExpEase(g_titleHover[0], Hover(tb0) ? 1.0f : 0.0f, 16.0f, dt);
        g_titleHover[1] = ExpEase(g_titleHover[1], Hover(tb1) ? 1.0f : 0.0f, 16.0f, dt);
        g_titleHover[2] = ExpEase(g_titleHover[2], Hover(tb2) ? 1.0f : 0.0f, 16.0f, dt);

        REAL areaX = (REAL)SIDE_W, areaY = (REAL)TITLE_H, areaW = (REAL)(W - SIDE_W);
        if (g_tab == 0) {
            REAL cx = areaX + 28, cy = areaY + 92;
            REAL cw = (areaW - 56 - 16) / 2, ch = 144; // must match DrawDashboard
            RectF cr[4] = {
                RectF(cx, cy, cw, ch),
                RectF(cx + cw + 16, cy, cw, ch),
                RectF(cx, cy + ch + 16, cw, ch),
                RectF(cx + cw + 16, cy + ch + 16, cw, ch)
            };
            for (int i = 0; i < 4; i++) g_cardHover[i] = ExpEase(g_cardHover[i], Hover(cr[i]) ? 1.0f : 0.0f, 14.0f, dt);
            RectF copyBtn(areaX + areaW - 347, areaY + 28, 132, 34);
            g_copyHover = ExpEase(g_copyHover, Hover(copyBtn) ? 1.0f : 0.0f, 15.0f, dt);
            if (g_copyTick != 0 && GetTickCount() - g_copyTick < 1500)
                g_motion += dt * 8.0f; // keep "Copied!" animating
        } else {
            for (int i = 0; i < 4; i++) g_cardHover[i] = ExpEase(g_cardHover[i], 0.0f, 14.0f, dt);
            g_copyHover = ExpEase(g_copyHover, 0.0f, 15.0f, dt);
        }
        if (g_tab == 5) {
            REAL cardX = areaX + 28, cardY = areaY + 86, cardW = areaW - 56;
            for (int i = 0; i < 6; i++) {
                RectF row(cardX + 8, cardY + 8 + i * 68, cardW - 16, 66);
                g_rowHover[i] = ExpEase(g_rowHover[i], Hover(row) ? 1.0f : 0.0f, 15.0f, dt);
            }
            REAL by = cardY + 6 * 68 + 16 + 20;
            RectF b1(areaX + 28, by, 205, 44), b2(areaX + 28 + 219, by, 205, 44),
                  b3(areaX + 28 + 438, by, 205, 44);
            g_btnHover[0] = ExpEase(g_btnHover[0], Hover(b1) ? 1.0f : 0.0f, 15.0f, dt);
            g_btnHover[1] = ExpEase(g_btnHover[1], Hover(b2) ? 1.0f : 0.0f, 15.0f, dt);
            g_btnHover[2] = ExpEase(g_btnHover[2], Hover(b3) ? 1.0f : 0.0f, 15.0f, dt);
        } else {
            for (int i = 0; i < 6; i++) g_rowHover[i] = 0.0f;
            g_btnHover[0] = g_btnHover[1] = g_btnHover[2] = 0.0f;
        }
    }

    const Stats& S = (g_scope == 0 ? g_session : g_totals);
    long long kmx = 0;
    for (auto& kv : S.perKey) kmx = std::max(kmx, kv.second);
    for (auto& kv : S.perKey) {
        float tgt = kmx > 0 ? (float)kv.second / (float)kmx : 0.0f;
        g_keyBarAnim[kv.first] = ExpEase(g_keyBarAnim[kv.first], tgt, 12.0f, dt);
    }
    for (auto& kv : g_keyBarAnim) {
        if (S.perKey.find(kv.first) == S.perKey.end()) kv.second = ExpEase(kv.second, 0.0f, 12.0f, dt);
    }
    long long mmx = 0;
    for (int id = 1; id <= 5; id++) {
        auto it = S.perMouse.find(id);
        if (it != S.perMouse.end()) mmx = std::max(mmx, it->second);
    }
    for (int id = 1; id <= 5; id++) {
        auto it = S.perMouse.find(id);
        long long n = (it == S.perMouse.end()) ? 0 : it->second;
        float tgt = mmx > 0 ? (float)n / (float)mmx : 0.0f;
        g_mouseBarAnim[id] = ExpEase(g_mouseBarAnim[id], tgt, 12.0f, dt);
    }

    // pointer moved over the window: hover/tooltip/slider visuals may change
    if (g_mouseMoved) {
        g_motion += 1.0f;
        g_mouseMoved = false;
    }
    return g_motion > 0.004f;
}

// ================= drawing primitives =================
static GraphicsPath* RoundPath(const RectF& r, REAL rad) {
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
static void FillRound(Graphics* g, const RectF& r, REAL rad, const Color& c) {
    auto* p = RoundPath(r, rad); SolidBrush b(c); g->FillPath(&b, p); delete p;
}
static void FillRoundGrad(Graphics* g, const RectF& r, REAL rad, const Color& c1, const Color& c2, bool vertical = false) {
    auto* p = RoundPath(r, rad);
    PointF p1(r.X, r.Y);
    PointF p2(vertical ? r.X : r.X + r.Width, vertical ? r.Y + r.Height : r.Y + r.Height * 0.4f);
    LinearGradientBrush b(p1, p2, c1, c2);
    g->FillPath(&b, p);
    delete p;
}
static void StrokeRound(Graphics* g, const RectF& r, REAL rad, const Color& c, REAL w = 1.0f) {
    auto* p = RoundPath(r, rad); Pen pen(c, w); g->DrawPath(&pen, p); delete p;
}
static void DrawCardShadow(Graphics* g, const RectF& r, REAL rad) {
    for (int i = 3; i >= 1; --i) {
        REAL spread = (REAL)i * 2.2f;
        BYTE a = (BYTE)(T.shadow.GetA() / (i + 1));
        FillRound(g, RectF(r.X - spread * 0.35f, r.Y + (REAL)i * 1.6f, r.Width + spread * 0.7f, r.Height + spread * 0.6f),
                  rad + spread * 0.3f, WithAlpha(T.shadow, a));
    }
}
static void DrawTextC(Graphics* g, const std::wstring& s, Font* f, const Color& c, const RectF& r, int align = 1, bool middle = true) {
    SolidBrush b(c);
    StringFormat sf;
    sf.SetAlignment(align == 1 ? StringAlignmentCenter : (align == 2 ? StringAlignmentFar : StringAlignmentNear));
    sf.SetLineAlignment(middle ? StringAlignmentCenter : StringAlignmentNear);
    sf.SetTrimming(StringTrimmingEllipsisCharacter);
    g->DrawString(s.c_str(), -1, f, r, &sf, &b);
}
static void AddHot(const RectF& r, int id) {
    RECT rc{(LONG)r.X, (LONG)r.Y, (LONG)(r.X + r.Width), (LONG)(r.Y + r.Height)};
    g_hots.push_back({rc, id});
}
static long long GetKey(const Stats& s, int vk) { auto it = s.perKey.find(vk); return it == s.perKey.end() ? 0 : it->second; }
static long long GetMouse(const Stats& s, int id) { auto it = s.perMouse.find(id); return it == s.perMouse.end() ? 0 : it->second; }

// ================= custom vector icons =================
static void DrawThemeIcon(Graphics* g, const RectF& r, const Color& c) {
    PointF ctr(r.X + r.Width / 2, r.Y + r.Height / 2);
    auto st = g->Save();
    g->TranslateTransform(ctr.X, ctr.Y);
    g->RotateTransform((1.0f - g_darkAnim) * -45.0f);

    if (g_darkAnim > 0.05f) {
        Color sc = WithAlpha(c, (BYTE)(c.GetA() * g_darkAnim));
        SolidBrush b(sc);
        REAL cr = r.Width * (0.19f + 0.02f * g_darkAnim);
        g->FillEllipse(&b, RectF(-cr, -cr, cr * 2, cr * 2));
        Pen pen(sc, 1.7f);
        pen.SetStartCap(LineCapRound); pen.SetEndCap(LineCapRound);
        for (int i = 0; i < 8; i++) {
            REAL a = i * 3.14159265f / 4.f;
            REAL r1 = r.Width * 0.29f, r2 = r.Width * 0.40f;
            g->DrawLine(&pen, PointF(cosf(a) * r1, sinf(a) * r1), PointF(cosf(a) * r2, sinf(a) * r2));
        }
    }
    if (g_darkAnim < 0.95f) {
        Color mc = WithAlpha(c, (BYTE)(c.GetA() * (1.0f - g_darkAnim)));
        GraphicsPath mp;
        REAL mr = r.Width * 0.30f;
        mp.AddEllipse(RectF(-mr, -mr, mr * 2, mr * 2));
        Region reg(&mp);
        GraphicsPath cut;
        cut.AddEllipse(RectF(-mr * 0.25f, -mr * 1.15f, mr * 1.9f, mr * 1.9f));
        reg.Exclude(&cut);
        SolidBrush mb(mc);
        g->FillRegion(&mb, &reg);
    }
    g->Restore(st);
}

static void DrawMin(Graphics* g, const RectF& r, const Color& c) {
    Pen pen(c, 1.9f);
    pen.SetStartCap(LineCapRound); pen.SetEndCap(LineCapRound);
    g->DrawLine(&pen, PointF(r.X + r.Width * 0.30f, r.Y + r.Height * 0.56f), PointF(r.X + r.Width * 0.70f, r.Y + r.Height * 0.56f));
}
static void DrawClose(Graphics* g, const RectF& r, const Color& c) {
    Pen pen(c, 1.9f);
    pen.SetStartCap(LineCapRound); pen.SetEndCap(LineCapRound);
    g->DrawLine(&pen, PointF(r.X + r.Width * 0.33f, r.Y + r.Height * 0.33f), PointF(r.X + r.Width * 0.67f, r.Y + r.Height * 0.67f));
    g->DrawLine(&pen, PointF(r.X + r.Width * 0.67f, r.Y + r.Height * 0.33f), PointF(r.X + r.Width * 0.33f, r.Y + r.Height * 0.67f));
}

// Generated PNG glyph, tinted to the theme color via a color matrix.
// Falls back to the vector icon when the artwork is unavailable.
static bool DrawNavImage(Graphics* g, int idx, const RectF& r, const Color& c) {
    Bitmap* img = (idx >= 0 && idx < 6) ? g_navImg[idx] : nullptr;
    if (!img) return false;
    ImageAttributes ia;
    float tr = c.GetR() / 255.0f, tg = c.GetG() / 255.0f, tb = c.GetB() / 255.0f;
    ColorMatrix cm = {
        {{tr, 0, 0, 0, 0},
         {0, tg, 0, 0, 0},
         {0, 0, tb, 0, 0},
         {0, 0, 0, 1, 0},
         {0, 0, 0, 0, 1}}
    };
    ia.SetColorMatrix(&cm, ColorMatrixFlagsDefault);
    g->DrawImage(img, RectF(r.X, r.Y, r.Width, r.Height),
                 0, 0, (REAL)img->GetWidth(), (REAL)img->GetHeight(),
                 UnitPixel, &ia);
    return true;
}

static void DrawNavIcon(Graphics* g, int idx, const RectF& r, const Color& c) {
    if (DrawNavImage(g, idx, r, c)) return;
    SolidBrush b(c);
    Pen pen(c, 1.8f);
    pen.SetStartCap(LineCapRound); pen.SetEndCap(LineCapRound);
    if (idx == 0) { // Dashboard
        REAL s = r.Width * 0.34f, gap = r.Width * 0.14f;
        REAL x = r.X + r.Width * 0.15f, y = r.Y + r.Height * 0.15f;
        FillRound(g, RectF(x, y, s, s), 2.5f, c);
        FillRound(g, RectF(x + s + gap, y, s, s), 2.5f, WithAlpha(c, 190));
        FillRound(g, RectF(x, y + s + gap, s, s), 2.5f, WithAlpha(c, 190));
        FillRound(g, RectF(x + s + gap, y + s + gap, s, s), 2.5f, c);
    } else if (idx == 1) { // Details
        REAL bx = r.X + r.Width * 0.16f, bw = r.Width * 0.18f;
        REAL by = r.Y + r.Height * 0.84f;
        FillRound(g, RectF(bx, by - r.Height * 0.36f, bw, r.Height * 0.36f), 2.f, WithAlpha(c, 180));
        FillRound(g, RectF(bx + bw * 1.6f, by - r.Height * 0.68f, bw, r.Height * 0.68f), 2.f, c);
        FillRound(g, RectF(bx + bw * 3.2f, by - r.Height * 0.50f, bw, r.Height * 0.50f), 2.f, WithAlpha(c, 220));
    } else if (idx == 2) { // History (calendar)
        StrokeRound(g, RectF(r.X + 3, r.Y + 4, r.Width - 6, r.Height - 7), 3.5f, c, 1.7f);
        g->DrawLine(&pen, PointF(r.X + 4, r.Y + 9), PointF(r.X + r.Width - 4, r.Y + 9));
        for (int row = 0; row < 2; row++) {
            for (int col = 0; col < 3; col++) {
                g->FillEllipse(&b, RectF(r.X + 6.4f + col * 4.6f, r.Y + 12.2f + row * 4.4f, 2.4f, 2.4f));
            }
        }
    } else if (idx == 3) { // Lab (flask)
        GraphicsPath flask;
        PointF pts[6] = {
            PointF(r.X + r.Width * 0.40f, r.Y + r.Height * 0.14f),
            PointF(r.X + r.Width * 0.40f, r.Y + r.Height * 0.44f),
            PointF(r.X + r.Width * 0.18f, r.Y + r.Height * 0.84f),
            PointF(r.X + r.Width * 0.82f, r.Y + r.Height * 0.84f),
            PointF(r.X + r.Width * 0.60f, r.Y + r.Height * 0.44f),
            PointF(r.X + r.Width * 0.60f, r.Y + r.Height * 0.14f)
        };
        flask.AddLines(pts, 6);
        g->DrawPath(&pen, &flask);
        g->DrawLine(&pen, PointF(r.X + r.Width * 0.33f, r.Y + r.Height * 0.14f),
                            PointF(r.X + r.Width * 0.67f, r.Y + r.Height * 0.14f));
        g->DrawLine(&pen, PointF(r.X + r.Width * 0.27f, r.Y + r.Height * 0.66f),
                            PointF(r.X + r.Width * 0.73f, r.Y + r.Height * 0.66f));
    } else if (idx == 4) { // Overlay 2D keyboard
        StrokeRound(g, RectF(r.X + 2, r.Y + 4, r.Width - 4, r.Height - 8), 3.5f, c, 1.7f);
        for (int row = 0; row < 2; row++) {
            for (int col = 0; col < 3; col++) {
                g->FillRectangle(&b, RectF(r.X + 5.2f + col * 4.3f, r.Y + 7.2f + row * 3.6f, 2.5f, 2.2f));
            }
        }
        g->FillRectangle(&b, RectF(r.X + 6.5f, r.Y + 14.3f, r.Width - 13.0f, 2.0f));
    } else { // Settings
        g->DrawEllipse(&pen, RectF(r.X + r.Width * 0.30f, r.Y + r.Height * 0.30f, r.Width * 0.40f, r.Height * 0.40f));
        PointF ctr(r.X + r.Width / 2, r.Y + r.Height / 2);
        for (int i = 0; i < 6; i++) {
            REAL a = i * 3.14159265f / 3.f;
            g->DrawLine(&pen,
                PointF(ctr.X + cosf(a) * r.Width * 0.28f, ctr.Y + sinf(a) * r.Height * 0.28f),
                PointF(ctr.X + cosf(a) * r.Width * 0.44f, ctr.Y + sinf(a) * r.Height * 0.44f));
        }
    }
}

static void DrawCardBadgeIcon(Graphics* g, int idx, const RectF& r, const Color& c1, const Color& c2, float pulse) {
    FillRoundGrad(g, r, 11, WithAlpha(c1, (BYTE)(36 + pulse * 48)), WithAlpha(c2, (BYTE)(24 + pulse * 40)));
    StrokeRound(g, r, 11, WithAlpha(c1, (BYTE)(60 + pulse * 140)), 1.0f);
    Color ic = LerpColor(c1, Color(255, 255, 255, 255), pulse * 0.35f);
    Pen pen(ic, 1.7f);
    pen.SetStartCap(LineCapRound); pen.SetEndCap(LineCapRound);
    SolidBrush b(ic);
    if (idx == 0) {
        StrokeRound(g, RectF(r.X + 7, r.Y + 10, r.Width - 14, r.Height - 20), 3.5f, ic, 1.7f);
        for (int row = 0; row < 2; row++) {
            for (int col = 0; col < 4; col++) {
                g->FillRectangle(&b, RectF(r.X + 10.5f + col * 4.2f, r.Y + 13.5f + row * 4.2f, 2.4f, 2.4f));
            }
        }
        g->FillRectangle(&b, RectF(r.X + 12, r.Y + 21.5f, r.Width - 24, 2.2f));
    } else if (idx == 1) {
        StrokeRound(g, RectF(r.X + 11, r.Y + 7, r.Width - 22, r.Height - 14), 7.f, ic, 1.7f);
        g->DrawLine(&pen, PointF(r.X + r.Width / 2, r.Y + 8), PointF(r.X + r.Width / 2, r.Y + 16));
        g->DrawLine(&pen, PointF(r.X + 12, r.Y + 16), PointF(r.X + r.Width - 12, r.Y + 16));
    } else if (idx == 2) {
        StrokeRound(g, RectF(r.X + 13, r.Y + 11, r.Width - 26, r.Height - 22), 4.f, ic, 1.7f);
        g->DrawLine(&pen, PointF(r.X + r.Width / 2, r.Y + 6), PointF(r.X + r.Width / 2 - 3, r.Y + 9));
        g->DrawLine(&pen, PointF(r.X + r.Width / 2, r.Y + 6), PointF(r.X + r.Width / 2 + 3, r.Y + 9));
        g->DrawLine(&pen, PointF(r.X + r.Width / 2, r.Y + r.Height - 6), PointF(r.X + r.Width / 2 - 3, r.Y + r.Height - 9));
        g->DrawLine(&pen, PointF(r.X + r.Width / 2, r.Y + r.Height - 6), PointF(r.X + r.Width / 2 + 3, r.Y + r.Height - 9));
    } else {
        PointF pts[3] = { PointF(r.X + 11, r.Y + 9), PointF(r.X + 14, r.Y + 24), PointF(r.X + 24, r.Y + 17) };
        g->DrawPolygon(&pen, pts, 3);
        g->DrawLine(&pen, PointF(r.X + 19, r.Y + 21), PointF(r.X + 26, r.Y + 27));
    }
}

static void DrawKeycap(Graphics* g, const RectF& r, const std::wstring& label, bool active, float pulse, Font* font = nullptr) {
    Color lip = pulse > 0.01f ? LerpColor(T.capLip, T.accent, pulse * 0.45f) : T.capLip;
    Color face = pulse > 0.01f ? LerpColor(T.cap, T.accentSoft, pulse * 0.7f) : T.cap;
    Color brd = pulse > 0.01f ? LerpColor(T.capBorder, T.accent, pulse * 0.85f) : T.capBorder;

    FillRound(g, RectF(r.X, r.Y + 2.0f, r.Width, r.Height), 8, lip);
    RectF top(r.X, r.Y - pulse * 1.5f, r.Width, r.Height);
    FillRound(g, top, 8, face);
    StrokeRound(g, top, 8, brd, pulse > 0.05f ? 1.4f : 1.0f);
    Color txt = pulse > 0.1f ? LerpColor(T.text, T.accent2, pulse * 0.5f) : (active ? T.text : T.muted);
    DrawTextC(g, label, font ? font : fCap, txt, top);
}

static void DrawToggle(Graphics* g, const RectF& r, float anim) {
    Color track = LerpColor(T.trackOff, T.accent, anim);
    FillRound(g, r, r.Height / 2, track);
    if (anim > 0.05f) StrokeRound(g, r, r.Height / 2, WithAlpha(T.accent2, (BYTE)(90 * anim)), 1.0f);
    REAL d = r.Height - 6;
    REAL kx = LerpF(r.X + 3, r.X + r.Width - d - 3, anim);
    SolidBrush sh(Color(35, 0, 0, 0));
    g->FillEllipse(&sh, RectF(kx, r.Y + 4, d, d));
    SolidBrush b(Color(255, 255, 255, 255));
    g->FillEllipse(&b, RectF(kx, r.Y + 3, d, d));
}

// ================= title bar & sidebar =================
static void DrawTitleBar(Graphics* g, int W) {
    RectF mark(16, 12, 26, 26);
    if (g_titleIcon) {
        g->DrawImage(g_titleIcon, mark, 0, 0,
                     (REAL)g_titleIcon->GetWidth(), (REAL)g_titleIcon->GetHeight(), UnitPixel);
    } else {
        FillRoundGrad(g, mark, 8, T.kb1, T.kb2);
        DrawTextC(g, L"K", fMark, Color(255, 255, 255, 255), mark);
    }
    DrawTextC(g, L"KeyMouse Counter", fTitle, T.text, RectF(52, 0, 175, (REAL)TITLE_H), 0, true);

    RectF livePill(224, 15, 56, 20);
    FillRound(g, livePill, 10, WithAlpha(T.green, 28));
    StrokeRound(g, livePill, 10, WithAlpha(T.green, 75), 1.0f);
    float breath = 0.55f + 0.45f * sinf(g_time * 1.2f); // slow, calm breathing
    SolidBrush dotB(WithAlpha(T.green, (BYTE)(140 + 115 * breath)));
    g->FillEllipse(&dotB, RectF(livePill.X + 8, livePill.Y + 6.5f, 7, 7));
    DrawTextC(g, L"LIVE", fBadge, T.green, RectF(livePill.X + 16, livePill.Y, 36, livePill.Height));

    RectF themeBtn((REAL)(W - 126), 10, 30, 30);
    if (g_titleHover[0] > 0.01f) FillRound(g, themeBtn, 9, WithAlpha(T.hover, (BYTE)(255 * g_titleHover[0])));
    DrawThemeIcon(g, themeBtn, LerpColor(T.muted, T.text, g_titleHover[0]));
    AddHot(themeBtn, H_THEME);

    RectF minBtn((REAL)(W - 88), 10, 30, 30);
    if (g_titleHover[1] > 0.01f) FillRound(g, minBtn, 9, WithAlpha(T.hover, (BYTE)(255 * g_titleHover[1])));
    DrawMin(g, minBtn, LerpColor(T.muted, T.text, g_titleHover[1]));
    AddHot(minBtn, H_MIN);

    RectF closeBtn((REAL)(W - 50), 10, 30, 30);
    if (g_titleHover[2] > 0.01f) FillRound(g, closeBtn, 9, WithAlpha(T.danger, (BYTE)(255 * g_titleHover[2])));
    DrawClose(g, closeBtn, LerpColor(T.muted, Color(255, 255, 255, 255), g_titleHover[2]));
    AddHot(closeBtn, H_CLOSE);

    Pen pen(T.border, 1.f);
    g->DrawLine(&pen, PointF(0, TITLE_H - 0.5f), PointF((REAL)W, TITLE_H - 0.5f));
    // accent gradient hairline fading to the right — a quiet brand streak
    LinearGradientBrush lb(PointF(0, TITLE_H - 1.0f), PointF((REAL)W, TITLE_H - 1.0f),
                           WithAlpha(T.accent, 140), WithAlpha(T.accent, 0));
    Pen lp(&lb, 1.4f);
    g->DrawLine(&lp, PointF(0, TITLE_H - 0.7f), PointF((REAL)W, TITLE_H - 0.7f));
}

static void DrawSidebar(Graphics* g, int H) {
    // subtle vertical gradient so the rail feels deeper than a flat slab
    LinearGradientBrush sbg(PointF(0, (REAL)TITLE_H), PointF(0, (REAL)H),
                            T.sidebar, LerpColor(T.sidebar, T.bg, 0.45f));
    g->FillRectangle(&sbg, RectF(0, (REAL)TITLE_H, (REAL)SIDE_W, (REAL)(H - TITLE_H)));
    Pen pen(T.border, 1.f);
    g->DrawLine(&pen, PointF(SIDE_W - 0.5f, (REAL)TITLE_H), PointF(SIDE_W - 0.5f, (REAL)H));

    RectF pill(12, g_navPillY, SIDE_W - 24, 44);
    // soft breathing halo behind the active pill
    float pillBreath = 0.5f + 0.5f * sinf(g_time * 1.6f);
    SolidBrush halo(WithAlpha(T.accent, (BYTE)(16 + 14 * pillBreath)));
    g->FillEllipse(&halo, RectF(pill.X - 12, pill.Y - 8, pill.Width + 24, pill.Height + 16));
    FillRoundGrad(g, pill, 12, WithAlpha(T.accent, 62), WithAlpha(T.accent2, 34));
    StrokeRound(g, pill, 12, WithAlpha(T.accent, 110), 1.1f);
    FillRoundGrad(g, RectF(pill.X + 4, pill.Y + 10, 3.5f, 24), 2, T.kb1, T.kb2, true);

    const wchar_t* names[6] = {L"Dashboard", L"Details", L"History", L"Lab", L"2D Overlay", L"Settings"};
    for (int i = 0; i < 6; i++) {
        RectF item(12, (REAL)(TITLE_H + 16 + i * 52), SIDE_W - 24, 44);
        bool sel = (g_tab == i);
        if (!sel && g_navHover[i] > 0.01f) {
            FillRound(g, item, 12, WithAlpha(T.hover, (BYTE)(220 * g_navHover[i])));
        }
        float dist = fabsf(g_navPillY - item.Y) / 52.0f;
        float act = Clamp01(1.0f - dist);
        Color ic = LerpColor(LerpColor(T.muted, T.text, g_navHover[i]), T.accent, act);
        Color tc = LerpColor(T.text, T.accent, act * 0.85f);
        DrawNavIcon(g, i, RectF(item.X + 16, item.Y + 11, 22, 22), ic);
        DrawTextC(g, names[i], fNav, tc, RectF(item.X + 48, item.Y, item.Width - 52, item.Height), 0, true);
        AddHot(item, H_NAV0 + i);
    }

    auto now = std::chrono::steady_clock::now();
    auto dur = now - g_startTime;
    double mins = std::max(1.0 / 60.0, std::chrono::duration<double>(dur).count() / 60.0);
    long long apm = (long long)((double)(g_session.keys + g_session.clicks) / mins);

    RectF statusCard(14, (REAL)(H - 116), SIDE_W - 28, 86);
    FillRound(g, statusCard, 14, T.bg);
    StrokeRound(g, statusCard, 14, T.border);
    float breath = 0.5f + 0.5f * sinf(g_time * 1.0f);
    SolidBrush gbGlow(WithAlpha(T.green, (BYTE)(35 + 35 * breath)));
    g->FillEllipse(&gbGlow, RectF(statusCard.X + 11, statusCard.Y + 13, 14, 14));
    SolidBrush gb(T.green);
    g->FillEllipse(&gb, RectF(statusCard.X + 14.5f, statusCard.Y + 16.5f, 7, 7));

    DrawTextC(g, L"ACTIVE SESSION", fBadge, T.muted, RectF(statusCard.X + 30, statusCard.Y + 11, statusCard.Width - 40, 18), 0, true);
    DrawTextC(g, FormatDuration(dur), fTitle, T.text, RectF(statusCard.X + 14, statusCard.Y + 32, statusCard.Width - 28, 24), 0, true);
    DrawTextC(g, FormatNum(apm) + L" actions / min", fSmall, T.muted, RectF(statusCard.X + 14, statusCard.Y + 58, statusCard.Width - 28, 18), 0, true);
    DrawTextC(g, L"v" KMC_VERSION L" · Documents save", fSmall, T.muted, RectF(16, (REAL)(H - 24), SIDE_W - 32, 16), 0, true);
}

// ================= dashboard =================
static void StatCard(Graphics* g, int idx, const RectF& r, const std::wstring& label, const std::wstring& value,
                     const std::wstring& sub, const Color& c1, const Color& c2, float hover, float pulse) {
    RectF cardR(r.X, r.Y - hover * 2.5f, r.Width, r.Height);
    DrawCardShadow(g, cardR, 16);
    FillRound(g, cardR, 16, T.card);

    float glowAmt = std::max(hover * 0.45f, pulse);
    if (glowAmt > 0.01f) {
        auto* clipPath = RoundPath(cardR, 16);
        auto st = g->Save();
        g->SetClip(clipPath, CombineModeReplace);
        SolidBrush glowB(WithAlpha(c1, (BYTE)(glowAmt * 22)));
        g->FillEllipse(&glowB, RectF(cardR.X - 30, cardR.Y - 40, 170, 140));
        g->Restore(st);
        delete clipPath;
    }

    Color brd = LerpColor(T.border, c1, std::max(hover * 0.55f, pulse * 0.85f));
    StrokeRound(g, cardR, 16, brd, 1.0f + pulse * 0.7f);

    DrawCardBadgeIcon(g, idx, RectF(cardR.X + 18, cardR.Y + 16, 36, 36), c1, c2, pulse);
    DrawTextC(g, label, fLabel, T.muted, RectF(cardR.X + 64, cardR.Y + 16, cardR.Width - 82, 36), 0, true);
    DrawTextC(g, value, fValue, T.text, RectF(cardR.X + 18, cardR.Y + 60, cardR.Width - 36, 52), 0, true);
    DrawTextC(g, sub, fSub, T.muted, RectF(cardR.X + 18, cardR.Y + 118, cardR.Width - 36, 20), 0, true);
}

static void DrawSparklineCard(Graphics* g, const RectF& r) {
    DrawCardShadow(g, r, 16);
    FillRound(g, r, 16, T.card);
    const bool hv = Hover(r);
    StrokeRound(g, r, 16, hv ? LerpColor(T.border, T.accent, 0.55f) : T.border,
                hv ? 1.4f : 1.0f);

    // breathing live dot + label
    float liveBreath = 0.5f + 0.5f * sinf(g_time * 2.0f);
    SolidBrush liveB(WithAlpha(T.green, (BYTE)(120 + 120 * liveBreath)));
    g->FillEllipse(&liveB, RectF(r.X + 20, r.Y + 20, 8, 8));
    DrawTextC(g, L"LIVE ACTIVITY (30s)", fLabel, T.muted, RectF(r.X + 34, r.Y + 14, 220, 20), 0, true);
    float peak = 4.0f;
    for (int i = 0; i < SPARK_N; i++) peak = std::max(peak, g_sparkDisp[i]);
    wchar_t rateBuf[64];
    swprintf(rateBuf, 64, L"%.0f / sec · peak %.0f", g_sparkDisp[SPARK_N - 1], peak);
    DrawTextC(g, rateBuf, fSub, T.accent, RectF(r.X + r.Width - 174, r.Y + 14, 154, 20), 2, true);

    REAL px = r.X + 20, py = r.Y + 44, pw = r.Width - 40, ph = r.Height - 58;
    Pen gridPen(WithAlpha(T.border, 160), 1.0f);
    g->DrawLine(&gridPen, PointF(px, py + ph * 0.5f), PointF(px + pw, py + ph * 0.5f));
    g->DrawLine(&gridPen, PointF(px, py + ph), PointF(px + pw, py + ph));

    PointF pts[SPARK_N];
    for (int i = 0; i < SPARK_N; i++) {
        REAL x = px + pw * (REAL)i / (REAL)(SPARK_N - 1);
        REAL norm = Clamp01(g_sparkDisp[i] / peak);
        REAL y = py + ph - norm * (ph - 6.0f);
        pts[i] = PointF(x, y);
    }

    GraphicsPath area;
    area.AddLine(PointF(px, py + ph), pts[0]);
    area.AddCurve(pts, SPARK_N, 0.35f);
    area.AddLine(pts[SPARK_N - 1], PointF(px + pw, py + ph));
    area.CloseFigure();

    LinearGradientBrush fillB(PointF(px, py), PointF(px, py + ph), WithAlpha(T.kb1, 95), WithAlpha(T.kb2, 0));
    g->FillPath(&fillB, &area);

    GraphicsPath line;
    line.AddCurve(pts, SPARK_N, 0.35f);
    LinearGradientBrush strokeB(PointF(px, py), PointF(px + pw, py), T.kb1, T.kb2);
    Pen curvePen(&strokeB, 2.3f);
    curvePen.SetLineJoin(LineJoinRound);
    g->DrawPath(&curvePen, &line);

    PointF last = pts[SPARK_N - 1];
    SolidBrush halo(WithAlpha(T.kb2, 65));
    g->FillEllipse(&halo, RectF(last.X - 7, last.Y - 7, 14, 14));
    SolidBrush dot(T.kb2);
    g->FillEllipse(&dot, RectF(last.X - 3.5f, last.Y - 3.5f, 7, 7));
}

static void DrawTopKeysCard(Graphics* g, const RectF& r) {
    DrawCardShadow(g, r, 16);
    FillRound(g, r, 16, T.card);
    const bool hv = Hover(r);
    StrokeRound(g, r, 16, hv ? LerpColor(T.border, T.accent, 0.55f) : T.border,
                hv ? 1.4f : 1.0f);

    DrawTextC(g, L"TOP KEYS", fLabel, T.muted, RectF(r.X + 18, r.Y + 14, r.Width - 36, 20), 0, true);

    std::vector<std::pair<int, long long>> top;
    for (auto& kv : g_session.perKey) top.push_back(kv);
    std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.second > b.second; });

    REAL y = r.Y + 44;
    if (top.empty()) {
        DrawTextC(g, L"Start typing to see top keys", fSub, T.muted, RectF(r.X + 18, y + 14, r.Width - 36, 24), 0, true);
    } else {
        int showN = std::min((int)top.size(), 3);
        for (int i = 0; i < showN; i++) {
            float kp = 0.0f;
            auto it = g_keyPulse.find(top[i].first);
            if (it != g_keyPulse.end()) kp = it->second;
            DrawKeycap(g, RectF(r.X + 18, y + i * 30, 80, 23), KeyName(top[i].first), true, kp, fSmall);
            DrawTextC(g, FormatNum(top[i].second), fCapNum, T.accent, RectF(r.X + 106, y + i * 30, r.Width - 124, 23), 2, true);
        }
    }

    Pen div(T.border, 1.0f);
    g->DrawLine(&div, PointF(r.X + 18, r.Y + r.Height - 36), PointF(r.X + r.Width - 18, r.Y + r.Height - 36));
    std::wstring allTxt = L"All time: " + FormatNum(g_totals.keys) + L" keys · " + FormatNum(g_totals.clicks) + L" clicks";
    DrawTextC(g, allTxt, fSmall, T.muted, RectF(r.X + 18, r.Y + r.Height - 30, r.Width - 36, 20), 0, true);
}

// daily goal bar (click → Settings)
static void DrawGoalCard(Graphics* g, const RectF& r) {
    long long tk = 0;
    for (int i = 0; i < 24; i++) tk += g_histHourKeys[i];
    const long long goal = g_settings.dailyGoal;
    const bool on = goal > 0;
    const bool done = on && tk >= goal;
    const bool hv = Hover(r);
    float breath = 0.5f + 0.5f * sinf(g_time * 1.4f);

    DrawCardShadow(g, r, 16);
    FillRound(g, r, 16, T.card);
    Color brd = T.border;
    if (done) brd = WithAlpha(T.green, (BYTE)(90 + 120 * breath));
    else if (hv) brd = LerpColor(T.border, T.accent, 0.55f);
    StrokeRound(g, r, 16, brd, done ? 1.6f : 1.0f);

    DrawTextC(g, L"DAILY GOAL", fLabel, done ? T.green : (on ? T.muted : T.accent),
              RectF(r.X + 16, r.Y, 110, r.Height), 0, true);

    REAL bx = r.X + 130, bw = r.Width - 130 - 246 - 12;
    RectF track(bx, r.Y + r.Height / 2 - 5, bw, 10);
    FillRound(g, track, 5, T.trackOff);
    if (g_goalAnim > 0.01f) {
        RectF fillR(track.X, track.Y, std::max(10.0f, track.Width * g_goalAnim), track.Height);
        if (done) FillRoundGrad(g, fillR, 5, T.green, T.kb2, false);
        else FillRoundGrad(g, fillR, 5, T.kb1, T.kb2, false);
    }

    std::wstring val;
    Color vc;
    if (!on) {
        val = L"Off — click to set a daily goal";
        vc = T.muted;
    } else {
        long long pct = std::min(100LL, (tk * 100) / goal);
        val = FormatNum(tk) + L" / " + FormatNum(goal) + L" keys · " +
              std::to_wstring(pct) + L"%";
        vc = done ? T.green : T.text;
    }
    RectF valBox(r.X + r.Width - 246, r.Y, 230, r.Height);
    DrawTextC(g, val, fCap, vc, valBox, 2, true);
    if (done) { // vector checkmark left of the value (Vazirmatn has no ✓ glyph)
        StringFormat msf;
        RectF m;
        g->MeasureString(val.c_str(), -1, fCap, RectF(0, 0, 2000, 100), &msf, &m);
        REAL s = 11.0f;
        REAL cx = valBox.X + valBox.Width - m.Width - s - 7.0f;
        REAL cy = r.Y + r.Height / 2 - s / 2;
        PointF p[3] = {{cx, cy + s * 0.55f}, {cx + s * 0.36f, cy + s * 0.92f}, {cx + s, cy + s * 0.10f}};
        GraphicsPath chk;
        chk.AddLines(p, 3);
        Pen pen(T.green, 2.1f);
        pen.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        g->DrawPath(&pen, &chk);
    }
    AddHot(r, H_GOALSET);
}

// copy a plain-text snapshot of the current stats to the clipboard
static void CopySummaryToClipboard() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    long long tk = 0;
    for (int i = 0; i < 24; i++) tk += g_histHourKeys[i];
    wchar_t line[768];
    swprintf(line, 768,
             L"KeyMouse Counter v%s — %04d-%02d-%02d %02d:%02d\r\n"
             L"Keys: %lld (session %lld) · Clicks: %lld (session %lld) · Wheel: %lld\r\n"
             L"Distance: %s · CPS peak: %lld · APM peak: %lld\r\n"
             L"Daily goal: %s\r\n",
             KMC_VERSION, (int)st.wYear, (int)st.wMonth, (int)st.wDay,
             (int)st.wHour, (int)st.wMinute,
             g_totals.keys, g_session.keys, g_totals.clicks, g_session.clicks,
             g_totals.wheel, FormatDistance(g_totals.distance).c_str(),
             g_records.bestCps, g_records.bestApm,
             g_settings.dailyGoal > 0
                 ? (FormatNum(tk) + L" / " + FormatNum(g_settings.dailyGoal) + L" keys").c_str()
                 : L"off");
    if (!OpenClipboard(g_hwnd)) return;
    EmptyClipboard();
    size_t bytes = (wcslen(line) + 1) * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (h) {
        void* p = GlobalLock(h);
        if (p) {
            memcpy(p, line, bytes);
            GlobalUnlock(h);
            if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
        } else {
            GlobalFree(h);
        }
    }
    CloseClipboard();
    g_copyTick = GetTickCount();
}

static void DrawDashboard(Graphics* g, const RectF& area) {
    DrawTextC(g, L"Dashboard", fHead, T.text, RectF(area.X + 28, area.Y + 20, 280, 34), 0, true);
    DrawTextC(g, L"Real-time keyboard & mouse telemetry since launch", fSub, T.muted, RectF(area.X + 28, area.Y + 56, 380, 20), 0, true);

    // copy-summary pill (left of the LAST KEY box)
    {
        RectF cb(area.X + area.Width - 347, area.Y + 28, 132, 34);
        FillRound(g, cb, 11, LerpColor(WithAlpha(T.accent, 26), WithAlpha(T.accent, 66), g_copyHover));
        StrokeRound(g, cb, 11, WithAlpha(T.accent, (BYTE)(80 + 90 * g_copyHover)), 1.1f);
        const bool copied = g_copyTick != 0 && GetTickCount() - g_copyTick < 1500;
        DrawTextC(g, copied ? L"Copied!" : L"Copy summary", fBtn,
                  copied ? T.green : LerpColor(T.accent, T.text, g_copyHover * 0.35f), cb);
        AddHot(cb, H_COPYSUM);
    }

    if (g_lastKeyVk != 0) {
        RectF lbox(area.X + area.Width - 28 - 175, area.Y + 24, 175, 42);
        FillRound(g, lbox, 12, T.card);
        StrokeRound(g, lbox, 12, LerpColor(T.border, T.accent, g_lastKeyPulse * 0.8f));
        DrawTextC(g, L"LAST KEY", fBadge, T.muted, RectF(lbox.X + 12, lbox.Y, 64, lbox.Height), 0, true);
        DrawKeycap(g, RectF(lbox.X + 80, lbox.Y + 7, 82, 26), KeyName(g_lastKeyVk), true, g_lastKeyPulse, fSmall);
    }

    REAL cx = area.X + 28, cy = area.Y + 92;
    REAL cw = (area.Width - 56 - 16) / 2, ch = 144;
    StatCard(g, 0, RectF(cx, cy, cw, ch), L"KEYBOARD PRESSES",
             FormatNum((long long)llround(g_dispKeys)),
             FormatNum((long long)g_session.perKey.size()) + L" distinct keys pressed",
             T.kb1, T.kb2, g_cardHover[0], g_cardPulse[0]);

    StatCard(g, 1, RectF(cx + cw + 16, cy, cw, ch), L"MOUSE CLICKS",
             FormatNum((long long)llround(g_dispClicks)),
             L"Left " + FormatNum(GetMouse(g_session, 1)) + L"  ·  Right " + FormatNum(GetMouse(g_session, 2)),
             T.ms1, T.ms2, g_cardHover[1], g_cardPulse[1]);

    StatCard(g, 2, RectF(cx, cy + ch + 16, cw, ch), L"WHEEL SCROLLS",
             FormatNum((long long)llround(g_dispWheel)),
             L"scroll wheel notches",
             T.wh1, T.wh2, g_cardHover[2], g_cardPulse[2]);

    StatCard(g, 3, RectF(cx + cw + 16, cy + ch + 16, cw, ch), L"MOUSE DISTANCE",
             FormatDistance((long long)llround(g_dispDist)),
             L"total cursor travel",
             T.dt1, T.dt2, g_cardHover[3], g_cardPulse[3]);

    REAL gy = cy + 2 * ch + 16;
    DrawGoalCard(g, RectF(cx, gy, area.Width - 56, 44));
    REAL by = gy + 44 + 16;
    REAL bh = area.Y + area.Height - by - 22;
    REAL leftW = (area.Width - 56 - 16) * 0.61f;
    REAL rightW = (area.Width - 56 - 16) - leftW;
    DrawSparklineCard(g, RectF(cx, by, leftW, bh));
    DrawTopKeysCard(g, RectF(cx + leftW + 16, by, rightW, bh));
}

// ================= details =================
static const std::vector<int>& KeyList() {
    static std::vector<int> v;
    if (v.empty()) {
        v.push_back(VK_ESCAPE);
        for (int i = VK_F1; i <= VK_F12; i++) v.push_back(i);
        v.push_back(VK_OEM_3);
        for (int i = '0'; i <= '9'; i++) v.push_back(i);
        v.push_back(VK_OEM_MINUS); v.push_back(VK_OEM_PLUS); v.push_back(VK_BACK);
        v.push_back(VK_TAB);
        for (int i = 'A'; i <= 'Z'; i++) v.push_back(i);
        v.push_back(VK_OEM_4); v.push_back(VK_OEM_6); v.push_back(VK_OEM_5);
        v.push_back(VK_CAPITAL);
        v.push_back(VK_OEM_1); v.push_back(VK_OEM_7); v.push_back(VK_RETURN);
        v.push_back(VK_SHIFT);
        v.push_back(VK_OEM_COMMA); v.push_back(VK_OEM_PERIOD); v.push_back(VK_OEM_2);
        v.push_back(VK_CONTROL); v.push_back(VK_LWIN); v.push_back(VK_MENU); v.push_back(VK_SPACE);
        v.push_back(VK_LEFT); v.push_back(VK_UP); v.push_back(VK_RIGHT); v.push_back(VK_DOWN);
        v.push_back(VK_INSERT); v.push_back(VK_DELETE); v.push_back(VK_HOME); v.push_back(VK_END);
        v.push_back(VK_PRIOR); v.push_back(VK_NEXT);
        v.push_back(VK_SNAPSHOT); v.push_back(VK_SCROLL); v.push_back(VK_PAUSE);
        for (int i = VK_NUMPAD0; i <= VK_NUMPAD9; i++) v.push_back(i);
        v.push_back(VK_MULTIPLY); v.push_back(VK_ADD); v.push_back(VK_SUBTRACT); v.push_back(VK_DECIMAL); v.push_back(VK_DIVIDE);
        v.push_back(VK_APPS);
    }
    return v;
}

static void DrawMouseDiagram(Graphics* g, const RectF& card) {
    DrawCardShadow(g, card, 14);
    FillRound(g, card, 14, T.card);
    StrokeRound(g, card, 14, T.border);

    REAL mw = 68, mh = 104;
    REAL mx = card.X + 24, my = card.Y + (card.Height - mh) / 2;
    RectF body(mx, my, mw, mh);

    FillRound(g, body, 32, T.cap);
    StrokeRound(g, body, 32, T.capBorder, 1.3f);

    auto* clip = RoundPath(body, 32);
    auto st = g->Save();
    g->SetClip(clip, CombineModeReplace);

    if (g_mousePulse[1] > 0.01f) {
        SolidBrush lb(WithAlpha(T.ms1, (BYTE)(170 * g_mousePulse[1])));
        g->FillRectangle(&lb, RectF(mx, my, mw / 2, 46));
    }
    if (g_mousePulse[2] > 0.01f) {
        SolidBrush rb(WithAlpha(T.ms2, (BYTE)(170 * g_mousePulse[2])));
        g->FillRectangle(&rb, RectF(mx + mw / 2, my, mw / 2, 46));
    }
    g->Restore(st);
    delete clip;

    Pen div(T.capBorder, 1.2f);
    g->DrawLine(&div, PointF(mx + 4, my + 46), PointF(mx + mw - 4, my + 46));
    g->DrawLine(&div, PointF(mx + mw / 2, my + 2), PointF(mx + mw / 2, my + 46));

    float wp = std::max(g_mousePulse[3], g_cardPulse[2]);
    RectF wheelR(mx + mw / 2 - 5.5f, my + 14, 11, 22);
    FillRound(g, wheelR, 5, LerpColor(T.trackOff, T.wh1, wp));
    StrokeRound(g, wheelR, 5, LerpColor(T.capBorder, T.wh2, wp), 1.0f);

    FillRound(g, RectF(mx - 3, my + 38, 5, 16), 2, LerpColor(T.capBorder, T.ms1, g_mousePulse[5]));
    FillRound(g, RectF(mx - 3, my + 58, 5, 16), 2, LerpColor(T.capBorder, T.ms2, g_mousePulse[4]));

    REAL tx = mx + mw + 22, tw = card.Width - (tx - card.X) - 16;
    DrawTextC(g, L"LIVE MOUSE MAP", fBadge, T.muted, RectF(tx, card.Y + 14, tw, 16), 0, true);
    DrawTextC(g, L"Buttons light up live as you click or scroll.", fSmall, T.muted, RectF(tx, card.Y + 34, tw, 36), 0, false);

    const wchar_t* activeName = L"Waiting for click...";
    float bestP = 0.05f;
    const wchar_t* bnames[6] = {L"", L"Left Click", L"Right Click", L"Middle Click", L"Back (X1)", L"Forward (X2)"};
    for (int i = 1; i <= 5; i++) {
        if (g_mousePulse[i] > bestP) { bestP = g_mousePulse[i]; activeName = bnames[i]; }
    }
    if (g_cardPulse[2] > bestP) { bestP = g_cardPulse[2]; activeName = L"Wheel Scroll"; }
    RectF pill(tx, card.Y + card.Height - 38, tw, 24);
    FillRound(g, pill, 8, LerpColor(T.cap, WithAlpha(T.ms1, 45), bestP));
    DrawTextC(g, activeName, fSmall, LerpColor(T.muted, T.ms2, bestP), pill);
}

static void DrawDetails(Graphics* g, const RectF& area) {
    DrawTextC(g, L"Details", fHead, T.text, RectF(area.X + 28, area.Y + 20, 200, 34), 0, true);

    RectF seg(area.X + area.Width - 28 - 200, area.Y + 20, 200, 38);
    FillRound(g, seg, 12, T.cap);
    StrokeRound(g, seg, 12, T.capBorder);
    REAL halfW = (seg.Width - 6) / 2;
    RectF activePill(seg.X + 3 + halfW * g_scopeAnim, seg.Y + 3, halfW, seg.Height - 6);
    FillRoundGrad(g, activePill, 9, T.kb1, T.kb2);

    RectF s0(seg.X + 3, seg.Y + 3, halfW, seg.Height - 6);
    RectF s1(seg.X + 3 + halfW, seg.Y + 3, halfW, seg.Height - 6);
    DrawTextC(g, L"Session", fBtn, LerpColor(Color(255, 255, 255, 255), T.muted, g_scopeAnim), s0);
    DrawTextC(g, L"All time", fBtn, LerpColor(T.muted, Color(255, 255, 255, 255), g_scopeAnim), s1);
    AddHot(s0, H_SCOPE0);
    AddHot(s1, H_SCOPE1);

    const Stats& S = (g_scope == 0 ? g_session : g_totals);
    REAL top = area.Y + 74;
    REAL leftW = (area.Width - 56) * 0.57f;

    DrawTextC(g, L"KEYBOARD  ·  " + FormatNum(S.keys) + L" presses", fLabel, T.muted, RectF(area.X + 28, top, leftW, 20), 0, true);
    std::vector<std::pair<int, long long>> rows;
    for (int vk : KeyList()) rows.push_back({vk, GetKey(S, vk)});
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.second > b.second; });

    REAL listX = area.X + 28, listTop = top + 28, listW = leftW - 12;
    REAL listBottom = area.Y + area.Height - 16;
    REAL vpH = listBottom - listTop;
    REAL rowH = 38;
    REAL contentH = (REAL)rows.size() * rowH;
    g_maxScroll = std::max(0.0f, contentH - vpH);

    REAL barX = listX + 82 + 10, barW = listW - 82 - 10 - 66 - 8;
    auto state = g->Save();
    g->SetClip(Rect((INT)listX - 2, (INT)listTop - 2, (INT)listW + 4, (INT)vpH + 4), CombineModeReplace);
    g->TranslateTransform(0, -g_scroll);

    for (size_t i = 0; i < rows.size(); i++) {
        REAL y = listTop + (REAL)i * rowH;
        if (y + rowH < listTop + g_scroll - 10 || y > listTop + g_scroll + vpH + 10) continue;

        int vk = rows[i].first;
        long long cnt = rows[i].second;
        float kp = 0.0f;
        auto pit = g_keyPulse.find(vk);
        if (pit != g_keyPulse.end()) kp = pit->second;

        DrawKeycap(g, RectF(listX, y + 3, 82, 28), KeyName(vk), cnt > 0, kp);

        RectF bar(barX, y + 13, barW, 8);
        FillRound(g, bar, 4, T.cap);
        float ratio = g_keyBarAnim[vk];
        if (ratio > 0.002f) {
            REAL fw = std::max(8.0f, barW * ratio);
            FillRoundGrad(g, RectF(barX, y + 13, fw, 8), 4, T.kb1, T.kb2);
        }
        DrawTextC(g, FormatNum(cnt), fCapNum, cnt ? LerpColor(T.accent, T.kb2, kp) : T.muted,
                  RectF(barX + barW + 8, y + 2, 66, 30), 2, true);
    }
    g->Restore(state);

    if (g_maxScroll > 0.5f) {
        REAL sbX = listX + listW + 4;
        FillRound(g, RectF(sbX, listTop, 4, vpH), 2, T.cap);
        REAL thumbH = std::max(32.f, vpH * vpH / contentH);
        REAL thumbY = listTop + (vpH - thumbH) * (g_scroll / g_maxScroll);
        FillRound(g, RectF(sbX, thumbY, 4, thumbH), 2, T.muted);
    }

    REAL mxp = area.X + 28 + leftW + 24, mw = area.Width - 56 - leftW - 24;
    DrawTextC(g, L"MOUSE  ·  " + FormatNum(S.clicks) + L" clicks", fLabel, T.muted, RectF(mxp, top, mw, 20), 0, true);

    REAL my = top + 28;
    DrawMouseDiagram(g, RectF(mxp, my, mw, 130));
    my += 142;

    struct MRow { int id; const wchar_t* name; };
    MRow mrows[] = {{1, L"Left button"}, {2, L"Right button"}, {3, L"Middle button"}, {4, L"Back (X1)"}, {5, L"Forward (X2)"}};
    for (auto& r : mrows) {
        long long n = GetMouse(S, r.id);
        float mp = g_mousePulse[r.id];
        RectF row(mxp, my, mw, 50);
        FillRound(g, row, 12, T.card);
        StrokeRound(g, row, 12, LerpColor(T.border, T.ms1, mp * 0.85f));
        DrawTextC(g, r.name, fSub, T.text, RectF(row.X + 14, row.Y + 4, mw - 94, 22), 0, true);
        DrawTextC(g, FormatNum(n), fNav, LerpColor(T.ms1, T.ms2, mp), RectF(row.X + mw - 86, row.Y + 4, 72, 22), 2, true);
        RectF bar(row.X + 14, row.Y + 34, mw - 28, 6);
        FillRound(g, bar, 3, T.cap);
        float ratio = g_mouseBarAnim[r.id];
        if (ratio > 0.002f) {
            REAL fw = std::max(6.0f, (mw - 28) * ratio);
            FillRoundGrad(g, RectF(bar.X, bar.Y, fw, 6), 3, T.ms1, T.ms2);
        }
        my += 56;
    }

    REAL hw = (mw - 10) / 2;
    RectF wCard(mxp, my + 2, hw, 58), dCard(mxp + hw + 10, my + 2, hw, 58);
    FillRound(g, wCard, 12, T.card); StrokeRound(g, wCard, 12, T.border);
    DrawTextC(g, L"WHEEL", fBadge, T.muted, RectF(wCard.X + 12, wCard.Y + 8, hw - 24, 14), 0, true);
    DrawTextC(g, FormatNum(S.wheel), fTitle, T.wh1, RectF(wCard.X + 12, wCard.Y + 25, hw - 24, 24), 0, true);

    FillRound(g, dCard, 12, T.card); StrokeRound(g, dCard, 12, T.border);
    DrawTextC(g, L"DISTANCE", fBadge, T.muted, RectF(dCard.X + 12, dCard.Y + 8, hw - 24, 14), 0, true);
    DrawTextC(g, FormatDistance(S.distance), fTitle, T.dt1, RectF(dCard.X + 12, dCard.Y + 25, hw - 24, 24), 0, true);
}

// ================= history =================
static std::wstring Utf8ToW(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (n <= 0) return std::wstring(s.begin(), s.end());
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

// local date string for a day N days back ("YYYY-MM-DD")
static std::string DateMinus(int daysBack) {
    time_t t = time(nullptr);
    struct tm tmv = *localtime(&t);
    tmv.tm_mday -= daysBack;
    tmv.tm_isdst = -1;
    mktime(&tmv);
    char buf[16];
    strftime(buf, sizeof(buf), "%Y-%m-%d", &tmv);
    return buf;
}

static void DayTotals(const std::string& date, long long& k, long long& c) {
    k = 0; c = 0;
    if (date == g_histToday) {
        for (int i = 0; i < 24; i++) { k += g_histHourKeys[i]; c += g_histHourClicks[i]; }
    } else {
        auto it = g_histDays.find(date);
        if (it != g_histDays.end()) { k = it->second.keys; c = it->second.clicks; }
    }
}

static void DrawLegendDot(Graphics* g, const RectF& r, const Color& c, const std::wstring& label) {
    SolidBrush b(c);
    g->FillEllipse(&b, RectF(r.X, r.Y + 4, 9, 9));
    DrawTextC(g, label, fBadge, T.muted, RectF(r.X + 13, r.Y, 46, 17), 0, true);
}

// ================= history =================
static void HistCard(Graphics* g, const RectF& r) {
    DrawCardShadow(g, r, 16);
    FillRound(g, r, 16, T.card);
    const bool hv = Hover(r);
    StrokeRound(g, r, 16, hv ? LerpColor(T.border, T.accent, 0.55f) : T.border,
                hv ? 1.4f : 1.0f);
}

static std::wstring TruncName(const std::wstring& s, size_t n) {
    if (s.size() <= n) return s;
    return s.substr(0, n > 1 ? n - 1 : 1) + L"\x2026";
}

// compact stat tile: label / big value / sub line
static void HistMini(Graphics* g, const RectF& r, const std::wstring& label,
                     const std::wstring& value, Font* vf, const Color& vc,
                     const std::wstring& sub) {
    HistCard(g, r);
    DrawTextC(g, label, fLabel, T.muted, RectF(r.X + 16, r.Y + 12, r.Width - 32, 18), 0, true);
    DrawTextC(g, value, vf, vc, RectF(r.X + 16, r.Y + 32, r.Width - 32, 34), 0, true);
    DrawTextC(g, sub, fSub, T.muted, RectF(r.X + 16, r.Y + r.Height - 28, r.Width - 32, 20), 0, true);
}

// 14-day bar chart shared by Overview (compact) and Daily (full size)
static void DrawDailyChart(Graphics* g, const RectF& card, bool big) {
    HistCard(g, card);
    Font* tf = big ? fSec : fLabel;
    DrawTextC(g, L"DAILY ACTIVITY · LAST 14 DAYS", tf, T.muted,
              RectF(card.X + 20, card.Y + 14, 340, 26), 0, true);
    DrawLegendDot(g, RectF(card.X + card.Width - 176, card.Y + 16, 0, 0), T.kb1, L"Keys");
    DrawLegendDot(g, RectF(card.X + card.Width - 116, card.Y + 16, 0, 0), T.ms1, L"Clicks");

    const int N = 14;
    std::string dates[N];
    long long dk[N] = {0}, dc[N] = {0};
    long long maxV = 1, sumK = 0, sumC = 0;
    for (int i = 0; i < N; i++) {
        dates[i] = DateMinus(N - 1 - i);
        DayTotals(dates[i], dk[i], dc[i]);
        maxV = std::max(maxV, std::max(dk[i], dc[i]));
        sumK += dk[i];
        sumC += dc[i];
    }
    DrawTextC(g, FormatNum(sumK) + L" keys · " + FormatNum(sumC) + L" clicks",
              big ? fCap : fSmall, T.muted,
              RectF(card.X + card.Width - 250, card.Y + 44, 230, 18), 2, true);

    REAL px = card.X + 20, py = card.Y + (big ? 74 : 60);
    REAL pw = card.Width - 40, ph = card.Height - (big ? 74 : 60) - (big ? 36 : 30);
    Pen gridPen(WithAlpha(T.border, 150), 1.0f);
    g->DrawLine(&gridPen, PointF(px, py + ph), PointF(px + pw, py + ph));

    REAL groupW = pw / (REAL)N;
    REAL barW = std::min(big ? 20.0f : 13.0f, (groupW - 12.0f) / 2.0f);
    for (int i = 0; i < N; i++) {
        REAL gx = px + groupW * i;
        bool today = (dates[i] == g_histToday);
        if (today) FillRound(g, RectF(gx + 1, py - 4, groupW - 2, ph + 4), 6, WithAlpha(T.accent, 22));
        REAL hk = (REAL)dk[i] / (REAL)maxV * (ph - 6.0f);
        REAL hc = (REAL)dc[i] / (REAL)maxV * (ph - 6.0f);
        REAL bx = gx + (groupW - barW * 2 - 4) / 2.0f;
        if (dk[i] > 0) FillRoundGrad(g, RectF(bx, py + ph - hk, barW, hk), 3, T.kb1, T.kb2, true);
        if (dc[i] > 0) FillRoundGrad(g, RectF(bx + barW + 4, py + ph - hc, barW, hc), 3, T.ms1, T.ms2, true);

        std::wstring dlabel(dates[i].begin() + 8, dates[i].end()); // "DD"
        DrawTextC(g, dlabel, today ? fCap : (big ? fCap : fSmall), today ? T.accent : T.muted,
                  RectF(gx, py + ph + 6, groupW, big ? 22 : 18), 1, true);

        RectF hit(gx, py - 4, groupW, ph + 26);
        if (Hover(hit)) {
            std::wstring tip = L"  " + std::wstring(dates[i].begin(), dates[i].end()) +
                               L"  ·  " + FormatNum(dk[i]) + L" keys  ·  " + FormatNum(dc[i]) + L" clicks  ";
            float cw = big ? 6.4f : 5.0f;
            REAL tw = 24.0f + (REAL)tip.size() * cw;
            REAL tx = std::min(std::max(gx + groupW / 2 - tw / 2, px), px + pw - tw);
            RectF tipR(tx, py + 2, tw, big ? 28 : 24);
            FillRound(g, tipR, 8, T.cap);
            StrokeRound(g, tipR, 8, LerpColor(T.capBorder, T.accent, 0.6f));
            DrawTextC(g, tip, big ? fSub : fSmall, T.text, tipR);
        }
    }
}

// today's 24-hour stacked chart (compact + full size variants)
static void DrawHourlyChart(Graphics* g, const RectF& card, bool big) {
    HistCard(g, card);
    Font* tf = big ? fSec : fLabel;
    DrawTextC(g, L"HOURLY · TODAY", tf, T.muted, RectF(card.X + 20, card.Y + 14, 240, 26), 0, true);
    long long tk = 0, tc = 0;
    for (int i = 0; i < 24; i++) { tk += g_histHourKeys[i]; tc += g_histHourClicks[i]; }
    DrawTextC(g, FormatNum(tk) + L" keys · " + FormatNum(tc) + L" clicks", big ? fCap : fSmall, T.muted,
              RectF(card.X + card.Width - 250, card.Y + (big ? 44 : 36), 230, 18), 2, true);

    REAL hpx = card.X + 20, hpy = card.Y + (big ? 74 : 48);
    REAL hpw = card.Width - 40, hph = card.Height - (big ? 74 : 48) - (big ? 36 : 30);
    long long hmax = 1;
    int nowHour = 0;
    {
        SYSTEMTIME st;
        GetLocalTime(&st);
        nowHour = st.wHour;
    }
    for (int i = 0; i < 24; i++) hmax = std::max(hmax, g_histHourKeys[i] + g_histHourClicks[i]);
    Pen gridPen(WithAlpha(T.border, 150), 1.0f);
    g->DrawLine(&gridPen, PointF(hpx, hpy + hph), PointF(hpx + hpw, hpy + hph));

    REAL hgW = hpw / 24.0f;
    REAL hgBar = std::max(big ? 8.0f : 4.0f, hgW * 0.62f);
    for (int i = 0; i < 24; i++) {
        REAL total = (REAL)(g_histHourKeys[i] + g_histHourClicks[i]);
        REAL hh = total / (REAL)hmax * (hph - 6.0f);
        REAL hc2 = (REAL)g_histHourClicks[i] / (REAL)hmax * (hph - 6.0f);
        REAL bx = hpx + hgW * i + (hgW - hgBar) / 2.0f;
        if (i == nowHour && total > 0) {
            float nowBreath = 0.5f + 0.5f * sinf(g_time * 1.8f);
            FillRound(g, RectF(hpx + hgW * i + 1, hpy - 4, hgW - 2, hph + 4), 5,
                      WithAlpha(T.accent, (BYTE)(24 + 16 * nowBreath)));
        }
        if (hh > 0) {
            if (hh - hc2 > 0.5f) FillRoundGrad(g, RectF(bx, hpy + hph - hh, hgBar, hh - hc2), 3, T.kb1, T.kb2, true);
            if (hc2 > 0.5f) FillRoundGrad(g, RectF(bx, hpy + hph - hc2, hgBar, hc2), 3, T.ms1, T.ms2, true);
        }
        if (i % 6 == 0 || i == 23) {
            wchar_t hb[8];
            swprintf(hb, 8, L"%02d", i);
            DrawTextC(g, hb, big ? fCap : fSmall, big ? T.muted : T.muted,
                      RectF(hpx + hgW * i - 8, hpy + hph + 6, hgW + 16, big ? 22 : 16), 1, true);
        }
        RectF hhit(hpx + hgW * i, hpy - 4, hgW, hph + 24);
        if (Hover(hhit)) {
            wchar_t tip[96];
            swprintf(tip, 96, L"  %02d:00  ·  %lld keys  ·  %lld clicks  ",
                     i, g_histHourKeys[i], g_histHourClicks[i]);
            float cw = big ? 6.4f : 5.0f;
            REAL tw = 24.0f + (REAL)wcslen(tip) * cw;
            REAL tx = std::min(std::max(hpx + hgW * i + hgW / 2 - tw / 2, hpx), hpx + hpw - tw);
            RectF tipR(tx, hpy + 2, tw, big ? 28 : 24);
            FillRound(g, tipR, 8, T.cap);
            StrokeRound(g, tipR, 8, LerpColor(T.capBorder, T.accent, 0.6f));
            DrawTextC(g, tip, big ? fSub : fSmall, T.text, tipR);
        }
    }
}

// ---- view 0: overview (big stat tiles + compact chart) ----
static void DrawHistOverview(Graphics* g, const RectF& A) {
    long long tk = 0, tc = 0;
    for (int i = 0; i < 24; i++) { tk += g_histHourKeys[i]; tc += g_histHourClicks[i]; }

    long long k14 = 0, c14 = 0, bestK = 0, bestC = 0;
    int active90 = 0, act14 = 0;
    std::string bestDate;
    for (int i = 0; i < 90; i++) {
        std::string d = DateMinus(i);
        long long k = 0, c = 0;
        DayTotals(d, k, c);
        if (i < 14) { k14 += k; c14 += c; if (k + c > 0) act14++; }
        if (k + c > 0) active90++;
        if (k + c > bestK + bestC) { bestK = k; bestC = c; bestDate = d; }
    }
    int streak = 0;
    bool started = false;
    for (int i = 0; i < 365; i++) {
        long long k = 0, c = 0;
        DayTotals(DateMinus(i), k, c);
        if (k + c > 0) { streak++; started = true; }
        else if (started) break;
        else if (i > 0) break; // yesterday empty (today may still be zero)
    }

    REAL gap = 14;
    REAL c1w = (A.Width - 3 * gap) / 4;
    REAL y1 = A.Y, h1 = 140;

    // row 1 — four headline tiles
    for (int i = 0; i < 4; i++) {
        RectF r(A.X + i * (c1w + gap), y1, c1w, h1);
        HistCard(g, r);
    }
    {
        RectF r(A.X, y1, c1w, h1);
        DrawTextC(g, L"TODAY · KEYS", fLabel, T.muted, RectF(r.X + 16, r.Y + 14, r.Width - 32, 18), 0, true);
        DrawTextC(g, FormatNum(tk), fValue, T.kb1, RectF(r.X + 12, r.Y + 38, r.Width - 24, 44), 0, true);
        DrawTextC(g, L"clicks today: " + FormatNum(tc), fSub, T.muted,
                  RectF(r.X + 12, r.Y + h1 - 30, r.Width - 24, 20), 0, true);
    }
    {
        RectF r(A.X + (c1w + gap), y1, c1w, h1);
        DrawTextC(g, L"TODAY · CLICKS", fLabel, T.muted, RectF(r.X + 16, r.Y + 14, r.Width - 32, 18), 0, true);
        DrawTextC(g, FormatNum(tc), fValue, T.ms1, RectF(r.X + 12, r.Y + 38, r.Width - 24, 44), 0, true);
        DrawTextC(g, L"keys today: " + FormatNum(tk), fSub, T.muted,
                  RectF(r.X + 12, r.Y + h1 - 30, r.Width - 24, 20), 0, true);
    }
    {
        RectF r(A.X + 2 * (c1w + gap), y1, c1w, h1);
        DrawTextC(g, L"BEST DAY · ALL TIME", fLabel, T.muted, RectF(r.X + 16, r.Y + 14, r.Width - 32, 18), 0, true);
        if (bestK + bestC > 0) {
            DrawTextC(g, FormatNum(bestK + bestC), fValue, T.accent, RectF(r.X + 12, r.Y + 38, r.Width - 24, 44), 0, true);
            std::wstring md(bestDate.begin() + 5, bestDate.end()); // "MM-DD"
            DrawTextC(g, md + L"  ·  " + FormatNum(bestK) + L" keys · " + FormatNum(bestC) + L" clicks",
                      fCap, T.muted, RectF(r.X + 10, r.Y + 84, r.Width - 20, 16), 0, true);
            DrawTextC(g, L"highest total in one day", fSub, T.muted,
                      RectF(r.X + 12, r.Y + h1 - 30, r.Width - 24, 20), 0, true);
        } else {
            DrawTextC(g, L"—", fValue, T.muted, RectF(r.X + 12, r.Y + 38, r.Width - 24, 44), 0, true);
            DrawTextC(g, L"no activity recorded yet", fSub, T.muted,
                      RectF(r.X + 12, r.Y + h1 - 30, r.Width - 24, 20), 0, true);
        }
    }
    {
        RectF r(A.X + 3 * (c1w + gap), y1, c1w, h1);
        DrawTextC(g, L"ACTIVE STREAK", fLabel, T.muted, RectF(r.X + 16, r.Y + 14, r.Width - 32, 18), 0, true);
        DrawTextC(g, std::to_wstring(streak), fValue, T.accent2, RectF(r.X + 12, r.Y + 38, r.Width - 24, 44), 0, true);
        DrawTextC(g, streak == 1 ? L"day in a row" : L"days in a row", fSub, T.muted,
                  RectF(r.X + 12, r.Y + 84, r.Width - 24, 20), 0, true);
        DrawTextC(g, std::to_wstring(active90) + L" active days / 90", fCap, T.muted,
                  RectF(r.X + 12, r.Y + h1 - 30, r.Width - 24, 16), 0, true);
    }

    // row 2 — totals + top app
    REAL y2 = y1 + h1 + gap, h2 = 140;
    REAL c2w = (A.Width - 2 * gap) / 3;
    {
        RectF r(A.X, y2, c2w, h2);
        HistCard(g, r);
        DrawTextC(g, L"LAST 14 DAYS", fLabel, T.muted, RectF(r.X + 16, r.Y + 14, r.Width - 32, 18), 0, true);
        DrawTextC(g, FormatNum(k14 + c14), fNum, T.text, RectF(r.X + 12, r.Y + 36, r.Width - 24, 36), 0, true);
        DrawTextC(g, FormatNum(k14) + L" keys · " + FormatNum(c14) + L" clicks", fSub, T.muted,
                  RectF(r.X + 12, r.Y + 82, r.Width - 24, 20), 0, true);
        DrawTextC(g, L"daily avg over " + std::to_wstring(act14) + L" active days", fCap, T.muted,
                  RectF(r.X + 12, r.Y + h2 - 28, r.Width - 24, 16), 0, true);
    }
    {
        RectF r(A.X + c2w + gap, y2, c2w, h2);
        HistCard(g, r);
        DrawTextC(g, L"ALL-TIME TOTAL", fLabel, T.muted, RectF(r.X + 16, r.Y + 14, r.Width - 32, 18), 0, true);
        DrawTextC(g, FormatNum(g_totals.keys + g_totals.clicks), fNum, T.accent,
                  RectF(r.X + 12, r.Y + 36, r.Width - 24, 36), 0, true);
        DrawTextC(g, FormatNum(g_totals.keys) + L" keys · " + FormatNum(g_totals.clicks) + L" clicks",
                  fSub, T.muted, RectF(r.X + 12, r.Y + 82, r.Width - 24, 20), 0, true);
        DrawTextC(g, L"wheel " + FormatNum(g_totals.wheel) + L" · " + FormatDistance(g_totals.distance),
                  fCap, T.muted, RectF(r.X + 12, r.Y + h2 - 28, r.Width - 24, 16), 0, true);
    }
    {
        RectF r(A.X + 2 * (c2w + gap), y2, c2w, h2);
        HistCard(g, r);
        DrawTextC(g, L"TOP APP · ALL TIME", fLabel, T.muted, RectF(r.X + 16, r.Y + 14, r.Width - 32, 18), 0, true);
        std::vector<std::pair<std::string, AppStat>> ranked(g_appTotals.begin(), g_appTotals.end());
        std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
            return (a.second.keys + a.second.clicks) > (b.second.keys + b.second.clicks);
        });
        if (ranked.empty()) {
            DrawTextC(g, L"—", fNum, T.muted, RectF(r.X + 12, r.Y + 36, r.Width - 24, 36), 0, true);
            DrawTextC(g, L"start using apps to see stats", fSub, T.muted,
                      RectF(r.X + 12, r.Y + 82, r.Width - 24, 20), 0, true);
        } else {
            const auto& top = ranked[0];
            long long tot = top.second.keys + top.second.clicks;
            DrawTextC(g, TruncName(Utf8ToW(top.first), 16), fTitle, T.text,
                      RectF(r.X + 12, r.Y + 38, r.Width - 24, 26), 0, true);
            DrawTextC(g, FormatNum(tot) + L" actions", fSub, T.accent,
                      RectF(r.X + 12, r.Y + 74, r.Width - 24, 20), 0, true);
            DrawTextC(g, FormatNum(top.second.keys) + L" keys · " + FormatNum(top.second.clicks) + L" clicks",
                      fCap, T.muted, RectF(r.X + 12, r.Y + h2 - 28, r.Width - 24, 16), 0, true);
        }
    }

    // row 3 — compact 14-day chart
    REAL y3 = y2 + h2 + gap;
    REAL h3 = A.Y + A.Height - y3;
    DrawDailyChart(g, RectF(A.X, y3, A.Width, h3), false);
}

// ---- view 1: daily (summary strip + full chart) ----
static void DrawHistDaily(Graphics* g, const RectF& A) {
    long long k14 = 0, c14 = 0;
    int act14 = 0;
    for (int i = 0; i < 14; i++) {
        long long k = 0, c = 0;
        DayTotals(DateMinus(i), k, c);
        k14 += k;
        c14 += c;
        if (k + c > 0) act14++;
    }
    REAL gap = 14, h1 = 92;
    REAL sw = (A.Width - 2 * gap) / 3;
    HistMini(g, RectF(A.X, A.Y, sw, h1), L"KEYS · 14 DAYS", FormatNum(k14), fNum, T.kb1,
             L"total keystrokes this fortnight");
    HistMini(g, RectF(A.X + sw + gap, A.Y, sw, h1), L"CLICKS · 14 DAYS", FormatNum(c14), fNum, T.ms1,
             L"total mouse clicks this fortnight");
    long long avg = act14 > 0 ? (k14 + c14) / act14 : 0;
    HistMini(g, RectF(A.X + 2 * (sw + gap), A.Y, sw, h1), L"DAILY AVERAGE", FormatNum(avg), fNum, T.accent,
             L"actions over " + std::to_wstring(act14) + L" active days");
    DrawDailyChart(g, RectF(A.X, A.Y + h1 + gap, A.Width, A.Height - h1 - gap), true);
}

// ---- view 2: hourly ----
static void DrawHistHourly(Graphics* g, const RectF& A) {
    long long tk = 0, tc = 0;
    int busy = 0;
    long long busyV = 0;
    for (int i = 0; i < 24; i++) {
        tk += g_histHourKeys[i];
        tc += g_histHourClicks[i];
        long long v = g_histHourKeys[i] + g_histHourClicks[i];
        if (v > busyV) { busyV = v; busy = i; }
    }
    REAL gap = 14, h1 = 92;
    REAL sw = (A.Width - 2 * gap) / 3;
    HistMini(g, RectF(A.X, A.Y, sw, h1), L"KEYS TODAY", FormatNum(tk), fNum, T.kb1,
             L"keystrokes since midnight");
    HistMini(g, RectF(A.X + sw + gap, A.Y, sw, h1), L"CLICKS TODAY", FormatNum(tc), fNum, T.ms1,
             L"mouse clicks since midnight");
    wchar_t bh[8];
    swprintf(bh, 8, L"%02d:00", busy);
    HistMini(g, RectF(A.X + 2 * (sw + gap), A.Y, sw, h1), L"BUSIEST HOUR",
             busyV > 0 ? bh : L"—", fNum, T.accent,
             busyV > 0 ? FormatNum(busyV) + L" actions in that hour" : L"no activity yet today");
    DrawHourlyChart(g, RectF(A.X, A.Y + h1 + gap, A.Width, A.Height - h1 - gap), true);
}

// ---- view 3: per-app leaderboard ----
static void DrawHistApps(Graphics* g, const RectF& A) {
    HistCard(g, A);
    DrawTextC(g, L"TOP APPS · ALL TIME", fSec, T.muted, RectF(A.X + 20, A.Y + 14, 320, 26), 0, true);

    std::vector<std::pair<std::string, AppStat>> ranked(g_appTotals.begin(), g_appTotals.end());
    std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        return (a.second.keys + a.second.clicks) > (b.second.keys + b.second.clicks);
    });
    long long grand = 0;
    for (auto& kv : g_appTotals) grand += kv.second.keys + kv.second.clicks;
    DrawTextC(g, std::to_wstring(ranked.size()) + L" programs · " + FormatNum(grand) + L" actions total",
              fSub, T.muted, RectF(A.X + A.Width - 340, A.Y + 16, 320, 22), 2, true);

    if (ranked.empty()) {
        DrawTextC(g, L"Start using your apps — every keystroke and click is attributed to the active program.",
                  fSub, T.muted, RectF(A.X + 24, A.Y + A.Height / 2 - 14, A.Width - 48, 28), 1, true);
        return;
    }

    REAL rowH = 48;
    int showN = (int)std::min(ranked.size(), (size_t)((A.Height - 64) / rowH));
    long long amax = 1;
    for (int i = 0; i < showN; i++)
        amax = std::max(amax, ranked[i].second.keys + ranked[i].second.clicks);

    REAL ry = A.Y + 54;
    for (int i = 0; i < showN; i++) {
        const std::string& name = ranked[i].first;
        const AppStat& as = ranked[i].second;
        long long total = as.keys + as.clicks;
        long long sess = 0;
        auto sit = g_appSession.find(name);
        if (sit != g_appSession.end()) sess = sit->second.keys + sit->second.clicks;

        RectF row(A.X + 16, ry, A.Width - 32, rowH - 6);
        FillRound(g, row, 10, WithAlpha(T.cap, 150));
        REAL ratio = grand > 0 ? (REAL)total / (REAL)amax : 0.0f;
        if (ratio > 0.01f) {
            auto* clip = RoundPath(row, 10);
            auto st = g->Save();
            g->SetClip(clip, CombineModeReplace);
            FillRoundGrad(g, RectF(row.X, row.Y, std::max(10.0f, row.Width * ratio), row.Height),
                          10, WithAlpha(T.kb1, 70), WithAlpha(T.kb2, 24));
            g->Restore(st);
            delete clip;
        }
        // rank badge
        wchar_t rk[8];
        swprintf(rk, 8, L"%d", i + 1);
        DrawTextC(g, rk, fCap, i == 0 ? T.accent : T.muted,
                  RectF(row.X + 10, row.Y + 6, 26, 16), 0, true);

        std::wstring label = TruncName(Utf8ToW(name), 30);
        if (sess > 0) label += L"  ·  +" + FormatNum(sess) + L" now";
        DrawTextC(g, label, fNav, T.text, RectF(row.X + 44, row.Y + 4, row.Width - 170, 20), 0, true);
        DrawTextC(g, FormatNum(total), fTitle, T.accent,
                  RectF(row.X + row.Width - 118, row.Y + 3, 106, 22), 2, true);

        int pct = grand > 0 ? (int)((total * 100) / grand) : 0;
        DrawTextC(g, FormatNum(as.keys) + L" keys · " + FormatNum(as.clicks) + L" clicks  ·  " +
                         std::to_wstring(pct) + L"% of all",
                  fCap, T.muted, RectF(row.X + 44, row.Y + 24, row.Width - 60, 16), 0, true);
        ry += rowH;
    }
}

// ---- view 4: personal records + lab shortcut ----
static void DrawHistRecords(Graphics* g, const RectF& A) {
    REAL gap = 14, h1 = 176;
    REAL w3 = (A.Width - 2 * gap) / 3;
    struct Rec { const wchar_t* lab; long long val; const wchar_t* sub; Color c; };
    Rec r1[3] = {
        {L"BEST CPS", g_records.bestCps, L"peak left clicks in any 1-second window", T.ms1},
        {L"BEST · 10 SECONDS", g_records.bestClicks10s, L"peak left clicks in any 10-second window", T.ms2},
        {L"BEST APM", g_records.bestApm, L"peak actions (keys + clicks) per minute", T.kb1},
    };
    for (int i = 0; i < 3; i++) {
        RectF r(A.X + i * (w3 + gap), A.Y, w3, h1);
        HistCard(g, r);
        DrawTextC(g, r1[i].lab, fLabel, T.muted, RectF(r.X + 16, r.Y + 16, r.Width - 32, 18), 0, true);
        bool has = r1[i].val > 0;
        DrawTextC(g, has ? FormatNum(r1[i].val) : L"—", fValue,
                  has ? r1[i].c : T.muted, RectF(r.X + 12, r.Y + 46, r.Width - 24, 46), 0, true);
        DrawTextC(g, has ? L"record held" : L"no record yet", fCap, has ? T.accent : T.muted,
                  RectF(r.X + 16, r.Y + 104, r.Width - 32, 16), 0, true);
        DrawTextC(g, r1[i].sub, fSub, T.muted, RectF(r.X + 16, r.Y + 130, r.Width - 32, 34), 0, false);
    }

    REAL y2 = A.Y + h1 + gap, h2 = 176;
    REAL w2 = (A.Width - gap) / 2;
    {
        RectF r(A.X, y2, w2, h2);
        HistCard(g, r);
        DrawTextC(g, L"CLICK TEST · 5 SECONDS", fLabel, T.muted, RectF(r.X + 16, r.Y + 16, r.Width - 32, 18), 0, true);
        bool has = g_records.clickTest > 0;
        DrawTextC(g, has ? FormatNum(g_records.clickTest) : L"—", fValue, has ? T.ms1 : T.muted,
                  RectF(r.X + 12, r.Y + 46, r.Width - 24, 46), 0, true);
        DrawTextC(g, has ? L"clicks in the best full run" : L"run it in the Lab to set a record",
                  fCap, has ? T.accent : T.muted, RectF(r.X + 16, r.Y + 104, r.Width - 32, 16), 0, true);
        std::wstring avg = g_clickTest.runs > 0
            ? L"average of " + std::to_wstring(g_clickTest.runs) + L" runs: " +
 std::to_wstring(g_clickTest.total / g_clickTest.runs) + L" clicks"
            : L"no completed runs yet";
        DrawTextC(g, avg, fSub, T.muted, RectF(r.X + 16, r.Y + 130, r.Width - 32, 34), 0, false);
    }
    {
        RectF r(A.X + w2 + gap, y2, w2, h2);
        HistCard(g, r);
        DrawTextC(g, L"TYPING TEST · 5 SECONDS", fLabel, T.muted, RectF(r.X + 16, r.Y + 16, r.Width - 32, 18), 0, true);
        bool has = g_records.typeTest > 0;
        DrawTextC(g, has ? FormatNum(g_records.typeTest) : L"—", fValue, has ? T.kb1 : T.muted,
                  RectF(r.X + 12, r.Y + 46, r.Width - 24, 46), 0, true);
        DrawTextC(g, has ? L"keys in the best full run" : L"run it in the Lab to set a record",
                  fCap, has ? T.accent : T.muted, RectF(r.X + 16, r.Y + 104, r.Width - 32, 16), 0, true);
        std::wstring avg = g_typeTest.runs > 0
            ? L"average of " + std::to_wstring(g_typeTest.runs) + L" runs: " +
              std::to_wstring(g_typeTest.total / g_typeTest.runs) + L" keys"
            : L"no completed runs yet";
        DrawTextC(g, avg, fSub, T.muted, RectF(r.X + 16, r.Y + 130, r.Width - 32, 34), 0, false);
    }

    // shortcut to the lab
    REAL y3 = y2 + h2 + gap;
    RectF btn(A.X, y3 + 56, 260, 48);
    bool hv = Hover(btn);
    FillRound(g, btn, 13, hv ? T.accent : T.accentSoft);
    StrokeRound(g, btn, 13, LerpColor(T.accent, T.accent2, hv ? 1.0f : 0.0f), 1.6f);
    DrawTextC(g, L"Open CPS & Typing Lab", fBtn, hv ? Color(255, 255, 255, 255) : T.accent, btn);
    AddHot(btn, H_HIST_LAB);

    RectF btn2(A.X + 274, y3 + 56, 200, 48);
    bool hv2 = Hover(btn2);
    FillRound(g, btn2, 13, hv2 ? T.hover : T.cap);
    StrokeRound(g, btn2, 13, hv2 ? T.accent : T.capBorder, 1.4f);
    DrawTextC(g, L"Export CSV", fBtn, hv2 ? T.accent : T.text, btn2);
    AddHot(btn2, H_EXPORTCSV);

    DrawTextC(g, L"Runs update your records · CSV exports all your data",
              fSub, T.muted, RectF(A.X + 488, y3 + 62, A.Width - 488, 36), 0, true);
}

// ================= history tab =================
static void DrawHistory(Graphics* g, const RectF& area) {
    DrawTextC(g, L"History", fHead, T.text, RectF(area.X + 28, area.Y + 20, 240, 34), 0, true);
    DrawTextC(g, L"Trends, records and per-app stats — pick a section below", fSub, T.muted,
              RectF(area.X + 28, area.Y + 56, 480, 20), 0, true);

    // segmented control (5 sections)
    const wchar_t* segs[5] = {L"Overview", L"Daily", L"Hourly", L"Apps", L"Records"};
    REAL segW = 448, segH = 38;
    RectF seg(area.X + area.Width - 28 - segW, area.Y + 22, segW, segH);
    FillRound(g, seg, 12, T.cap);
    StrokeRound(g, seg, 12, T.capBorder);
    REAL pw = (seg.Width - 6) / 5;
    RectF pill(seg.X + 3 + pw * g_histSegAnim, seg.Y + 3, pw, seg.Height - 6);
    FillRoundGrad(g, pill, 9, T.kb1, T.kb2);
    for (int i = 0; i < 5; i++) {
        RectF sb(seg.X + 3 + pw * i, seg.Y + 3, pw, seg.Height - 6);
        float on = 1.0f - Clamp01(fabsf(g_histSegAnim - (float)i));
        DrawTextC(g, segs[i], fBtn, LerpColor(T.muted, Color(255, 255, 255, 255), on), sb);
        AddHot(sb, H_HIST0 + i);
    }

    RectF A(area.X + 28, area.Y + 84, area.Width - 56, area.Height - 84 - 16);
    if (g_histView == 1) DrawHistDaily(g, A);
    else if (g_histView == 2) DrawHistHourly(g, A);
    else if (g_histView == 3) DrawHistApps(g, A);
    else if (g_histView == 4) DrawHistRecords(g, A);
    else DrawHistOverview(g, A);
}

// ================= lab (CPS / typing / game HUD) =================
static void DrawTestButton(Graphics* g, const RectF& r, const std::wstring& label, int hotId) {
    bool hv = Hover(r);
    FillRound(g, r, 12, hv ? T.accent : T.accentSoft);
    StrokeRound(g, r, 12, LerpColor(T.accent, T.accent2, hv ? 1.0f : 0.0f), 1.5f);
    DrawTextC(g, label, fBtn, Color(255, 255, 255, 255), r);
    AddHot(r, hotId);
}

static void DrawLab(Graphics* g, const RectF& area) {
    DrawTextC(g, L"Lab", fHead, T.text, RectF(area.X + 28, area.Y + 20, 200, 34), 0, true);
    DrawTextC(g, L"CPS benchmarks, typing speed and the always-on-top Game HUD", fSub, T.muted,
              RectF(area.X + 28, area.Y + 56, 520, 20), 0, true);

    FontFamily fam(UiFontFamilyName());
    Font fHuge(&fam, 40.0f, FontStyleBold);

    REAL LX = area.X + 28, LW = (area.Width - 56 - 16) / 2;
    REAL RX = LX + LW + 16, RW = LW;
    REAL topY = area.Y + 86;

    // ---------- Card A: click CPS test ----------
    RectF aCard(LX, topY, LW, 296);
    DrawCardShadow(g, aCard, 16);
    FillRound(g, aCard, 16, T.card);
    StrokeRound(g, aCard, 16, T.border);
    DrawTextC(g, L"CLICK CPS TEST", fLabel, T.muted, RectF(aCard.X + 18, aCard.Y + 14, 180, 20), 0, true);
    {
        RectF pill(aCard.X + aCard.Width - 18 - 54, aCard.Y + 13, 54, 20);
        FillRound(g, pill, 10, WithAlpha(T.accent, 40));
        StrokeRound(g, pill, 10, WithAlpha(T.accent, 75), 1.0f);
        DrawTextC(g, L"5 SEC", fBadge, T.accent, pill);
    }
    // clicks are counted inside this card while the test runs
    g_clickTestArea = RECT{(LONG)aCard.X, (LONG)aCard.Y,
                           (LONG)(aCard.X + aCard.Width), (LONG)(aCard.Y + aCard.Height)};
    g_clickTestAreaValid = true;

    RectF aState(aCard.X + 18, aCard.Y + 44, aCard.Width - 36, 164);
    RectF aBtn(aCard.X + (aCard.Width - 180) / 2, aCard.Y + 224, 180, 44);

    if (g_clickTest.state == 0) {
        DrawTextC(g, L"Press Start, then click inside this card as fast as you can for 5 seconds.",
                  fSub, T.muted, RectF(aState.X, aState.Y + 46, aState.Width, 52), 0, true);
        DrawTestButton(g, aBtn, L"Start test", H_CPS_START);
    } else if (g_clickTest.state == 1) {
        float remain = std::max(0.0f, TEST_SECONDS_UI - g_clickTest.time);
        wchar_t buf[48];
        swprintf(buf, 48, L"%.1f", remain);
        DrawTextC(g, buf, &fHuge, T.text, RectF(aState.X, aState.Y + 4, aState.Width, 60), 1, true);
        REAL ratio = Clamp01(g_clickTest.time / TEST_SECONDS_UI);
        FillRound(g, RectF(aState.X + 10, aState.Y + 76, aState.Width - 20, 10), 5, T.cap);
        FillRoundGrad(g, RectF(aState.X + 10, aState.Y + 76, std::max(10.0f, (aState.Width - 20) * ratio), 10),
                      5, T.kb1, T.kb2);
        double live = g_clickTest.time > 0.05f ? g_clickTest.count / g_clickTest.time : 0.0;
        swprintf(buf, 48, L"%d clicks  ·  %.1f CPS live", g_clickTest.count, live);
        DrawTextC(g, buf, fSub, T.accent, RectF(aState.X, aState.Y + 96, aState.Width, 22), 1, true);
        DrawTextC(g, L"Keep clicking inside this card!", fSmall, T.muted,
                  RectF(aState.X, aState.Y + 124, aState.Width, 18), 1, true);
        DrawTestButton(g, aBtn, L"Cancel", H_CPS_START);
    } else {
        double cps = g_clickTest.result / TEST_SECONDS_UI;
        wchar_t buf[64];
        swprintf(buf, 64, L"%.1f", cps);
        DrawTextC(g, std::wstring(buf) + L" CPS", &fHuge, T.accent, RectF(aState.X, aState.Y + 2, aState.Width, 58), 1, true);
        swprintf(buf, 64, L"%d clicks in 5.0 seconds", g_clickTest.result);
        DrawTextC(g, buf, fSub, T.text, RectF(aState.X, aState.Y + 66, aState.Width, 22), 1, true);
        double best = g_records.clickTest / TEST_SECONDS_UI;
        double avg = g_clickTest.runs > 0 ? (g_clickTest.total / (double)g_clickTest.runs) / TEST_SECONDS_UI : cps;
        swprintf(buf, 64, L"Best %.1f  ·  avg %.1f  ·  %d runs", best, avg, g_clickTest.runs);
        DrawTextC(g, buf, fSmall, T.muted, RectF(aState.X, aState.Y + 94, aState.Width, 18), 1, true);
        DrawTestButton(g, aBtn, L"Run again", H_CPS_START);
    }
    DrawTextC(g, L"Only clicks inside this card are counted.", fSmall, T.muted,
              RectF(aCard.X + 18, aCard.Y + 274, aCard.Width - 36, 16), 1, true);

    // ---------- Card C: personal bests ----------
    RectF cCard(LX, topY + 310, LW, 238);
    DrawCardShadow(g, cCard, 16);
    FillRound(g, cCard, 16, T.card);
    StrokeRound(g, cCard, 16, T.border);
    DrawTextC(g, L"PERSONAL BESTS", fLabel, T.muted, RectF(cCard.X + 18, cCard.Y + 14, 200, 20), 0, true);
    {
        struct BRow { const wchar_t* label; std::wstring value; };
        wchar_t b1[32], b2[32], b3[32], b4[40];
        swprintf(b1, 32, L"%lld /s", g_records.bestCps);
        swprintf(b2, 32, L"%lld", g_records.bestClicks10s);
        swprintf(b3, 32, L"%lld", g_records.bestApm);
        swprintf(b4, 40, L"%.1f CPS", g_records.clickTest / TEST_SECONDS_UI);
        BRow rows[5] = {
            {L"Peak CPS (1 second)", b1},
            {L"Peak clicks (10 seconds)", b2},
            {L"Peak actions per minute", b3},
            {L"Best 5s click test", b4},
            {L"Best 5s typing test", FormatNum(g_records.typeTest) + L" keys"},
        };
        for (int i = 0; i < 5; i++) {
            REAL y = cCard.Y + 44 + i * 37;
            DrawTextC(g, rows[i].label, fSub, T.text, RectF(cCard.X + 18, y, cCard.Width - 160, 28), 0, true);
            DrawTextC(g, rows[i].value, fBtn, T.accent, RectF(cCard.X + cCard.Width - 138, y, 120, 28), 2, true);
            if (i < 4) {
                Pen pen(T.border, 1.0f);
                g->DrawLine(&pen, PointF(cCard.X + 18, y + 36), PointF(cCard.X + cCard.Width - 18, y + 36));
            }
        }
    }

    // ---------- Card B: typing test ----------
    RectF bCard(RX, topY, RW, 236);
    DrawCardShadow(g, bCard, 16);
    FillRound(g, bCard, 16, T.card);
    StrokeRound(g, bCard, 16, T.border);
    DrawTextC(g, L"TYPING SPEED TEST", fLabel, T.muted, RectF(bCard.X + 18, bCard.Y + 14, 200, 20), 0, true);
    {
        RectF pill(bCard.X + bCard.Width - 18 - 54, bCard.Y + 13, 54, 20);
        FillRound(g, pill, 10, WithAlpha(T.accent2, 40));
        StrokeRound(g, pill, 10, WithAlpha(T.accent2, 75), 1.0f);
        DrawTextC(g, L"5 SEC", fBadge, T.accent2, pill);
    }
    RectF bState(bCard.X + 18, bCard.Y + 42, bCard.Width - 36, 122);
    RectF bBtn(bCard.X + (bCard.Width - 180) / 2, bCard.Y + 172, 180, 42);
    bool focused = (g_hwnd && GetForegroundWindow() == g_hwnd);

    if (g_typeTest.state == 0) {
        DrawTextC(g, L"Press Start and type as fast as you can for 5 seconds. Only real keystrokes count.",
                  fSub, T.muted, RectF(bState.X, bState.Y + 24, bState.Width, 52), 0, true);
        DrawTestButton(g, bBtn, L"Start test", H_TYPE_START);
    } else if (g_typeTest.state == 1) {
        float remain = std::max(0.0f, TEST_SECONDS_UI - g_typeTest.time);
        wchar_t buf[48];
        swprintf(buf, 48, L"%.1f", remain);
        DrawTextC(g, buf, &fHuge, T.text, RectF(bState.X, bState.Y, bState.Width, 56), 1, true);
        REAL ratio = Clamp01(g_typeTest.time / TEST_SECONDS_UI);
        FillRound(g, RectF(bState.X + 10, bState.Y + 62, bState.Width - 20, 8), 4, T.cap);
        FillRoundGrad(g, RectF(bState.X + 10, bState.Y + 62, std::max(10.0f, (bState.Width - 20) * ratio), 8),
                      4, T.accent2, T.ms1);
        double live = g_typeTest.time > 0.05f ? g_typeTest.count / g_typeTest.time : 0.0;
        swprintf(buf, 48, L"%d keys  ·  %.1f KPS live", g_typeTest.count, live);
        DrawTextC(g, buf, fSub, T.accent2, RectF(bState.X, bState.Y + 76, bState.Width, 20), 1, true);
        if (!focused) {
            DrawTextC(g, L"Click this window first to capture keys", fSmall, T.danger,
                      RectF(bState.X, bState.Y + 98, bState.Width, 18), 1, true);
        }
        DrawTestButton(g, bBtn, L"Cancel", H_TYPE_START);
    } else {
        double kps = g_typeTest.result / TEST_SECONDS_UI;
        wchar_t buf[64];
        swprintf(buf, 64, L"%.1f", kps);
        DrawTextC(g, std::wstring(buf) + L" KPS", &fHuge, T.accent2, RectF(bState.X, bState.Y, bState.Width, 56), 1, true);
        swprintf(buf, 64, L"%d keys in 5.0 seconds", g_typeTest.result);
        DrawTextC(g, buf, fSub, T.text, RectF(bState.X, bState.Y + 60, bState.Width, 20), 1, true);
        double best = g_records.typeTest / TEST_SECONDS_UI;
        double avg = g_typeTest.runs > 0 ? (g_typeTest.total / (double)g_typeTest.runs) / TEST_SECONDS_UI : kps;
        swprintf(buf, 64, L"Best %.1f  ·  avg %.1f  ·  %d runs", best, avg, g_typeTest.runs);
        DrawTextC(g, buf, fSmall, T.muted, RectF(bState.X, bState.Y + 84, bState.Width, 18), 1, true);
        DrawTestButton(g, bBtn, L"Run again", H_TYPE_START);
    }
    DrawTextC(g, L"Shift / Ctrl / Alt / Win are not counted.", fSmall, T.muted,
              RectF(bCard.X + 18, bCard.Y + 218, bCard.Width - 36, 14), 1, true);

    // ---------- Card D: game HUD ----------
    RectF dCard(RX, topY + 250, RW, 298);
    DrawCardShadow(g, dCard, 16);
    FillRound(g, dCard, 16, T.card);
    StrokeRound(g, dCard, 16, T.border);
    DrawTextC(g, L"GAME HUD", fLabel, T.muted, RectF(dCard.X + 18, dCard.Y + 14, 160, 20), 0, true);
    DrawTextC(g, L"Always-on-top live counter for games", fSmall, T.muted,
              RectF(dCard.X + 18, dCard.Y + 34, dCard.Width - 36, 16), 0, true);

    RectF hudRow(dCard.X + 10, dCard.Y + 58, dCard.Width - 20, 56);
    if (Hover(hudRow)) FillRound(g, hudRow, 12, WithAlpha(T.hover, 190));
    DrawTextC(g, L"Show Game HUD", fNav, T.text, RectF(hudRow.X + 10, hudRow.Y + 6, hudRow.Width - 80, 22), 0, true);
    DrawTextC(g, L"Live CPS, keys/sec, session and records", fSmall, T.muted,
              RectF(hudRow.X + 10, hudRow.Y + 30, hudRow.Width - 80, 18), 0, true);
    DrawToggle(g, RectF(hudRow.X + hudRow.Width - 58, hudRow.Y + 15, 48, 26), g_hudTogAnim);
    AddHot(hudRow, H_HUD_TOGGLE);

    Pen ddiv(T.border, 1.0f);
    g->DrawLine(&ddiv, PointF(dCard.X + 18, dCard.Y + 128), PointF(dCard.X + dCard.Width - 18, dCard.Y + 128));

    DrawTextC(g, L"LIVE NOW", fBadge, T.muted, RectF(dCard.X + 18, dCard.Y + 138, 120, 16), 0, true);
    wchar_t lbuf[48];
    swprintf(lbuf, 48, L"%.1f", TrackerLiveCps());
    DrawTextC(g, lbuf, fTitle, T.accent, RectF(dCard.X + 18, dCard.Y + 156, (dCard.Width - 46) / 2, 34), 0, true);
    swprintf(lbuf, 48, L"%.1f", TrackerLiveKps());
    DrawTextC(g, lbuf, fTitle, T.accent2, RectF(dCard.X + 28 + (dCard.Width - 46) / 2, dCard.Y + 156, (dCard.Width - 46) / 2, 34), 0, true);
    DrawTextC(g, L"LIVE CPS", fBadge, T.muted, RectF(dCard.X + 18, dCard.Y + 190, (dCard.Width - 46) / 2, 14), 0, true);
    DrawTextC(g, L"KEYS / SEC", fBadge, T.muted, RectF(dCard.X + 28 + (dCard.Width - 46) / 2, dCard.Y + 190, (dCard.Width - 46) / 2, 14), 0, true);

    DrawTextC(g, L"Session: " + FormatNum(g_session.keys) + L" keys · " + FormatNum(g_session.clicks) + L" clicks",
              fSmall, T.muted, RectF(dCard.X + 18, dCard.Y + 214, dCard.Width - 36, 18), 0, true);
    DrawTextC(g, L"Best: " + FormatNum(g_records.bestCps) + L" cps · " + FormatNum(g_records.bestClicks10s) +
                  L" /10s · " + FormatNum(g_records.bestApm) + L" apm",
              fSmall, T.accent, RectF(dCard.X + 18, dCard.Y + 236, dCard.Width - 36, 18), 0, true);
    DrawTextC(g, L"Drag the HUD anywhere on screen — it never steals focus.",
              fSmall, T.muted, RectF(dCard.X + 18, dCard.Y + 262, dCard.Width - 36, 30), 0, true);
}

// ================= 2D overlay customizer =================
static const uint32_t SWATCHES[9] = {
    0xFF6366F1, // Indigo
    0xFF38BDF8, // Sky Cyan
    0xFF10B981, // Emerald
    0xFFF43F5E, // Rose
    0xFFF59E0B, // Amber
    0xFF8B5CF6, // Violet
    0xFFF1F5F9, // Crisp White
    0xFF181D29, // Dark Slate
    0xFF0A0D14  // Obsidian
};

static void DrawSlider(Graphics* g, const RectF& r, float norm, const Color& fillC, int sliderIdx, int hotId) {
    RECT rc{(LONG)r.X, (LONG)(r.Y - 6), (LONG)(r.X + r.Width), (LONG)(r.Y + r.Height + 6)};
    g_sliderRects[sliderIdx] = rc;
    AddHot(RectF(r.X, r.Y - 6, r.Width, r.Height + 12), hotId);

    FillRound(g, r, r.Height / 2, T.cap);
    StrokeRound(g, r, r.Height / 2, T.capBorder, 0.8f);
    REAL fw = std::max(r.Height, r.Width * Clamp01(norm));
    FillRoundGrad(g, RectF(r.X, r.Y, fw, r.Height), r.Height / 2, fillC, T.accent2);

    REAL kx = r.X + r.Width * Clamp01(norm);
    REAL kr = 7.5f;
    SolidBrush sh(Color(45, 0, 0, 0));
    g->FillEllipse(&sh, RectF(kx - kr, r.Y + r.Height / 2 - kr + 1.5f, kr * 2, kr * 2));
    SolidBrush kb(Color(255, 255, 255, 255));
    g->FillEllipse(&kb, RectF(kx - kr, r.Y + r.Height / 2 - kr, kr * 2, kr * 2));
    Pen kp(fillC, 1.8f);
    g->DrawEllipse(&kp, RectF(kx - kr, r.Y + r.Height / 2 - kr, kr * 2, kr * 2));
}

static void DrawOverlayTab(Graphics* g, const RectF& area) {
    DrawTextC(g, L"2D Keyboard & Mouse Overlay", fHead, T.text, RectF(area.X + 28, area.Y + 18, 400, 34), 0, true);
    DrawTextC(g, L"Floating transparent keyboard & mouse — drag or pin", fSub, T.muted, RectF(area.X + 28, area.Y + 52, 410, 20), 0, true);

    // Mouse panel toggle (top row, left of Top Center)
    RectF mouseTog(area.X + area.Width - 28 - 170 - 16 - 52, area.Y + 25, 52, 26);
    DrawTextC(g, L"Mouse Panel", fSmall, T.muted,
              RectF(mouseTog.X - 82, area.Y + 28, 76, 20), 2, true);
    DrawToggle(g, mouseTog, g_ovTogMouse);
    AddHot(mouseTog, H_OV_MOUSE);

    // Top-right Reset Pos button + Master toggle
    RectF resetPosBtn(area.X + area.Width - 28 - 170, area.Y + 22, 102, 32);
    bool rpHov = Hover(resetPosBtn);
    FillRound(g, resetPosBtn, 9, rpHov ? T.hover : T.cap);
    StrokeRound(g, resetPosBtn, 9, rpHov ? T.accent : T.capBorder);
    DrawTextC(g, L"Top Center", fSmall, T.text, resetPosBtn);
    AddHot(resetPosBtn, H_OV_RESETPOS);

    RectF masterTog(area.X + area.Width - 28 - 52, area.Y + 25, 52, 26);
    DrawToggle(g, masterTog, g_ovTogEnable);
    AddHot(masterTog, H_OV_ENABLE);

    // ---- Card 1: Interactive 2D Key Selector ----
    RectF kbCard(area.X + 28, area.Y + 78, area.Width - 56, 254);
    DrawCardShadow(g, kbCard, 16);
    FillRound(g, kbCard, 16, T.card);
    StrokeRound(g, kbCard, 16, T.border);

    DrawTextC(g, L"CLICK KEYS TO SHOW OR HIDE", fBadge, T.muted, RectF(kbCard.X + 18, kbCard.Y + 13, 220, 22), 0, true);

    const wchar_t* presets[5] = {L"60%", L"75%", L"WASD", L"All", L"Clear"};
    REAL px = kbCard.X + kbCard.Width - 18 - 5 * 56 - 4 * 6;
    for (int i = 0; i < 5; i++) {
        RectF pb(px + i * 62, kbCard.Y + 11, 56, 24);
        bool ph = Hover(pb);
        FillRound(g, pb, 7, ph ? T.accentSoft : T.cap);
        StrokeRound(g, pb, 7, ph ? T.accent : T.capBorder);
        DrawTextC(g, presets[i], fSmall, ph ? T.accent : T.text, pb);
        AddHot(pb, H_OV_PRESET0 + i);
    }

    // Draw interactive 6-row 2D keyboard
    const auto& lay = OverlayKeyLayout();
    std::vector<std::pair<int, const KeyDef*>> rows[6];
    for (size_t idx = 0; idx < lay.size(); idx++) {
        rows[lay[idx].row].push_back({(int)idx, &lay[idx]});
    }

    REAL unit = 36.0f, keyH = 26.5f, gapX = 3.5f, gapY = 4.5f;
    REAL startY = kbCard.Y + 46;
    Color actC = U32ToColor(g_settings.overlayActiveColor, 255);
    Color keyC = U32ToColor(g_settings.overlayKeyColor, 255);
    Color txtC = U32ToColor(g_settings.overlayTextColor, 255);

    for (int r = 0; r < 6; r++) {
        REAL rowW = 0.0f;
        for (size_t i = 0; i < rows[r].size(); i++) {
            if (i > 0) rowW += gapX + rows[r][i].second->gapBefore * unit * 0.45f;
            rowW += rows[r][i].second->width * unit;
        }
        REAL x = kbCard.X + (kbCard.Width - rowW) * 0.5f;
        REAL y = startY + r * (keyH + gapY);

        for (size_t i = 0; i < rows[r].size(); i++) {
            int layoutIdx = rows[r][i].first;
            const KeyDef* kd = rows[r][i].second;
            if (i > 0) x += gapX + kd->gapBefore * unit * 0.45f;
            REAL kw = kd->width * unit;
            RectF kr(x, y, kw, keyH);

            bool on = g_settings.overlayKeys.count(kd->vk) > 0;
            bool hv = Hover(kr);
            float live = OverlayGetKeyAnim(kd->vk);

            if (on) {
                Color face = LerpColor(keyC, actC, std::max(live, hv ? 0.25f : 0.0f));
                Color brd = LerpColor(T.capBorder, actC, std::max(live, hv ? 0.65f : 0.22f));
                FillRound(g, RectF(kr.X, kr.Y + 2, kr.Width, kr.Height), 6, Color(140, 0, 0, 0));
                FillRound(g, kr, 6, face);
                StrokeRound(g, kr, 6, brd, live > 0.05f ? 1.4f : 1.0f);
                DrawTextC(g, kd->label, fKeyMini, LerpColor(txtC, Color(255, 255, 255, 255), live * 0.6f), kr);
            } else {
                FillRound(g, kr, 6, WithAlpha(T.cap, hv ? 130 : 45));
                Pen dash(WithAlpha(T.muted, hv ? 180 : 85), 1.0f);
                dash.SetDashStyle(DashStyleDash);
                auto* rp = RoundPath(kr, 6);
                g->DrawPath(&dash, rp);
                delete rp;
                DrawTextC(g, kd->label, fKeyMini, WithAlpha(T.muted, hv ? 210 : 120), kr);
            }
            AddHot(kr, H_OV_KEY_BASE + layoutIdx);
            x += kw;
        }
    }

    // ---- Bottom 2 Cards ----
    REAL by = kbCard.Y + kbCard.Height + 14;
    REAL bh = area.Y + area.Height - by - 18;
    REAL cw = (area.Width - 56 - 16) / 2;

    // Left Card: Custom Colors
    RectF colCard(area.X + 28, by, cw, bh);
    DrawCardShadow(g, colCard, 16);
    FillRound(g, colCard, 16, T.card);
    StrokeRound(g, colCard, 16, T.border);

    DrawTextC(g, L"CUSTOM COLORS", fBadge, T.muted, RectF(colCard.X + 18, colCard.Y + 14, 150, 18), 0, true);
    uint32_t curCol = *GetTargetColorPtr();
    wchar_t hexBuf[16];
    swprintf(hexBuf, 16, L"#%06X", (unsigned int)(curCol & 0x00FFFFFFu));
    FillRound(g, RectF(colCard.X + colCard.Width - 96, colCard.Y + 13, 18, 18), 5, U32ToColor(curCol));
    StrokeRound(g, RectF(colCard.X + colCard.Width - 96, colCard.Y + 13, 18, 18), 5, T.border);
    DrawTextC(g, hexBuf, fSmall, T.text, RectF(colCard.X + colCard.Width - 74, colCard.Y + 13, 58, 18), 2, true);

    // 4 Color Target Tabs
    const wchar_t* tnames[4] = {L"Pressed", L"Keycap", L"Text", L"Backdrop"};
    REAL tw = (colCard.Width - 36 - 12) / 4;
    for (int i = 0; i < 4; i++) {
        RectF tb(colCard.X + 18 + i * (tw + 4), colCard.Y + 40, tw, 28);
        bool sel = (g_colorTarget == i);
        FillRound(g, tb, 8, sel ? T.accentSoft : (Hover(tb) ? T.hover : T.cap));
        StrokeRound(g, tb, 8, sel ? T.accent : T.capBorder);
        DrawTextC(g, tnames[i], fSmall, sel ? T.accent : T.text, tb);
        AddHot(tb, H_OV_CTARGET0 + i);
    }

    // 9 Curated Color Swatches
    REAL swGap = (colCard.Width - 36 - 9 * 26) / 8;
    for (int i = 0; i < 9; i++) {
        REAL sx = colCard.X + 18 + i * (26 + swGap);
        REAL sy = colCard.Y + 84;
        RectF sr(sx, sy, 26, 26);
        SolidBrush sb(U32ToColor(SWATCHES[i]));
        g->FillEllipse(&sb, sr);
        bool eq = ((curCol & 0x00FFFFFFu) == (SWATCHES[i] & 0x00FFFFFFu));
        Pen sp(eq ? T.accent2 : T.border, eq ? 2.4f : 1.0f);
        g->DrawEllipse(&sp, sr);
        AddHot(sr, H_OV_SWATCH_BASE + i);
    }

    // Rainbow Hue Spectrum Slider
    DrawTextC(g, L"Hue", fSmall, T.muted, RectF(colCard.X + 18, colCard.Y + 124, 80, 16), 0, true);
    RectF hueR(colCard.X + 18, colCard.Y + 144, colCard.Width - 36, 16);
    {
        g_sliderRects[0] = RECT{(LONG)hueR.X, (LONG)(hueR.Y - 6), (LONG)(hueR.X + hueR.Width), (LONG)(hueR.Y + hueR.Height + 6)};
        AddHot(RectF(hueR.X, hueR.Y - 6, hueR.Width, hueR.Height + 12), H_SLIDER_HUE);
        auto* clip = RoundPath(hueR, 8);
        auto st = g->Save();
        g->SetClip(clip, CombineModeReplace);
        Color stops[7] = {
            Color(255,255,0,0), Color(255,255,255,0), Color(255,0,255,0),
            Color(255,0,255,255), Color(255,0,0,255), Color(255,255,0,255), Color(255,255,0,0)
        };
        REAL pos[7] = {0.0f, 1.f/6.f, 2.f/6.f, 3.f/6.f, 4.f/6.f, 5.f/6.f, 1.0f};
        LinearGradientBrush lgb(PointF(hueR.X, hueR.Y), PointF(hueR.X + hueR.Width, hueR.Y), Color(255,255,0,0), Color(255,255,0,0));
        lgb.SetInterpolationColors(stops, pos, 7);
        g->FillRectangle(&lgb, hueR);
        g->Restore(st);
        delete clip;
        StrokeRound(g, hueR, 8, T.capBorder, 0.8f);
        REAL kx = hueR.X + hueR.Width * Clamp01(g_curHue / 360.0f);
        SolidBrush kb(Color(255, 255, 255, 255));
        g->FillEllipse(&kb, RectF(kx - 7.5f, hueR.Y + 0.5f, 15, 15));
        Pen kp(T.border, 1.6f);
        g->DrawEllipse(&kp, RectF(kx - 7.5f, hueR.Y + 0.5f, 15, 15));
    }

    // Brightness / Shade Slider (black -> vivid hue -> white)
    DrawTextC(g, L"Shade / Brightness", fSmall, T.muted, RectF(colCard.X + 18, colCard.Y + 174, 150, 16), 0, true);
    RectF valR(colCard.X + 18, colCard.Y + 194, colCard.Width - 36, 16);
    {
        g_sliderRects[1] = RECT{(LONG)valR.X, (LONG)(valR.Y - 6), (LONG)(valR.X + valR.Width), (LONG)(valR.Y + valR.Height + 6)};
        AddHot(RectF(valR.X, valR.Y - 6, valR.Width, valR.Height + 12), H_SLIDER_VAL);
        auto* clip = RoundPath(valR, 8);
        auto st = g->Save();
        g->SetClip(clip, CombineModeReplace);
        Color vivid = U32ToColor(HueShadeToRgb(g_curHue, 0.5f));
        Color stops[3] = {Color(255, 10, 12, 18), vivid, Color(255, 255, 255, 255)};
        REAL pos[3] = {0.0f, 0.5f, 1.0f};
        LinearGradientBrush lgb(PointF(valR.X, valR.Y), PointF(valR.X + valR.Width, valR.Y), stops[0], stops[2]);
        lgb.SetInterpolationColors(stops, pos, 3);
        g->FillRectangle(&lgb, valR);
        g->Restore(st);
        delete clip;
        StrokeRound(g, valR, 8, T.capBorder, 0.8f);
        REAL kx = valR.X + valR.Width * Clamp01(g_curShade);
        SolidBrush kb(Color(255, 255, 255, 255));
        g->FillEllipse(&kb, RectF(kx - 7.5f, valR.Y + 0.5f, 15, 15));
        Pen kp(T.border, 1.6f);
        g->DrawEllipse(&kp, RectF(kx - 7.5f, valR.Y + 0.5f, 15, 15));
    }
    DrawTextC(g, L"Changes update the floating 2D keyboard live.", fSmall, T.muted, RectF(colCard.X + 18, colCard.Y + bh - 34, colCard.Width - 36, 20), 0, true);

    // Right Card: Background & Layout
    RectF bgCard(area.X + 28 + cw + 16, by, cw, bh);
    DrawCardShadow(g, bgCard, 16);
    FillRound(g, bgCard, 16, T.card);
    StrokeRound(g, bgCard, 16, T.border);

    DrawTextC(g, L"BACKGROUND & SIZE", fBadge, T.muted, RectF(bgCard.X + 18, bgCard.Y + 14, 180, 18), 0, true);

    // Background mode segmented control (None / Glass / Solid)
    RectF bgSeg(bgCard.X + 18, bgCard.Y + 38, bgCard.Width - 36, 32);
    FillRound(g, bgSeg, 10, T.cap);
    StrokeRound(g, bgSeg, 10, T.capBorder);
    REAL bw3 = (bgSeg.Width - 6) / 3.0f;
    FillRoundGrad(g, RectF(bgSeg.X + 3 + bw3 * g_ovBgAnim, bgSeg.Y + 3, bw3, bgSeg.Height - 6), 8, T.kb1, T.kb2);
    const wchar_t* bnames[3] = {L"None", L"Glass", L"Solid"};
    for (int i = 0; i < 3; i++) {
        RectF br(bgSeg.X + 3 + i * bw3, bgSeg.Y + 3, bw3, bgSeg.Height - 6);
        float sel = Clamp01(1.0f - fabsf(g_ovBgAnim - (float)i));
        DrawTextC(g, bnames[i], fSmall, LerpColor(T.muted, Color(255, 255, 255, 255), sel), br);
        AddHot(br, H_OV_BG0 + i);
    }

    // Scale slider
    wchar_t pctBuf[32];
    swprintf(pctBuf, 32, L"%d%%", (int)lroundf(g_settings.overlayScale * 100.0f));
    DrawTextC(g, L"Keyboard Size", fSmall, T.text, RectF(bgCard.X + 18, bgCard.Y + 82, 160, 18), 0, true);
    DrawTextC(g, pctBuf, fSmall, T.accent, RectF(bgCard.X + bgCard.Width - 80, bgCard.Y + 82, 62, 18), 2, true);
    DrawSlider(g, RectF(bgCard.X + 18, bgCard.Y + 104, bgCard.Width - 36, 10),
               (g_settings.overlayScale - 0.55f) / (1.60f - 0.55f), T.kb1, 2, H_SLIDER_SCALE);

    // Key Opacity slider
    swprintf(pctBuf, 32, L"%d%%", (int)lroundf(g_settings.overlayKeyOpacity * 100.0f));
    DrawTextC(g, L"Key Opacity", fSmall, T.text, RectF(bgCard.X + 18, bgCard.Y + 126, 160, 18), 0, true);
    DrawTextC(g, pctBuf, fSmall, T.accent, RectF(bgCard.X + bgCard.Width - 80, bgCard.Y + 126, 62, 18), 2, true);
    DrawSlider(g, RectF(bgCard.X + 18, bgCard.Y + 148, bgCard.Width - 36, 10),
               (g_settings.overlayKeyOpacity - 0.25f) / (1.0f - 0.25f), T.ms1, 3, H_SLIDER_KOP);

    // Backdrop Opacity slider
    swprintf(pctBuf, 32, L"%d%%", (int)lroundf(g_settings.overlayBgOpacity * 100.0f));
    DrawTextC(g, L"Backdrop Opacity", fSmall, g_settings.overlayBgMode > 0 ? T.text : T.muted, RectF(bgCard.X + 18, bgCard.Y + 170, 160, 18), 0, true);
    DrawTextC(g, pctBuf, fSmall, g_settings.overlayBgMode > 0 ? T.accent : T.muted, RectF(bgCard.X + bgCard.Width - 80, bgCard.Y + 170, 62, 18), 2, true);
    DrawSlider(g, RectF(bgCard.X + 18, bgCard.Y + 192, bgCard.Width - 36, 10),
               (g_settings.overlayBgOpacity - 0.05f) / (1.0f - 0.05f), T.wh1, 4, H_SLIDER_BOP);

    // Lock / Click-through toggle row
    RectF lockRow(bgCard.X + 10, bgCard.Y + bh - 56, bgCard.Width - 20, 46);
    if (Hover(lockRow)) FillRound(g, lockRow, 10, WithAlpha(T.hover, 180));
    DrawTextC(g, L"Lock Position (Click-Through)", fSub, T.text, RectF(lockRow.X + 8, lockRow.Y + 4, lockRow.Width - 72, 20), 0, true);
    DrawTextC(g, L"Clicks pass through keys to apps underneath", fSmall, T.muted, RectF(lockRow.X + 8, lockRow.Y + 24, lockRow.Width - 72, 16), 0, true);
    DrawToggle(g, RectF(lockRow.X + lockRow.Width - 54, lockRow.Y + 11, 44, 24), g_ovTogLock);
    AddHot(lockRow, H_OV_CLICKTHROUGH);
}

// ================= settings =================
static void DrawSettings(Graphics* g, const RectF& area) {
    DrawTextC(g, L"Settings", fHead, T.text, RectF(area.X + 28, area.Y + 20, 300, 34), 0, true);
    DrawTextC(g, L"Customize appearance, Windows startup, tray behavior and updates", fSub, T.muted, RectF(area.X + 28, area.Y + 56, 520, 20), 0, true);

    struct Row { const wchar_t* t; const wchar_t* d; int id; };
    Row rows[] = {
        {L"Theme", L"Dark, light and five color accents", 0},
        {L"Start with Windows", L"Launch automatically when you sign in", H_TOG_AUTO},
        {L"Start minimized", L"Start silently in the system tray", H_TOG_STARTMIN},
        {L"Close to tray", L"Closing the window keeps counting in the background", H_TOG_CLOSETRAY},
        {L"Auto update", L"Background download — one-click restart when ready", H_TOG_AUTOUPD},
        {L"Daily goal", L"Keys per day — progress shown on the Dashboard", 0},
    };

    RectF card(area.X + 28, area.Y + 86, area.Width - 56, 6 * 68 + 16);
    DrawCardShadow(g, card, 16);
    FillRound(g, card, 16, T.card);
    StrokeRound(g, card, 16, T.border);

    for (int i = 0; i < 6; i++) {
        RectF row(card.X + 8, card.Y + 8 + i * 68, card.Width - 16, 66);
        if (g_rowHover[i] > 0.01f) FillRound(g, row, 12, WithAlpha(T.hover, (BYTE)(190 * g_rowHover[i])));

        if (i == 0) {
            // theme swatch picker (kThemeCount palettes)
            const REAL d = 26, gap = 10;
            REAL total = kThemeCount * d + (kThemeCount - 1) * gap;
            REAL sx = row.X + row.Width - 14 - total;
            REAL sy = row.Y + (row.Height - d) * 0.5f;
            REAL tw = sx - row.X - 28;
            DrawTextC(g, rows[i].t, fNav, T.text, RectF(row.X + 14, row.Y + 10, tw, 22), 0, true);
            // subtitle names the active theme so the swatches are self-explanatory
            std::wstring themeDesc = std::wstring(L"Current: ") + ThemeName(g_settings.theme) +
                                     L" — tap a color to switch";
            DrawTextC(g, themeDesc, fSub, T.muted, RectF(row.X + 14, row.Y + 35, tw, 20), 0, true);
            for (int s = 0; s < kThemeCount; s++) {
                RectF sw(sx + s * (d + gap), sy, d, d);
                const Theme& p = Palette(s);
                if (g_settings.theme == s) {
                    Pen sel(T.text, 1.8f);
                    g->DrawEllipse(&sel, RectF(sw.X - 3.5f, sw.Y - 3.5f, d + 7, d + 7));
                }
                {
                    SolidBrush bgB(p.bg);
                    g->FillEllipse(&bgB, sw);
                }
                {
                    Pen ring(p.accent, 1.6f);
                    g->DrawEllipse(&ring, sw);
                }
                {
                    SolidBrush acB(p.accent);
                    REAL idd = 10;
                    g->FillEllipse(&acB, RectF(sw.X + (d - idd) * 0.5f, sw.Y + (d - idd) * 0.5f, idd, idd));
                }
                AddHot(sw, H_THEME_SW_BASE + s);
            }
        } else if (i == 5) {
            // daily goal slider (0 = off)
            DrawTextC(g, L"Daily goal", fNav, T.text, RectF(row.X + 14, row.Y + 6, row.Width - 220, 22), 0, true);
            std::wstring gv = g_settings.dailyGoal > 0
                ? FormatNum(g_settings.dailyGoal) + L" keys / day"
                : L"Off";
            DrawTextC(g, gv, fCap, g_settings.dailyGoal > 0 ? T.accent : T.muted,
                      RectF(row.X + row.Width - 210, row.Y + 8, 196, 20), 2, true);
            DrawTextC(g, L"Progress bar on the Dashboard — slide to the far left to disable",
                      fSub, T.muted, RectF(row.X + 14, row.Y + 28, row.Width - 40, 18), 0, true);
            DrawSlider(g, RectF(row.X + 14, row.Y + 48, row.Width - 28, 10),
                       (float)((double)g_settings.dailyGoal / 100000.0), T.kb1, 5, H_SLIDER_GOAL);
        } else {
            DrawTextC(g, rows[i].t, fNav, T.text, RectF(row.X + 14, row.Y + 10, row.Width - 90, 22), 0, true);
            DrawTextC(g, rows[i].d, fSub, T.muted, RectF(row.X + 14, row.Y + 35, row.Width - 90, 20), 0, true);
            RectF tog(row.X + row.Width - 64, row.Y + 20, 48, 26);
            DrawToggle(g, tog, g_togAnim[i]);
        }
        AddHot(row, rows[i].id);
        if (i < 5) {
            Pen pen(T.border, 1.f);
            g->DrawLine(&pen, PointF(row.X + 14, row.Y + 67.5f), PointF(row.X + row.Width - 14, row.Y + 67.5f));
        }
    }

    REAL by = card.Y + card.Height + 20;
    RectF b1(area.X + 28, by, 205, 44), b2(area.X + 28 + 219, by, 205, 44);

    Color b1Fill = LerpColor(WithAlpha(T.danger, (BYTE)(24 * g_btnHover[0])), T.danger, g_resetAnim);
    FillRound(g, b1, 12, b1Fill);
    StrokeRound(g, b1, 12, T.danger, 1.5f);
    if (g_resetArmed) {
        float rem = Clamp01(1.0f - (float)(GetTickCount() - g_resetArmTick) / 3000.0f);
        auto* clip = RoundPath(b1, 12);
        auto st = g->Save();
        g->SetClip(clip, CombineModeReplace);
        SolidBrush prog(Color(65, 255, 255, 255));
        g->FillRectangle(&prog, RectF(b1.X, b1.Y + b1.Height - 4, b1.Width * rem, 4));
        g->Restore(st);
        delete clip;
        DrawTextC(g, L"Click again to confirm", fBtn, Color(255, 255, 255, 255), b1);
    } else {
        DrawTextC(g, L"Reset statistics", fBtn, T.danger, b1);
    }
    AddHot(b1, H_RESET);

    FillRound(g, b2, 12, LerpColor(WithAlpha(T.accent, 30), WithAlpha(T.accent, 64), g_btnHover[1]));
    StrokeRound(g, b2, 12, WithAlpha(T.accent, (BYTE)(90 + 80 * g_btnHover[1])), 1.2f);
    DrawTextC(g, L"Open data folder", fBtn, LerpColor(T.accent, T.text, g_btnHover[1] * 0.4f), b2);
    AddHot(b2, H_OPENFOLDER);

    // manual update check — always available, even with auto-update off
    RectF b3(area.X + 28 + 438, by, 205, 44);
    bool checking = (g_updCheckTick != 0 && GetTickCount() - g_updCheckTick < 8000);
    FillRound(g, b3, 12, LerpColor(WithAlpha(T.accent, 30), WithAlpha(T.accent, 64), g_btnHover[2]));
    StrokeRound(g, b3, 12, WithAlpha(T.accent, (BYTE)(90 + 80 * g_btnHover[2])), 1.2f);
    DrawTextC(g, checking ? L"Checking GitHub…" : L"Check for updates", fBtn,
              LerpColor(T.accent, T.text, g_btnHover[2] * 0.4f), b3);
    AddHot(b3, H_CHECKUPD);
    {
        // live updater status (checking / downloading / ready / up to date…)
        int ust = UpdaterStatusState();
        Color stC = T.muted;
        if (ust == UDS_AVAILABLE || ust == UDS_DOWNLOADING || ust == UDS_READY) stC = T.accent;
        else if (ust == UDS_UPTODATE) stC = T.green;
        else if (ust == UDS_ERROR) stC = T.danger;
        DrawTextC(g, UpdaterStatusLine(), fSmall, stC,
                  RectF(area.X + 28, by + 50, area.Width - 56, 18), 0, true);
    }

    DrawTextC(g, L"Data file (persists across updates): " + DataDir() + L"\\data.json", fSmall, T.muted, RectF(area.X + 28, by + 74, area.Width - 56, 18), 0, true);
    DrawTextC(g, L"KeyMouse Counter v" KMC_VERSION L" — live counters, history, per-app stats, CPS lab, floating 2D overlay and auto updates.", fSmall, T.muted, RectF(area.X + 28, by + 94, area.Width - 56, 18), 0, true);
}

// ================= paint =================
void UiPaint(HDC hdc, const RECT& rc) {
    UpdateTheme();
    g_hots.clear();
    if (g_tab != 3) g_clickTestAreaValid = false; // test area only exists on the Lab tab
    int W = rc.right - rc.left, H = rc.bottom - rc.top;

    static HDC memDC = nullptr;
    static HBITMAP bmp = nullptr;
    static int bw = 0, bh = 0;
    if (!memDC) memDC = CreateCompatibleDC(hdc);
    if (W != bw || H != bh) {
        if (bmp) DeleteObject(bmp);
        bmp = CreateCompatibleBitmap(hdc, W, H);
        SelectObject(memDC, bmp);
        bw = W; bh = H;
    }

    Graphics g(memDC);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);

    SolidBrush bg(T.bg);
    g.FillRectangle(&bg, RectF(0, 0, (REAL)W, (REAL)H));

    // drifting, color-shifting background glows (animated with g_time)
    {
        const float t1 = g_time * 0.35f;
        const float t2 = g_time * 0.27f + 1.7f;
        const float mix = 0.5f + 0.5f * sinf(g_time * 0.5f); // slow swing toward accent
        REAL g1x = (REAL)SIDE_W - 60 + sinf(t1) * 26.0f;
        REAL g1y = (REAL)TITLE_H - 90 + cosf(t1 * 0.8f) * 18.0f;
        REAL g2x = (REAL)W - 320 + cosf(t2) * 30.0f;
        REAL g2y = (REAL)H - 280 + sinf(t2 * 0.9f) * 22.0f;
        SolidBrush g1(LerpColor(T.bgGlow1, T.accent, 0.45f * mix));
        g.FillEllipse(&g1, RectF(g1x, g1y, 420, 340));
        SolidBrush g2(LerpColor(T.bgGlow2, T.accent2, 0.45f * (1.0f - mix)));
        g.FillEllipse(&g2, RectF(g2x, g2y, 380, 320));
    }

    DrawTitleBar(&g, W);
    DrawSidebar(&g, H);

    auto state = g.Save();
    g.SetClip(Rect(SIDE_W, TITLE_H, W - SIDE_W, H - TITLE_H), CombineModeReplace);
    float ease = EaseOutCubic(g_pageAnim);
    REAL slideY = (1.0f - ease) * 14.0f;
    g.TranslateTransform(0, slideY);
    RectF content((REAL)SIDE_W, (REAL)TITLE_H, (REAL)(W - SIDE_W), (REAL)(H - TITLE_H));
    if (g_tab == 0) DrawDashboard(&g, content);
    else if (g_tab == 1) DrawDetails(&g, content);
    else if (g_tab == 2) DrawHistory(&g, content);
    else if (g_tab == 3) DrawLab(&g, content);
    else if (g_tab == 4) DrawOverlayTab(&g, content);
    else DrawSettings(&g, content);
    g.Restore(state);

    StrokeRound(&g, RectF(0.5f, 0.5f, (REAL)W - 1.0f, (REAL)H - 1.0f), 12, WithAlpha(T.border, 190), 1.0f);
    BitBlt(hdc, 0, 0, W, H, memDC, 0, 0, SRCCOPY);
}

// ================= slider dragging =================
static void ApplySliderAt(int sliderId, int mouseX) {
    int idx = -1;
    if (sliderId == H_SLIDER_HUE) idx = 0;
    else if (sliderId == H_SLIDER_VAL) idx = 1;
    else if (sliderId == H_SLIDER_SCALE) idx = 2;
    else if (sliderId == H_SLIDER_KOP) idx = 3;
    else if (sliderId == H_SLIDER_BOP) idx = 4;
    else if (sliderId == H_SLIDER_GOAL) idx = 5;
    if (idx < 0) return;

    const RECT& r = g_sliderRects[idx];
    if (r.right <= r.left) return;
    float t = Clamp01((float)(mouseX - r.left) / (float)(r.right - r.left));

    if (idx == 0) {
        g_curHue = t * 359.5f;
        *GetTargetColorPtr() = HueShadeToRgb(g_curHue, g_curShade);
    } else if (idx == 1) {
        g_curShade = t;
        *GetTargetColorPtr() = HueShadeToRgb(g_curHue, g_curShade);
    } else if (idx == 2) {
        g_settings.overlayScale = 0.55f + t * (1.60f - 0.55f);
    } else if (idx == 3) {
        g_settings.overlayKeyOpacity = 0.25f + t * (1.0f - 0.25f);
    } else if (idx == 4) {
        g_settings.overlayBgOpacity = 0.05f + t * (1.0f - 0.05f);
    } else if (idx == 5) {
        // daily goal: 0 .. 100,000 keys/day in steps of 500 (0 = off)
        long long v = (long long)((t * 100000.0 / 500.0) + 0.5) * 500;
        g_settings.dailyGoal = std::min((long long)100000, std::max((long long)0, v));
        g_dirty = true;
        return;
    }
    g_dirty = true;
    OverlaySyncSettings();
}

// ================= input =================
bool UiIsHoveringInteractive() {
    if (!g_mouseIn) return false;
    for (int i = (int)g_hots.size() - 1; i >= 0; --i) {
        const RECT& r = g_hots[i].r;
        if (g_mouse.x >= r.left && g_mouse.x < r.right && g_mouse.y >= r.top && g_mouse.y < r.bottom)
            return true;
    }
    return false;
}

void UiMouseMove(POINT pt, bool inWindow) {
    g_mouse = pt;
    g_mouseIn = inWindow;
    if (inWindow && !g_tracked) {
        TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, g_hwnd, 0};
        TrackMouseEvent(&t);
        g_tracked = true;
    }
    if (g_activeSlider != -1) {
        ApplySliderAt(g_activeSlider, pt.x);
    }
    if (g_dragging) {
        POINT c;
        GetCursorPos(&c);
        SetWindowPos(g_hwnd, nullptr, g_dragWin.x + (c.x - g_dragCur.x), g_dragWin.y + (c.y - g_dragCur.y),
                     0, 0, SWP_NOSIZE | SWP_NOZORDER);
    } else if (inWindow) {
        // no direct repaint here anymore — UiTick notices the motion and the
        // adaptive painter decides the frame rate (much cheaper while idle)
        g_mouseMoved = true;
    }
}

void UiMouseDown(POINT pt) {
    g_mouse = pt;
    g_mouseIn = true;
    for (int i = (int)g_hots.size() - 1; i >= 0; --i) {
        const RECT& r = g_hots[i].r;
        if (pt.x >= r.left && pt.x < r.right && pt.y >= r.top && pt.y < r.bottom) {
            int id = g_hots[i].id;
            if (id >= H_OV_KEY_BASE) {
                int idx = id - H_OV_KEY_BASE;
                const auto& lay = OverlayKeyLayout();
                if (idx >= 0 && idx < (int)lay.size()) {
                    int vk = lay[idx].vk;
                    if (g_settings.overlayKeys.count(vk)) g_settings.overlayKeys.erase(vk);
                    else g_settings.overlayKeys.insert(vk);
                    g_dirty = true;
                    OverlaySyncSettings();
                    SaveAll();
                }
                InvalidateRect(g_hwnd, nullptr, FALSE);
                return;
            }
            if (id >= H_OV_SWATCH_BASE && id < H_OV_SWATCH_BASE + 9) {
                *GetTargetColorPtr() = SWATCHES[id - H_OV_SWATCH_BASE];
                SyncHueShadeFromTarget();
                g_dirty = true;
                OverlaySyncSettings();
                SaveAll();
                InvalidateRect(g_hwnd, nullptr, FALSE);
                return;
            }
            if (id >= H_THEME_SW_BASE && id < H_THEME_SW_BASE + kThemeCount) {
                SetTheme(id - H_THEME_SW_BASE);
                InvalidateRect(g_hwnd, nullptr, FALSE);
                return;
            }
            switch (id) {
                case H_NAV0: case H_NAV1: case H_NAV2:
                case H_NAV3: case H_NAV4: case H_NAV5: {
                    int nt = id - H_NAV0;
                    if (nt != g_tab) { g_tab = nt; g_scroll = g_scrollTarget = 0.0f; g_pageAnim = 0.0f; }
                    break;
                }
                case H_CPS_START:
                    if (g_clickTest.state == 1) TrackerCancelTest(true);
                    else TrackerStartTest(true);
                    break;
                case H_TYPE_START:
                    if (g_typeTest.state == 1) TrackerCancelTest(false);
                    else TrackerStartTest(false);
                    break;
                case H_HUD_TOGGLE:
                    g_settings.hudEnabled = !g_settings.hudEnabled;
                    HudSyncSettings();
                    g_dirty = true;
                    SaveAll();
                    break;
                case H_THEME:
                    SetTheme((g_settings.theme + 1) % kThemeCount); break;
                case H_MIN:
                    ShowWindow(g_hwnd, SW_HIDE); break;
                case H_CLOSE:
                    if (g_settings.closeToTray) ShowWindow(g_hwnd, SW_HIDE); else DestroyWindow(g_hwnd); break;
                case H_TOG_AUTO:
                    g_settings.autostart = !g_settings.autostart; ApplyAutostart(); g_dirty = true; SaveAll(); break;
                case H_TOG_STARTMIN:
                    g_settings.startMinimized = !g_settings.startMinimized; g_dirty = true; SaveAll(); break;
                case H_TOG_CLOSETRAY:
                    g_settings.closeToTray = !g_settings.closeToTray; g_dirty = true; SaveAll(); break;
                case H_TOG_AUTOUPD:
                    g_settings.updateAuto = !g_settings.updateAuto; g_dirty = true; SaveAll(); break;
                case H_RESET:
                    if (!g_resetArmed) { g_resetArmed = true; g_resetArmTick = GetTickCount(); }
                    else {
                        g_session.clear(); g_totals.clear();
                        TrackerReset();
                        g_dirty = true; SaveAll(); g_resetArmed = false;
                    }
                    break;
                case H_OPENFOLDER:
                    ShellExecuteW(nullptr, L"open", DataDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
                case H_SCOPE0: g_scope = 0; break;
                case H_SCOPE1: g_scope = 1; break;
                case H_HIST0: case H_HIST1: case H_HIST2: case H_HIST3: case H_HIST4:
                    g_histView = id - H_HIST0;
                    break;
                case H_HIST_LAB:
                    g_tab = 3;
                    g_scroll = g_scrollTarget = 0.0f;
                    g_pageAnim = 0.0f;
                    break;
                case H_CHECKUPD:
                    g_updCheckTick = GetTickCount();
                    UpdaterCheckNow();
                    break;
                case H_GOALSET:
                    g_tab = 5;
                    g_scroll = g_scrollTarget = 0.0f;
                    g_pageAnim = 0.0f;
                    break;
                case H_EXPORTCSV:
                    ExportCsv();
                    break;
                case H_COPYSUM:
                    CopySummaryToClipboard();
                    break;

                case H_OV_ENABLE:
                    g_settings.overlayEnabled = !g_settings.overlayEnabled;
                    OverlaySyncSettings(); g_dirty = true; SaveAll(); break;
                case H_OV_RESETPOS:
                    OverlayResetPosition(); break;
                case H_OV_CLICKTHROUGH:
                    g_settings.overlayClickThrough = !g_settings.overlayClickThrough;
                    OverlaySyncSettings(); g_dirty = true; SaveAll(); break;
                case H_OV_MOUSE:
                    g_settings.overlayMouse = !g_settings.overlayMouse;
                    OverlaySyncSettings(); g_dirty = true; SaveAll(); break;
                case H_OV_PRESET0: case H_OV_PRESET1: case H_OV_PRESET2: case H_OV_PRESET3: case H_OV_PRESET4:
                    ApplyOverlayPreset(id - H_OV_PRESET0);
                    OverlaySyncSettings(); g_dirty = true; SaveAll(); break;
                case H_OV_CTARGET0: case H_OV_CTARGET1: case H_OV_CTARGET2: case H_OV_CTARGET3:
                    g_colorTarget = id - H_OV_CTARGET0;
                    SyncHueShadeFromTarget();
                    break;
                case H_OV_BG0: case H_OV_BG1: case H_OV_BG2:
                    g_settings.overlayBgMode = id - H_OV_BG0;
                    OverlaySyncSettings(); g_dirty = true; SaveAll(); break;
                case H_SLIDER_HUE: case H_SLIDER_VAL: case H_SLIDER_SCALE: case H_SLIDER_KOP: case H_SLIDER_BOP:
                case H_SLIDER_GOAL:
                    g_activeSlider = id;
                    SetCapture(g_hwnd);
                    ApplySliderAt(id, pt.x);
                    break;
            }
            InvalidateRect(g_hwnd, nullptr, FALSE);
            return;
        }
    }
    if (pt.y < TITLE_H) {
        g_dragging = true;
        GetCursorPos(&g_dragCur);
        RECT wr;
        GetWindowRect(g_hwnd, &wr);
        g_dragWin.x = wr.left;
        g_dragWin.y = wr.top;
    }
}

void UiMouseUp(POINT) {
    g_dragging = false;
    if (g_activeSlider != -1) {
        g_activeSlider = -1;
        ReleaseCapture();
        SaveAll();
    }
}

void UiMouseWheel(int delta, POINT) {
    if (g_tab == 1) {
        g_scrollTarget -= ((float)delta / 120.0f) * 56.0f;
        if (g_scrollTarget < 0.0f) g_scrollTarget = 0.0f;
        if (g_scrollTarget > g_maxScroll) g_scrollTarget = g_maxScroll;
        InvalidateRect(g_hwnd, nullptr, FALSE);
    }
}

void UiMouseLeave() {
    g_tracked = false;
    UiMouseMove(POINT{-1, -1}, false);
}
