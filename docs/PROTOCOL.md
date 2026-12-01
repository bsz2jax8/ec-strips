# Tablet protocol (v1)

The EuroScope plugin runs a WebSocket server on the PC. The Android app connects
to it over the local network. All messages are UTF-8 JSON text frames with a
`type` field.

## Discovery

The plugin broadcasts a UDP datagram every 2 seconds to `255.255.255.255:47801`:

```json
{"type":"announce","name":"EuroScope LKPR_TWR","port":47800,"version":1}
```

The app listens on UDP 47801 and lists the PCs it hears. The user can also type
an IP address by hand.

## Connection and pairing

1. App opens `ws://<pc-ip>:47800/`.
2. App sends `hello`:
   ```json
   {"type":"hello","version":1,"pairCode":"4821","device":"Galaxy Tab S9"}
   ```
   The 4-digit pair code is shown in EuroScope (`.strips code`). A device that
   paired once gets a `token` back and sends it instead of `pairCode` next time.
3. Plugin replies `welcome` (or `error` and closes):
   ```json
   {"type":"welcome","token":"9f1c…","controller":"LKPR_TWR","airports":["LKPR"]}
   ```
4. Plugin sends a full `snapshot`, then `strip` / `remove` updates as things change.

Both sides send `{"type":"ping"}` every 10 s; a link with no traffic for 30 s is dropped.
The app reconnects with back-off (1, 2, 4, 8 s, max 10 s) and gets a fresh snapshot.

## Strip object

```json
{
  "callsign": "CSA123",
  "kind": "dep",                // dep | arr | over
  "bay": "departures",          // departures | arrivals | other (follows kind; other = every overflight)
  "type": "A320", "wake": "M",
  "adep": "LKPR", "ades": "EGLL",
  "rwy": "24", "sid": "VOZ2B", "star": "",
  "squawk": "2341",             // transponder code now
  "assignedSquawk": "2341",     // code assigned in EuroScope, shown as SSR
  "rfl": 37000, "cfl": 5000,     // feet; cfl 0 = none
  "route": "VOZ2B VOZ UN871 ...",
  "eobt": "1735",
  "scratch": "DE-ICE",           // Ground Radar's "GRP/..." messages are never shown as the note
  "stand": "12",                 // parking stand, "" if none (Ground Radar or set by hand)
  "clearance": true,            // clearance received flag
  "groundState": "TAXI",        // EuroScope ground state, "" if none
  "tracking": "me",             // me | other | none
  "trackingBy": "LKPR_TWR",
  "handoffTo": "",              // transfer from me in progress to this controller
  "handoffToMe": false,         // someone is transferring this flight to me
  "rev": 17                     // increases on every change
}
```

## Server → app

| type | body |
|------|------|
| `snapshot` | `{"strips":[Strip,…]}` |
| `strip` | `{"strip":Strip}`, added or changed |
| `remove` | `{"callsign":"CSA123"}` |
| `airports` | `{"data":{"LKPR":{"depRwy":"24","arrRwy":"24","sids":[{"name":"VOZ2B","rwy":"24"}],"stars":[…],"stands":["1","2","12"]}}}` (`stands`: from Ground Radar's `GRpluginStands.txt`, empty if not found) |
| `ack` | `{"id":"<request id>"}` edit applied |
| `error` | `{"id":"<request id>","message":"…"}` |

## App → server: edits

Every edit has a client-chosen `id` that is echoed in `ack`/`error`.

```json
{"type":"edit","id":"a7","callsign":"CSA123","set":{"cfl":5000}}
```

Settable fields:

| field | EuroScope action |
|-------|------------------|
| `cfl` | `SetClearedAltitude(cfl)` (feet) |
| `scratch` | `SetScratchPadString` (visible to other controllers), stored with a leading space so EuroScope does not read the note as a command; strips carry it without that space. Max 29 characters. Error if EuroScope still took it as a command |
| `stand` | stand name, `""` clears it. The plugin keeps it and tells Ground Radar and other controllers the way Ground Radar shares stands: `GRP/S/<stand>` in the scratchpad for a moment, then the note is put back |
| `clearance` | `true`/`false`: EuroScope's "set cleared flag" tag function (via a radar screen and ASEL), else the scratchpad words `CLEA`/`NOTC` |
| `groundState` | `""`, `STBY`, `ST-UP`, `PUSH`, `TAXI`, `LINEUP`, `DEPA`: sent as a scratchpad command (`NSTS` for none), then the note is put back. EuroScope only has START UP, PUSH, TAXI and DEPA (it reports start up as `STUP`; the plugin sends `ST-UP`). `STBY` and `LINEUP` are kept by the plugin and shown on tablets and strip windows until EuroScope's own ground state changes |
| `sid` | rewrites first route element + `AmendFlightPlan` |
| `star` | rewrites last route element + `AmendFlightPlan` |
| `rwy` | rewrites `ADEP/RWY` or `ADES/RWY` route element + `AmendFlightPlan`; drops the SID/STAR if the sector file has none of that name for the new runway |

Other commands:

```json
{"type":"assume","id":"b1","callsign":"CSA123"}
{"type":"release","id":"b2","callsign":"CSA123"}
{"type":"transfer","id":"b3","callsign":"CSA123","to":"LKAA_APP"}
{"type":"acceptHandoff","id":"b4","callsign":"CSA123"}
{"type":"refuseHandoff","id":"b5","callsign":"CSA123"}
{"type":"reorder","id":"b6","bay":"departures","callsigns":["DLH1395","CSA123"]}
{"type":"squawk","id":"b7","callsign":"CSA123","mode":"auto"}            // asks the CCAMS plugin; ack/error comes when CCAMS answers (up to 8 s)
{"type":"squawk","id":"b8","callsign":"CSA123","mode":"manual","code":"4521"}
{"type":"squawk","id":"b9","callsign":"CSA123","mode":"vfr"}             // 7000
{"type":"amend","id":"b10","callsign":"CSA123","fp":{"altn":"EGSS","rfl":"FL350","eet":"0210"}}
```

`amend` takes only the changed fields of the flight plan dialog: `aircraft`, `rules`,
`adep`, `ades`, `altn`, `tas`, `rfl` (`FL350`, `A050`, `350` or feet), `eobt`, `eet` (`HHMM`),
`route`, `remarks`, `squawk`. The plugin calls the `CFlightPlanData` setters and
`AmendFlightPlan`, then replies with the new `flightplan`.

`reorder` is broadcast to every tablet as `{"type":"order","bay":…,"callsigns":[…]}`
and also sent after each snapshot.

Requests answered with data:

```json
{"type":"controllers","id":"q1","callsign":"CSA123"}
→ {"type":"controllers","id":"q1","callsign":"CSA123",
   "next":[{"callsign":"LKAA_APP","positionId":"APP","frequency":"120.530","name":"…"}],
   "others":[…]}

{"type":"flightplan","id":"q2","callsign":"CSA123"}
→ {"type":"flightplan","id":"q2","fp":{"callsign":"CSA123","rules":"I","aircraft":"A320/M-SDE2E3FGIJ1RWY/LB1",
   "tas":450,"adep":"LKPR","ades":"EGLL","altn":"EGKK","rfl":37000,"eobt":"1735","eetH":"2","eetM":"05",
   "route":"…","remarks":"…","squawk":"2341", …}}
```

`next` lists the controllers EuroScope predicts the flight will meet, in order
(`CFlightPlan::GetPositionPredictions`, plus the coordinated next controller).
`others` is every other controller online.

{"type":"info","id":"q3","callsign":"RYR8KP"}
→ {"type":"info","id":"q3","info":{"callsign":"RYR8KP","airlineCode":"RYR","airline":"RYANAIR",
   "telephony":"RYANAIR","adep":"LKPR","adepName":"…","adepCity":"Prague","ades":"LEMD","adesName":"…","adesCity":"Madrid","icaoFilesFound":true}}
```

`info` reads `ECStrips_Airports.txt` next to the plugin DLL (airports and airlines), and
EuroScope's `ICAO_Airlines.txt` / `ICAO_Airports.txt` when found (next to the plugin, a few
folders up, or set with `.strips icao <folder>`); `ICAO_Airlines.txt` wins for airlines.

The ET (estimated time) box and the wake turbulence timers live only on the tablet.

Send `rwy` together with `sid`/`star` in one edit to change both at once.


## METAR

The plugin forwards every METAR EuroScope receives, and sends the stored ones after `hello`:

```json
{"type":"metar","station":"LZIB","metar":"LZIB 222030Z 24012KT 9999 FEW030 08/02 Q1013 NOSIG"}
```

The ATIS letter is not available through EuroScope's plugin interface; the app reads it from
the VATSIM network data (https://data.vatsim.net/v3/afv-atis-data.json).

## Released strips and History

When the tablet sends `release` for a departure or arrival, the strip stays on the board with
`"releasedLeft": <seconds>` (grey, bottom of the bay). Assuming or accepting it again clears it.
When the time runs out (`.strips history <seconds>`, default 30, also sent as `historyDelay` in
`welcome`), the strip is frozen and sent with `"history": "HHMM"` (UTC). BACK TO BAY:

```json
{"type":"restore","id":"c9","callsign":"CSA123"}
```

## Stands (Ground Radar plugin)

`stand` comes from Ground Radar's scratchpad messages (`GRP/S/<stand>`, `GRP/M/<stand>`, also from
other controllers), or is set by hand with an `edit`. Tapping STAND sends

```json
{"type":"standAuto","id":"c10","callsign":"RYR8KP"}
```

Departures: the plugin looks up the stand the aircraft stands on in `GRpluginStands.txt` (stand
polygons or centre and radius). Arrivals: assigned like Ground Radar does it. A stand that is free (not
given to another flight, nobody standing on it, not blocked by a neighbour's `BLOCKS`) and whose rules
fit the flight: `CODE`, `WINGSPAN`, `LENGTH`, `HEIGHT`, `MTOW` (sizes from `GRpluginAircraftInfo.txt`),
`ATYP`/`NOTATYP`, `WTC`/`NOTWTC`, `ENGINETYPE`/`NOTENGINETYPE`, `USE` (`GRpluginOperatorInfo.txt`,
CARGO in remarks), `SCHENGEN`/`NON-SCHENGEN`, `ADEP`/`NOTADEP`, `CALLSIGN`/`NOTCALLSIGN`; `MANUAL`
stands are skipped, `GROUP_` lists and `COPY` are understood. Stands with a matching `CALLSIGN` come
first, then by `PRIORITY`, then file order; if none fits, the callsign, use, ADEP and Schengen rules are
lifted. Not used: `LIMITS`, `HEADING`, `VIA`, `REMARKS`, `STANDLIST`. Either way the result is
set like a manual `stand` edit; the reply has an error when no stand was found. The stand file is
found next to the plugin or a few folders around it, or set with `.strips grp <folder>`.

STAND for many strips at once (the STAND button in the DEPARTURES title bar of the strip windows).
Each listed strip without a stand gets one as with `standAuto`; strips that have a stand keep it. The
reply has an error when the stand file is missing or some aircraft are not on a stand:

```json
{"type":"standAll","id":"c11","callsigns":["RYR8KP","WZZ12A"]}
```

Stands that are not free (given to a flight, or with an aircraft standing on them), per airport. Sent
on connect and whenever it changes; stand pickers leave these out:

```json
{"type":"standsOccupied","data":{"LZIB":["12","4A"]}}
```

`copn`: when EuroScope has no entry coordination point (my sectors define none), arrivals get the
last point of their STAR instead, with the live time over it in `copnTime`.

## Arrivals from the VATSIM network data

Every 30 s the plugin reads `https://data.vatsim.net/v3/vatsim-data.json`. Flights filed to one of my
airports and within the arrival range (direct distance from the aircraft to the airport) get a strip
even when EuroScope does not have them yet. Such strips carry `"source":"vatsim"`, are read only (blue in the EuroScope strip windows) and
have a rough `eta` (direct distance at the present ground speed). As soon as EuroScope has the flight,
its own strip takes over. The range (default 60 nm) is in `welcome` as `arrivalRange`, and set with

```json
{"type":"arrivalRange","id":"r1","nm":120}
```

or `.strips range <nm>`; the plugin then broadcasts `{"type":"arrivalRange","nm":120}`.

## Live times (strip fields)

`copn` (entry coordination point), `copnTime`, `eta` and `entryTime` (entry into my sectors) are
UTC `HHMM` strings that EuroScope recalculates from position, speed and route; empty when unknown.

When the aircraft selected in EuroScope (ASEL, e.g. a click on its tag) changes to a flight on the
board, the plugin sends (checked four times a second) and the client selects that strip:

```json
{"type":"asel","callsign":"RYR8KP"}
```

A client sends `{"type":"select","id":"s1","callsign":"RYR8KP"}` when a strip is used, and the plugin
makes that flight EuroScope's selected aircraft (ASEL).

When EuroScope disconnects from the network (VATSIM, sweatbox, playback...), the plugin forgets every
strip, the bay orders and History, and sends `{"type":"reset"}` followed by an empty snapshot. Clients
then also drop what they keep themselves (ETs, arrivals indents, order).
