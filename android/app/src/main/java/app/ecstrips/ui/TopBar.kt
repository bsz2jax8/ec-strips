package app.ecstrips.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.window.Dialog
import app.ecstrips.data.ConnState
import app.ecstrips.data.Weather
import app.ecstrips.data.metarQnh
import app.ecstrips.data.metarWind
import kotlinx.coroutines.delay
import java.time.Instant
import java.time.ZoneOffset
import java.time.format.DateTimeFormatter

private val muted = TextStyle(EC.uiMuted, 10.sp, letterSpacing = 1.sp)
private val clockFmt = DateTimeFormatter.ofPattern("HH:mm:ss").withZone(ZoneOffset.UTC)

/** Top of the board: UTC clock (tap for History), ATIS letter / wind / QNH (tap for the full METAR), two WTC timers, connection. */
@Composable
fun TopBar(
    state: ConnState,
    weather: Weather,
    historyCount: Int,
    onHistory: () -> Unit,
    onDisconnect: () -> Unit,
) {
    var now by remember { mutableLongStateOf(System.currentTimeMillis()) }
    var showMetar by remember { mutableStateOf(false) }
    LaunchedEffect(Unit) {
        while (true) {
            now = System.currentTimeMillis()
            delay(250)
        }
    }
    val big = TextStyle(EC.ui, 18.sp, FontWeight.Bold, fontFamily = EC.mono)
    Row(
        Modifier.fillMaxWidth().background(Color(0xFF10142B)).border(1.dp, Color(0xFF2C3560))
            .padding(horizontal = 12.dp, vertical = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        // Clock and weather share one text baseline. Tapping the weather opens the full METAR.
        // The weather row has priority: it keeps its full width, the other elements share what is left.
        Row(verticalAlignment = Alignment.Bottom, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            // Tapping the clock opens History (released strips).
            Row(
                Modifier.alignByBaseline().clickable(onClick = onHistory),
                verticalAlignment = Alignment.Bottom,
                horizontalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                Text(
                    clockFmt.format(Instant.ofEpochMilli(now)),
                    style = TextStyle(EC.ui, 26.sp, FontWeight.SemiBold, fontFamily = EC.mono),
                    modifier = Modifier.alignByBaseline(),
                )
                Text("UTC", style = muted, modifier = Modifier.alignByBaseline())
                if (historyCount > 0) Text(
                    "HISTORY $historyCount",
                    style = TextStyle(Color(0xFF10142B), 10.sp, FontWeight.Bold, letterSpacing = 1.sp),
                    modifier = Modifier.alignByBaseline().background(EC.uiMuted).padding(horizontal = 5.dp),
                )
            }
            Row(
                Modifier.alignByBaseline().clickable { showMetar = true }.padding(start = 6.dp),
                verticalAlignment = Alignment.Bottom,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                val m = weather.metar
                val slash = big.copy(color = EC.uiMuted, fontWeight = FontWeight.Normal)
                // ↓ arrival ATIS first, then ↑ departure ATIS; the arrows white and larger than the letters.
                val arrow = big.copy(color = EC.ui, fontSize = 24.sp)
                Text("↓", style = arrow, modifier = Modifier.alignByBaseline())
                Text(
                    weather.atisArrLetter ?: "—",
                    style = big.copy(color = if (weather.atisArrLetter != null) EC.dep else EC.uiMuted),
                    modifier = Modifier.alignByBaseline(),
                )
                Text("↑", style = arrow, modifier = Modifier.alignByBaseline())
                Text(
                    weather.atisLetter ?: "—",
                    style = big.copy(color = if (weather.atisLetter != null) EC.dep else EC.uiMuted), softWrap = false,
                    modifier = Modifier.alignByBaseline(),
                )
                Text("/", style = slash, modifier = Modifier.alignByBaseline())
                Text(m?.let { metarWind(it) } ?: "—", style = big, softWrap = false, maxLines = 1, modifier = Modifier.alignByBaseline())
                Text("/", style = slash, modifier = Modifier.alignByBaseline())
                Text(m?.let { metarQnh(it) } ?: "—", style = big, modifier = Modifier.alignByBaseline())
                Text("/", style = slash, modifier = Modifier.alignByBaseline())
                Text(weather.tl ?: "TL—", style = big, modifier = Modifier.alignByBaseline())
            }
        }
        WtcTimer("WTC1", now)
        WtcTimer("WTC2", now)
        when (state) {
            is ConnState.Connected -> Text(
                "${state.controller.ifEmpty { "NOT LOGGED IN" }} · ${state.airports.joinToString(" ")}",
                style = TextStyle(EC.uiMuted, 12.sp, FontWeight.Bold, letterSpacing = 1.sp, textAlign = TextAlign.End),
                maxLines = 1, overflow = TextOverflow.Ellipsis, modifier = Modifier.weight(1f),
            )
            is ConnState.Connecting -> Text(
                "RECONNECTING…",
                style = TextStyle(EC.error, 12.sp, FontWeight.Bold, letterSpacing = 1.sp, textAlign = TextAlign.End),
                maxLines = 1, overflow = TextOverflow.Ellipsis, modifier = Modifier.weight(1f),
            )
            else -> Spacer(Modifier.weight(1f))
        }
        // Small DISC button.
        Text(
            "DISC", style = TextStyle(EC.uiMuted, 10.sp, FontWeight.Bold, letterSpacing = 1.sp),
            modifier = Modifier.border(1.dp, Color(0xFF3A4475)).clickable(onClick = onDisconnect)
                .padding(horizontal = 6.dp, vertical = 4.dp),
        )
    }

    if (showMetar) Dialog(onDismissRequest = { showMetar = false }) {
        val section = TextStyle(EC.muted, 10.sp, letterSpacing = 1.sp)
        Column(
            Modifier.widthIn(max = 560.dp).background(EC.bayHead).border(2.dp, EC.ink)
                .clickable { showMetar = false }.padding(12.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Text("${weather.station.ifEmpty { "—" }} · WEATHER", style = TextStyle(EC.ink, 13.sp, FontWeight.Bold, letterSpacing = 1.sp))
            Text("METAR", style = section)
            Text(
                weather.metar ?: "No METAR yet",
                style = TextStyle(EC.ink, 17.sp, FontWeight.SemiBold, fontFamily = EC.mono),
            )
            Text("ATIS ↑${weather.atisLetter ?: "—"} ↓${weather.atisArrLetter ?: "—"}  ${weather.tl ?: ""}", style = section)
            Text(
                weather.atisText?.takeIf { it.isNotBlank() } ?: "No ATIS online for ${weather.station}.",
                style = TextStyle(EC.ink, 14.sp, fontFamily = EC.mono),
            )
            Text("The ATIS letter comes from the VATSIM network data; EuroScope does not give it to plugins.", style = section)
        }
    }
}

/**
 * Wake turbulence separation timer. "--" at rest. Tap: 2 / 3 / 4 MIN. Then it counts down
 * and shows GO! at zero. Tapping GO! offers the times again; tapping elsewhere returns to "--".
 * While a countdown runs, the options also offer RESET.
 */
@Composable
private fun WtcTimer(name: String, now: Long) {
    var end by rememberSaveable { mutableLongStateOf(0L) }
    var go by rememberSaveable { mutableStateOf(false) }
    var open by remember { mutableStateOf(false) }

    val expired = end != 0L && now >= end
    LaunchedEffect(expired) { if (expired) { end = 0L; go = true } }
    val running = end != 0L && !expired
    val left = if (running) ((end - now + 999) / 1000).coerceAtLeast(0) else 0
    val text = when {
        go || expired -> "GO!"
        running -> "%d:%02d".format(left / 60, left % 60)
        else -> "--"
    }
    val bg = when {
        go -> if ((now / 500) % 2 == 0L) Color(0xFF3FAE5A) else Color(0xFF2A7D3F)
        else -> Color(0xFF1B2142)
    }
    Row(
        Modifier
            .heightIn(min = 40.dp)
            .background(bg)
            .border(1.dp, if (running) EC.dep else if (go) Color(0xFF3FAE5A) else Color(0xFF3A4475))
            .clickable { open = true }
            .padding(horizontal = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        Text(
            text,
            style = TextStyle(
                if (go) Color(0xFF0B1A10) else if (running) EC.dep else EC.ui,
                18.sp, FontWeight.Bold, fontFamily = EC.mono, textAlign = TextAlign.Center,
            ),
            modifier = Modifier.width(46.dp),
        )
    }

    if (open) Dialog(onDismissRequest = {
        // Tapping elsewhere: back to "--", unless a countdown is running.
        open = false
        if (!running) { go = false; end = 0L }
    }) {
        Column(
            Modifier.background(EC.bayHead).border(2.dp, EC.ink).padding(10.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Text("$name · WAKE TURBULENCE", style = TextStyle(EC.ink, 13.sp, FontWeight.Bold, letterSpacing = 1.sp))
            Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                listOf(2, 3, 4).forEach { min ->
                    Btn("$min MIN", Modifier.width(96.dp)) {
                        end = System.currentTimeMillis() + min * 60_000L
                        go = false
                        open = false
                    }
                }
                if (running) Btn("RESET", Modifier.width(96.dp), color = Color(0xFFE9B4B4)) {
                    end = 0L; go = false; open = false
                }
            }
        }
    }
}
