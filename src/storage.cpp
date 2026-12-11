#include "app.h"
#include <shlobj.h>
#include <objbase.h>
#include <sstream>
#include <algorithm>
#include <cwchar>
#include <cstdio>

Settings g_settings;
Stats g_session;
Stats g_totals;
bool g_dirty = false;
std::chrono::steady_clock::time_point g_startTime;
HINSTANCE g_hInst = nullptr;
HWND g_hwnd = nullptr;
HWND g_overlayHwnd = nullptr;

// ================= tiny JSON parser =================
struct Json {
    enum T { NUL, BOOL, NUM, STR, OBJ, ARR } t = NUL;
    bool b = false;
    double n = 0;
    std::string s;
    std::map<std::string, Json> o;
    std::vector<Json> a;
};
struct Parser {
    const char* p;
    const char* e;
    void ws() { while (p < e && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++; }
    bool parse(Json& j) { ws(); return value(j); }
    bool value(Json& j) {
        ws();
        if (p >= e) return false;
        char c = *p;
        if (c == '{') {
            j.t = Json::OBJ; p++; ws();
            if (p < e && *p == '}') { p++; return true; }
            while (true) {
                Json k; if (!value(k) || k.t != Json::STR) return false;
                ws(); if (p >= e || *p != ':') return false; p++;
                Json v; if (!value(v)) return false;
                j.o[k.s] = v; ws();
                if (p < e && *p == ',') { p++; continue; }
                if (p < e && *p == '}') { p++; return true; }
                return false;
            }
        }
        if (c == '[') {
            j.t = Json::ARR; p++; ws();
            if (p < e && *p == ']') { p++; return true; }
            while (true) {
                Json v; if (!value(v)) return false;
                j.a.push_back(v); ws();
                if (p < e && *p == ',') { p++; continue; }
                if (p < e && *p == ']') { p++; return true; }
                return false;
            }
        }
        if (c == '"') {
            j.t = Json::STR; p++;
            std::string out;
            while (p < e && *p != '"') {
                if (*p == '\\' && p + 1 < e) {
                    p++;
                    if (*p == 'n') out += '\n';
                    else if (*p == 't') out += '\t';
                    else if (*p == 'r') out += '\r';
                    else out += *p;
                    p++;
                } else { out += *p; p++; }
            }
            if (p < e) p++;
            j.s = out; return true;
        }
        if (c == 't') { if (e - p >= 4 && !strncmp(p, "true", 4)) { p += 4; j.t = Json::BOOL; j.b = true; return true; } return false; }
        if (c == 'f') { if (e - p >= 5 && !strncmp(p, "false", 5)) { p += 5; j.t = Json::BOOL; j.b = false; return true; } return false; }
        if (c == 'n') { if (e - p >= 4 && !strncmp(p, "null", 4)) { p += 4; j.t = Json::NUL; return true; } return false; }
        char* end = nullptr;
        double v = strtod(p, &end);
        if (end == p) return false;
        p = end; j.t = Json::NUM; j.n = v; return true;
    }
};
static const Json* Get(const Json& j, const char* key) { auto it = j.o.find(key); return it == j.o.end() ? nullptr : &it->second; }
static long long GetLL(const Json& j, const char* key, long long def = 0) { auto v = Get(j, key); return (v && v->t == Json::NUM) ? (long long)v->n : def; }
static double GetD(const Json& j, const char* key, double def = 0) { auto v = Get(j, key); return (v && v->t == Json::NUM) ? v->n : def; }
static bool GetB(const Json& j, const char* key, bool def = false) { auto v = Get(j, key); return (v && v->t == Json::BOOL) ? v->b : def; }
static uint32_t GetColor(const Json& j, const char* key, uint32_t def) {
    auto v = Get(j, key);
    if (!v) return def;
    if (v->t == Json::NUM) return (uint32_t)v->n;
    if (v->t == Json::STR && !v->s.empty()) {
        const char* s = v->s.c_str();
        if (s[0] == '#') s++;
        unsigned int rgb = 0;
        if (sscanf(s, "%x", &rgb) == 1) {
            if (strlen(s) <= 6) return 0xFF000000u | rgb;
            return (uint32_t)rgb;
        }
    }
    return def;
}
static std::string HexColor(uint32_t c) {
    char buf[16];
    snprintf(buf, sizeof(buf), "#%06X", (unsigned int)(c & 0x00FFFFFFu));
    return buf;
}
// escape a UTF-8 string for use inside a JSON string literal
static std::string JsonEsc(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o.push_back('\\'); o.push_back((char)c); }
        else if (c < 0x20) { /* drop control characters (never valid in exe names) */ }
        else o.push_back((char)c);
    }
    return o;
}

// ================= paths & file IO =================
static std::wstring LegacyDataFile() {
    std::wstring dir;
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p)) && p) {
        dir = p;
        CoTaskMemFree(p);
    } else {
        wchar_t buf[MAX_PATH]{};
        GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
        dir = buf;
    }
    return dir + L"\\KeyMouseCounter\\data.json";
}

std::wstring DataDir() {
    static std::wstring dir;
    if (dir.empty()) {
        PWSTR p = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &p)) && p) {
            dir = p;
            CoTaskMemFree(p);
        } else {
            wchar_t buf[MAX_PATH]{};
            GetEnvironmentVariableW(L"USERPROFILE", buf, MAX_PATH);
            dir = std::wstring(buf) + L"\\Documents";
        }
        dir += L"\\KeyMouseCounter";
        CreateDirectoryW(dir.c_str(), nullptr);
    }
    return dir;
}
static std::wstring DataFile() { return DataDir() + L"\\data.json"; }

static bool ReadTextFile(const std::wstring& path, std::string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    GetFileSizeEx(h, &sz);
    out.resize((size_t)sz.QuadPart);
    DWORD rd = 0;
    ReadFile(h, out.data(), (DWORD)out.size(), &rd, nullptr);
    CloseHandle(h);
    out.resize(rd);
    return true;
}
static bool WriteTextFile(const std::wstring& path, const std::string& data) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    WriteFile(h, data.data(), (DWORD)data.size(), &wr, nullptr);
    CloseHandle(h);
    return wr == data.size();
}

// ================= load / save =================
void LoadAll() {
    ApplyOverlayPreset(0); // default 60% + arrows if no saved keys yet

    std::string text;
    if (!ReadTextFile(DataFile(), text)) {
        // Migrate seamlessly from legacy LocalAppData location if present
        std::string legacy;
        if (ReadTextFile(LegacyDataFile(), legacy)) {
            text = legacy;
            WriteTextFile(DataFile(), text);
        } else {
            return;
        }
    }
    Json root;
    Parser ps{text.data(), text.data() + text.size()};
    if (!ps.parse(root) || root.t != Json::OBJ) return;

    if (auto* s = Get(root, "settings")) {
        // theme: new key first, fall back to the legacy dark/light flag
        g_settings.theme = std::clamp((int)GetLL(*s, "theme", GetB(*s, "dark", true) ? 0 : 1), 0, 5);
        g_settings.autostart = GetB(*s, "autostart", false);
        g_settings.startMinimized = GetB(*s, "startMinimized", false);
        g_settings.closeToTray = GetB(*s, "closeToTray", true);
        g_settings.updateAuto = GetB(*s, "updateAuto", true);
        if (auto* d = Get(*s, "updateDismissed")) {
            if (d->t == Json::STR) g_settings.updateDismissed = d->s;
        }
    }
    if (auto* ov = Get(root, "overlay")) {
        g_settings.overlayEnabled = GetB(*ov, "enabled", true);
        g_settings.overlayX = (int)GetLL(*ov, "x", -1);
        g_settings.overlayY = (int)GetLL(*ov, "y", 18);
        g_settings.overlayScale = std::clamp((float)GetD(*ov, "scale", 0.95), 0.55f, 1.60f);
        g_settings.overlayKeyOpacity = std::clamp((float)GetD(*ov, "keyOpacity", 0.92), 0.25f, 1.0f);
        g_settings.overlayBgMode = std::clamp((int)GetLL(*ov, "bgMode", 0), 0, 2);
        g_settings.overlayBgOpacity = std::clamp((float)GetD(*ov, "bgOpacity", 0.48), 0.05f, 1.0f);
        g_settings.overlayClickThrough = GetB(*ov, "clickThrough", false);
        g_settings.overlayActiveColor = GetColor(*ov, "activeColor", 0xFF6366F1);
        g_settings.overlayKeyColor = GetColor(*ov, "keyColor", 0xFF181D29);
        g_settings.overlayTextColor = GetColor(*ov, "textColor", 0xFFF1F5F9);
        g_settings.overlayBgColor = GetColor(*ov, "bgColor", 0xFF0D111A);
        if (auto* ks = Get(*ov, "keys")) {
            if (ks->t == Json::ARR) {
                g_settings.overlayKeys.clear();
                for (auto& item : ks->a) {
                    if (item.t == Json::NUM) g_settings.overlayKeys.insert((int)item.n);
                }
            }
        }
    }
    if (auto* t = Get(root, "totals")) {
        g_totals.keys = GetLL(*t, "keys");
        g_totals.clicks = GetLL(*t, "clicks");
        g_totals.wheel = GetLL(*t, "wheel");
        g_totals.distance = GetLL(*t, "distance");
        if (auto* pk = Get(*t, "perKey"))
            for (auto& kv : pk->o) g_totals.perKey[std::stoi(kv.first)] = (long long)kv.second.n;
        if (auto* pm = Get(*t, "perMouse"))
            for (auto& kv : pm->o) g_totals.perMouse[std::stoi(kv.first)] = (long long)kv.second.n;
    }
    if (auto* h = Get(root, "history")) {
        if (auto* td = Get(*h, "today"))
            if (td->t == Json::STR) g_histToday = td->s;
        if (auto* hrs = Get(*h, "hours")) {
            if (auto* k = Get(*hrs, "k"))
                if (k->t == Json::ARR)
                    for (size_t i = 0; i < k->a.size() && i < 24; i++)
                        if (k->a[i].t == Json::NUM) g_histHourKeys[i] = (long long)k->a[i].n;
            if (auto* c = Get(*hrs, "c"))
                if (c->t == Json::ARR)
                    for (size_t i = 0; i < c->a.size() && i < 24; i++)
                        if (c->a[i].t == Json::NUM) g_histHourClicks[i] = (long long)c->a[i].n;
        }
        if (auto* days = Get(*h, "days"))
            if (days->t == Json::OBJ)
                for (auto& kv : days->o)
                    if (kv.second.t == Json::OBJ) {
                        DayStat ds;
                        ds.keys = GetLL(kv.second, "k");
                        ds.clicks = GetLL(kv.second, "c");
                        g_histDays[kv.first] = ds;
                    }
    }
    if (auto* apps = Get(root, "apps"))
        if (apps->t == Json::OBJ)
            for (auto& kv : apps->o)
                if (kv.second.t == Json::OBJ) {
                    AppStat as;
                    as.keys = GetLL(kv.second, "k");
                    as.clicks = GetLL(kv.second, "c");
                    g_appTotals[kv.first] = as;
                }
    if (auto* r = Get(root, "records")) {
        g_records.bestCps = GetLL(*r, "cps");
        g_records.bestClicks10s = GetLL(*r, "clicks10s");
        g_records.bestApm = GetLL(*r, "apm");
        g_records.clickTest = GetLL(*r, "clickTest");
        g_records.typeTest = GetLL(*r, "typeTest");
    }
    if (auto* hd = Get(root, "hud")) {
        g_settings.hudEnabled = GetB(*hd, "enabled", false);
        g_settings.hudX = (int)GetLL(*hd, "x", -1);
        g_settings.hudY = (int)GetLL(*hd, "y", 16);
    }
}

void SaveAll() {
    std::ostringstream os;
    os << "{\n  \"settings\": {\"dark\": " << ((g_settings.theme != 1) ? "true" : "false")
       << ", \"theme\": " << g_settings.theme
       << ", \"autostart\": " << (g_settings.autostart ? "true" : "false")
       << ", \"startMinimized\": " << (g_settings.startMinimized ? "true" : "false")
       << ", \"closeToTray\": " << (g_settings.closeToTray ? "true" : "false")
       << ", \"updateAuto\": " << (g_settings.updateAuto ? "true" : "false")
       << ", \"updateDismissed\": \"" << JsonEsc(g_settings.updateDismissed) << "\""
       << "},\n";

    os << "  \"overlay\": {\n"
       << "    \"enabled\": " << (g_settings.overlayEnabled ? "true" : "false")
       << ", \"x\": " << g_settings.overlayX
       << ", \"y\": " << g_settings.overlayY
       << ", \"scale\": " << g_settings.overlayScale
       << ", \"keyOpacity\": " << g_settings.overlayKeyOpacity
       << ", \"bgMode\": " << g_settings.overlayBgMode
       << ", \"bgOpacity\": " << g_settings.overlayBgOpacity
       << ", \"clickThrough\": " << (g_settings.overlayClickThrough ? "true" : "false") << ",\n"
       << "    \"activeColor\": \"" << HexColor(g_settings.overlayActiveColor) << "\""
       << ", \"keyColor\": \"" << HexColor(g_settings.overlayKeyColor) << "\""
       << ", \"textColor\": \"" << HexColor(g_settings.overlayTextColor) << "\""
       << ", \"bgColor\": \"" << HexColor(g_settings.overlayBgColor) << "\",\n"
       << "    \"keys\": [";
    bool first = true;
    for (int vk : g_settings.overlayKeys) {
        if (!first) os << ", ";
        first = false;
        os << vk;
    }
    os << "]\n  },\n";

    os << "  \"totals\": {\"keys\": " << g_totals.keys
       << ", \"clicks\": " << g_totals.clicks
       << ", \"wheel\": " << g_totals.wheel
       << ", \"distance\": " << g_totals.distance << ",\n";
    os << "    \"perKey\": {";
    first = true;
    for (auto& kv : g_totals.perKey) { if (!first) os << ", "; first = false; os << "\"" << kv.first << "\": " << kv.second; }
    os << "},\n    \"perMouse\": {";
    first = true;
    for (auto& kv : g_totals.perMouse) { if (!first) os << ", "; first = false; os << "\"" << kv.first << "\": " << kv.second; }
    os << "}\n  },\n";

    // ---- daily/hourly history ----
    os << "  \"history\": {\"today\": \"" << JsonEsc(g_histToday) << "\", \"hours\": {\"k\": [";
    for (int i = 0; i < 24; i++) { if (i) os << ", "; os << g_histHourKeys[i]; }
    os << "], \"c\": [";
    for (int i = 0; i < 24; i++) { if (i) os << ", "; os << g_histHourClicks[i]; }
    os << "]}, \"days\": {";
    first = true;
    for (auto& kv : g_histDays) {
        if (!first) os << ", ";
        first = false;
        os << "\"" << JsonEsc(kv.first) << "\": {\"k\": " << kv.second.keys
           << ", \"c\": " << kv.second.clicks << "}";
    }
    os << "}},\n";

    // ---- per-application totals ----
    os << "  \"apps\": {";
    first = true;
    for (auto& kv : g_appTotals) {
        if (!first) os << ", ";
        first = false;
        os << "\"" << JsonEsc(kv.first) << "\": {\"k\": " << kv.second.keys
           << ", \"c\": " << kv.second.clicks << "}";
    }
    os << "},\n";

    // ---- personal records ----
    os << "  \"records\": {\"cps\": " << g_records.bestCps
       << ", \"clicks10s\": " << g_records.bestClicks10s
       << ", \"apm\": " << g_records.bestApm
       << ", \"clickTest\": " << g_records.clickTest
       << ", \"typeTest\": " << g_records.typeTest << "},\n";

    // ---- game HUD placement ----
    os << "  \"hud\": {\"enabled\": " << (g_settings.hudEnabled ? "true" : "false")
       << ", \"x\": " << g_settings.hudX
       << ", \"y\": " << g_settings.hudY << "}\n";

    os << "}\n";
    if (WriteTextFile(DataFile(), os.str())) g_dirty = false;
}

// ================= autostart (registry Run key) =================
std::wstring ExePath() {
    wchar_t buf[4096];
    GetModuleFileNameW(nullptr, buf, 4096);
    return buf;
}
void ApplyAutostart() {
    HKEY h = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &h) != ERROR_SUCCESS) return;
    if (g_settings.autostart) {
        std::wstring q = L"\"" + ExePath() + L"\"";
        RegSetValueExW(h, L"KeyMouseCounter", 0, REG_SZ, (const BYTE*)q.c_str(), (DWORD)((q.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(h, L"KeyMouseCounter");
    }
    RegCloseKey(h);
}
bool ReadAutostart() {
    HKEY h = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_QUERY_VALUE, &h) != ERROR_SUCCESS) return false;
    wchar_t buf[4096];
    DWORD sz = sizeof(buf), type = 0;
    LONG r = RegQueryValueExW(h, L"KeyMouseCounter", nullptr, &type, (BYTE*)buf, &sz);
    RegCloseKey(h);
    return r == ERROR_SUCCESS;
}

// ================= helpers =================
int NormVk(int vk) {
    switch (vk) {
        case VK_LSHIFT: case VK_RSHIFT: return VK_SHIFT;
        case VK_LCONTROL: case VK_RCONTROL: return VK_CONTROL;
        case VK_LMENU: case VK_RMENU: return VK_MENU;
        case VK_RWIN: return VK_LWIN;
        default: return vk;
    }
}

std::wstring KeyName(int vk) {
    switch (vk) {
        case VK_LBUTTON: return L"LMB";
        case VK_RBUTTON: return L"RMB";
        case VK_MBUTTON: return L"MMB";
        case VK_ESCAPE: return L"Esc";
        case VK_BACK: return L"Backspace";
        case VK_TAB: return L"Tab";
        case VK_RETURN: return L"Enter";
        case VK_SHIFT: return L"Shift";
        case VK_CONTROL: return L"Ctrl";
        case VK_MENU: return L"Alt";
        case VK_PAUSE: return L"Pause";
        case VK_CAPITAL: return L"Caps Lock";
        case VK_SPACE: return L"Space";
        case VK_PRIOR: return L"PgUp";
        case VK_NEXT: return L"PgDn";
        case VK_END: return L"End";
        case VK_HOME: return L"Home";
        case VK_LEFT: return L"Left";
        case VK_UP: return L"Up";
        case VK_RIGHT: return L"Right";
        case VK_DOWN: return L"Down";
        case VK_SNAPSHOT: return L"PrtSc";
        case VK_INSERT: return L"Insert";
        case VK_DELETE: return L"Delete";
        case VK_LWIN: return L"Win";
        case VK_APPS: return L"Menu";
        case VK_SCROLL: return L"ScrLk";
        case VK_OEM_3: return L"`";
        case VK_OEM_MINUS: return L"-";
        case VK_OEM_PLUS: return L"=";
        case VK_OEM_4: return L"[";
        case VK_OEM_6: return L"]";
        case VK_OEM_5: return L"\\";
        case VK_OEM_1: return L";";
        case VK_OEM_7: return L"'";
        case VK_OEM_COMMA: return L",";
        case VK_OEM_PERIOD: return L".";
        case VK_OEM_2: return L"/";
        case VK_MULTIPLY: return L"Num *";
        case VK_ADD: return L"Num +";
        case VK_SUBTRACT: return L"Num -";
        case VK_DECIMAL: return L"Num .";
        case VK_DIVIDE: return L"Num /";
        default:
            if (vk >= 'A' && vk <= 'Z') return std::wstring(1, (wchar_t)vk);
            if (vk >= '0' && vk <= '9') return std::wstring(1, (wchar_t)vk);
            if (vk >= VK_F1 && vk <= VK_F24) return L"F" + std::to_wstring(vk - VK_F1 + 1);
            if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return L"Num " + std::to_wstring(vk - VK_NUMPAD0);
            wchar_t buf[16];
            swprintf(buf, 16, L"0x%02X", vk);
            return buf;
    }
}

std::wstring FormatNum(long long v) {
    bool neg = v < 0;
    unsigned long long u = neg ? (unsigned long long)(-v) : (unsigned long long)v;
    std::wstring s = std::to_wstring(u), out;
    int c = 0;
    for (int i = (int)s.size() - 1; i >= 0; --i) {
        out.push_back(s[i]);
        if (++c % 3 == 0 && i > 0) out.push_back(',');
    }
    std::reverse(out.begin(), out.end());
    if (neg) out.insert(out.begin(), '-');
    return out;
}

std::wstring FormatDistance(long long px) {
    double m = px / 3780.0; // ~96 dpi
    wchar_t buf[64];
    if (m < 1.0) swprintf(buf, 64, L"%.0f cm", px / 37.8);
    else if (m < 1000.0) swprintf(buf, 64, L"%.0f m", m);
    else swprintf(buf, 64, L"%.2f km", m / 1000.0);
    return buf;
}

std::wstring FormatDuration(std::chrono::steady_clock::duration d) {
    long long s = std::chrono::duration_cast<std::chrono::seconds>(d).count();
    wchar_t buf[32];
    swprintf(buf, 32, L"%02lld:%02lld:%02lld", s / 3600, (s % 3600) / 60, s % 60);
    return buf;
}
