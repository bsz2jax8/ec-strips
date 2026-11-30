package app.ecstrips.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.remember
import androidx.compose.ui.text.input.KeyboardCapitalization
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import app.ecstrips.data.Controller
import app.ecstrips.data.ControllerChoice
import app.ecstrips.data.FlightPlanDetail
import app.ecstrips.data.Strip
import app.ecstrips.data.formatLevel

private val titleStyle = TextStyle(EC.ink, 13.sp, FontWeight.Bold, letterSpacing = 1.sp)
private val sectionStyle = TextStyle(EC.muted, 10.sp, letterSpacing = 1.sp)
private val monoStyle = TextStyle(EC.ink, 14.sp, FontWeight.SemiBold, fontFamily = EC.mono)

/**
 * Tap on a callsign: assume, release, accept or refuse a handoff, or transfer
 * to one of the controllers EuroScope predicts on the route (others listed below).
 */
@Composable
fun ControllerDialog(
    strip: Strip,
    choice: ControllerChoice?,
    onDismiss: () -> Unit,
    onAssume: () -> Unit,
    onRelease: () -> Unit,
    onAccept: () -> Unit,
    onRefuse: () -> Unit,
    onTransfer: (String) -> Unit,
) {
    Dialog(onDismissRequest = onDismiss) {
        Column(
            Modifier.width(420.dp).background(EC.bayHead).border(2.dp, EC.ink).padding(10.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Text("${strip.callsign} · CONTROL", style = titleStyle)
            val owner = when (strip.tracking) {
                "me" -> "Tracked by you"
                "other" -> "Tracked by ${strip.trackingBy}"
                else -> "Not tracked"
            }
            Text(
                owner + if (strip.handoffTo.isNotEmpty()) ", transfer to ${strip.handoffTo} in progress" else "",
                style = TextStyle(EC.ink, 13.sp),
            )

            if (strip.handoffToMe) {
                Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                    ActionBtn("ACCEPT", Modifier.weight(1f), highlight = true) { onAccept(); onDismiss() }
                    ActionBtn("REFUSE", Modifier.weight(1f)) { onRefuse(); onDismiss() }
                }
            }
            Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                if (strip.tracking != "me") ActionBtn("ASSUME", Modifier.weight(1f)) { onAssume(); onDismiss() }
                if (strip.tracking == "me") ActionBtn("RELEASE", Modifier.weight(1f)) { onRelease(); onDismiss() }
            }

            if (strip.tracking == "me") {
                when {
                    choice == null || choice.callsign != strip.callsign ->
                        Text("Asking EuroScope for controllers…", style = sectionStyle)
                    else -> LazyColumn(
                        Modifier.heightIn(max = 340.dp),
                        verticalArrangement = Arrangement.spacedBy(3.dp),
                    ) {
                        item { Text("TRANSFER TO · NEXT ON ROUTE", style = sectionStyle) }
                        if (choice.next.isEmpty()) item {
                            Text("EuroScope predicts no other online controller on the route.", style = TextStyle(EC.ink, 12.sp))
                        }
                        items(choice.next, key = { "n" + it.callsign }) { c ->
                            ControllerRow(c, highlight = true) { onTransfer(c.callsign); onDismiss() }
                        }
                        val others = choice.others.filter { o -> choice.next.none { it.callsign == o.callsign } }
                        if (others.isNotEmpty()) item {
                            Text("OTHER CONTROLLERS ONLINE", style = sectionStyle, modifier = Modifier.padding(top = 6.dp))
                        }
                        items(others, key = { "o" + it.callsign }) { c ->
                            ControllerRow(c, highlight = false) { onTransfer(c.callsign); onDismiss() }
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun ControllerRow(c: Controller, highlight: Boolean, onClick: () -> Unit) {
    Row(
        Modifier
            .fillMaxWidth()
            .background(if (highlight) EC.arr else EC.strip)
            .border(1.dp, EC.stripLine)
            .clickable(onClick = onClick)
            .padding(horizontal = 8.dp, vertical = 9.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(c.callsign, style = monoStyle, modifier = Modifier.weight(1f))
        Text(c.positionId, style = monoStyle.copy(fontSize = 12.sp), modifier = Modifier.width(44.dp))
        Text(c.frequency, style = monoStyle)
    }
}

@Composable
private fun ActionBtn(text: String, modifier: Modifier = Modifier, highlight: Boolean = false, onClick: () -> Unit) {
    Box(
        modifier
            .background(if (highlight) EC.dep else EC.strip)
            .border(1.dp, EC.stripLine)
            .clickable(onClick = onClick)
            .padding(vertical = 12.dp),
        contentAlignment = Alignment.Center,
    ) { Text(text, style = monoStyle, textAlign = TextAlign.Center) }
}

/**
 * Tap on the route: the whole flight plan, laid out like EuroScope's flight plan dialog.
 * The white fields can be edited; AMEND sends only what changed.
 */
@Composable
fun FlightPlanDialog(
    callsign: String,
    fp: FlightPlanDetail?,
    onDismiss: () -> Unit,
    onAmend: (Map<String, String>) -> Unit,
) {
    Dialog(onDismissRequest = onDismiss, properties = DialogProperties(usePlatformDefaultWidth = false)) {
        Column(
            Modifier.width(760.dp).background(EC.bayHead).border(2.dp, EC.ink).padding(10.dp),
            verticalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("FLIGHT PLAN · $callsign", style = titleStyle, modifier = Modifier.weight(1f))
            }
            if (fp == null || fp.callsign != callsign) {
                Text("Loading from EuroScope…", style = sectionStyle)
                Text("CLOSE", style = titleStyle, modifier = Modifier.clickable(onClick = onDismiss).padding(6.dp))
                return@Column
            }
            val start = remember(fp) {
                mapOf(
                    "aircraft" to fp.aircraft.ifEmpty { "${fp.type}/${fp.wake}" },
                    "rules" to fp.rules,
                    "adep" to fp.adep,
                    "ades" to fp.ades,
                    "altn" to fp.altn,
                    "tas" to (if (fp.tas > 0) fp.tas.toString() else ""),
                    "rfl" to formatLevel(fp.rfl, transitionAltitude = 0).let { if (it.firstOrNull()?.isDigit() == true) "FL$it" else it },
                    "eobt" to fp.eobt,
                    "eet" to hm(fp.eetH, fp.eetM),
                    "squawk" to fp.squawk,
                    "route" to fp.route,
                    "remarks" to fp.remarks,
                )
            }
            val values = remember(fp) { mutableStateMapOf<String, String>().apply { putAll(start) } }
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                FpReadOnly("CALLSIGN", fp.callsign, Modifier.weight(1f))
                FpField("A/C TYPE", "aircraft", values, Modifier.weight(1.4f))
                FpField("RULES", "rules", values, Modifier.weight(0.6f))
                FpField("DEPART", "adep", values, Modifier.weight(1f))
                FpField("ARRIVE", "ades", values, Modifier.weight(1f))
                FpField("ALTERNATE", "altn", values, Modifier.weight(1f))
            }
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                FpField("TAS", "tas", values, Modifier.weight(1f))
                FpField("RFL", "rfl", values, Modifier.weight(1f))
                FpField("EOBT", "eobt", values, Modifier.weight(1f))
                FpReadOnly("ATD", fp.atd, Modifier.weight(1f))
                FpField("EET", "eet", values, Modifier.weight(1f))
                FpReadOnly("FUEL", hm(fp.fuelH, fp.fuelM), Modifier.weight(1f))
                FpField("SQUAWK", "squawk", values, Modifier.weight(1f))
            }
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                FpReadOnly("SID", fp.sid, Modifier.weight(1f))
                FpReadOnly("DEP RWY", fp.depRwy, Modifier.weight(1f))
                FpReadOnly("STAR", fp.star, Modifier.weight(1f))
                FpReadOnly("ARR RWY", fp.arrRwy, Modifier.weight(1f))
                FpReadOnly("VOICE", commLabel(fp.comm), Modifier.weight(1f))
                FpReadOnly("PILOT", fp.pilot, Modifier.weight(1.5f))
            }
            FpEdit("ROUTE", values["route"].orEmpty(), Modifier.fillMaxWidth(), minHeight = 80) { values["route"] = it.uppercase() }
            FpEdit("REMARKS", values["remarks"].orEmpty(), Modifier.fillMaxWidth(), minHeight = 56) { values["remarks"] = it }
            Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                Box(Modifier.weight(1f))
                ActionBtn("CANCEL", Modifier.width(140.dp)) { onDismiss() }
                ActionBtn("AMEND", Modifier.width(140.dp), highlight = true) {
                    val changed = values.filter { (k, v) -> v.trim() != start[k].orEmpty().trim() }.mapValues { it.value.trim() }
                    if (changed.isNotEmpty()) onAmend(changed)
                    onDismiss()
                }
            }
        }
    }
}

@Composable
private fun FpField(label: String, key: String, values: MutableMap<String, String>, modifier: Modifier) =
    FpEdit(label, values[key].orEmpty(), modifier) { values[key] = it.uppercase() }

@Composable
private fun FpReadOnly(label: String, value: String, modifier: Modifier) {
    Column(modifier) {
        Text(label, style = sectionStyle)
        Text(
            value.ifEmpty { " " },
            style = monoStyle,
            maxLines = 1,
            modifier = Modifier.fillMaxWidth().background(EC.strip).border(1.dp, EC.stripLine)
                .padding(horizontal = 5.dp, vertical = 4.dp),
        )
    }
}

@Composable
private fun FpEdit(label: String, value: String, modifier: Modifier, minHeight: Int = 0, onChange: (String) -> Unit) {
    Column(modifier) {
        Text(label, style = sectionStyle)
        BasicTextField(
            value, onChange,
            singleLine = minHeight == 0,
            textStyle = monoStyle.copy(fontWeight = if (minHeight == 0) FontWeight.SemiBold else FontWeight.Normal),
            keyboardOptions = KeyboardOptions(capitalization = KeyboardCapitalization.Characters),
            modifier = Modifier.fillMaxWidth().heightIn(min = minHeight.dp).background(EC.selected)
                .border(1.dp, EC.stripLine).padding(horizontal = 5.dp, vertical = 4.dp),
        )
    }
}

private fun hm(h: String, m: String): String =
    if (h.isBlank() && m.isBlank()) "" else "${h.ifBlank { "0" }.padStart(2, '0')}${m.ifBlank { "0" }.padStart(2, '0')}"

private fun commLabel(c: String) = when (c.uppercase()) {
    "V" -> "VOICE"
    "R" -> "RECEIVE"
    "T" -> "TEXT"
    else -> c
}
