#include "StripWindows.h"

#include <winhttp.h>

#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <regex>
#include <sstream>
#include <tuple>

using nlohmann::json;

// One floating window: a bay ("dep", "arr", "oth") or the strip bar ("bar").
struct Win {
    StripWindows* owner = nullptr;
    std::string id;
    std::wstring title;
    HWND hwnd = nullptr;
    bool folded = false;
    int restoreH = 0;
    int scroll = 0;
    std::vector<StripWindows::Hit> hits;
    RECT sortBtn{}, foldBtn{}, rangeBtn{}, standBtn{};
    // mouse
    bool pressing = false, dragging = false;
    StripWindows::Hit press;
    POINT pressPt{};
    std::vector<std::string> dragOrder;
    std::string dragCs;
};

namespace {

// ---- sizes (pixels)
constexpr int kTitleH = 22;
constexpr int kStripH = 58;
constexpr int kGap = 4;   // room for the selection frame, which is drawn around the strip, not over its text
constexpr int kPad = 4;
constexpr int kEdge = 6;
constexpr int kIndent = 18;
constexpr int kGrip = 24, kTime = 70, kTimeArr = 52, kProc = 76, kNote = 64;
constexpr int kAppArrTime = 96, kAppCol5 = 52; // Approach set: arrivals' time box, ADES / exit point column
constexpr int kBayMinW = 400, kBarMinW = 300;
int gStsMin = 0; // width of "TAKE OFF" in the normal font plus a margin, measured on first paint

constexpr int kOk = 1, kClear = 2, kLand = 3;

// ---- colours (same as the tablet's V2 design)
constexpr COLORREF cBay = RGB(0x5f, 0x67, 0x73), /* dark slate: less glare next to the radar */ cHead = RGB(0xc9, 0xd1, 0xdc), cInk = RGB(0x10, 0x15, 0x21);
constexpr COLORREF cPink = RGB(0xf2, 0xb3, 0xc9), cWhite = RGB(0xd5, 0xd9, 0xdf), cGreen = RGB(0x74, 0xc4, 0x80);
constexpr COLORREF cBlue = RGB(0x5f, 0xb6, 0xe8), cLine = RGB(0x55, 0x55, 0x55), cYellow = RGB(0xf4, 0xd6, 0x4a);
constexpr COLORREF cMuted = RGB(0x5b, 0x64, 0x78), cFrame = RGB(0x3b, 0x43, 0x52), cEdgeLine = RGB(0x5d, 0x6a, 0x80);
constexpr COLORREF cBarBg = RGB(0x10, 0x14, 0x2b), cBarTitle = RGB(0x2c, 0x35, 0x60), cUi = RGB(0xe7, 0xeb, 0xf2);
constexpr COLORREF cUiMuted = RGB(0xaa, 0xb3, 0xc8), cOrange = RGB(0xf2, 0xa2, 0x5c), cCyan = RGB(0x5f, 0xc3, 0xe4);
constexpr COLORREF cBtn = RGB(0xc3, 0xcc, 0xd9), cBtnLine = RGB(0x6e, 0x7c, 0x92), cTimerBg = RGB(0x1b, 0x21, 0x42);
constexpr COLORREF cGrey = RGB(0x97, 0x9e, 0xa8); // released strips
constexpr COLORREF cFits = RGB(0xff, 0xe3, 0x8f); // procedures that fit the route, in the SID / STAR popup
constexpr COLORREF cTimerLine = RGB(0x3a, 0x44, 0x75), cGo = RGB(0x3f, 0xae, 0x5a), cGoDark = RGB(0x2a, 0x7d, 0x3f);
// Coordination: my request waiting (pink, stronger than a pink strip); accepted is yellow, refused red-orange.
constexpr COLORREF cCoReq = RGB(0xe0, 0x70, 0xb0), cCoRef = RGB(0xf0, 0x52, 0x2a);
COLORREF CoColor(const std::string& st) {
    return st == "req" ? cCoReq : st == "acc" ? cYellow : st == "ref" ? cCoRef : CLR_INVALID;
}

const wchar_t* kWinClass = L"ECStripsBay";
const wchar_t* kPopClass = L"ECStripsPopup";

const std::vector<std::pair<std::string, std::string>> kGroundStates = {
    {"", "NONE"}, {"STBY", "STBY"}, {"ST-UP", "START UP"},
    {"PUSH", "PUSH"}, {"TAXI", "TAXI"}, {"LINEUP", "LINE UP"}, {"DEPA", "TAKE OFF"}};

// Every level, like EuroScope's list: 500 ft steps up to 9500 ft, then 1000 ft steps to FL450.
std::vector<int> CflChoices() {
    std::vector<int> v = {0};
    for (int ft = 500; ft < 10000; ft += 500) v.push_back(ft);
    for (int ft = 10000; ft <= 45000; ft += 1000) v.push_back(ft);
    return v;
}
const int kInitialClimb[] = {5000, 12000, 13000}; // quick picks for departures and arrivals

HINSTANCE Instance() {
    HMODULE h = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&Instance), &h);
    return h;
}

// EuroScope strings are in the Windows ANSI code page.
// Text from the plugin's JSON is UTF-8 (OurAirports names: "Gdańsk"); anything that is not
// valid UTF-8 is taken as ANSI.
std::wstring Ws(const std::string& s) {
    if (s.empty()) return {};
    UINT cp = CP_UTF8;
    int n = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) { cp = CP_ACP; n = MultiByteToWideChar(cp, 0, s.data(), (int)s.size(), nullptr, 0); }
    std::wstring w(n, L'\0');
    MultiByteToWideChar(cp, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}
std::string A(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_ACP, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_ACP, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}
std::string Up(std::string s) {
    for (auto& c : s) c = (char)toupper((unsigned char)c);
    return s;
}
std::string TrimS(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}
std::string Str(const json& s, const char* key) {
    auto it = s.find(key);
    return it != s.end() && it->is_string() ? it->get<std::string>() : std::string();
}
int Int(const json& s, const char* key) {
    auto it = s.find(key);
    return it != s.end() && it->is_number() ? it->get<int>() : 0;
}
bool Bool(const json& s, const char* key) {
    auto it = s.find(key);
    return it != s.end() && it->is_boolean() && it->get<bool>();
}

// Sector files name a procedure with its approach as "<STAR>x<approach>", e.g. XOMBA2MxILS-Z:
// the procedure is everything before the lower-case "x" (procedure names are upper case).
// Only the procedure's name, never the runway or approach that sector files add to it:
// "XOMBA2MxILS-Z" -> "XOMBA2M", "NIT2M/31" -> "NIT2M", "VOZ2B 31" -> "VOZ2B". A name of letters,
// a digit and a letter is taken as it is; otherwise the text up to the first 'x', '/', space,
// '-', '_' or '.' ("RNAV", "VECTOR", "EKLIP" stay whole).
std::string ProcName(const std::string& s) {
    size_t i = 0;
    while (i < s.size() && isalpha((unsigned char)s[i])) ++i;
    size_t letters = i;
    while (i < s.size() && isdigit((unsigned char)s[i])) ++i;
    if (letters >= 2 && i > letters && i - letters <= 2 && i < s.size() && isalpha((unsigned char)s[i]))
        return s.substr(0, i + 1);
    size_t cut = s.find_first_of("x/ -_.", 1);
    return cut == std::string::npos ? s : s.substr(0, cut);
}
std::string ProcApproach(const std::string& s) {
    std::string rest = s.substr(ProcName(s).size());
    size_t k = rest.find_first_not_of("x/ -_.");
    if (k == std::string::npos) return std::string();
    rest = rest.substr(k);
    // Sector files write "ILS·Z" with a middle dot, which arrives here replaced: show it as a dash.
    for (size_t r; (r = rest.find("\xEF\xBF\xBD")) != std::string::npos;) rest.replace(r, 3, "-");
    return rest;
}

// The route's first point (departures) or last point (arrivals), without the ADEP/ADES/runway,
// SID/STAR, DCT and speed/level groups: the point the SID ends at or the STAR starts from.
std::string RouteFix(const json& s, bool arr, const std::vector<std::string>& procs) {
    std::vector<std::string> t;
    {
        std::string route = Str(s, "route"), w;
        for (char c : route + " ") {
            if (c == ' ' || c == '\t') { if (!w.empty()) t.push_back(Up(w.substr(0, w.find('/')))); w.clear(); }
            else w += c;
        }
    }
    if (arr) std::reverse(t.begin(), t.end());
    std::string apt = Up(Str(s, arr ? "ades" : "adep")), proc = Up(Str(s, arr ? "star" : "sid"));
    for (auto& x : t) {
        if (x.empty() || x == apt || x == proc || x == "DCT" || x == "SID" || x == "STAR") continue;
        bool isProc = false;
        for (auto& p : procs) if (Up(p) == x) isProc = true;
        if (isProc) continue;
        // speed / level group like N0450F350
        if (x.size() >= 5 && (x[0] == 'N' || x[0] == 'K' || x[0] == 'M') && isdigit((unsigned char)x[1]) &&
            isdigit((unsigned char)x[2]) && isdigit((unsigned char)x[3]))
            continue;
        return x;
    }
    return "";
}

// V2 shows levels as feet / 100 only: 5000 -> "050".
std::string Level3(int feet) {
    if (feet <= 0) return "";
    char buf[16];
    snprintf(buf, sizeof(buf), "%03d", feet / 100);
    return buf;
}
// Approach set: EuroScope's special cleared levels 1 (cleared for the approach, e.g. ILS) and 2 (visual).
std::string AppLevel(int feet) {
    if (feet == 1) return "APP";
    if (feet == 2) return "VA";
    return Level3(feet);
}
std::string FormatLevel(int feet, int ta) {
    if (feet <= 0) return "";
    if (feet == 1) return "ILS";
    if (feet == 2) return "VA";
    char buf[16];
    if (feet <= ta) snprintf(buf, sizeof(buf), "A%03d", feet / 100);
    else snprintf(buf, sizeof(buf), "%03d", feet / 100);
    return buf;
}

std::string GroundLabel(const std::string& code) {
    for (auto& g : kGroundStates)
        if (_stricmp(g.first.c_str(), code.c_str()) == 0) return g.second;
    return code;
}

int UtcMinutes() {
    SYSTEMTIME t;
    GetSystemTime(&t);
    return t.wHour * 60 + t.wMinute;
}
std::string Hhmm(int m) {
    m = ((m % 1440) + 1440) % 1440;
    char buf[8];
    snprintf(buf, sizeof(buf), "%02d%02d", m / 60, m % 60);
    return buf;
}

// ---- GDI helpers
HFONT MakeFont(int px, int weight, const wchar_t* face) {
    return CreateFontW(-px, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FF_DONTCARE, face);
}
void Fill(HDC dc, RECT r, COLORREF c) {
    SetDCBrushColor(dc, c);
    FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
}
void Frame(HDC dc, RECT r, COLORREF c, int width = 1) {
    SetDCBrushColor(dc, c);
    for (int i = 0; i < width; ++i) {
        FrameRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
        InflateRect(&r, -1, -1);
    }
}
void VLine(HDC dc, int x, int y0, int y1, COLORREF c) { Fill(dc, RECT{x, y0, x + 1, y1}, c); }
void HLine(HDC dc, int x0, int x1, int y, COLORREF c) { Fill(dc, RECT{x0, y, x1, y + 1}, c); }
void Text(HDC dc, const std::wstring& s, RECT r, HFONT f, COLORREF c, UINT fmt = DT_LEFT | DT_VCENTER | DT_SINGLELINE) {
    SelectObject(dc, f);
    SetTextColor(dc, c);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, s.c_str(), (int)s.size(), &r, fmt | DT_NOPREFIX);
}
int TextWidth(HDC dc, const std::wstring& s, HFONT f) {
    SelectObject(dc, f);
    SIZE sz{};
    GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &sz);
    return sz.cx;
}
bool In(const RECT& r, POINT p) { return PtInRect(&r, p) != FALSE; }

std::string BayIdOf(const std::string& winId) {
    return winId == "arr" ? "arrivals" : winId == "oth" ? "other" : "departures";
}
std::string WinIdOf(const std::string& bayId) {
    return bayId == "arrivals" ? "arr" : bayId == "other" ? "oth" : "dep";
}

BOOL CALLBACK FindMain(HWND h, LPARAM p) {
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER)) return TRUE;
    wchar_t cls[64] = {};
    GetClassNameW(h, cls, 64);
    if (wcsncmp(cls, L"ECStrips", 13) == 0) return TRUE;
    RECT r;
    GetWindowRect(h, &r);
    auto* best = reinterpret_cast<std::pair<HWND, long long>*>(p);
    long long area = (long long)(r.right - r.left) * (r.bottom - r.top);
    if (area > best->second) *best = {h, area};
    return TRUE;
}

LRESULT CALLBACK WinTrampoline(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* w = reinterpret_cast<Win*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        w->hwnd = h;
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(w));
    }
    auto* w = reinterpret_cast<Win*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (w && w->owner) return w->owner->BayProc(*w, msg, wp, lp);
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK PopTrampoline(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE)
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR) reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
    auto* o = reinterpret_cast<StripWindows*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    if (o) return o->PopupProc(h, msg, wp, lp);
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK EditTrampoline(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    auto* o = reinterpret_cast<StripWindows*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    return o ? o->EditProc(h, msg, wp, lp) : 0;
}

} // namespace

// ---- HTTPS GET with WinHTTP (VATSIM ATIS data here, the VATSIM network data in the plugin)
std::string HttpGet(const wchar_t* host, const wchar_t* path, size_t maxBytes) {
    std::string out;
    HINTERNET s = WinHttpOpen(L"ECStrips", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return out;
    WinHttpSetTimeouts(s, 4000, 4000, 4000, 8000);
    HINTERNET c = WinHttpConnect(s, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         WINHTTP_FLAG_SECURE)
                    : nullptr;
    if (r && WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(r, nullptr)) {
        DWORD n = 0;
        while (WinHttpQueryDataAvailable(r, &n) && n > 0) {
            std::string buf(n, '\0');
            DWORD got = 0;
            if (!WinHttpReadData(r, buf.data(), n, &got) || got == 0) break;
            out.append(buf.data(), got);
            if (out.size() > maxBytes) break;
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return out;
}

namespace {
} // namespace

// ===========================================================================
// Lifecycle

StripWindows::StripWindows(Host host) : host_(std::move(host)) {
    fNormal_ = MakeFont(13, FW_NORMAL, L"Consolas");
    fBold_ = MakeFont(13, FW_BOLD, L"Consolas");
    fCallsign_ = MakeFont(20, FW_BOLD, L"Consolas");
    fRwy_ = MakeFont(18, FW_BOLD, L"Consolas");
    fSmall_ = MakeFont(11, FW_BOLD, L"Consolas");
    fTiny_ = MakeFont(10, FW_BOLD, L"Segoe UI");
    fTitle_ = MakeFont(12, FW_BOLD, L"Segoe UI");
    fClock_ = MakeFont(22, FW_BOLD, L"Consolas");
    fBig_ = MakeFont(17, FW_BOLD, L"Consolas");

    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_DROPSHADOW;
    wc.lpfnWndProc = WinTrampoline;
    wc.hInstance = Instance();
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = kWinClass;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = PopTrampoline;
    wc.lpszClassName = kPopClass;
    RegisterClassExW(&wc);

    atisThread_ = std::thread([this] { AtisLoop(); });
}

StripWindows::~StripWindows() {
    Hide();
    stop_ = true;
    atisCv_.notify_all();
    if (atisThread_.joinable()) atisThread_.join();
    UnregisterClassW(kWinClass, Instance());
    UnregisterClassW(kPopClass, Instance());
    for (HFONT f : {fNormal_, fBold_, fCallsign_, fRwy_, fSmall_, fTiny_, fTitle_, fClock_, fBig_}) DeleteObject(f);
}

void StripWindows::Show() {
    if (shown_) return;
    std::pair<HWND, long long> best{nullptr, 0};
    EnumThreadWindows(GetCurrentThreadId(), FindMain, reinterpret_cast<LPARAM>(&best));
    esMain_ = best.first;
    CreateWins();
    shown_ = true;
    if (host_.hello) host_.hello();
}

void StripWindows::Hide() {
    if (!shown_) return;
    ClosePopup(false);
    for (auto& w : wins_) {
        SaveGeometry(*w);
        if (w->hwnd) {
            KillTimer(w->hwnd, 1);
            SetWindowLongPtrW(w->hwnd, GWLP_USERDATA, 0);
            DestroyWindow(w->hwnd);
        }
    }
    wins_.clear();
    shown_ = false;
}

void StripWindows::CreateWins() {
    RECT m{0, 0, 1280, 900};
    if (esMain_) GetWindowRect(esMain_, &m);
    int H = m.bottom - m.top;
    struct Def { const char* id; const wchar_t* title; RECT r; };
    Def defs[] = {
        {"bar", L"STRIP BAR", {m.left + 40, m.top + 80, m.left + 40 + 680, m.top + 80 + 80}},
        {"dep", L"DEPARTURES", {m.left + 40, m.top + 170, m.left + 40 + 520, m.top + std::max(400, H - 80)}},
        {"arr", L"ARRIVALS", {m.left + 580, m.top + 170, m.left + 580 + 520, m.top + std::max(400, H - 80)}},
        {"oth", L"OTHERS", {m.left + 1120, m.top + 170, m.left + 1120 + 520, m.top + std::max(400, H - 80)}},
    };
    for (auto& d : defs) {
        auto w = std::make_unique<Win>();
        w->owner = this;
        w->id = d.id;
        w->title = d.title;
        LoadGeometry(*w, d.r);
        wins_.push_back(std::move(w));
    }
    for (auto& w : wins_)
        CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kWinClass, w->title.c_str(), WS_POPUP | WS_CLIPCHILDREN,
                        0, 0, 100, 100, esMain_, nullptr, Instance(), w.get());
    // Place them where they were last time, if that is still on a monitor (a second screen may be gone).
    for (size_t i = 0; i < wins_.size(); ++i) {
        Win& w = *wins_[i];
        RECT r = defs[i].r;
        std::string g = host_.load(("win_" + w.id).c_str());
        int x, y, cw, ch, f = 0, rh = 0;
        if (sscanf(g.c_str(), "%d %d %d %d %d %d", &x, &y, &cw, &ch, &f, &rh) >= 4) {
            RECT saved{x, y, x + cw, y + ch};
            if (MonitorFromRect(&saved, MONITOR_DEFAULTTONULL)) r = saved;
        }
        int width = std::max<int>(r.right - r.left, MinWidth(w));
        int height = w.folded ? kTitleH : (w.id == "bar" ? BarHeight(w, width) : std::max<int>(r.bottom - r.top, 120));
        SetWindowPos(w.hwnd, nullptr, r.left, r.top, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        ShowWindow(w.hwnd, SW_SHOWNOACTIVATE);
        if (w.id == "bar") SetTimer(w.hwnd, 1, 250, nullptr);
    }
}

void StripWindows::LoadGeometry(Win& w, RECT def) {
    std::string g = host_.load(("win_" + w.id).c_str());
    int x, y, cw, ch, f = 0, rh = 0;
    w.restoreH = def.bottom - def.top;
    if (sscanf(g.c_str(), "%d %d %d %d %d %d", &x, &y, &cw, &ch, &f, &rh) >= 4) {
        w.folded = f != 0;
        w.restoreH = rh > 0 ? rh : ch;
    }
}

void StripWindows::SaveGeometry(Win& w) {
    if (!w.hwnd) return;
    RECT r;
    GetWindowRect(w.hwnd, &r);
    char buf[96];
    snprintf(buf, sizeof(buf), "%ld %ld %ld %ld %d %d", r.left, r.top, r.right - r.left, r.bottom - r.top,
             w.folded ? 1 : 0, w.restoreH);
    host_.save(("win_" + w.id).c_str(), buf);
}

Win* StripWindows::WinById(const std::string& id) {
    for (auto& w : wins_)
        if (w->id == id) return w.get();
    return nullptr;
}

void StripWindows::Invalidate() {
    for (auto& w : wins_)
        if (w->hwnd) InvalidateRect(w->hwnd, nullptr, FALSE);
}

void StripWindows::Tick() {
    if (!shown_) return;
    // The strip bar fits its height to its content (it wraps onto a second row when narrow).
    if (Win* b = WinById("bar"); b && b->hwnd && !b->folded) {
        RECT r;
        GetWindowRect(b->hwnd, &r);
        int want = BarHeight(*b, r.right - r.left);
        if (want != r.bottom - r.top)
            SetWindowPos(b->hwnd, nullptr, 0, 0, r.right - r.left, want, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    {
        std::lock_guard<std::mutex> lk(atisMu_);
        atisStation_ = Station();
    }
    AutoSort(); // ET edits and the clock move strips too
    Invalidate();
}

void StripWindows::Fold(Win& w) {
    RECT r;
    GetWindowRect(w.hwnd, &r);
    if (!w.folded) w.restoreH = r.bottom - r.top;
    w.folded = !w.folded;
    int h = w.folded ? kTitleH : (w.id == "bar" ? BarHeight(w, r.right - r.left) : std::max(w.restoreH, 120));
    SetWindowPos(w.hwnd, nullptr, 0, 0, r.right - r.left, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    SaveGeometry(w);
    InvalidateRect(w.hwnd, nullptr, FALSE);
}

// ===========================================================================
// Data from the plugin

void StripWindows::OnMessage(const json& msg) {
    std::string t = Str(msg, "type");
    if (t == "welcome") {
        controller_ = Str(msg, "controller");
        if (!setPicked_) {
            std::string c = Up(controller_);
            auto ends = [&](const char* x) { size_t n = strlen(x); return c.size() >= n && c.compare(c.size() - n, n, x) == 0; };
            set_ = ends("_APP") || ends("_DEP") ? "app" : "twr";
            FitToSet();
        }
        if (Int(msg, "arrivalRange") > 0) arrivalRange_ = Int(msg, "arrivalRange");
        transitionAltitude_ = Int(msg, "transitionAltitude");
        airportList_.clear();
        if (msg.contains("airports") && msg["airports"].is_array())
            for (auto& a : msg["airports"]) if (a.is_string()) airportList_.push_back(a.get<std::string>());
    } else if (t == "arrivalRange") {
        if (Int(msg, "nm") > 0) arrivalRange_ = Int(msg, "nm");
        Invalidate();
    } else if (t == "standsOccupied") {
        if (msg.contains("data") && msg["data"].is_object()) occupied_ = msg["data"];
    } else if (t == "airports") {
        if (msg.contains("data") && msg["data"].is_object()) {
            airports_ = msg["data"];
            airportList_.clear();
            for (auto& kv : airports_.items()) airportList_.push_back(kv.key());
        }
    } else if (t == "reset") {
        // Disconnected from the network: forget everything, including what only these windows keep.
        strips_.clear();
        order_.clear();
        et_.clear();
        faf_.clear();
        indent_.clear();
        selected_.clear();
        ClosePopup(false);
    } else if (t == "snapshot") {
        strips_.clear();
        if (msg.contains("strips") && msg["strips"].is_array())
            for (auto& s : msg["strips"]) strips_[Str(s, "callsign")] = s;
    } else if (t == "strip") {
        if (msg.contains("strip") && msg["strip"].is_object()) strips_[Str(msg["strip"], "callsign")] = msg["strip"];
    } else if (t == "remove") {
        std::string cs = Str(msg, "callsign");
        strips_.erase(cs);
        if (selected_ == cs) selected_.clear();
    } else if (t == "order") {
        std::vector<std::string> v;
        if (msg.contains("callsigns") && msg["callsigns"].is_array())
            for (auto& c : msg["callsigns"]) if (c.is_string()) v.push_back(c.get<std::string>());
        order_[Str(msg, "bay")] = v;
    } else if (t == "asel") {
        // Selected in EuroScope: select the strip and scroll its bay to it.
        std::string cs = Str(msg, "callsign");
        if (json* s = Find(cs)) {
            selected_ = cs;
            if (Win* w = WinById(WinIdOf(BayOf(*s))); w && w->hwnd && !w->dragging) {
                auto list = BayStrips(BayOf(*s));
                for (size_t i = 0; i < list.size(); ++i) {
                    if (Str(list[i], "callsign") != cs) continue;
                    RECT rc;
                    GetClientRect(w->hwnd, &rc);
                    int top = kPad + (int)i * (kStripH + kGap), view = rc.bottom - kTitleH;
                    if (top < w->scroll) w->scroll = top;
                    else if (top + kStripH > w->scroll + view) w->scroll = top + kStripH - view + kPad;
                    ClampScroll(*w);
                }
            }
        }
    } else if (t == "metar") {
        metars_[Str(msg, "station")] = Str(msg, "metar");
    } else if (t == "controllers") {
        lastControllers_ = msg;
    } else if (t == "info") {
        lastInfo_ = msg.contains("info") ? msg["info"] : json::object();
    } else if (t == "error") {
        std::string m = Str(msg, "message");
        if (!m.empty()) host_.say(m);
    }
    if (t == "strip" || t == "snapshot" || t == "remove") AutoSort();
    if (shown_) Invalidate();
}

json* StripWindows::Find(const std::string& cs) {
    auto it = strips_.find(cs);
    return it == strips_.end() ? nullptr : &it->second;
}

// Departures, Arrivals and OTHERS (all overflights).
std::string StripWindows::BayOf(const json& s) {
    std::string b = Str(s, "bay");
    return b == "departures" || b == "other" ? b : "arrivals";
}

// Released strips sink to the bottom; otherwise the order set on a tablet or here first,
// new strips at the bottom by EOBT then callsign (as on the tablet).
std::vector<json> StripWindows::BayStrips(const std::string& bayId) {
    std::vector<json> list;
    for (auto& kv : strips_)
        if (Str(kv.second, "history").empty() && BayOf(kv.second) == bayId) list.push_back(kv.second);
    const std::vector<std::string>* ord = &order_[bayId];
    for (auto& w : wins_)
        if (w->dragging && BayIdOf(w->id) == bayId) ord = &w->dragOrder;
    std::map<std::string, size_t> pos;
    for (size_t i = 0; i < ord->size(); ++i) pos.emplace((*ord)[i], i);
    auto key = [&](const json& s) {
        auto p = pos.find(Str(s, "callsign"));
        // In OTHERS, the strips I assumed stay on top.
        bool notMine = bayId == "other" && Str(s, "tracking") != "me";
        return std::make_tuple(Int(s, "releasedLeft") > 0, notMine, p == pos.end() ? SIZE_MAX : p->second, Str(s, "eobt"),
                               Str(s, "callsign"));
    };
    std::sort(list.begin(), list.end(), [&](const json& a, const json& b) { return key(a) < key(b); });
    return list;
}

// Sort a bay by time, earliest first: ET when set, else ETD (departures), ETA (arrivals) or the
// sector entry (overflights). Read around now, so 2350 comes before 0010. No time and released last.
void StripWindows::SortByTime(const std::string& bayId) {
    int now = UtcMinutes();
    auto minutes = [&](const std::string& t) -> int {
        std::string d;
        for (char c : t) if (isdigit((unsigned char)c)) d += c;
        if (d.size() != 4) return INT_MAX;
        int m = atoi(d.substr(0, 2).c_str()) * 60 + atoi(d.substr(2).c_str());
        return ((m - now + 720 + 1440) % 1440) - 720;
    };
    auto list = BayStrips(bayId);
    auto key = [&](const json& s) {
        std::string cs = Str(s, "callsign"), kind = Str(s, "kind");
        auto et = et_.find(cs);
        int k = et != et_.end() && !et->second.empty() ? minutes(et->second)
              : minutes(kind == "arr" ? Str(s, "eta") : kind == "over" ? Str(s, "entryTime") : Str(s, "eobt"));
        return std::make_tuple(Int(s, "releasedLeft") > 0, k);
    };
    std::stable_sort(list.begin(), list.end(), [&](const json& a, const json& b) { return key(a) < key(b); });
    std::vector<std::string> cs;
    for (auto& s : list) cs.push_back(Str(s, "callsign"));
    if (order_[bayId] == cs) return; // already in order: nothing to tell the tablet
    order_[bayId] = cs;
    host_.send({{"type", "reorder"}, {"id", "es"}, {"bay", bayId}, {"callsigns", cs}});
}

// Bays with automatic sorting (right-click on ↕ TIME) are kept in time order on every update.
void StripWindows::AutoSort() {
    if (!autoSortLoaded_) {
        autoSortLoaded_ = true;
        std::string v = host_.load("autoSort"); // "dep arr"
        std::stringstream ss(v);
        for (std::string b; ss >> b;) autoSort_.insert(b);
    }
    for (auto& w : wins_)
        if (w->hwnd && !w->dragging && autoSort_.count(BayIdOf(w->id))) SortByTime(BayIdOf(w->id));
}

void StripWindows::Edit(const std::string& cs, const json& set) {
    host_.send({{"type", "edit"}, {"id", "es"}, {"callsign", cs}, {"set", set}});
}

// EuroScope's METAR when it sent one, else the one from VATSIM (EuroScope only reports a METAR
// when a new one comes in, so right after start or for a station it does not watch there is none).
std::string StripWindows::Metar(const std::string& station) {
    auto it = metars_.find(station);
    if (it != metars_.end() && !it->second.empty()) return it->second;
    std::lock_guard<std::mutex> lk(atisMu_);
    auto v = vatsimMetar_.find(station);
    return v == vatsimMetar_.end() ? std::string() : v->second;
}

std::string StripWindows::Station() const {
    if (!airportList_.empty()) return airportList_.front();
    return "";
}

// ===========================================================================
// Painting

void StripWindows::Paint(Win& w, HDC dc, RECT rc) {
    if (w.id == "bar") PaintBar(w, dc, rc);
    else PaintBay(w, dc, rc);
}

int StripWindows::ContentHeight(Win& w) {
    size_t n = BayStrips(BayIdOf(w.id)).size();
    return kPad * 2 + (int)n * (kStripH + kGap);
}

void StripWindows::ClampScroll(Win& w) {
    RECT rc;
    GetClientRect(w.hwnd, &rc);
    int view = rc.bottom - kTitleH;
    w.scroll = std::max(0, std::min(w.scroll, ContentHeight(w) - view));
}

void StripWindows::PaintBay(Win& w, HDC dc, RECT rc) {
    w.hits.clear();
    int W = rc.right, H = rc.bottom;
    Fill(dc, rc, cBay);

    // Title bar: name, count, SORT, fold.
    auto list = BayStrips(BayIdOf(w.id));
    Fill(dc, RECT{0, 0, W, kTitleH}, cHead);
    HLine(dc, 0, W, kTitleH - 1, cEdgeLine);
    w.foldBtn = {W - 26, 2, W - 4, kTitleH - 3};
    // OTHERS keeps the assumed strips on top, so it has no time sort.
    w.sortBtn = w.id == "oth" ? RECT{W - 30, 2, W - 30, kTitleH - 3} : RECT{W - 26 - 52, 2, W - 30, kTitleH - 3};
    Frame(dc, w.foldBtn, cEdgeLine);
    Text(dc, w.folded ? L"□" : L"–", w.foldBtn, fBold_, cInk, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    if (w.id != "oth") {
        bool aut = autoSort_.count(BayIdOf(w.id)) > 0; // automatic sorting on: highlighted
        if (aut) Fill(dc, w.sortBtn, cFrame); // dark grey, light text
        Frame(dc, w.sortBtn, aut ? cInk : cEdgeLine);
        Text(dc, L"↕ TIME", w.sortBtn, aut ? fBold_ : fSmall_, aut ? cUi : cInk, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    // Arrivals: how far out arrivals are shown (click to change).
    int countRight = w.sortBtn.left - 8;
    if (w.id == "arr") {
        w.rangeBtn = RECT{w.sortBtn.left - 4 - 62, 2, w.sortBtn.left - 4, kTitleH - 3};
        Frame(dc, w.rangeBtn, cEdgeLine);
        Text(dc, std::to_wstring(arrivalRange_) + L" NM", w.rangeBtn, fSmall_, cInk, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        countRight = w.rangeBtn.left - 8;
    } else {
        w.rangeBtn = RECT{};
    }
    // Departures: fill the stand of every strip that has none, from where the aircraft stands.
    if (w.id == "dep") {
        w.standBtn = RECT{w.sortBtn.left - 4 - 62, 2, w.sortBtn.left - 4, kTitleH - 3};
        Frame(dc, w.standBtn, cEdgeLine);
        Text(dc, L"STAND", w.standBtn, fSmall_, cInk, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        countRight = w.standBtn.left - 8;
    } else {
        w.standBtn = RECT{};
    }
    Text(dc, std::to_wstring(list.size()), RECT{W - 200, 0, countRight, kTitleH}, fBold_, cInk,
         DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    Text(dc, w.title, RECT{8, 0, W - 140, kTitleH}, fTitle_, cInk);
    if (w.folded) { Frame(dc, rc, RGB(0x0d, 0x11, 0x18)); return; }

    // Strips
    ClampScroll(w);
    int content = ContentHeight(w), view = H - kTitleH;
    bool bar = content > view;
    HRGN clip = CreateRectRgn(0, kTitleH, W, H);
    SelectClipRgn(dc, clip);
    int y = kTitleH + kPad - w.scroll;
    for (auto& s : list) {
        if (y + kStripH >= kTitleH && y <= H) PaintStrip(w, dc, s, y, W - (bar ? 8 : 0));
        y += kStripH + kGap;
    }
    if (bar) { // scroll position
        int th = std::max(24, view * view / content);
        int ty = kTitleH + (view - th) * w.scroll / std::max(1, content - view);
        Fill(dc, RECT{W - 6, ty, W - 2, ty + th}, cFrame);
    }
    SelectClipRgn(dc, nullptr);
    DeleteObject(clip);

    // Resize grip and frame
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k <= i; ++k) Fill(dc, RECT{W - 5 - (i - k) * 4, H - 5 - k * 4, W - 3 - (i - k) * 4, H - 3 - k * 4}, cFrame);
    Frame(dc, rc, RGB(0x0d, 0x11, 0x18));
}

// V2 strip, like the real strip three text rows shared by the time box, the middle and the SID box
// (row 1 hangs from the top border, rows 2 and 3 sit on their baseline):
//   | ▲/▼/◆ | EOBT/ETA/EST, time, ET + CFL | CALLSIGN  I/V; handoff SSR RFL; TYPE WAKE ADEP ADES |
//     SID, STAND, RWY (arrivals: COPN, its time, RWY) | NOTE, STS (arrivals: STAR, STAND, NOTE) |
// Arrivals have no CFL; OTHERS (overflights) have no SID / RWY segment.
int StripWindows::PaintStrip(Win& w, HDC dc, const json& s, int y, int width) {
    std::string cs = Str(s, "callsign"), kind = Str(s, "kind");
    bool arr = kind == "arr", over = kind == "over", dep = !arr && !over;
    bool indented = dep ? Bool(s, "clearance") : indent_.count(cs) > 0;
    bool sel = cs == selected_, mine = Str(s, "tracking") == "me";
    int released = Int(s, "releasedLeft");
    RECT r{kPad + (indented ? kIndent : 0), y, width - kPad, y + kStripH};
    auto hit = [&](RECT h, const char* f) { w.hits.push_back({h, cs, f}); };
    hit(r, "strip");

    // While a strip is being dragged it is green and every other strip in the same window is grey, its
    // coloured boxes (ET, handoff, coordination) in shades of grey too; other windows keep their
    // colours. On drop the colours return.
    std::string dragCs = w.dragging ? w.dragCs : std::string();
    bool dim = !dragCs.empty() && cs != dragCs;
    auto Fill = [dim](HDC d, RECT rc, COLORREF c) {
        if (dim) { int l = (GetRValue(c) * 2126 + GetGValue(c) * 7152 + GetBValue(c) * 722) / 10000; c = RGB(l, l, l); }
        ::Fill(d, rc, c);
    };

    // Selected green always wins; released (on its way to History) grey; an arrival EuroScope does
    // not have yet (VATSIM network data only) blue; assumed white; otherwise pink.
    COLORREF bg = sel ? cGreen : released > 0 ? cGrey : Str(s, "source") == "vatsim" ? cBlue : mine ? cWhite : cPink;
    if (!dragCs.empty()) bg = dim ? cGrey : cGreen;
    ::Fill(dc, r, bg);

    // The SID (departures) and STAR (arrivals) columns always fit the longest name: five letters, a
    // digit and a letter ("XOMBA2M"), measured in the bold font with a little margin each side.
    static int procMin = 0;
    if (!procMin) procMin = TextWidth(dc, L"WWWWW8W", fBold_) + 12;
    int procW = std::max(kProc, procMin), noteW = std::max(kNote, procMin);
    // Approach set (not for overflights): one more column before NOTE (ADES, or the exit point).
    bool app = set_ == "app" && !over;
    int x0 = r.left, x1 = x0 + kGrip, x5 = r.right, x2, x3, x4, xN = x5;
    if (!app) { x2 = x1 + (arr ? kTimeArr : kTime); x4 = x5 - noteW; x3 = over ? x4 : x4 - procW; }
    else {
        // Departures' fifth column also holds STS, so it is at least as wide as the longest ground state.
        if (!gStsMin) gStsMin = TextWidth(dc, L"TAKE OFF", fNormal_) + 6;
        x2 = x1 + kAppArrTime; xN = x5 - noteW;
        x4 = xN - (dep ? std::max(kNote, gStsMin) : kAppCol5); x3 = x4 - procW;
    }
    int top = r.top, bot = r.bottom;
    // The three rows.
    const int y1 = top + 2, y2 = top + 21, y3 = top + 36, y4 = bot - 3; // clear of the border
    const UINT kTop = DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS, kBot = DT_BOTTOM | DT_SINGLELINE | DT_END_ELLIPSIS;
    std::string rwy = Str(s, "rwy");
    std::string stand = Str(s, "stand");
    auto drawStand = [&](RECT sr) {
        Text(dc, stand.empty() ? L"STAND" : Ws(stand), sr, fNormal_, stand.empty() ? cLine : cInk, DT_CENTER | kBot);
        hit(sr, "stand");
    };

    // Direction marker; click = CLR (departures) or indent (arrivals bay).
    {
        POINT p[4];
        int n = 3, gw = x1 - x0, gh = bot - top;
        if (over) { // narrow diamond, 62.5 % of the column wide
            int dx = gw * 5 / 16;
            p[0] = {x0 + gw / 2, top}; p[1] = {x0 + gw / 2 + dx, top + gh / 2}; p[2] = {x0 + gw / 2, bot}; p[3] = {x0 + gw / 2 - dx, top + gh / 2}; n = 4; }
        else if (arr) { p[0] = {x0, top}; p[1] = {x1, top}; p[2] = {x0 + gw / 2, bot}; }
        else { p[0] = {x0 + gw / 2, top}; p[1] = {x1, bot}; p[2] = {x0, bot}; }
        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(NULL_PEN));
        SetDCBrushColor(dc, RGB(0x11, 0x11, 0x11));
        Polygon(dc, p, n);
        hit(RECT{x0, top, x1, bot}, "grip");
    }
    VLine(dc, x1, top, bot, cLine);

    // Time box: EOBT (from the flight plan) / ETA (live) / EST (live), the time, ET; CFL bottom right.
    // Approach set: departures exit point + time, exit level + CFL; arrivals entry point + time,
    // exit point (or STAR's last point / FAF) + time, CFL below. Coordination shades only the text.
    auto shade = [&](COLORREF c, RECT t) { if (c != CLR_INVALID) Fill(dc, t, c); };
    std::string cflS = AppLevel(Str(s, "coCfl") == "req" && Int(s, "cflRequested") ? Int(s, "cflRequested") : Int(s, "cfl"));
    if (app && dep) {
        // Exit point + time | EOBT + time (or the ET, in yellow); exit level left and CFL centred below.
        int tx = x1 + 4, mid = x1 + (x2 - x1) / 2;
        std::string xp = Str(s, "exitPoint"), xt = Str(s, "exitPointTime"), xfl = Level3(Int(s, "xfl"));
        if (!xp.empty())
            shade(CoColor(Str(s, "coExit")), RECT{tx - 2, top + 2, tx + std::min(TextWidth(dc, Ws(xp), fBold_), mid - 3 - tx) + 2, y2});
        Text(dc, xp.empty() ? L"\u2014" : Ws(xp), RECT{tx, y1, mid - 1, y2}, fBold_, cInk, DT_LEFT | kTop);
        Text(dc, xt.empty() ? L"----" : Ws(xt), RECT{tx, y2, mid - 1, y3}, fNormal_, xt.empty() ? cLine : cInk, DT_LEFT | kBot);
        Text(dc, L"EOBT", RECT{mid + 1, y1, x2 - 4, y2}, fNormal_, cInk, DT_RIGHT | kTop);
        auto et = et_.find(cs);
        if (et != et_.end() && !et->second.empty()) {
            int ew = TextWidth(dc, Ws(et->second), fBold_);
            Fill(dc, RECT{x2 - 7 - ew, y2 + 1, x2 - 2, y3 + 1}, cYellow);
            Text(dc, Ws(et->second), RECT{mid + 1, y2, x2 - 4, y3}, fBold_, cInk, DT_RIGHT | kBot);
        } else {
            std::string eobt = Str(s, "eobt");
            Text(dc, eobt.empty() ? L"----" : Ws(eobt), RECT{mid + 1, y2, x2 - 4, y3}, fNormal_, eobt.empty() ? cLine : cInk, DT_RIGHT | kBot);
        }
        int cw = cflS.empty() ? TextWidth(dc, L"CFL", fNormal_) : TextWidth(dc, Ws(cflS), fRwy_);
        int cc = (x1 + x2) / 2 + 4, half = (cw + 1) / 2, cl = cc - half - 3;
        if (!cflS.empty()) shade(CoColor(Str(s, "coCfl")), RECT{cl + 1, y3 + 1, cc + half + 2, y4 + 1});
        RECT cr{cl + 3, y3, cc + half + 1, y4};
        if (cflS.empty()) Text(dc, L"CFL", cr, fNormal_, cLine, DT_CENTER | kBot);
        else Text(dc, Ws(cflS), cr, fRwy_, cInk, DT_CENTER | DT_BOTTOM | DT_SINGLELINE);
        if (!xfl.empty()) shade(CoColor(Str(s, "coXfl")), RECT{tx - 2, y4 - 15, tx + TextWidth(dc, Ws(xfl), fNormal_) + 2, y4 + 1});
        Text(dc, xfl.empty() ? L"XFL" : Ws(xfl), RECT{tx, y3, cl, y4}, fNormal_, xfl.empty() ? cLine : cInk, DT_LEFT | kBot);
        hit(RECT{x1, top, mid, y3}, "exit");
        hit(RECT{mid, top, x2, y3}, "et");
        hit(RECT{x1, y3, cl, bot}, "xfl");
        hit(RECT{cl, y3, x2, bot}, "cfl");
    } else if (app) {
        int tx = x1 + 4, mid = x1 + (x2 - x1) / 2;
        std::string ep = Str(s, "entryPoint"), ept = Str(s, "entryPointTime");
        if (!ep.empty())
            shade(CoColor(Str(s, "coEntry")), RECT{tx - 2, top + 2, tx + std::min(TextWidth(dc, Ws(ep), fBold_), mid - 3 - tx) + 2, y2});
        Text(dc, ep.empty() ? L"\u2014" : Ws(ep), RECT{tx, y1, mid - 1, y2}, fBold_, cInk, DT_LEFT | kTop);
        Text(dc, ept.empty() ? L"----" : Ws(ept), RECT{tx, y2, mid - 1, y3}, fNormal_, ept.empty() ? cLine : cInk, DT_LEFT | kBot);
        hit(RECT{x1, top, mid, y3}, "entry");
        auto fa = faf_.find(cs);
        bool custom = fa != faf_.end() && !fa->second.empty();
        std::string xp = custom ? "FAF" : Str(s, "exitPoint"), xt = custom ? fa->second : Str(s, "exitPointTime");
        Text(dc, xp.empty() ? L"\u2014" : Ws(xp), RECT{mid + 1, y1, x2 - 4, y2}, fBold_, cInk, DT_RIGHT | kTop);
        Text(dc, xt.empty() ? L"----" : Ws(xt), RECT{mid + 1, y2, x2 - 4, y3}, fNormal_, xt.empty() ? cLine : cInk, DT_RIGHT | kBot);
        hit(RECT{mid, top, x2, y3}, "faf");
        // Entry level (the level agreed for the sector entry) bottom left, CFL centred: as in the departures.
        std::string efl = Level3(Int(s, "efl"));
        int cw = cflS.empty() ? TextWidth(dc, L"CFL", fNormal_) : TextWidth(dc, Ws(cflS), fRwy_);
        int cc = (x1 + x2) / 2 + 4, half = (cw + 1) / 2, cl = cc - half - 3;
        if (!cflS.empty()) shade(CoColor(Str(s, "coCfl")), RECT{cl + 1, y3 + 1, cc + half + 2, y4 + 1});
        RECT cr{cl + 3, y3, cc + half + 1, y4};
        if (cflS.empty()) Text(dc, L"CFL", cr, fNormal_, cLine, DT_CENTER | kBot);
        else Text(dc, Ws(cflS), cr, fRwy_, cInk, DT_CENTER | DT_BOTTOM | DT_SINGLELINE);
        if (!efl.empty()) shade(CoColor(Str(s, "coEfl")), RECT{tx - 2, y4 - 15, tx + TextWidth(dc, Ws(efl), fNormal_) + 2, y4 + 1});
        Text(dc, efl.empty() ? L"XFL" : Ws(efl), RECT{tx, y3, cl, y4}, fNormal_, efl.empty() ? cLine : cInk, DT_LEFT | kBot);
        hit(RECT{x1, y3, cl, bot}, "efl");
        hit(RECT{cl, y3, x2, bot}, "cfl");
    } else {
        std::string lbl = arr ? "ETA" : over ? "EST" : "EOBT";
        std::string t = arr ? Str(s, "eta") : over ? Str(s, "entryTime") : Str(s, "eobt");
        int tx = x1 + 4;
        Text(dc, Ws(lbl), RECT{tx, y1, x2, y2}, fNormal_, cInk, DT_LEFT | kTop);
        Text(dc, t.empty() ? L"—" : Ws(t), RECT{tx, y2, x2, y3}, fNormal_, cInk, DT_LEFT | kBot);
        auto et = et_.find(cs);
        int etRight = tx;
        if (et != et_.end() && !et->second.empty()) {
            int tw = TextWidth(dc, Ws(et->second), fBold_);
            Fill(dc, RECT{tx - 1, y4 - 15, tx + 3 + tw, y4}, cYellow);
            Text(dc, Ws(et->second), RECT{tx + 1, y3, x2, y4}, fBold_, cInk, DT_LEFT | kBot);
            etRight = tx + 3 + tw;
        }
        if (!arr) {
            std::string cfl = Level3(Int(s, "cfl"));
            int cw = cfl.empty() ? TextWidth(dc, L"CFL", fNormal_) : TextWidth(dc, Ws(cfl), fRwy_);
            RECT cr{std::max(etRight + 2, x2 - 4 - cw), y3, x2 - 3, y4};
            if (cfl.empty()) Text(dc, L"CFL", cr, fNormal_, cLine, DT_RIGHT | kBot);
            else Text(dc, Ws(cfl), cr, fRwy_, cInk, DT_RIGHT | DT_BOTTOM | DT_SINGLELINE);
            RECT ch{x2 - 6 - cw, y3, x2, bot};
            hit(RECT{x1, top, ch.left, bot}, "et");
            hit(ch, "cfl");
        } else {
            hit(RECT{x1, top, x2, bot}, "et");
        }
    }
    VLine(dc, x2, top, bot, cLine);

    // Middle, four equal columns:
    //   CALLSIGN (cols 1-3) + transfer      I/V
    //                             SSR   RFL
    //   TYPE   WAKE   ADEP   ADES
    {
        int mx = x2 + 6, mr = x3 - 6;
        int cw = std::max(1, (mr - mx) / 4);
        auto col = [&](int i, int y0, int y1_) { return RECT{mx + i * cw, y0, i == 3 ? mr : mx + (i + 1) * cw, y1_}; };
        // Transfer in progress: small, right after the callsign. A released strip is just grey.
        std::wstring ho;
        if (released > 0) ho.clear();
        else if (Bool(s, "handoffToMe")) ho = L"← " + Ws(Str(s, "trackingBy"));
        else if (!Str(s, "handoffTo").empty()) ho = L"→ " + Ws(Str(s, "handoffTo"));
        RECT csArea{mx, top, mx + 3 * cw, y2 + 1};
        int csw = std::min<int>(TextWidth(dc, Ws(cs), fCallsign_) + 4, csArea.right - csArea.left);
        int cx = (csArea.left + csArea.right - csw) / 2;
        int hoW = ho.empty() ? 0 : TextWidth(dc, ho, fSmall_) + 6;
        if (hoW && cx + csw + hoW > csArea.right) cx = std::max<int>(csArea.left, csArea.right - csw - hoW); // make room
        RECT csr{cx, top + 2, cx + csw, y2 + 1};
        if (Bool(s, "handoffToMe")) Fill(dc, RECT{csr.left - 2, csr.top, csr.right + 2, csr.bottom}, cYellow); // offered to me
        Text(dc, Ws(cs), csr, fCallsign_, cInk, DT_CENTER | DT_TOP | DT_SINGLELINE);
        hit(csr, "cs");
        if (!ho.empty())
            Text(dc, ho, RECT{csr.right + 6, y1, csArea.right, y2}, fSmall_, cInk, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        bool v = Up(Str(s, "flightRules")).rfind("V", 0) == 0;
        RECT rules = col(3, y1, y2);
        Text(dc, v ? L"V" : L"I", rules, fNormal_, cInk, DT_CENTER | kTop);
        hit(rules, "info");


        std::string sq = Str(s, "assignedSquawk"), now = Str(s, "squawk");
        std::string ssr = sq.empty() ? now : sq;
        bool mismatch = !sq.empty() && !now.empty() && sq != now;
        std::wstring a = ssr.empty() ? L"----" : Ws(ssr);
        RECT ra = col(2, y2, y3);
        if (mismatch) {
            int wa = TextWidth(dc, a, fNormal_), c = (ra.left + ra.right) / 2;
            Fill(dc, RECT{c - wa / 2 - 2, ra.top, c + wa / 2 + 2, ra.bottom}, cYellow);
        }
        Text(dc, a, ra, fNormal_, cInk, DT_CENTER | kBot);
        hit(ra, "ssr");
        std::string rfl = FormatLevel(Int(s, "rfl"), 0);
        Text(dc, rfl.empty() ? L"—" : Ws(rfl), col(3, y2, y3), fNormal_, cInk, DT_CENTER | kBot);

        const char* keys[4] = {"type", "wake", "adep", "ades"};
        const char* hits[4] = {"fp", "fp", "info", "info"};
        for (int i = 0; i < 4; ++i) {
            RECT c = col(i, y3, y4);
            Text(dc, Ws(Str(s, keys[i])), c, fNormal_, cInk, DT_CENTER | kBot);
            hit(c, hits[i]);
        }
    }
    VLine(dc, x3, top, bot, cLine);

    // NOTE in a whole column, wrapped and centred (OTHERS, and the Approach set's last column).
    auto noteFull = [&](int xa, int xb) {
        std::string note = Str(s, "scratch");
        RECT nr{xa + 1, top + 1, xb - 1, bot - 1};
        if (_stricmp(note.c_str(), "LAND") == 0) Fill(dc, nr, cYellow);
        RECT calc{nr.left + 2, 0, nr.right - 2, 0};
        std::wstring wn = Ws(note);
        SelectObject(dc, fNormal_);
        DrawTextW(dc, wn.c_str(), (int)wn.size(), &calc, DT_CENTER | DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
        int th = std::min<int>(calc.bottom, nr.bottom - nr.top);
        RECT tr{nr.left + 2, nr.top + (nr.bottom - nr.top - th) / 2, nr.right - 2, nr.bottom};
        Text(dc, wn, tr, fNormal_, cInk, DT_CENTER | DT_WORDBREAK | DT_END_ELLIPSIS);
        hit(RECT{xa, top, xb, bot}, "note");
    };
    if (app) {
        // SID or STAR, STAND, RWY | exit point (departures) or ADES (arrivals) | NOTE
        RECT pr{x3 + 2, top, x4 - 2, bot};
        std::string proc = ProcName(Str(s, dep ? "sid" : "star"));
        Text(dc, proc.empty() ? (dep ? L"SID" : L"STAR") : Ws(proc), RECT{pr.left, y1, pr.right, y2}, fBold_,
             proc.empty() ? cLine : cInk, DT_CENTER | kTop);
        hit(RECT{x3, top, x4, y2}, "rwy");
        drawStand(RECT{pr.left, y2, pr.right, y3});
        Text(dc, Ws(rwy.empty() ? "-" : rwy), RECT{pr.left, y3 - 2, pr.right, y4 + 1}, fRwy_, cInk, DT_CENTER | DT_BOTTOM | DT_SINGLELINE);
        hit(RECT{x3, y3, x4, bot}, "rwy");
        VLine(dc, x4, top, bot, cLine);
        std::string c5 = dep ? Str(s, "exitPoint") : Str(s, "ades");
        Text(dc, c5.empty() ? L"\u2014" : Ws(c5), RECT{x4 + 2, y1, xN - 2, y2}, fBold_, cInk, DT_CENTER | kTop);
        if (!dep) hit(RECT{x4, top, xN, y2}, "info");
        if (dep) { // STS on the bottom row, as in the Tower set's departures
            int mid = top + kStripH / 2;
            std::string gs = Str(s, "groundState");
            std::string lbl = gs.empty() || GroundLabel(gs) == "NONE" ? "STS" : GroundLabel(gs);
            RECT sr{x4 + 1, mid, xN - 1, bot - 1};
            if (!gs.empty()) Fill(dc, sr, cYellow);
            Text(dc, Ws(lbl), RECT{sr.left, sr.top, sr.right, y4}, fNormal_, cInk, DT_CENTER | kBot);
            hit(RECT{x4, mid, xN, bot}, "sts");
        }
        VLine(dc, xN, top, bot, cLine);
        noteFull(xN, x5);
    }
    // Departures: SID, STAND, RWY. Arrivals: COPN, EuroScope's time over it, RWY. Overflights: none.
    if (!over && !app) {
        RECT pr{x3 + 2, top, x4 - 2, bot};
        if (dep) {
            std::string sid = ProcName(Str(s, "sid"));
            RECT sr{pr.left, y1, pr.right, y2};
            Text(dc, sid.empty() ? L"SID" : Ws(sid), sr, fBold_, sid.empty() ? cLine : cInk, DT_CENTER | kTop);
            hit(RECT{x3, top, x4, y2}, "rwy");
            drawStand(RECT{pr.left, y2, pr.right, y3});
        } else {
            // STAR's last point (or EuroScope's COPN) and the time over it; a time typed here
            // replaces them as FAF until reset (right-click).
            auto fa = faf_.find(cs);
            bool custom = fa != faf_.end() && !fa->second.empty();
            std::string copn = custom ? "FAF" : Str(s, "copn");
            std::string ct = custom ? fa->second : Str(s, "copnTime");
            Text(dc, copn.empty() ? L"—" : Ws(copn), RECT{pr.left, y1, pr.right, y2}, fBold_, cInk, DT_CENTER | kTop);
            Text(dc, ct.empty() ? L"----" : Ws(ct), RECT{pr.left, y2, pr.right, y3}, fBold_, ct.empty() ? cLine : cInk,
                 DT_CENTER | kBot);
            hit(RECT{x3, top, x4, y3}, "faf");
        }
        RECT rr{pr.left, y3 - 2, pr.right, y4 + 1};
        Text(dc, Ws(rwy.empty() ? "-" : rwy), rr, fRwy_, cInk, DT_CENTER | DT_BOTTOM | DT_SINGLELINE);
        hit(RECT{x3, y3, x4, bot}, "rwy");
        VLine(dc, x4, top, bot, cLine);
    }

    // Right column. Departures: NOTE on top (yellow for LAND), STS at the bottom (yellow when set).
    // Arrivals: STAND in the middle, NOTE at the bottom. Overflights: NOTE takes the whole column.
    if (!app) {
        std::string note = Str(s, "scratch");
        bool land = _stricmp(note.c_str(), "LAND") == 0;
        if (dep) {
            int mid = top + kStripH / 2;
            RECT nr{x4 + 1, top + 1, x5 - 1, mid};
            if (land) Fill(dc, nr, cYellow);
            Text(dc, Ws(note), RECT{nr.left + 2, y1, nr.right - 2, mid}, fNormal_, cInk, DT_CENTER | kTop);
            hit(RECT{x4, top, x5, mid}, "note");
            std::string gs = Str(s, "groundState");
            std::string lbl = gs.empty() || GroundLabel(gs) == "NONE" ? "STS" : GroundLabel(gs);
            RECT sr{x4 + 1, mid, x5 - 1, bot - 1};
            if (!gs.empty()) Fill(dc, sr, cYellow);
            Text(dc, Ws(lbl), RECT{sr.left, sr.top, sr.right, y4}, fNormal_, cInk, DT_CENTER | kBot);
            hit(RECT{x4, mid, x5, bot}, "sts");
        } else if (arr) {
            // STAR on top, in the same look as the departures' SID; click = runway and STAR popup.
            std::string star = ProcName(Str(s, "star"));
            Text(dc, star.empty() ? L"STAR" : Ws(star), RECT{x4 + 2, y1, x5 - 2, y2}, fBold_, star.empty() ? cLine : cInk,
                 DT_CENTER | kTop);
            hit(RECT{x4, top, x5, y2}, "rwy");
            drawStand(RECT{x4 + 2, y2, x5 - 2, y3});
            RECT nr{x4 + 1, y3, x5 - 1, y4};
            if (land) Fill(dc, nr, cYellow);
            Text(dc, Ws(note), RECT{nr.left + 2, nr.top, nr.right - 2, nr.bottom}, fNormal_, cInk, DT_CENTER | kBot);
            hit(RECT{x4, y3, x5, bot}, "note");
        } else {
            noteFull(x4, x5);
        }
    }

    Frame(dc, r, RGB(0x22, 0x22, 0x22));
    if (sel) { RECT f = r; InflateRect(&f, 2, 2); Frame(dc, f, cFrame, 2); } // outside the strip, clear of the text
    return kStripH;
}

// The strip bar: clock (click = History), ATIS / wind / QNH / TL (click = METAR), two WTC timers.
namespace {
struct Part {
    std::wstring s;
    COLORREF c;
};
// ↓ arrival ATIS ↑ departure ATIS / wind / QNH / TL
std::vector<Part> WeatherParts(const std::string& metar, const std::string& arr, const std::string& dep,
                               const std::string& atisText, int ta) {
    std::smatch m;
    std::string wind, qnh, tl;
    if (std::regex_search(metar, m, std::regex(R"(\b(\d{3}|VRB)(\d{2,3})(G\d{2,3})?(KT|MPS)\b)"))) {
        wind = m.str(0);
        std::string rest = m.suffix();
        std::smatch v;
        if (std::regex_search(rest, v, std::regex(R"(^\s*(\d{3}V\d{3})\b)"))) wind += " " + v.str(1);
    }
    if (std::regex_search(metar, m, std::regex(R"(\bQ(\d{4})\b)"))) qnh = m.str(1);
    else if (std::regex_search(metar, m, std::regex(R"(\bA(\d{4})\b)"))) qnh = m.str(0);
    std::string up = Up(atisText);
    // Transition level: from the ATIS when it says so, else the lowest level 1000 ft above the TA at this QNH.
    if (std::regex_search(up, m, std::regex(R"(\b(?:TRANSITION LEVEL|TRL|TL)\s*(?:FL\s*)?(\d{2,3})\b)"))) {
        tl = "TL" + m.str(1);
    } else if (!qnh.empty() && qnh[0] != 'A' && ta > 0) {
        double q = atof(qnh.c_str());
        int fl = 10;
        while (fl * 100 + (q - 1013.25) * 27 < ta + 1000) fl += 5;
        tl = "TL" + std::to_string(fl);
    }
    std::vector<Part> parts = {
        {L"\u2193", cUi}, {arr.empty() ? L"\u2014" : Ws(arr), arr.empty() ? cUiMuted : cOrange},
        {L"\u2191", cUi}, {dep.empty() ? L"\u2014" : Ws(dep), dep.empty() ? cUiMuted : cOrange},
        {L"/", cUiMuted}, {wind.empty() ? L"\u2014" : Ws(wind), cUi},
        {L"/", cUiMuted}, {qnh.empty() ? L"\u2014" : Ws(qnh), cUi}};
    if (!tl.empty()) { parts.push_back({L"/", cUiMuted}); parts.push_back({Ws(tl), cUi}); }
    return parts;
}
constexpr int kClockW = 210;  // clock, UTC, HISTORY n
constexpr int kTimersW = 2 * 62;
constexpr int kSetTwrW = 66, kSetW = 66 + 92; // TOWER / APPROACH switch
} // namespace

// Rows the bar needs at this width: the same wrapping as PaintBar.
int StripWindows::BarHeight(Win& w, int width) {
    std::string st = Station();
    Atis atis;
    {
        std::lock_guard<std::mutex> lk(atisMu_);
        if (atis_.count(st)) atis = atis_[st];
    }
    auto parts = WeatherParts(Metar(st), atis.arr, atis.dep, atis.text, transitionAltitude_);
    HDC dc = GetDC(w.hwnd);
    int wxw = 0;
    for (auto& p : parts) wxw += TextWidth(dc, p.s, fBig_) + 8;
    ReleaseDC(w.hwnd, dc);
    int rows = 1, x = 10 + kClockW + 14;
    if (x + wxw > width - 10) { ++rows; x = 10; }
    x += wxw + 6;
    if (x + kTimersW > width - 10) { ++rows; x = 10; }
    x += kTimersW + 8;
    if (x + kSetW > width - 10) ++rows;
    return kTitleH + 8 + rows * 34;
}

void StripWindows::PaintBar(Win& w, HDC dc, RECT rc) {
    w.hits.clear();
    int W = rc.right;
    Fill(dc, rc, cBarBg);
    Fill(dc, RECT{0, 0, W, kTitleH}, cBarTitle);
    w.foldBtn = {W - 26, 2, W - 4, kTitleH - 3};
    Frame(dc, w.foldBtn, RGB(0x5a, 0x66, 0xa0));
    Text(dc, w.folded ? L"□" : L"–", w.foldBtn, fBold_, cUi, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    std::wstring title = L"STRIP BAR";
    if (!controller_.empty()) title += L" · " + Ws(controller_);
    for (auto& a : airportList_) title += L" " + Ws(a);
    Text(dc, title, RECT{8, 0, W - 30, kTitleH}, fTitle_, cUi, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (w.folded) { Frame(dc, rc, RGB(0x0d, 0x11, 0x18)); return; }

    int y = kTitleH + 6, rowH = 34, x = 10;
    // Clock, UTC, HISTORY n
    SYSTEMTIME t;
    GetSystemTime(&t);
    wchar_t clock[16];
    swprintf(clock, 16, L"%02d:%02d:%02d", t.wHour, t.wMinute, t.wSecond);
    int cw = TextWidth(dc, clock, fClock_);
    Text(dc, clock, RECT{x, y, x + cw, y + 30}, fClock_, cUi);
    x += cw + 6;
    Text(dc, L"UTC", RECT{x, y + 10, x + 30, y + 28}, fTiny_, cUiMuted);
    x += TextWidth(dc, L"UTC", fTiny_) + 8;
    int hist = 0;
    for (auto& kv : strips_) hist += Str(kv.second, "history").empty() ? 0 : 1;
    std::wstring hs = L"HISTORY " + std::to_wstring(hist);
    int hw = TextWidth(dc, hs, fTiny_) + 10;
    Fill(dc, RECT{x, y + 8, x + hw, y + 24}, cUiMuted);
    Text(dc, hs, RECT{x, y + 8, x + hw, y + 24}, fTiny_, cBarBg, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    x += hw;
    w.hits.push_back({RECT{10, y, x, y + 30}, "", "clock"});
    x = std::max(x, 10 + kClockW) + 14;

    // Weather: ↓ arrival ATIS ↑ departure ATIS / wind / QNH / TL
    std::string st = Station();
    std::string metar = Metar(st);
    Atis atis;
    {
        std::lock_guard<std::mutex> lk(atisMu_);
        if (atis_.count(st)) atis = atis_[st];
    }
    auto parts = WeatherParts(metar, atis.arr, atis.dep, atis.text, transitionAltitude_);
    int wxw = 0;
    for (auto& p : parts) wxw += TextWidth(dc, p.s, fBig_) + 8;
    if (x + wxw > W - 10) { x = 10; y += rowH; }
    int wx0 = x;
    for (auto& p : parts) {
        int pw = TextWidth(dc, p.s, fBig_);
        Text(dc, p.s, RECT{x, y + 2, x + pw + 2, y + 30}, fBig_, p.c);
        x += pw + 8;
    }
    w.hits.push_back({RECT{wx0, y, x, y + 30}, "", "wx"});
    x += 6;

    // WTC timers
    if (x + kTimersW > W - 10) { x = 10; y += rowH; }
    ULONGLONG now = GetTickCount64();
    for (int i = 0; i < 2; ++i) {
        Timer& tm = wtc_[i];
        if (tm.end && now >= tm.end) { tm.end = 0; tm.go = true; }
        RECT b{x, y + 1, x + 58, y + 30};
        bool blink = (now / 500) % 2 == 0;
        Fill(dc, b, tm.go ? (blink ? cGo : cGoDark) : cTimerBg);
        Frame(dc, b, tm.go ? cGo : tm.end ? cOrange : cTimerLine);
        std::wstring txt = L"--";
        if (tm.go) txt = L"GO!";
        else if (tm.end) {
            int left = (int)((tm.end - now + 999) / 1000);
            wchar_t buf[16];
            swprintf(buf, 16, L"%d:%02d", left / 60, left % 60);
            txt = buf;
        }
        Text(dc, txt, b, fBig_, tm.go ? RGB(0x0b, 0x1a, 0x10) : tm.end ? cOrange : cUi,
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        w.hits.push_back({b, "", i == 0 ? "wtc0" : "wtc1"});
        x += 62;
    }
    // Strip set: TOWER / APPROACH
    x += 8;
    if (x + kSetW > W - 10) { x = 10; y += rowH; }
    {
        RECT all{x, y + 1, x + kSetW, y + 30}, tw{x, y + 1, x + kSetTwrW, y + 30}, ap{x + kSetTwrW, y + 1, x + kSetW, y + 30};
        Fill(dc, all, cTimerBg);
        Fill(dc, set_ == "app" ? ap : tw, cHead);
        Frame(dc, all, cTimerLine);
        VLine(dc, x + kSetTwrW, y + 1, y + 30, cTimerLine);
        Text(dc, L"TOWER", tw, fSmall_, set_ == "app" ? cUiMuted : cInk, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        Text(dc, L"APPROACH", ap, fSmall_, set_ == "app" ? cInk : cUiMuted, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        w.hits.push_back({tw, "", "set_twr"});
        w.hits.push_back({ap, "", "set_app"});
    }
    for (int i = 0; i < 2; ++i) // resize marks on the right edge
        Fill(dc, RECT{W - 4, rc.bottom / 2 - 8 + i * 6, W - 2, rc.bottom / 2 - 4 + i * 6}, cTimerLine);
    Frame(dc, rc, RGB(0x0d, 0x11, 0x18));
}

// The Approach set adds a column (and a wider time box for arrivals), so its bays need more room for
// the callsign column to keep the same minimum as in the Tower set.
int StripWindows::MinWidth(const Win& w) const {
    if (w.id == "bar") return kBarMinW;
    if (set_ != "app") return kBayMinW;
    if (w.id == "arr") return kBayMinW + (kAppArrTime - kTimeArr) + kAppCol5;
    if (w.id == "dep") return kBayMinW + (kAppArrTime - kTime) + std::max(kNote, gStsMin ? gStsMin : 80);
    return kBayMinW;
}

void StripWindows::FitToSet() {
    for (auto& p : wins_) {
        Win& w = *p;
        if (!w.hwnd) continue;
        RECT r;
        GetWindowRect(w.hwnd, &r);
        int need = MinWidth(w);
        if (r.right - r.left < need)
            SetWindowPos(w.hwnd, nullptr, 0, 0, need, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

// ===========================================================================
// Mouse and window messages

LRESULT StripWindows::BayProc(Win& w, UINT msg, WPARAM wp, LPARAM lp) {
    HWND h = w.hwnd;
    bool isBar = w.id == "bar";
    auto hitAt = [&](POINT p) -> Hit {
        for (auto it = w.hits.rbegin(); it != w.hits.rend(); ++it)
            if (In(it->rc, p)) return *it;
        return Hit{};
    };
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE; // EuroScope keeps the keyboard
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, std::max<LONG>(1, rc.right), std::max<LONG>(1, rc.bottom));
        HGDIOBJ old = SelectObject(mem, bmp);
        Paint(w, mem, rc);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_NCHITTEST: {
        POINT p{(short)LOWORD(lp), (short)HIWORD(lp)};
        ScreenToClient(h, &p);
        RECT rc;
        GetClientRect(h, &rc);
        if (In(w.foldBtn, p) || (!isBar && (In(w.sortBtn, p) || In(w.rangeBtn, p) || In(w.standBtn, p)))) return HTCLIENT;
        if (!w.folded) {
            bool l = p.x < kEdge, r = p.x >= rc.right - kEdge;
            bool t = !isBar && p.y < 4, b = !isBar && p.y >= rc.bottom - kEdge;
            if (!isBar && p.x >= rc.right - 14 && p.y >= rc.bottom - 14) return HTBOTTOMRIGHT;
            if (t && l) return HTTOPLEFT;
            if (t && r) return HTTOPRIGHT;
            if (b && l) return HTBOTTOMLEFT;
            if (b && r) return HTBOTTOMRIGHT;
            if (l) return HTLEFT;
            if (r) return HTRIGHT;
            if (t) return HTTOP;
            if (b) return HTBOTTOM;
        } else if (p.x < kEdge || p.x >= rc.right - kEdge) {
            return p.x < kEdge ? HTLEFT : HTRIGHT;
        }
        if (p.y < kTitleH) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_NCLBUTTONDBLCLK:
        if (wp == HTCAPTION) { Fold(w); return 0; }
        break;
    case WM_NCLBUTTONDOWN:
        ClosePopup(false);
        break;
    case WM_GETMINMAXINFO: {
        auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
        mm->ptMinTrackSize.x = MinWidth(w);
        if (w.folded) { mm->ptMinTrackSize.y = mm->ptMaxTrackSize.y = kTitleH; }
        else if (isBar) mm->ptMinTrackSize.y = kTitleH + 8 + 34;
        else mm->ptMinTrackSize.y = 120;
        return 0;
    }
    case WM_SIZE:
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_EXITSIZEMOVE:
        if (isBar && !w.folded) { Tick(); }
        SaveGeometry(w);
        return 0;
    case WM_TIMER:
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_MOUSEWHEEL:
        if (!isBar) {
            w.scroll -= GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA * (kStripH + kGap);
            ClampScroll(w);
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN: {
        ClosePopup(false);
        POINT p{(short)LOWORD(lp), (short)HIWORD(lp)};
        if (In(w.foldBtn, p)) { Fold(w); return 0; }
        if (!isBar && In(w.sortBtn, p)) { SortByTime(BayIdOf(w.id)); Invalidate(); return 0; }
        if (!isBar && In(w.standBtn, p)) { FillStands(); return 0; }
        if (!isBar && In(w.rangeBtn, p)) {
            RECT a = w.rangeBtn;
            MapWindowPoints(h, nullptr, reinterpret_cast<POINT*>(&a), 2);
            PopupRange(a);
            return 0;
        }
        w.press = hitAt(p);
        w.pressPt = p;
        w.pressing = true;
        SetCapture(h);
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (!w.pressing) return 0;
        POINT p{(short)LOWORD(lp), (short)HIWORD(lp)};
        if (!w.dragging && !isBar && !w.press.cs.empty() && abs(p.x - w.pressPt.x) + abs(p.y - w.pressPt.y) > 6) {
            // Start moving the strip within its bay.
            w.dragOrder.clear();
            for (auto& s : BayStrips(BayIdOf(w.id))) w.dragOrder.push_back(Str(s, "callsign"));
            w.dragCs = w.press.cs;
            w.dragging = true;
            if (selected_ != w.press.cs) host_.send({{"type", "select"}, {"id", "es"}, {"callsign", w.press.cs}});
            selected_ = w.press.cs;
            InvalidateRect(h, nullptr, FALSE);   // the other strips in this window turn grey
        }
        if (w.dragging) {
            int idx = (p.y - kTitleH - kPad + w.scroll) / (kStripH + kGap);
            idx = std::max(0, std::min<int>(idx, (int)w.dragOrder.size() - 1));
            auto it = std::find(w.dragOrder.begin(), w.dragOrder.end(), w.dragCs);
            if (it != w.dragOrder.end() && (int)(it - w.dragOrder.begin()) != idx) {
                w.dragOrder.erase(it);
                w.dragOrder.insert(w.dragOrder.begin() + idx, w.dragCs);
                Invalidate();
            }
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (!w.pressing) return 0;
        POINT p{(short)LOWORD(lp), (short)HIWORD(lp)};
        bool wasDrag = w.dragging;
        std::vector<std::string> order = w.dragOrder;
        Hit press = w.press;
        w.pressing = w.dragging = false;
        ReleaseCapture();
        if (wasDrag) {
            std::string bay = BayIdOf(w.id);
            order_[bay] = order;
            host_.send({{"type", "reorder"}, {"id", "es"}, {"bay", bay}, {"callsigns", order}});
            Invalidate();
        } else {
            Hit now = hitAt(p);
            if (now.field == press.field && now.cs == press.cs && !now.field.empty()) {
                POINT sp = p;
                ClientToScreen(h, &sp);
                RECT a = now.rc;
                MapWindowPoints(h, nullptr, reinterpret_cast<POINT*>(&a), 2);
                Hit screenHit = now;
                screenHit.rc = a;
                OnClick(w, screenHit, sp);
            }
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (w.pressing && (HWND)lp != h) { w.pressing = w.dragging = false; Invalidate(); }
        return 0;
    case WM_RBUTTONUP: {
        ClosePopup(false);
        POINT p{(short)LOWORD(lp), (short)HIWORD(lp)};
        if (!isBar && w.id != "oth" && In(w.sortBtn, p)) { // automatic sorting on / off
            std::string bay = BayIdOf(w.id);
            AutoSort(); // loads the saved setting first
            if (!autoSort_.erase(bay)) autoSort_.insert(bay);
            std::string v;
            for (auto& b : autoSort_) v += (v.empty() ? "" : " ") + b;
            host_.save("autoSort", v);
            AutoSort();
            Invalidate();
            return 0;
        }
        Hit hh = hitAt(p);
        if (!hh.cs.empty()) {
            POINT sp = p;
            ClientToScreen(h, &sp);
            RECT a = hh.rc;
            MapWindowPoints(h, nullptr, reinterpret_cast<POINT*>(&a), 2);
            hh.rc = a;
            OnRightClick(w, hh, sp);
        }
        return 0;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void StripWindows::OnClick(Win& w, const Hit& hit, POINT) {
    RECT a = hit.rc;
    if (hit.field == "clock") return PopupHistory(a);
    if (hit.field == "wx") return PopupWeather(a);
    if (hit.field == "wtc0" || hit.field == "wtc1") {
        int i = hit.field == "wtc0" ? 0 : 1;
        if (wtc_[i].go) { wtc_[i] = Timer{}; Invalidate(); return; }
        return PopupWtc(i, a);
    }
    if (hit.field == "set_twr" || hit.field == "set_app") {
        set_ = hit.field == "set_app" ? "app" : "twr";
        setPicked_ = true;
        FitToSet();
        Invalidate();
        return;
    }
    if (hit.cs.empty()) return;
    if (selected_ != hit.cs) host_.send({{"type", "select"}, {"id", "es"}, {"callsign", hit.cs}}); // ASEL in EuroScope
    selected_ = hit.cs;
    Invalidate();
    json* s = Find(hit.cs);
    if (!s) return;
    std::string kind = Str(*s, "kind");
    const std::string& f = hit.field;
    if (f == "grip") {
        if (kind == "dep" || (kind != "arr" && kind != "over")) Edit(hit.cs, {{"clearance", !Bool(*s, "clearance")}});
        else if (indent_.count(hit.cs)) indent_.erase(hit.cs);
        else indent_.insert(hit.cs);
        Invalidate();
    } else if (f == "et") PopupEt(hit.cs, 0, -1, a);
    else if (f == "faf") PopupEt(hit.cs, 0, -1, a, true);
    else if (f == "info") PopupInfo(hit.cs, a);
    else if (f == "ssr") PopupSsr(hit.cs, a);
    else if (f == "cfl") PopupCfl(hit.cs, a);
    else if (f == "entry") PopupPoints(hit.cs, false, a);
    else if (f == "exit") PopupPoints(hit.cs, true, a);
    else if (f == "xfl") PopupXfl(hit.cs, a);
    else if (f == "efl") PopupXfl(hit.cs, a, true);
    else if (f == "fp") host_.openFlightPlan(hit.cs);
    else if (f == "rwy") PopupRunway(hit.cs, "", a);
    else if (f == "note") PopupNote(hit.cs, a);
    else if (f == "sts") PopupSts(hit.cs, a);
    else if (f == "stand") host_.send({{"type", "standAuto"}, {"id", "es"}, {"callsign", hit.cs}}); // Ground Radar
    (void)w;
}

void StripWindows::OnRightClick(Win&, const Hit& hit, POINT) {
    if (selected_ != hit.cs) host_.send({{"type", "select"}, {"id", "es"}, {"callsign", hit.cs}});
    selected_ = hit.cs;
    Invalidate();
    if (hit.field == "stand") return PopupStand(hit.cs, hit.rc); // pick a stand by hand
    if (hit.field == "faf") { faf_.erase(hit.cs); Invalidate(); return; } // back to the STAR's last point
    if (hit.field == "et") { et_.erase(hit.cs); Invalidate(); return; }   // no ET
    PopupControl(hit.cs, hit.rc);
}

// ===========================================================================
// Popups

void StripWindows::LayoutPopup(HDC dc, int& height) {
    const int m = 8, gap = 3, bh = 26, W = pop_.width;
    int y = m + 18; // title
    if (pop_.edit) y += 30;
    popHeadH_ = y - 3;
    int rowH = bh; // tallest button in the current row (buttons with a second line are taller)
    int col = 0, colW = (W - 2 * m - (pop_.cols - 1) * gap) / std::max(1, pop_.cols);
    for (size_t idx = 0; idx < pop_.items.size(); ++idx) {
        auto& it = pop_.items[idx];
        it.fixed = pop_.scrollFrom >= 0 && (int)idx < pop_.scrollFrom;
        bool full = it.id == 0 || it.wide;
        if ((full || (int)idx == pop_.scrollFrom) && col > 0) { col = 0; y += rowH + gap; rowH = bh; }
        if ((int)idx == pop_.scrollFrom) popHeadH_ = y; // the list scrolls below this line
        if (it.id == 0) {
            RECT calc{m, 0, W - m, 0};
            SelectObject(dc, fBold_);
            DrawTextW(dc, it.label.c_str(), (int)it.label.size(), &calc, DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
            int th = std::max<int>(16, calc.bottom) + 4;
            it.rc = {m, y + 2, W - m, y + 2 + th};
            y += th + 4;
            continue;
        }
        int h = it.sub.empty() ? (it.big ? bh + 12 : bh) : bh + 14;
        if (full) {
            it.rc = {m, y, W - m, y + h};
            y += h + gap;
            continue;
        }
        int x = m + col * (colW + gap);
        it.rc = {x, y, x + colW, y + h};
        rowH = std::max(rowH, h);
        if (++col == pop_.cols) { col = 0; y += rowH + gap; rowH = bh; }
    }
    if (col > 0) y += rowH + gap;
    height = y + m - gap;
}

void StripWindows::OpenPopup(PopSpec spec, RECT a) {
    ClosePopup(false);
    pop_ = std::move(spec);
    popHover_ = -1;
    popScroll_ = 0;
    HDC dc = GetDC(nullptr);
    // Make the popup wide enough that every button shows its whole label (long STAR / SID names).
    {
        const int m = 8, gap = 3, pad = 12;
        int need = 0;
        for (auto& it : pop_.items)
            if (it.id != 0 && !it.wide) need = std::max(need, TextWidth(dc, it.label, fBold_) + pad);
        int cols = std::max(1, pop_.cols);
        pop_.width = std::max(pop_.width, 2 * m + cols * need + (cols - 1) * gap);
    }
    int h = 0;
    LayoutPopup(dc, h);
    ReleaseDC(nullptr, dc);

    // Below the field, kept on its monitor (above the field when there is no room below).
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromRect(&a, MONITOR_DEFAULTTONEAREST), &mi);
    RECT wa = mi.rcWork;
    // Long lists (STARs, SIDs, stands): at most 520 px tall, the rest scrolls with the mouse wheel.
    popContentH_ = h;
    if (pop_.scrollFrom >= 0 && pop_.scrollH > 0) h = std::min(h, popHeadH_ + pop_.scrollH + 8);
    h = std::min<int>(h, std::min<int>(520, wa.bottom - wa.top - 8));
    if (pop_.scrollTo >= 0 && pop_.scrollTo < (int)pop_.items.size()) { // open with that item in the middle
        const RECT& t = pop_.items[pop_.scrollTo].rc;
        int view = h - popHeadH_;
        popScroll_ = std::max(0, std::min<int>(t.top - popHeadH_ - (view - (t.bottom - t.top)) / 2, popContentH_ - h));
    }
    int x = std::max<int>(wa.left + 4, std::min<int>(a.left, wa.right - pop_.width - 4));
    int y = a.bottom + 4;
    if (y + h > wa.bottom - 4) y = std::max<int>(wa.top + 4, a.top - 4 - h);

    popup_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kPopClass, L"", WS_POPUP, x, y, pop_.width, h, esMain_,
                             nullptr, Instance(), this);
    if (pop_.edit) {
        popEdit_ = CreateWindowExW(0, L"EDIT", pop_.editText.c_str(),
                                   WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL | ES_UPPERCASE, 8, 8 + 18,
                                   pop_.width - 16, 24, popup_, nullptr, Instance(), nullptr);
        SendMessageW(popEdit_, WM_SETFONT, (WPARAM)fBold_, TRUE);
        SendMessageW(popEdit_, EM_LIMITTEXT, pop_.editMax, 0);
        SetWindowLongPtrW(popEdit_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        editOrig_ = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(popEdit_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(EditTrampoline)));
    }
    ShowWindow(popup_, SW_SHOW);
    SetForegroundWindow(popup_);
    if (popEdit_) {
        SetFocus(popEdit_);
        SendMessageW(popEdit_, EM_SETSEL, 0, -1);
    } else {
        SetFocus(popup_);
    }
}

void StripWindows::ClosePopup(bool giveBackFocus) {
    if (!popup_) return;
    HWND h = popup_;
    popup_ = nullptr;
    popEdit_ = nullptr;
    SetWindowLongPtrW(h, GWLP_USERDATA, 0);
    DestroyWindow(h);
    if (giveBackFocus && esMain_) SetForegroundWindow(esMain_);
}

void StripWindows::Pick(int id) {
    std::string text;
    if (popEdit_) {
        wchar_t buf[128] = {};
        GetWindowTextW(popEdit_, buf, 128);
        text = TrimS(Up(A(buf)));
    }
    auto cb = pop_.onPick;
    ClosePopup(true);
    if (cb) cb(id, text);
    Invalidate();
}

LRESULT StripWindows::EditProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && wp == VK_RETURN) { Pick(kOk); return 0; }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) { ClosePopup(true); return 0; }
    if (msg == WM_CHAR && (wp == '\r' || wp == 27)) return 0;
    if (msg == WM_MOUSEWHEEL && popup_) return SendMessageW(popup_, msg, wp, lp); // scroll the list
    return CallWindowProcW(editOrig_, h, msg, wp, lp);
}

void StripWindows::ScrollPopup(int dy) {
    if (!popup_) return;
    RECT rc;
    GetClientRect(popup_, &rc);
    int s = std::max<int>(0, std::min<int>(popScroll_ + dy, popContentH_ - rc.bottom));
    if (s == popScroll_) return;
    popScroll_ = s;
    popHover_ = -1;
    InvalidateRect(popup_, nullptr, FALSE);
}

LRESULT StripWindows::PopupProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ old = SelectObject(mem, bmp);
        Fill(mem, rc, cHead);
        Frame(mem, rc, cInk, 2);
        Text(mem, pop_.title, RECT{8, 4, rc.right - 8, 22}, fTitle_, cInk, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        for (int pass = 0; pass < 2; ++pass) {
        // Pass 0: what stays put (above a scrolling list); pass 1: the rest, clipped below the head.
        if (pass == 1) IntersectClipRect(mem, 2, popHeadH_, rc.right - 2, rc.bottom - 2);
        for (size_t i = 0; i < pop_.items.size(); ++i) {
            auto& it0 = pop_.items[i];
            if (it0.fixed != (pass == 0)) continue;
            PopItem it = it0;
            it.rc = PopRc(it0);
            if (!it.fixed && (it.rc.bottom < popHeadH_ || it.rc.top > rc.bottom)) continue; // scrolled out of view
            if (it.id == 0) {
                Text(mem, it.label, it.rc, fBold_, cInk, DT_LEFT | DT_WORDBREAK);
                continue;
            }
            COLORREF bg = (int)i == popHover_ ? RGB(0xff, 0xff, 0xff) : it.bg != CLR_INVALID ? it.bg : it.cur ? pop_.accent : cBtn;
            Fill(mem, it.rc, bg);
            Frame(mem, it.rc, cBtnLine);
            if (it.sub.empty()) {
                Text(mem, it.label, it.rc, it.big ? fRwy_ : fBold_, cInk, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            } else {
                Text(mem, it.label, RECT{it.rc.left + 6, it.rc.top + 3, it.rc.right - 4, it.rc.top + 21}, fBold_, cInk,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                Text(mem, it.sub, RECT{it.rc.left + 6, it.rc.top + 21, it.rc.right - 4, it.rc.bottom - 2}, fTiny_, cMuted,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            }
        }
        }
        SelectClipRgn(mem, nullptr);
        if (popContentH_ > rc.bottom) { // scroll bar: where the visible part sits in the whole list
            int track = rc.bottom - popHeadH_ - 4, range = popContentH_ - rc.bottom;
            int th = std::max<int>(24, track * (rc.bottom - popHeadH_) / std::max<int>(1, popContentH_ - popHeadH_));
            int ty = popHeadH_ + (track - th) * popScroll_ / std::max<int>(1, range);
            Fill(mem, RECT{rc.right - 7, ty, rc.right - 3, ty + th}, cMuted);
        }
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT p{(short)LOWORD(lp), (short)HIWORD(lp)};
        int hov = -1;
        for (size_t i = 0; i < pop_.items.size(); ++i)
            if (pop_.items[i].id && (pop_.items[i].fixed || p.y >= popHeadH_) && In(PopRc(pop_.items[i]), p)) hov = (int)i;
        if (hov != popHover_) { popHover_ = hov; InvalidateRect(h, nullptr, FALSE); }
        return 0;
    }
    case WM_LBUTTONUP: {
        POINT p{(short)LOWORD(lp), (short)HIWORD(lp)};
        bool anyButton = false;
        for (auto& it : pop_.items) {
            if (!it.id) continue;
            anyButton = true;
            if ((it.fixed || p.y >= popHeadH_) && In(PopRc(it), p)) { Pick(it.id); return 0; }
        }
        if (!anyButton) ClosePopup(true); // text only (info, weather): a click closes it
        return 0;
    }
    case WM_MOUSEWHEEL:
        ScrollPopup(-GET_WHEEL_DELTA_WPARAM(wp) * 60 / WHEEL_DELTA);
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) ClosePopup(true);
        if (wp == VK_DOWN || wp == VK_NEXT) ScrollPopup(wp == VK_NEXT ? 200 : 40);
        if (wp == VK_UP || wp == VK_PRIOR) ScrollPopup(wp == VK_PRIOR ? -200 : -40);
        return 0;
    case WM_ACTIVATE:
        // Clicked somewhere else (EuroScope or another program): close.
        if (LOWORD(wp) == WA_INACTIVE && h == popup_) PostMessageW(h, WM_CLOSE, 0, 0);
        return 0;
    case WM_CLOSE:
        if (h == popup_) ClosePopup(false);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void StripWindows::PopupCfl(const std::string& cs, RECT a) {
    json* s = Find(cs);
    if (!s) return;
    PopSpec p;
    p.title = Ws(cs) + L" · CLEARED LEVEL";
    p.cols = 3;
    p.width = 220;
    auto levels = CflChoices();
    int cur = Int(*s, "cfl");
    std::string kind = Str(*s, "kind");
    bool over = kind == "over";
    // Approach set: arrivals get one APP button (cleared for the approach) instead of INITIAL CLIMB,
    // and every pick goes through the plugin's coordination rules.
    bool app = set_ == "app" && !over, appArr = app && kind == "arr";
    if (app && !Tracked(cs, L"cleared level")) return;
    auto label = [](int ft) { std::string l = AppLevel(ft); return l.empty() ? std::wstring(L"NONE") : Ws(l); }; // 050, 120
    if (appArr) {
        p.items.push_back({0, L"APPROACH"});
        PopItem it;
        it.id = 2000;
        it.label = L"APP";
        it.big = true;
        it.cur = cur == 1;
        p.items.push_back(it);
    }
    // INITIAL CLIMB: three large quick picks (not for OTHERS). Then every level in a scrolling
    // list, highest on top, like EuroScope's own; it opens on the current level (else 050).
    if (!over && !appArr) {
        p.items.push_back({0, L"INITIAL CLIMB"});
        for (int i = 0; i < 3; ++i) {
            PopItem it;
            it.id = 1000 + i;
            it.label = label(kInitialClimb[i]);
            it.big = true;
            it.cur = kInitialClimb[i] == cur;
            p.items.push_back(it);
        }
    }
    p.items.push_back({0, over || appArr ? L"LEVEL" : L"ANY LEVEL"});
    p.scrollFrom = (int)p.items.size();
    p.scrollH = 7 * 29;
    for (int i = (int)levels.size() - 1; i >= 0; --i) {
        PopItem it;
        it.id = 100 + i;
        it.label = label(levels[i]);
        it.wide = true;
        it.cur = levels[i] == cur;
        if (it.cur || (p.scrollTo < 0 && levels[i] == 5000)) p.scrollTo = (int)p.items.size();
        if (it.cur) p.scrollTo = (int)p.items.size();
        p.items.push_back(it);
    }
    p.onPick = [this, cs, levels, app](int id, const std::string&) {
        int lvl = id == 2000 ? 1 : id >= 1000 && id < 1003 ? kInitialClimb[id - 1000]
                : id >= 100 && id < 100 + (int)levels.size() ? levels[id - 100] : -1;
        if (lvl < 0) return;
        if (app) Coord(cs, "cfl", "", lvl);
        else Edit(cs, {{"cfl", lvl}});
    };
    OpenPopup(std::move(p), a);
}

bool StripWindows::Tracked(const std::string& cs, const wchar_t* what) {
    json* s = Find(cs);
    std::string t = s ? Str(*s, "tracking") : "";
    if (t == "me" || t == "other") return true;
    host_.say(cs + " is not tracked by anyone, so the " + A(what) + " cannot be changed.");
    return false;
}

void StripWindows::Coord(const std::string& cs, const char* what, const std::string& point, int alt) {
    host_.send({{"type", "coord"}, {"id", "es"}, {"callsign", cs}, {"what", what}, {"point", point}, {"alt", alt}});
}

// Approach set: the route's points still ahead, with EuroScope's time over each. Entry point
// (arrivals) or exit point (departures); the plugin decides whether the pick is set at once or
// requested from another controller.
void StripWindows::PopupPoints(const std::string& cs, bool exit, RECT a) {
    json* s = Find(cs);
    if (!s || !Tracked(cs, exit ? L"exit point" : L"entry point")) return;
    std::string cur = Str(*s, exit ? "exitPoint" : "entryPoint");
    std::vector<std::string> names;
    PopSpec p;
    p.title = Ws(cs) + (exit ? L" · EXIT POINT" : L" · ENTRY POINT");
    p.cols = 1;
    p.width = 240;
    p.accent = exit ? cOrange : cCyan;
    if (s->contains("points") && (*s)["points"].is_array())
        for (auto& q : (*s)["points"]) {
            if (!q.is_array() || q.size() < 3 || !q[0].is_string()) continue;
            PopItem it;
            it.id = 100 + (int)names.size();
            it.label = Ws(q[0].get<std::string>());
            std::string t = q[1].is_string() ? q[1].get<std::string>() : "";
            bool in = q[2].is_boolean() && q[2].get<bool>();
            it.sub = Ws(t) + (exit ? (in ? L"  in your sector" : L"  beyond your sector") : L"");
            it.cur = q[0].get<std::string>() == cur;
            names.push_back(q[0].get<std::string>());
            p.items.push_back(it);
        }
    if (names.empty()) p.items.push_back({0, L"EuroScope gives no route points for this flight."});
    p.onPick = [this, cs, names, exit, cur](int id, const std::string&) {
        if (id < 100 || id >= 100 + (int)names.size() || names[id - 100] == cur) return;
        Coord(cs, exit ? "exit" : "entry", names[id - 100], 0);
    };
    OpenPopup(std::move(p), a);
}

// Approach set, departures: the exit level. Any change is a request to the next controller
// (or to the controller who tracks the flight).
void StripWindows::PopupXfl(const std::string& cs, RECT a, bool entry) {
    json* s = Find(cs);
    if (!s || !Tracked(cs, entry ? L"entry level" : L"exit level")) return;
    int cur = Int(*s, entry ? "efl" : "xfl");
    auto levels = CflChoices();
    PopSpec p;
    p.title = Ws(cs) + (entry ? L" · ENTRY LEVEL" : L" · EXIT LEVEL");
    p.cols = 1;
    p.width = 220;
    p.items.push_back({0, L"LEVEL"});
    p.scrollFrom = 1;
    p.scrollH = 7 * 29;
    for (int i = (int)levels.size() - 1; i >= 1; --i) {
        PopItem it;
        it.id = 100 + i;
        it.label = Ws(Level3(levels[i]));
        it.wide = true;
        it.cur = levels[i] == cur;
        if (it.cur || (p.scrollTo < 0 && levels[i] == (entry ? 10000 : 12000))) p.scrollTo = (int)p.items.size();
        if (it.cur) p.scrollTo = (int)p.items.size();
        p.items.push_back(it);
    }
    p.onPick = [this, cs, levels, cur, entry](int id, const std::string&) {
        if (id < 101 || id >= 100 + (int)levels.size() || levels[id - 100] == cur) return;
        Coord(cs, entry ? "efl" : "xfl", "", levels[id - 100]);
    };
    OpenPopup(std::move(p), a);
}

void StripWindows::PopupRunway(const std::string& cs, std::string rwy, RECT a) {
    json* s = Find(cs);
    if (!s) return;
    std::string kind = Str(*s, "kind");
    bool arr = kind == "arr", over = kind == "over";
    std::string apt = Up(kind == "dep" || (!arr && !over) ? Str(*s, "adep") : Str(*s, "ades"));
    json ap = airports_.contains(apt) ? airports_[apt] : json::object();
    std::set<std::string> rwySet;
    for (const char* k : {"sids", "stars"})
        if (ap.contains(k) && ap[k].is_array())
            for (auto& p : ap[k]) if (!Str(p, "rwy").empty()) rwySet.insert(Str(p, "rwy"));
    for (const char* k : {"depRwy", "arrRwy"}) if (!Str(ap, k).empty()) rwySet.insert(Str(ap, k));
    std::string curRwy = Str(*s, "rwy");
    if (!curRwy.empty()) rwySet.insert(curRwy);
    if (rwy.empty()) rwy = !curRwy.empty() ? curRwy : Str(ap, arr ? "arrRwy" : "depRwy");
    if (rwy.empty() && !rwySet.empty()) rwy = *rwySet.begin();
    std::vector<std::string> rwys(rwySet.begin(), rwySet.end());
    std::string procKey = arr || over ? "star" : "sid";
    std::string procName = arr || over ? "STAR" : "SID";
    std::vector<std::string> procs;
    if (!over && ap.contains(arr ? "stars" : "sids"))
        for (auto& p : ap[arr ? "stars" : "sids"])
            if (Str(p, "rwy") == rwy) procs.push_back(Str(p, "name"));
    std::sort(procs.begin(), procs.end());
    procs.erase(std::unique(procs.begin(), procs.end()), procs.end());
    // The procedures that fit the flight plan come first, highlighted: a SID ending at the first
    // point of the route, a STAR starting at its last point (NIT2M for ... NIT, XOMBA2M for XOMBA ...).
    std::string fix = RouteFix(*s, arr, procs);
    auto fits = [&](const std::string& name) {
        std::string n = Up(ProcName(name));
        return !fix.empty() && n.size() > fix.size() && n.size() <= fix.size() + 3 && n.compare(0, fix.size(), fix) == 0;
    };
    std::stable_partition(procs.begin(), procs.end(), fits);

    PopSpec p;
    p.title = Ws(cs) + (over ? L" · RUNWAY" : L" · RUNWAY AND " + Ws(procName));
    p.cols = 4;
    p.width = 300;
    p.accent = arr ? cCyan : cOrange;
    p.items.push_back({0, L"RUNWAY"});
    for (size_t i = 0; i < rwys.size(); ++i) {
        PopItem it;
        it.id = 100 + (int)i;
        it.label = Ws(rwys[i]);
        it.cur = rwys[i] == rwy;
        p.items.push_back(it);
    }
    if (over) {
        PopItem it;
        it.id = kLand;
        it.wide = true;
        it.label = L"SET RUNWAY " + Ws(rwy);
        p.items.push_back(it);
    } else {
        p.items.push_back({0, Ws(procName) + L" FOR RUNWAY " + Ws(rwy)});
        std::string curProc = Str(*s, procKey.c_str());
        // "XOMBA2MxILS-Z": XOMBA2M on the button, the approach (ILS-Z) small below it.
        bool anyApp = std::any_of(procs.begin(), procs.end(), [](const std::string& n) { return !ProcApproach(n).empty(); });
        for (size_t i = 0; i < procs.size(); ++i) {
            PopItem it;
            it.id = 200 + (int)i;
            it.label = Ws(ProcName(procs[i]));
            if (fits(procs[i])) it.bg = cFits;
            if (anyApp) it.sub = ProcApproach(procs[i]).empty() ? L" " : Ws(ProcApproach(procs[i]));
            it.cur = rwy == curRwy && Up(procs[i]) == Up(curProc);
            p.items.push_back(it);
        }
        PopItem none;
        none.id = kClear;
        none.label = L"NO " + Ws(procName);
        none.wide = true;
        p.items.push_back(none);
        if (rwy != curRwy) {
            PopItem only;
            only.id = kLand;
            only.label = L"RUNWAY ONLY";
            only.wide = true;
            p.items.push_back(only);
        }
    }
    p.onPick = [this, cs, rwy, rwys, procs, procKey, a](int id, const std::string&) {
        if (id >= 100 && id < 100 + (int)rwys.size()) { PopupRunway(cs, rwys[id - 100], a); return; } // list follows the runway
        json set = {{"rwy", rwy}};
        if (id == kClear) set[procKey] = "";
        else if (id >= 200 && id < 200 + (int)procs.size()) set[procKey] = procs[id - 200];
        Edit(cs, set);
    };
    OpenPopup(std::move(p), a);
}

void StripWindows::PopupNote(const std::string& cs, RECT a) {
    json* s = Find(cs);
    if (!s) return;
    PopSpec p;
    p.title = Ws(cs) + L" · NOTE";
    p.cols = 3;
    p.width = 260;
    p.edit = true;
    p.editText = Ws(Str(*s, "scratch"));
    p.editMax = 30;
    PopItem land;
    land.id = kLand;
    land.label = L"LAND";
    land.bg = cYellow;
    p.items.push_back(land);
    PopItem set;
    set.id = kOk;
    set.label = L"SET";
    p.items.push_back(set);
    PopItem clr;
    clr.id = kClear;
    clr.label = L"CLEAR";
    p.items.push_back(clr);
    p.onPick = [this, cs](int id, const std::string& text) {
        if (id == kOk) Edit(cs, {{"scratch", text}});
        else if (id == kLand) Edit(cs, {{"scratch", "LAND"}});
        else if (id == kClear) Edit(cs, {{"scratch", ""}});
    };
    OpenPopup(std::move(p), a);
}

// How far from my airport arrivals are shown (VATSIM network data and EuroScope).
void StripWindows::PopupRange(RECT a) {
    static const int kRanges[] = {20, 40, 60, 80, 100, 150, 200, 300, 500};
    PopSpec p;
    p.title = L"ARRIVALS WITHIN";
    p.cols = 3;
    p.width = 240;
    p.accent = cCyan;
    for (int i = 0; i < (int)(sizeof(kRanges) / sizeof(kRanges[0])); ++i) {
        PopItem it;
        it.id = 100 + i;
        it.label = std::to_wstring(kRanges[i]) + L" NM";
        it.cur = kRanges[i] == arrivalRange_;
        p.items.push_back(it);
    }
    p.edit = true;
    p.editText = std::to_wstring(arrivalRange_);
    p.editMax = 4;
    PopItem set;
    set.id = kOk;
    set.label = L"SET";
    set.wide = true;
    p.items.push_back(set);
    p.onPick = [this](int id, const std::string& text) {
        int nm = id == kOk ? atoi(text.c_str()) : id >= 100 && id < 109 ? kRanges[id - 100] : 0;
        if (nm < 5) return;
        arrivalRange_ = nm;
        host_.send({{"type", "arrivalRange"}, {"id", "es"}, {"nm", nm}});
        Invalidate();
    };
    OpenPopup(std::move(p), a);
}

// STAND in the DEPARTURES title bar: the stand of every departure strip that has none yet, the same
// as clicking STAND on each strip. Strips that already have a stand are left alone.
void StripWindows::FillStands() {
    nlohmann::json cs = nlohmann::json::array();
    for (auto& s : BayStrips("departures"))
        if (Str(s, "stand").empty()) cs.push_back(Str(s, "callsign"));
    if (cs.empty()) return;
    host_.send({{"type", "standAll"}, {"id", "es"}, {"callsigns", cs}});
}

// Stands from Ground Radar's stand file for the aerodrome, or typed in.
void StripWindows::PopupStand(const std::string& cs, RECT a) {
    json* s = Find(cs);
    if (!s) return;
    std::string apt = Str(*s, "kind") == "arr" ? Str(*s, "ades") : Str(*s, "adep");
    std::vector<std::string> stands;
    if (airports_.contains(apt) && airports_[apt].contains("stands") && airports_[apt]["stands"].is_array())
        for (auto& v : airports_[apt]["stands"]) {
            if (!v.is_string()) continue;
            std::string st = v.get<std::string>();
            // Free stands only (the plugin says which are given to a flight or have an aircraft on them);
            // the flight's own stand stays in the list.
            bool taken = false;
            if (occupied_.contains(apt) && occupied_[apt].is_array())
                for (auto& o : occupied_[apt]) if (o.is_string() && o.get<std::string>() == st) taken = true;
            if (!taken || st == Str(*s, "stand")) stands.push_back(st);
        }
    PopSpec p;
    p.title = Ws(cs) + L" · STAND";
    p.cols = 5;
    p.width = 320;
    p.edit = true;
    p.editText = Ws(Str(*s, "stand"));
    p.editMax = 8;
    PopItem set;
    set.id = kOk;
    set.label = L"SET";
    p.items.push_back(set);
    PopItem clr;
    clr.id = kClear;
    clr.label = L"CLEAR";
    p.items.push_back(clr);
    for (size_t i = 0; i < stands.size() && i < 200; ++i) {
        PopItem it;
        it.id = 100 + (int)i;
        it.label = Ws(stands[i]);
        it.cur = stands[i] == Str(*s, "stand");
        p.items.push_back(it);
    }
    p.onPick = [this, cs, stands](int id, const std::string& text) {
        if (id == kOk) Edit(cs, {{"stand", text}});
        else if (id == kClear) Edit(cs, {{"stand", ""}});
        else if (id >= 100 && id < 100 + (int)stands.size()) Edit(cs, {{"stand", stands[id - 100]}});
    };
    OpenPopup(std::move(p), a);
}

void StripWindows::PopupSts(const std::string& cs, RECT a) {
    json* s = Find(cs);
    if (!s) return;
    PopSpec p;
    p.title = Ws(cs) + L" · STATUS";
    p.cols = 2;
    p.width = 230;
    std::string cur = Up(Str(*s, "groundState"));
    for (size_t i = 0; i < kGroundStates.size(); ++i) {
        PopItem it;
        it.id = 100 + (int)i;
        it.label = Ws(kGroundStates[i].second);
        it.cur = kGroundStates[i].first == cur;
        p.items.push_back(it);
    }
    p.onPick = [this, cs](int id, const std::string&) {
        if (id >= 100 && id < 100 + (int)kGroundStates.size()) Edit(cs, {{"groundState", kGroundStates[id - 100].first}});
    };
    OpenPopup(std::move(p), a);
}

// ET: an estimated time kept here only (like on the tablet), picked in two steps: 5-minute block, then minute.
// ET, or (faf) a time typed over the STAR's last point, which the strip then shows as FAF.
// Both are kept in the strip windows only.
void StripWindows::PopupEt(const std::string& cs, int page, int pick, RECT a, bool faf) {
    auto& times = faf ? faf_ : et_;
    int base = (UtcMinutes() + 4) / 5 * 5, start = base + page * 60;
    std::string cur = times.count(cs) ? times[cs] : "";
    PopSpec p;
    p.title = Ws(cs) + (faf ? L" · TIME AT FAF (UTC)" : L" · ESTIMATED TIME (UTC)");
    p.cols = 4;
    p.width = 300;
    p.items.push_back({0, pick < 0 ? L"1. PICK THE 5-MINUTE BLOCK" : L"2. PICK THE MINUTE"});
    for (int i = 0; i < 12; ++i) {
        PopItem it;
        it.id = 100 + i;
        it.label = Ws(Hhmm(start + i * 5));
        it.cur = start + i * 5 == pick;
        p.items.push_back(it);
    }
    if (pick >= 0) {
        p.items.push_back({0, L""});
        for (int i = 0; i < 6; ++i) {
            PopItem it;
            it.id = 200 + i;
            it.label = Ws(Hhmm(pick + i));
            it.cur = Hhmm(pick + i) == cur;
            p.items.push_back(it);
        }
    }
    PopItem e, l, c;
    e.id = 10; e.label = L"◀ EARLIER";
    l.id = 11; l.label = L"LATER ▶";
    c.id = kClear; c.label = faf ? L"RESET" : L"CLEAR";
    p.items.push_back({0, L""});
    p.items.push_back(e);
    p.items.push_back(l);
    p.items.push_back(c);
    p.onPick = [this, cs, page, pick, start, a, faf](int id, const std::string&) {
        auto& times = faf ? faf_ : et_;
        if (id == 10 || id == 11) return PopupEt(cs, page + (id == 11 ? 1 : -1), -1, a, faf);
        if (id >= 100 && id < 112) return PopupEt(cs, page, start + (id - 100) * 5, a, faf);
        if (id >= 200 && id < 206) times[cs] = Hhmm(pick + id - 200);
        if (id == kClear) times.erase(cs);
        Invalidate();
    };
    OpenPopup(std::move(p), a);
}

void StripWindows::PopupSsr(const std::string& cs, RECT a) {
    json* s = Find(cs);
    if (!s) return;
    PopSpec p;
    std::string sq = Str(*s, "assignedSquawk");
    p.title = Ws(cs) + L" · SSR " + Ws(sq);
    p.cols = 1;
    p.width = 240;
    PopItem au, ma, vf;
    au.id = 10; au.label = L"AUTO ASSIGN"; au.sub = L"CCAMS picks a free code";
    ma.id = 11; ma.label = L"MANUAL SET"; ma.sub = L"Type a code";
    vf.id = 12; vf.label = L"VFR"; vf.sub = L"Sets 7000";
    p.items = {au, ma, vf};
    p.onPick = [this, cs, a](int id, const std::string&) {
        if (id == 10) host_.send({{"type", "squawk"}, {"id", "es"}, {"callsign", cs}, {"mode", "auto"}});
        else if (id == 12) host_.send({{"type", "squawk"}, {"id", "es"}, {"callsign", cs}, {"mode", "vfr"}});
        else if (id == 11) PopupSsrManual(cs, a);
    };
    OpenPopup(std::move(p), a);
}

void StripWindows::PopupSsrManual(const std::string& cs, RECT a) {
    json* s = Find(cs);
    if (!s) return;
    PopSpec p;
    p.title = Ws(cs) + L" · MANUAL SSR";
    p.cols = 2;
    p.width = 220;
    p.edit = true;
    p.editText = Ws(Str(*s, "assignedSquawk"));
    p.editMax = 4;
    PopItem ok, back;
    ok.id = kOk; ok.label = L"SET";
    back.id = kClear; back.label = L"BACK";
    p.items = {ok, back};
    p.onPick = [this, cs, a](int id, const std::string& text) {
        if (id == kClear) return PopupSsr(cs, a);
        if (text.size() != 4 || text.find_first_not_of("01234567") != std::string::npos) {
            host_.say("Squawk must be four digits from 0 to 7.");
            return PopupSsrManual(cs, a);
        }
        host_.send({{"type", "squawk"}, {"id", "es"}, {"callsign", cs}, {"mode", "manual"}, {"code", text}});
    };
    OpenPopup(std::move(p), a);
}

void StripWindows::PopupControl(const std::string& cs, RECT a) {
    json* s = Find(cs);
    if (!s) return;
    std::string tracking = Str(*s, "tracking"), by = Str(*s, "trackingBy"), hoTo = Str(*s, "handoffTo");
    bool mine = tracking == "me", toMe = Bool(*s, "handoffToMe");
    lastControllers_ = json();
    if (mine) host_.send({{"type", "controllers"}, {"id", "es"}, {"callsign", cs}}); // answered at once
    PopSpec p;
    p.title = Ws(cs) + L" · CONTROL";
    p.cols = 2;
    p.width = 280;
    p.accent = cOrange;
    std::wstring who = mine ? L"Tracked by you" : tracking == "other" ? L"Tracked by " + Ws(by) : L"Not tracked";
    if (!hoTo.empty()) who += L", transfer to " + Ws(hoTo) + L" in progress";
    p.items.push_back({0, who});
    if (toMe) {
        PopItem acc, ref;
        acc.id = 10; acc.label = L"ACCEPT"; acc.cur = true;
        ref.id = 11; ref.label = L"REFUSE";
        p.items.push_back(acc);
        p.items.push_back(ref);
    }
    PopItem tr;
    tr.id = mine ? 13 : 12;
    tr.label = mine ? L"RELEASE" : L"ASSUME";
    tr.wide = true;
    p.items.push_back(tr);
    PopItem fg; // only here and on the tablet: EuroScope is not told
    fg.id = 14;
    fg.label = L"FORGET";
    fg.wide = true;
    p.items.push_back(fg);
    std::vector<std::string> targets;
    auto addList = [&](const char* key, const wchar_t* header, bool next) {
        if (!lastControllers_.contains(key) || !lastControllers_[key].is_array() || lastControllers_[key].empty()) return;
        p.items.push_back({0, header});
        for (auto& c : lastControllers_[key]) {
            if (next && !targets.empty()) break; // next on route: only the first one
            std::string ccs = Str(c, "callsign");
            if (std::find(targets.begin(), targets.end(), ccs) != targets.end()) continue;
            PopItem it;
            it.id = 100 + (int)targets.size();
            it.label = Ws(ccs + "   " + Str(c, "frequency"));
            it.wide = true;
            if (next) it.bg = cCyan;
            targets.push_back(ccs);
            p.items.push_back(it);
        }
    };
    if (mine) {
        addList("next", L"TRANSFER TO · NEXT ON ROUTE", true); // the first controller on the route
        addList("others", L"OTHER CONTROLLERS ONLINE", false);
    }
    p.onPick = [this, cs, targets](int id, const std::string&) {
        const char* t = id == 10 ? "acceptHandoff" : id == 11 ? "refuseHandoff" : id == 12 ? "assume" : id == 13 ? "release" : id == 14 ? "forget" : nullptr;
        if (t) host_.send({{"type", t}, {"id", "es"}, {"callsign", cs}});
        else if (id >= 100 && id < 100 + (int)targets.size())
            host_.send({{"type", "transfer"}, {"id", "es"}, {"callsign", cs}, {"to", targets[id - 100]}});
    };
    OpenPopup(std::move(p), a);
}

void StripWindows::PopupInfo(const std::string& cs, RECT a) {
    lastInfo_ = json::object();
    host_.send({{"type", "info"}, {"id", "es"}, {"callsign", cs}}); // answered at once
    const json& i = lastInfo_;
    static const char* nato[] = {"ALFA", "BRAVO", "CHARLIE", "DELTA", "ECHO", "FOXTROT", "GOLF", "HOTEL", "INDIA",
                                 "JULIETT", "KILO", "LIMA", "MIKE", "NOVEMBER", "OSCAR", "PAPA", "QUEBEC", "ROMEO",
                                 "SIERRA", "TANGO", "UNIFORM", "VICTOR", "WHISKEY", "XRAY", "YANKEE", "ZULU"};
    static const char* digits[] = {"ZERO", "ONE", "TWO", "THREE", "FOUR", "FIVE", "SIX", "SEVEN", "EIGHT", "NINER"};
    std::string ucs = Up(cs), code = Str(i, "airlineCode"), tel = Up(Str(i, "telephony")), spoken;
    std::string rest = ucs;
    if (!tel.empty() && !code.empty() && ucs.rfind(code, 0) == 0) { spoken = tel; rest = ucs.substr(code.size()); }
    for (char c : rest) {
        const char* wd = isdigit((unsigned char)c) ? digits[c - '0'] : isalpha((unsigned char)c) ? nato[c - 'A'] : nullptr;
        if (wd) spoken += (spoken.empty() ? "" : " ") + std::string(wd);
    }
    // "EPGD  GDAŃSK, Poland" with the airport's own name on the line under it.
    auto place = [&](const char* icao, const char* name, const char* city, const char* country) {
        std::wstring n = Ws(Str(i, name)), c = Ws(Str(i, city)), k = Ws(Str(i, country));
        CharUpperBuffW(c.data(), (DWORD)c.size());
        std::wstring s = Ws(Str(i, icao)) + L"  ";
        std::wstring head = !c.empty() ? c : n;
        if (head.empty()) head = L"unknown";
        if (!k.empty()) head += L", " + k;
        s += head;
        if (!c.empty() && !n.empty()) s += L"\n            " + n;
        return s;
    };
    PopSpec p;
    p.title = Ws(cs);
    p.cols = 1;
    p.width = 320;
    p.items.push_back({0, Ws(spoken)});
    p.items.push_back({0, L"FROM  " + place("adep", "adepName", "adepCity", "adepCountry")});
    p.items.push_back({0, L"TO      " + place("ades", "adesName", "adesCity", "adesCountry")});
    if (!Bool(i, "icaoFilesFound")) p.items.push_back({0, L"(ICAO_Airlines.txt not found: .strips icao <folder>)"});
    OpenPopup(std::move(p), a);
}

void StripWindows::PopupHistory(RECT a) {
    std::vector<json> list;
    for (auto& kv : strips_) if (!Str(kv.second, "history").empty()) list.push_back(kv.second);
    std::sort(list.begin(), list.end(), [](const json& x, const json& y) { return Str(x, "history") > Str(y, "history"); });
    PopSpec p;
    p.title = L"HISTORY · RELEASED STRIPS";
    p.cols = 1;
    p.width = 320;
    std::vector<std::string> cs;
    if (list.empty()) p.items.push_back({0, L"No released strips yet."});
    for (auto& s : list) {
        PopItem it;
        it.id = 100 + (int)cs.size();
        it.label = Ws(Str(s, "callsign") + "  " + Str(s, "adep") + " " + Str(s, "ades"));
        it.sub = Ws("Released " + Str(s, "history") + ". Click: back to the bay");
        cs.push_back(Str(s, "callsign"));
        p.items.push_back(it);
    }
    p.onPick = [this, cs](int id, const std::string&) {
        if (id >= 100 && id < 100 + (int)cs.size())
            host_.send({{"type", "restore"}, {"id", "es"}, {"callsign", cs[id - 100]}});
    };
    OpenPopup(std::move(p), a);
}

void StripWindows::PopupWeather(RECT a) {
    std::string st = Station();
    Atis atis;
    {
        std::lock_guard<std::mutex> lk(atisMu_);
        if (atis_.count(st)) atis = atis_[st];
    }
    PopSpec p;
    p.title = Ws(st) + L" · WEATHER";
    p.cols = 1;
    p.width = 480;
    p.items.push_back({0, L"METAR"});
    std::string metar = Metar(st);
    p.items.push_back({0, metar.empty() ? L"No METAR yet." : Ws(metar)});
    p.items.push_back({0, L"ATIS ↑" + (atis.dep.empty() ? L"—" : Ws(atis.dep)) + L" ↓" +
                              (atis.arr.empty() ? L"—" : Ws(atis.arr))});
    p.items.push_back({0, atis.text.empty() ? L"No ATIS online for " + Ws(st) + L"." : Ws(atis.text)});
    OpenPopup(std::move(p), a);
}

void StripWindows::PopupWtc(int i, RECT a) {
    PopSpec p;
    p.title = L"WAKE TURBULENCE TIMER " + std::to_wstring(i + 1);
    p.cols = 4;
    p.width = 300;
    for (int m : {2, 3, 4}) {
        PopItem it;
        it.id = 100 + m;
        it.label = std::to_wstring(m) + L" MIN";
        p.items.push_back(it);
    }
    if (wtc_[i].end) {
        PopItem r;
        r.id = kClear;
        r.label = L"RESET";
        r.bg = RGB(0xe9, 0xb4, 0xb4);
        p.items.push_back(r);
    }
    p.onPick = [this, i](int id, const std::string&) {
        if (id == kClear) wtc_[i] = Timer{};
        else if (id > 100) wtc_[i] = Timer{GetTickCount64() + (ULONGLONG)(id - 100) * 60000, false};
        Invalidate();
    };
    OpenPopup(std::move(p), a);
}

// ===========================================================================
// ATIS letters from the VATSIM network data, once a minute

void StripWindows::AtisLoop() {
    while (!stop_) {
        std::string station;
        {
            std::lock_guard<std::mutex> lk(atisMu_);
            station = atisStation_;
        }
        if (!station.empty()) {
            std::wstring path = L"/metar.php?id=" + std::wstring(station.begin(), station.end());
            std::string metar = TrimS(HttpGet(L"metar.vatsim.net", path.c_str()));
            if (auto nl = metar.find('\n'); nl != std::string::npos) metar = TrimS(metar.substr(0, nl));
            if (metar.size() > 4 && metar.compare(0, 4, station) == 0) {
                std::lock_guard<std::mutex> lk(atisMu_);
                vatsimMetar_[station] = metar;
            }
            std::string body = HttpGet(L"data.vatsim.net", L"/v3/afv-atis-data.json");
            json list = json::parse(body, nullptr, false);
            if (list.is_array()) {
                auto find = [&](const std::string& cs) -> std::pair<std::string, std::string> {
                    for (auto& o : list) {
                        if (!o.is_object() || _stricmp(Str(o, "callsign").c_str(), cs.c_str()) != 0) continue;
                        std::string code = Str(o, "atis_code"), text;
                        if (o.contains("text_atis") && o["text_atis"].is_array())
                            for (auto& l : o["text_atis"]) if (l.is_string()) text += (text.empty() ? "" : " ") + l.get<std::string>();
                        if (!code.empty()) return {code, text};
                    }
                    return {};
                };
                auto single = find(station + "_ATIS");
                auto d = find(station + "_D_ATIS");
                auto ar = find(station + "_A_ATIS");
                if (d.first.empty()) d = single;
                if (ar.first.empty()) ar = !single.first.empty() ? single : d;
                Atis at;
                at.dep = !d.first.empty() ? d.first : ar.first;
                at.arr = ar.first;
                at.text = d.second;
                if (!ar.second.empty() && ar.second != d.second) at.text += (at.text.empty() ? "" : "\n\n") + ar.second;
                std::lock_guard<std::mutex> lk(atisMu_);
                atis_[station] = at;
            }
        }
        std::unique_lock<std::mutex> lk(atisMu_);
        // First look soon after the station is known, then once a minute.
        atisCv_.wait_for(lk, std::chrono::seconds(station.empty() ? 3 : 60), [this] { return stop_.load(); });
    }
}
