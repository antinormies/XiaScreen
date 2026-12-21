package works.dreamteam.xiascreen

import android.content.Context
import android.hardware.usb.UsbManager
import kotlinx.coroutines.CoroutineDispatcher
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import works.dreamteam.xiascreen.direct.DirectClient
import works.dreamteam.xiascreen.direct.DirectPermissions
import works.dreamteam.xiascreen.direct.DirectRoute
import works.dreamteam.xiascreen.direct.PairOutcome
import works.dreamteam.xiascreen.direct.PairedPc
import works.dreamteam.xiascreen.direct.PairedPcStore
import works.dreamteam.xiascreen.direct.PairingInvitation
import works.dreamteam.xiascreen.direct.ProbeOutcome
import works.dreamteam.xiascreen.direct.UsbAccessoryTransport
import works.dreamteam.xiascreen.direct.UsbNetworkDetector
import works.dreamteam.xiascreen.direct.connectPinnedTls13Tcp
import works.dreamteam.xiascreen.direct.pairedPcDataStore

// Process-scoped application dependencies initialized strictly from applicationContext so
// Activity recreation (rotation, fold, theme switch) never leaves lateinit fields uninitialized
// or leaks destroyed Activity instances into retained ViewModel callbacks.
internal class AppDependencies private constructor(
    private val appContext: Context,
    private val ioDispatcher: CoroutineDispatcher = Dispatchers.IO,
) {
    val wifiMonitor = WifiMonitor(appContext)
    val pairedPcStore = PairedPcStore(appContext.pairedPcDataStore)
    val usbNetworkDetector = UsbNetworkDetector(appContext)
    val preferences = CompanionPreferences(appContext.companionPreferencesStore)
    val loopback = LoopbackStatusSource(wifiMonitor)

    suspend fun pairOverRoute(
        invitation: PairingInvitation,
        route: DirectRoute,
        deviceId: String,
        deviceName: String,
        remember: Boolean,
        onVerifyCode: (String) -> Unit,
    ): PairOutcome = withContext(ioDispatcher) {
        when (route) {
            DirectRoute.WIFI -> {
                if (!DirectPermissions.hasLocalNetworkPermission(appContext)) {
                    PairOutcome.Failed("Local network permission is required to pair over Wi-Fi.")
                } else {
                    val wifiNet = wifiMonitor.active()
                    if (wifiNet == null) {
                        PairOutcome.Failed("Connect your phone to the same Wi-Fi network as your PC before pairing.")
                    } else {
                        DirectClient.pairOverWifi(
                            invitation = invitation,
                            deviceId = deviceId,
                            deviceName = deviceName,
                            remember = remember,
                            wifiNetwork = wifiNet,
                            onVerifyCodeReady = onVerifyCode,
                            ioDispatcher = ioDispatcher,
                        )
                    }
                }
            }
            DirectRoute.USB_AOA -> {
                val usbManager = appContext.getSystemService(UsbManager::class.java)
                val accessory = usbManager?.let { UsbAccessoryTransport.findMatchingAccessory(it) }
                when {
                    usbManager == null || accessory == null ->
                        PairOutcome.Failed(
                            "No XiaScreen USB accessory attached. Run xiascreen --list-usb and xiascreen --aoa <bus>:<addr> on your PC.",
                        )
                    !usbManager.hasPermission(accessory) ->
                        PairOutcome.Failed("Approve the XiaScreen USB accessory prompt on this phone before pairing.")
                    else ->
                        DirectClient.pairOverUsbAoa(
                            usbManager = usbManager,
                            accessory = accessory,
                            invitation = invitation,
                            deviceId = deviceId,
                            deviceName = deviceName,
                            remember = remember,
                            onVerifyCodeReady = onVerifyCode,
                            ioDispatcher = ioDispatcher,
                        )
                }
            }
            DirectRoute.USB_NET -> {
                if (!DirectPermissions.hasLocalNetworkPermission(appContext)) {
                    PairOutcome.Failed("Local network permission is required to pair over USB networking.")
                } else {
                    val usbNet = usbNetworkDetector.findVerifiedUsbNetwork(invitation.host)
                    if (usbNet == null) {
                        PairOutcome.Failed(
                            "No verified USB network found for ${invitation.host} (Wi-Fi will not be substituted).",
                        )
                    } else {
                        DirectClient.pairOverUsbNet(
                            invitation = invitation,
                            deviceId = deviceId,
                            deviceName = deviceName,
                            remember = remember,
                            usbNetwork = usbNet,
                            onVerifyCodeReady = onVerifyCode,
                            ioDispatcher = ioDispatcher,
                        )
                    }
                }
            }
        }
    }

    // Runs ALL route lookup, blocking socket/TLS/USB open, probe exchange, and cleanup strictly on ioDispatcher.
    suspend fun checkDirectReachability(
        transport: SetupTransport,
        peer: PairedPc?,
        deviceId: String,
        allowUsbNetworkFallback: Boolean,
    ): DirectCheckOutcome = withContext(ioDispatcher) {
        if (peer == null) {
            return@withContext DirectCheckOutcome.Failed(
                ConnectionIssue.UNREACHABLE,
                "No PC is paired yet. Go back to setup, scan the PC QR code or enter the code manually, then check connection.",
            )
        }
        when (transport) {
            SetupTransport.WIFI -> {
                if (!DirectPermissions.hasLocalNetworkPermission(appContext)) {
                    return@withContext DirectCheckOutcome.Failed(
                        ConnectionIssue.UNREACHABLE,
                        "Allow local network permission to reach ${peer.pcName} over Wi-Fi.",
                    )
                }
                val wifiNet = wifiMonitor.active()
                    ?: return@withContext DirectCheckOutcome.Failed(
                        ConnectionIssue.UNREACHABLE,
                        "Connect your phone to the same Wi-Fi network as ${peer.pcName}.",
                    )
                val probe = DirectClient.probeRouteOnIo(
                    pc = peer,
                    deviceId = deviceId,
                    route = DirectRoute.WIFI,
                    routeLabel = "Wi-Fi (${peer.host}:${peer.port})",
                    ioDispatcher = ioDispatcher,
                ) { onResource ->
                    connectPinnedTls13Tcp(
                        host = peer.host,
                        port = peer.port,
                        expectedSha256Hex = peer.certSha256Hex,
                        socketFactory = wifiNet.socketFactory,
                        connectTimeoutMs = 4_000,
                        readTimeoutMs = 5_000,
                        onSocketCreated = onResource,
                    )
                }
                when (probe) {
                    is ProbeOutcome.Reachable -> DirectCheckOutcome.Ready(
                        SetupTransport.WIFI,
                        "${probe.pcName} is reachable over encrypted Wi-Fi. Tap Start sharing to begin.",
                    )
                    is ProbeOutcome.Failed -> DirectCheckOutcome.Failed(probe.issue, probe.reason)
                }
            }
            SetupTransport.USB -> {
                val usbManager = appContext.getSystemService(UsbManager::class.java)
                val accessory = usbManager?.let { UsbAccessoryTransport.findMatchingAccessory(it) }
                if (usbManager != null && accessory != null) {
                    if (!usbManager.hasPermission(accessory)) {
                        return@withContext DirectCheckOutcome.Failed(
                            ConnectionIssue.UNREACHABLE,
                            "Approve the XiaScreen USB accessory prompt on this phone.",
                        )
                    }
                    val probe = DirectClient.probeRouteOnIo(
                        pc = peer,
                        deviceId = deviceId,
                        route = DirectRoute.USB_AOA,
                        routeLabel = "USB accessory",
                        ioDispatcher = ioDispatcher,
                    ) {
                        UsbAccessoryTransport.openPinnedTlsChannel(
                            usbManager = usbManager,
                            accessory = accessory,
                            expectedCertSha256Hex = peer.certSha256Hex,
                            expectedPcId = peer.pcId,
                        )
                    }
                    return@withContext when (probe) {
                        is ProbeOutcome.Reachable -> DirectCheckOutcome.Ready(
                            SetupTransport.USB,
                            "${probe.pcName} is reachable over USB accessory. Tap Start sharing to begin.",
                        )
                        is ProbeOutcome.Failed -> DirectCheckOutcome.Failed(probe.issue, probe.reason)
                    }
                }

                if (allowUsbNetworkFallback) {
                    if (!DirectPermissions.hasLocalNetworkPermission(appContext)) {
                        return@withContext DirectCheckOutcome.Failed(
                            ConnectionIssue.UNREACHABLE,
                            "Allow local network permission to check USB networking.",
                        )
                    }
                    val usbNet = usbNetworkDetector.findVerifiedUsbNetwork(peer.host)
                    if (usbNet != null) {
                        val probe = DirectClient.probeRouteOnIo(
                            pc = peer,
                            deviceId = deviceId,
                            route = DirectRoute.USB_NET,
                            routeLabel = "USB network (${peer.host}:${peer.port})",
                            ioDispatcher = ioDispatcher,
                        ) { onResource ->
                            connectPinnedTls13Tcp(
                                host = peer.host,
                                port = peer.port,
                                expectedSha256Hex = peer.certSha256Hex,
                                socketFactory = usbNet.socketFactory,
                                connectTimeoutMs = 4_000,
                                readTimeoutMs = 5_000,
                                onSocketCreated = onResource,
                            )
                        }
                        return@withContext when (probe) {
                            is ProbeOutcome.Reachable -> DirectCheckOutcome.Ready(
                                SetupTransport.USB,
                                "${probe.pcName} is reachable over verified USB network. Tap Start sharing to begin.",
                            )
                            is ProbeOutcome.Failed -> DirectCheckOutcome.Failed(probe.issue, probe.reason)
                        }
                    }
                    return@withContext DirectCheckOutcome.Failed(
                        ConnectionIssue.UNREACHABLE,
                        "No XiaScreen USB accessory or verified USB tethering network found for ${peer.host} (plain Ethernet and Wi-Fi are never substituted).",
                    )
                }

                DirectCheckOutcome.Failed(
                    ConnectionIssue.UNREACHABLE,
                    "No XiaScreen USB accessory detected. Run xiascreen --list-usb and xiascreen --aoa <bus>:<addr> on your PC, or enable opt-in USB tethering fallback.",
                )
            }
        }
    }

    companion object {
        @Volatile
        private var instance: AppDependencies? = null

        fun get(context: Context): AppDependencies =
            instance ?: synchronized(this) {
                instance ?: AppDependencies(context.applicationContext).also { instance = it }
            }
    }
}
