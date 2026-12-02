#pragma once

#include <windows.h>

#include <deque>
#include <map>
#include <memory>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include <nlohmann/json.hpp>

#include "EuroScopePlugIn.h"
#include "StripWindows.h"
#include "WsServer.h"

class StripsPlugin : public EuroScopePlugIn::CPlugIn {
public:
    StripsPlugin();
    ~StripsPlugin() override;

    // EuroScope callbacks
    void OnFlightPlanFlightPlanDataUpdate(EuroScopePlugIn::CFlightPlan fp) override;
    void OnFlightPlanControllerAssignedDataUpdate(EuroScopePlugIn::CFlightPlan fp, int dataType) override;
    void OnFlightPlanDisconnect(EuroScopePlugIn::CFlightPlan fp) override;
    void OnAirportRunwayActivityChanged() override;
    void OnTimer(int counter) override;
    // Disconnected from VATSIM (or the sweatbox, a playback...): forget every strip, the bay orders
    // and History, here and on every tablet and strip window.
    void PurgeAll();
    bool Connected();
    bool wasConnected_ = false;
    void OnNewMetarReceived(const char* station, const char* fullMetar) override;
    bool OnCompileCommand(const char* command) override;
    EuroScopePlugIn::CRadarScreen* OnRadarScreenCreated(const char* name, bool needRadarContent, bool geoReferenced,
                                                        bool canBeSaved, bool canBeCreated) override;
    // Runs EuroScope tag functions asked for outside a radar screen (the strip windows) from inside
    // the screen's own refresh, where EuroScope expects them.
    void OnScreenRefresh(EuroScopePlugIn::CRadarScreen* screen, int phase);
    std::string pendingFpDialog_; // callsign whose flight plan dialog should open
    ULONGLONG pendingFpAt_ = 0;   // when it was asked for (fallback from OnTimer if no refresh came)
    void OpenFpDialog(EuroScopePlugIn::CRadarScreen* screen, const std::string& cs, const char* how);
    void ScreenClosed(EuroScopePlugIn::CRadarScreen* screen);

    // Called on the main thread from the hidden window when network events arrive.
    void DrainInbox();
    // Four times a second: tell clients when EuroScope's selected aircraft (ASEL) changes.
    void CheckAsel();

    // The strip bays inside EuroScope (.strips show / .strips hide). They are one more client:
    // they get every message a tablet gets, under this client id.
    static constexpr int kLocalClient = -1;
    void ShowWindows(bool on);

private:
    struct Inbound {
        WsServer::Event event;
        int client;
        std::string text;
    };
    struct Session {
        bool authed = false;
        std::string device;
    };

    // Board building
    void RefreshAirports();
    bool IsMine(EuroScopePlugIn::CFlightPlan& fp, std::string& kind);
    nlohmann::json BuildStrip(EuroScopePlugIn::CFlightPlan& fp, const std::string& kind);
    static std::string BayFor(const std::string& kind);
    struct Proc {
        std::string apt, rwy, name;
        bool sid = false, star = false;
    };
    std::vector<Proc> Procedures();
    bool ProcedureExists(bool sid, const std::string& apt, const std::string& rwy, const std::string& name);
    void UpdateOne(EuroScopePlugIn::CFlightPlan fp);
    void FullScan();
    nlohmann::json AirportData();

    // Network
    void OnNetwork(WsServer::Event ev, int client, std::string text); // network thread
    void Handle(int client, const std::string& text);                 // main thread
    void HandleHello(int client, const nlohmann::json& msg);
    void SendInitial(int client, const std::string& token);
    void HandleEdit(int client, const nlohmann::json& msg);
    void Broadcast(const nlohmann::json& msg);
    void SendTo(int client, const nlohmann::json& msg);
    void Reply(int client, const nlohmann::json& msg, const std::string& error);

    nlohmann::json NextControllers(EuroScopePlugIn::CFlightPlan& fp);
    nlohmann::json OtherControllers();
    nlohmann::json FlightPlanJson(EuroScopePlugIn::CFlightPlan& fp);

    // Edits
    std::string ApplyEdit(EuroScopePlugIn::CFlightPlan& fp, const std::string& field, const nlohmann::json& value);
    std::string SetSid(EuroScopePlugIn::CFlightPlan& fp, const std::string& sid, const std::string& rwy);
    std::string SetStar(EuroScopePlugIn::CFlightPlan& fp, const std::string& star, const std::string& rwy);
    std::string SetClearance(EuroScopePlugIn::CFlightPlan& fp, bool on);
    std::string SetGroundState(EuroScopePlugIn::CFlightPlan& fp, const std::string& state);
    void ScratchCommand(EuroScopePlugIn::CFlightPlan& fp, const std::string& command);
    std::string SetSquawk(EuroScopePlugIn::CFlightPlan& fp, const nlohmann::json& msg);
    std::string AutoSquawk(EuroScopePlugIn::CFlightPlan& fp, int client, const nlohmann::json& id);
    void CheckPendingSquawks();
    std::string Amend(EuroScopePlugIn::CFlightPlan& fp, const nlohmann::json& changes);

    // Airline telephony and aerodrome names from EuroScope's ICAO_Airlines.txt / ICAO_Airports.txt
    void LoadIcaoFiles();
    nlohmann::json InfoJson(EuroScopePlugIn::CFlightPlan& fp);
    bool icaoLoaded_ = false;
    std::string icaoFolder_;
    std::map<std::string, std::pair<std::string, std::string>> airlines_; // ICAO -> (name, telephony)
    std::map<std::string, std::pair<std::string, std::string>> airportNames_; // ICAO -> (name, city)
    struct AirportInfo { std::string city, name, country; };                  // UTF-8, from OurAirports
    std::map<std::string, AirportInfo> ourAirports_;                          // ECStrips_Airports.txt

    void Say(const std::string& text);
    void NewPairCode();
    void LoadTokens();
    void SaveTokens();
    void UpdateAnnounce();

    std::unique_ptr<WsServer> server_;
    std::unique_ptr<StripWindows> windows_;
    bool windowsChecked_ = false; // the saved "show the windows" setting is applied on the first timer
    HWND hwnd_ = nullptr;

    std::mutex inboxMu_;
    std::deque<Inbound> inbox_;

    std::map<int, Session> sessions_;
    std::string pairCode_;
    std::set<std::string> tokens_;

    std::set<std::string> airports_;            // controlled airports (upper case ICAO)
    std::set<std::string> manualAirports_;      // set with ".strips apt", overrides active runways
    std::map<std::string, std::string> depRwy_; // airport -> active departure runway
    std::map<std::string, std::string> arrRwy_; // airport -> active arrival runway

    std::map<std::string, std::string> lastSent_;    // callsign -> last strip JSON sent
    std::map<std::string, int> rev_;
    std::map<std::string, std::vector<std::string>> order_; // bay -> callsigns in the order set on a tablet

    int arrivalRangeNm_ = 60;
    int departureRangeNm_ = 30;
    int overflightRangeNm_ = 30;
    // AUTO ASSIGN is done by the CCAMS plugin; its answer comes later (it asks a web server).
    struct PendingSquawk {
        int client;
        nlohmann::json id;
        std::string before;
        ULONGLONG deadline;
    };
    std::map<std::string, PendingSquawk> pendingSquawk_; // callsign -> waiting for CCAMS
    std::string ccamsPlugin_ = "CCAMS";
    int ccamsFunction_ = 871; // CCAMS TAG_FUNC_ASSIGN_SQUAWK_AUTO
    // Released departures/arrivals: grey at the bottom of the bay for historyDelaySec_, then History.
    struct Released {
        ULONGLONG at;          // GetTickCount64 at release
        bool seenFree = false; // EuroScope has shown the flight as not tracked by me since the release
    };
    std::map<std::string, Released> released_;
    std::string lastAsel_;
    std::map<std::string, bool> wasMine_; // callsign -> tracked by me at the last scan (a transfer counts as a release)
    std::map<std::string, std::string> history_;    // callsign -> frozen strip JSON shown in History
    std::vector<std::string> historyOrder_;          // oldest first
    int historyDelaySec_ = 30;                       // ".strips history 30"
    void MoveToHistory(const std::string& cs);
    void EraseHistory(const std::string& cs);
    // Clearance flag set through EuroScope's tag function: EuroScope applies it a moment later,
    // so it is checked again after a few seconds (then the CLEA/NOTC scratchpad words as a fallback).
    struct PendingClearance {
        bool want;
        ULONGLONG checkAt;
        bool scratchTried; // CLEA/NOTC already sent
    };
    std::map<std::string, PendingClearance> pendingClearance_;
    std::map<std::string, std::pair<std::string, ULONGLONG>> pendingGround_; // callsign -> (state, check at)
    // Ground states EuroScope has no word for (STBY, LINE UP), or does not report back
    // under the tablet's name, are kept here so the strip shows what the controller picked. The
    // entry is dropped as soon as EuroScope's own ground state changes from the one recorded.
    struct KeptGround {
        std::string code;    // tablet code
        std::string esRaw;   // EuroScope's GetGroundState() while this entry is valid
        ULONGLONG settleUntil; // EuroScope may still be applying the command until then
    };
    std::map<std::string, KeptGround> keptGround_;
    std::string GroundStateOf(EuroScopePlugIn::CFlightPlan& fp);
    std::map<std::string, std::pair<std::string, ULONGLONG>> pendingNote_;   // callsign -> (note, check at)
    void CheckPendingClearances();
    std::map<std::string, std::string> metars_; // station -> full METAR, from EuroScope
    std::vector<EuroScopePlugIn::CRadarScreen*> screens_; // open radar displays, for EuroScope tag functions
    std::map<std::string, EuroScopePlugIn::CPosition> airportPos_; // controlled airport -> reference point

    // Stands. Ground Radar tells other plugins and controllers a stand through the scratchpad
    // ("GRP/S/<stand>", "GRP/M/<stand>"); its stand file gives where each stand is.
    struct StandDef {
        std::string apt, name;
        double lat = 0, lon = 0, radiusNm = 0;      // centre and radius, or
        std::vector<std::pair<double, double>> poly; // lat/lon polygon
        // Ground Radar's assignment rules ("" / empty / 0 = no restriction).
        bool manual = false, area = false, schengen = false, nonSchengen = false;
        int priority = 0;
        std::string use, wtc, notWtc, eng, notEng;
        std::vector<std::string> atyp, notAtyp, callsign, notCallsign, adep, notAdep;
        double spanMin = 0, spanMax = 0, lenMin = 0, lenMax = 0, heightMin = 0, heightMax = 0, mtowMin = 0, mtowMax = 0;
        struct Block {
            std::vector<std::string> stands;
            double span = -1, length = -1; // block only when the aircraft here is wider / longer (-1 = always)
        };
        std::vector<Block> blocks;
    };
    struct AircraftInfo { double span = 0, length = 0, height = 0, mtow = 0; std::string use; };
    std::map<std::string, AircraftInfo> aircraftInfo_; // type -> GRpluginAircraftInfo.txt
    std::map<std::string, std::string> operatorUse_;   // callsign prefix -> use letters
    struct Flight {
        std::string cs, type, adep, use;
        char wtc = 0, eng = 0;
        double span = 0, length = 0, height = 0, mtow = 0;
        bool schengen = false;
    };
    void LoadAircraftInfo(const std::string& dir);
    Flight FlightOf(EuroScopePlugIn::CFlightPlan& fp);
    bool Fits(const StandDef& s, const Flight& f, int relax);
    std::set<std::string> TakenStands(const std::string& apt, const std::string& exceptCs);
    std::vector<StandDef> standDefs_;
    bool standsLoaded_ = false;
    std::string grpFolder_;                        // ".strips grp <folder>": where GRpluginStands.txt is
    std::string standFile_;                        // the file found
    std::map<std::string, std::string> stands_;    // callsign -> stand
    std::map<std::string, std::string> notes_;     // callsign -> last note that was not a Ground Radar message
    void LoadStands();
    const StandDef* StandAt(const std::string& apt, const EuroScopePlugIn::CPosition& p);
    std::string StandAuto(EuroScopePlugIn::CFlightPlan& fp);
    void SetStand(EuroScopePlugIn::CFlightPlan& fp, const std::string& stand);
    nlohmann::json OccupiedStands();
    void BroadcastOccupiedStands();
    std::string lastOccupied_;
    std::pair<std::string, std::string> CopnOf(EuroScopePlugIn::CFlightPlan& fp);

    // ---- Approach strip set: route points, entry / exit point, exit level and their coordination
    struct RoutePt {
        std::string name;
        int minutes = 0;       // from now
        bool inSector = false; // EuroScope predicts me as the controller there
        int index = 0;         // in the extracted route
    };
    std::vector<RoutePt> RoutePoints(EuroScopePlugIn::CFlightPlan& fp);
    std::string NextControllerOf(EuroScopePlugIn::CFlightPlan& fp);
    void AddApproachFields(EuroScopePlugIn::CFlightPlan& fp, const std::string& kind, nlohmann::json& s);
    // "coord" requests from the strip windows: entry / exit point, cleared level, exit level.
    std::string Coordinate(EuroScopePlugIn::CFlightPlan& fp, const nlohmann::json& msg);
    // EuroScope's coordination states, watched so a strip can show "requested" (pink), and for 20 s
    // "accepted" (yellow) or "refused" (red-orange) after a request of mine was answered.
    struct CoWatch {
        int state = 0;
        bool askedByMe = false; // a request of mine is waiting for its answer
        std::string want;       // what I asked for (point name or level), to tell accepted from refused
        ULONGLONG askedAt = 0;  // when I sent it
        ULONGLONG answeredAt = 0;
        std::string shown;      // "acc" / "ref" for 20 s after the answer
    };
    std::map<std::string, std::map<std::string, CoWatch>> coWatch_; // callsign -> entryPt / entryAlt / exitPt / exitAlt
    std::string CoShow(const std::string& cs, const std::string& key, int state, const std::string& now);
    void CoAsked(const std::string& cs, const std::string& key, const std::string& want);
    struct PendingCfl {
        int alt = 0;
        bool exitSide = false; // asked as exit level (departures) or as entry level (arrivals)
        ULONGLONG at = 0;
    };
    std::map<std::string, PendingCfl> pendingCfl_;   // callsign -> cleared level waiting for the other controller
    std::map<std::string, std::string> exitAltFrom_; // callsign -> "cfl" or "xfl": which field asked the exit level
    std::map<std::string, std::string> entryAltFrom_; // callsign -> "cfl" or "efl": which field asked the entry level
    // callsign -> (level agreed while another controller tracks it, EuroScope's cleared level then)
    std::map<std::string, std::pair<int, int>> agreedCfl_;
    std::map<std::string, std::string> exitOverride_; // callsign -> exit point picked inside my sector
    std::string EtaOf(EuroScopePlugIn::CFlightPlan& fp);
    std::string RealProcName(const std::string& apt, const std::string& name);
    bool IsProcToken(const std::string& apt, const std::string& token);

    // Arrivals from the VATSIM network data (data.vatsim.net, every 30 s), so arrivals still out of
    // EuroScope's range show up too. Within arrivalRangeNm_ of my airport, by direct distance.
    struct FeedFlight {
        std::string cs, type, adep, ades, route, rules, squawk, assignedSquawk, deptime;
        int rfl = 0, alt = 0, gs = 0;
        double lat = 0, lon = 0;
    };
    std::map<std::string, FeedFlight> feed_;    // callsign -> arriving at one of my airports
    std::set<std::string> feedAirports_;        // copy of airports_ for the feed thread
    std::set<std::string> feedStrips_;          // strips shown from the feed only (not in EuroScope)
    std::mutex feedMu_;
    std::condition_variable feedCv_;
    bool feedStop_ = false;
    std::thread feedThread_;
    void FeedLoop();
    void ScanFeed(std::set<std::string>& seen);
    nlohmann::json FeedStrip(const FeedFlight& f, double distNm);
};
