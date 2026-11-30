package app.ecstrips.data

import android.content.Context
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.update

/**
 * Estimated times (ET) typed on the tablet. They are a note for the controller only:
 * kept on this tablet, never sent to EuroScope. Entries older than 12 hours are dropped.
 */
class EtStore(context: Context) {
    private val prefs = context.applicationContext.getSharedPreferences("et", Context.MODE_PRIVATE)
    private val maxAgeMs = 12 * 3600_000L

    private val _times = MutableStateFlow(load())
    /** Callsign -> "HHMM" (UTC). */
    val times: StateFlow<Map<String, String>> = _times

    fun set(callsign: String, hhmm: String) {
        val edit = prefs.edit()
        if (hhmm.isEmpty()) edit.remove(callsign) else edit.putString(callsign, "$hhmm|${System.currentTimeMillis()}")
        edit.apply()
        _times.update { if (hhmm.isEmpty()) it - callsign else it + (callsign to hhmm) }
    }

    /** Forget every ET (EuroScope disconnected from the network). */
    fun clear() {
        prefs.edit().clear().apply()
        _times.value = emptyMap()
    }

    private fun load(): Map<String, String> {
        val now = System.currentTimeMillis()
        val out = mutableMapOf<String, String>()
        val stale = mutableListOf<String>()
        prefs.all.forEach { (cs, v) ->
            val parts = (v as? String)?.split('|') ?: return@forEach
            val at = parts.getOrNull(1)?.toLongOrNull() ?: 0L
            if (now - at > maxAgeMs) stale += cs else out[cs] = parts[0]
        }
        if (stale.isNotEmpty()) prefs.edit().apply { stale.forEach { remove(it) } }.apply()
        return out
    }
}
