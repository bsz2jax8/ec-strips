package app.ecstrips.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import app.ecstrips.data.ConnState
import app.ecstrips.data.FoundServer

private val h = TextStyle(EC.ui, 22.sp, FontWeight.Bold, letterSpacing = 1.sp)
private val body = TextStyle(EC.ui, 15.sp)
private val hint = TextStyle(EC.uiMuted, 13.sp)

@Composable
fun ConnectScreen(
    state: ConnState,
    found: List<FoundServer>,
    lastHost: String?,
    lastCode: String,
    design: Int,
    onDesign: (Int) -> Unit,
    onConnect: (host: String, port: Int, code: String) -> Unit,
) {
    var host by remember { mutableStateOf(lastHost ?: "") }
    var code by remember { mutableStateOf(lastCode) }

    Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
        Column(Modifier.width(460.dp), verticalArrangement = Arrangement.spacedBy(14.dp)) {
            Text("EC STRIPS", style = h)
            Text("Connect to EuroScope on your PC. Load the plugin there first.", style = hint)

            when (state) {
                is ConnState.NeedsPairing -> Text(state.message, style = body.copy(color = EC.error))
                is ConnState.Connecting -> Text("Connecting to ${state.host}… (try ${state.attempt})", style = body)
                else -> {}
            }

            Text("PCS FOUND ON THIS NETWORK", style = hint.copy(letterSpacing = 1.sp))
            if (found.isEmpty()) Text("Looking… If nothing shows up, type the PC's IP address below.", style = hint)
            found.forEach { s ->
                Row(
                    Modifier
                        .fillMaxWidth()
                        .background(if (s.host == host) EC.bayHead else EC.strip)
                        .clickable { host = s.host }
                        .padding(10.dp),
                ) {
                    Text(s.name, style = body.copy(color = EC.ink, fontWeight = FontWeight.Bold), modifier = Modifier.weight(1f))
                    Text(s.host, style = body.copy(color = EC.ink, fontFamily = EC.mono))
                }
            }

            Field("PC address", host, KeyboardType.Uri) { host = it.trim() }
            Field("Pair code (type .strips code in EuroScope; the last code is kept here)", code, KeyboardType.Number) {
                code = it.filter(Char::isDigit).take(4)
            }

            // Strip design: V1 (current) or V2.
            Text("STRIP DESIGN", style = hint.copy(letterSpacing = 1.sp))
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                listOf(1, 2).forEach { v ->
                    Box(
                        Modifier.weight(1f).background(if (design == v) EC.bayHead else EC.strip)
                            .border(if (design == v) 2.dp else 1.dp, if (design == v) EC.ink else EC.stripLine)
                            .clickable { onDesign(v) }.padding(10.dp),
                        contentAlignment = Alignment.Center,
                    ) { Text("V$v", style = body.copy(color = EC.ink, fontWeight = FontWeight.Bold)) }
                }
            }

            Box(
                Modifier
                    .fillMaxWidth()
                    .background(if (host.isNotBlank()) EC.dep else EC.stripLine)
                    .clickable(enabled = host.isNotBlank()) {
                        val port = found.firstOrNull { it.host == host }?.port ?: 47800
                        onConnect(host, port, code)
                    }
                    .padding(14.dp),
                contentAlignment = Alignment.Center,
            ) { Text("CONNECT", style = body.copy(color = EC.ink, fontWeight = FontWeight.Bold)) }
        }
    }
}

@Composable
private fun Field(label: String, value: String, type: KeyboardType, onChange: (String) -> Unit) {
    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Text(label, style = hint)
        BasicTextField(
            value, onChange, singleLine = true,
            textStyle = body.copy(color = EC.ink, fontFamily = EC.mono, fontSize = 18.sp),
            keyboardOptions = KeyboardOptions(keyboardType = type),
            modifier = Modifier.fillMaxWidth().background(EC.selected).border(1.dp, EC.ink).padding(10.dp),
        )
    }
}
