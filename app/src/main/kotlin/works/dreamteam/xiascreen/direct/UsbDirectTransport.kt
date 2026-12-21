package works.dreamteam.xiascreen.direct

import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.hardware.usb.UsbAccessory
import android.hardware.usb.UsbManager
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.os.Build
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.IOException
import java.net.Inet4Address

internal object UsbAccessoryTransport {
    const val MANUFACTURER = "DreamTeam"
    const val MODEL = "XiaScreen"
    const val VERSION = "1.0"
    const val ACTION_USB_ACCESSORY_PERMISSION = "works.dreamteam.xiascreen.USB_ACCESSORY_PERMISSION"

    // Android 10+ throws SecurityException if UsbAccessory.getSerial() is accessed before permission.
    // Match ONLY by manufacturer/model here; verify serial and pinned TLS cert strictly AFTER grant.
    fun findMatchingAccessory(usbManager: UsbManager): UsbAccessory? {
        val list = usbManager.accessoryList ?: return null
        return list.firstOrNull { acc ->
            acc.manufacturer == MANUFACTURER && acc.model == MODEL
        }
    }

    fun requestPermission(context: Context, usbManager: UsbManager, accessory: UsbAccessory) {
        val flags = if (Build.VERSION.SDK_INT >= 31) {
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_MUTABLE
        } else {
            PendingIntent.FLAG_UPDATE_CURRENT
        }
        val intent = Intent(ACTION_USB_ACCESSORY_PERMISSION).setPackage(context.packageName)
        val pending = PendingIntent.getBroadcast(context, 0, intent, flags)
        usbManager.requestPermission(accessory, pending)
    }

    fun verifySerialAfterPermission(
        usbManager: UsbManager,
        accessory: UsbAccessory,
        expectedPcId: String?,
    ): Boolean {
        if (!usbManager.hasPermission(accessory)) return false
        if (expectedPcId.isNullOrBlank()) return true
        val serial = try {
            accessory.serial
        } catch (_: SecurityException) {
            return false
        }
        return serial.isNullOrBlank() || serial == expectedPcId
    }

    // Opens the granted USB AOA accessory and wraps its bulk streams in TLS 1.3 with strict cert pinning.
    fun openPinnedTlsChannel(
        usbManager: UsbManager,
        accessory: UsbAccessory,
        expectedCertSha256Hex: String,
        expectedPcId: String? = null,
    ): TlsStreamChannel {
        if (!usbManager.hasPermission(accessory)) {
            throw IOException("USB accessory permission has not been granted")
        }
        if (!verifySerialAfterPermission(usbManager, accessory, expectedPcId)) {
            throw IOException("Attached USB accessory belongs to a different PC")
        }
        val pfd = usbManager.openAccessory(accessory)
            ?: throw IOException("Could not open USB accessory file descriptor")
        val fd = pfd.fileDescriptor
        val rawIn = FileInputStream(fd)
        val rawOut = FileOutputStream(fd)
        return try {
            StreamEngineTlsChannel(
                rawIn = rawIn,
                rawOut = rawOut,
                expectedSha256Hex = expectedCertSha256Hex,
                onClose = { runCatching { pfd.close() } },
            )
        } catch (e: Exception) {
            runCatching { rawIn.close() }
            runCatching { rawOut.close() }
            runCatching { pfd.close() }
            throw e
        }
    }
}

// Opt-in verified USB network detector (USB tethering / RNDIS / NCM).
// Explicitly rejects Wi-Fi, Cellular, AND plain Ethernet (eth0) so a USB cable retry
// NEVER silently substitutes Wi-Fi or unrelated wired LAN.
internal class UsbNetworkDetector(context: Context) {
    private val connectivity = context.getSystemService(ConnectivityManager::class.java)

    fun findVerifiedUsbNetwork(targetHost: String? = null): Network? {
        if (!targetHost.isNullOrBlank() && !isPrivateOrLinkLocalIpv4(targetHost)) {
            return null
        }
        val cm = connectivity ?: return null
        @Suppress("DEPRECATION")
        val networks = cm.allNetworks
        return networks.firstOrNull { network ->
            val caps = cm.getNetworkCapabilities(network) ?: return@firstOrNull false
            val linkProps = cm.getLinkProperties(network)
            val hasUsbTransport = Build.VERSION.SDK_INT >= 31 &&
                caps.hasTransport(NetworkCapabilities.TRANSPORT_USB)
            val hasLocalIpv4 = linkProps?.linkAddresses?.any { la ->
                val addr = la.address as? Inet4Address ?: return@any false
                isPrivateOrLinkLocalIpv4(addr.hostAddress.orEmpty())
            } == true
            isVerifiedUsbNetwork(
                hasWifi = caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI),
                hasCellular = caps.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR),
                hasUsbTransport = hasUsbTransport,
                interfaceName = linkProps?.interfaceName.orEmpty(),
                hasLocalIpv4 = hasLocalIpv4,
            )
        }
    }

    companion object {
        internal fun isVerifiedUsbNetwork(
            hasWifi: Boolean,
            hasCellular: Boolean,
            hasUsbTransport: Boolean,
            interfaceName: String,
            hasLocalIpv4: Boolean,
        ): Boolean {
            if (hasWifi || hasCellular || !hasLocalIpv4) return false
            val usbIface = interfaceName.startsWith("usb") ||
                interfaceName.startsWith("rndis") ||
                interfaceName.startsWith("ncm")
            return hasUsbTransport || usbIface
        }

        internal fun isPrivateOrLinkLocalIpv4(host: String): Boolean {
            val parts = host.trim().split('.')
            if (parts.size != 4) return false
            val octets = parts.map { it.toIntOrNull() ?: return false }
            if (octets.any { it !in 0..255 }) return false
            val a = octets[0]
            val b = octets[1]
            return a == 10 ||
                (a == 172 && b in 16..31) ||
                (a == 192 && b == 168) ||
                (a == 169 && b == 254)
        }
    }
}
