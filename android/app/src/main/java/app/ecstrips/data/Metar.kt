package app.ecstrips.data

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import okhttp3.OkHttpClient
import okhttp3.Request
import java.util.concurrent.TimeUnit

/** What the top bar shows: METAR (from EuroScope, else VATSIM) and the ATIS letter (VATSIM network data). */
data class Weather(
    val station: String = "",
    val metar: String? = null,
    val metarAt: Long = 0L,
    val atisLetter: String? = null,     // departure ATIS (or the only ATIS)
    val atisText: String? = null,
    val atisArrLetter: String? = null,  // arrival ATIS (same as departure when there is only one)
    val tl: String? = null,             // transition level, e.g. "TL110"
)

/**
 * Transition level: from the ATIS text when it says so ("TRANSITION LEVEL 110", "TL 110"),
 * otherwise the lowest flight level at least 1000 ft above the transition altitude at this QNH.
 */
fun transitionLevel(atisText: String?, qnh: String?, transitionAltitude: Int): String? {
    atisText?.let { t ->
        Regex("""\b(?:TRANSITION LEVEL|TRL|TL)\s*(?:FL\s*)?(\d{2,3})\b""").find(t.uppercase())?.let { return "TL" + it.groupValues[1] }
    }
    if (qnh == null || transitionAltitude <= 0 || qnh.startsWith("A")) return null
    val q = qnh.toDoubleOrNull() ?: return null
    // Altitude of a flight level at this QNH: pressure altitude + 27 ft per hPa above standard.
    var fl = 10
    while (fl * 100 + (q - 1013.25) * 27 < transitionAltitude + 1000) fl += 5
    return "TL%d".format(fl)
}

/** Wind group of a METAR, e.g. "24012G25KT" plus "210V280" if present. */
fun metarWind(metar: String): String? {
    val m = Regex("""\b(\d{3}|VRB)(\d{2,3})(G\d{2,3})?(KT|MPS)\b""").find(metar) ?: return null
    val v = Regex("""\b\d{3}V\d{3}\b""").find(metar, m.range.last)?.value
    return if (v != null) "${m.value} $v" else m.value
}

/** QNH of a METAR: "1013" from Q1013, or "A2992" for inches. */
fun metarQnh(metar: String): String? {
    Regex("""\bQ(\d{4})\b""").find(metar)?.let { return it.groupValues[1] }
    return Regex("""\bA(\d{4})\b""").find(metar)?.value
}

private val http = OkHttpClient.Builder().callTimeout(10, TimeUnit.SECONDS).build()

/** METAR from the VATSIM data service (plain text, one line per station). Used when EuroScope has none. */
object Metar {
    suspend fun fetch(icao: String): String? = withContext(Dispatchers.IO) {
        runCatching {
            val req = Request.Builder().url("https://metar.vatsim.net/metar.php?id=${icao.uppercase()}").build()
            http.newCall(req).execute().use { r ->
                if (!r.isSuccessful) null else r.body?.string()?.lineSequence()?.firstOrNull { it.isNotBlank() }?.trim()
            }
        }.getOrNull()
    }
}

/**
 * ATIS letter of an aerodrome from the VATSIM network data. EuroScope's plugin interface does not
 * give the ATIS letter, so the app reads the same network data that EuroScope's ATIS list shows.
 */
object Atis {
    private val json = Json { ignoreUnknownKeys = true }

    data class Letters(val dep: String?, val arr: String?, val text: String)

    /** Departure and arrival ATIS letters (XXXX_D_ATIS / XXXX_A_ATIS, else XXXX_ATIS for both). */
    suspend fun fetchBoth(icao: String): Letters? = withContext(Dispatchers.IO) {
        runCatching {
            val req = Request.Builder().url("https://data.vatsim.net/v3/afv-atis-data.json").build()
            val body = http.newCall(req).execute().use { r -> if (r.isSuccessful) r.body?.string() else null }
                ?: return@runCatching null
            val list = json.parseToJsonElement(body).jsonArray.map { it.jsonObject }
            fun station(cs: String): Pair<String, String>? = list.firstOrNull {
                it["callsign"]?.jsonPrimitive?.content.orEmpty().equals(cs, ignoreCase = true)
            }?.let { o ->
                val code = o["atis_code"]?.jsonPrimitive?.content?.takeIf { it.isNotBlank() && it != "null" } ?: return@let null
                val text = runCatching { o["text_atis"]?.jsonArray?.joinToString(" ") { it.jsonPrimitive.content } }.getOrNull().orEmpty()
                code to text
            }
            val i = icao.uppercase()
            val single = station("${i}_ATIS")
            val dep = station("${i}_D_ATIS") ?: single
            val arr = station("${i}_A_ATIS") ?: single ?: dep
            if (dep == null && arr == null) null
            else Letters(dep?.first ?: arr?.first, arr?.first, listOfNotNull(dep?.second, arr?.second.takeIf { arr != dep }).joinToString("\n\n"))
        }.getOrNull()
    }

    /** Letter and text of LZIB_ATIS (or LZIB_D_ATIS / LZIB_A_ATIS), or null when no ATIS is online. */
    suspend fun fetch(icao: String): Pair<String, String>? = withContext(Dispatchers.IO) {
        runCatching {
            val req = Request.Builder().url("https://data.vatsim.net/v3/afv-atis-data.json").build()
            val body = http.newCall(req).execute().use { r -> if (r.isSuccessful) r.body?.string() else null }
                ?: return@runCatching null
            val list = json.parseToJsonElement(body).jsonArray.map { it.jsonObject }
            val prefix = icao.uppercase() + "_"
            list.filter {
                val cs = it["callsign"]?.jsonPrimitive?.content.orEmpty().uppercase()
                cs.startsWith(prefix) && cs.endsWith("_ATIS")
            }.sortedBy { it["callsign"]?.jsonPrimitive?.content?.length ?: 99 }
                .firstNotNullOfOrNull { o ->
                    val code = o["atis_code"]?.jsonPrimitive?.content?.takeIf { it.isNotBlank() && it != "null" }
                        ?: return@firstNotNullOfOrNull null
                    val text = runCatching {
                        o["text_atis"]?.jsonArray?.joinToString(" ") { it.jsonPrimitive.content }
                    }.getOrNull().orEmpty()
                    code to text
                }
        }.getOrNull()
    }
}
