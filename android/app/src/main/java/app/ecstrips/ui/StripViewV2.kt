package app.ecstrips.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.wrapContentHeight
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.layout.LayoutCoordinates
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import app.ecstrips.data.Strip
import app.ecstrips.data.formatLevel
import app.ecstrips.data.groundStateLabel

/** V2 colours: the whole strip shows the flight's state. */
private object V2 {
    val concerned = Color(0xFFF2B3C9)   // concerned, not assumed: pink
    val assumed = Color(0xFFF4F5F7)     // assumed: white
    val selected = Color(0xFF5DC26A)    // selected (assumed or not): green
    val released = Color(0xFF5FB6E8)    // released, on its way to History: blue
    val line = Color(0xFF555555)
    val yellow = Color(0xFFF4D64A)
    val unset = Color(0xFF555555)
}

private val txt = TextStyle(color = EC.ink, fontSize = 12.sp, lineHeight = 13.sp, fontFamily = EC.mono)
private val bold = txt.copy(fontWeight = FontWeight.Bold)
/** RWY, and CFL in the same look. */
private val big = TextStyle(EC.ink, 18.sp, FontWeight.Bold, fontFamily = EC.mono, lineHeight = 18.sp)

// Like the real strip, the time box, the middle and the SID / RWY box share three text rows.
// The first row hangs from the top border (EOBT, callsign, SID, NOTE); the other two sit on their baseline.
private val R1 = 21.dp
private val R2 = 14.dp
private val R3 = 20.dp
private val STRIP_H = 58.dp

/** Feet as the strip shows a level: 5000 -> "050", 0 -> "". */
fun level3(feet: Int): String = if (feet <= 0) "" else (feet / 100).toString().padStart(3, '0')

/**
 * Strip design V2, one row per flight:
 *  | ▲/▼/◆ | EOBT/ETA/EST, time, ET + CFL | CALLSIGN I/V; handoff SSR RFL; TYPE WAKE ADEP ADES | SID, STAND, RWY | NOTE, STS |
 * Arrivals: no CFL; COPN and its time over the SID box; STAND and NOTE in the right column.
 * Overflights (OTHERS): no SID / RWY segment.
 * Tap the triangle: departures CLR on/off (indented = cleared); arrivals bay just indent on/off (tablet only).
 */
@OptIn(ExperimentalFoundationApi::class)
@Composable
fun StripViewV2(
    strip: Strip,
    modifier: Modifier = Modifier,
    et: String = "",
    selected: Boolean = false,
    /** Arrivals bay: indent set on the tablet only. Departures: the indent is CLR. */
    indented: Boolean = false,
    onCallsignArea: (Rect) -> Unit = {},
    /** The STAND box: a long press there picks a stand by hand instead of moving the strip. */
    onStandArea: (Rect) -> Unit = {},
    onField: (Field) -> Unit = {},
) {
    val root = remember { arrayOfNulls<LayoutCoordinates>(1) }
    val mine = strip.tracking == "me"
    val isDep = !strip.isArrival && !strip.isOverflight
    val bg = when {
        strip.releasedLeft > 0 -> V2.released
        selected -> V2.selected
        mine -> V2.assumed
        else -> V2.concerned
    }
    val indent = if (if (isDep) strip.clearance else indented) 18.dp else 0.dp
    val measurer = rememberTextMeasurer()
    val density = LocalDensity.current
    BoxWithConstraints(modifier.fillMaxWidth()) {
    val wGrip = 28.dp
    val wTime = if (strip.isArrival) 54.dp else 78.dp
    val wProc = if (strip.isOverflight) 0.dp else 76.dp
    val wNote = 64.dp
    val csStyle = TextStyle(EC.ink, 19.sp, FontWeight.ExtraBold, fontFamily = EC.mono, letterSpacing = 0.4.sp, lineHeight = 19.sp)
    val ssrText = strip.ssr.ifEmpty { "----" }
    val rflText = formatLevel(strip.rfl, transitionAltitude = 0).ifEmpty { "—" }
    // The middle has four equal columns. Its text keeps its normal size while it fits; only when the
    // bay is too narrow (for example with all three bays open) does it get just as much smaller as needed.
    val k = with(density) {
        fun w(text: String, style: TextStyle) = measurer.measure(text, style, softWrap = false, maxLines = 1).size.width.toFloat()
        val cell = listOf(ssrText, rflText, strip.type, strip.wake, strip.adep, strip.ades, "V").maxOf { w(it, txt) } + 4.dp.toPx()
        val need = maxOf(4 * cell, (w(strip.callsign, csStyle) + 4.dp.toPx()) * 4 / 3)
        val lines = if (strip.isOverflight) 3 else 4
        val have = (maxWidth - indent - wGrip - wTime - wProc - wNote - lines.dp - 12.dp).toPx()
        if (have >= need || need <= 0f) 1f else (have / need).coerceIn(0.5f, 1f)
    }
    val tm = txt.copy(fontSize = txt.fontSize * k, lineHeight = txt.lineHeight * k) // middle text
    Row(
        Modifier
            .fillMaxWidth()
            .onGloballyPositioned { root[0] = it } // before the indent, so callsign areas are in list coordinates
            .padding(start = indent) // departures: indented = CLR
            .height(STRIP_H)
            .background(bg)
            .border(
                if (selected) 3.dp else 1.dp,
                if (selected) EC.selectedFrame else Color(0xFF222222),
            ),
    ) {
        // Direction marker: up = departure, down = arrival, diamond = overflight. Tap toggles CLR.
        // 28 dp wide; the triangle fills the whole area, its base on the area's corners.
        Box(Modifier.width(wGrip).fillMaxHeight().clickable { onField(if (isDep) Field.CLR else Field.INDENT) }) {
            Canvas(Modifier.fillMaxSize()) {
                val w = size.width
                val h = size.height
                val p = Path()
                when {
                    strip.isOverflight -> { p.moveTo(w / 2, 0f); p.lineTo(w * 0.8125f, h / 2); p.lineTo(w / 2, h); p.lineTo(w * 0.1875f, h / 2) } // narrow diamond
                    strip.isArrival -> { p.moveTo(0f, 0f); p.lineTo(w, 0f); p.lineTo(w / 2, h) }
                    else -> { p.moveTo(w / 2, 0f); p.lineTo(w, h); p.lineTo(0f, h) }
                }
                p.close()
                drawPath(p, Color(0xFF111111))
            }
        }
        Line()

        // Time box: EOBT (departure, from the flight plan) / ETA (live) / EST (entry into my sectors, live),
        // the time below, ET at the bottom. Departures and overflights: CFL bottom right, in the RWY look.
        val (lbl, time) = when {
            strip.isArrival -> "ETA" to strip.eta
            strip.isOverflight -> "EST" to strip.entryTime
            else -> "EOBT" to strip.eobt
        }
        Row(Modifier.width(wTime).fillMaxHeight()) {
            Rows3(Modifier.weight(1f).clickable { onField(Field.ET) }.padding(horizontal = 3.dp),
                r1 = { T(lbl, txt) },
                r2 = { T(time.ifEmpty { "—" }, txt) },
                r3 = {
                    // ET: nothing shown when empty, but its row keeps its height so the times above stay put.
                    if (et.isNotEmpty()) T(et, bold, Modifier.background(V2.yellow).padding(horizontal = 2.dp))
                },
            )
            if (!strip.isArrival) {
                val cfl = level3(strip.cfl)
                Rows3(Modifier.clickable { onField(Field.CFL) }.padding(start = 2.dp, end = 3.dp), align = Alignment.End,
                    r3 = {
                        if (cfl.isEmpty()) T("CFL", txt.copy(color = V2.unset)) else T(cfl, big)
                    },
                )
            }
        }
        Line()

        // Middle, four equal columns:
        //   CALLSIGN (cols 1-3)        I/V
        //   handoff / TO HISTORY       SSR   RFL
        //   TYPE   WAKE   ADEP   ADES
        Rows3(Modifier.weight(1f).padding(horizontal = 6.dp), align = Alignment.CenterHorizontally,
            r1 = {
                Row(Modifier.fillMaxWidth()) {
                    Box(Modifier.weight(3f), contentAlignment = Alignment.TopCenter) {
                        Text(
                            strip.callsign,
                            style = csStyle.copy(fontSize = csStyle.fontSize * k, lineHeight = csStyle.lineHeight * k),
                            maxLines = 1, softWrap = false, overflow = TextOverflow.Clip,
                            modifier = Modifier
                                .wrapContentHeight(Alignment.Top, unbounded = true)
                                .border(if (strip.handoffToMe) 2.dp else 0.dp, if (strip.handoffToMe) Color.White else Color.Transparent)
                                .onGloballyPositioned { c -> root[0]?.let { r -> onCallsignArea(r.localBoundingBoxOf(c)) } }
                                .combinedClickable(onClick = { onField(Field.SELECT) }, onLongClick = { onField(Field.CALLSIGN) })
                                .padding(horizontal = 2.dp),
                        )
                    }
                    Cell { T(if (strip.flightRules.uppercase().startsWith("V")) "V" else "I", tm, Modifier.clickable { onField(Field.INFO) }) }
                }
            },
            r2 = {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.Bottom) {
                    // Handoff in progress: who is handing it to me (←), or to whom I am handing it (→).
                    val handoff = when {
                        strip.releasedLeft > 0 -> "TO HISTORY %d:%02d".format(strip.releasedLeft / 60, strip.releasedLeft % 60)
                        strip.handoffToMe -> "← ${strip.trackingBy}"
                        strip.handoffTo.isNotEmpty() -> "→ ${strip.handoffTo}"
                        else -> ""
                    }
                    Box(Modifier.weight(2f), contentAlignment = Alignment.BottomStart) {
                        if (handoff.isNotEmpty()) T(handoff, bold.copy(fontSize = 10.sp * k, lineHeight = 11.sp * k))
                    }
                    val mismatch = strip.assignedSquawk.isNotEmpty() && strip.squawk.isNotEmpty() && strip.squawk != strip.assignedSquawk
                    Cell { T(ssrText, tm, Modifier.background(if (mismatch) V2.yellow else Color.Transparent).clickable { onField(Field.SSR) }) }
                    Cell { T(rflText, tm) }
                }
            },
            r3 = {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.Bottom) {
                    Cell { T(strip.type, tm, Modifier.clickable { onField(Field.ROUTE) }) }
                    Cell { T(strip.wake, tm, Modifier.clickable { onField(Field.ROUTE) }) }
                    Cell { T(strip.adep, tm, Modifier.clickable { onField(Field.INFO) }) }
                    Cell { T(strip.ades, tm, Modifier.clickable { onField(Field.INFO) }) }
                }
            },
        )
        Line()

        val standMod = Modifier
            .onGloballyPositioned { c -> root[0]?.let { r -> onStandArea(r.localBoundingBoxOf(c)) } }
            .combinedClickable(onClick = { onField(Field.STAND) }, onLongClick = { onField(Field.STAND_MANUAL) })
        @Composable fun Stand() = T(
            strip.stand.ifEmpty { "STAND" },
            txt.copy(color = if (strip.stand.isEmpty()) V2.unset else EC.ink),
            standMod.padding(horizontal = 6.dp),
        )

        // Departures: SID, STAND, RWY. Arrivals: COPN, EuroScope's time over it, RWY. Overflights: none.
        if (!strip.isOverflight) {
            Rows3(Modifier.width(wProc), align = Alignment.CenterHorizontally,
                r1 = {
                    if (strip.isArrival) T(strip.copn.ifEmpty { "—" }, bold)
                    else T(
                        strip.sid.ifEmpty { "SID" }, bold.copy(color = if (strip.sid.isEmpty()) V2.unset else EC.ink),
                        Modifier.fillMaxWidth().clickable { onField(Field.RWY_PROC) }, TextAlign.Center,
                    )
                },
                r2 = { if (strip.isArrival) T(strip.copnTime, bold) else Stand() },
                r3 = {
                    T(strip.rwy.ifEmpty { "—" }, big, Modifier.fillMaxWidth().clickable { onField(Field.RWY_PROC) }, TextAlign.Center)
                },
            )
            Line()
        }

        // Right column. Departures: NOTE on top (yellow for LAND), STS at the bottom (yellow when set).
        // Arrivals: STAND in the middle, NOTE at the bottom. Overflights: NOTE takes the whole column.
        val land = strip.scratch.equals("LAND", ignoreCase = true)
        val noteBg = if (land) V2.yellow else Color.Transparent
        when {
            strip.isArrival -> Rows3(Modifier.width(wNote), align = Alignment.CenterHorizontally,
                r2 = { Stand() },
                r3 = {
                    T(strip.scratch, txt, Modifier.fillMaxWidth().background(noteBg).clickable { onField(Field.NOTE) }.padding(horizontal = 2.dp), TextAlign.Center)
                },
            )
            isDep -> Column(Modifier.width(wNote).fillMaxHeight()) {
                Box(
                    Modifier.fillMaxWidth().weight(1f).background(noteBg).clickable { onField(Field.NOTE) }.padding(start = 2.dp, end = 2.dp, top = 2.dp),
                    contentAlignment = Alignment.TopCenter,
                ) { T(strip.scratch, txt, textAlign = TextAlign.Center) }
                val sts = groundStateLabel(strip.groundState)
                Box(
                    Modifier.fillMaxWidth().weight(1f).background(if (strip.groundState.isNotEmpty()) V2.yellow else Color.Transparent)
                        .clickable { onField(Field.STS) }.padding(bottom = 2.dp),
                    contentAlignment = Alignment.BottomCenter,
                ) {
                    val shown = if (strip.groundState.isEmpty() || sts.equals("NONE", ignoreCase = true)) "STS" else sts
                    Text(shown, style = txt, textAlign = TextAlign.Center, maxLines = 2)
                }
            }
            else -> Box(
                Modifier.width(wNote).fillMaxHeight().background(noteBg).clickable { onField(Field.NOTE) }.padding(horizontal = 2.dp),
                contentAlignment = Alignment.Center,
            ) {
                Text(strip.scratch, style = txt, textAlign = TextAlign.Center, maxLines = 3, overflow = TextOverflow.Ellipsis)
            }
        }
    }
    }
}

/** One line of strip text that never wraps; too long ends in "…". */
@Composable
private fun T(text: String, style: TextStyle, modifier: Modifier = Modifier, textAlign: TextAlign? = null) = Text(
    text, style = style, modifier = modifier, textAlign = textAlign,
    maxLines = 1, softWrap = false, overflow = TextOverflow.Ellipsis,
)

/** The three shared rows: row 1 hangs from the top, rows 2 and 3 sit at their bottom. */
@Composable
private fun Rows3(
    modifier: Modifier,
    align: Alignment.Horizontal = Alignment.Start,
    r1: @Composable BoxScope.() -> Unit = {},
    r2: @Composable BoxScope.() -> Unit = {},
    r3: @Composable BoxScope.() -> Unit = {},
) {
    Column(modifier.fillMaxHeight().padding(top = 1.dp), horizontalAlignment = align) {
        Row3(R1, Alignment.TopStart, align, r1)
        Row3(R2, Alignment.BottomStart, align, r2)
        Row3(R3, Alignment.BottomStart, align, r3)
    }
}

@Composable
private fun ColumnScope.Row3(h: Dp, v: Alignment, align: Alignment.Horizontal, content: @Composable BoxScope.() -> Unit) {
    val a = when (align) {
        Alignment.CenterHorizontally -> if (v == Alignment.TopStart) Alignment.TopCenter else Alignment.BottomCenter
        Alignment.End -> if (v == Alignment.TopStart) Alignment.TopEnd else Alignment.BottomEnd
        else -> v
    }
    Box(Modifier.height(h).align(align), contentAlignment = a, content = content)
}

/** One of the middle's four equal columns, content centred. */
@Composable
private fun RowScope.Cell(content: @Composable BoxScope.() -> Unit) =
    Box(Modifier.weight(1f), contentAlignment = Alignment.BottomCenter, content = content)

@Composable
private fun Line() = Box(Modifier.width(1.dp).fillMaxHeight().background(V2.line))
