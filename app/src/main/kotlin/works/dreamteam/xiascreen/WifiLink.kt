package works.dreamteam.xiascreen

import android.content.Context
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.net.wifi.ScanResult
import android.net.wifi.WifiInfo
import android.net.wifi.WifiManager
import android.os.Build
import kotlinx.coroutines.channels.awaitClose
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.callbackFlow
import kotlinx.coroutines.flow.distinctUntilChanged

enum class WifiBand { GHZ_24, GHZ_5, GHZ_6, UNKNOWN }
enum class LinkGrade { POOR, FAIR, GOOD, STRONG, UNKNOWN }

data class WifiLink(
    val frequency: Int = 0,
    val generation: Int? = null,
    val rssi: Int? = null,
    val txMbps: Int? = null,
) {
    val band: WifiBand get() = when (frequency) {
        in 2400..2500 -> WifiBand.GHZ_24
        in 4900..5895 -> WifiBand.GHZ_5
        in 5925..7125 -> WifiBand.GHZ_6
        else -> WifiBand.UNKNOWN
    }
    val grade: LinkGrade get() = when {
        (rssi != null && rssi < -75) || (txMbps != null && txMbps < 15) -> LinkGrade.POOR
        rssi == null || txMbps == null || band == WifiBand.UNKNOWN -> LinkGrade.UNKNOWN
        rssi >= -65 && txMbps >= 100 -> LinkGrade.STRONG
        rssi >= -70 && txMbps >= 48 -> LinkGrade.GOOD
        else -> LinkGrade.FAIR
    }
    val highBandwidth get() = grade == LinkGrade.STRONG && (band == WifiBand.GHZ_5 || band == WifiBand.GHZ_6)
    val maxEdge get() = when {
        highBandwidth -> 1440
        grade == LinkGrade.STRONG || grade == LinkGrade.GOOD -> 1080
        grade == LinkGrade.FAIR -> 720
        else -> 480
    }
    fun maxFps(shortEdge: Int): Int = when {
        shortEdge > maxEdge -> 0
        grade == LinkGrade.POOR || grade == LinkGrade.UNKNOWN || grade == LinkGrade.FAIR -> 30
        highBandwidth && shortEdge <= 1080 -> 120
        else -> 60
    }
}

internal fun interface WifiLinkReader {
    fun read(): WifiLink
}

// Never use Wi-Fi association as proof that the stream is wireless.
// Queries WifiInfo without location permissions or network identifiers (SSID/BSSID).
internal class WifiMonitor(context: Context) : WifiLinkReader {
    private val connectivity = context.getSystemService(ConnectivityManager::class.java)
    private val wifi = context.applicationContext.getSystemService(WifiManager::class.java)

    fun active(): Network? {
        val cm = connectivity ?: return null
        val activeNet = cm.activeNetwork
        if (activeNet != null &&
            cm.getNetworkCapabilities(activeNet)?.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) == true
        ) {
            return activeNet
        }
        return null
    }

    override fun read(): WifiLink = read(active())

    @Suppress("DEPRECATION")
    fun read(network: Network?): WifiLink {
        if (network == null) return WifiLink()
        val caps = connectivity?.getNetworkCapabilities(network) ?: return WifiLink()
        if (!caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)) return WifiLink()
        val info = if (Build.VERSION.SDK_INT >= 31) caps.transportInfo as? WifiInfo else wifi?.connectionInfo
        info ?: return WifiLink()
        return fromWifiInfo(info)
    }

    fun observe(): Flow<WifiLink> = callbackFlow {
        trySend(read())
        val cm = connectivity
        if (cm == null) {
            close()
            return@callbackFlow
        }
        val callback = object : ConnectivityManager.NetworkCallback() {
            override fun onAvailable(network: Network) {
                trySend(read(network))
            }

            override fun onCapabilitiesChanged(network: Network, networkCapabilities: NetworkCapabilities) {
                if (networkCapabilities.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)) {
                    val info = if (Build.VERSION.SDK_INT >= 31) {
                        networkCapabilities.transportInfo as? WifiInfo
                    } else {
                        @Suppress("DEPRECATION")
                        wifi?.connectionInfo
                    }
                    trySend(if (info != null) fromWifiInfo(info) else WifiLink())
                }
            }

            override fun onLost(network: Network) {
                trySend(read())
            }
        }
        val request = NetworkRequest.Builder()
            .addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
            .build()
        val registered = runCatching {
            cm.registerNetworkCallback(request, callback)
            true
        }.getOrDefault(false)
        awaitClose {
            if (registered) {
                runCatching { cm.unregisterNetworkCallback(callback) }
            }
        }
    }.distinctUntilChanged()

    private fun fromWifiInfo(info: WifiInfo): WifiLink {
        val generation = if (Build.VERSION.SDK_INT >= 30) {
            val std = info.wifiStandard
            when {
                Build.VERSION.SDK_INT >= 33 && std == ScanResult.WIFI_STANDARD_11BE -> 7
                std == ScanResult.WIFI_STANDARD_11AX -> 6
                std == ScanResult.WIFI_STANDARD_11AC -> 5
                std == ScanResult.WIFI_STANDARD_11N -> 4
                else -> null
            }
        } else {
            null
        }
        return WifiLink(
            frequency = info.frequency.takeIf { it > 0 } ?: 0,
            generation = generation,
            rssi = info.rssi.takeIf { it in -126..-1 },
            txMbps = info.txLinkSpeedMbps.takeIf { it > 0 } ?: info.linkSpeed.takeIf { it > 0 },
        )
    }
}
