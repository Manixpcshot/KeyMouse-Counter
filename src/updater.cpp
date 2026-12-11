#include "app.h"
#include "updater_util.h"
#include <winhttp.h>
#include <cstdio>
#include <cstring>
#include <vector>

// ================= state shared between threads =================
// Written by a worker thread right before it posts a message to the main
// window; read by the main thread while handling that message. Only one
// check runs at a time (g_checkRunning), so there is no concurrent writer.
static std::string g_pendingTag; // e.g. "v1.4"
static std::string g_pendingUrl; // asset browser_download_url
static long long g_pendingSize = -1;
static volatile LONG g_checkRunning = 0;
static volatile LONG g_dlRunning = 0;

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

static void RunOneCheck(bool manual) {
    std::string tag, url;
    long long size = -1;
    bool ok = FetchLatestRelease(tag, url, size);

    if (!ok) {
        if (g_hwnd) PostMessageW(g_hwnd, WM_UPDATE_FAILED, manual ? 1 : 0, 0);
    } else if (!KmcIsNewer(tag, CurrentVersion())) {
        if (g_hwnd && manual) PostMessageW(g_hwnd, WM_UPDATE_UPTODATE, 0, 0);
    } else {
        g_pendingTag = tag;
        g_pendingUrl = url;
        g_pendingSize = size;
        if (g_hwnd) PostMessageW(g_hwnd, WM_UPDATE_NOTIFY, manual ? 1 : 0, 0);
    }
}

static DWORD WINAPI CheckThread(LPVOID param) {
    const bool manual = (param != nullptr);
    if (InterlockedCompareExchange(&g_checkRunning, 1, 0) != 0) return 0;

    if (!manual) Sleep(5000); // never slow down startup
    RunOneCheck(manual);
    InterlockedExchange(&g_checkRunning, 0);

    if (manual) return 0; // one-shot

    // auto mode: re-check periodically while the app runs; pausing via the
    // Settings toggle simply skips the checks (hourly sleep keeps it cheap)
    for (;;) {
        Sleep(60 * 60 * 1000);
        if (!g_settings.updateAuto) continue;
        if (InterlockedCompareExchange(&g_checkRunning, 1, 0) != 0) continue;
        RunOneCheck(false);
        InterlockedExchange(&g_checkRunning, 0);
    }
    return 0;
}

// ================= apply (download + restart) =================
static DWORD WINAPI DownloadThread(LPVOID) {
    if (InterlockedCompareExchange(&g_dlRunning, 1, 0) != 0) return 0;

    std::wstring host, path;
    bool split = SplitUrl(g_pendingUrl, host, path);
    bool ok = false;

    std::wstring exe = ExePath();
    size_t slash = exe.find_last_of(L'\\');
    std::wstring dir = (slash == std::wstring::npos) ? exe : exe.substr(0, slash + 1);
    std::wstring newFile = dir + L"KeyMouseCounter.exe.new";

    if (split) ok = HttpDownloadToFile(host.c_str(), path.c_str(), newFile, g_pendingSize);

    if (!ok) {
        DeleteFileW(newFile.c_str());
        if (g_hwnd) PostMessageW(g_hwnd, WM_UPDATE_FAILED, 1, 0);
        InterlockedExchange(&g_dlRunning, 0);
        return 0;
    }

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
    if (hs == INVALID_HANDLE_VALUE) {
        DeleteFileW(newFile.c_str());
        if (g_hwnd) PostMessageW(g_hwnd, WM_UPDATE_FAILED, 1, 0);
        InterlockedExchange(&g_dlRunning, 0);
        return 0;
    }
    DWORD wr = 0;
    WriteFile(hs, s.data(), (DWORD)s.size(), &wr, nullptr);
    CloseHandle(hs);

    // launch the helper (it waits for our PID, swaps the exe and restarts)
    wchar_t comspec[MAX_PATH] = L"cmd.exe";
    GetEnvironmentVariableW(L"COMSPEC", comspec, MAX_PATH);
    std::wstring cmdLine = L"/c call \"" + script + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(comspec, &cmdLine[0], nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi)) {
        DeleteFileW(script.c_str());
        DeleteFileW(newFile.c_str());
        if (g_hwnd) PostMessageW(g_hwnd, WM_UPDATE_FAILED, 1, 0);
        InterlockedExchange(&g_dlRunning, 0);
        return 0;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    InterlockedExchange(&g_dlRunning, 0);
    if (g_hwnd) PostMessageW(g_hwnd, WM_UPDATE_READY, 0, 0);
    return 0;
}

// ================= public API =================
const std::string& UpdaterPendingTag() { return g_pendingTag; }

void UpdaterStart() {
    if (!g_settings.updateAuto) return;
    CreateThread(nullptr, 0, CheckThread, nullptr, 0, nullptr); // auto loop
}

void UpdaterCheckNow() {
    CreateThread(nullptr, 0, CheckThread, (LPVOID)1, 0, nullptr); // manual one-shot
}

void UpdaterApplyNow() {
    if (g_pendingUrl.empty()) return;
    CreateThread(nullptr, 0, DownloadThread, nullptr, 0, nullptr);
}
