package app.ecstrips.data

import android.content.Context
import android.net.wifi.WifiManager
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.channels.awaitClose
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.callbackFlow
import kotlinx.coroutines.flow.flowOn
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.int
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetSocketAddress
import java.net.SocketTimeoutException

/** Listens for the plugin's UDP announcements on the local network. */
object Discovery {
    const val PORT = 47801

    fun listen(context: Context): Flow<FoundServer> = callbackFlow {
        val wifi = context.applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
        // Some devices drop broadcast packets unless a multicast lock is held.
        val lock = wifi.createMulticastLock("ec-strips").apply { setReferenceCounted(false); acquire() }
        val socket = DatagramSocket(null).apply {
            reuseAddress = true
            broadcast = true
            soTimeout = 1000
            bind(InetSocketAddress(PORT))
        }
        val job = launch(Dispatchers.IO) {
            val buf = ByteArray(2048)
            while (isActive) {
                val packet = DatagramPacket(buf, buf.size)
                try {
                    socket.receive(packet)
                } catch (_: SocketTimeoutException) {
                    continue
                } catch (_: Exception) {
                    break
                }
                runCatching {
                    val obj = Json.parseToJsonElement(String(packet.data, 0, packet.length)).jsonObject
                    if (obj["type"]?.jsonPrimitive?.content == "announce") {
                        trySend(
                            FoundServer(
                                name = obj["name"]?.jsonPrimitive?.content ?: "EuroScope",
                                host = packet.address.hostAddress ?: return@runCatching,
                                port = obj["port"]?.jsonPrimitive?.int ?: 47800,
                            )
                        )
                    }
                }
            }
        }
        awaitClose {
            job.cancel()
            socket.close()
            lock.release()
        }
    }.flowOn(Dispatchers.IO)
}
