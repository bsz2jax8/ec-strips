#pragma once

// The strip bays drawn inside EuroScope: Departures, Arrivals, OTHERS (overflights) and the strip bar
// (UTC clock, ATIS / wind / QNH / TL, two WTC timers), each a small window that floats above
// EuroScope. They work like one more tablet: they get the same messages a tablet gets and send the
// same requests, so every command goes through the plugin's normal code.
//
// Everything here runs on EuroScope's main thread (its message loop drives these windows), except
// the ATIS fetch, which has its own thread and only hands letters back under a lock.

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

struct Win; // one floating window (defined in StripWindows.cpp)

// HTTPS GET with WinHTTP; "" on failure.
std::string HttpGet(const wchar_t* host, const wchar_t* path, size_t maxBytes = 8u << 20);

class StripWindows {
public:
    struct Host {
        std::function<void(const nlohmann::json&)> send;  // a request, as a tablet would send it
        std::function<std::string(const char*)> load;     // plugin settings
        std::function<void(const char*, const std::string&)> save;
        std::function<void(const std::string&)> say;      // EuroScope message box
        std::function<void(const std::string&)> openFlightPlan; // EuroScope's own flight plan dialog
        std::function<void()> hello;                      // asks the plugin for the full picture
    };

    explicit StripWindows(Host host);
    ~StripWindows();

    void Show();
    void Hide();
    bool Shown() const { return shown_; }

    // Every message the plugin sends to tablets.
    void OnMessage(const nlohmann::json& msg);
    // Once a second from the plugin's OnTimer.
    void Tick();

    // Window procedures (public so the static trampolines can reach them).
    LRESULT BayProc(Win& w, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT PopupProc(HWND h, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT EditProc(HWND h, UINT msg, WPARAM wp, LPARAM lp);

    struct Hit {
        RECT rc;
        std::string cs;
        std::string field; // grip, et, cs, info, ssr, cfl, fp, rwy, note, sts, strip
    };

private:
    // ---- data, as a tablet keeps it
    std::map<std::string, nlohmann::json> strips_;          // callsign -> strip
    std::map<std::string, std::vector<std::string>> order_; // bay id -> callsigns
    std::map<std::string, std::string> metars_;
    int arrivalRange_ = 60;                                 // nm, from the plugin
    nlohmann::json occupied_ = nlohmann::json::object();     // ICAO -> stands given to a flight or with an aircraft on them
    nlohmann::json airports_ = nlohmann::json::object();     // ICAO -> {depRwy, arrRwy, sids, stars}
    std::vector<std::string> airportList_;
    std::string controller_;
    int transitionAltitude_ = 0;
    nlohmann::json lastControllers_, lastInfo_;             // replies to the last request
    std::map<std::string, std::string> et_;                 // callsign -> ET, kept here only
    std::map<std::string, std::string> faf_;                // callsign -> time typed at FAF (arrivals), kept here only
    std::set<std::string> indent_;                          // arrivals bay: indent marker, kept here only
    std::string selected_;
    // Strip set: "twr" (Tower) or "app" (Approach). Picked from my position when I log in
    // (_APP, _DEP = Approach), switched with TOWER / APPROACH in the strip bar.
    std::string set_ = "twr";
    bool setPicked_ = false;

    std::vector<nlohmann::json> BayStrips(const std::string& bayId);
    static std::string BayOf(const nlohmann::json& s);
    nlohmann::json* Find(const std::string& cs);

    // ---- windows
    Host host_;
    bool shown_ = false;
    HWND esMain_ = nullptr;
    std::vector<std::unique_ptr<Win>> wins_;
    Win* WinById(const std::string& id);
    void CreateWins();
    void LoadGeometry(Win& w, RECT def);
    void SaveGeometry(Win& w);
    void Invalidate();
    void Paint(Win& w, HDC dc, RECT rc);
    void PaintBay(Win& w, HDC dc, RECT rc);
    void PaintBar(Win& w, HDC dc, RECT rc);
    int PaintStrip(Win& w, HDC dc, const nlohmann::json& s, int y, int width);
    int BarHeight(Win& w, int width);
    int ContentHeight(Win& w);
    void ClampScroll(Win& w);
    void Fold(Win& w);
    void OnClick(Win& w, const Hit& hit, POINT screenPt);
    void OnRightClick(Win& w, const Hit& hit, POINT screenPt);
    void SortByTime(const std::string& bayId);
    std::set<std::string> autoSort_;   // bays re-sorted by time on every update (right-click on TIME)
    bool autoSortLoaded_ = false;
    void AutoSort();
    void Edit(const std::string& cs, const nlohmann::json& set);

    // ---- popups (one at a time)
    struct PopItem {
        int id = 0;           // 0 = text row
        std::wstring label;
        std::wstring sub;
        bool cur = false;
        bool wide = false;    // takes a whole row
        bool big = false;     // large label (quick picks)
        bool fixed = false;   // set by the layout: above the scrolling list, never scrolls
        COLORREF bg = CLR_INVALID;
        RECT rc{};
    };
    struct PopSpec {
        std::wstring title;
        int cols = 3;
        int width = 250;
        std::vector<PopItem> items;
        bool edit = false;
        std::wstring editText;
        int editMax = 30;
        int scrollFrom = -1;  // items from this index on form a scrolling list...
        int scrollH = 0;      // ...this many pixels tall
        int scrollTo = -1;    // item to show in the middle of that list when it opens
        COLORREF accent = RGB(0xf2, 0xa2, 0x5c);
        std::function<void(int id, const std::string& text)> onPick;
    };
    PopSpec pop_;
    HWND popup_ = nullptr, popEdit_ = nullptr;
    WNDPROC editOrig_ = nullptr;
    int popHover_ = -1;
    int popScroll_ = 0, popContentH_ = 0, popHeadH_ = 0; // long lists scroll under the title
    RECT PopRc(const PopItem& it) const { RECT r = it.rc; if (!it.fixed) OffsetRect(&r, 0, -popScroll_); return r; }
    void ScrollPopup(int dy);
    void OpenPopup(PopSpec spec, RECT anchor);
    void ClosePopup(bool giveBackFocus = true);
    void Pick(int id);
    void LayoutPopup(HDC dc, int& height);

    void PopupCfl(const std::string& cs, RECT a);
    // Approach set
    void PopupPoints(const std::string& cs, bool exit, RECT a); // entry point (arrivals) / exit point (departures)
    void PopupXfl(const std::string& cs, RECT a, bool entry = false); // entry: arrivals' entry level
    int MinWidth(const Win& w) const; // narrowest a window may get in the current strip set
    void FitToSet();                  // widens bays that are too narrow for the current strip set
    bool Tracked(const std::string& cs, const wchar_t* what); // false (and says so) when nobody tracks it
    void Coord(const std::string& cs, const char* what, const std::string& point, int alt);
    void PopupRunway(const std::string& cs, std::string rwy, RECT a);
    void PopupNote(const std::string& cs, RECT a);
    void PopupSts(const std::string& cs, RECT a);
    void PopupStand(const std::string& cs, RECT a);
    void FillStands();
    void PopupRange(RECT a);
    void PopupEt(const std::string& cs, int page, int pick, RECT a, bool faf = false);
    void PopupSsr(const std::string& cs, RECT a);
    void PopupSsrManual(const std::string& cs, RECT a);
    void PopupControl(const std::string& cs, RECT a);
    void PopupInfo(const std::string& cs, RECT a);
    void PopupHistory(RECT a);
    void PopupWeather(RECT a);
    void PopupWtc(int i, RECT a);

    // ---- strip bar
    struct Timer {
        ULONGLONG end = 0;
        bool go = false;
    };
    Timer wtc_[2];
    std::string Station() const;

    // ---- ATIS letters from the VATSIM network data (EuroScope's plugin API does not give them)
    struct Atis {
        std::string dep, arr, text;
    };
    std::mutex atisMu_;
    std::map<std::string, Atis> atis_;  // ICAO -> letters
    std::map<std::string, std::string> vatsimMetar_; // ICAO -> METAR from VATSIM, when EuroScope has none
    std::string Metar(const std::string& station);
    std::string atisStation_;           // what the thread should look up
    std::thread atisThread_;
    std::condition_variable atisCv_;
    std::atomic<bool> stop_{false};
    void AtisLoop();

    // ---- GDI
    HFONT fNormal_, fBold_, fCallsign_, fRwy_, fSmall_, fTitle_, fClock_, fBig_, fTiny_;
};
