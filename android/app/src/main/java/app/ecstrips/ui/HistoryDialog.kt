package app.ecstrips.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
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
import app.ecstrips.data.Strip

/** History: strips released from Departures and Arrivals, newest first. Opened by tapping the UTC clock. */
@Composable
fun HistoryDialog(
    strips: List<Strip>,
    ets: Map<String, String>,
    onRestore: (String) -> Unit,
    onDismiss: () -> Unit,
) {
    val section = TextStyle(EC.ink, 11.sp, FontWeight.Bold, letterSpacing = 1.sp, fontFamily = EC.mono)
    Dialog(onDismissRequest = onDismiss, properties = DialogProperties(usePlatformDefaultWidth = false)) {
        Column(
            Modifier.widthIn(max = 820.dp).fillMaxWidth(0.9f).background(EC.bayHead).border(2.dp, EC.ink)
                .padding(10.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Text("HISTORY · RELEASED STRIPS", style = TextStyle(EC.ink, 13.sp, FontWeight.Bold, letterSpacing = 1.sp))
            if (strips.isEmpty()) Text(
                "No released strips yet. Release a departure or arrival and it shows here.",
                style = TextStyle(EC.muted, 13.sp),
                modifier = Modifier.padding(vertical = 12.dp),
            ) else LazyColumn(Modifier.heightIn(max = 560.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                items(strips, key = { it.callsign }) { s ->
                    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        StripView(s, Modifier.weight(1f), et = ets[s.callsign].orEmpty())
                        Column(Modifier.width(130.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                            Text("RELEASED ${s.history}", style = section, textAlign = TextAlign.Center, modifier = Modifier.fillMaxWidth())
                            Text(
                                if (s.isArrival) "ARRIVALS" else "DEPARTURES",
                                style = section, textAlign = TextAlign.Center, modifier = Modifier.fillMaxWidth(),
                            )
                            Btn("BACK TO BAY", Modifier.fillMaxWidth()) { onRestore(s.callsign) }
                        }
                    }
                }
            }
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.End) {
                Btn("CLOSE", Modifier.width(120.dp)) { onDismiss() }
            }
        }
    }
}
