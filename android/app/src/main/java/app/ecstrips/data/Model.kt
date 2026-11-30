package app.ecstrips.data

import kotlinx.serialization.Serializable

/** One flight strip, as sent by the EuroScope plugin (see docs/PROTOCOL.md). */
@Serializable
data class Strip(
    val callsign: String,
    val kind: String = "dep",          // dep | arr | over
    val bay: String = "clearance",
    val type: String = "",
    val wake: String = "",
    val flightRules: String = "",
    val adep: String = "",
    val ades: String = "",
    val rwy: String = "",
    val sid: String = "",
    val star: String = "",
    val squawk: String = "",
    val assignedSquawk: String = "",
    val rfl: Int = 0,                  // feet
    val cfl: Int = 0,                  // feet, 0 = none
    val route: String = "",
    val eobt: String = "",
    val scratch: String = "",
    val stand: String = "",            // parking stand (Ground Radar, or set by hand)
    val clearance: Boolean = false,
    val groundState: String = "",
    val tracking: String = "none",     // me | other | none
    val trackingBy: String = "",
    val handoffTo: String = "",        // handoff in progress to this controller
    val handoffToMe: Boolean = false,  // someone is handing this flight to me
    val copn: String = "",             // entry coordination point (EuroScope COPN)
    val copnTime: String = "",         // live estimate over the COPN, UTC HHMM
    val eta: String = "",              // live ETA at destination, UTC HHMM
    val entryTime: String = "",        // live time of entry into my sectors, UTC HHMM
    val releasedLeft: Int = 0,         // released: seconds until it moves to History (0 = not released)
    val history: String = "",          // UTC HHMM it moved to History; empty = on the board
    val rev: Int = 0,
) {
    val isArrival get() = kind == "arr"
    val isOverflight get() = kind == "over"
    /** SSR code assigned in EuroScope; falls back to what the transponder shows. */
    val ssr get() = assignedSquawk.ifEmpty { squawk }
    /** The aerodrome at the other end of the flight. */
    val otherEnd get() = if (isArrival) adep else ades
    val procedure get() = if (isArrival) star else sid
}

@Serializable
data class Procedure(val name: String, val rwy: String = "")

@Serializable
data class AirportInfo(
    val depRwy: String = "",
    val arrRwy: String = "",
    val sids: List<Procedure> = emptyList(),
    val stars: List<Procedure> = emptyList(),
    val stands: List<String> = emptyList(),   // from Ground Radar's stand file, if the plugin found it
)

@Serializable
data class Controller(
    val callsign: String,
    val positionId: String = "",
    val frequency: String = "",
    val name: String = "",
)

/** Reply to a "controllers" request: who the flight meets next on its route, and everyone else online. */
data class ControllerChoice(val callsign: String, val next: List<Controller>, val others: List<Controller>)

/** The fields of EuroScope's flight plan dialog. */
@Serializable
data class FlightPlanDetail(
    val callsign: String,
    val pilot: String = "",
    val rules: String = "",
    val aircraft: String = "",
    val type: String = "",
    val wake: String = "",
    val equipment: String = "",
    val comm: String = "",
    val tas: Int = 0,
    val adep: String = "",
    val ades: String = "",
    val altn: String = "",
    val rfl: Int = 0,
    val eobt: String = "",
    val atd: String = "",
    val eetH: String = "",
    val eetM: String = "",
    val fuelH: String = "",
    val fuelM: String = "",
    val route: String = "",
    val remarks: String = "",
    val squawk: String = "",
    val sid: String = "",
    val star: String = "",
    val depRwy: String = "",
    val arrRwy: String = "",
)

/** Reply to an "info" request: airline telephony and aerodrome names from EuroScope's ICAO files. */
@Serializable
data class FlightInfo(
    val callsign: String,
    val airlineCode: String = "",
    val airline: String = "",
    val telephony: String = "",
    val adep: String = "",
    val adepName: String = "",
    val adepCity: String = "",
    val ades: String = "",
    val adesName: String = "",
    val adesCity: String = "",
    val icaoFilesFound: Boolean = false,
)

/** Ground states as in EuroScope's departure list STS column: code sent to EuroScope to label. */
val GROUND_STATES: List<Pair<String, String>> = listOf(
    "" to "NONE",
    "STBY" to "STBY",
    "ST-UP" to "START UP",
    "PUSH" to "PUSH",
    "TAXI" to "TAXI",
    "LINEUP" to "LINE UP",
    "DEPA" to "TAKE OFF",
)

fun groundStateLabel(code: String): String =
    GROUND_STATES.firstOrNull { it.first.equals(code, ignoreCase = true) }?.second ?: code

private val NATO = mapOf(
    'A' to "ALFA", 'B' to "BRAVO", 'C' to "CHARLIE", 'D' to "DELTA", 'E' to "ECHO", 'F' to "FOXTROT",
    'G' to "GOLF", 'H' to "HOTEL", 'I' to "INDIA", 'J' to "JULIETT", 'K' to "KILO", 'L' to "LIMA",
    'M' to "MIKE", 'N' to "NOVEMBER", 'O' to "OSCAR", 'P' to "PAPA", 'Q' to "QUEBEC", 'R' to "ROMEO",
    'S' to "SIERRA", 'T' to "TANGO", 'U' to "UNIFORM", 'V' to "VICTOR", 'W' to "WHISKEY", 'X' to "XRAY",
    'Y' to "YANKEE", 'Z' to "ZULU",
    '0' to "ZERO", '1' to "ONE", '2' to "TWO", '3' to "THREE", '4' to "FOUR", '5' to "FIVE",
    '6' to "SIX", '7' to "SEVEN", '8' to "EIGHT", '9' to "NINER",
)

/** "RYR8KP" + "RYANAIR" -> "RYANAIR EIGHT KILO PAPA"; without telephony every character is spelled. */
fun spokenCallsign(callsign: String, airlineCode: String, telephony: String): String {
    val cs = callsign.uppercase()
    val (head, rest) = if (telephony.isNotBlank() && airlineCode.isNotEmpty() && cs.startsWith(airlineCode))
        telephony.uppercase() to cs.removePrefix(airlineCode) else "" to cs
    return (listOf(head) + rest.mapNotNull { NATO[it] }).filter { it.isNotEmpty() }.joinToString(" ")
}

data class FoundServer(val name: String, val host: String, val port: Int)

enum class Bay(val id: String, val title: String) {
    Departures("departures", "Departures"),
    Arrivals("arrivals", "Arrivals"),
    Overflying("overflying", "Overflying"),
    /** All overflights (V2: the OTHERS bay, opened from the bar at the right edge). */
    Other("other", "Others");

    companion object {
        fun of(id: String) = entries.firstOrNull { it.id == id } ?: Departures
    }
}

/** Levels as controllers write them: A050 below the transition, 370 above. */
fun formatLevel(feet: Int, transitionAltitude: Int = 5000): String = when {
    feet <= 0 -> ""
    feet == 1 -> "ILS"
    feet == 2 -> "VA"
    feet <= transitionAltitude -> "A" + (feet / 100).toString().padStart(3, '0')
    else -> (feet / 100).toString().padStart(3, '0')
}

