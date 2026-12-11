#include "app.h"
#include <deque>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>

// ================= persistent state =================
std::map<std::string, DayStat> g_histDays;
long long g_histHourKeys[24] = {0};
long long g_histHourClicks[24] = {0};
std::string g_histToday;
std::map<std::string, AppStat> g_appSession;
std::map<std::string, AppStat> g_appTotals;
Records g_records;
TestState g_clickTest;
TestState g_typeTest;
RECT g_clickTestArea{0, 0, 0, 0};
bool g_clickTestAreaValid = false;

// rolling event windows (ms timestamps) for live rates and records
static std::deque<long long> g_clickTimes; // left clicks  (10s horizon)
static std::deque<long long> g_keyTimes;   // counted keys (10s horizon)
static std::deque<long long> g_actTimes;   // keys + clicks (60s horizon)

static const float TEST_SECONDS = 5.0f;

// ================= time helpers =================
static long long NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

static void LocalDate(int& y, int& m, int& d, int& hour) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    y = st.wYear; m = st.wMonth; d = st.wDay; hour = st.wHour;
}

static std::string DateStr(int y, int m, int d) {
    char buf[16];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d", y, m, d);
    return buf;
}

static std::string TodayStr() {
    int y, m, d, h;
    LocalDate(y, m, d, h);
    return DateStr(y, m, d);
}

static int TodayHour() {
    int y, m, d, h;
    LocalDate(y, m, d, h);
    return h;
}

// ================= rollover & retention =================
static void PruneDays() {
    while (g_histDays.size() > 90) {
        g_histDays.erase(g_histDays.begin()); // map is date-ordered => oldest first
    }
}

// Fold today's hour buckets into the archived day, then start fresh buckets.
static void ArchiveToday() {
    std::string target = g_histToday;
    if (target.empty()) {
        g_histToday = TodayStr();
        return;
    }
    long long k = 0, c = 0;
    for (int i = 0; i < 24; i++) { k += g_histHourKeys[i]; c += g_histHourClicks[i]; }
    if (k > 0 || c > 0) {
        DayStat& ds = g_histDays[target];
        ds.keys += k;
        ds.clicks += c;
    }
    for (int i = 0; i < 24; i++) { g_histHourKeys[i] = 0; g_histHourClicks[i] = 0; }
    g_histToday = TodayStr();
    PruneDays();
    g_dirty = true;
}

static void CheckRollover() {
    std::string t = TodayStr();
    if (t != g_histToday) ArchiveToday();
}

// ================= per-app attribution =================
static std::string ForegroundApp() {
    HWND hw = GetForegroundWindow();
    if (!hw) return std::string();
    DWORD pid = 0;
    GetWindowThreadProcessId(hw, &pid);
    if (!pid) return std::string();

    static std::map<DWORD, std::string> cache;
    auto it = cache.find(pid);
    if (it != cache.end()) return it->second;

    std::string name;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (h) {
        wchar_t buf[MAX_PATH];
        DWORD sz = MAX_PATH;
        if (QueryFullProcessImageNameW(h, 0, buf, &sz)) {
            std::wstring w(buf);
            size_t p = w.find_last_of(L'\\');
            if (p != std::wstring::npos) w = w.substr(p + 1);
            int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
            if (n > 0) {
                name.resize((size_t)n);
                WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &name[0], n, nullptr, nullptr);
            }
        }
        CloseHandle(h);
    }
    if (name.empty()) {
        char b[32];
        snprintf(b, sizeof(b), "pid %u", (unsigned)pid);
        name = b;
    }
    if (cache.size() > 256) cache.clear(); // bound the pid->name cache
    cache[pid] = name;
    return name;
}

static void BumpApp(bool isKey) {
    std::string app = ForegroundApp();
    if (app.empty()) return;
    if (isKey) {
        g_appSession[app].keys++;
        g_appTotals[app].keys++;
    } else {
        g_appSession[app].clicks++;
        g_appTotals[app].clicks++;
    }
    // keep the persisted map bounded (display keeps the busiest entries)
    if (g_appTotals.size() > 120) {
        while (g_appTotals.size() > 80) {
            auto worst = g_appTotals.begin();
            for (auto it = g_appTotals.begin(); it != g_appTotals.end(); ++it) {
                long long w = worst->second.keys + worst->second.clicks;
                long long v = it->second.keys + it->second.clicks;
                if (v < w) worst = it;
            }
            g_appTotals.erase(worst);
        }
    }
}

// ================= rolling records =================
static void PruneWindows(long long now) {
    while (!g_clickTimes.empty() && now - g_clickTimes.front() > 10000) g_clickTimes.pop_front();
    while (!g_keyTimes.empty() && now - g_keyTimes.front() > 10000) g_keyTimes.pop_front();
    while (!g_actTimes.empty() && now - g_actTimes.front() > 60000) g_actTimes.pop_front();
}

static void UpdateRecords(long long now) {
    long long c1 = 0, c10 = 0, c60 = 0;
    for (long long ts : g_clickTimes) if (now - ts <= 1000) c1++;
    for (long long ts : g_clickTimes) if (now - ts <= 10000) c10++;
    for (long long ts : g_actTimes) if (now - ts <= 60000) c60++;
    if (c1 > g_records.bestCps) { g_records.bestCps = c1; g_dirty = true; }
    if (c10 > g_records.bestClicks10s) { g_records.bestClicks10s = c10; g_dirty = true; }
    if (c60 > g_records.bestApm) { g_records.bestApm = c60; g_dirty = true; }
}

// ================= public API =================
void TrackerInit() {
    if (g_histToday.empty()) g_histToday = TodayStr();
    else CheckRollover();
    PruneDays();
}

void TrackerOnKey(int vk) {
    CheckRollover();
    g_histHourKeys[TodayHour()]++;
    BumpApp(true);

    long long t = NowMs();
    g_keyTimes.push_back(t);
    g_actTimes.push_back(t);
    PruneWindows(t);
    UpdateRecords(t);

    if (g_typeTest.state == 1) {
        // count only real keystrokes sent to our own window (no pure modifiers)
        if (g_hwnd && GetForegroundWindow() == g_hwnd &&
            vk != VK_SHIFT && vk != VK_CONTROL && vk != VK_MENU && vk != VK_LWIN) {
            g_typeTest.count++;
        }
    }
}

void TrackerOnClick(int id, POINT pt) {
    CheckRollover();
    g_histHourClicks[TodayHour()]++;
    BumpApp(false);

    long long t = NowMs();
    if (id == 1) g_clickTimes.push_back(t); // CPS uses left button
    g_actTimes.push_back(t);
    PruneWindows(t);
    UpdateRecords(t);

    if (g_clickTest.state == 1 && g_clickTestAreaValid && id == 1 && g_hwnd) {
        RECT sr = g_clickTestArea;
        MapWindowPoints(g_hwnd, nullptr, (LPPOINT)&sr, 2); // client -> screen
        if (pt.x >= sr.left && pt.x < sr.right &&
            pt.y >= sr.top && pt.y < sr.bottom) {
            g_clickTest.count++;
        }
    }
}

void TrackerTick() {
    CheckRollover();
    PruneWindows(NowMs());
}

void TrackerReset() {
    g_histDays.clear();
    for (int i = 0; i < 24; i++) { g_histHourKeys[i] = 0; g_histHourClicks[i] = 0; }
    g_histToday = TodayStr();
    g_appSession.clear();
    g_appTotals.clear();
    g_records = Records{};
    g_clickTimes.clear();
    g_keyTimes.clear();
    g_actTimes.clear();
    g_dirty = true;
}

// ================= 5s tests =================
static TestState& TestFor(bool click) { return click ? g_clickTest : g_typeTest; }

void TrackerStartTest(bool click) {
    TestState& t = TestFor(click);
    t.state = 1;
    t.count = 0;
    t.time = 0.0f;
    t.result = 0;
}

void TrackerCancelTest(bool click) {
    TestState& t = TestFor(click);
    t.state = 0;
    t.count = 0;
    t.time = 0.0f;
}

void TrackerTestTick(float dt) {
    for (int i = 0; i < 2; i++) {
        TestState& t = i ? g_typeTest : g_clickTest;
        if (t.state != 1) continue;
        t.time += dt;
        if (t.time >= TEST_SECONDS) {
            t.state = 2;
            t.result = t.count;
            t.runs++;
            t.total += t.result;
            long long& best = i ? g_records.typeTest : g_records.clickTest;
            if (t.result > best) best = t.result;
            g_dirty = true;
        }
    }
}

// ================= live rates for HUD =================
double TrackerLiveCps() {
    long long now = NowMs();
    PruneWindows(now);
    int c = 0;
    for (long long ts : g_clickTimes) if (now - ts <= 10000) c++;
    return c / 10.0;
}

double TrackerLiveKps() {
    long long now = NowMs();
    PruneWindows(now);
    int c = 0;
    for (long long ts : g_keyTimes) if (now - ts <= 10000) c++;
    return c / 10.0;
}
