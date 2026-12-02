#include "StripsPlugin.h"

#include <ws2tcpip.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <vector>

using namespace EuroScopePlugIn;
using nlohmann::json;

#ifndef ECSTRIPS_VERSION
#define ECSTRIPS_VERSION "dev"
#endif

namespace {

const char* kName = "EC Strips";
const char* kVersion = ECSTRIPS_VERSION;
constexpr uint16_t kTcpPort = 47800;
constexpr uint16_t kUdpPort = 47801;
constexpr int kProtocol = 1;
constexpr UINT WM_STRIPS_INBOX = WM_APP + 42;

StripsPlugin* g_plugin = nullptr;

std::string Upper(std::string s) {
    for (auto& c : s) c = (char)toupper((unsigned char)c);
    return s;
}

std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

std::string Str(const char* s) { return s ? std::string(s) : std::string(); }

std::vector<std::string> Split(const std::string& s) {
    std::vector<std::string> out;
    std::istringstream is(s);
    std::string t;
    while (is >> t) out.push_back(t);
    return out;
}

std::string Join(const std::vector<std::string>& v) {
    std::string out;
    for (auto& t : v) { if (!out.empty()) out += ' '; out += t; }
    return out;
}

// "VOZ2B/24" -> "VOZ2B", "LKPR/24" -> "LKPR"
std::string BeforeSlash(const std::string& t) { return t.substr(0, t.find('/')); }

// This PC's IPv4 addresses on the local network (what to type on the tablet).
std::string LocalAddresses() {
    char host[256] = {};
    if (gethostname(host, sizeof(host)) != 0) return "";
    addrinfo hints{};
    hints.ai_family = AF_INET;
    addrinfo* res = nullptr;
    if (getaddrinfo(host, nullptr, &hints, &res) != 0) return "";
    std::vector<std::string> out;
    for (addrinfo* a = res; a; a = a->ai_next) {
        char buf[INET_ADDRSTRLEN] = {};
        auto* sin = reinterpret_cast<sockaddr_in*>(a->ai_addr);
        if (!inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) continue;
        std::string ip = buf;
        if (ip.rfind("127.", 0) == 0 || ip.rfind("169.254.", 0) == 0) continue;
        if (std::find(out.begin(), out.end(), ip) == out.end()) out.push_back(ip);
    }
    freeaddrinfo(res);
    std::string joined;
    for (auto& ip : out) joined += (joined.empty() ? "" : ", ") + ip;
    return joined;
}

std::string Dump(const json& j) {
    // EuroScope strings are ANSI; replace invalid UTF-8 instead of throwing.
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

// Our layer on each EuroScope radar display. It draws nothing; it is only needed because
// EuroScope's own tag functions (like the clearance flag) are started from a radar screen.
class StripsScreen final : public CRadarScreen {
public:
    void OnRefresh(HDC, int phase) override {
        if (g_plugin) g_plugin->OnScreenRefresh(this, phase);
    }
    void OnAsrContentToBeClosed() override {
        if (g_plugin) g_plugin->ScreenClosed(this);
        delete this;
    }
};

LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_STRIPS_INBOX && g_plugin) {
        g_plugin->DrainInbox();
        return 0;
    }
    if (msg == WM_TIMER && g_plugin) {
        g_plugin->CheckAsel();
        return 0;
    }
    return DefWindowProcA(h, msg, w, l);
}

} // namespace

// ---------------------------------------------------------------------------
// Lifecycle

StripsPlugin::StripsPlugin()
    : CPlugIn(COMPATIBILITY_CODE, kName, kVersion, "Marek", "MIT licence") {
    g_plugin = this;
    feedThread_ = std::thread([this] { FeedLoop(); });

    // A message-only window on EuroScope's main thread. The network thread posts to it,
    // so every EuroScope API call happens on the main thread without waiting for OnTimer.
    WNDCLASSA wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "ECStripsInbox";
    RegisterClassA(&wc);
    hwnd_ = CreateWindowA(wc.lpszClassName, "", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    SetTimer(hwnd_, 1, 250, nullptr);

    if (const char* v = GetDataFromSettings("arrivalRange")) arrivalRangeNm_ = std::max(5, atoi(v));
    if (const char* v = GetDataFromSettings("overflightRange")) overflightRangeNm_ = std::max(0, atoi(v));
    if (const char* v = GetDataFromSettings("airports"))
        for (auto& a : Split(Upper(v))) manualAirports_.insert(a);
    if (const char* v = GetDataFromSettings("ccams")) {
        auto c = Split(v);
        if (c.size() == 2 && atoi(c[1].c_str()) > 0) { ccamsPlugin_ = c[0]; ccamsFunction_ = atoi(c[1].c_str()); }
    }
    if (const char* v = GetDataFromSettings("icaoFolder")) icaoFolder_ = v;
    if (const char* v = GetDataFromSettings("grpFolder")) grpFolder_ = v;
    if (const char* v = GetDataFromSettings("historyDelay")) historyDelaySec_ = std::max(0, atoi(v));
    LoadTokens();
    // Keep the same pair code across EuroScope restarts, so the tablet can reuse it.
    if (const char* v = GetDataFromSettings("pairCode"); v && strlen(v) == 4) pairCode_ = v;
    else NewPairCode();
    RefreshAirports();

    server_ = std::make_unique<WsServer>(kTcpPort, kUdpPort,
        [this](WsServer::Event ev, int client, std::string text) { OnNetwork(ev, client, std::move(text)); });
    std::string err;
    if (server_->Start(err)) {
        Say("Listening on port " + std::to_string(kTcpPort) + ". Pair code: " + pairCode_ +
            ". Type .strips help for commands.");
    } else {
        Say("Could not start: " + err);
    }
    UpdateAnnounce();
}

StripsPlugin::~StripsPlugin() {
    {
        std::lock_guard<std::mutex> lk(feedMu_);
        feedStop_ = true;
    }
    feedCv_.notify_all();
    if (feedThread_.joinable()) feedThread_.join();
    ShowWindows(false);
    if (server_) server_->Stop();
    if (hwnd_) { KillTimer(hwnd_, 1); DestroyWindow(hwnd_); }
    UnregisterClassA("ECStripsInbox", GetModuleHandleA(nullptr));
    g_plugin = nullptr;
}

void StripsPlugin::Say(const std::string& text) {
    DisplayUserMessage("Strips", kName, text.c_str(), true, true, false, false, false);
}

void StripsPlugin::NewPairCode() {
    std::random_device rd;
    pairCode_ = std::to_string(1000 + rd() % 9000);
    SaveDataToSettings("pairCode", "Tablet pair code", pairCode_.c_str());
}

void StripsPlugin::LoadTokens() {
    tokens_.clear();
    if (const char* v = GetDataFromSettings("tokens"))
        for (auto& t : Split(v)) tokens_.insert(t);
}

void StripsPlugin::SaveTokens() {
    std::vector<std::string> v(tokens_.begin(), tokens_.end());
    SaveDataToSettings("tokens", "Paired tablets", Join(v).c_str());
}

void StripsPlugin::UpdateAnnounce() {
    if (!server_) return;
    std::string me = Str(ControllerMyself().GetCallsign());
    json a = {{"type", "announce"}, {"name", "EuroScope " + (me.empty() ? std::string("(offline)") : me)},
              {"port", kTcpPort}, {"version", kProtocol}};
    server_->SetAnnounce(Dump(a));
}

// ---------------------------------------------------------------------------
// Commands typed in EuroScope

bool StripsPlugin::OnCompileCommand(const char* command) {
    auto args = Split(Str(command));
    if (args.empty() || Upper(args[0]) != ".STRIPS") return false;
    std::string sub = args.size() > 1 ? Upper(args[1]) : "HELP";

    if (sub == "CODE") {
        Say("Pair code: " + pairCode_);
    } else if (sub == "UNPAIR") {
        tokens_.clear();
        SaveTokens();
        NewPairCode();
        for (auto& s : sessions_)
            if (s.first != kLocalClient) server_->Close(s.first);
        Say("All tablets unpaired. New pair code: " + pairCode_);
    } else if (sub == "CCAMS") {
        if (args.size() == 4 && atoi(args[3].c_str()) > 0) {
            ccamsPlugin_ = args[2];
            ccamsFunction_ = atoi(args[3].c_str());
            SaveDataToSettings("ccams", "CCAMS plugin name and AUTO ASSIGN function",
                               (ccamsPlugin_ + " " + std::to_string(ccamsFunction_)).c_str());
        }
        Say("AUTO ASSIGN calls plugin \"" + ccamsPlugin_ + "\", function " + std::to_string(ccamsFunction_) +
            ". Change it with .strips ccams <plugin name> <function number>.");
    } else if (sub == "ICAO") {
        if (args.size() > 2) {
            std::string dir = Trim(Str(command).substr(Str(command).find(args[2])));
            icaoFolder_ = dir;
            SaveDataToSettings("icaoFolder", "Folder with ICAO_Airlines.txt", dir.c_str());
        }
        icaoLoaded_ = false;
        LoadIcaoFiles();
        Say(airlines_.empty() ? "ICAO_Airlines.txt not found. Use .strips icao <folder that has it>."
                              : "Loaded " + std::to_string(airlines_.size()) + " airlines and " +
                                    std::to_string(airportNames_.size()) + " aerodromes.");
    } else if (sub == "GRP") {
        if (args.size() > 2) {
            std::string dir = Trim(Str(command).substr(Str(command).find(args[2])));
            grpFolder_ = dir;
            SaveDataToSettings("grpFolder", "Folder with GRpluginStands.txt", dir.c_str());
        }
        standsLoaded_ = false;
        LoadStands();
        Say(standDefs_.empty() ? "GRpluginStands.txt not found. Use .strips grp <folder that has it>."
                               : "Loaded " + std::to_string(standDefs_.size()) + " stands from " + standFile_ + ".");
        Broadcast({{"type", "airports"}, {"data", AirportData()}});
    } else if (sub == "APT") {
        manualAirports_.clear();
        for (size_t i = 2; i < args.size(); ++i) manualAirports_.insert(Upper(args[i]));
        std::vector<std::string> v(manualAirports_.begin(), manualAirports_.end());
        SaveDataToSettings("airports", "Airports shown on the strip board", Join(v).c_str());
        RefreshAirports();
        Say(manualAirports_.empty() ? "Airports now follow active runways."
                                    : "Airports set to " + Join(v) + ".");
        FullScan();
        Broadcast({{"type", "airports"}, {"data", AirportData()}});
    } else if (sub == "RANGE" && args.size() > 2) {
        arrivalRangeNm_ = std::max(5, atoi(args[2].c_str()));
        SaveDataToSettings("arrivalRange", "Arrival range (nm)", std::to_string(arrivalRangeNm_).c_str());
        Say("Arrivals shown within " + std::to_string(arrivalRangeNm_) + " nm.");
        Broadcast({{"type", "arrivalRange"}, {"nm", arrivalRangeNm_}});
    } else if (sub == "HISTORY") {
        if (args.size() > 2) {
            historyDelaySec_ = std::max(0, atoi(args[2].c_str()));
            SaveDataToSettings("historyDelay", "Seconds a released strip waits before History",
                               std::to_string(historyDelaySec_).c_str());
        }
        Say("Released strips move to History after " + std::to_string(historyDelaySec_) +
            " s. Change it with .strips history <seconds>.");
    } else if (sub == "OVER" && args.size() > 2) {
        overflightRangeNm_ = std::max(0, atoi(args[2].c_str()));
        SaveDataToSettings("overflightRange", "Overflight range (nm)", std::to_string(overflightRangeNm_).c_str());
        Say("Overflights shown within " + std::to_string(overflightRangeNm_) + " nm (0 = only flights you track).");
    } else if (sub == "PROCS") {
        // Diagnostics: what the plugin finds in the sector file for each airport.
        for (auto& apt : airports_) {
            int sids = 0, stars = 0, both = 0;
            std::set<std::string> rwys;
            for (auto& p : Procedures()) {
                if (p.apt != apt) continue;
                rwys.insert(p.rwy);
                if (p.sid && p.star) ++both; else if (p.sid) ++sids; else if (p.star) ++stars;
            }
            std::vector<std::string> rv(rwys.begin(), rwys.end());
            Say(apt + ": " + std::to_string(sids) + " SIDs, " + std::to_string(stars) + " STARs, " +
                std::to_string(both) + " unclassified; runways " + (rv.empty() ? "none" : Join(rv)) +
                "; position known: " + (airportPos_.count(apt) ? "yes" : "no"));
        }
        if (airports_.empty()) Say("No airports. Activate a runway or use .strips apt LZIB.");
    } else if (sub == "STATUS") {
        int authed = 0;
        for (auto& s : sessions_) authed += s.second.authed && s.first != kLocalClient ? 1 : 0;
        std::vector<std::string> v(airports_.begin(), airports_.end());
        Say(std::to_string(authed) + " tablet(s) connected. Airports: " + (v.empty() ? "none" : Join(v)) +
            ". Strips: " + std::to_string(lastSent_.size()) + ".");
        std::string ips = LocalAddresses();
        Say("PC address: " + (ips.empty() ? std::string("unknown") : ips) + " (port " + std::to_string(kTcpPort) +
            "). Pair code: " + pairCode_ + ".");
    } else if (sub == "SHOW") {
        ShowWindows(true);
        SaveDataToSettings("windows", "Strip windows shown", "1");
        Say("Strip windows open. Drag a title bar to move, an edge or corner to resize; .strips hide closes them.");
    } else if (sub == "HIDE") {
        ShowWindows(false);
        SaveDataToSettings("windows", "Strip windows shown", "0");
    } else {
        Say(".strips show | .strips hide | .strips code | .strips unpair | .strips apt LKPR LKKV (empty = active runways) | "
            ".strips range 60 | .strips over 30 | .strips ccams CCAMS 871 | .strips history 30 | .strips icao <folder> | .strips status");
    }
    return true;
}

// ---------------------------------------------------------------------------
// Which flights are on the board

void StripsPlugin::RefreshAirports() {
    airports_.clear();
    depRwy_.clear();
    arrRwy_.clear();
    for (CSectorElement el = SectorFileElementSelectFirst(SECTOR_ELEMENT_RUNWAY); el.IsValid();
         el = SectorFileElementSelectNext(el, SECTOR_ELEMENT_RUNWAY)) {
        std::string apt = Upper(Trim(Str(el.GetAirportName()))).substr(0, 4);
        for (int end = 0; end < 2; ++end) {
            std::string rwy = Trim(Str(el.GetRunwayName(end)));
            if (el.IsElementActive(true, end)) { airports_.insert(apt); depRwy_.emplace(apt, rwy); }
            if (el.IsElementActive(false, end)) { airports_.insert(apt); arrRwy_.emplace(apt, rwy); }
        }
    }
    if (!manualAirports_.empty()) airports_ = manualAirports_;

    airportPos_.clear();
    for (CSectorElement el = SectorFileElementSelectFirst(SECTOR_ELEMENT_AIRPORT); el.IsValid();
         el = SectorFileElementSelectNext(el, SECTOR_ELEMENT_AIRPORT)) {
        std::string apt = Upper(Trim(Str(el.GetName()))).substr(0, 4);
        CPosition pos;
        if (airports_.count(apt) && el.GetPosition(&pos, 0)) airportPos_[apt] = pos;
    }
}

void StripsPlugin::OnAirportRunwayActivityChanged() {
    RefreshAirports();
    FullScan();
    Broadcast({{"type", "airports"}, {"data", AirportData()}});
}

bool StripsPlugin::IsMine(CFlightPlan& fp, std::string& kind) {
    if (!fp.IsValid()) return false;
    CFlightPlanData d = fp.GetFlightPlanData();
    std::string adep = Upper(Str(d.GetOrigin())), ades = Upper(Str(d.GetDestination()));

    if (airports_.count(adep)) {
        double from = fp.GetDistanceFromOrigin();
        if (from < departureRangeNm_) { kind = "dep"; return true; }
    }
    if (airports_.count(ades)) {
        double to = fp.GetDistanceToDestination();
        if (to < arrivalRangeNm_) { kind = "arr"; return true; }
    }
    if (fp.GetTrackingControllerIsMe()) { kind = "over"; return true; }
    // Overflights: other traffic within range of one of my airports.
    // IFR: only when it is in, or will enter, my active sectors (EuroScope's sector ownership).
    // When I am not logged in as a controller EuroScope knows no sectors, so the range alone decides.
    // VFR: the range alone decides. EuroScope cannot follow a VFR route,
    // so its sector entry time means nothing for them.
    bool vfr = Upper(Str(d.GetPlanType())) == "V";
    if (!vfr && ControllerMyself().IsController() && fp.GetSectorEntryMinutes() < 0) return false;
    CRadarTarget rt = fp.GetCorrelatedRadarTarget();
    if (rt.IsValid()) {
        CPosition p = rt.GetPosition().GetPosition();
        for (auto& ap : airportPos_)
            if (p.DistanceTo(ap.second) < overflightRangeNm_) { kind = "over"; return true; }
    }
    return false;
}

// All overflights (IFR and VFR) go to the OTHERS bay.
std::string StripsPlugin::BayFor(const std::string& kind) {
    if (kind == "arr") return "arrivals";
    if (kind == "over") return "other";
    return "departures";
}

namespace {
// UTC time "HHMM" a number of minutes from now; "" when minutes < 0 (passed / never).
std::string UtcIn(int minutes) {
    if (minutes < 0) return "";
    SYSTEMTIME t;
    GetSystemTime(&t);
    int m = (t.wHour * 60 + t.wMinute + minutes) % 1440;
    char buf[8];
    snprintf(buf, sizeof(buf), "%02d%02d", m / 60, m % 60);
    return buf;
}
} // namespace

// Entry coordination point and EuroScope's live time over it (UTC HHMM). EuroScope only knows a
// COPN when my sectors define one; otherwise arrivals use the last point of their STAR
// (FF31 for XOMBA2MxILS-Z), where they join the final approach.
std::pair<std::string, std::string> StripsPlugin::CopnOf(CFlightPlan& fp) {
    CFlightPlanExtractedRoute r = fp.GetExtractedRoute();
    int n = r.GetPointsNumber();
    std::string copn = Str(fp.GetEntryCoordinationPointName());
    if (copn.empty()) {
        std::string star = Upper(Str(fp.GetFlightPlanData().GetStarName()));
        // GetPointAirwayName(i) is the airway or STAR from point i-1 to point i.
        for (int i = n - 1; !star.empty() && i >= 1; --i)
            if (Upper(Str(r.GetPointAirwayName(i))) == star) { copn = Str(r.GetPointName(i)); break; }
        if (copn.empty()) return {};
    }
    for (int i = 0; i < n; ++i)
        if (copn == Str(r.GetPointName(i))) return {copn, UtcIn(r.GetPointDistanceInMinutes(i))};
    return {copn, ""};
}

// ETA at the destination. EuroScope's own prediction first; it has none for a flight still on the
// ground, or one it has no radar position for yet. Then: present position and ground speed (from
// EuroScope, else the VATSIM data); on the ground: off-block time (EOBT, or now if later) plus the
// filed en-route time.
std::string StripsPlugin::EtaOf(CFlightPlan& fp) {
    CFlightPlanExtractedRoute r = fp.GetExtractedRoute();
    int n = r.GetPointsNumber();
    if (n > 0) {
        int m = r.GetPointDistanceInMinutes(n - 1);
        if (m >= 0) return UtcIn(m);
    }
    CFlightPlanData d = fp.GetFlightPlanData();
    std::string cs = Str(fp.GetCallsign()), ades = Upper(Str(d.GetDestination()));
    CPosition dest;
    bool haveDest = false;
    if (auto ap = airportPos_.find(ades); ap != airportPos_.end()) { dest = ap->second; haveDest = true; }
    else if (n > 0) { dest = r.GetPointPosition(n - 1); haveDest = true; }

    CPosition pos;
    int gs = 0;
    CRadarTarget rt = fp.GetCorrelatedRadarTarget();
    if (!rt.IsValid()) rt = RadarTargetSelect(cs.c_str());
    if (rt.IsValid()) { pos = rt.GetPosition().GetPosition(); gs = rt.GetPosition().GetReportedGS(); }
    else {
        std::lock_guard<std::mutex> lk(feedMu_);
        auto f = feed_.find(cs);
        if (f != feed_.end()) { pos.m_Latitude = f->second.lat; pos.m_Longitude = f->second.lon; gs = f->second.gs; }
    }
    if (haveDest && gs > 50) return UtcIn((int)(pos.DistanceTo(dest) / gs * 60 + 0.5));

    // Not airborne: EOBT (or now, if that has passed) + EET.
    std::string eobt = Str(d.GetEstimatedDepartureTime());
    int eh = atoi(Str(d.GetEnrouteHours()).c_str()), em = atoi(Str(d.GetEnrouteMinutes()).c_str());
    if (eobt.size() < 4 || eh * 60 + em <= 0) return "";
    SYSTEMTIME t;
    GetSystemTime(&t);
    int now = t.wHour * 60 + t.wMinute, dep = atoi(eobt.substr(0, 2).c_str()) * 60 + atoi(eobt.substr(2, 2).c_str());
    int wait = (dep - now + 1440) % 1440;
    if (wait > 720) wait = 0; // EOBT already passed: off blocks now
    return UtcIn(wait + eh * 60 + em);
}

// ---------------------------------------------------------------------------
// Approach strip set: route points, entry / exit point, exit level, and their coordination
// (EuroScope's COPN / COPX requests). The strip windows show these; tablets ignore them.

// The route's points still ahead, with EuroScope's minutes to each and whether EuroScope predicts
// me as the controller there (its position predictions give one controller per minute ahead).
std::vector<StripsPlugin::RoutePt> StripsPlugin::RoutePoints(CFlightPlan& fp) {
    std::vector<RoutePt> out;
    CFlightPlanExtractedRoute r = fp.GetExtractedRoute();
    CFlightPlanPositionPredictions pred = fp.GetPositionPredictions();
    int pn = pred.GetPointsNumber();
    CController myself = ControllerMyself();
    std::string me = myself.IsController() ? Trim(Str(myself.GetPositionId())) : "";
    for (int i = 0; i < r.GetPointsNumber(); ++i) {
        int m = r.GetPointDistanceInMinutes(i);
        std::string name = Trim(Str(r.GetPointName(i)));
        if (m < 0 || name.empty()) continue;
        RoutePt p;
        p.name = name;
        p.minutes = m;
        p.index = i;
        if (!me.empty() && pn > 0) p.inSector = Trim(Str(pred.GetControllerId(std::min(m, pn - 1)))) == me;
        out.push_back(p);
    }
    return out;
}

// The controller after me: the coordinated next controller, else the first one EuroScope predicts.
std::string StripsPlugin::NextControllerOf(CFlightPlan& fp) {
    std::string c = Trim(Str(fp.GetCoordinatedNextController()));
    if (!c.empty()) return c;
    json next = NextControllers(fp);
    return next.empty() ? std::string() : next[0].value("callsign", "");
}

// "req" while a request of mine waits; "acc" / "ref" for 20 s after it was answered; else "".
// A request of mine, sent from the strips: remembered so the answer can be shown even when EuroScope
// does not keep the ACCEPTED / REFUSED state (it can go straight back to NONE).
void StripsPlugin::CoAsked(const std::string& cs, const std::string& key, const std::string& want) {
    CoWatch& w = coWatch_[cs][key];
    w.askedByMe = true;
    w.want = want;
    w.askedAt = GetTickCount64();
    w.answeredAt = 0;
    w.shown.clear();
}

// Pink while my request waits; then yellow (accepted) or red-orange (refused) for 20 s, whatever
// EuroScope's state does afterwards. cur = EuroScope's present value (point or level) for the key.
std::string StripsPlugin::CoShow(const std::string& cs, const std::string& key, int st, const std::string& cur) {
    CoWatch& w = coWatch_[cs][key];
    ULONGLONG now = GetTickCount64();
    if (st == COORDINATION_STATE_REQUESTED_BY_ME) {
        if (!w.askedByMe) { w.askedByMe = true; w.want.clear(); w.askedAt = now; } // asked from the tag
        w.state = st;
        return "req";
    }
    if (w.askedByMe) {
        // Give EuroScope a few seconds to show the request before reading a NONE as the answer.
        bool seen = w.state == COORDINATION_STATE_REQUESTED_BY_ME;
        if (st == COORDINATION_STATE_ACCEPTED || st == COORDINATION_STATE_MANUAL_ACCEPTED) w.shown = "acc";
        else if (st == COORDINATION_STATE_REFUSED) w.shown = "ref";
        else if (seen || now - w.askedAt > 5000) w.shown = !w.want.empty() && w.want == cur ? "acc" : "ref";
        if (!w.shown.empty()) { w.askedByMe = false; w.answeredAt = now; }
        else if (now - w.askedAt > 10 * 60 * 1000) w.askedByMe = false;
    }
    w.state = st;
    if (w.askedByMe) return "req";
    if (!w.shown.empty() && now - w.answeredAt < 20000) return w.shown;
    return "";
}

void StripsPlugin::AddApproachFields(CFlightPlan& fp, const std::string& kind, json& s) {
    std::string cs = Str(fp.GetCallsign());
    auto pts = RoutePoints(fp);
    auto find = [&](const std::string& name) -> const RoutePt* {
        for (auto& p : pts) if (p.name == name) return &p;
        return nullptr;
    };
    auto timeAt = [&](const std::string& name) { const RoutePt* p = find(name); return p ? UtcIn(p->minutes) : std::string(); };
    json pj = json::array();
    for (auto& p : pts) pj.push_back(json::array({p.name, UtcIn(p.minutes), p.inSector}));
    s["points"] = pj;

    // Entry point: the sector entry (EuroScope's COPN, else the first point in my sector); a
    // direct-to point replaces it when it lies beyond the entry point.
    std::string entry = Trim(Str(fp.GetEntryCoordinationPointName()));
    if (entry.empty()) for (auto& p : pts) if (p.inSector) { entry = p.name; break; }
    std::string dct = Trim(Str(fp.GetControllerAssignedData().GetDirectToPointName()));
    const RoutePt *pe = find(entry), *pd = find(dct);
    if (pd && (!pe || pd->index > pe->index)) entry = dct;
    s["entryPoint"] = entry;
    s["entryPointTime"] = timeAt(entry);

    // Exit point: EuroScope's COPX, or one picked inside my sector; when EuroScope has none, the
    // first point after my sector (departures) or the STAR's last point (arrivals).
    std::string exit = Trim(Str(fp.GetExitCoordinationPointName()));
    if (auto o = exitOverride_.find(cs); o != exitOverride_.end()) {
        if (find(o->second)) exit = o->second;
        else exitOverride_.erase(o); // passed
    }
    if (exit.empty()) {
        if (kind == "arr") {
            std::string star = Upper(Str(fp.GetFlightPlanData().GetStarName()));
            CFlightPlanExtractedRoute r = fp.GetExtractedRoute();
            for (int i = r.GetPointsNumber() - 1; !star.empty() && i >= 1; --i)
                if (Upper(Str(r.GetPointAirwayName(i))) == star) { exit = Str(r.GetPointName(i)); break; }
        } else {
            bool in = false;
            for (auto& p : pts) {
                if (p.inSector) in = true;
                else if (in) { exit = p.name; break; }
            }
            if (exit.empty()) exit = Trim(Str(fp.GetNextFirCopxPointName()));
        }
    }
    s["exitPoint"] = exit;
    s["exitPointTime"] = timeAt(exit);
    s["xfl"] = fp.GetExitCoordinationAltitude();
    s["nextController"] = NextControllerOf(fp);

    s["coEntry"] = CoShow(cs, "entryPt", fp.GetEntryCoordinationPointState(), Upper(Trim(Str(fp.GetEntryCoordinationPointName()))));
    s["coExit"] = CoShow(cs, "exitPt", fp.GetExitCoordinationNameState(), Upper(Trim(Str(fp.GetExitCoordinationPointName()))));
    std::string exitAlt = CoShow(cs, "exitAlt", fp.GetExitCoordinationAltitudeState(), std::to_string(fp.GetExitCoordinationAltitude()));
    std::string entryAlt = CoShow(cs, "entryAlt", fp.GetEntryCoordinationAltitudeState(), std::to_string(fp.GetEntryCoordinationAltitude()));
    auto from = exitAltFrom_.find(cs);
    bool exitForCfl = from != exitAltFrom_.end() && from->second == "cfl";
    auto efrom = entryAltFrom_.find(cs);
    bool entryForEfl = efrom != entryAltFrom_.end() && efrom->second == "efl";
    s["efl"] = fp.GetEntryCoordinationAltitude();
    s["coXfl"] = exitForCfl ? "" : exitAlt;
    s["coEfl"] = entryForEfl ? entryAlt : "";
    s["coCfl"] = exitForCfl ? exitAlt : (kind == "arr" && !entryForEfl ? entryAlt : "");

    // A cleared level asked from another controller: set it once they accept.
    if (auto pc = pendingCfl_.find(cs); pc != pendingCfl_.end()) {
        int alt = pc->second.alt;
        const std::string& res = pc->second.exitSide ? exitAlt : entryAlt;
        if (res == "acc") {
            pendingCfl_.erase(pc);
            if (fp.GetTrackingControllerIsMe()) fp.GetControllerAssignedData().SetClearedAltitude(alt);
            else agreedCfl_[cs] = {alt, fp.GetControllerAssignedData().GetClearedAltitude()};
        } else if (res == "ref" || res.empty() || GetTickCount64() - pc->second.at > 10 * 60 * 1000) {
            pendingCfl_.erase(pc);
        } else {
            s["cflRequested"] = alt;
        }
    }
    // A level agreed while someone else tracks the flight: shown until EuroScope's own cleared
    // level changes, and set in EuroScope once I track it.
    if (auto ag = agreedCfl_.find(cs); ag != agreedCfl_.end()) {
        if (fp.GetControllerAssignedData().GetClearedAltitude() != ag->second.second) agreedCfl_.erase(ag);
        else if (fp.GetTrackingControllerIsMe()) { fp.GetControllerAssignedData().SetClearedAltitude(ag->second.first); agreedCfl_.erase(ag); }
        else s["cfl"] = ag->second.first;
    }
}

// A request from the Approach strips:
//   entry: another controller tracks it -> COPN request to them; I track it -> direct to.
//   exit:  another controller tracks it -> request to them; I track it -> a point in my sector is
//          set at once, a point beyond it is requested from the next controller.
//   cfl:   another controller tracks it -> requested from them; my departure above its exit
//          level -> requested from the next controller; otherwise set at once.
//   xfl:   always a request, to the next controller (or to the one who tracks it).
// Nobody tracks it: nothing happens.
std::string StripsPlugin::Coordinate(CFlightPlan& fp, const json& msg) {
    std::string cs = Str(fp.GetCallsign());
    std::string what = msg.value("what", ""), point = Upper(Trim(msg.value("point", "")));
    int alt = msg.value("alt", 0);
    bool me = fp.GetTrackingControllerIsMe();
    std::string tracker = Trim(Str(fp.GetTrackingControllerCallsign()));
    bool other = !me && !tracker.empty();
    if (!me && !other) return cs + " is not tracked by anyone, so nothing was changed.";
    std::string kind;
    if (!IsMine(fp, kind)) kind = "over";
    json cur;
    AddApproachFields(fp, kind, cur);
    auto ask = [&](const std::string& to, const std::string& pt, int a) -> std::string {
        if (to.empty()) return "No next controller is known for " + cs + ", so nothing was requested.";
        if (pt.empty()) return "No coordination point is known for " + cs + ", so nothing was requested.";
        return fp.InitiateCoordination(to.c_str(), pt.c_str(), a) ? "" : "EuroScope refused the request to " + to + ".";
    };
    // Remembers the request for the colours (pink, then yellow or red-orange) when it was sent.
    auto asked = [&](const std::string& key, const std::string& want, std::string e) {
        if (e.empty()) CoAsked(cs, key, want);
        return e;
    };
    if (what == "entry") {
        if (point.empty()) return "No point picked.";
        if (other) return asked("entryPt", point, ask(tracker, point, 0));
        return fp.GetControllerAssignedData().SetDirectToPointName(point.c_str()) ? "" : "EuroScope refused the direct to " + point + ".";
    }
    if (what == "exit") {
        if (point.empty()) return "No point picked.";
        bool inSector = false;
        for (auto& p : RoutePoints(fp)) if (p.name == point) inSector = p.inSector;
        if (me && inSector) { exitOverride_[cs] = point; return ""; }
        exitOverride_.erase(cs);
        return asked("exitPt", point, ask(other ? tracker : NextControllerOf(fp), point, 0));
    }
    bool dep = kind == "dep";
    std::string exitPt = cur.value("exitPoint", ""), entryPt = cur.value("entryPoint", "");
    if (what == "xfl") {
        if (alt <= 2) return "No level picked.";
        exitAltFrom_[cs] = "xfl";
        return asked("exitAlt", std::to_string(alt), ask(other ? tracker : NextControllerOf(fp), exitPt, alt));
    }
    if (what == "efl") { // arrivals' entry level: agreed with the controller who tracks the flight
        if (alt <= 2) return "No level picked.";
        if (!other) return "You track " + cs + ", so there is nobody to agree its entry level with.";
        entryAltFrom_[cs] = "efl";
        return asked("entryAlt", std::to_string(alt), ask(tracker, entryPt, alt));
    }
    if (what == "cfl") {
        if (alt < 0) return "No level picked.";
        auto request = [&](const std::string& to, bool exitSide) {
            if (alt <= 2) return std::string("APP and ILS can only be set for a flight you track.");
            if (exitSide) exitAltFrom_[cs] = "cfl";
            else entryAltFrom_[cs] = "cfl";
            std::string e = asked(exitSide ? "exitAlt" : "entryAlt", std::to_string(alt), ask(to, exitSide ? exitPt : entryPt, alt));
            if (e.empty()) pendingCfl_[cs] = PendingCfl{alt, exitSide, GetTickCount64()};
            return e;
        };
        if (other) return request(tracker, dep);
        int xfl = fp.GetExitCoordinationAltitude();
        if (dep && alt > 2 && xfl > 0 && alt > xfl) return request(NextControllerOf(fp), true);
        pendingCfl_.erase(cs);
        agreedCfl_.erase(cs);
        return fp.GetControllerAssignedData().SetClearedAltitude(alt) ? "" : "EuroScope refused the cleared level.";
    }
    return "Unknown request " + what + ".";
}

json StripsPlugin::BuildStrip(CFlightPlan& fp, const std::string& kind) {
    CFlightPlanData d = fp.GetFlightPlanData();
    CFlightPlanControllerAssignedData a = fp.GetControllerAssignedData();
    std::string cs = Str(fp.GetCallsign());

    // SSR: the code assigned in EuroScope (shared with every controller over the network),
    // plus what the pilot's transponder is actually squawking.
    std::string squawkNow;
    CRadarTarget rt = fp.GetCorrelatedRadarTarget();
    if (rt.IsValid()) squawkNow = Str(rt.GetPosition().GetSquawk());

    std::string tracking = fp.GetTrackingControllerIsMe() ? "me"
                         : (Str(fp.GetTrackingControllerCallsign()).empty() ? "none" : "other");

    char wake = d.GetAircraftWtc();
    json s = {
        {"callsign", cs},
        {"kind", kind},
        {"bay", BayFor(kind)},
        {"type", Str(d.GetAircraftFPType())},
        {"wake", wake ? std::string(1, wake) : std::string()},
        {"flightRules", Str(d.GetPlanType())},
        {"adep", Str(d.GetOrigin())},
        {"ades", Str(d.GetDestination())},
        {"rwy", kind == "arr" ? Str(d.GetArrivalRwy()) : Str(d.GetDepartureRwy())},
        {"sid", Str(d.GetSidName())},
        {"star", Str(d.GetStarName())},
        {"squawk", squawkNow},
        {"assignedSquawk", Str(a.GetSquawk())},
        {"rfl", fp.GetFinalAltitude()},
        // CFL = EuroScope's temporary altitude (controller assigned data), as in the tag; 0 = none.
        // CFlightPlan::GetClearedAltitude() falls back to the final altitude when there is none.
        {"cfl", fp.GetControllerAssignedData().GetClearedAltitude()},
        {"route", Str(d.GetRoute())},
        {"eobt", Str(d.GetEstimatedDepartureTime())},
        {"scratch", [&] {
            // Without the leading space notes are stored with. Ground Radar passes stands through the
            // scratchpad for a moment ("GRP/S/<stand>"): the strip keeps showing the note meanwhile.
            std::string sp = Trim(Str(a.GetScratchPadString()));
            if (Upper(sp).rfind("GRP/", 0) == 0) return notes_[cs];
            notes_[cs] = sp;
            return sp;
        }()},
        {"stand", stands_.count(cs) ? stands_[cs] : std::string()},
        {"clearance", fp.GetClearenceFlag()},
        {"groundState", GroundStateOf(fp)},
        {"tracking", tracking},
        {"trackingBy", Str(fp.GetTrackingControllerCallsign())},
        {"handoffTo", Str(fp.GetHandoffTargetControllerCallsign())},
        {"handoffToMe", fp.GetState() == FLIGHT_PLAN_STATE_TRANSFER_TO_ME_INITIATED},
        // Live times, recalculated by EuroScope from position, speed and route (UTC HHMM, "" if unknown).
        {"copn", CopnOf(fp).first},
        {"copnTime", CopnOf(fp).second},
        {"eta", EtaOf(fp)},
        {"entryTime", UtcIn(fp.GetSectorEntryMinutes())},
        {"releasedLeft", [&] {
            auto r = released_.find(cs);
            if (r == released_.end()) return 0;
            long long left = (long long)historyDelaySec_ * 1000 - (long long)(GetTickCount64() - r->second.at);
            return (int)std::max(1LL, (left + 999) / 1000);
        }()},
    };
    if (kind != "over") AddApproachFields(fp, kind, s);
    return s;
}

bool StripsPlugin::Connected() { return GetConnectionType() != CONNECTION_TYPE_NO; }

void StripsPlugin::UpdateOne(CFlightPlan fp) {
    if (!fp.IsValid() || !Connected()) return; // disconnected: no strips (OnTimer purges them)
    std::string cs = Str(fp.GetCallsign());
    if (history_.count(cs)) return; // frozen in History until BACK TO BAY
    std::string kind;
    bool mine = IsMine(fp, kind);
    // A flight I tracked that is now someone else's (transfer accepted, or released in EuroScope)
    // goes the same way as a release from the tablet: blue at the bottom of its bay, then History.
    bool meNow = fp.GetTrackingControllerIsMe();
    if (auto wm = wasMine_.find(cs); wm != wasMine_.end() && wm->second && !meNow && mine && kind != "over" &&
                                     !released_.count(cs))
        released_[cs] = Released{GetTickCount64(), true};
    wasMine_[cs] = meNow;
    if (auto r = released_.find(cs); r != released_.end()) {
        // Assumed again (in EuroScope) makes it active again, but only once EuroScope has first shown
        // the flight as released: right after a release it can still report the old tracking.
        // Assume / accept from the tablet clears it directly.
        if (!fp.GetTrackingControllerIsMe()) r->second.seenFree = true;
        if (r->second.seenFree && fp.GetTrackingControllerIsMe()) {
            Say(cs + " is tracked by you again, so its strip stays active.");
            released_.erase(r);
        }
        else if (!mine || GetTickCount64() >= r->second.at + (ULONGLONG)historyDelaySec_ * 1000) {
            MoveToHistory(cs);
            return;
        }
    }
    if (!mine) {
        if (lastSent_.erase(cs)) {
            Broadcast({{"type", "remove"}, {"callsign", cs}});
        }
        return;
    }
    json s = BuildStrip(fp, kind);
    std::string body = Dump(s);
    auto it = lastSent_.find(cs);
    if (it != lastSent_.end() && it->second == body) return;
    lastSent_[cs] = body;
    s["rev"] = ++rev_[cs];
    Broadcast({{"type", "strip"}, {"strip", s}});
}

void StripsPlugin::MoveToHistory(const std::string& cs) {
    released_.erase(cs);
    auto last = lastSent_.find(cs);
    if (last == lastSent_.end()) return;
    json s = json::parse(last->second, nullptr, false);
    if (!s.is_object()) return;
    SYSTEMTIME t;
    GetSystemTime(&t);
    char hhmm[8];
    snprintf(hhmm, sizeof(hhmm), "%02d%02d", t.wHour, t.wMinute);
    s["releasedLeft"] = 0;
    s["history"] = hhmm;
    std::string body = Dump(s);
    history_[cs] = body;
    historyOrder_.push_back(cs);
    last->second = body;
    s["rev"] = ++rev_[cs];
    Broadcast({{"type", "strip"}, {"strip", s}});
    while (historyOrder_.size() > 40) { // keep the last 40
        std::string old = historyOrder_.front();
        EraseHistory(old);
        if (lastSent_.erase(old)) Broadcast({{"type", "remove"}, {"callsign", old}});
    }
}

void StripsPlugin::EraseHistory(const std::string& cs) {
    history_.erase(cs);
    historyOrder_.erase(std::remove(historyOrder_.begin(), historyOrder_.end(), cs), historyOrder_.end());
}

void StripsPlugin::FullScan() {
    std::set<std::string> seen;
    for (CFlightPlan fp = FlightPlanSelectFirst(); fp.IsValid(); fp = FlightPlanSelectNext(fp)) {
        seen.insert(Str(fp.GetCallsign()));
        UpdateOne(fp);
    }
    if (Connected()) ScanFeed(seen);
    for (auto it = lastSent_.begin(); it != lastSent_.end();) {
        if (!seen.count(it->first) && !history_.count(it->first)) {
            Broadcast({{"type", "remove"}, {"callsign", it->first}});
            feedStrips_.erase(it->first);
            it = lastSent_.erase(it);
        } else {
            ++it;
        }
    }
}

// SIDs and STARs as EuroScope knows them. The procedures from the .ese file come as
// SECTOR_ELEMENT_SIDS_STARS, which does not say whether an entry is a SID or a STAR,
// so we look at its points: a SID starts near the airport, a STAR ends near it.
// Elements of type SID/STAR (the .sct diagrams) and the SID/STAR names EuroScope
// has already assigned to flight plans are used as well.
std::vector<StripsPlugin::Proc> StripsPlugin::Procedures() {
    std::vector<Proc> out;
    std::set<std::tuple<std::string, std::string, std::string>> seen; // apt, rwy, name

    auto add = [&](const std::string& apt, const std::string& rwy, const std::string& name, bool sid, bool star) {
        if (apt.empty() || name.empty()) return;
        auto key = std::make_tuple(apt, rwy, Upper(name));
        if (seen.count(key)) {
            for (auto& p : out)
                if (p.apt == apt && p.rwy == rwy && Upper(p.name) == Upper(name)) { p.sid |= sid; p.star |= star; }
            return;
        }
        seen.insert(key);
        out.push_back({apt, rwy, name, sid, star});
    };

    for (CSectorElement el = SectorFileElementSelectFirst(SECTOR_ELEMENT_SIDS_STARS); el.IsValid();
         el = SectorFileElementSelectNext(el, SECTOR_ELEMENT_SIDS_STARS)) {
        std::string apt = Upper(Trim(Str(el.GetAirportName()))).substr(0, 4);
        if (!airports_.count(apt)) continue;
        std::string name = Trim(Str(el.GetName())), rwy = Upper(Trim(Str(el.GetRunwayName(0)))); // name keeps its case
        bool sid = true, star = true; // unknown until the points tell us
        auto ap = airportPos_.find(apt);
        CPosition first, last, p;
        int n = 0;
        while (n < 200 && el.GetPosition(&p, n)) { if (n == 0) first = p; last = p; ++n; }
        if (ap != airportPos_.end() && n >= 2) {
            double d0 = first.DistanceTo(ap->second), d1 = last.DistanceTo(ap->second);
            sid = d0 < d1;
            star = !sid;
        }
        add(apt, rwy, name, sid, star);
    }
    for (int type : {SECTOR_ELEMENT_SID, SECTOR_ELEMENT_STAR}) {
        for (CSectorElement el = SectorFileElementSelectFirst(type); el.IsValid();
             el = SectorFileElementSelectNext(el, type)) {
            std::string apt = Upper(Trim(Str(el.GetAirportName()))).substr(0, 4);
            if (!airports_.count(apt)) continue;
            add(apt, Upper(Trim(Str(el.GetRunwayName(0)))), Trim(Str(el.GetName())),
                type == SECTOR_ELEMENT_SID, type == SECTOR_ELEMENT_STAR);
        }
    }
    // Whatever EuroScope already assigned is certainly valid for that runway.
    for (CFlightPlan fp = FlightPlanSelectFirst(); fp.IsValid(); fp = FlightPlanSelectNext(fp)) {
        CFlightPlanData d = fp.GetFlightPlanData();
        std::string adep = Upper(Str(d.GetOrigin())), ades = Upper(Str(d.GetDestination()));
        if (airports_.count(adep))
            add(adep, Upper(Trim(Str(d.GetDepartureRwy()))), Upper(Trim(Str(d.GetSidName()))), true, false);
        if (airports_.count(ades))
            add(ades, Upper(Trim(Str(d.GetArrivalRwy()))), Upper(Trim(Str(d.GetStarName()))), false, true);
    }
    return out;
}

json StripsPlugin::AirportData() {
    json out = json::object();
    for (auto& apt : airports_) {
        out[apt] = {{"depRwy", depRwy_.count(apt) ? depRwy_[apt] : ""},
                    {"arrRwy", arrRwy_.count(apt) ? arrRwy_[apt] : ""},
                    {"sids", json::array()},
                    {"stars", json::array()},
                    {"stands", json::array()}};
    }
    LoadStands();
    for (auto& s : standDefs_)
        if (out.contains(s.apt)) out[s.apt]["stands"].push_back(s.name);
    for (auto& p : Procedures()) {
        if (!out.contains(p.apt)) continue;
        json item = {{"name", p.name}, {"rwy", p.rwy}};
        if (p.sid) out[p.apt]["sids"].push_back(item);
        if (p.star) out[p.apt]["stars"].push_back(item);
    }
    return out;
}

// The SID / STAR exactly as the sector file spells it. Names travel to the windows and the tablet
// as JSON (UTF-8); a sector-file name with a non-ASCII character (a dash from another code page,
// say) arrives back with that character replaced, and must not be written into the route that way.
std::string StripsPlugin::RealProcName(const std::string& apt, const std::string& name) {
    if (name.empty()) return name;
    auto viaJson = [](const std::string& s) {
        json j = json::parse(Dump(json(s)), nullptr, false);
        return j.is_string() ? Upper(j.get<std::string>()) : Upper(s);
    };
    std::string want = Upper(name);
    for (auto& p : Procedures())
        if (p.apt == apt && Upper(p.name) == want) return p.name;
    for (auto& p : Procedures())
        if (p.apt == apt && viaJson(p.name) == want) return p.name;
    return name;
}

// A route token that is (or was meant to be) a SID / STAR of this airport: a sector-file name, or
// one with a character mangled on the way (non-ASCII bytes are never a valid route point).
bool StripsPlugin::IsProcToken(const std::string& apt, const std::string& token) {
    for (unsigned char c : token)
        if (c >= 0x80) return true;
    std::string up = Upper(token);
    for (auto& p : Procedures())
        if (p.apt == apt && Upper(p.name) == up) return true;
    return false;
}

bool StripsPlugin::ProcedureExists(bool sid, const std::string& apt, const std::string& rwy, const std::string& name) {
    for (auto& p : Procedures())
        if (p.apt == apt && p.rwy == rwy && Upper(p.name) == Upper(name) && (sid ? p.sid : p.star)) return true;
    return false;
}

void StripsPlugin::OnFlightPlanFlightPlanDataUpdate(CFlightPlan fp) { UpdateOne(fp); }
void StripsPlugin::OnFlightPlanControllerAssignedDataUpdate(CFlightPlan fp, int) {
    if (fp.IsValid()) {
        // Ground Radar (here or at another controller) announcing a stand: GRP/S/<stand> or GRP/M/<stand>.
        std::string sp = Upper(Trim(Str(fp.GetControllerAssignedData().GetScratchPadString())));
        if (sp.size() > 6 && (sp.rfind("GRP/S/", 0) == 0 || sp.rfind("GRP/M/", 0) == 0)) {
            std::string st = Trim(sp.substr(6));
            if (auto slash = st.find('/'); slash != std::string::npos) st.resize(slash);
            if (!st.empty()) stands_[Str(fp.GetCallsign())] = st;
        }
    }
    UpdateOne(fp);
}

void StripsPlugin::OnFlightPlanDisconnect(CFlightPlan fp) {
    std::string cs = Str(fp.GetCallsign());
    wasMine_.erase(cs);
    keptGround_.erase(cs);
    stands_.erase(cs);
    notes_.erase(cs);
    coWatch_.erase(cs);
    pendingCfl_.erase(cs);
    exitAltFrom_.erase(cs);
    entryAltFrom_.erase(cs);
    agreedCfl_.erase(cs);
    exitOverride_.erase(cs);
    if (history_.count(cs)) return; // stays in History
    if (released_.count(cs)) { MoveToHistory(cs); return; }
    if (lastSent_.erase(cs)) Broadcast({{"type", "remove"}, {"callsign", cs}});
}

void StripsPlugin::OnTimer(int counter) {
    // EuroScope keeps the flight plans it had for a while after a disconnect, so the plugin does not
    // just purge once: while disconnected it shows no strips at all.
    bool connected = Connected();
    if (!connected && (wasConnected_ || !lastSent_.empty() || !history_.empty() || !released_.empty())) PurgeAll();
    wasConnected_ = connected;
    // Positions and ground states change without a flight plan event, so rescan once a second.
    FullScan();
    CheckPendingSquawks();
    CheckPendingClearances();
    if (counter % 5 == 0) BroadcastOccupiedStands();
    if (counter % 5 == 0) UpdateAnnounce();
    if (!windowsChecked_) {
        // EuroScope's main window exists by now; reopen the strip windows if they were open last time.
        windowsChecked_ = true;
        const char* v = GetDataFromSettings("windows");
        if (v && strcmp(v, "1") == 0) ShowWindows(true);
    }
    if (windows_) windows_->Tick();
    if (!pendingFpDialog_.empty() && GetTickCount64() - pendingFpAt_ > 1000 && !screens_.empty()) {
        std::string cs = pendingFpDialog_;
        pendingFpDialog_.clear();
        OpenFpDialog(screens_.back(), cs, "timer (no radar refresh came)");
    }
}

void StripsPlugin::PurgeAll() {
    lastSent_.clear();
    history_.clear();
    released_.clear();
    wasMine_.clear();
    order_.clear();
    keptGround_.clear();
    pendingGround_.clear();
    pendingNote_.clear();
    pendingClearance_.clear();
    pendingSquawk_.clear();
    stands_.clear();
    notes_.clear();
    lastOccupied_.clear();
    feedStrips_.clear();
    lastAsel_.clear();
    coWatch_.clear();
    pendingCfl_.clear();
    exitAltFrom_.clear();
    entryAltFrom_.clear();
    agreedCfl_.clear();
    exitOverride_.clear();
    // Tablets and strip windows also drop what they keep themselves (ET, arrivals indent, order).
    Broadcast({{"type", "reset"}});
    Broadcast({{"type", "snapshot"}, {"strips", json::array()}});
}

void StripsPlugin::OnNewMetarReceived(const char* station, const char* fullMetar) {
    std::string st = Upper(Str(station)), m = Trim(Str(fullMetar));
    if (st.empty() || m.empty() || metars_[st] == m) return;
    metars_[st] = m;
    Broadcast({{"type", "metar"}, {"station", st}, {"metar", m}});
}

// ---------------------------------------------------------------------------
// The aircraft selected in EuroScope (ASEL: clicking a tag or opening its detailed tag) selects
// its strip on the tablets and in the strip windows. EuroScope has no event for it, so it is polled.

void StripsPlugin::CheckAsel() {
    CFlightPlan fp = FlightPlanSelectASEL();
    std::string cs = fp.IsValid() ? Str(fp.GetCallsign()) : "";
    if (cs == lastAsel_) return;
    lastAsel_ = cs;
    if (!cs.empty() && lastSent_.count(cs)) Broadcast({{"type", "asel"}, {"callsign", cs}});
}

// ---------------------------------------------------------------------------
// Strip windows inside EuroScope

void StripsPlugin::ShowWindows(bool on) {
    if (!on) {
        sessions_.erase(kLocalClient);
        windows_.reset();
        return;
    }
    if (windows_) return;
    StripWindows::Host host;
    host.send = [this](const json& m) { Handle(kLocalClient, Dump(m)); };
    host.load = [this](const char* key) { return Str(GetDataFromSettings(key)); };
    host.save = [this](const char* key, const std::string& value) {
        SaveDataToSettings(key, "Strip window position", value.c_str());
    };
    host.say = [this](const std::string& text) { Say(text); };
    host.hello = [this] { SendInitial(kLocalClient, ""); };
    host.openFlightPlan = [this](const std::string& cs) {
        // EuroScope's own flight plan dialog, opened like its tag function does.
        CFlightPlan fp = FlightPlanSelect(cs.c_str());
        if (!fp.IsValid()) return;
        if (screens_.empty()) {
            Say("EuroScope gives the plugin no radar display. In Other Set > Plug-ins, select EC Strips and add your "
                "display type under \"Allowed to draw on\", then try again.");
            return;
        }
        SetASELAircraft(fp);
        // Opened from the radar screen's next refresh (see OnScreenRefresh), or from OnTimer if
        // no refresh comes within a second.
        pendingFpDialog_ = cs;
        pendingFpAt_ = GetTickCount64();
        for (auto* s : screens_) s->RequestRefresh();
    };
    windows_ = std::make_unique<StripWindows>(host);
    Session local;
    local.authed = true;
    local.device = "EuroScope windows";
    sessions_[kLocalClient] = local;
    windows_->Show();
}

// ---------------------------------------------------------------------------
// Network plumbing

void StripsPlugin::OnNetwork(WsServer::Event ev, int client, std::string text) {
    {
        std::lock_guard<std::mutex> lk(inboxMu_);
        inbox_.push_back({ev, client, std::move(text)});
    }
    PostMessageA(hwnd_, WM_STRIPS_INBOX, 0, 0);
}

void StripsPlugin::DrainInbox() {
    std::deque<Inbound> batch;
    {
        std::lock_guard<std::mutex> lk(inboxMu_);
        batch.swap(inbox_);
    }
    for (auto& in : batch) {
        switch (in.event) {
        case WsServer::Event::Open: sessions_[in.client] = Session{}; break;
        case WsServer::Event::Close: sessions_.erase(in.client); break;
        case WsServer::Event::Message: Handle(in.client, in.text); break;
        }
    }
}

void StripsPlugin::SendTo(int client, const json& msg) {
    if (client == kLocalClient) {
        if (windows_) windows_->OnMessage(msg);
        return;
    }
    server_->Send(client, Dump(msg));
}

void StripsPlugin::Broadcast(const json& msg) {
    if (!server_) return;
    std::string body = Dump(msg);
    for (auto& s : sessions_) {
        if (!s.second.authed) continue;
        if (s.first == kLocalClient) { if (windows_) windows_->OnMessage(msg); }
        else server_->Send(s.first, body);
    }
}

void StripsPlugin::Reply(int client, const json& msg, const std::string& error) {
    json id = msg.contains("id") ? msg["id"] : json();
    if (error.empty()) SendTo(client, {{"type", "ack"}, {"id", id}});
    else SendTo(client, {{"type", "error"}, {"id", id}, {"message", error}});
}

void StripsPlugin::Handle(int client, const std::string& text) {
    auto sit = sessions_.find(client);
    if (sit == sessions_.end()) return;
    json msg = json::parse(text, nullptr, false);
    if (msg.is_discarded() || !msg.is_object()) return;
    std::string type = msg.value("type", "");

    if (type == "ping") { SendTo(client, {{"type", "pong"}}); return; }
    if (type == "hello") { HandleHello(client, msg); return; }
    if (!sit->second.authed) { Reply(client, msg, "not paired"); return; }

    std::string cs = msg.value("callsign", "");
    CFlightPlan fp = FlightPlanSelect(cs.c_str());
    if (type == "edit") {
        HandleEdit(client, msg);
    } else if (type == "assume") {
        if (!fp.IsValid()) { Reply(client, msg, "unknown callsign"); return; }
        Reply(client, msg, fp.StartTracking() ? "" : "cannot assume " + cs);
        released_.erase(cs);
        UpdateOne(fp);
    } else if (type == "release") {
        if (!fp.IsValid()) { Reply(client, msg, "unknown callsign"); return; }
        bool ok = fp.EndTracking();
        Reply(client, msg, ok ? "" : "cannot release " + cs);
        std::string kind;
        fp = FlightPlanSelect(cs.c_str());
        if (ok && IsMine(fp, kind) && kind != "over") released_[cs] = Released{GetTickCount64()};
        UpdateOne(fp);
    } else if (type == "forget") {
        // Like a release, but only for the strips: grey, then History. EuroScope is not changed.
        if (!fp.IsValid()) { Reply(client, msg, "unknown callsign"); return; }
        if (!released_.count(cs)) released_[cs] = Released{GetTickCount64()};
        Reply(client, msg, "");
        UpdateOne(fp);
    } else if (type == "transfer") {
        if (!fp.IsValid()) { Reply(client, msg, "unknown callsign"); return; }
        std::string to = msg.value("to", "");
        Reply(client, msg, fp.InitiateHandoff(to.c_str()) ? "" : "cannot transfer " + cs + " to " + to);
        UpdateOne(fp);
    } else if (type == "acceptHandoff") {
        if (!fp.IsValid()) { Reply(client, msg, "unknown callsign"); return; }
        fp.AcceptHandoff();
        released_.erase(cs);
        Reply(client, msg, "");
        UpdateOne(fp);
    } else if (type == "refuseHandoff") {
        if (!fp.IsValid()) { Reply(client, msg, "unknown callsign"); return; }
        fp.RefuseHandoff();
        Reply(client, msg, "");
        UpdateOne(fp);
    } else if (type == "controllers") {
        if (!fp.IsValid()) { Reply(client, msg, "unknown callsign"); return; }
        SendTo(client, {{"type", "controllers"}, {"id", msg.value("id", "")}, {"callsign", cs},
                        {"next", NextControllers(fp)}, {"others", OtherControllers()}});
    } else if (type == "flightplan") {
        if (!fp.IsValid()) { Reply(client, msg, "unknown callsign"); return; }
        SendTo(client, {{"type", "flightplan"}, {"id", msg.value("id", "")}, {"fp", FlightPlanJson(fp)}});
    } else if (type == "squawk") {
        if (!fp.IsValid()) { Reply(client, msg, "unknown callsign"); return; }
        if (msg.value("mode", "") == "auto") {
            // CCAMS answers later; CheckPendingSquawks sends the ack or the error.
            std::string err = AutoSquawk(fp, client, msg.contains("id") ? msg["id"] : json());
            if (!err.empty()) Reply(client, msg, err);
            return;
        }
        Reply(client, msg, SetSquawk(fp, msg));
        lastSent_.erase(cs);
        UpdateOne(FlightPlanSelect(cs.c_str()));
    } else if (type == "amend") {
        if (!fp.IsValid()) { Reply(client, msg, "unknown callsign"); return; }
        Reply(client, msg, msg.contains("fp") && msg["fp"].is_object() ? Amend(fp, msg["fp"]) : "nothing to amend");
        lastSent_.erase(cs);
        fp = FlightPlanSelect(cs.c_str());
        UpdateOne(fp);
        if (fp.IsValid())
            SendTo(client, {{"type", "flightplan"}, {"id", msg.value("id", "")}, {"fp", FlightPlanJson(fp)}});
    } else if (type == "arrivalRange") {
        // Arrivals shown within this many nm of my airport (also ".strips range <nm>").
        int nm = msg.value("nm", 0);
        if (nm < 5) { Reply(client, msg, "range must be at least 5 nm"); return; }
        arrivalRangeNm_ = nm;
        SaveDataToSettings("arrivalRange", "Arrival range (nm)", std::to_string(nm).c_str());
        Reply(client, msg, "");
        Broadcast({{"type", "arrivalRange"}, {"nm", nm}});
        FullScan();
    } else if (type == "standAuto") {
        // STAND tapped: departures get the stand Ground Radar's stand file puts the aircraft on,
        // arrivals a free stand that suits them.
        if (!fp.IsValid()) { Reply(client, msg, "unknown callsign"); return; }
        std::string st = StandAuto(fp);
        if (!st.empty()) SetStand(fp, st);
        Reply(client, msg, !st.empty() ? ""
                           : standDefs_.empty() ? "No Ground Radar stand file (.strips grp <folder>)"
                           : "No stand found for " + cs);
        lastSent_.erase(cs);
        UpdateOne(FlightPlanSelect(cs.c_str()));
    } else if (type == "standAll") {
        // STAND in the DEPARTURES title bar: like STAND on each listed strip, but strips that
        // already have a stand keep it.
        LoadStands();
        if (standDefs_.empty()) { Reply(client, msg, "No Ground Radar stand file (.strips grp <folder>)"); return; }
        int filled = 0, missed = 0;
        if (msg.contains("callsigns") && msg["callsigns"].is_array())
            for (auto& v : msg["callsigns"]) {
                if (!v.is_string()) continue;
                std::string c = v.get<std::string>();
                if (stands_.count(c) && !stands_[c].empty()) continue;
                CFlightPlan f = FlightPlanSelect(c.c_str());
                if (!f.IsValid()) continue;
                std::string st = StandAuto(f);
                if (st.empty()) { ++missed; continue; }
                SetStand(f, st);
                ++filled;
                lastSent_.erase(c);
                UpdateOne(FlightPlanSelect(c.c_str()));
            }
        Reply(client, msg, missed == 0 ? "" : "Stand set for " + std::to_string(filled) + ", not found for " +
                                                  std::to_string(missed) + " (not on a stand)");
    } else if (type == "restore") {
        // BACK TO BAY from History.
        released_.erase(cs);
        EraseHistory(cs);
        lastSent_.erase(cs);
        Broadcast({{"type", "remove"}, {"callsign", cs}});
        Reply(client, msg, "");
        if (fp.IsValid()) UpdateOne(fp);
    } else if (type == "select") {
        // A strip used on a tablet or in the strip windows: select the aircraft in EuroScope too.
        if (!fp.IsValid()) { Reply(client, msg, "unknown callsign"); return; }
        SetASELAircraft(fp);
        Reply(client, msg, "");
    } else if (type == "info") {
        if (!fp.IsValid()) { Reply(client, msg, "unknown callsign"); return; }
        SendTo(client, {{"type", "info"}, {"id", msg.value("id", "")}, {"info", InfoJson(fp)}});
    } else if (type == "coord") {
        // Approach strips: entry / exit point, cleared level, exit level (see Coordinate).
        if (!fp.IsValid()) { Reply(client, msg, "unknown callsign"); return; }
        Reply(client, msg, Coordinate(fp, msg));
        lastSent_.erase(cs);
        UpdateOne(FlightPlanSelect(cs.c_str()));
    } else if (type == "reorder") {
        std::string bay = msg.value("bay", "");
        std::vector<std::string> order;
        if (msg.contains("callsigns") && msg["callsigns"].is_array())
            for (auto& c : msg["callsigns"]) if (c.is_string()) order.push_back(c.get<std::string>());
        order_[bay] = order;
        Reply(client, msg, "");
        Broadcast({{"type", "order"}, {"bay", bay}, {"callsigns", order}});
    } else {
        Reply(client, msg, "unknown message type " + type);
    }
}

void StripsPlugin::HandleHello(int client, const json& msg) {
    Session& s = sessions_[client];
    std::string token = msg.value("token", "");
    std::string code = msg.value("pairCode", "");
    if (msg.value("version", 0) != kProtocol) {
        SendTo(client, {{"type", "error"}, {"message", "Plugin and app versions do not match. Update both."}});
        server_->Close(client);
        return;
    }
    if (!token.empty() && tokens_.count(token)) {
        // known tablet
    } else if (!code.empty() && code == pairCode_) {
        std::random_device rd;
        std::ostringstream os;
        os << std::hex << rd() << rd() << rd() << rd();
        token = os.str();
        tokens_.insert(token);
        SaveTokens();
    } else {
        SendTo(client, {{"type", "error"}, {"code", "pair"},
                        {"message", "Wrong pair code. Type .strips code in EuroScope to see it."}});
        server_->Close(client);
        return;
    }
    s.authed = true;
    s.device = msg.value("device", "tablet");
    Say(s.device + " connected.");
    SendInitial(client, token);
}

// Everything a new client needs: who I am, airports and procedures, all strips, orders, METARs.
void StripsPlugin::SendInitial(int client, const std::string& token) {
    std::vector<std::string> apts(airports_.begin(), airports_.end());
    SendTo(client, {{"type", "welcome"}, {"token", token}, {"controller", Str(ControllerMyself().GetCallsign())},
                    {"airports", apts}, {"historyDelay", historyDelaySec_},
                    {"transitionAltitude", GetTransitionAltitude()}, {"arrivalRange", arrivalRangeNm_}});
    SendTo(client, {{"type", "airports"}, {"data", AirportData()}});
    SendTo(client, {{"type", "standsOccupied"}, {"data", OccupiedStands()}});

    json strips = json::array();
    for (CFlightPlan fp = FlightPlanSelectFirst(); fp.IsValid(); fp = FlightPlanSelectNext(fp)) {
        std::string kind;
        if (!Connected() || history_.count(Str(fp.GetCallsign())) || !IsMine(fp, kind)) continue;
        json st = BuildStrip(fp, kind);
        st["rev"] = rev_[st["callsign"].get<std::string>()];
        strips.push_back(st);
    }
    for (auto& cs : feedStrips_) {
        auto ls = lastSent_.find(cs);
        if (ls == lastSent_.end()) continue;
        json st = json::parse(ls->second, nullptr, false);
        if (!st.is_object()) continue;
        st["rev"] = rev_[cs];
        strips.push_back(st);
    }
    for (auto& h : history_) {
        json st = json::parse(h.second, nullptr, false);
        if (!st.is_object()) continue;
        st["rev"] = rev_[h.first];
        strips.push_back(st);
    }
    SendTo(client, {{"type", "snapshot"}, {"strips", strips}});
    for (auto& o : order_) SendTo(client, {{"type", "order"}, {"bay", o.first}, {"callsigns", o.second}});
    for (auto& m : metars_) SendTo(client, {{"type", "metar"}, {"station", m.first}, {"metar", m.second}});
}

// ---------------------------------------------------------------------------
// Edits from the tablet

void StripsPlugin::HandleEdit(int client, const json& msg) {
    std::string cs = msg.value("callsign", "");
    CFlightPlan fp = FlightPlanSelect(cs.c_str());
    if (!fp.IsValid()) { Reply(client, msg, "unknown callsign " + cs); return; }
    if (!msg.contains("set") || !msg["set"].is_object()) { Reply(client, msg, "nothing to set"); return; }

    std::string error;
    // Runway first, so a SID/STAR in the same edit uses the new runway.
    const json& set = msg["set"];
    std::vector<std::string> order = {"rwy", "sid", "star", "cfl", "scratch", "clearance", "groundState", "stand"};
    for (auto& field : order) {
        if (!set.contains(field)) continue;
        // Runway and SID / STAR together go into the route in one amendment. Applied one after the
        // other, the SID / STAR step would read the runway back before EuroScope has taken the new
        // one, and write the old runway again.
        if ((field == "sid" || field == "star") && set.contains("rwy")) continue;
        json value = set[field];
        if (field == "rwy") {
            value = json{{"rwy", set["rwy"]}};
            if (set.contains("sid")) value["sid"] = set["sid"];
            if (set.contains("star")) value["star"] = set["star"];
        }
        std::string e = ApplyEdit(fp, field, value);
        if (!e.empty()) error += (error.empty() ? "" : "; ") + e;
        fp = FlightPlanSelect(cs.c_str()); // re-select, amendments may refresh the object
    }
    for (auto& kv : set.items())
        if (std::find(order.begin(), order.end(), kv.key()) == order.end())
            error += (error.empty() ? "" : "; ") + ("cannot set " + kv.key());

    Reply(client, msg, error);
    lastSent_.erase(cs); // force a fresh strip to every tablet, also undoing a failed edit
    UpdateOne(fp);
}

std::string StripsPlugin::ApplyEdit(CFlightPlan& fp, const std::string& field, const json& v) {
    CFlightPlanControllerAssignedData a = fp.GetControllerAssignedData();
    CFlightPlanData d = fp.GetFlightPlanData();
    std::string cs = Str(fp.GetCallsign());

    if (field == "cfl") {
        if (!v.is_number_integer()) return "cfl must be a number of feet";
        return a.SetClearedAltitude(v.get<int>()) ? "" : "EuroScope refused the cleared level";
    }
    if (field == "scratch") {
        std::string sp = Trim(v.is_string() ? v.get<std::string>() : "");
        if (sp.size() > 29) sp.resize(29);
        // EuroScope reads some scratchpad text as a command (a point name becomes a direct-to,
        // ST-UP sets the ground state, ...) and then does not keep it as text. A leading space
        // keeps a note from being taken as a command; strips show the note without it.
        std::string stored = sp.empty() ? sp : " " + sp;
        if (!a.SetScratchPadString(stored.c_str())) return "EuroScope refused the scratchpad";
        // EuroScope applies the scratchpad a moment later, so whether it kept the note is checked
        // in OnTimer, not here.
        if (!sp.empty()) pendingNote_[cs] = {Upper(sp), GetTickCount64() + 3000};
        else pendingNote_.erase(cs);
        return "";
    }
    if (field == "stand") {
        std::string st = Upper(Trim(v.is_string() ? v.get<std::string>() : ""));
        if (st.size() > 8) st.resize(8);
        SetStand(fp, st);
        return "";
    }
    if (field == "clearance") {
        if (!v.is_boolean()) return "clearance must be true or false";
        return SetClearance(fp, v.get<bool>());
    }
    if (field == "groundState") {
        return SetGroundState(fp, v.is_string() ? Upper(v.get<std::string>()) : "");
    }
    if (field == "sid") {
        return SetSid(fp, v.is_string() ? Trim(v.get<std::string>()) : "", Str(d.GetDepartureRwy()));
    }
    if (field == "star") {
        return SetStar(fp, v.is_string() ? Trim(v.get<std::string>()) : "", Str(d.GetArrivalRwy()));
    }
    if (field == "rwy") {
        // A SID / STAR picked together with the runway comes in v as {"rwy":..., "sid"/"star":...}.
        const json& rv = v.is_object() ? v["rwy"] : v;
        std::string rwy = rv.is_string() ? Upper(rv.get<std::string>()) : "";
        std::string ades = Upper(Str(d.GetDestination()));
        bool arrival = airports_.count(ades) && !airports_.count(Upper(Str(d.GetOrigin())));
        std::string apt = arrival ? ades : Upper(Str(d.GetOrigin()));
        const char* key = arrival ? "star" : "sid";
        std::string proc;
        if (v.is_object() && v.contains(key) && v[key].is_string()) {
            proc = Trim(v[key].get<std::string>());
        } else {
            proc = Str(arrival ? d.GetStarName() : d.GetSidName());
            // Keep the SID/STAR only if it exists for the new runway; otherwise clear it so
            // EuroScope picks the default one for that runway.
            if (!proc.empty() && !ProcedureExists(!arrival, apt, rwy, proc)) proc.clear();
        }
        return arrival ? SetStar(fp, proc, rwy) : SetSid(fp, proc, rwy);
    }
    return "cannot set " + field;
}

// EuroScope reads the SID and departure runway from the start of the route:
//   "LKPR/24 VOZ2B VOZ UN871 ..."  (ADEP/RWY then SID)
// We drop any leading ADEP/x token and any token that is the current SID, then
// write them back with the new values.
std::string StripsPlugin::SetSid(CFlightPlan& fp, const std::string& sid0, const std::string& rwy) {
    CFlightPlanData d = fp.GetFlightPlanData();
    std::string adep = Upper(Str(d.GetOrigin()));
    std::string sid = RealProcName(adep, sid0);
    std::string oldSid = Upper(Str(d.GetSidName()));
    auto t = Split(Str(d.GetRoute()));
    while (!t.empty()) {
        std::string head = Upper(BeforeSlash(t.front()));
        if (head == adep || (!oldSid.empty() && head == oldSid) || IsProcToken(adep, head)) t.erase(t.begin());
        else break;
    }
    std::vector<std::string> pre;
    if (!rwy.empty()) pre.push_back(adep + "/" + rwy);
    if (!sid.empty()) pre.push_back(sid);
    t.insert(t.begin(), pre.begin(), pre.end());
    if (!d.SetRoute(Join(t).c_str())) return "EuroScope refused the route";
    return d.AmendFlightPlan() ? "" : "EuroScope refused the flight plan amendment";
}

// Same idea at the end of the route: "... STAR ADES/RWY".
std::string StripsPlugin::SetStar(CFlightPlan& fp, const std::string& star0, const std::string& rwy) {
    CFlightPlanData d = fp.GetFlightPlanData();
    std::string ades = Upper(Str(d.GetDestination()));
    std::string star = RealProcName(ades, star0);
    std::string oldStar = Upper(Str(d.GetStarName()));
    auto t = Split(Str(d.GetRoute()));
    while (!t.empty()) {
        std::string tail = Upper(BeforeSlash(t.back()));
        if (tail == ades || (!oldStar.empty() && tail == oldStar) || IsProcToken(ades, tail)) t.pop_back();
        else break;
    }
    if (!star.empty()) t.push_back(star);
    if (!rwy.empty()) t.push_back(ades + "/" + rwy);
    if (!d.SetRoute(Join(t).c_str())) return "EuroScope refused the route";
    return d.AmendFlightPlan() ? "" : "EuroScope refused the flight plan amendment";
}

// ---------------------------------------------------------------------------
// Controllers and flight plan details

namespace {
json ControllerJson(CController& c) {
    char freq[16];
    snprintf(freq, sizeof(freq), "%.3f", c.GetPrimaryFrequency());
    return {{"callsign", Str(c.GetCallsign())}, {"positionId", Str(c.GetPositionId())},
            {"frequency", freq}, {"name", Str(c.GetFullName())}};
}
} // namespace

// Controllers the flight will meet next, in order, from EuroScope's own position
// predictions (one predicted controller per minute ahead), plus the coordinated
// next controller if one is set.
json StripsPlugin::NextControllers(CFlightPlan& fp) {
    json out = json::array();
    std::set<std::string> seen;
    std::string me = Str(ControllerMyself().GetCallsign());
    auto add = [&](CController c) {
        if (!c.IsValid() || !c.IsController()) return;
        std::string cs = Str(c.GetCallsign());
        if (cs.empty() || cs == me || !seen.insert(cs).second) return;
        out.push_back(ControllerJson(c));
    };
    std::string coord = Str(fp.GetCoordinatedNextController());
    if (!coord.empty()) add(ControllerSelect(coord.c_str()));
    CFlightPlanPositionPredictions pred = fp.GetPositionPredictions();
    for (int i = 0; i < pred.GetPointsNumber(); ++i) {
        std::string id = Trim(Str(pred.GetControllerId(i)));
        if (id.empty() || id == "--") continue;
        add(ControllerSelectByPositionId(id.c_str()));
    }
    return out;
}

// Every other controller online, for transfers that are not on the predicted route.
json StripsPlugin::OtherControllers() {
    json out = json::array();
    std::string me = Str(ControllerMyself().GetCallsign());
    for (CController c = ControllerSelectFirst(); c.IsValid(); c = ControllerSelectNext(c)) {
        if (!c.IsController()) continue;
        std::string cs = Str(c.GetCallsign());
        if (cs.empty() || cs == me) continue;
        out.push_back(ControllerJson(c));
    }
    std::sort(out.begin(), out.end(), [](const json& a, const json& b) { return a["callsign"] < b["callsign"]; });
    return out;
}

// The fields of EuroScope's flight plan dialog.
json StripsPlugin::FlightPlanJson(CFlightPlan& fp) {
    CFlightPlanData d = fp.GetFlightPlanData();
    CFlightPlanControllerAssignedData a = fp.GetControllerAssignedData();
    char wtc = d.GetAircraftWtc(), eq = d.GetCapibilities(), comm = d.GetCommunicationType();
    return {
        {"callsign", Str(fp.GetCallsign())},
        {"pilot", Str(fp.GetPilotName())},
        {"rules", Str(d.GetPlanType())},
        {"aircraft", Str(d.GetAircraftInfo())},
        {"type", Str(d.GetAircraftFPType())},
        {"wake", wtc ? std::string(1, wtc) : ""},
        {"equipment", eq ? std::string(1, eq) : ""},
        {"comm", comm ? std::string(1, comm) : ""},
        {"tas", d.GetTrueAirspeed()},
        {"adep", Str(d.GetOrigin())},
        {"ades", Str(d.GetDestination())},
        {"altn", Str(d.GetAlternate())},
        {"rfl", d.GetFinalAltitude()},
        {"eobt", Str(d.GetEstimatedDepartureTime())},
        {"atd", Str(d.GetActualDepartureTime())},
        {"eetH", Str(d.GetEnrouteHours())},
        {"eetM", Str(d.GetEnrouteMinutes())},
        {"fuelH", Str(d.GetFuelHours())},
        {"fuelM", Str(d.GetFuelMinutes())},
        {"route", Str(d.GetRoute())},
        {"remarks", Str(d.GetRemarks())},
        {"squawk", Str(a.GetSquawk())},
        {"sid", Str(d.GetSidName())},
        {"star", Str(d.GetStarName())},
        {"depRwy", Str(d.GetDepartureRwy())},
        {"arrRwy", Str(d.GetArrivalRwy())},
    };
}

// ---------------------------------------------------------------------------
// Radar screens (needed to start EuroScope's own tag functions)

CRadarScreen* StripsPlugin::OnRadarScreenCreated(const char*, bool, bool, bool, bool) {
    auto* s = new StripsScreen();
    screens_.push_back(s);
    return s;
}

void StripsPlugin::OnScreenRefresh(CRadarScreen* screen, int phase) {
    if (phase != REFRESH_PHASE_AFTER_LISTS || pendingFpDialog_.empty()) return;
    std::string cs = pendingFpDialog_;
    pendingFpDialog_.clear();
    OpenFpDialog(screen, cs, "radar refresh");
}

void StripsPlugin::OpenFpDialog(CRadarScreen* screen, const std::string& cs, const char* how) {
    CFlightPlan fp = FlightPlanSelect(cs.c_str());
    if (!fp.IsValid()) return;
    SetASELAircraft(fp);
    // EuroScope's "open flight plan dialog" tag function, as if the callsign in a tag was clicked.
    POINT pt{300, 200};
    RECT area{300, 200, 400, 220};
    screen->StartTagFunction(cs.c_str(), nullptr, TAG_ITEM_TYPE_CALLSIGN, cs.c_str(), nullptr,
                             TAG_ITEM_FUNCTION_OPEN_FP_DIALOG, pt, area);
    (void)how;
}

void StripsPlugin::ScreenClosed(CRadarScreen* screen) {
    screens_.erase(std::remove(screens_.begin(), screens_.end(), screen), screens_.end());
}

// ---------------------------------------------------------------------------
// Clearance flag and ground state (the "E" and "STS" columns of the departure list)

// EuroScope understands a few words typed into the scratchpad as commands
// (ST-UP, PUSH, TAXI, ... for the ground state). We send the word and then put
// the controller's note back.
void StripsPlugin::ScratchCommand(CFlightPlan& fp, const std::string& command) {
    std::string cs = Str(fp.GetCallsign());
    std::string old = Str(fp.GetControllerAssignedData().GetScratchPadString());
    fp.GetControllerAssignedData().SetScratchPadString(command.c_str());
    fp = FlightPlanSelect(cs.c_str());
    fp.GetControllerAssignedData().SetScratchPadString(old.c_str());
    fp = FlightPlanSelect(cs.c_str());
}

std::string StripsPlugin::SetClearance(CFlightPlan& fp, bool on) {
    std::string cs = Str(fp.GetCallsign());
    if (fp.GetClearenceFlag() == on) return "";
    // 1. EuroScope's own "set cleared flag" tag function (it toggles the flag of the ASEL aircraft).
    if (!screens_.empty()) {
        SetASELAircraft(fp);
        POINT pt{0, 0};
        RECT area{0, 0, 0, 0};
        screens_.back()->StartTagFunction(cs.c_str(), nullptr, TAG_ITEM_TYPE_CLEARENCE, "", nullptr,
                                          TAG_ITEM_FUNCTION_SET_CLEARED_FLAG, pt, area);
        // EuroScope updates the flag after this call returns; reading it now still gives the old
        // value. Check again shortly (CheckPendingClearances) instead of reporting an error.
        pendingClearance_[cs] = {on, GetTickCount64() + 3000, false};
        return "";
    }
    // 2. The scratchpad words CLEA / NOTC. These also take effect a moment later.
    ScratchCommand(fp, on ? "CLEA" : "NOTC");
    pendingClearance_[cs] = {on, GetTickCount64() + 3000, true};
    return "";
}

// Tablet codes: "" (none), STBY, ST-UP, PUSH, TAXI, LINEUP, DEPA (take off).
// EuroScope reports its ground state under its own names (STUP for start up, for example), and
// has no state for some of the tablet's (STBY), so the tablet code is translated both ways here.
namespace {
std::string NormalGround(std::string es) {
    es = Upper(es);
    if (es == "STUP" || es == "ST-UP") return "ST-UP";
    if (es == "LINE" || es == "LINEUP" || es == "LINE-UP" || es == "LNUP") return "LINEUP";
    if (es == "DEP" || es == "DEPA") return "DEPA";
    return es; // PUSH, TAXI, ARR, TAXIIN, PARK, ""
}
bool EsKnowsGround(const std::string& code) {
    return code.empty() || code == "ST-UP" || code == "PUSH" || code == "TAXI" || code == "DEPA";
}
} // namespace

std::string StripsPlugin::GroundStateOf(CFlightPlan& fp) {
    std::string raw = Upper(Str(fp.GetGroundState()));
    auto it = keptGround_.find(Str(fp.GetCallsign()));
    if (it != keptGround_.end()) {
        if (GetTickCount64() < it->second.settleUntil) {
            it->second.esRaw = raw; // EuroScope may still be applying the command
            return it->second.code;
        }
        if (it->second.esRaw == raw) return it->second.code;
        keptGround_.erase(it); // changed in EuroScope (by us or another controller) since then
    }
    return NormalGround(raw);
}

std::string StripsPlugin::SetGroundState(CFlightPlan& fp, const std::string& state) {
    std::string cs = Str(fp.GetCallsign());
    std::string code = NormalGround(state);
    keptGround_.erase(cs);
    pendingGround_.erase(cs);
    std::string now = NormalGround(Str(fp.GetGroundState()));
    if (now == code) return "";
    if (code.empty()) {
        if (!now.empty()) ScratchCommand(fp, "NSTS");
        return "";
    }
    // EuroScope's scratchpad word for the state. Words it does not know are harmless: the note is
    // put back right after.
    ScratchCommand(fp, code);
    if (!EsKnowsGround(code)) {
        // Kept by the plugin: the tablet and the strip windows show it, EuroScope may not.
        keptGround_[cs] = {code, Upper(Str(fp.GetGroundState())), GetTickCount64() + 3000};
        return "";
    }
    if (NormalGround(Str(fp.GetGroundState())) == code) return "";
    // EuroScope may apply it a moment later: check again before reporting a problem.
    pendingGround_[cs] = {code, GetTickCount64() + 3000};
    return "";
}

// ---------------------------------------------------------------------------
// Squawk: AUTO ASSIGN, MANUAL SET, VFR

// AUTO ASSIGN: ask CCAMS through its tag function, as if the controller clicked it on the radar screen.
std::string StripsPlugin::AutoSquawk(CFlightPlan& fp, int client, const json& id) {
    if (screens_.empty()) return "No radar screen open in EuroScope, so CCAMS cannot be asked";
    std::string cs = Str(fp.GetCallsign());
    std::string before = Str(fp.GetControllerAssignedData().GetSquawk());
    SetASELAircraft(fp);
    POINT pt{0, 0};
    RECT area{0, 0, 0, 0};
    screens_.back()->StartTagFunction(cs.c_str(), ccamsPlugin_.c_str(), 506 /* CCAMS squawk item */, before.c_str(), ccamsPlugin_.c_str(),
                                      ccamsFunction_, pt, area);
    pendingSquawk_[cs] = {client, id, before, GetTickCount64() + 8000};
    CheckPendingSquawks();
    return "";
}

void StripsPlugin::CheckPendingClearances() {
    ULONGLONG now = GetTickCount64();
    for (auto it = pendingClearance_.begin(); it != pendingClearance_.end();) {
        CFlightPlan fp = FlightPlanSelect(it->first.c_str());
        auto& p = it->second;
        if (!fp.IsValid() || fp.GetClearenceFlag() == p.want) { it = pendingClearance_.erase(it); continue; }
        if (now < p.checkAt) { ++it; continue; }
        if (!p.scratchTried) {
            // The tag function did not take: try the scratchpad words and look again shortly.
            ScratchCommand(fp, p.want ? "CLEA" : "NOTC");
            p.scratchTried = true;
            p.checkAt = now + 3000;
            ++it;
            continue;
        }
        Broadcast({{"type", "error"}, {"message", it->first + ": EuroScope did not change the clearance flag"}});
        it = pendingClearance_.erase(it);
    }
    for (auto it = pendingGround_.begin(); it != pendingGround_.end();) {
        CFlightPlan fp = FlightPlanSelect(it->first.c_str());
        const std::string& want = it->second.first;
        if (!fp.IsValid() || NormalGround(Str(fp.GetGroundState())) == want) { it = pendingGround_.erase(it); continue; }
        if (now < it->second.second) { ++it; continue; }
        Broadcast({{"type", "error"}, {"message", it->first + ": EuroScope did not accept ground state " +
                                                      (want.empty() ? std::string("NONE") : want)}});
        it = pendingGround_.erase(it);
    }
    for (auto it = pendingNote_.begin(); it != pendingNote_.end();) {
        CFlightPlan fp = FlightPlanSelect(it->first.c_str());
        const std::string& want = it->second.first;
        if (!fp.IsValid() || Upper(Trim(Str(fp.GetControllerAssignedData().GetScratchPadString()))) == want) {
            it = pendingNote_.erase(it); continue;
        }
        if (now < it->second.second) { ++it; continue; }
        Broadcast({{"type", "error"}, {"message", it->first + ": EuroScope took \"" + want +
                                                      "\" as a command (for example a direct-to point), not as a note"}});
        it = pendingNote_.erase(it);
    }
}

void StripsPlugin::CheckPendingSquawks() {
    ULONGLONG now = GetTickCount64();
    for (auto it = pendingSquawk_.begin(); it != pendingSquawk_.end();) {
        const std::string& cs = it->first;
        auto& p = it->second;
        CFlightPlan fp = FlightPlanSelect(cs.c_str());
        std::string sq = fp.IsValid() ? Str(fp.GetControllerAssignedData().GetSquawk()) : "";
        bool done = fp.IsValid() && !sq.empty() && sq != p.before;
        if (!done && fp.IsValid() && now < p.deadline) { ++it; continue; }
        if (sessions_.count(p.client)) {
            if (done) SendTo(p.client, {{"type", "ack"}, {"id", p.id}});
            else SendTo(p.client, {{"type", "error"}, {"id", p.id},
                                   {"message", fp.IsValid() ? "CCAMS did not assign a squawk to " + cs +
                                                                  ". Is the CCAMS plugin loaded? (.strips ccams)"
                                                            : cs + " is gone"}});
        }
        if (done) { lastSent_.erase(cs); UpdateOne(fp); }
        it = pendingSquawk_.erase(it);
    }
}

std::string StripsPlugin::SetSquawk(CFlightPlan& fp, const json& msg) {
    std::string mode = msg.value("mode", "");
    std::string code;
    if (mode == "vfr") code = "7000";
    else if (mode == "manual") {
        code = msg.value("code", "");
        if (code.size() != 4 || code.find_first_not_of("01234567") != std::string::npos)
            return "Squawk must be four digits from 0 to 7";
    } else {
        return "unknown squawk mode " + mode;
    }
    return fp.GetControllerAssignedData().SetSquawk(code.c_str()) ? "" : "EuroScope refused squawk " + code;
}

// ---------------------------------------------------------------------------
// Flight plan changes from the tablet's flight plan dialog (AMEND)

namespace {
// "FL370", "370", "A050", "5000" -> feet
int ParseLevel(std::string v) {
    v = Upper(Trim(v));
    bool alt = false;
    if (v.rfind("FL", 0) == 0) v = v.substr(2);
    else if (!v.empty() && (v[0] == 'A' || v[0] == 'F')) { alt = v[0] == 'A'; v = v.substr(1); }
    if (v.empty() || v.find_first_not_of("0123456789") != std::string::npos) return -1;
    int n = atoi(v.c_str());
    return (alt || n < 1000) ? n * 100 : n;
}
} // namespace

std::string StripsPlugin::Amend(CFlightPlan& fp, const json& c) {
    CFlightPlanData d = fp.GetFlightPlanData();
    std::string bad;
    auto str = [&](const char* k) { return Upper(Trim(c[k].is_string() ? c[k].get<std::string>() : c[k].dump())); };
    auto check = [&](bool ok, const char* what) { if (!ok) bad += (bad.empty() ? "" : ", ") + std::string(what); };

    if (c.contains("aircraft")) check(d.SetAircraftInfo(str("aircraft").c_str()), "aircraft");
    if (c.contains("rules")) check(d.SetPlanType(str("rules").c_str()), "rules");
    if (c.contains("adep")) check(d.SetOrigin(str("adep").c_str()), "departure");
    if (c.contains("ades")) check(d.SetDestination(str("ades").c_str()), "destination");
    if (c.contains("altn")) check(d.SetAlternate(str("altn").c_str()), "alternate");
    if (c.contains("tas")) check(d.SetTrueAirspeed(atoi(str("tas").c_str())), "TAS");
    if (c.contains("rfl")) {
        int feet = ParseLevel(str("rfl"));
        check(feet > 0 && d.SetFinalAltitude(feet), "RFL");
    }
    if (c.contains("eobt")) check(d.SetEstimatedDepartureTime(str("eobt").c_str()), "EOBT");
    if (c.contains("eet")) {
        std::string e = str("eet");
        bool ok = e.size() == 4 && e.find_first_not_of("0123456789") == std::string::npos;
        check(ok && d.SetEnrouteHours(e.substr(0, 2).c_str()) && d.SetEnrouteMinutes(e.substr(2).c_str()), "EET");
    }
    if (c.contains("route")) check(d.SetRoute(str("route").c_str()), "route");
    if (c.contains("remarks")) {
        std::string rmk = c["remarks"].is_string() ? Trim(c["remarks"].get<std::string>()) : "";
        check(d.SetRemarks(rmk.c_str()), "remarks");
    }
    if (!d.AmendFlightPlan()) return "EuroScope refused the flight plan amendment";

    if (c.contains("squawk")) {
        std::string sq = str("squawk");
        bool ok = sq.size() == 4 && sq.find_first_not_of("01234567") == std::string::npos;
        check(ok && fp.GetControllerAssignedData().SetSquawk(sq.c_str()), "squawk");
    }
    return bad.empty() ? "" : "EuroScope refused: " + bad;
}

// ---------------------------------------------------------------------------
// Callsign and aerodrome names for the info popup

namespace {
std::string ModuleDir() {
    HMODULE h = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(&ModuleDir), &h);
    char path[MAX_PATH] = {};
    GetModuleFileNameA(h, path, MAX_PATH);
    return std::filesystem::path(path).parent_path().string();
}

// Tab separated lines; ';' starts a comment. Calls f(fields) per line.
template <class F>
bool ReadTabFile(const std::filesystem::path& p, F f) {
    std::ifstream in(p);
    if (!in) return false;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == ';') continue;
        std::vector<std::string> cols;
        size_t a = 0;
        for (size_t b; (b = line.find('\t', a)) != std::string::npos; a = b + 1) cols.push_back(Trim(line.substr(a, b - a)));
        cols.push_back(Trim(line.substr(a)));
        f(cols);
    }
    return true;
}
} // namespace

void StripsPlugin::LoadIcaoFiles() {
    if (icaoLoaded_) return;
    icaoLoaded_ = true;
    airlines_.clear();
    airportNames_.clear();
    namespace fs = std::filesystem;
    // Look where sector packages usually keep them: next to the plugin, a few folders up,
    // in their ICAO / Data subfolders, or in the EuroScope program folder.
    std::vector<fs::path> dirs;
    if (!icaoFolder_.empty()) dirs.push_back(icaoFolder_);
    fs::path d = ModuleDir();
    for (int up = 0; up < 4 && !d.empty(); ++up, d = d.parent_path())
        for (const char* sub : {"", "ICAO", "Data", "DataFiles", "NavData"}) dirs.push_back(*sub ? d / sub : d);
    char exe[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    dirs.push_back(fs::path(exe).parent_path());

    std::error_code ec;
    for (auto& dir : dirs) {
        if (!fs::exists(dir / "ICAO_Airlines.txt", ec)) continue;
        ReadTabFile(dir / "ICAO_Airlines.txt", [&](const std::vector<std::string>& c) {
            if (c.size() >= 3 && !c[0].empty()) airlines_[Upper(c[0])] = {c[1], c[2]};
        });
        ReadTabFile(dir / "ICAO_Airports.txt", [&](const std::vector<std::string>& c) {
            if (c.size() >= 2 && !c[0].empty()) airportNames_[Upper(c[0])] = {c[1], c.size() >= 3 ? c[2] : ""};
        });
        icaoFolder_ = dir.string();
        break;
    }
    // City, airport name and country for every ICAO code, from OurAirports: shipped next to the DLL
    // (built from ourairports.com/data on each GitHub build). Wins over ICAO_Airports.txt, which
    // has no city.
    ourAirports_.clear();
    ReadTabFile(fs::path(ModuleDir()) / "ECStrips_Airports.txt", [&](const std::vector<std::string>& c) {
        if (c.size() >= 3 && c[0].size() == 4)
            ourAirports_[Upper(c[0])] = {c[1], c[2], c.size() >= 4 ? c[3] : ""};
    });
}

json StripsPlugin::InfoJson(CFlightPlan& fp) {
    LoadIcaoFiles();
    CFlightPlanData d = fp.GetFlightPlanData();
    std::string cs = Upper(Str(fp.GetCallsign()));
    std::string adep = Upper(Str(d.GetOrigin())), ades = Upper(Str(d.GetDestination()));
    // The airline is the leading letters of a callsign like RYR8KP (three letters, then a digit).
    std::string prefix = cs.size() > 3 && isalpha((unsigned char)cs[0]) && isalpha((unsigned char)cs[1]) &&
                                 isalpha((unsigned char)cs[2]) && isdigit((unsigned char)cs[3])
                             ? cs.substr(0, 3) : "";
    auto al = airlines_.find(prefix);
    auto oa = [&](const std::string& icao) -> const AirportInfo* {
        auto it = ourAirports_.find(icao);
        return it == ourAirports_.end() ? nullptr : &it->second;
    };
    auto name = [&](const std::string& icao) {
        if (auto a = oa(icao); a && !a->name.empty()) return a->name;
        auto it = airportNames_.find(icao);
        return it == airportNames_.end() ? std::string() : it->second.first;
    };
    auto city = [&](const std::string& icao) {
        if (auto a = oa(icao)) return a->city; // OurAirports: the city it serves ("" when it has none)
        return std::string();                  // ICAO_Airports.txt has no city (its 3rd column is the country)
    };
    auto country = [&](const std::string& icao) {
        if (auto a = oa(icao); a && !a->country.empty()) return a->country;
        auto it = airportNames_.find(icao);
        return it == airportNames_.end() ? std::string() : it->second.second;
    };
    return {
        {"callsign", Str(fp.GetCallsign())},
        {"airlineCode", prefix},
        {"airline", al == airlines_.end() ? "" : al->second.first},
        {"telephony", al == airlines_.end() ? "" : al->second.second},
        {"adep", adep}, {"adepName", name(adep)}, {"adepCity", city(adep)}, {"adepCountry", country(adep)},
        {"ades", ades}, {"adesName", name(ades)}, {"adesCity", city(ades)}, {"adesCountry", country(ades)},
        {"icaoFilesFound", !airlines_.empty()},
    };
}

// ---------------------------------------------------------------------------
// Stands (Ground Radar plugin)

namespace {
// "46.2395" or sector file style "N046.14.22.400".
double ParseCoord(std::string s) {
    s = Trim(s);
    if (s.empty()) return 0;
    char h = (char)toupper((unsigned char)s[0]);
    if (h == 'N' || h == 'S' || h == 'E' || h == 'W') {
        double part[4] = {};
        int n = 0;
        std::stringstream ss(s.substr(1));
        std::string x;
        while (n < 4 && std::getline(ss, x, '.')) part[n++] = atof(x.c_str());
        double v = part[0] + part[1] / 60 + (part[2] + part[3] / 1000) / 3600;
        return h == 'S' || h == 'W' ? -v : v;
    }
    return atof(s.c_str());
}

bool InPolygon(const std::vector<std::pair<double, double>>& poly, double lat, double lon) {
    bool in = false;
    for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        auto [yi, xi] = poly[i];
        auto [yj, xj] = poly[j];
        if ((yi > lat) != (yj > lat) && lon < (xj - xi) * (lat - yi) / (yj - yi) + xi) in = !in;
    }
    return in;
}

std::vector<std::string> SplitColon(const std::string& s) {
    std::vector<std::string> out;
    std::stringstream ss(s);
    std::string x;
    while (std::getline(ss, x, ':')) out.push_back(Trim(x));
    return out;
}
} // namespace

// Wingspan limits of the aerodrome reference code letters (element 2): A < 15 m, B < 24, C < 36,
// D < 52, E < 65, F < 80. max: the largest span the letter allows; min: the smallest.
// Anything that is not a letter is a wingspan in metres.
double CodeSpan(const std::string& v, bool min) {
    static const double lim[] = {0, 15, 24, 36, 52, 65, 80};
    std::string u = Upper(Trim(v));
    if (u.size() == 1 && u[0] >= 'A' && u[0] <= 'F') {
        int i = u[0] - 'A';
        return min ? lim[i] : lim[i + 1] - 0.001;
    }
    return atof(u.c_str());
}

// GRpluginStands.txt: "STAND:ICAO:NAME" followed by COORD:lat:lon lines (a polygon) or
// "STAND:ICAO:NAME:lat:lon:radius" (metres), plus lines like WTC:M that apply to the stand above.
void StripsPlugin::LoadStands() {
    if (standsLoaded_) return;
    standsLoaded_ = true;
    standDefs_.clear();
    standFile_.clear();
    namespace fs = std::filesystem;
    std::error_code ec;
    std::vector<fs::path> dirs;
    if (!grpFolder_.empty()) dirs.push_back(grpFolder_);
    // Usually next to GRplugin.dll in the sector package: look near this plugin, a few folders deep.
    fs::path d = ModuleDir();
    for (int up = 0; up < 3 && !d.empty(); ++up, d = d.parent_path()) dirs.push_back(d);
    fs::path found;
    for (auto& dir : dirs) {
        if (fs::exists(dir / "GRpluginStands.txt", ec)) { found = dir / "GRpluginStands.txt"; break; }
    }
    if (found.empty()) {
        int seen = 0;
        for (auto& dir : dirs) {
            for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec);
                 !ec && it != fs::recursive_directory_iterator() && seen < 20000; it.increment(ec), ++seen) {
                if (it.depth() > 3) { it.disable_recursion_pending(); continue; }
                if (it->path().filename() == "GRpluginStands.txt") { found = it->path(); break; }
            }
            if (!found.empty()) break;
        }
    }
    if (found.empty()) return;
    standFile_ = found.string();
    // GROUP:name:item:item... lines can stand for a list anywhere a list is expected ("GROUP_name").
    std::vector<std::string> lines;
    {
        std::ifstream in(found);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::string t = Trim(line);
            if (t.empty() || t.rfind("//", 0) == 0 || t[0] == ';') continue;
            lines.push_back(t);
        }
    }
    std::map<std::string, std::vector<std::string>> groups;
    for (auto& t : lines) {
        auto f = SplitColon(t);
        if (Upper(f[0]) == "GROUP" && f.size() >= 2)
            groups[Upper(f[1])] = std::vector<std::string>(f.begin() + 2, f.end());
    }
    auto list = [&](const std::string& s) {
        std::vector<std::string> out;
        std::stringstream ss(s);
        std::string x;
        while (std::getline(ss, x, ',')) {
            x = Upper(Trim(x));
            if (x.rfind("GROUP_", 0) == 0) {
                for (auto& g : groups[x.substr(6)]) out.push_back(Upper(Trim(g)));
            } else if (!x.empty()) out.push_back(x);
        }
        return out;
    };
    // "C" -> the code letter's wingspan limits; a number -> that wingspan.
    auto spanMax = [](const std::string& v) { return CodeSpan(v, false); };
    auto spanMin = [](const std::string& v) { return CodeSpan(v, true); };
    auto range = [](const std::vector<std::string>& f, double& lo, double& hi) {
        if (f.size() >= 3) { lo = atof(f[1].c_str()); hi = atof(f[2].c_str()); }
        else if (f.size() == 2) hi = atof(f[1].c_str());
    };
    int cur = -1;
    for (auto& t : lines) {
        auto f = SplitColon(t);
        std::string key = Upper(f[0]);
        if (key == "STAND" && f.size() >= 3) {
            StandDef s;
            s.apt = Upper(f[1]);
            s.name = Upper(f[2]);
            if (f.size() >= 6) {
                s.lat = ParseCoord(f[3]);
                s.lon = ParseCoord(f[4]);
                s.radiusNm = atof(f[5].c_str()) / 1852.0;
            }
            standDefs_.push_back(s);
            cur = (int)standDefs_.size() - 1;
            continue;
        }
        if (cur < 0) continue;
        StandDef& s = standDefs_[cur];
        std::string v = f.size() >= 2 ? f[1] : "";
        if (key == "COORD" && f.size() >= 3) s.poly.push_back({ParseCoord(f[1]), ParseCoord(f[2])});
        else if (key == "COPY") {
            // A new stand as a copy of this one, without its flight-specific restrictions.
            StandDef c = s;
            c.adep.clear(); c.notAdep.clear(); c.callsign.clear(); c.notCallsign.clear();
            c.schengen = c.nonSchengen = false;
            standDefs_.push_back(c);
            cur = (int)standDefs_.size() - 1;
        }
        else if (key == "MANUAL") s.manual = true;
        else if (key == "AREA") s.area = true;
        else if (key == "PRIORITY") s.priority = atoi(v.c_str());
        else if (key == "USE") s.use = Upper(v);
        else if (key == "WTC") s.wtc = Upper(v);
        else if (key == "NOTWTC") s.notWtc = Upper(v);
        else if (key == "ENGINETYPE") s.eng = Upper(v);
        else if (key == "NOTENGINETYPE") s.notEng = Upper(v);
        else if (key == "SCHENGEN") s.schengen = true;
        else if (key == "NON-SCHENGEN" || key == "NONSCHENGEN") s.nonSchengen = true;
        else if (key == "ATYP") for (auto& x : list(v)) s.atyp.push_back(x);
        else if (key == "NOTATYP") for (auto& x : list(v)) s.notAtyp.push_back(x);
        else if (key == "CALLSIGN") for (auto& x : list(v)) s.callsign.push_back(x);
        else if (key == "NOTCALLSIGN") for (auto& x : list(v)) s.notCallsign.push_back(x);
        else if (key == "ADEP") for (auto& x : list(v)) s.adep.push_back(x);
        else if (key == "NOTADEP") for (auto& x : list(v)) s.notAdep.push_back(x);
        else if (key == "WINGSPAN") range(f, s.spanMin, s.spanMax);
        else if (key == "LENGTH") range(f, s.lenMin, s.lenMax);
        else if (key == "HEIGHT") range(f, s.heightMin, s.heightMax);
        else if (key == "MTOW") range(f, s.mtowMin, s.mtowMax);
        else if (key == "CODE") {
            if (f.size() >= 3) { s.spanMin = spanMin(f[1]); s.spanMax = spanMax(f[2]); }
            else if (f.size() == 2) s.spanMax = spanMax(f[1]);
        }
        else if (key == "BLOCKS" && f.size() >= 2) {
            StandDef::Block bl;
            bl.stands = list(f[1]);
            if (f.size() >= 3) bl.span = f[2] == "-1" ? -1 : spanMax(f[2]);
            if (f.size() >= 4) bl.length = atof(f[3].c_str());
            s.blocks.push_back(bl);
        }
    }
    LoadAircraftInfo(found.parent_path().string());
    for (auto& s : standDefs_) {
        if (s.poly.empty()) continue;
        double la = 0, lo = 0;
        for (auto& p : s.poly) { la += p.first; lo += p.second; }
        s.lat = la / s.poly.size();
        s.lon = lo / s.poly.size();
    }
}

const StripsPlugin::StandDef* StripsPlugin::StandAt(const std::string& apt, const CPosition& p) {
    LoadStands();
    const StandDef* best = nullptr;
    double bestNm = 1e9;
    for (auto& s : standDefs_) {
        if (!apt.empty() && s.apt != apt) continue;
        if (s.poly.size() >= 3) {
            if (InPolygon(s.poly, p.m_Latitude, p.m_Longitude)) return &s;
            continue;
        }
        CPosition c;
        c.m_Latitude = s.lat;
        c.m_Longitude = s.lon;
        double nm = p.DistanceTo(c);
        if (nm <= std::max(s.radiusNm, 0.008) && nm < bestNm) { best = &s; bestNm = nm; }
    }
    return best;
}

std::string StripsPlugin::StandAuto(CFlightPlan& fp) {
    LoadStands();
    CFlightPlanData d = fp.GetFlightPlanData();
    std::string cs = Str(fp.GetCallsign());
    std::string kind;
    IsMine(fp, kind);
    if (kind != "arr") {
        // Departure: the stand the aircraft stands on.
        CRadarTarget rt = fp.GetCorrelatedRadarTarget();
        if (!rt.IsValid()) return "";
        const StandDef* s = StandAt(Upper(Str(d.GetOrigin())), rt.GetPosition().GetPosition());
        return s ? s->name : "";
    }
    // Arrival: like Ground Radar's own automatic assignment. A free stand (not given to a flight,
    // nobody standing on it, not blocked by a neighbour) whose rules fit the flight: size from
    // GRpluginAircraftInfo.txt, type, wake, engine, use, Schengen, ADEP, callsign. Stands with a
    // CALLSIGN line for this flight first, then by PRIORITY, then in file order. If nothing fits,
    // the callsign, use, ADEP and Schengen rules are lifted, as Ground Radar does.
    std::string ades = Upper(Str(d.GetDestination()));
    std::set<std::string> taken = TakenStands(ades, cs);
    Flight f = FlightOf(fp);
    for (int relax = 0; relax < 3; ++relax) {
        const StandDef* best = nullptr;
        int bestRank = -1000;
        for (auto& s : standDefs_) {
            if (s.apt != ades || s.manual || (!s.area && taken.count(s.name))) continue;
            if (!Fits(s, f, relax)) continue;
            int rank = s.priority + (relax == 0 && !s.callsign.empty() ? 100 : 0);
            if (rank > bestRank) { best = &s; bestRank = rank; }
        }
        if (best) return best->name;
    }
    return "";
}

namespace {
bool Starts(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }
// ATYP item: "A320" exact, "A3*" any type starting with A3 and longer than it.
bool TypeMatch(const std::string& type, const std::string& item) {
    if (!item.empty() && item.back() == '*') {
        std::string p = item.substr(0, item.size() - 1);
        return type.size() > p.size() && Starts(type, p);
    }
    return type == item;
}
bool AnyType(const std::string& type, const std::vector<std::string>& l) {
    for (auto& x : l) if (TypeMatch(type, x)) return true;
    return false;
}
bool AnyPrefix(const std::string& s, const std::vector<std::string>& l) {
    for (auto& x : l) if (Starts(s, x)) return true;
    return false;
}
bool InRange(double v, double lo, double hi) { return v >= lo && (hi <= 0 || v <= hi); }
} // namespace

// GRpluginAircraftInfo.txt: TYPE<TAB>wingspan<TAB>length<TAB>height<TAB>MTOW<TAB>use letters.
// GRpluginOperatorInfo.txt: callsign prefix<TAB>use letters (or Mil).
void StripsPlugin::LoadAircraftInfo(const std::string& dir) {
    aircraftInfo_.clear();
    operatorUse_.clear();
    namespace fs = std::filesystem;
    auto read = [](const fs::path& p, auto f) {
        std::ifstream in(p);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty() || line[0] == ';' || line.rfind("//", 0) == 0) continue;
            std::vector<std::string> c;
            std::stringstream ss(line);
            std::string x;
            while (std::getline(ss, x, '\t')) if (!Trim(x).empty()) c.push_back(Trim(x));
            if (!c.empty()) f(c);
        }
    };
    read(fs::path(dir) / "GRpluginAircraftInfo.txt", [&](const std::vector<std::string>& c) {
        if (c.size() < 5) return;
        AircraftInfo a;
        a.span = atof(c[1].c_str()); a.length = atof(c[2].c_str());
        a.height = atof(c[3].c_str()); a.mtow = atof(c[4].c_str());
        a.use = c.size() >= 6 ? Upper(c[5]) : "";
        aircraftInfo_[Upper(c[0])] = a;
    });
    read(fs::path(dir) / "GRpluginOperatorInfo.txt", [&](const std::vector<std::string>& c) {
        if (c.size() >= 2) operatorUse_[Upper(c[0])] = Upper(c[1]) == "MIL" ? "MTI" : Upper(c[1]);
    });
}

StripsPlugin::Flight StripsPlugin::FlightOf(CFlightPlan& fp) {
    CFlightPlanData d = fp.GetFlightPlanData();
    Flight f;
    f.cs = Upper(Str(fp.GetCallsign()));
    f.type = Upper(Str(d.GetAircraftFPType()));
    f.wtc = (char)toupper((unsigned char)d.GetAircraftWtc());
    f.eng = (char)toupper((unsigned char)d.GetEngineType());
    f.adep = Upper(Str(d.GetOrigin()));
    auto ai = aircraftInfo_.find(f.type);
    if (ai != aircraftInfo_.end()) {
        f.span = ai->second.span; f.length = ai->second.length;
        f.height = ai->second.height; f.mtow = ai->second.mtow;
        f.use = ai->second.use;
    }
    // Unknown wingspan: Ground Radar's defaults by wake category.
    if (f.span <= 0) f.span = f.wtc == 'L' ? 14 : f.wtc == 'M' ? 35 : f.wtc == 'H' ? 64 : f.wtc == 'J' ? 79 : 0;
    // Use: the operator's (by callsign) wins; CARGO in the remarks makes it cargo; default airliner.
    for (auto& op : operatorUse_)
        if (Starts(f.cs, op.first)) {
            f.use = !f.use.empty() && op.second.find(f.use[0]) != std::string::npos ? f.use.substr(0, 1) : op.second;
            break;
        }
    if (Upper(Str(d.GetRemarks())).find("CARGO") != std::string::npos) f.use = "C";
    if (f.use.empty()) f.use = "A";
    // Schengen: ICAO prefixes of the Schengen area (Ground Radar's default list).
    static const char* kSchengen[] = {"BI", "EB", "ED", "EE", "EF", "EH", "EK", "EL", "EN", "EP", "ES", "ET",
                                      "EV", "EY", "GC", "LE", "LF", "LG", "LH", "LI", "LJ", "LK", "LM", "LO",
                                      "LP", "LS", "LZ"};
    for (auto* p : kSchengen) if (Starts(f.adep, p)) f.schengen = true;
    if (f.adep == "ENAS" || f.adep == "ENSA" || f.adep == "ENSB") f.schengen = false;
    return f;
}

// relax 0: all rules; 1: without CALLSIGN; 2: also without NOTCALLSIGN, USE, ADEP, NOTADEP, Schengen.
bool StripsPlugin::Fits(const StandDef& s, const Flight& f, int relax) {
    if (relax == 0 && !s.callsign.empty() && !AnyPrefix(f.cs, s.callsign)) return false;
    if (relax < 2) {
        if (!s.notCallsign.empty() && AnyPrefix(f.cs, s.notCallsign)) return false;
        if (!s.use.empty() && s.use.find_first_of(f.use) == std::string::npos) return false;
        if (!s.adep.empty() && !AnyPrefix(f.adep, s.adep)) return false;
        if (!s.notAdep.empty() && AnyPrefix(f.adep, s.notAdep)) return false;
        if (s.schengen && !f.schengen) return false;
        if (s.nonSchengen && f.schengen) return false;
    }
    if (!s.atyp.empty() && !AnyType(f.type, s.atyp)) return false;
    if (!s.notAtyp.empty() && AnyType(f.type, s.notAtyp)) return false;
    if (!s.wtc.empty() && f.wtc && s.wtc.find(f.wtc) == std::string::npos) return false;
    if (!s.notWtc.empty() && f.wtc && s.notWtc.find(f.wtc) != std::string::npos) return false;
    if (!s.eng.empty() && f.eng && s.eng.find(f.eng) == std::string::npos) return false;
    if (!s.notEng.empty() && f.eng && s.notEng.find(f.eng) != std::string::npos) return false;
    if (!InRange(f.span, s.spanMin, s.spanMax)) return false;
    if (!InRange(f.length, s.lenMin, s.lenMax)) return false;
    if (!InRange(f.height, s.heightMin, s.heightMax)) return false;
    if (!InRange(f.mtow, s.mtowMin, s.mtowMax)) return false;
    return true;
}

// Stands at an airport that cannot be given out: given to another flight, an aircraft standing on
// them, or blocked by such a stand (BLOCKS, depending on the size of the aircraft on it).
std::set<std::string> StripsPlugin::TakenStands(const std::string& apt, const std::string& exceptCs) {
    LoadStands();
    std::map<std::string, Flight> used; // stand -> aircraft on it or given it
    for (auto& kv : stands_) {
        if (kv.first == exceptCs) continue;
        CFlightPlan fp = FlightPlanSelect(kv.first.c_str());
        if (!fp.IsValid()) continue;
        CFlightPlanData d = fp.GetFlightPlanData();
        std::string kind;
        IsMine(fp, kind);
        if (Upper(Str(kind == "arr" ? d.GetDestination() : d.GetOrigin())) == apt) used[kv.second] = FlightOf(fp);
    }
    auto ap = airportPos_.find(apt);
    for (CRadarTarget rt = RadarTargetSelectFirst(); rt.IsValid(); rt = RadarTargetSelectNext(rt)) {
        if (rt.GetPosition().GetReportedGS() > 5) continue;
        CPosition p = rt.GetPosition().GetPosition();
        if (ap != airportPos_.end() && p.DistanceTo(ap->second) > 5) continue;
        const StandDef* s = StandAt(apt, p);
        if (!s || s->area) continue;
        CFlightPlan fp = rt.GetCorrelatedFlightPlan();
        Flight f;
        if (fp.IsValid()) f = FlightOf(fp);
        used[s->name] = f;
    }
    std::set<std::string> out;
    for (auto& u : used) {
        out.insert(u.first);
        for (auto& s : standDefs_) {
            if (s.apt != apt || s.name != u.first) continue;
            for (auto& bl : s.blocks) {
                bool big = bl.span < 0 && bl.length < 0;                     // always blocks
                if (bl.span >= 0 && u.second.span > bl.span) big = true;     // only for a wide aircraft
                if (bl.length >= 0 && u.second.length > bl.length) big = true; // or a long one
                if (big) out.insert(bl.stands.begin(), bl.stands.end());
            }
        }
    }
    return out;
}

// A stand set on a tablet or in the strip windows. Ground Radar and other controllers learn it the
// way Ground Radar itself shares stands: "GRP/S/<stand>" in the scratchpad for a moment.
void StripsPlugin::SetStand(CFlightPlan& fp, const std::string& stand) {
    std::string cs = Str(fp.GetCallsign());
    if (stand.empty()) stands_.erase(cs);
    else {
        stands_[cs] = stand;
        ScratchCommand(fp, "GRP/S/" + stand);
    }
    BroadcastOccupiedStands();
}

// Stands not free, per airport: given to a flight, an aircraft standing on it, or blocked. Sent when it
// changes, so the stand pickers offer free stands only.
json StripsPlugin::OccupiedStands() {
    json out = json::object();
    LoadStands();
    if (standDefs_.empty()) return out;
    for (auto& apt : airports_) {
        auto taken = TakenStands(apt, "");
        if (!taken.empty()) out[apt] = std::vector<std::string>(taken.begin(), taken.end());
    }
    return out;
}

void StripsPlugin::BroadcastOccupiedStands() {
    json occ = OccupiedStands();
    std::string dump = occ.dump();
    if (dump == lastOccupied_) return;
    lastOccupied_ = dump;
    Broadcast({{"type", "standsOccupied"}, {"data", occ}});
}

// ---------------------------------------------------------------------------
// Arrivals from the VATSIM network data

void StripsPlugin::FeedLoop() {
    for (;;) {
        std::set<std::string> apts;
        {
            std::lock_guard<std::mutex> lk(feedMu_);
            if (feedStop_) return;
            apts = feedAirports_;
        }
        if (!apts.empty()) {
            std::string body = HttpGet(L"data.vatsim.net", L"/v3/vatsim-data.json", 64u << 20);
            json data = json::parse(body, nullptr, false);
            if (data.is_object() && data.contains("pilots") && data["pilots"].is_array()) {
                std::map<std::string, FeedFlight> out;
                for (auto& p : data["pilots"]) {
                    if (!p.is_object() || !p.contains("flight_plan") || !p["flight_plan"].is_object()) continue;
                    const json& fpl = p["flight_plan"];
                    FeedFlight f;
                    f.ades = Upper(fpl.value("arrival", ""));
                    if (!apts.count(f.ades)) continue;
                    f.cs = p.value("callsign", "");
                    f.lat = p.value("latitude", 0.0);
                    f.lon = p.value("longitude", 0.0);
                    f.gs = p.value("groundspeed", 0);
                    f.alt = p.value("altitude", 0);
                    f.squawk = p.value("transponder", "");
                    f.type = fpl.value("aircraft_short", "");
                    f.adep = Upper(fpl.value("departure", ""));
                    f.route = fpl.value("route", "");
                    f.rules = fpl.value("flight_rules", "");
                    f.assignedSquawk = fpl.value("assigned_transponder", "");
                    f.deptime = fpl.value("deptime", "");
                    std::string a = Upper(fpl.value("altitude", ""));
                    f.rfl = a.rfind("FL", 0) == 0 ? atoi(a.c_str() + 2) * 100 : atoi(a.c_str());
                    if (f.assignedSquawk == "0000") f.assignedSquawk.clear();
                    if (!f.cs.empty()) out[f.cs] = f;
                }
                std::lock_guard<std::mutex> lk(feedMu_);
                feed_ = std::move(out);
            }
        }
        std::unique_lock<std::mutex> lk(feedMu_);
        feedCv_.wait_for(lk, std::chrono::seconds(30), [this] { return feedStop_; });
        if (feedStop_) return;
    }
}

// Feed arrivals within range that EuroScope does not have yet get a strip (read only until
// EuroScope knows the flight; then its own strip takes over).
void StripsPlugin::ScanFeed(std::set<std::string>& seen) {
    std::map<std::string, FeedFlight> feed;
    {
        std::lock_guard<std::mutex> lk(feedMu_);
        feedAirports_ = airports_;
        feed = feed_;
    }
    for (auto& kv : feed) {
        const FeedFlight& f = kv.second;
        if (seen.count(f.cs) || history_.count(f.cs) || !airports_.count(f.ades)) continue;
        CFlightPlan fp = FlightPlanSelect(f.cs.c_str());
        if (fp.IsValid()) continue; // EuroScope knows it: its own rules decide
        auto ap = airportPos_.find(f.ades);
        if (ap == airportPos_.end()) continue;
        CPosition pos;
        pos.m_Latitude = f.lat;
        pos.m_Longitude = f.lon;
        double nm = pos.DistanceTo(ap->second);
        if (nm >= arrivalRangeNm_) continue;
        seen.insert(f.cs);
        feedStrips_.insert(f.cs);
        json s = FeedStrip(f, nm);
        std::string body = Dump(s);
        auto it = lastSent_.find(f.cs);
        if (it != lastSent_.end() && it->second == body) continue;
        lastSent_[f.cs] = body;
        s["rev"] = ++rev_[f.cs];
        Broadcast({{"type", "strip"}, {"strip", s}});
    }
}

json StripsPlugin::FeedStrip(const FeedFlight& f, double distNm) {
    return {
        {"callsign", f.cs}, {"kind", "arr"}, {"bay", BayFor("arr")}, {"source", "vatsim"},
        {"type", f.type}, {"wake", ""}, {"flightRules", f.rules},
        {"adep", f.adep}, {"ades", f.ades}, {"rwy", ""}, {"sid", ""}, {"star", ""},
        {"squawk", f.squawk}, {"assignedSquawk", f.assignedSquawk},
        {"rfl", f.rfl}, {"cfl", 0}, {"route", f.route}, {"eobt", f.deptime},
        {"scratch", ""}, {"stand", ""}, {"clearance", false}, {"groundState", ""},
        {"tracking", "none"}, {"trackingBy", ""}, {"handoffTo", ""}, {"handoffToMe", false},
        {"copn", ""}, {"copnTime", ""},
        // Direct distance at the present ground speed: a rough ETA until EuroScope has the flight.
        {"eta", f.gs > 50 ? UtcIn((int)(distNm / f.gs * 60 + 0.5)) : std::string()},
        {"entryTime", ""}, {"releasedLeft", 0},
    };
}
