package app.ecstrips.data

import android.content.Context
import android.os.Build
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.decodeFromJsonElement
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.put
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.Response
import okhttp3.WebSocket
import okhttp3.WebSocketListener
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

sealed interface ConnState {
    data object Idle : ConnState
    data class Connecting(val host: String, val attempt: Int) : ConnState
    data class Connected(val host: String, val controller: String, val airports: List<String>) : ConnState
    /** The plugin rejected us; the user must enter the pair code again. */
    data class NeedsPairing(val host: String, val message: String) : ConnState
}

/**
 * WebSocket link to the EuroScope plugin. Keeps the board state, sends edits,
 * reconnects on its own when Wi-Fi drops.
 */
class StripClient(context: Context, private val scope: CoroutineScope) {
    companion object {
        const val PROTOCOL = 1
        const val DEFAULT_PORT = 47800
    }

    private val prefs = context.applicationContext.getSharedPreferences("link", Context.MODE_PRIVATE)
    private val json = Json { ignoreUnknownKeys = true; coerceInputValues = true }
    private val http = OkHttpClient.Builder()
        .connectTimeout(4, TimeUnit.SECONDS)
        .pingInterval(10, TimeUnit.SECONDS) // WebSocket ping; a dead link fails within ~10 s
        .build()

    private val _state = MutableStateFlow<ConnState>(ConnState.Idle)
    val state: StateFlow<ConnState> = _state

    private val _strips = MutableStateFlow<Map<String, Strip>>(emptyMap())
    val strips: StateFlow<Map<String, Strip>> = _strips

    private val _airports = MutableStateFlow<Map<String, AirportInfo>>(emptyMap())
    val airports: StateFlow<Map<String, AirportInfo>> = _airports

    private val _order = MutableStateFlow<Map<String, List<String>>>(emptyMap())
    /** Strip order per bay, as dragged on a tablet. Callsigns not listed go to the bottom. */
    val order: StateFlow<Map<String, List<String>>> = _order

    private val _controllers = MutableStateFlow<ControllerChoice?>(null)
    val controllers: StateFlow<ControllerChoice?> = _controllers

    private val _flightPlan = MutableStateFlow<FlightPlanDetail?>(null)
    val flightPlan: StateFlow<FlightPlanDetail?> = _flightPlan

    private val _transitionAltitude = MutableStateFlow(0)
    /** EuroScope's transition altitude (ft), for the TL shown in the top bar. */
    val transitionAltitude: StateFlow<Int> = _transitionAltitude

    private val _metars = MutableStateFlow<Map<String, Pair<String, Long>>>(emptyMap())
    /** METARs EuroScope received: station -> (METAR, time received). */
    val metars: StateFlow<Map<String, Pair<String, Long>>> = _metars

    /** Aircraft selected in EuroScope (ASEL), with the time it was selected, so the same one again still counts. */
    /** Counts "reset" messages: EuroScope disconnected from the network, so everything kept is dropped. */
    private val _resets = MutableStateFlow(0)
    val resets: StateFlow<Int> = _resets

    private val _asel = MutableStateFlow<Pair<String, Long>?>(null)
    val asel: StateFlow<Pair<String, Long>?> = _asel

    private val _info = MutableStateFlow<FlightInfo?>(null)
    val info: StateFlow<FlightInfo?> = _info

    private val _messages = MutableSharedFlow<String>(extraBufferCapacity = 16)
    /** Short messages for the user, e.g. an edit EuroScope refused. */
    val messages: SharedFlow<String> = _messages

    private var socket: WebSocket? = null
    private var loop: Job? = null
    private val nextId = AtomicInteger(1)
    private val pendingEdits = mutableMapOf<String, String>() // request id -> callsign

    val lastHost: String? get() = prefs.getString("host", null)
    val lastPort: Int get() = prefs.getInt("port", DEFAULT_PORT)
    /** The last pair code typed, shown again on the connect screen. */
    val lastCode: String get() = prefs.getString("code", null).orEmpty()

    /** Connects and keeps reconnecting until [disconnect]. [pairCode] is needed only the first time. */
    fun connect(host: String, port: Int = DEFAULT_PORT, pairCode: String? = null) {
        disconnect()
        val edit = prefs.edit().putString("host", host).putInt("port", port)
        if (!pairCode.isNullOrBlank()) edit.putString("code", pairCode)
        edit.apply()
        loop = scope.launch {
            var attempt = 0
            var code = pairCode
            while (isActive) {
                attempt++
                _state.value = ConnState.Connecting(host, attempt)
                val result = runSession(host, port, code)
                code = null // the token from welcome is used from now on
                if (result == SessionEnd.PairingRejected || !isActive) break
                if (result == SessionEnd.WasConnected) attempt = 0
                delay(minOf(10_000L, 1000L shl minOf(attempt, 4)))
            }
        }
    }

    fun disconnect() {
        loop?.cancel()
        loop = null
        socket?.close(1000, "bye")
        socket = null
        _state.value = ConnState.Idle
    }

    private enum class SessionEnd { Failed, WasConnected, PairingRejected }

    /** One WebSocket session. Suspends until it ends. */
    private suspend fun runSession(host: String, port: Int, pairCode: String?): SessionEnd {
        val done = kotlinx.coroutines.CompletableDeferred<SessionEnd>()
        var welcomed = false
        val request = Request.Builder().url("ws://$host:$port/").build()
        val ws = http.newWebSocket(request, object : WebSocketListener() {
            override fun onOpen(webSocket: WebSocket, response: Response) {
                val hello = buildJsonObject {
                    put("type", "hello")
                    put("version", PROTOCOL)
                    put("device", Build.MODEL ?: "Android tablet")
                    tokenFor(host)?.let { put("token", it) }
                    pairCode?.let { put("pairCode", it) }
                }
                webSocket.send(hello.toString())
            }

            override fun onMessage(webSocket: WebSocket, text: String) {
                val msg = runCatching { json.parseToJsonElement(text).jsonObject }.getOrNull() ?: return
                when (msg.str("type")) {
                    "welcome" -> {
                        welcomed = true
                        msg.str("transitionAltitude")?.toIntOrNull()?.let { _transitionAltitude.value = it }
                        msg.str("token")?.let { prefs.edit().putString("token:$host", it).apply() }
                        _state.value = ConnState.Connected(
                            host,
                            msg.str("controller") ?: "",
                            msg["airports"]?.jsonArray?.map { it.jsonPrimitive.content } ?: emptyList(),
                        )
                    }
                    "reset" -> {
                        _strips.value = emptyMap()
                        _order.value = emptyMap()
                        _asel.value = null
                        _resets.update { it + 1 }
                    }
                    "snapshot" -> _strips.value = msg["strips"]?.jsonArray
                        ?.mapNotNull { decodeStrip(it) }?.associateBy { it.callsign } ?: emptyMap()
                    "strip" -> decodeStrip(msg["strip"])?.let { s -> _strips.update { it + (s.callsign to s) } }
                    "remove" -> msg.str("callsign")?.let { cs -> _strips.update { it - cs } }
                    "airports" -> msg["data"]?.jsonObject?.let { data ->
                        _airports.value = data.mapValues { (_, v) ->
                            runCatching { json.decodeFromJsonElement<AirportInfo>(v) }.getOrDefault(AirportInfo())
                        }
                    }
                    "order" -> {
                        val bay = msg.str("bay") ?: return
                        val list = msg["callsigns"]?.jsonArray?.map { it.jsonPrimitive.content } ?: emptyList()
                        _order.update { it + (bay to list) }
                    }
                    "controllers" -> _controllers.value = ControllerChoice(
                        msg.str("callsign") ?: "",
                        decodeControllers(msg["next"]),
                        decodeControllers(msg["others"]),
                    )
                    "flightplan" -> _flightPlan.value =
                        runCatching { json.decodeFromJsonElement<FlightPlanDetail>(msg["fp"]!!) }.getOrNull()
                    "metar" -> {
                        val st = msg.str("station")?.uppercase() ?: return
                        val m = msg.str("metar") ?: return
                        _metars.update { it + (st to (m to System.currentTimeMillis())) }
                    }
                    "asel" -> msg.str("callsign")?.takeIf { it.isNotEmpty() }?.let { _asel.value = it to System.currentTimeMillis() }
                    "info" -> _info.value =
                        runCatching { json.decodeFromJsonElement<FlightInfo>(msg["info"]!!) }.getOrNull()
                    "ack" -> synchronized(pendingEdits) { pendingEdits.remove(msg.str("id")) }
                    "error" -> {
                        val id = msg.str("id")
                        val cs = synchronized(pendingEdits) { pendingEdits.remove(id) }
                        val text2 = msg.str("message") ?: "Error"
                        if (msg.str("code") == "pair") {
                            prefs.edit().remove("token:$host").apply()
                            _state.value = ConnState.NeedsPairing(host, text2)
                            done.complete(SessionEnd.PairingRejected)
                        } else {
                            _messages.tryEmit(if (cs != null) "$cs: $text2" else text2)
                        }
                    }
                }
            }

            override fun onClosed(webSocket: WebSocket, code: Int, reason: String) {
                done.complete(if (welcomed) SessionEnd.WasConnected else SessionEnd.Failed)
            }

            override fun onFailure(webSocket: WebSocket, t: Throwable, response: Response?) {
                done.complete(if (welcomed) SessionEnd.WasConnected else SessionEnd.Failed)
            }
        })
        socket = ws
        return try {
            done.await()
        } finally {
            ws.cancel()
            if (socket === ws) socket = null
        }
    }

    private fun tokenFor(host: String) = prefs.getString("token:$host", null)

    private fun decodeStrip(e: JsonElement?): Strip? =
        e?.let { runCatching { json.decodeFromJsonElement<Strip>(it) }.getOrNull() }

    private fun decodeControllers(e: JsonElement?): List<Controller> =
        e?.jsonArray?.mapNotNull { runCatching { json.decodeFromJsonElement<Controller>(it) }.getOrNull() } ?: emptyList()

    private fun JsonObject.str(key: String): String? = (this[key] as? JsonPrimitive)?.content

    // ---- edits ----------------------------------------------------------

    /**
     * Sends an edit and applies it locally straight away so the strip responds instantly.
     * The plugin then sends the real strip back (or the old one, if EuroScope refused).
     */
    fun edit(callsign: String, set: Map<String, JsonElement>, local: (Strip) -> Strip) {
        val ws = socket ?: run { _messages.tryEmit("Not connected to EuroScope"); return }
        val id = "e" + nextId.getAndIncrement()
        synchronized(pendingEdits) { pendingEdits[id] = callsign }
        _strips.update { m -> m[callsign]?.let { m + (callsign to local(it)) } ?: m }
        val msg = buildJsonObject {
            put("type", "edit")
            put("id", id)
            put("callsign", callsign)
            put("set", JsonObject(set))
        }
        ws.send(msg.toString())
    }

    fun setCfl(cs: String, feet: Int) = edit(cs, mapOf("cfl" to JsonPrimitive(feet))) { it.copy(cfl = feet) }
    fun setNote(cs: String, text: String) = edit(cs, mapOf("scratch" to JsonPrimitive(text))) { it.copy(scratch = text) }
    fun setStand(cs: String, stand: String) = edit(cs, mapOf("stand" to JsonPrimitive(stand))) { it.copy(stand = stand) }
    /** Departures: take the stand Ground Radar sees the aircraft on. Arrivals: pick a free stand automatically. */
    fun standAuto(cs: String) = command("standAuto", cs)

    /** Runway and SID (or STAR for arrivals) together, so the procedure always matches the runway. */
    fun setRunwayAndProcedure(s: Strip, rwy: String, proc: String?) {
        val set = buildMap<String, JsonElement> {
            put("rwy", JsonPrimitive(rwy))
            if (proc != null) put(if (s.isArrival) "star" else "sid", JsonPrimitive(proc))
        }
        edit(s.callsign, set) {
            val r = it.copy(rwy = rwy)
            when {
                proc == null -> r
                s.isArrival -> r.copy(star = proc)
                else -> r.copy(sid = proc)
            }
        }
    }

    fun setClearance(cs: String, on: Boolean) =
        edit(cs, mapOf("clearance" to JsonPrimitive(on))) { it.copy(clearance = on) }

    fun setGroundState(cs: String, code: String) =
        edit(cs, mapOf("groundState" to JsonPrimitive(code))) { it.copy(groundState = code) }

    /** mode: auto (EuroScope plugin picks a free code), manual (with [code]) or vfr (7000). */
    fun squawk(cs: String, mode: String, code: String? = null) {
        if (code != null) command("squawk", cs, "mode" to mode, "code" to code) else command("squawk", cs, "mode" to mode)
    }

    /** Changed flight plan fields, as in EuroScope's flight plan dialog; the plugin sends the new plan back. */
    fun amend(cs: String, changes: Map<String, String>) {
        val ws = socket ?: run { _messages.tryEmit("Not connected to EuroScope"); return }
        val id = "a" + nextId.getAndIncrement()
        synchronized(pendingEdits) { pendingEdits[id] = cs }
        ws.send(buildJsonObject {
            put("type", "amend"); put("id", id); put("callsign", cs)
            put("fp", JsonObject(changes.mapValues { JsonPrimitive(it.value) }))
        }.toString())
    }

    /** Airline telephony and aerodrome names; the answer arrives in [info]. */
    fun requestInfo(cs: String) {
        _info.value = null
        command("info", cs)
    }

    /** Makes this flight EuroScope's selected aircraft (ASEL), as if its tag was clicked. */
    fun select(cs: String) = command("select", cs)
    fun assume(cs: String) = command("assume", cs)
    fun release(cs: String) = command("release", cs)
    /** BACK TO BAY: takes a strip out of History. */
    fun restore(cs: String) = command("restore", cs)
    fun transfer(cs: String, to: String) = command("transfer", cs, "to" to to)
    fun acceptHandoff(cs: String) = command("acceptHandoff", cs)
    fun refuseHandoff(cs: String) = command("refuseHandoff", cs)

    /** Asks the plugin who this flight can be transferred to; the answer arrives in [controllers]. */
    fun requestControllers(cs: String) {
        _controllers.value = null
        command("controllers", cs)
    }

    /** Asks for the full flight plan; the answer arrives in [flightPlan]. */
    fun requestFlightPlan(cs: String) {
        _flightPlan.value = null
        command("flightplan", cs)
    }

    /** New order of the strips in one bay, shared with every tablet through the plugin. */
    fun reorder(bay: String, callsigns: List<String>) {
        _order.update { it + (bay to callsigns) }
        val ws = socket ?: return
        val id = "r" + nextId.getAndIncrement()
        ws.send(buildJsonObject {
            put("type", "reorder"); put("id", id); put("bay", bay)
            put("callsigns", kotlinx.serialization.json.JsonArray(callsigns.map { JsonPrimitive(it) }))
        }.toString())
    }

    private fun command(type: String, cs: String, vararg extra: Pair<String, String>) {
        val ws = socket ?: run { _messages.tryEmit("Not connected to EuroScope"); return }
        val id = "c" + nextId.getAndIncrement()
        synchronized(pendingEdits) { pendingEdits[id] = cs }
        ws.send(buildJsonObject {
            put("type", type); put("id", id); put("callsign", cs)
            extra.forEach { (k, v) -> put(k, v) }
        }.toString())
    }
}
