package app.ecstrips

import android.app.Application
import android.os.Bundle
import android.view.WindowManager
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.displayCutoutPadding
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.lifecycle.viewModelScope
import androidx.lifecycle.viewmodel.compose.viewModel
import app.ecstrips.data.ConnState
import app.ecstrips.data.Discovery
import app.ecstrips.data.EtStore
import app.ecstrips.data.Atis
import app.ecstrips.data.Metar
import app.ecstrips.data.Weather
import app.ecstrips.data.metarQnh
import app.ecstrips.data.transitionLevel
import app.ecstrips.data.FoundServer
import app.ecstrips.data.Strip
import app.ecstrips.data.StripClient
import app.ecstrips.ui.BoardScreen
import app.ecstrips.ui.HistoryDialog
import app.ecstrips.ui.ControllerDialog
import app.ecstrips.ui.FlightPlanDialog
import app.ecstrips.ui.ConnectScreen
import app.ecstrips.ui.EditDialog
import app.ecstrips.ui.EC
import app.ecstrips.ui.EtDialog
import app.ecstrips.ui.Field
import app.ecstrips.ui.InfoDialog
import app.ecstrips.ui.SsrDialog
import app.ecstrips.ui.StsDialog
import app.ecstrips.ui.TopBar
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.collectLatest
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch

class BoardViewModel(app: Application) : AndroidViewModel(app) {
    val client = StripClient(app, viewModelScope)
    val found = MutableStateFlow<List<FoundServer>>(emptyList())
    val ets = EtStore(app)
    private val settings = app.getSharedPreferences("settings", android.content.Context.MODE_PRIVATE)
    /** Strip design chosen on the connect screen: 1 (current) or 2. */
    val design = MutableStateFlow(settings.getInt("design", 1))
    /** V2 arrivals bay: strips indented on this tablet (not sent to EuroScope). */
    val indents = MutableStateFlow<Set<String>>(emptySet())
    fun setDesign(v: Int) { design.value = v; settings.edit().putInt("design", v).apply() }
    /** METAR (EuroScope first, VATSIM as fallback) and ATIS letter of the first controlled airport. */
    val weather = MutableStateFlow(Weather())
    private val vatsimMetar = MutableStateFlow<Pair<String, Long>?>(null)
    private val atis = MutableStateFlow<Atis.Letters?>(null)

    init {
        // EuroScope disconnected from the network: drop the ETs and indents kept on this tablet too.
        viewModelScope.launch {
            client.resets.collect { n -> if (n > 0) { ets.clear(); indents.value = emptySet() } }
        }
        viewModelScope.launch {
            runCatching {
                Discovery.listen(app).collect { s ->
                    found.update { list -> (list.filterNot { it.host == s.host } + s).sortedBy { it.name } }
                }
            }
        }
        val station = client.state.map { (it as? ConnState.Connected)?.airports?.firstOrNull() }.distinctUntilChanged()
        // VATSIM METAR every 5 minutes (used only while EuroScope has sent none) and ATIS letter every minute.
        viewModelScope.launch {
            station.collectLatest { icao ->
                vatsimMetar.value = null
                if (icao == null) return@collectLatest
                while (true) {
                    Metar.fetch(icao)?.let { vatsimMetar.value = it to System.currentTimeMillis() }
                    delay(5 * 60_000L)
                }
            }
        }
        viewModelScope.launch {
            station.collectLatest { icao ->
                atis.value = null
                if (icao == null) return@collectLatest
                while (true) {
                    atis.value = Atis.fetchBoth(icao)
                    delay(60_000L)
                }
            }
        }
        viewModelScope.launch {
            combine(station, client.metars, vatsimMetar, atis, client.transitionAltitude) { icao, es, vatsim, a, ta ->
                val m = icao?.let { es[it.uppercase()] } ?: vatsim
                Weather(
                    icao.orEmpty(), m?.first, m?.second ?: 0L, a?.dep, a?.text, a?.arr,
                    transitionLevel(a?.text, m?.first?.let { metarQnh(it) }, ta),
                )
            }.collect { weather.value = it }
        }
        // Reconnect to the last PC automatically when the app opens.
        client.lastHost?.let { client.connect(it, client.lastPort) }
    }

    override fun onCleared() = client.disconnect()
}

class MainActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        goFullScreen()
        setContent { App() }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) goFullScreen() // dialogs and the keyboard can bring the bars back
    }

    /** Full screen: status and navigation bars hidden; swipe from the edge shows them for a moment. */
    private fun goFullScreen() {
        WindowCompat.setDecorFitsSystemWindows(window, false)
        WindowCompat.getInsetsController(window, window.decorView).apply {
            hide(WindowInsetsCompat.Type.systemBars())
            systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        }
    }
}

@Composable
private fun App(vm: BoardViewModel = viewModel()) {
    val state by vm.client.state.collectAsStateWithLifecycle()
    val strips by vm.client.strips.collectAsStateWithLifecycle()
    val airports by vm.client.airports.collectAsStateWithLifecycle()
    val found by vm.found.collectAsStateWithLifecycle()
    val order by vm.client.order.collectAsStateWithLifecycle()
    val controllers by vm.client.controllers.collectAsStateWithLifecycle()
    val flightPlan by vm.client.flightPlan.collectAsStateWithLifecycle()
    val info by vm.client.info.collectAsStateWithLifecycle()
    val ets by vm.ets.times.collectAsStateWithLifecycle()
    val weather by vm.weather.collectAsStateWithLifecycle()
    val design by vm.design.collectAsStateWithLifecycle()
    val indents by vm.indents.collectAsStateWithLifecycle()
    var editing by remember { mutableStateOf<Pair<String, Field>?>(null) }
    var showConnect by remember { mutableStateOf(false) }
    var selected by remember { mutableStateOf<String?>(null) }
    var showHistory by remember { mutableStateOf(false) }
    val context = LocalContext.current

    // Selecting an aircraft in EuroScope (clicking its tag) selects its strip here too.
    val asel by vm.client.asel.collectAsStateWithLifecycle()
    LaunchedEffect(asel) { asel?.let { selected = it.first } }

    LaunchedEffect(Unit) {
        vm.client.messages.collect { Toast.makeText(context, it, Toast.LENGTH_LONG).show() }
    }

    Column(
        Modifier.fillMaxSize().background(EC.console).displayCutoutPadding().padding(6.dp),
        verticalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        val board = state is ConnState.Connected || (state is ConnState.Connecting && strips.isNotEmpty())
        if (!board || showConnect) {
            ConnectScreen(state, found, vm.client.lastHost, vm.client.lastCode, design, vm::setDesign) { host, port, code ->
                showConnect = false
                vm.client.connect(host, port, code.ifBlank { null })
            }
            return@Column
        }

        TopBar(
            state, weather,
            historyCount = strips.values.count { it.history.isNotEmpty() },
            onHistory = { showHistory = true },
        ) { showConnect = true; vm.client.disconnect() }
        if (showHistory) HistoryDialog(
            strips.values.filter { it.history.isNotEmpty() }.sortedByDescending { it.history },
            ets,
            onRestore = { vm.client.restore(it) },
            onDismiss = { showHistory = false },
        )
        BoardScreen(
            strips = strips,
            order = order,
            ets = ets,
            selected = selected,
            design = design,
            indents = indents,
            onEdit = { s, f ->
                // Any use of a strip selects it (green) until another strip is used, here and in EuroScope.
                if (selected != s.callsign) vm.client.select(s.callsign)
                selected = s.callsign
                when (f) {
                    Field.CALLSIGN -> vm.client.requestControllers(s.callsign)
                    Field.ROUTE -> vm.client.requestFlightPlan(s.callsign)
                    Field.INFO -> vm.client.requestInfo(s.callsign)
                    else -> {}
                }
                // CLR is a tick: one tap toggles it, no popup.
                if (f == Field.CLR) vm.client.setClearance(s.callsign, !s.clearance)
                else if (f == Field.STAND) vm.client.standAuto(s.callsign)
                else if (f == Field.INDENT) vm.indents.update { if (s.callsign in it) it - s.callsign else it + s.callsign }
                else if (f != Field.SELECT) editing = s.callsign to f
            },
            onReorder = { bay, list -> vm.client.reorder(bay, list) },
        )
    }

    editing?.let { (cs, field) ->
        val s: Strip = strips[cs] ?: run { editing = null; return@let }
        when (field) {
            Field.CALLSIGN -> {
                ControllerDialog(
                    strip = s, choice = controllers,
                    onDismiss = { editing = null },
                    onAssume = { vm.client.assume(cs) },
                    onRelease = { vm.client.release(cs) },
                    onAccept = { vm.client.acceptHandoff(cs) },
                    onRefuse = { vm.client.refuseHandoff(cs) },
                    onTransfer = { vm.client.transfer(cs, it) },
                )
                return@let
            }
            Field.ROUTE -> {
                FlightPlanDialog(cs, flightPlan, onDismiss = { editing = null }, onAmend = { vm.client.amend(cs, it) })
                return@let
            }
            Field.STS -> {
                StsDialog(s, onDismiss = { editing = null }) { vm.client.setGroundState(cs, it) }
                return@let
            }
            Field.ET -> {
                EtDialog(s, ets[cs].orEmpty(), onDismiss = { editing = null }) { vm.ets.set(cs, it) }
                return@let
            }
            Field.SSR -> {
                SsrDialog(
                    s, onDismiss = { editing = null },
                    onAuto = { vm.client.squawk(cs, "auto") },
                    onManual = { vm.client.squawk(cs, "manual", it) },
                    onVfr = { vm.client.squawk(cs, "vfr") },
                )
                return@let
            }
            Field.INFO -> {
                InfoDialog(s, info) { editing = null }
                return@let
            }
            else -> {}
        }
        EditDialog(
            strip = s, field = field, airports = airports,
            onDismiss = { editing = null },
            onCfl = { vm.client.setCfl(cs, it) },
            onRunwayProcedure = { rwy, proc -> vm.client.setRunwayAndProcedure(s, rwy, proc) },
            onNote = { vm.client.setNote(cs, it) },
            onStand = { vm.client.setStand(cs, it) },
            design = design,
        )
    }
}
