package works.dreamteam.xiascreen

import android.Manifest
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.hardware.usb.UsbAccessory
import android.hardware.usb.UsbManager
import android.media.projection.MediaProjectionConfig
import android.media.projection.MediaProjectionManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.provider.Settings
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.viewModels
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.height
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.core.content.ContextCompat
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.lifecycle.lifecycleScope
import androidx.lifecycle.repeatOnLifecycle
import androidx.lifecycle.viewmodel.initializer
import androidx.lifecycle.viewmodel.viewModelFactory
import com.journeyapps.barcodescanner.ScanContract
import com.journeyapps.barcodescanner.ScanOptions
import kotlinx.coroutines.launch
import works.dreamteam.xiascreen.direct.DirectPermissions
import works.dreamteam.xiascreen.direct.DirectRoute
import works.dreamteam.xiascreen.direct.DirectSessionBridge
import works.dreamteam.xiascreen.direct.PairedPc
import works.dreamteam.xiascreen.direct.PairingInvitation
import works.dreamteam.xiascreen.direct.ScreenShareService
import works.dreamteam.xiascreen.direct.UsbAccessoryTransport
import works.dreamteam.xiascreen.direct.parsePairingUri
import works.dreamteam.xiascreen.ui.ToggleOptionRow
import works.dreamteam.xiascreen.ui.XiaScreenApp

class MainActivity : ComponentActivity() {
    private sealed interface PendingUsbAction {
        data class Pair(val invitation: PairingInvitation, val remember: Boolean) : PendingUsbAction
        data class StartShare(val peer: PairedPc) : PendingUsbAction
        data object CheckConnection : PendingUsbAction
    }

    // Recreation-safe process-scoped dependencies (never initialized inside viewModelFactory).
    private val deps: AppDependencies by lazy(LazyThreadSafetyMode.NONE) {
        AppDependencies.get(applicationContext)
    }

    private var pendingQrInvitation by mutableStateOf<PairingInvitation?>(null)
    private var pendingQrRemember by mutableStateOf(false)
    private var showCameraRationale by mutableStateOf(false)
    private var showLocalNetRationale by mutableStateOf(false)
    private var pendingAfterLocalNet: (() -> Unit)? = null
    private var pendingLocalNetDenied: (() -> Unit)? = null
    private var pendingUsbAction: PendingUsbAction? = null
    private var pendingShareRoute: DirectRoute? = null
    private var pendingSharePeer: PairedPc? = null

    private val viewModel by viewModels<CompanionViewModel> {
        val appContext = applicationContext
        val appDeps = AppDependencies.get(appContext)
        viewModelFactory {
            initializer {
                CompanionViewModel(
                    statusSource = appDeps.loopback,
                    preferences = appDeps.preferences,
                    disconnectSource = appDeps.loopback,
                    controlSource = appDeps.loopback,
                    wifiReader = appDeps.wifiMonitor,
                    wifiFlow = appDeps.wifiMonitor.observe(),
                    pairedPcStore = appDeps.pairedPcStore,
                    pairRunner = DirectPairRunner { invitation, route, deviceId, deviceName, remember, onVerifyCode ->
                        appDeps.pairOverRoute(
                            invitation = invitation,
                            route = route,
                            deviceId = deviceId,
                            deviceName = deviceName,
                            remember = remember,
                            onVerifyCode = onVerifyCode,
                        )
                    },
                    directSessionFlow = DirectSessionBridge.state,
                    directControlApplier = { selection -> DirectSessionBridge.requestQualityChange(selection) },
                    directStopper = {
                        runCatching { appContext.startService(ScreenShareService.stopIntent(appContext)) }
                    },
                    directReachabilityChecker = DirectReachabilityChecker { transport, peer, deviceId, allowUsbNet ->
                        appDeps.checkDirectReachability(transport, peer, deviceId, allowUsbNet)
                    },
                )
            }
        }
    }

    private val qrLauncher = registerForActivityResult(ScanContract()) { result ->
        val raw = result.contents ?: return@registerForActivityResult
        val parsed = parsePairingUri(raw)
        if (parsed != null) {
            pendingQrRemember = false // Opt-in trust retention
            pendingQrInvitation = parsed
        } else {
            DirectSessionBridge.resetToIdle("Unrecognized QR code — scan the XiaScreen pairing QR from your PC.")
        }
    }

    private val cameraPermissionLauncher =
        registerForActivityResult(ActivityResultContracts.RequestPermission()) { granted ->
            if (granted) {
                launchQrScanner()
            } else if (!shouldShowRequestPermissionRationale(Manifest.permission.CAMERA)) {
                openAppSettings()
            }
        }

    private val localNetworkPermissionLauncher =
        registerForActivityResult(ActivityResultContracts.RequestPermission()) { granted ->
            viewModel.setLocalNetworkDenied(!granted)
            val onGranted = pendingAfterLocalNet
            val onDenied = pendingLocalNetDenied
            pendingAfterLocalNet = null
            pendingLocalNetDenied = null
            if (granted) {
                onGranted?.invoke()
            } else {
                onDenied?.invoke()
            }
        }

    private val notificationPermissionLauncher =
        registerForActivityResult(ActivityResultContracts.RequestPermission()) { _ ->
            // Continue into MediaProjection consent whether notifications are allowed or not.
            proceedAudioAndProjectionConsent()
        }

    private val audioPermissionLauncher =
        registerForActivityResult(ActivityResultContracts.RequestPermission()) { granted ->
            if (!granted) {
                // Default cleanly to video-only if RECORD_AUDIO is denied (never substitute microphone).
                viewModel.onAction(XiaScreenAction.SetIncludeAudio(false))
            }
            launchMediaProjectionConsent()
        }

    private val projectionLauncher =
        registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { result ->
            val route = pendingShareRoute
            val peer = pendingSharePeer
            pendingShareRoute = null
            pendingSharePeer = null
            val data = result.data
            if (result.resultCode != RESULT_OK || data == null || route == null || peer == null) {
                return@registerForActivityResult
            }
            val appDeps = deps
            val includeAudioNow = viewModel.state.value.includeAudio &&
                DirectPermissions.hasAudioPermission(this)
            lifecycleScope.launch {
                val deviceId = appDeps.pairedPcStore.getOrCreateDeviceId()
                val attemptId = DirectSessionBridge.enqueueStart(
                    resultCode = result.resultCode,
                    resultData = data,
                    peer = peer,
                    route = route,
                    deviceId = deviceId,
                    includeAudio = includeAudioNow,
                )
                ContextCompat.startForegroundService(
                    applicationContext,
                    ScreenShareService.startIntent(applicationContext, attemptId),
                )
            }
        }

    private val usbPermissionReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            if (intent.action != UsbAccessoryTransport.ACTION_USB_ACCESSORY_PERMISSION) return
            val granted = intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)
            val action = pendingUsbAction
            pendingUsbAction = null

            when (action) {
                is PendingUsbAction.Pair -> {
                    if (granted) {
                        viewModel.onAction(
                            XiaScreenAction.PairWithInvitation(
                                invitation = action.invitation,
                                remember = action.remember,
                                route = DirectRoute.USB_AOA,
                            ),
                        )
                    } else {
                        viewModel.reportPairingError("USB accessory permission denied")
                    }
                }
                is PendingUsbAction.StartShare -> {
                    if (!granted) {
                        pendingShareRoute = null
                        pendingSharePeer = null
                        DirectSessionBridge.resetToIdle("USB accessory permission denied")
                        return
                    }
                    val usbManager = getSystemService(UsbManager::class.java)
                    val accessory = usbManager?.let { UsbAccessoryTransport.findMatchingAccessory(it) }
                    if (usbManager == null || accessory == null) {
                        DirectSessionBridge.resetToIdle("XiaScreen USB accessory disconnected")
                        return
                    }
                    if (!UsbAccessoryTransport.verifySerialAfterPermission(usbManager, accessory, action.peer.pcId)) {
                        DirectSessionBridge.resetToIdle("Attached USB accessory belongs to a different PC")
                        return
                    }
                    pendingSharePeer = action.peer
                    pendingShareRoute = DirectRoute.USB_AOA
                    proceedNotificationAndConsent()
                }
                PendingUsbAction.CheckConnection -> {
                    // Always finish the reachability check so UI transitions cleanly out of CheckingScreen.
                    viewModel.onAction(XiaScreenAction.Retry)
                }
                null -> Unit
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()

        val vm = viewModel

        ContextCompat.registerReceiver(
            this,
            usbPermissionReceiver,
            IntentFilter(UsbAccessoryTransport.ACTION_USB_ACCESSORY_PERMISSION),
            ContextCompat.RECEIVER_NOT_EXPORTED,
        )
        handleUsbAccessoryIntent(intent)

        setContent {
            val state by vm.state.collectAsStateWithLifecycle()
            XiaScreenApp(
                state = state,
                onAction = { action ->
                    when (action) {
                        is XiaScreenAction.PairWithInvitation ->
                            dispatchPairingFlow(action.invitation, action.remember)
                        XiaScreenAction.Retry ->
                            handleRetryAction()
                        else ->
                            vm.onAction(action)
                    }
                },
                onStartSharing = ::startDirectSharingFlow,
                onScanQr = ::requestCameraForQrScan,
                onRequestLocalNetworkPermission = { ensureLocalNetworkThen(action = {}) },
                onOpenAppSettings = ::openAppSettings,
            )

            pendingQrInvitation?.let { inv ->
                AlertDialog(
                    onDismissRequest = { pendingQrInvitation = null },
                    title = { Text(inv.pcName) },
                    text = {
                        Column {
                            Text("${inv.host}:${inv.port} · ${inv.shortFingerprint}")
                            Spacer(Modifier.height(10.dp))
                            ToggleOptionRow(
                                title = stringResource(R.string.remember_this_pc),
                                description = stringResource(R.string.remember_this_pc_detail),
                                checked = pendingQrRemember,
                                onCheckedChange = { pendingQrRemember = it },
                            )
                        }
                    },
                    confirmButton = {
                        TextButton(onClick = {
                            val chosen = inv
                            val rem = pendingQrRemember
                            pendingQrInvitation = null
                            dispatchPairingFlow(chosen, rem)
                        }) {
                            Text(stringResource(R.string.pair_now))
                        }
                    },
                    dismissButton = {
                        TextButton(onClick = { pendingQrInvitation = null }) {
                            Text(stringResource(R.string.cancel))
                        }
                    },
                )
            }

            if (showCameraRationale) {
                AlertDialog(
                    onDismissRequest = { showCameraRationale = false },
                    title = { Text(stringResource(R.string.scan_qr_code)) },
                    text = { Text(stringResource(R.string.permission_camera_detail)) },
                    confirmButton = {
                        TextButton(onClick = {
                            showCameraRationale = false
                            cameraPermissionLauncher.launch(Manifest.permission.CAMERA)
                        }) { Text(stringResource(R.string.grant_permission)) }
                    },
                    dismissButton = {
                        TextButton(onClick = { showCameraRationale = false }) {
                            Text(stringResource(R.string.cancel))
                        }
                    },
                )
            }

            if (showLocalNetRationale) {
                AlertDialog(
                    onDismissRequest = {
                        showLocalNetRationale = false
                        pendingAfterLocalNet = null
                        val onDenied = pendingLocalNetDenied
                        pendingLocalNetDenied = null
                        onDenied?.invoke()
                    },
                    title = { Text(stringResource(R.string.permission_local_network_title)) },
                    text = { Text(stringResource(R.string.permission_local_network_detail)) },
                    confirmButton = {
                        TextButton(onClick = {
                            showLocalNetRationale = false
                            DirectPermissions.localNetworkPermissionName()?.let {
                                localNetworkPermissionLauncher.launch(it)
                            }
                        }) { Text(stringResource(R.string.grant_permission)) }
                    },
                    dismissButton = {
                        TextButton(onClick = {
                            showLocalNetRationale = false
                            pendingAfterLocalNet = null
                            val onDenied = pendingLocalNetDenied
                            pendingLocalNetDenied = null
                            onDenied?.invoke()
                        }) { Text(stringResource(R.string.cancel)) }
                    },
                )
            }
        }

        lifecycleScope.launch {
            repeatOnLifecycle(Lifecycle.State.STARTED) {
                vm.monitorConnection()
            }
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        handleUsbAccessoryIntent(intent)
    }

    override fun onDestroy() {
        runCatching { unregisterReceiver(usbPermissionReceiver) }
        super.onDestroy()
    }

    private fun handleUsbAccessoryIntent(intent: Intent?) {
        if (intent?.action == UsbManager.ACTION_USB_ACCESSORY_ATTACHED) {
            val acc: UsbAccessory? = if (Build.VERSION.SDK_INT >= 33) {
                intent.getParcelableExtra(UsbManager.EXTRA_ACCESSORY, UsbAccessory::class.java)
            } else {
                @Suppress("DEPRECATION")
                intent.getParcelableExtra(UsbManager.EXTRA_ACCESSORY)
            }
            if (acc != null && acc.manufacturer == UsbAccessoryTransport.MANUFACTURER &&
                acc.model == UsbAccessoryTransport.MODEL
            ) {
                viewModel.onAction(XiaScreenAction.SelectTransport(SetupTransport.USB))
            }
        }
    }

    private fun requestCameraForQrScan() {
        when {
            DirectPermissions.hasCameraPermission(this) -> launchQrScanner()
            shouldShowRequestPermissionRationale(Manifest.permission.CAMERA) -> showCameraRationale = true
            else -> cameraPermissionLauncher.launch(Manifest.permission.CAMERA)
        }
    }

    private fun launchQrScanner() {
        val options = ScanOptions().apply {
            setDesiredBarcodeFormats(ScanOptions.QR_CODE)
            setPrompt(getString(R.string.qr_scan_prompt))
            setBeepEnabled(false)
            setOrientationLocked(false)
        }
        qrLauncher.launch(options)
    }

    private fun ensureLocalNetworkThen(
        action: () -> Unit,
        onDenied: () -> Unit = {},
    ) {
        val perm = DirectPermissions.localNetworkPermissionName()
        if (perm == null || DirectPermissions.hasLocalNetworkPermission(this)) {
            viewModel.setLocalNetworkDenied(false)
            action()
            return
        }
        pendingAfterLocalNet = action
        pendingLocalNetDenied = onDenied
        if (shouldShowRequestPermissionRationale(perm)) {
            showLocalNetRationale = true
        } else {
            localNetworkPermissionLauncher.launch(perm)
        }
    }

    // Strict route-preserving pairing:
    // - Wi-Fi requests local network permission (API 37+) and binds exclusively to the active Wi-Fi Network.
    // - USB AOA pairs directly over the granted USB accessory WITHOUT Wi-Fi, ADB, or local network permission!
    // - Opt-in USB networking checks local network permission and binds exclusively to a verified USB Network.
    private fun dispatchPairingFlow(invitation: PairingInvitation, remember: Boolean) {
        val ui = viewModel.state.value
        if (ui.setupTransport == SetupTransport.WIFI) {
            ensureLocalNetworkThen(
                action = {
                    viewModel.onAction(
                        XiaScreenAction.PairWithInvitation(invitation, remember, DirectRoute.WIFI),
                    )
                },
                onDenied = {
                    viewModel.reportPairingError("Local network permission is required to pair over Wi-Fi.")
                },
            )
            return
        }

        val usbManager = getSystemService(UsbManager::class.java)
        val accessory = usbManager?.let { UsbAccessoryTransport.findMatchingAccessory(it) }
        if (usbManager != null && accessory != null) {
            if (!usbManager.hasPermission(accessory)) {
                pendingUsbAction = PendingUsbAction.Pair(invitation, remember)
                UsbAccessoryTransport.requestPermission(this, usbManager, accessory)
            } else {
                viewModel.onAction(
                    XiaScreenAction.PairWithInvitation(invitation, remember, DirectRoute.USB_AOA),
                )
            }
            return
        }

        if (ui.allowUsbNetworkFallback) {
            if (deps.usbNetworkDetector.findVerifiedUsbNetwork(invitation.host) != null) {
                ensureLocalNetworkThen(
                    action = {
                        viewModel.onAction(
                            XiaScreenAction.PairWithInvitation(invitation, remember, DirectRoute.USB_NET),
                        )
                    },
                    onDenied = {
                        viewModel.reportPairingError("Local network permission is required for USB networking.")
                    },
                )
            } else {
                viewModel.reportPairingError(
                    "No verified USB network found for ${invitation.host} (Wi-Fi will not be substituted).",
                )
            }
            return
        }

        viewModel.reportPairingError(
            "No XiaScreen USB accessory attached. Run xiascreen --list-usb and xiascreen --aoa <bus>:<addr> on your PC, enable opt-in USB tethering fallback, or switch to Wi-Fi.",
        )
    }

    private fun handleRetryAction() {
        val ui = viewModel.state.value
        if (ui.advancedAdbMode || ui.directActive || ui.selectedPc == null) {
            viewModel.onAction(XiaScreenAction.Retry)
            return
        }
        if (ui.setupTransport == SetupTransport.WIFI) {
            ensureLocalNetworkThen(
                action = { viewModel.onAction(XiaScreenAction.Retry) },
                onDenied = { viewModel.onAction(XiaScreenAction.Retry) },
            )
            return
        }

        // USB route reachability check: request USB permission if AOA accessory is attached,
        // or local network permission if using opt-in verified USB networking.
        val usbManager = getSystemService(UsbManager::class.java)
        val accessory = usbManager?.let { UsbAccessoryTransport.findMatchingAccessory(it) }
        if (usbManager != null && accessory != null) {
            if (!usbManager.hasPermission(accessory)) {
                pendingUsbAction = PendingUsbAction.CheckConnection
                UsbAccessoryTransport.requestPermission(this, usbManager, accessory)
            } else {
                viewModel.onAction(XiaScreenAction.Retry)
            }
            return
        }

        if (ui.allowUsbNetworkFallback && deps.usbNetworkDetector.findVerifiedUsbNetwork(ui.selectedPc?.host) != null) {
            ensureLocalNetworkThen(
                action = { viewModel.onAction(XiaScreenAction.Retry) },
                onDenied = { viewModel.onAction(XiaScreenAction.Retry) },
            )
            return
        }

        viewModel.onAction(XiaScreenAction.Retry)
    }

    private fun startDirectSharingFlow() {
        val ui = viewModel.state.value
        val peer = ui.selectedPc ?: return

        if (ui.setupTransport == SetupTransport.WIFI) {
            ensureLocalNetworkThen(
                action = {
                    pendingSharePeer = peer
                    pendingShareRoute = DirectRoute.WIFI
                    proceedNotificationAndConsent()
                },
                onDenied = {
                    DirectSessionBridge.resetToIdle("Local network permission is required for Wi-Fi sharing.")
                },
            )
            return
        }

        // USB route: prefer direct USB AOA accessory; only use verified USB network if explicitly opted in.
        // Never silently substitute Wi-Fi for a USB sharing attempt!
        val usbManager = getSystemService(UsbManager::class.java)
        val accessory = usbManager?.let { UsbAccessoryTransport.findMatchingAccessory(it) }
        if (usbManager != null && accessory != null) {
            if (!usbManager.hasPermission(accessory)) {
                pendingUsbAction = PendingUsbAction.StartShare(peer)
                UsbAccessoryTransport.requestPermission(this, usbManager, accessory)
            } else if (!UsbAccessoryTransport.verifySerialAfterPermission(usbManager, accessory, peer.pcId)) {
                DirectSessionBridge.resetToIdle("Attached USB accessory belongs to a different PC.")
            } else {
                pendingSharePeer = peer
                pendingShareRoute = DirectRoute.USB_AOA
                proceedNotificationAndConsent()
            }
            return
        }

        if (ui.allowUsbNetworkFallback && deps.usbNetworkDetector.findVerifiedUsbNetwork(peer.host) != null) {
            ensureLocalNetworkThen(
                action = {
                    pendingSharePeer = peer
                    pendingShareRoute = DirectRoute.USB_NET
                    proceedNotificationAndConsent()
                },
                onDenied = {
                    DirectSessionBridge.resetToIdle("Local network permission is required for USB networking.")
                },
            )
            return
        }

        DirectSessionBridge.resetToIdle(
            "Connect a USB data cable and run xiascreen --list-usb then xiascreen --aoa <bus>:<addr> on your PC (or enable opt-in USB tethering fallback).",
        )
    }

    private fun proceedNotificationAndConsent() {
        if (Build.VERSION.SDK_INT >= 33 && !DirectPermissions.hasNotificationPermission(this)) {
            notificationPermissionLauncher.launch(Manifest.permission.POST_NOTIFICATIONS)
        } else {
            proceedAudioAndProjectionConsent()
        }
    }

    private fun proceedAudioAndProjectionConsent() {
        val wantAudio = viewModel.state.value.includeAudio
        if (wantAudio && !DirectPermissions.hasAudioPermission(this)) {
            audioPermissionLauncher.launch(Manifest.permission.RECORD_AUDIO)
        } else {
            launchMediaProjectionConsent()
        }
    }

    private fun launchMediaProjectionConsent() {
        val mpm = getSystemService(MediaProjectionManager::class.java) ?: return
        val captureIntent = if (Build.VERSION.SDK_INT >= 34) {
            // Allow user to share a single app OR the entire screen on Android 14+.
            mpm.createScreenCaptureIntent(MediaProjectionConfig.createConfigForUserChoice())
        } else {
            mpm.createScreenCaptureIntent()
        }
        projectionLauncher.launch(captureIntent)
    }

    private fun openAppSettings() {
        val intent = Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS).apply {
            data = Uri.fromParts("package", packageName, null)
        }
        startActivity(intent)
    }
}
