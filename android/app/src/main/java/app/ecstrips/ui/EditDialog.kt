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
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.items
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardCapitalization
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.window.Dialog
import app.ecstrips.data.AirportInfo
import app.ecstrips.data.Strip
import app.ecstrips.data.formatLevel

/** Levels offered for CFL. Tower mostly hands out the initial climb, so low levels come first. */
val CFL_CHOICES: List<Int> = listOf(0, 2000, 3000, 4000, 5000) + (60..240 step 10).map { it * 100 }

private val btnText = TextStyle(
    color = EC.ink, fontSize = 15.sp, fontFamily = EC.mono,
    fontWeight = FontWeight.SemiBold, textAlign = TextAlign.Center,
)

@Composable
fun EditDialog(
    strip: Strip,
    field: Field,
    airports: Map<String, AirportInfo>,
    onDismiss: () -> Unit,
    onCfl: (Int) -> Unit,
    onRunwayProcedure: (rwy: String, proc: String?) -> Unit,
    onNote: (String) -> Unit,
    onStand: (String) -> Unit = {},
    /** Strip design: V2 shows levels without the "A" (050, 120). */
    design: Int = 1,
) {
    val procName = if (strip.isArrival) "STAR" else "SID"
    val title = when (field) {
        Field.CFL -> "Cleared level"
        Field.RWY_PROC -> if (strip.isOverflight) "Runway" else "Runway and $procName"
        Field.NOTE -> "Note (scratchpad, other controllers see it)"
        Field.STAND_MANUAL -> "Stand"
        else -> ""
    }
    Dialog(onDismissRequest = onDismiss) {
        Column(
            Modifier
                .width(420.dp)
                .background(EC.bayHead)
                .border(2.dp, EC.ink)
                .padding(10.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Text(
                "${strip.callsign} · $title".uppercase(),
                style = TextStyle(color = EC.ink, fontSize = 13.sp, fontWeight = FontWeight.Bold, letterSpacing = 1.sp),
            )
            when (field) {
                Field.CFL -> Choices(
                    CFL_CHOICES.map { (if (design >= 2) level3(it) else formatLevel(it)).ifEmpty { "NONE" } to it },
                    current = strip.cfl,
                ) { onCfl(it); onDismiss() }

                Field.RWY_PROC -> RunwayAndProcedure(strip, airports, procName) { rwy, proc ->
                    onRunwayProcedure(rwy, proc); onDismiss()
                }

                Field.NOTE -> {
                    TextEntry(strip.scratch, KeyboardType.Ascii, 30) { onNote(it); onDismiss() }
                    Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                        // LAND turns the NOTE box yellow on the strip.
                        Btn("LAND", Modifier.weight(1f), color = EC.note) { onNote("LAND"); onDismiss() }
                    }
                    Btn("CLEAR NOTE", Modifier.fillMaxWidth()) { onNote(""); onDismiss() }
                }

                Field.STAND_MANUAL -> {
                    // Stands from Ground Radar's stand file for this aerodrome, or type one.
                    val stands = airports[if (strip.isArrival) strip.ades else strip.adep]?.stands.orEmpty()
                    TextEntry(strip.stand, KeyboardType.Ascii, 6, focusNow = stands.isEmpty()) { onStand(it); onDismiss() }
                    if (stands.isNotEmpty()) Choices(stands.map { it to it }, current = strip.stand) { onStand(it); onDismiss() }
                    Btn("CLEAR STAND", Modifier.fillMaxWidth()) { onStand(""); onDismiss() }
                }

                else -> {}
            }
        }
    }
}

/**
 * Runway buttons on top, procedures for the selected runway below.
 * Picking a runway changes the list straight away; picking a procedure sends both.
 */
@Composable
private fun RunwayAndProcedure(
    strip: Strip,
    airports: Map<String, AirportInfo>,
    procName: String,
    onSet: (rwy: String, proc: String?) -> Unit,
) {
    val apt = airports[if (strip.isArrival) strip.ades else strip.adep]
    val procs = (if (strip.isArrival) apt?.stars else apt?.sids).orEmpty()
    val runways = (procs.map { it.rwy } +
        listOfNotNull(if (strip.isArrival) apt?.arrRwy else apt?.depRwy, strip.rwy))
        .filter { it.isNotBlank() }.distinct().sorted()
    var rwy by remember { mutableStateOf(strip.rwy) }

    Text("RUNWAY", style = TextStyle(color = EC.muted, fontSize = 10.sp, letterSpacing = 1.sp))
    if (runways.isEmpty()) {
        TextEntry(strip.rwy, KeyboardType.Ascii, 3) { onSet(it, null) }
        return
    }
    Choices(runways.map { it to it }, current = rwy) { rwy = it }

    if (strip.isOverflight) {
        Btn("SET RUNWAY $rwy", Modifier.fillMaxWidth()) { onSet(rwy, null) }
        return
    }

    Text("$procName FOR RUNWAY $rwy", style = TextStyle(color = EC.muted, fontSize = 10.sp, letterSpacing = 1.sp))
    val names = procs.filter { it.rwy == rwy }.map { it.name }.distinct().sorted()
    if (names.isEmpty()) {
        Text("The sector file has no ${procName}s for runway $rwy.", style = TextStyle(color = EC.ink, fontSize = 12.sp))
    } else {
        // Keep the highlight only if the current procedure belongs to the selected runway.
        Choices(names.map { it to it }, current = if (rwy == strip.rwy) strip.procedure else "") { onSet(rwy, it) }
    }
    Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
        Btn("NO $procName", Modifier.weight(1f)) { onSet(rwy, "") }
        if (rwy != strip.rwy) Btn("RWY ONLY", Modifier.weight(1f)) { onSet(rwy, null) }
    }
}

@Composable
private fun <T> Choices(options: List<Pair<String, T>>, current: T, onPick: (T) -> Unit) {
    LazyVerticalGrid(
        columns = GridCells.Fixed(4),
        modifier = Modifier.heightIn(max = 320.dp),
        horizontalArrangement = Arrangement.spacedBy(4.dp),
        verticalArrangement = Arrangement.spacedBy(4.dp),
    ) {
        items(options) { (text, value) ->
            Btn(text, highlight = value == current) { onPick(value) }
        }
    }
}

@Composable
internal fun Btn(
    text: String,
    modifier: Modifier = Modifier,
    highlight: Boolean = false,
    color: androidx.compose.ui.graphics.Color? = null,
    onClick: () -> Unit,
) {
    Box(
        modifier
            .background(color ?: if (highlight) EC.dep else EC.strip)
            .border(1.dp, EC.stripLine)
            .clickable(onClick = onClick)
            .padding(vertical = 10.dp),
        contentAlignment = Alignment.Center,
    ) {
        Text(text, style = btnText.copy(fontSize = if (text.length > 6) 12.sp else 15.sp), maxLines = 1)
    }
}

@Composable
private fun TextEntry(initial: String, type: KeyboardType, maxLen: Int, focusNow: Boolean = true, onDone: (String) -> Unit) {
    var value by remember { mutableStateOf(initial) }
    val focus = remember { FocusRequester() }
    LaunchedEffect(Unit) { if (focusNow) focus.requestFocus() }
    Row(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalAlignment = Alignment.CenterVertically) {
        BasicTextField(
            value = value,
            onValueChange = { value = it.uppercase().take(maxLen) },
            singleLine = true,
            textStyle = btnText.copy(textAlign = TextAlign.Start, fontSize = 18.sp),
            keyboardOptions = KeyboardOptions(
                keyboardType = type, imeAction = ImeAction.Done,
                capitalization = KeyboardCapitalization.Characters,
            ),
            keyboardActions = KeyboardActions(onDone = { onDone(value.trim()) }),
            modifier = Modifier
                .weight(1f)
                .background(EC.selected)
                .border(1.dp, EC.ink)
                .padding(8.dp)
                .focusRequester(focus),
        )
        Btn("SET", Modifier.width(72.dp)) { onDone(value.trim()) }
    }
}
