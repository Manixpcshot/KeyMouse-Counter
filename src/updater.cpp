#include "app.h"
#include "updater_util.h"
#include <winhttp.h>
#include <dwmapi.h>
#include <gdiplus.h>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cwchar>
#include <ctime>
#include <vector>

using namespace Gdiplus;

// ================= state shared between threads =================
// Written by a worker thread right before it posts a message to the main
// window; read by the main thread while handling that message. Only one
// check runs at a time (g_checkRunning), so there is no concurrent writer.
static std::string g_pendingTag; // e.g. "v1.4"
static std::string g_pendingUrl; // asset browser_download_url
static long long g_pendingSize = -1;
static volatile LONG g_checkRunning = 0;
static volatile LONG g_dlRunning = 0;
static int g_dlLastPct = -1; // last percent posted to the update dialog

static std::string CurrentVersion() {
    std::string s;
    for (const wchar_t* p = KMC_VERSION; *p; ++p) s.push_back((char)*p);
    return s;
}

// ================= WinHTTP =================
struct HttpHandle {
    HINTERNET h = nullptr;
    ~HttpHandle() { if (h) WinHttpCloseHandle(h); }
};

static HINTERNET OpenSession() {
    HINTERNET ses = WinHttpOpen(L"KeyMouseCounter-Updater/" KMC_VERSION,
                                WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) {
        ses = WinHttpOpen(L"KeyMouseCounter-Updater/" KMC_VERSION,
                          WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                          WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!ses) return nullptr;
    WinHttpSetTimeouts(ses, 8000, 8000, 15000, 30000);
    DWORD prot = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    WinHttpSetOption(ses, WINHTTP_OPTION_SECURE_PROTOCOLS, &prot, sizeof(prot));
    return ses;
}

static bool QueryStatus200(HINTERNET req) {
    DWORD status = 0, sz = sizeof(status);
    if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX))
        return false;
    return status == 200;
}

// GET https://host/path (extraHeaders may be null), body -> out.
static bool HttpGetString(const wchar_t* host, const wchar_t* path,
                          const wchar_t* extraHeaders, std::string& out) {
    out.clear();
    HttpHandle ses;
    ses.h = OpenSession();
    if (!ses.h) return false;
    HttpHandle con;
    con.h = WinHttpConnect(ses.h, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!con.h) return false;
    HttpHandle req;
    req.h = WinHttpOpenRequest(con.h, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                               WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!req.h) return false;
    if (extraHeaders)
        WinHttpAddRequestHeaders(req.h, extraHeaders, (DWORD)wcslen(extraHeaders),
                                 WINHTTP_ADDREQ_FLAG_ADD);
    if (!WinHttpSendRequest(req.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
        return false;
    if (!WinHttpReceiveResponse(req.h, nullptr)) return false;
    if (!QueryStatus200(req.h)) return false;

    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(req.h, &avail) && avail > 0) {
        std::vector<char> buf(avail);
        DWORD read = 0;
        if (!WinHttpReadData(req.h, buf.data(), avail, &read) || read == 0) break;
        out.append(buf.data(), read);
        avail = 0;
    }
    return !out.empty();
}

// GET the release asset (follows GitHub's redirect) and write it to `file`.
static bool HttpDownloadToFile(const wchar_t* host, const wchar_t* path,
                               const std::wstring& file, long long expectedSize) {
    HttpHandle ses;
    ses.h = OpenSession();
    if (!ses.h) return false;
    HttpHandle con;
    con.h = WinHttpConnect(ses.h, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!con.h) return false;
    HttpHandle req;
    req.h = WinHttpOpenRequest(con.h, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                               WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!req.h) return false;
    if (!WinHttpSendRequest(req.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
        return false;
    if (!WinHttpReceiveResponse(req.h, nullptr)) return false;
    if (!QueryStatus200(req.h)) return false;

    HANDLE hf = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return false;

    long long total = 0;
    bool ok = true;
    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(req.h, &avail) && avail > 0) {
        std::vector<char> buf(avail);
        DWORD read = 0;
        if (!WinHttpReadData(req.h, buf.data(), avail, &read) || read == 0) { ok = false; break; }
        DWORD wrote = 0;
        if (!WriteFile(hf, buf.data(), read, &wrote, nullptr) || wrote != read) { ok = false; break; }
        total += read;
        // push progress to the update dialog (throttled to percent changes)
        if (expectedSize > 0) {
            int pct = (int)((double)total * 100.0 / (double)expectedSize);
            if (pct > 99) pct = 99;
            if (pct != g_dlLastPct) {
                g_dlLastPct = pct;
                if (g_hwnd) PostMessageW(g_hwnd, WM_UPDATE_PROGRESS, (WPARAM)pct, (LPARAM)total);
            }
        }
        avail = 0;
    }
    CloseHandle(hf);

    if (!ok || total < 4096) { DeleteFileW(file.c_str()); return false; }
    if (expectedSize > 0 && total != expectedSize) { DeleteFileW(file.c_str()); return false; }

    // sanity: must be a PE executable ("MZ")
    HANDLE hr = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, 0, nullptr);
    if (hr == INVALID_HANDLE_VALUE) { DeleteFileW(file.c_str()); return false; }
    char magic[2] = {0, 0};
    DWORD rd = 0;
    ReadFile(hr, magic, 2, &rd, nullptr);
    CloseHandle(hr);
    if (rd != 2 || magic[0] != 'M' || magic[1] != 'Z') { DeleteFileW(file.c_str()); return false; }
    return true;
}

// Split "https://host/path" into wide host + path.
static bool SplitUrl(const std::string& url, std::wstring& host, std::wstring& path) {
    const std::string prefix = "https://";
    if (url.compare(0, prefix.size(), prefix) != 0) return false;
    size_t slash = url.find('/', prefix.size());
    if (slash == std::string::npos) return false;
    std::string h = url.substr(prefix.size(), slash - prefix.size());
    std::string p = url.substr(slash);
    if (h.empty() || p.empty()) return false;
    host.clear(); path.clear();
    for (char c : h) host.push_back((wchar_t)(unsigned char)c);
    for (char c : p) path.push_back((wchar_t)(unsigned char)c);
    return true;
}

// ================= check =================
static bool FetchLatestRelease(std::string& tag, std::string& url, long long& size) {
    std::string body;
    if (!HttpGetString(L"api.github.com",
                       L"/repos/Manixpcshot/KeyMouse-Counter/releases/latest",
                       L"Accept: application/vnd.github+json\r\n", body))
        return false;
    if (!KmcJsonGetString(body, "tag_name", tag)) return false;

    // the exe asset: its "name" field appears before size and url
    size_t at = body.find("\"KeyMouseCounter.exe\"");
    if (at == std::string::npos) return false;
    std::string sub = body.substr(at);
    if (!KmcJsonGetString(sub, "browser_download_url", url)) return false;
    size = KmcJsonGetNumber(sub, "size", 0);
    return !url.empty();
}

static void PostStatus(int state, int pct) {
    if (g_hwnd) PostMessageW(g_hwnd, WM_UPDATE_STATUS, (WPARAM)state, (LPARAM)pct);
}

static DWORD WINAPI DownloadThread(LPVOID param); // defined below

static void RunOneCheck(bool manual) {
    std::string tag, url;
    long long size = -1;
    PostStatus(UDS_CHECKING, -1);
    bool ok = FetchLatestRelease(tag, url, size);

    if (!ok) {
        if (g_hwnd) PostMessageW(g_hwnd, WM_UPDATE_FAILED, manual ? 1 : 0, 0);
    } else if (!KmcIsNewer(tag, CurrentVersion())) {
        PostStatus(UDS_UPTODATE, -1);
        if (g_hwnd && manual) PostMessageW(g_hwnd, WM_UPDATE_UPTODATE, 0, 0);
    } else {
        g_pendingTag = tag;
        g_pendingUrl = url;
        g_pendingSize = size;
        PostStatus(UDS_AVAILABLE, -1);

        // already staged by an earlier run? skip straight to "ready to install"
        std::wstring exe = ExePath();
        size_t slash = exe.find_last_of(L'\\');
        std::wstring dir = (slash == std::wstring::npos) ? exe : exe.substr(0, slash + 1);
        std::wstring newFile = dir + L"KeyMouseCounter.exe.new";
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (size > 0 && GetFileAttributesExW(newFile.c_str(), GetFileExInfoStandard, &fad)) {
            unsigned long long fsz = ((unsigned long long)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
            if (fsz == (unsigned long long)size) {
                if (g_hwnd) PostMessageW(g_hwnd, WM_UPDATE_READY, 0, manual ? 1 : 0);
                return;
            }
            DeleteFileW(newFile.c_str()); // stale/partial from an older release
        }

        // manual checks ask first (prompt dialog); auto checks prefetch the
        // download silently in the background and only ask to restart later
        if (manual) {
            if (g_hwnd) PostMessageW(g_hwnd, WM_UPDATE_NOTIFY, 1, 0);
        } else if (g_settings.updateAuto) {
            CreateThread(nullptr, 0, DownloadThread, nullptr, 0, nullptr);
        }
    }
}

static DWORD WINAPI CheckThread(LPVOID param) {
    if (param != nullptr) {
        // manual check: if a background check is running, wait for it (up to
        // 30 s) instead of silently dropping the user's click
        bool got = false;
        for (int i = 0; i < 150 && !got; i++) {
            if (InterlockedCompareExchange(&g_checkRunning, 1, 0) == 0) got = true;
            else Sleep(200);
        }
        if (!got) {
            if (g_hwnd) PostMessageW(g_hwnd, WM_UPDATE_FAILED, 1, 0);
            return 0;
        }
        RunOneCheck(true);
        InterlockedExchange(&g_checkRunning, 0);
        return 0; // one-shot
    }

    // background loop: runs for the whole session (so turning Auto update on
    // later works without a restart); it does nothing while the toggle is off
    Sleep(5000); // never slow down startup
    for (;;) {
        if (g_settings.updateAuto && InterlockedCompareExchange(&g_checkRunning, 1, 0) == 0) {
            RunOneCheck(false);
            InterlockedExchange(&g_checkRunning, 0);
        }
        Sleep(60 * 60 * 1000); // hourly
    }
    return 0;
}

// ================= apply (download + restart) =================
// consent = param != nullptr: the user explicitly pressed the dialog's
// "Download & restart" button. Auto-prefetch runs with consent=0: it only
// stages the file and OFFERS the restart — the swap helper is spawned later
// by UpdaterStartSwap() once the user actually agrees.
static DWORD WINAPI DownloadThread(LPVOID param) {
    const bool consent = (param != nullptr);
    if (InterlockedCompareExchange(&g_dlRunning, 1, 0) != 0) return 0;
    g_dlLastPct = -1;

    std::wstring exe = ExePath();
    size_t slash = exe.find_last_of(L'\\');
    std::wstring dir = (slash == std::wstring::npos) ? exe : exe.substr(0, slash + 1);
    std::wstring newFile = dir + L"KeyMouseCounter.exe.new";

    // staged already (e.g. "Download & restart" pressed after the background
    // prefetch finished)? skip the transfer entirely.
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (g_pendingSize > 0 && GetFileAttributesExW(newFile.c_str(), GetFileExInfoStandard, &fad)) {
        unsigned long long fsz = ((unsigned long long)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
        if (fsz == (unsigned long long)g_pendingSize) {
            InterlockedExchange(&g_dlRunning, 0);
            if (g_hwnd) PostMessageW(g_hwnd, WM_UPDATE_READY, consent ? 1 : 0, 0);
            return 0;
        }
        DeleteFileW(newFile.c_str()); // stale/partial from an older release
    }

    PostStatus(UDS_DOWNLOADING, -1);
    std::wstring host, path;
    bool split = SplitUrl(g_pendingUrl, host, path);
    bool ok = false;
    if (split) ok = HttpDownloadToFile(host.c_str(), path.c_str(), newFile, g_pendingSize);

    if (!ok) {
        DeleteFileW(newFile.c_str());
        if (g_hwnd) PostMessageW(g_hwnd, WM_UPDATE_FAILED, consent ? 1 : 0, 0);
        InterlockedExchange(&g_dlRunning, 0);
        return 0;
    }

    InterlockedExchange(&g_dlRunning, 0);
    if (g_hwnd) PostMessageW(g_hwnd, WM_UPDATE_READY, consent ? 1 : 0, 0);
    return 0;
}

// Spawns the swap helper: it waits for this process to exit, replaces the
// exe with the staged .new file and starts the new build. Returns false if
// the helper could not be started (the caller shows the error dialog).
bool UpdaterStartSwap() {
    std::wstring exe = ExePath();
    size_t slash = exe.find_last_of(L'\\');
    std::wstring dir = (slash == std::wstring::npos) ? exe : exe.substr(0, slash + 1);

    // ASCII helper script: wait for our PID to exit, swap the exe, start the
    // new build, then delete itself. Paths are expanded from %~dp0 at runtime,
    // so the script body stays pure ASCII and works in any install folder.
    std::wstring script = dir + L"kmc-update.cmd";
    char pidA[32];
    snprintf(pidA, sizeof(pidA), "%lu", (unsigned long)GetCurrentProcessId());
    std::string s;
    s += "@echo off\r\n";
    s += ":w\r\n";
    s += "tasklist /FI \"PID eq "; s += pidA; s += "\" 2>nul | find \""; s += pidA; s += "\" >nul\r\n";
    s += "if not errorlevel 1 (timeout /t 1 /nobreak >nul & goto w)\r\n";
    s += "if exist \"%~dp0KeyMouseCounter.exe.new\" move /y \"%~dp0KeyMouseCounter.exe.new\" \"%~dp0KeyMouseCounter.exe\" >nul\r\n";
    s += "start \"\" \"%~dp0KeyMouseCounter.exe\"\r\n";
    s += "del /f /q \"%~f0\"\r\n";

    HANDLE hs = CreateFileW(script.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hs == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    WriteFile(hs, s.data(), (DWORD)s.size(), &wr, nullptr);
    CloseHandle(hs);

    wchar_t comspec[MAX_PATH] = L"cmd.exe";
    GetEnvironmentVariableW(L"COMSPEC", comspec, MAX_PATH);
    std::wstring cmdLine = L"/c call \"" + script + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(comspec, &cmdLine[0], nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi)) {
        DeleteFileW(script.c_str());
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// ================= public API =================
const std::string& UpdaterPendingTag() { return g_pendingTag; }

void UpdaterStart() {
    CreateThread(nullptr, 0, CheckThread, nullptr, 0, nullptr); // auto loop
}

void UpdaterCheckNow() {
    CreateThread(nullptr, 0, CheckThread, (LPVOID)1, 0, nullptr); // manual one-shot
}

void UpdaterApplyNow() {
    if (g_pendingUrl.empty()) return;
    // param != nullptr = consented: the user pressed "Download & restart",
    // so a finished download must restart even if the dialog was dismissed
    CreateThread(nullptr, 0, DownloadThread, (LPVOID)1, 0, nullptr);
}

// ================= custom update dialog =================
// Modern GDI+ popup for the four update states (prompt / progress /
// up-to-date / error) — replaces the old MessageBox flow. GDI+ cannot shape
// Persian text, so the dialog copy is English like the rest of the UI.
static HWND g_dlg = nullptr;
static int g_dlgState = 0;      // 1 prompt, 2 progress, 3 up-to-date, 4 error
static ULONGLONG g_dlgBorn = 0;
static float g_dlgAnim = 0.0f;  // entry slide 0..1
static float g_dlgProgE = 0.0f; // eased progress-bar fill 0..1
static int g_dlgTarget = -1;    // last percent reported (-1 = not yet)
static long long g_dlgBytes = 0;
static int g_dlgHover = 0;      // 0 none, 1 primary, 2 secondary
static int g_dlgBaseX = 0, g_dlgBaseY = 0;
static const UINT_PTR DLG_TIMER = 1;
static const int DLG_W = 440, DLG_H = 236;

static RectF g_btnA(0, 0, 0, 0), g_btnB(0, 0, 0, 0); // hit rects (client coords)

struct DlgCols {
    Color card, border, text, muted, accent, accent2, green, red, track;
};
static DlgCols DlgPalette() {
    return DlgCols{
        Color(255, 21, 26, 38),  Color(255, 42, 50, 69),   Color(255, 241, 245, 249),
        Color(255, 138, 148, 166), Color(255, 99, 102, 241), Color(255, 139, 92, 246),
        Color(255, 34, 197, 94), Color(255, 244, 63, 94),  Color(255, 36, 43, 60)};
}

static std::wstring WStr(const std::string& s) {
    std::wstring w;
    w.reserve(s.size());
    for (unsigned char c : s) w.push_back((wchar_t)c);
    return w;
}

// ---- background update status (Settings line) — main-thread owned ----
static int g_statusState = UDS_IDLE;
static int g_statusPct = -1;
static time_t g_statusWhen = 0;

void UpdaterOnStatus(int state, int pct) {
    g_statusState = state;
    g_statusPct = pct;
    if (state == UDS_UPTODATE || state == UDS_ERROR || state == UDS_READY ||
        state == UDS_AVAILABLE)
        g_statusWhen = time(nullptr);
}

int UpdaterStatusState() { return g_statusState; }

const wchar_t* UpdaterStatusLine() {
    static std::wstring buf;
    const std::wstring tag = WStr(g_pendingTag);
    wchar_t when[16] = L"";
    if (g_statusWhen) {
        struct tm* lt = localtime(&g_statusWhen);
        if (lt) swprintf(when, 16, L"%02d:%02d", lt->tm_hour, lt->tm_min);
    }
    switch (g_statusState) {
        case UDS_CHECKING:
            buf = L"Checking GitHub for a newer release…";
            break;
        case UDS_UPTODATE:
            buf = when[0] ? std::wstring(L"Up to date — checked ") + when
                          : std::wstring(L"Up to date");
            break;
        case UDS_AVAILABLE:
            buf = L"v" + tag + L" is available";
            break;
        case UDS_DOWNLOADING:
            buf = g_statusPct >= 0
                ? L"Downloading v" + tag + L"… " + std::to_wstring(g_statusPct) + L"%"
                : L"Downloading v" + tag + L"…";
            break;
        case UDS_READY:
            buf = L"v" + tag + L" downloaded — restart to install";
            break;
        case UDS_ERROR:
            buf = when[0] ? std::wstring(L"Couldn't reach GitHub — last try ") + when
                          : std::wstring(L"Couldn't reach GitHub — will retry automatically");
            break;
        default:
            buf = g_settings.updateAuto ? L"Auto update on — checks every hour"
                                        : L"Auto update off — use Check for updates";
            break;
    }
    return buf.c_str();
}

static bool DlgIn(const RectF& r, int x, int y) {
    return x >= (int)r.X && x < (int)(r.X + r.Width) && y >= (int)r.Y &&
           y < (int)(r.Y + r.Height);
}

static void DlgRoundPath(GraphicsPath& p, const RectF& r, REAL rad) {
    REAL d = rad * 2.0f;
    p.AddArc(r.X, r.Y, d, d, 180, 90);
    p.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    p.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    p.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    p.CloseFigure();
}

static void DlgFillRound(Graphics* g, const RectF& r, REAL rad, const Color& c) {
    GraphicsPath p;
    DlgRoundPath(p, r, rad);
    SolidBrush b(c);
    g->FillPath(&b, &p);
}

static void DlgStrokeRound(Graphics* g, const RectF& r, REAL rad, const Color& c, REAL w) {
    GraphicsPath p;
    DlgRoundPath(p, r, rad);
    Pen pen(c, w);
    g->DrawPath(&pen, &p);
}

static void DlgDrawIcon(Graphics* g, REAL cx, REAL cy, REAL R, int state, ULONGLONG now,
                        const DlgCols& C) {
    RectF c(cx - R, cy - R, R * 2, R * 2);
    if (state == 1 || state == 2 || state == 5) {
        LinearGradientBrush b(PointF(c.X, c.Y), PointF(c.X + c.Width, c.Y + c.Height),
                             C.accent, C.accent2);
        GraphicsPath p;
        DlgRoundPath(p, c, R);
        g->FillPath(&b, &p);
    } else {
        SolidBrush b(state == 3 ? C.green : C.red);
        GraphicsPath p;
        DlgRoundPath(p, c, R);
        g->FillPath(&b, &p);
    }
    Pen white(Color(255, 255, 255, 255), 2.4f);
    white.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
    if (state == 1) { // down arrow = "install update"
        REAL a = R * 0.52f;
        g->DrawLine(&white, cx, cy - a, cx, cy + a * 0.7f);
        g->DrawLine(&white, cx - a * 0.62f, cy + a * 0.1f, cx, cy + a * 0.7f);
        g->DrawLine(&white, cx + a * 0.62f, cy + a * 0.1f, cx, cy + a * 0.7f);
    } else if (state == 2) { // spinning arc while downloading
        REAL ang = (REAL)fmod((double)now, 1000.0) / 1000.0f * 360.0f;
        Pen sp(Color(255, 255, 255, 255), 2.6f);
        sp.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        g->DrawArc(&sp, c, ang, 270);
    } else if (state == 3 || state == 5) { // check mark
        PointF p[3] = {{cx - R * 0.45f, cy + R * 0.02f},
                       {cx - R * 0.10f, cy + R * 0.40f},
                       {cx + R * 0.52f, cy - R * 0.36f}};
        GraphicsPath ck;
        ck.AddLines(p, 3);
        g->DrawPath(&white, &ck);
    } else { // exclamation mark
        g->DrawLine(&white, cx, cy - R * 0.52f, cx, cy + R * 0.10f);
        SolidBrush wb(Color(255, 255, 255, 255));
        g->FillEllipse(&wb, RectF(cx - 1.7f, cy + R * 0.32f, 3.4f, 3.4f));
    }
}

static void DlgDrawButton(Graphics* g, const RectF& r, const std::wstring& label,
                          bool primary, bool hover, const DlgCols& C, Font* fBtn) {
    if (primary) {
        Color c1 = hover ? Color(255, 129, 132, 251) : C.accent;
        Color c2 = hover ? Color(255, 163, 120, 255) : C.accent2;
        LinearGradientBrush b(PointF(r.X, r.Y), PointF(r.X + r.Width, r.Y + r.Height), c1, c2);
        GraphicsPath p;
        DlgRoundPath(p, r, 11);
        g->FillPath(&b, &p);
        DlgStrokeRound(g, r, 11, Color(60, 255, 255, 255), 1.0f);
    } else {
        DlgFillRound(g, r, 11, hover ? Color(255, 37, 44, 62) : Color(255, 29, 34, 48));
        DlgStrokeRound(g, r, 11, hover ? Color(255, 74, 86, 116) : C.border, 1.1f);
    }
    SolidBrush tb(primary ? Color(255, 255, 255, 255) : C.text);
    StringFormat sf;
    sf.SetAlignment(StringAlignmentCenter);
    sf.SetLineAlignment(StringAlignmentCenter);
    g->DrawString(label.c_str(), -1, fBtn, r, &sf, &tb);
}

static void DlgPaint(HWND hw, HDC hdc) {
    RECT rc;
    GetClientRect(hw, &rc);
    const int W = rc.right, H = rc.bottom;
    HDC mdc = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, W, H);
    HGDIOBJ old = SelectObject(mdc, bmp);
    {
        Graphics g(mdc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
        const DlgCols C = DlgPalette();
        const ULONGLONG now = GetTickCount64();

        // card + top accent bar (window region/DWM clips the rounded corners)
        SolidBrush bg(C.card);
        g.FillRectangle(&bg, 0, 0, W, H);
        {
            LinearGradientBrush ab(PointF(0, 0), PointF((REAL)W, 0), C.accent, C.accent2);
            g.FillRectangle(&ab, 0, 0, W, 5);
        }

        // fonts (family registered by UiInit before the updater ever runs)
        static FontFamily* s_fam = nullptr;
        static Font *s_fT = nullptr, *s_fB = nullptr, *s_fSm = nullptr, *s_fBtn = nullptr,
                     *s_fBig = nullptr;
        if (!s_fam) {
            s_fam = new FontFamily(UiFontFamilyName());
            s_fT = new Font(s_fam, 16.5f, FontStyleBold);
            s_fB = new Font(s_fam, 12.5f, FontStyleRegular);
            s_fSm = new Font(s_fam, 11.0f, FontStyleRegular);
            s_fBtn = new Font(s_fam, 12.5f, FontStyleBold);
            s_fBig = new Font(s_fam, 30.0f, FontStyleBold);
        }

        DlgDrawIcon(&g, 48, 66, 20, g_dlgState, now, C);

        StringFormat sf;
        sf.SetAlignment(StringAlignmentNear);
        sf.SetLineAlignment(StringAlignmentCenter);
        SolidBrush tb(C.text), tm(C.muted);

        std::wstring title, sub;
        switch (g_dlgState) {
            case 1:
                title = L"Update available";
                sub = L"Version " + WStr(g_pendingTag) + L" is ready to install.";
                break;
            case 2:
                title = L"Downloading update";
                if (g_dlgTarget >= 0 && g_pendingSize > 0) {
                    wchar_t b[64];
                    swprintf(b, 64, L"%.1f MB of %.1f MB",
                             g_dlgBytes / 1048576.0, g_pendingSize / 1048576.0);
                    sub = b;
                } else {
                    sub = L"Starting download…";
                }
                break;
            case 3:
                title = L"You’re up to date";
                sub = L"KeyMouse Counter " KMC_VERSION L" is the latest version.";
                break;
            case 5:
                title = L"Update ready";
                sub = L"Version " + WStr(g_pendingTag) + L" downloaded — restart to install.";
                break;
            default:
                title = L"Update failed";
                sub = L"Couldn’t download the update.";
                break;
        }
        g.DrawString(title.c_str(), -1, s_fT, RectF(84, 40, W - 108, 26), &sf, &tb);
        g.DrawString(sub.c_str(), -1, s_fB, RectF(84, 66, W - 108, 34), &sf, &tm);

        g_btnA = RectF(0, 0, 0, 0);
        g_btnB = RectF(0, 0, 0, 0);

        if (g_dlgState == 1) {
            std::wstring body =
                L"The download starts now — when it’s ready the app restarts once and "
                L"comes back updated.";
            g.DrawString(body.c_str(), -1, s_fB, RectF(24, 116, W - 48, 40), &sf, &tm);
            g_btnA = RectF(24, 170, 190, 42);
            g_btnB = RectF(226, 170, 190, 42);
            DlgDrawButton(&g, g_btnA, L"Download & restart", true, g_dlgHover == 1, C, s_fBtn);
            DlgDrawButton(&g, g_btnB, L"Later", false, g_dlgHover == 2, C, s_fBtn);
        } else if (g_dlgState == 5) {
            std::wstring body = L"The app closes once, swaps the files, and comes right back.";
            g.DrawString(body.c_str(), -1, s_fB, RectF(24, 116, W - 48, 40), &sf, &tm);
            g_btnA = RectF(24, 170, 190, 42);
            g_btnB = RectF(226, 170, 190, 42);
            DlgDrawButton(&g, g_btnA, L"Restart now", true, g_dlgHover == 1, C, s_fBtn);
            DlgDrawButton(&g, g_btnB, L"Later", false, g_dlgHover == 2, C, s_fBtn);
        } else if (g_dlgState == 2) {
            // big percent (right) + animated bar
            wchar_t pb[16];
            swprintf(pb, 16, L"%d%%", g_dlgTarget < 0 ? 0 : g_dlgTarget);
            StringFormat rf;
            rf.SetAlignment(StringAlignmentFar);
            rf.SetLineAlignment(StringAlignmentCenter);
            SolidBrush ab(C.accent);
            g.DrawString(pb, -1, s_fBig, RectF(24, 106, W - 48, 44), &rf, &ab);

            RectF track(24, 162, W - 48, 10);
            DlgFillRound(&g, track, 5, C.track);
            if (g_dlgTarget >= 0) {
                REAL fw = track.Width * (g_dlgProgE < 0.0f ? 0.0f
                                          : (g_dlgProgE > 1.0f ? 1.0f : g_dlgProgE));
                if (fw > 8) {
                    RectF fill(track.X, track.Y, fw, track.Height);
                    GraphicsPath fp;
                    DlgRoundPath(fp, fill, 5);
                    LinearGradientBrush fb(PointF(track.X, 0), PointF(track.X + track.Width, 0),
                                          C.accent, C.accent2);
                    g.FillPath(&fb, &fp);
                }
            } else { // indeterminate: sliding gradient segment
                REAL seg = 120.0f;
                REAL t = (REAL)fmod((double)now, 900.0) / 900.0f;
                REAL sx = track.X - seg + t * (track.Width + seg);
                RectF fill(std::max(track.X, sx), track.Y,
                           std::min(seg, track.X + track.Width - std::max(track.X, sx)),
                           track.Height);
                if (fill.Width > 6) {
                    GraphicsPath fp;
                    DlgRoundPath(fp, fill, 5);
                    LinearGradientBrush fb(PointF(fill.X, 0), PointF(fill.X + fill.Width, 0),
                                          C.accent, C.accent2);
                    g.FillPath(&fb, &fp);
                }
            }
            g.DrawString(L"The app restarts automatically when it’s done.", -1, s_fSm,
                         RectF(24, 182, W - 48, 20), &sf, &tm);
        } else if (g_dlgState == 3) {
            g.DrawString(L"This dialog closes by itself in a moment.", -1, s_fSm,
                         RectF(24, 176, W - 48, 20), &sf, &tm);
        } else { // error
            std::wstring body = L"Check your internet connection, then try again.";
            g.DrawString(body.c_str(), -1, s_fB, RectF(24, 116, W - 48, 40), &sf, &tm);
            g_btnA = RectF(24, 170, 190, 42);
            g_btnB = RectF(226, 170, 190, 42);
            DlgDrawButton(&g, g_btnA, L"Try again", true, g_dlgHover == 1, C, s_fBtn);
            DlgDrawButton(&g, g_btnB, L"Close", false, g_dlgHover == 2, C, s_fBtn);
        }
    }
    BitBlt(hdc, 0, 0, W, H, mdc, 0, 0, SRCCOPY);
    SelectObject(mdc, old);
    DeleteObject(bmp);
    DeleteDC(mdc);
}

static void DlgOnTimer(HWND hw) {
    const ULONGLONG now = GetTickCount64();
    if (g_dlgAnim < 1.0f) {
        float k = (float)(now - g_dlgBorn) / 200.0f;
        if (k > 1.0f) k = 1.0f;
        g_dlgAnim = 1.0f - (1.0f - k) * (1.0f - k) * (1.0f - k);
        int dy = (int)((1.0f - g_dlgAnim) * 26.0f);
        SetWindowPos(hw, nullptr, g_dlgBaseX, g_dlgBaseY + dy, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (g_dlgState == 2 && g_dlgTarget >= 0) {
        float t = g_dlgTarget / 100.0f;
        g_dlgProgE += (t - g_dlgProgE) * 0.18f;
        if (t - g_dlgProgE < 0.004f) g_dlgProgE = t;
    }
    if (g_dlgState == 3 && now - g_dlgBorn > 2600) {
        DestroyWindow(hw);
        return;
    }
    // repaint only while something actually moves (entry slide, spinner,
    // progress bar) — static prompts must not burn CPU at 60 Hz
    if (g_dlgState == 2 || g_dlgAnim < 1.0f) InvalidateRect(hw, nullptr, FALSE);
}

static void DlgPrimary(HWND hw) {
    if (g_dlgState == 1) {
        g_dlgState = 2;
        g_dlgTarget = -1;
        g_dlgProgE = 0.0f;
        g_dlgBytes = 0;
        g_dlgHover = 0;
        UpdaterApplyNow();
        InvalidateRect(hw, nullptr, FALSE);
    } else if (g_dlgState == 5) {
        // restart now: spawn the swap helper, then leave through the normal
        // destroy path so the helper sees this process exit and replaces the exe
        if (UpdaterStartSwap()) {
            DestroyWindow(hw);
            if (g_hwnd) DestroyWindow(g_hwnd);
        } else {
            g_dlgState = 4; // helper couldn't start — offer Try again
            InvalidateRect(hw, nullptr, FALSE);
        }
    } else if (g_dlgState == 4) {
        DestroyWindow(hw);
        UpdaterCheckNow();
    }
}

static LRESULT CALLBACK UpdateDlgProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g_dlg = hw;
            // rounded corners: DWM on Win11, region elsewhere
            int pref = 2; // DWMWCP_ROUND
            if (FAILED(DwmSetWindowAttribute(hw, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &pref,
                                             sizeof(pref)))) {
                HRGN rgn = CreateRoundRectRgn(0, 0, DLG_W + 1, DLG_H + 1, 28, 28);
                SetWindowRgn(hw, rgn, TRUE);
            }
            SetTimer(hw, DLG_TIMER, 16, nullptr);
            return 0;
        }
        case WM_TIMER:
            if (wp == DLG_TIMER) DlgOnTimer(hw);
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hw, &ps);
            DlgPaint(hw, hdc);
            EndPaint(hw, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEMOVE: {
            int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
            int h = DlgIn(g_btnA, x, y) ? 1 : (DlgIn(g_btnB, x, y) ? 2 : 0);
            if (h != g_dlgHover) {
                g_dlgHover = h;
                InvalidateRect(hw, nullptr, FALSE);
            }
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hw, 0};
            TrackMouseEvent(&tme);
            return 0;
        }
        case WM_MOUSELEAVE:
            if (g_dlgHover) {
                g_dlgHover = 0;
                InvalidateRect(hw, nullptr, FALSE);
            }
            return 0;
        case WM_LBUTTONDOWN: {
            int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
            if (DlgIn(g_btnA, x, y)) DlgPrimary(hw);
            else if (DlgIn(g_btnB, x, y)) DestroyWindow(hw);
            else if (g_dlgState == 3) DestroyWindow(hw);
            return 0;
        }
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) DestroyWindow(hw);
            else if (wp == VK_RETURN && (g_dlgState == 1 || g_dlgState == 4)) DlgPrimary(hw);
            return 0;
        case WM_NCHITTEST: {
            LRESULT r = DefWindowProc(hw, msg, wp, lp);
            if (r == HTCLIENT) {
                POINT pt{(short)LOWORD(lp), (short)HIWORD(lp)};
                if (!DlgIn(g_btnA, pt.x, pt.y) && !DlgIn(g_btnB, pt.x, pt.y))
                    return HTCAPTION; // drag the dialog by its body
            }
            return r;
        }
        case WM_CLOSE:
            DestroyWindow(hw);
            return 0;
        case WM_DESTROY:
            KillTimer(hw, DLG_TIMER);
            g_dlg = nullptr;
            g_dlgState = 0;
            g_dlgHover = 0;
            return 0;
        default:
            return DefWindowProc(hw, msg, wp, lp);
    }
}

static void DlgForceForeground(HWND hw) {
    if (GetForegroundWindow() == hw) return;
    DWORD fg = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
    DWORD me = GetCurrentThreadId();
    if (fg && fg != me) AttachThreadInput(fg, me, TRUE);
    SetForegroundWindow(hw);
    SetFocus(hw);
    if (fg && fg != me) AttachThreadInput(fg, me, FALSE);
}

static void DlgShow(int state) {
    if (g_dlg) {
        // a running download keeps its progress view — except when it just
        // FAILED (state 4) or FINISHED with an offer to restart (state 5);
        // otherwise the user would stare at a dead spinner
        if (g_dlgState == 2 && state != 4 && state != 5) return;
        g_dlgState = state;
        g_dlgBorn = GetTickCount64();
        g_dlgAnim = 1.0f;
        g_dlgHover = 0;
        InvalidateRect(g_dlg, nullptr, FALSE);
        DlgForceForeground(g_dlg);
        return;
    }
    g_dlgState = state;
    g_dlgBorn = GetTickCount64();
    g_dlgAnim = 0.0f;
    g_dlgHover = 0;
    g_dlgProgE = 0.0f;
    g_dlgTarget = -1;
    g_dlgBytes = 0;

    int x, y;
    if (g_hwnd) {
        RECT rc;
        if (GetWindowRect(g_hwnd, &rc)) {
            x = (rc.left + rc.right - DLG_W) / 2;
            y = (rc.top + rc.bottom - DLG_H) / 2;
        } else {
            x = (GetSystemMetrics(SM_CXSCREEN) - DLG_W) / 2;
            y = (GetSystemMetrics(SM_CYSCREEN) - DLG_H) / 2;
        }
    } else {
        x = (GetSystemMetrics(SM_CXSCREEN) - DLG_W) / 2;
        y = (GetSystemMetrics(SM_CYSCREEN) - DLG_H) / 2;
    }
    g_dlgBaseX = x;
    g_dlgBaseY = y;

    static bool s_cls = false;
    if (!s_cls) {
        s_cls = true;
        WNDCLASSW wc{};
        wc.lpfnWndProc = UpdateDlgProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = L"KmcUpdateDialog";
        RegisterClassW(&wc);
    }
    HWND hw = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"KmcUpdateDialog", L"",
                              WS_POPUP, x, y + 26, DLG_W, DLG_H, g_hwnd,
                              nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hw) {
        g_dlg = nullptr;
        return;
    }
    ShowWindow(hw, SW_SHOW);
    UpdateWindow(hw);
    DlgForceForeground(hw);
}

void UpdateDialogShowPrompt() { DlgShow(1); }
void UpdateDialogShowUptodate() { DlgShow(3); }
void UpdateDialogShowError() { DlgShow(4); }
void UpdateDialogShowReady() { DlgShow(5); }

bool UpdateDialogIsDownloading() { return g_dlg != nullptr && g_dlgState == 2; }

void UpdateDialogProgress(int percent, long long bytes) {
    if (!g_dlg || g_dlgState != 2) return;
    if (percent >= 0 && percent <= 99) g_dlgTarget = percent;
    g_dlgBytes = bytes;
}

void UpdateDialogClose() {
    if (g_dlg) DestroyWindow(g_dlg);
}
