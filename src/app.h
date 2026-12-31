#pragma once
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#ifndef WINVER
#define WINVER 0x0600
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <string>
#include <map>
#include <set>
#include <vector>
#include <chrono>
#include <cstdint>

// current app version (keep in sync with the GitHub release tag)
#define KMC_VERSION L"1.14"

// updater messages handled by the main window (WM_APP+2 .. WM_APP+7)
#define WM_UPDATE_NOTIFY   (WM_APP + 2) // wparam=1 when the check was manual
#define WM_UPDATE_UPTODATE (WM_APP + 3) // wparam=1 when manual; auto checks stay silent
#define WM_UPDATE_FAILED   (WM_APP + 4) // wparam=1 => show error to the user
#define WM_UPDATE_READY    (WM_APP + 5) // wparam=consent(1=restart now) lparam=manual check
#define WM_UPDATE_PROGRESS (WM_APP + 6) // wparam=percent 0..99, lparam=bytes downloaded
#define WM_UPDATE_STATUS   (WM_APP + 7) // wparam=UpdStatus, lparam=pct (-1 unknown)

// background updater status (feeds the Settings status line)
enum UpdStatus {
    UDS_IDLE = 0, UDS_CHECKING, UDS_UPTODATE, UDS_AVAILABLE,
    UDS_DOWNLOADING, UDS_READY, UDS_ERROR,
};
void UpdaterOnStatus(int state, int pct);   // main thread: from WM_UPDATE_STATUS
const wchar_t* UpdaterStatusLine();        // main thread: composed status text
int UpdaterStatusState();                  // main thread: current UpdStatus
bool UpdaterStartSwap();                   // spawn swap helper (exe replacement)

// custom GDI+ update dialog (prompt / progress / up-to-date / error / ready)
void UpdateDialogShowPrompt();
void UpdateDialogShowUptodate();
void UpdateDialogShowError();
void UpdateDialogShowReady();              // download finished — restart to install
void UpdateDialogProgress(int percent, long long bytes);
void UpdateDialogClose();
bool UpdateDialogIsDownloading();          // progress state visible (waiting for restart)

// ---------------- settings & stats ----------------
struct Settings {
    int theme = 0; // 0=Dark 1=Light 2=Ocean 3=Violet 4=Forest 5=Rose 6=Sunset
    bool autostart = false;
    bool startMinimized = false;
    bool closeToTray = true;

    // auto update (GitHub Releases)
    bool updateAuto = true;
    std::string updateDismissed; // version tag the user postponed ("v1.4", ...)

    // Game HUD (always-on-top live counter for gaming)
    bool hudEnabled = false;
    int hudX = -1; // -1 => auto top-left
    int hudY = 16;

    // 2D floating keyboard overlay settings
    bool overlayEnabled = true;
    int overlayX = -1; // -1 => auto top-center
    int overlayY = 18;
    float overlayScale = 0.95f;
    float overlayKeyOpacity = 0.92f;
    int overlayBgMode = 0; // 0=None (transparent), 1=Glass, 2=Solid
    float overlayBgOpacity = 0.48f;
    bool overlayClickThrough = false;
    bool overlayMouse = true; // show the mouse panel inside the overlay
    long long dailyGoal = 10000; // keys per day; 0 = goal off
    uint32_t overlayActiveColor = 0xFF6366F1; // pressed key color
    uint32_t overlayKeyColor    = 0xFF181D29; // keycap base color
    uint32_t overlayTextColor   = 0xFFF1F5F9; // key label color
    uint32_t overlayBgColor     = 0xFF0D111A; // backdrop color
    std::set<int> overlayKeys;
};

struct Stats {
    long long keys = 0;
    long long clicks = 0;
    long long wheel = 0;
    long long distance = 0; // pixels
    std::map<int, long long> perKey;   // virtual-key code -> count
    std::map<int, long long> perMouse; // 1=Left 2=Right 3=Middle 4=X1(Back) 5=X2(Forward)
    void clear() { keys = clicks = wheel = distance = 0; perKey.clear(); perMouse.clear(); }
};

// daily history buckets (one entry per calendar day, archived on midnight rollover)
struct DayStat {
    long long keys = 0;
    long long clicks = 0;
};

// per-application counters (foreground app at the time of the event)
struct AppStat {
    long long keys = 0;
    long long clicks = 0;
};

// persistent personal records
struct Records {
    long long bestCps = 0;       // peak left clicks inside any 1s window
    long long bestClicks10s = 0; // peak left clicks inside any 10s window
    long long bestApm = 0;       // peak keys+clicks inside any 60s window
    long long clickTest = 0;     // best 5s click test (click count)
    long long typeTest = 0;      // best 5s typing test (key count)
};

// CPS / typing test state (owned by tracker.cpp, driven by the UI)
struct TestState {
    int state = 0;  // 0=idle, 1=running, 2=done
    int count = 0;  // events counted while running
    float time = 0; // elapsed seconds
    int result = 0; // final count of last completed run
    int runs = 0;
    int total = 0;  // sum of results (for average)
};

enum ActivityKind {
    ACT_KEY = 0,
    ACT_CLICK = 1,
    ACT_WHEEL = 2,
    ACT_MOVE = 3
};

struct KeyDef {
    int vk;
    const wchar_t* label;
    int row;
    float width;
    float gapBefore;
};

extern Settings g_settings;
extern Stats g_session; // since the app started
extern Stats g_totals;  // persisted all-time totals
extern bool g_dirty;    // needs saving
extern std::chrono::steady_clock::time_point g_startTime;
extern HINSTANCE g_hInst;
extern HWND g_hwnd;
extern HWND g_overlayHwnd;

// ---------------- tracker (history, per-app stats, records, tests) ----------------
extern std::map<std::string, DayStat> g_histDays;   // archived days ("YYYY-MM-DD")
extern long long g_histHourKeys[24];                // today's per-hour key counts
extern long long g_histHourClicks[24];              // today's per-hour click counts
extern std::string g_histToday;                     // "YYYY-MM-DD" owning the hour buckets
extern std::map<std::string, AppStat> g_appSession; // foreground app -> session counts
extern std::map<std::string, AppStat> g_appTotals;  // foreground app -> all-time counts
extern Records g_records;
extern TestState g_clickTest;
extern TestState g_typeTest;
extern RECT g_clickTestArea;      // client coords of the click-test card
extern bool g_clickTestAreaValid; // true while the Lab tab is visible

void TrackerInit();                       // fix date rollover after LoadAll
void TrackerOnKey(int vk);                // called from the keyboard hook
void TrackerOnClick(int id, POINT pt);    // called from the mouse hook
void TrackerTick();                       // periodic rollover + window pruning
void TrackerReset();                      // clear history, apps and records
void TrackerStartTest(bool click);        // start a 5s run
void TrackerCancelTest(bool click);       // cancel a running test
void TrackerTestTick(float dt);           // advance running tests (UI tick)
double TrackerLiveCps();                  // left clicks/s over the last 10s
double TrackerLiveKps();                  // keys/s over the last 10s

// ---------------- game HUD (always-on-top live counter) ----------------
void HudInit();
void HudDestroy();
void HudSyncSettings();
void HudTick(float dt);
void HudRender();

// ---------------- updater (auto update from GitHub Releases) ----------------
void UpdaterStart();     // background auto-check loop (called once at launch)
void UpdaterCheckNow();  // manual check from the tray menu
void UpdaterApplyNow();  // start downloading the pending update (user said yes)
const std::string& UpdaterPendingTag(); // version tag of the offered update

// ---------------- storage ----------------
void LoadAll();
void SaveAll();
std::wstring DataDir();
std::wstring ExePath();
void ApplyAutostart(); // write/remove the Run registry key
bool ReadAutostart();

// ---------------- helpers ----------------
std::wstring KeyName(int vk);
std::wstring FormatNum(long long v);
void ExportCsv(); // save daily/hourly/apps/records as a CSV file
std::wstring FormatDistance(long long px);
std::wstring FormatDuration(std::chrono::steady_clock::duration d);
int NormVk(int vk); // merge L/R Shift, Ctrl, Alt, Win into generic codes

// ---------------- overlay ----------------
const std::vector<KeyDef>& OverlayKeyLayout();
void ApplyOverlayPreset(int preset); // 0=60%, 1=75%+Arrows, 2=WASD Gaming, 3=All, 4=Clear
void OverlayInit();
void OverlayDestroy();
void OverlaySyncSettings();
void OverlayResetPosition();
void OverlayWheelPulse(); // scroll happened: flash the overlay wheel
void OverlayKeyEvent(int vk, bool down);
void OverlayTick(float dt);
void OverlayRender();
bool OverlayIsKeyDown(int vk);
float OverlayGetKeyAnim(int vk);

// ---------------- UI ----------------
void UiInit();
const wchar_t* UiFontFamilyName(); // active UI family: embedded Vazirmatn (or Segoe UI fallback)
void UiOnShow();
bool UiTick(float dt); // returns true when the visuals changed (repaint needed)
void UiNotifyActivity(int kind, int code);
void UiPaint(HDC hdc, const RECT& rc);
void UiMouseMove(POINT pt, bool inWindow);
void UiMouseDown(POINT pt);
void UiMouseUp(POINT pt);
void UiMouseWheel(int delta, POINT pt);
void UiMouseLeave();
bool UiIsHoveringInteractive();
