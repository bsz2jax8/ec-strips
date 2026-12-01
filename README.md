# EC Strips

EC 2000 style electronic flight strips on an Android tablet, linked live to
EuroScope on your PC. Edits made on the tablet (cleared level, SID, STAR, runway,
scratchpad note) go straight into EuroScope and from there to VATSIM.

```
 Android tablet  ──Wi-Fi / WebSocket──▶  EuroScope plugin (DLL)  ──▶  EuroScope  ──▶  VATSIM
  strip board     ◀── live strip updates ─
```

- `plugin/` – EuroScope plugin, C++17, 32-bit DLL
- `android/` – tablet app, Kotlin + Jetpack Compose (Android 10 or newer)
- `docs/PROTOCOL.md` – the messages between them
- `docs/mockup/strip-board.html` – clickable design mock-up of the board
- `docs/manual.html` – **user manual for the EuroScope plugin** (open it in a browser; also attached to every Release)

## Download

Releases (GitHub → Releases) hold the EuroScope plugin only: `ECStrips.dll`,
`ECStrips_Airports.txt` and the manual `ECStrips_Manual.html`, also packed as one zip.
Put the files in one folder and load `ECStrips.dll` in EuroScope (Other Set → Plug-ins).
The tablet app is not part of the releases while its development is paused.

To publish a release: Actions → Build → Run workflow → type the version (for example `1.0.0`) → Run.
The build makes Release `v1.0.0` with those files. Merges to main no longer publish a Release on their own.

## Build the plugin (Windows)

1. Copy `EuroScopePlugIn.h` and `EuroScopePlugInDll.lib` from
   `EuroScope\PlugInEnvironment\` into `plugin/sdk/`.
2. In a Developer PowerShell for Visual Studio:
   ```
   cmake -S plugin -B build -A Win32
   cmake --build build --config Release
   ```
3. In EuroScope: Other Set → Plug-ins → Load → `build\Release\ECStrips.dll`.
   In the same dialog, select EC Strips and add your display type under
   **Allowed to draw on**. Without it the strip windows cannot open EuroScope's
   flight plan dialog.
4. Allow EuroScope through Windows Firewall on private networks
   (TCP 47800 and UDP 47801) when Windows asks.

## Install the tablet app

Download `ec-strips-apk` from the latest successful **Build** run on GitHub
(Actions tab), unzip it and install the APK on the tablet (allow installs from
unknown sources). Or open `android/` in Android Studio and press Run.

## Use

1. Start EuroScope, connect as a tower position, load the plugin.
   It prints a 4-digit pair code in the message area (`.strips code` shows it again).
2. Open the app. Your PC appears in the list; tap it, enter the pair code, Connect.
   After the first time the tablet reconnects on its own.
3. Tap the callsign to assume, release, accept/refuse a handoff or transfer the
   flight (the controllers EuroScope predicts on the route are listed first).
   Tap the route to see the whole flight plan. Long-press a strip and drag it to
   reorder it within its bay. Tap CFL, RWY, SID/STAR or the note to edit. Picking a runway shows the SIDs
   (or STARs) for that runway. SSR shows the code assigned in EuroScope and turns
   yellow when the pilot squawks something else.
   STAND (V2 design): tap it to take the stand from Ground Radar (departures: the stand the
   aircraft stands on; arrivals: a free stand is picked), long-press it on the tablet or
   right-click it in the EuroScope strip windows to pick one by hand.

### EuroScope commands

| command | what it does |
|---------|--------------|
| `.strips show` | open the strip bays inside EuroScope (Departures, Arrivals, OTHERS and the strip bar as floating windows); they reopen next time |
| `.strips hide` | close the strip windows |
| `.strips code` | show the pair code |
| `.strips apt LKPR LKKV` | choose the airports on the board (no airports = follow active runways) |
| `.strips range 60` | show arrivals within 60 nm |
| `.strips over 30` | show overflights within 30 nm: IFR ones that are in or will enter your active EuroScope sectors and all VFR ones, all in the OTHERS bay. 0 = only flights you track |
| `.strips history 30` | seconds a released departure or arrival stays grey on the board before it moves to History |
| `.strips ccams CCAMS 871` | plugin name and function that AUTO ASSIGN on the tablet calls (default: the CCAMS plugin's auto assign) |
| `.strips icao C:\path\to\folder` | optional: folder with a sector package's `ICAO_Airlines.txt` / `ICAO_Airports.txt` (airlines also come with `ECStrips_Airports.txt`) |
| `.strips grp C:\path\to\folder` | folder with Ground Radar's `GRpluginStands.txt`, for the STAND field (found automatically when it is near the plugin) |
| `.strips status` | connected tablets, strip count, this PC's IP address and the pair code |
| `.strips procs` | how many SIDs/STARs the plugin found per airport (for troubleshooting) |
| `.strips unpair` | forget all paired tablets and make a new code |

### Strip bays inside EuroScope

`.strips show` opens the same V2 strip bays as the tablet, as windows that float above EuroScope (and can go to a second monitor). Drag a title bar to move a window, drag an edge or corner to resize it, and click – (or double-click the title) to fold it to its title bar. ↕ TIME sorts a bay by time. The mouse does what a finger does on the tablet: click a field to edit it, right-click a strip for assume / release / transfer, drag a strip up or down to move it, mouse wheel scrolls a bay. Clicking the type opens EuroScope's own flight plan dialog. Positions and sizes are kept in the plugin settings, so EuroScope asks to save them when it closes. The tablet keeps working at the same time.

## Status

Version 0.1, not yet tested against a live EuroScope. The plugin was compile-checked
against a stand-in for the SDK header, so expect small fixes on the first Windows build.
