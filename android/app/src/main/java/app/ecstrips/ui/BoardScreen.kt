package app.ecstrips.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectDragGesturesAfterLongPress
import androidx.compose.foundation.gestures.scrollBy
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.zIndex
import kotlinx.coroutines.delay
import app.ecstrips.data.Bay
import app.ecstrips.data.Strip

/** The strip board: Departures, Arrivals and Overflying bays side by side, like the EC bays. */
@Composable
fun BoardScreen(
    strips: Map<String, Strip>,
    order: Map<String, List<String>>,
    ets: Map<String, String>,
    selected: String?,
    design: Int = 1,
    indents: Set<String> = emptySet(),
    onEdit: (Strip, Field) -> Unit,
    onReorder: (bay: String, callsigns: List<String>) -> Unit,
) {
    val byBay = remember(strips, order, design) {
        // V2: all overflights go into OTHERS. V1 has no OTHERS bay: they stay in Overflying.
        strips.values.filter { it.history.isEmpty() }
            .groupBy {
                Bay.of(it.bay).let { b ->
                    when {
                        design == 2 && b == Bay.Overflying -> Bay.Other
                        design != 2 && b == Bay.Other -> Bay.Overflying
                        else -> b
                    }
                }
            }
            .mapValues { (bay, list) ->
            // Released strips sink to the bottom; in OTHERS the strips I assumed stay on top.
            // Otherwise the order dragged on a tablet first; new strips go to the bottom, by EOBT then callsign.
            val pos = order[bay.id].orEmpty().withIndex().associate { (i, cs) -> cs to i }
            list.sortedWith(compareBy({ it.releasedLeft > 0 }, { bay == Bay.Other && it.tracking != "me" },
                { pos[it.callsign] ?: Int.MAX_VALUE }, { it.eobt }, { it.callsign }))
        }
    }
    // V2: the OTHERS bay opens from a narrow bar at the right edge and hides again from its header.
    var otherOpen by rememberSaveable { mutableStateOf(false) }

    Row(Modifier.fillMaxSize(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        val bays = if (design == 2) listOf(Bay.Departures, Bay.Arrivals, Bay.Other)
                   else listOf(Bay.Departures, Bay.Arrivals, Bay.Overflying)
        bays.forEach { bay ->
            if (bay == Bay.Other && !otherOpen) {
                OtherBar(byBay[bay].orEmpty().size, Modifier.width(34.dp).fillMaxHeight()) { otherOpen = true }
                return@forEach
            }
            BayColumn(
                bay = bay,
                strips = byBay[bay].orEmpty(),
                ets = ets,
                selected = selected,
                design = design,
                indents = indents,
                modifier = Modifier.weight(1f),
                onHeaderTap = if (bay == Bay.Other) ({ otherOpen = false }) else null,
                onEdit = onEdit,
                onReorder = { onReorder(bay.id, it) },
            )
        }
    }
}

/** The OTHERS bay when hidden: a narrow bar with the name and the number of strips. Tap to open. */
@Composable
private fun OtherBar(count: Int, modifier: Modifier, onOpen: () -> Unit) {
    Column(
        modifier.background(EC.bayHead).border(1.dp, EC.bayBorder).clickable(onClick = onOpen)
            .padding(vertical = 8.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.spacedBy(2.dp),
    ) {
        "OTHERS".forEach { Text(it.toString(), style = TextStyle(EC.ink, 12.sp, FontWeight.Bold)) }
        Text(
            "$count", Modifier.padding(top = 8.dp).background(androidx.compose.ui.graphics.Color.White).padding(horizontal = 4.dp),
            style = TextStyle(EC.ink, 12.sp, fontFamily = EC.mono),
        )
    }
}

/**
 * Callsigns sorted by time, earliest first: the manual ET if set, otherwise ETD for
 * departures, ETA for arrivals and the sector entry time for overflights. Times are read
 * around the current UTC time (up to 12 h back or ahead), so 2350 comes before 0010.
 * Strips with no time and released strips go last.
 */
private fun sortByTime(strips: List<Strip>, ets: Map<String, String>): List<String> {
    val now = java.time.LocalTime.now(java.time.ZoneOffset.UTC).let { it.hour * 60 + it.minute }
    fun minutes(t: String): Int? {
        val d = t.filter(Char::isDigit)
        if (d.length != 4) return null
        val m = d.take(2).toInt() * 60 + d.drop(2).toInt()
        return ((m - now + 720 + 1440) % 1440) - 720
    }
    fun key(s: Strip): Int? = ets[s.callsign]?.takeIf { it.isNotBlank() }?.let(::minutes) ?: minutes(
        when (s.kind) { "arr" -> s.eta; "over" -> s.entryTime; else -> s.eobt }
    )
    return strips.sortedWith(
        compareBy<Strip> { it.releasedLeft > 0 }.thenBy { key(it) == null }.thenBy { key(it) ?: 0 }
    ).map { it.callsign }
}

/** One bay. Long-press a strip and drag it up or down to reorder. */
@Composable
private fun BayColumn(
    bay: Bay,
    strips: List<Strip>,
    ets: Map<String, String>,
    selected: String?,
    design: Int,
    indents: Set<String>,
    modifier: Modifier,
    /** When set, tapping the header does this (OTHERS: hide the bay) instead of sorting by time. */
    onHeaderTap: (() -> Unit)? = null,
    onEdit: (Strip, Field) -> Unit,
    onReorder: (List<String>) -> Unit,
) {
    val listState = rememberLazyListState()
    var dragKey by remember { mutableStateOf<String?>(null) }
    var dragOffset by remember { mutableFloatStateOf(0f) }
    var dragOrder by remember { mutableStateOf<List<String>>(emptyList()) }
    val currentStrips by rememberUpdatedState(strips)
    val reorder by rememberUpdatedState(onReorder)
    val edit by rememberUpdatedState(onEdit)
    // Callsign box of each strip, in strip coordinates: a long press there opens the
    // control popup instead of starting a drag.
    val callsignAreas = remember { mutableMapOf<String, androidx.compose.ui.geometry.Rect>() }
    // Same for the STAND box (V2): a long press there picks a stand by hand.
    val standAreas = remember { mutableMapOf<String, androidx.compose.ui.geometry.Rect>() }

    // While dragging, show the local order; otherwise what EuroScope/the plugin says.
    val shown: List<Strip> = if (dragKey == null) strips else {
        val byCs = strips.associateBy { it.callsign }
        dragOrder.mapNotNull { byCs[it] } + strips.filter { it.callsign !in dragOrder }
    }

    fun swapIfNeeded() {
        val key = dragKey ?: return
        val items = listState.layoutInfo.visibleItemsInfo
        val dragged = items.firstOrNull { it.key == key } ?: return
        val center = dragged.offset + dragged.size / 2 + dragOffset
        val target = items.firstOrNull {
            it.key != key && center.toInt() in it.offset until (it.offset + it.size)
        } ?: return
        val from = dragOrder.indexOf(key)
        val to = dragOrder.indexOf(target.key as String)
        if (from < 0 || to < 0) return
        // LazyColumn normally keeps the first visible strip (by key) in place. If that strip is the
        // one swapped with, the list would jump and push the held strip out of view, which ends the
        // drag. Pin the scroll position by index instead, so the list stays still.
        listState.requestScrollToItem(listState.firstVisibleItemIndex, listState.firstVisibleItemScrollOffset)
        dragOrder = dragOrder.toMutableList().apply { add(to, removeAt(from)) }
        // The dragged strip now sits where the target was; keep it under the finger.
        dragOffset -= (target.offset - dragged.offset)
    }

    // While a strip is held near the top or bottom edge, scroll the bay under it.
    LaunchedEffect(dragKey) {
        val key = dragKey ?: return@LaunchedEffect
        val edge = 72f
        while (dragKey == key) {
            val info = listState.layoutInfo
            val item = info.visibleItemsInfo.firstOrNull { it.key == key }
            if (item != null) {
                val top = item.offset + dragOffset
                val bottom = top + item.size
                val step = when {
                    top < info.viewportStartOffset + edge && listState.canScrollBackward -> -14f
                    bottom > info.viewportEndOffset - edge && listState.canScrollForward -> 14f
                    else -> 0f
                }
                if (step != 0f) {
                    val moved = listState.scrollBy(step)
                    dragOffset += moved // the list moved under the finger; keep the strip where it is
                    swapIfNeeded()
                }
            }
            delay(16)
        }
    }

    // How many strips are hidden above and below, for the small markers.
    val hiddenAbove by remember { derivedStateOf { listState.firstVisibleItemIndex + if (listState.firstVisibleItemScrollOffset > 0) 1 else 0 } }
    val hiddenBelow by remember {
        derivedStateOf {
            val info = listState.layoutInfo
            val lastFull = info.visibleItemsInfo.lastOrNull { it.offset + it.size <= info.viewportEndOffset }?.index ?: -1
            (info.totalItemsCount - 1 - lastFull).coerceAtLeast(0)
        }
    }

    Column(
        modifier.fillMaxHeight().background(EC.bay).border(1.dp, EC.bayBorder),
    ) {
        // Tapping the header sorts the bay by time, earliest first.
        Row(
            Modifier.fillMaxWidth().background(EC.bayHead)
                .clickable {
                    if (onHeaderTap != null) onHeaderTap()
                    else sortByTime(strips, ets).let { if (it != strips.map { s -> s.callsign }) reorder(it) }
                }
                .padding(horizontal = 6.dp, vertical = 3.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(
                bay.title.uppercase(), Modifier.weight(1f),
                style = TextStyle(EC.ink, 12.sp, FontWeight.Bold, letterSpacing = 1.sp),
            )
            Text(if (onHeaderTap != null) "TAP TO HIDE  " else "⇅ TIME  ", style = TextStyle(EC.muted, 10.sp, letterSpacing = 1.sp))
            Text("${strips.size}", style = TextStyle(EC.ink, 12.sp, fontFamily = EC.mono))
        }
        Box(Modifier.fillMaxSize()) {
        LazyColumn(
            Modifier.fillMaxSize().padding(3.dp)
                // The drag is handled by the list, not by the strip: a strip that scrolls out of view
                // while held would otherwise take the gesture with it and the drag would stop.
                .pointerInput(Unit) {
                    detectDragGesturesAfterLongPress(
                        onDragStart = start@{ at ->
                            val item = listState.layoutInfo.visibleItemsInfo.firstOrNull {
                                at.y.toInt() in it.offset until it.offset + it.size
                            } ?: return@start
                            val cs = item.key as? String ?: return@start
                            // A long press on the callsign opens the control popup instead.
                            val local = at.copy(y = at.y - item.offset)
                            if (callsignAreas[cs]?.contains(local) == true || standAreas[cs]?.contains(local) == true) return@start
                            val strip = currentStrips.firstOrNull { it.callsign == cs } ?: return@start
                            dragOrder = currentStrips.map { it.callsign }
                            dragOffset = 0f
                            dragKey = cs
                            edit(strip, Field.SELECT) // moving a strip selects it too
                        },
                        onDrag = drag@{ change, amount ->
                            if (dragKey == null) return@drag
                            change.consume()
                            dragOffset += amount.y
                            swapIfNeeded()
                        },
                        onDragEnd = {
                            if (dragKey != null && dragOrder != currentStrips.map { it.callsign }) reorder(dragOrder)
                            dragKey = null
                            dragOffset = 0f
                        },
                        onDragCancel = {
                            // Keep the place the strip was moved to, even if the gesture was interrupted.
                            if (dragKey != null && dragOrder != currentStrips.map { it.callsign }) reorder(dragOrder)
                            dragKey = null
                            dragOffset = 0f
                        },
                    )
                },
            state = listState,
            // While a strip is held, the finger moves the strip, not the list (edge auto-scroll still works).
            userScrollEnabled = dragKey == null,
            verticalArrangement = Arrangement.spacedBy(2.dp),
        ) {
            items(shown, key = { it.callsign }) { s ->
                val dragging = s.callsign == dragKey
                val stripModifier = Modifier
                    .then(if (dragging) Modifier else Modifier.animateItem())
                    .zIndex(if (dragging) 1f else 0f)
                    .graphicsLayer {
                        translationY = if (dragging) dragOffset else 0f
                        shadowElevation = if (dragging) 12f else 0f
                    }
                if (design == 2) StripViewV2(
                    s,
                    et = ets[s.callsign].orEmpty(),
                    selected = s.callsign == selected,
                    indented = s.callsign in indents,
                    onCallsignArea = { callsignAreas[s.callsign] = it },
                    onStandArea = { standAreas[s.callsign] = it },
                    modifier = stripModifier,
                    onField = { f -> onEdit(s, f) },
                ) else StripView(
                    s,
                    et = ets[s.callsign].orEmpty(),
                    selected = s.callsign == selected,
                    onCallsignArea = { callsignAreas[s.callsign] = it },
                    modifier = stripModifier,
                    onField = { f -> onEdit(s, f) },
                )
            }
        }
        if (hiddenAbove > 0) MoreMarker("▲ $hiddenAbove MORE", Modifier.align(Alignment.TopCenter))
        if (hiddenBelow > 0) MoreMarker("▼ $hiddenBelow MORE", Modifier.align(Alignment.BottomCenter))
        }
    }
}

@Composable
private fun MoreMarker(text: String, modifier: Modifier) {
    Text(
        text,
        modifier = modifier.padding(4.dp).background(EC.ink).padding(horizontal = 8.dp, vertical = 2.dp),
        style = TextStyle(EC.ui, 11.sp, FontWeight.Bold, letterSpacing = 1.sp),
    )
}
