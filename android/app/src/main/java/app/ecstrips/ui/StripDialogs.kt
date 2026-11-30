package app.ecstrips.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.window.Dialog
import app.ecstrips.data.FlightInfo
import app.ecstrips.data.GROUND_STATES
import app.ecstrips.data.Strip
import app.ecstrips.data.spokenCallsign
import java.time.ZoneOffset
import java.time.ZonedDateTime

private val title = TextStyle(EC.ink, 13.sp, FontWeight.Bold, letterSpacing = 1.sp)
private val section = TextStyle(EC.muted, 10.sp, letterSpacing = 1.sp)

@Composable
private fun Panel(heading: String, width: Dp = 420.dp, onDismiss: () -> Unit, content: @Composable ColumnScope.() -> Unit) {
    Dialog(onDismissRequest = onDismiss) {
        Column(
            Modifier.width(width).background(EC.bayHead).border(2.dp, EC.ink).padding(10.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Text(heading.uppercase(), style = title)
            content()
        }
    }
}

/** Buttons in rows of [perRow]; the last row is padded so every button has the same width. */
@Composable
private fun <T> Grid(items: List<T>, perRow: Int, content: @Composable (T, Modifier) -> Unit) {
    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
        items.chunked(perRow).forEach { row ->
            Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                row.forEach { content(it, Modifier.weight(1f)) }
                repeat(perRow - row.size) { androidx.compose.foundation.layout.Spacer(Modifier.weight(1f)) }
            }
        }
    }
}

/** STS column of EuroScope's departure list. */
@Composable
fun StsDialog(strip: Strip, onDismiss: () -> Unit, onPick: (String) -> Unit) {
    Panel("${strip.callsign} · Status", 360.dp, onDismiss) {
        Grid(GROUND_STATES, 2) { (code, label), m ->
            Btn(label, m, highlight = code.equals(strip.groundState, ignoreCase = true)) { onPick(code); onDismiss() }
        }
    }
}

/**
 * Estimated time, two taps: first a 5-minute block of the next hour (from now, rounded up),
 * then the exact minute in that block (e.g. 2050 … 2055).
 */
@Composable
fun EtDialog(strip: Strip, current: String, onDismiss: () -> Unit, onPick: (String) -> Unit) {
    val base = remember {
        val now = ZonedDateTime.now(ZoneOffset.UTC)
        ((now.hour * 60 + now.minute + 4) / 5) * 5
    }
    var page by remember { mutableIntStateOf(0) }
    var block by remember { mutableStateOf<Int?>(null) }
    fun hhmm(m: Int): String {
        val x = ((m % 1440) + 1440) % 1440
        return "%02d%02d".format(x / 60, x % 60)
    }
    Panel("${strip.callsign} · Estimated time (UTC)", 440.dp, onDismiss) {
        Text(if (block == null) "1. PICK THE 5-MINUTE BLOCK" else "2. PICK THE MINUTE", style = section)
        val start = base + page * 60
        Grid((0 until 12).map { start + it * 5 }, 4) { m, mod ->
            Btn(hhmm(m), mod, highlight = m == block) { block = m }
        }
        block?.let { b ->
            Text("MINUTE", style = section)
            Grid((0..5).map { b + it }, 6) { m, mod ->
                Btn(hhmm(m), mod, highlight = hhmm(m) == current) { onPick(hhmm(m)); onDismiss() }
            }
        }
        Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
            Btn("◀ EARLIER", Modifier.weight(1f)) { page--; block = null }
            Btn("LATER ▶", Modifier.weight(1f)) { page++; block = null }
            Btn("CLEAR", Modifier.weight(1f)) { onPick(""); onDismiss() }
        }
        Text("ET stays on this tablet. It is not sent to EuroScope.", style = section)
    }
}

/** Like EuroScope's squawk menu: AUTO ASSIGN, MANUAL SET, VFR (7000). */
@Composable
fun SsrDialog(strip: Strip, onDismiss: () -> Unit, onAuto: () -> Unit, onManual: (String) -> Unit, onVfr: () -> Unit) {
    var manual by remember { mutableStateOf(false) }
    Panel("${strip.callsign} · SSR ${strip.ssr}", 360.dp, onDismiss) {
        if (!manual) {
            Btn("AUTO ASSIGN", Modifier.fillMaxWidth()) { onAuto(); onDismiss() }
            Btn("MANUAL SET", Modifier.fillMaxWidth()) { manual = true }
            Btn("VFR  7000", Modifier.fillMaxWidth()) { onVfr(); onDismiss() }
        } else {
            var code by remember { mutableStateOf(strip.assignedSquawk) }
            val ok = code.length == 4 && code.all { it in '0'..'7' }
            val focus = remember { FocusRequester() }
            LaunchedEffect(Unit) { focus.requestFocus() }
            BasicTextField(
                code, { v -> code = v.filter { it in '0'..'7' }.take(4) },
                singleLine = true,
                textStyle = TextStyle(EC.ink, 22.sp, FontWeight.SemiBold, fontFamily = EC.mono),
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.NumberPassword, imeAction = ImeAction.Done),
                keyboardActions = KeyboardActions(onDone = { if (ok) { onManual(code); onDismiss() } }),
                modifier = Modifier.fillMaxWidth().background(EC.selected).border(1.dp, EC.ink).padding(8.dp)
                    .focusRequester(focus),
            )
            Text(if (ok) " " else "Four digits, 0 to 7", style = section)
            Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                Btn("BACK", Modifier.weight(1f)) { manual = false }
                Btn("SET", Modifier.weight(1f), highlight = ok) { if (ok) { onManual(code); onDismiss() } }
            }
        }
    }
}

/** "LZIB Bratislava - M. R. Stefanik": ICAO, city, dash, airport name (whatever is known). */
private fun aerodrome(icao: String, city: String, name: String): String {
    val place = listOf(city, name).filter { it.isNotBlank() }.distinct().joinToString(" - ")
    return if (place.isEmpty()) "$icao · unknown" else "$icao $place"
}

/** Tap on the aerodrome / RFL block: how to say the callsign, and where the flight comes from and goes. */
@Composable
fun InfoDialog(strip: Strip, info: FlightInfo?, onDismiss: () -> Unit) {
    Panel(strip.callsign, 460.dp, onDismiss) {
        if (info == null || info.callsign != strip.callsign) {
            Text("Asking EuroScope…", style = section)
            return@Panel
        }
        val value = TextStyle(EC.ink, 15.sp, FontWeight.SemiBold)
        Text("CALLSIGN", style = section)
        Text(
            spokenCallsign(strip.callsign, info.airlineCode, info.telephony),
            style = TextStyle(EC.ink, 20.sp, FontWeight.Bold, fontFamily = EC.mono, letterSpacing = 1.sp),
        )
        if (info.airline.isNotEmpty()) Text(info.airline, style = value)
        Text("FROM", style = section)
        Text(aerodrome(info.adep, info.adepCity, info.adepName), style = value)
        Text("TO", style = section)
        Text(aerodrome(info.ades, info.adesCity, info.adesName), style = value)
        if (!info.icaoFilesFound) Text(
            "EuroScope's ICAO_Airlines.txt was not found. Type .strips icao <folder> in EuroScope.",
            style = section,
        )
    }
}
