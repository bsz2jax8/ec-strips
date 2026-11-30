package app.ecstrips.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.runtime.remember
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.layout.LayoutCoordinates
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.IntrinsicSize
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.draw.drawWithContent
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.ColorFilter
import androidx.compose.ui.graphics.ColorMatrix
import androidx.compose.ui.graphics.Paint
import androidx.compose.ui.graphics.drawscope.drawIntoCanvas
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import app.ecstrips.data.Strip
import app.ecstrips.data.formatLevel
import app.ecstrips.data.groundStateLabel

enum class Field { CFL, RWY_PROC, NOTE, CALLSIGN, ROUTE, CLR, STS, ET, SSR, INFO, SELECT, INDENT, STAND, STAND_MANUAL }

private val small = TextStyle(color = EC.ink, fontSize = 12.sp, fontFamily = EC.mono)
private val label = TextStyle(color = EC.muted, fontSize = 8.sp, letterSpacing = 0.5.sp)

/** Height of one box row; the SSR, RWY, ET and bottom band boxes all use it so their lines meet. */
private val ROW = 30.dp
private val RIGHT = 52.dp

/** Released strip: drawn in grey and a little faded until it moves to History. */
private fun Modifier.greyedOut(): Modifier = drawWithContent {
    val paint = Paint().apply {
        colorFilter = ColorFilter.colorMatrix(ColorMatrix().apply { setToSaturation(0f) })
        alpha = 0.6f
    }
    drawIntoCanvas { it.saveLayer(androidx.compose.ui.geometry.Rect(Offset.Zero, size), paint) }
    drawContent()
    drawIntoCanvas { it.restore() }
}

/**
 * One EC style strip:
 *  | type/wake       | [ CALLSIGN ]  EOBT  ●            | CFL |
 *  | other aerodrome | SID/STAR route             | ET  | SSR |
 *  | RFL (large)     | CLR | STS     | NOTE             | RWY |
 */
@OptIn(ExperimentalFoundationApi::class)
@Composable
fun StripView(
    strip: Strip,
    modifier: Modifier = Modifier,
    et: String = "",
    selected: Boolean = false,
    /** Where the callsign sits inside the strip, so a long press there is not taken as a drag. */
    onCallsignArea: (Rect) -> Unit = {},
    onField: (Field) -> Unit = {},
) {
    val root = remember { arrayOfNulls<LayoutCoordinates>(1) }
    val kindColor = when {
        strip.isArrival -> EC.arr
        strip.isOverflight -> EC.over
        else -> EC.dep
    }
    Row(
        modifier
            .then(if (strip.releasedLeft > 0) Modifier.greyedOut() else Modifier)
            .fillMaxWidth()
            .height(IntrinsicSize.Min)
            .background(EC.strip)
            // Selected strip: darker grey frame, until another strip is used.
            .border(if (selected) 3.dp else 1.dp, if (selected) EC.selectedFrame else EC.stripLine)
            .onGloballyPositioned { root[0] = it },
    ) {
        Box(Modifier.width(5.dp).fillMaxHeight().background(kindColor))

        // Left: aircraft; tap the aerodrome / level block for spoken callsign and aerodrome names.
        Column(
            Modifier.width(64.dp).padding(horizontal = 3.dp, vertical = 2.dp),
            verticalArrangement = Arrangement.spacedBy(1.dp),
        ) {
            Text("${strip.type}/${strip.wake}", style = small, maxLines = 1)
            Column(Modifier.fillMaxWidth().clickable { onField(Field.INFO) }) {
                Text(strip.otherEnd, style = small, maxLines = 1)
                Text(
                    formatLevel(strip.rfl, transitionAltitude = 0).ifEmpty { "—" },
                    style = small.copy(fontSize = 17.sp, fontWeight = FontWeight.SemiBold),
                )
            }
        }
        VLine()

        // Middle: callsign, procedure + route with ET beside it, then the CLR / STS / NOTE band.
        Column(Modifier.weight(1f).fillMaxHeight()) {
            Column(
                Modifier.weight(1f).heightIn(min = 22.dp).padding(start = 4.dp, end = 4.dp, top = 2.dp),
            ) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    // Incoming handoff: white frame around the callsign until accepted or refused.
                    Text(
                        strip.callsign,
                        modifier = Modifier
                            .weight(1f)
                            .background(kindColor)
                            .border(if (strip.handoffToMe) 2.dp else 0.dp, if (strip.handoffToMe) EC.selected else Color.Transparent)
                            .onGloballyPositioned { c -> root[0]?.let { r -> onCallsignArea(r.localBoundingBoxOf(c)) } }
                            // Short tap selects the strip, long tap opens assume / transfer.
                            .combinedClickable(
                                onClick = { onField(Field.SELECT) },
                                onLongClick = { onField(Field.CALLSIGN) },
                            )
                            .padding(horizontal = 6.dp),
                        style = TextStyle(
                            color = EC.ink, fontSize = 16.sp, fontWeight = FontWeight.Bold,
                            letterSpacing = 0.6.sp, fontFamily = EC.sans,
                        ),
                        textAlign = TextAlign.Center,
                        maxLines = 1,
                    )
                    Text(strip.eobt, style = small, modifier = Modifier.padding(start = 4.dp))
                    if (strip.tracking == "me") Text(" ●", style = small)
                }
            }
            Row(Modifier.fillMaxWidth().height(ROW + 1.dp)) {
                Column(Modifier.weight(1f).padding(horizontal = 4.dp)) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        val proc = strip.procedure
                        if (!strip.isOverflight) Text(
                            proc.ifEmpty { if (strip.isArrival) "STAR" else "SID" },
                            style = small.copy(
                                fontWeight = FontWeight.Bold,
                                color = if (proc.isEmpty()) EC.muted else EC.ink,
                            ),
                            modifier = Modifier.clickable { onField(Field.RWY_PROC) }.padding(end = 4.dp),
                        )
                        Text(
                            strip.route.ifEmpty { "NO ROUTE" }, style = small.copy(fontSize = 11.sp), maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                            modifier = Modifier.weight(1f).clickable { onField(Field.ROUTE) },
                        )
                    }
                    if (strip.releasedLeft > 0) Text(
                        "RELEASED · TO HISTORY IN %d:%02d".format(strip.releasedLeft / 60, strip.releasedLeft % 60),
                        style = small.copy(fontSize = 10.sp, fontWeight = FontWeight.Bold),
                        maxLines = 1,
                    ) else if (strip.handoffTo.isNotEmpty() || strip.handoffToMe) Text(
                        if (strip.handoffToMe) "TRANSFER FROM ${strip.trackingBy.ifEmpty { "?" }}" else "TRANSFER TO ${strip.handoffTo}",
                        style = small.copy(fontSize = 10.sp, fontWeight = FontWeight.Bold),
                        maxLines = 1,
                    )
                }
                // ET: same box as SSR, on the same row. Kept on the tablet only.
                VLine()
                Column(Modifier.width(RIGHT)) {
                    HLine()
                    BoxCell("ET", et.ifEmpty { "—" }, Modifier.fillMaxWidth().height(ROW)) { onField(Field.ET) }
                }
            }
            HLine()
            Row(Modifier.fillMaxWidth().height(ROW)) {
                BoxCell(
                    "CLR", if (strip.clearance) "✓" else "",
                    Modifier.width(40.dp).fillMaxHeight(),
                    background = if (strip.clearance) EC.cleared else Color.Transparent,
                ) { onField(Field.CLR) }
                VLine()
                BoxCell("STS", groundStateLabel(strip.groundState), Modifier.width(78.dp).fillMaxHeight()) { onField(Field.STS) }
                VLine()
                BoxCell(
                    "NOTE", strip.scratch,
                    Modifier.weight(1f).fillMaxHeight(),
                    alignStart = true,
                    sans = true,
                    // LAND is highlighted like an SSR mismatch; other notes stay plain.
                    background = if (strip.scratch.equals("LAND", ignoreCase = true)) EC.note else Color.Transparent,
                ) { onField(Field.NOTE) }
            }
        }
        VLine()

        // Right: CFL / SSR / RWY boxes
        Column(Modifier.width(RIGHT).fillMaxHeight()) {
            BoxCell("CFL", formatLevel(strip.cfl).ifEmpty { "—" }, Modifier.fillMaxWidth().weight(1f).heightIn(min = ROW)) {
                onField(Field.CFL)
            }
            HLine()
            // SSR assigned in EuroScope. Yellow when the pilot squawks something else.
            val mismatch = strip.assignedSquawk.isNotEmpty() && strip.squawk.isNotEmpty() &&
                strip.squawk != strip.assignedSquawk
            BoxCell(
                "SSR", strip.ssr.ifEmpty { "—" }, Modifier.fillMaxWidth().height(ROW),
                background = if (mismatch) EC.note else Color.Transparent,
            ) { onField(Field.SSR) }
            HLine()
            BoxCell("RWY", strip.rwy.ifEmpty { "—" }, Modifier.fillMaxWidth().height(ROW)) { onField(Field.RWY_PROC) }
        }
    }
}

@Composable
private fun BoxCell(
    title: String,
    value: String,
    modifier: Modifier,
    background: Color = Color.Transparent,
    alignStart: Boolean = false,
    sans: Boolean = false,
    onClick: () -> Unit,
) {
    Column(
        modifier
            .background(background)
            .clickable(onClick = onClick)
            .padding(horizontal = 3.dp, vertical = 1.dp),
        horizontalAlignment = if (alignStart) Alignment.Start else Alignment.CenterHorizontally,
    ) {
        Text(title, style = label, maxLines = 1)
        Text(
            value, maxLines = 1, overflow = TextOverflow.Ellipsis,
            style = small.copy(fontWeight = FontWeight.SemiBold, fontFamily = if (sans) EC.sans else EC.mono),
        )
    }
}

@Composable
private fun VLine() = Box(Modifier.width(1.dp).fillMaxHeight().background(EC.stripLine))

@Composable
private fun HLine() = Box(Modifier.fillMaxWidth().height(1.dp).background(EC.stripLine))
