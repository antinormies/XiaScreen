package works.dreamteam.xiascreen.ui

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.consumeWindowInsets
import androidx.compose.foundation.layout.defaultMinSize
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.only
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.layout.WindowInsetsSides
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.SideEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.saveable.rememberSaveableStateHolder
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.graphics.luminance
import androidx.compose.ui.input.InputMode
import androidx.compose.ui.platform.LocalInputModeManager
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import works.dreamteam.xiascreen.CompanionUiState
import works.dreamteam.xiascreen.ConnectionState
import works.dreamteam.xiascreen.R
import works.dreamteam.xiascreen.SetupTransport
import works.dreamteam.xiascreen.XiaScreenAction

private enum class CompanionScreen { SETUP, CHECKING, RECOVERY, DISCONNECTED, STREAM, SETTINGS }
private enum class CompanionSheet { DIAGNOSTICS, TROUBLESHOOTING, MANUAL_PAIRING }
private enum class FocusTarget { APP_BAR_SETTINGS, CONNECTION_SETTINGS, DIAGNOSTICS, TROUBLESHOOTING }

@Composable
fun XiaScreenApp(
    state: CompanionUiState,
    onAction: (XiaScreenAction) -> Unit,
    modifier: Modifier = Modifier,
    onStartSharing: () -> Unit = {},
    onScanQr: () -> Unit = {},
    onRequestLocalNetworkPermission: () -> Unit = {},
    onOpenAppSettings: () -> Unit = {},
) {
    XiaTheme(state.themePreference) {
        val colors = LocalXiaColors.current
        XiaSystemBars(lightBackground = colors.background.luminance() > 0.5f)

        var settingsOpen by rememberSaveable { mutableStateOf(false) }
        var sheet by rememberSaveable { mutableStateOf<CompanionSheet?>(null) }
        var settingsOrigin by rememberSaveable { mutableStateOf(FocusTarget.APP_BAR_SETTINGS) }
        var showSetup by rememberSaveable { mutableStateOf(false) }
        var requestedMethod by rememberSaveable { mutableStateOf<SetupTransport?>(null) }
        val checkRequested = requestedMethod != null
        var seenConnection by rememberSaveable { mutableStateOf(false) }
        var lastObservedTransport by rememberSaveable { mutableStateOf<SetupTransport?>(null) }

        val settingsFocus = remember { FocusRequester() }
        val connectionSettingsFocus = remember { FocusRequester() }
        val diagnosticsFocus = remember { FocusRequester() }
        val setupHelpFocus = remember { FocusRequester() }
        val settingsHelpFocus = remember { FocusRequester() }
        val inputModeManager = LocalInputModeManager.current
        var restoreFocus by remember { mutableStateOf<FocusTarget?>(null) }

        val connected = state.connectionState == ConnectionState.STREAMING
        val wrongMethod = checkRequested && state.observedTransport != requestedMethod
        val recoveryMethod = requestedMethod ?: lastObservedTransport ?: state.setupTransport
        val bridgeResponding = state.connectionState == ConnectionState.IDLE ||
            state.connectionState == ConnectionState.CONNECTING ||
            (state.connectionState == ConnectionState.RECONNECTING && state.issue == null)
        val believesConnectionLost = seenConnection || state.connectionState == ConnectionState.RECONNECTING
        val awaitingFirstStatus = state.connectionState == ConnectionState.UNAVAILABLE &&
            state.issue == null && (checkRequested || seenConnection)
        SideEffect {
            if (connected || bridgeResponding) seenConnection = true
            if (state.observedTransport != null) lastObservedTransport = state.observedTransport
            if (connected && !wrongMethod && !state.isChecking) requestedMethod = null
        }
        val screen = when {
            settingsOpen -> CompanionScreen.SETTINGS
            showSetup -> CompanionScreen.SETUP
            state.isChecking || awaitingFirstStatus || (connected && wrongMethod) -> CompanionScreen.CHECKING
            connected -> CompanionScreen.STREAM
            state.disconnectedByUser -> CompanionScreen.DISCONNECTED
            bridgeResponding -> CompanionScreen.CHECKING
            checkRequested || believesConnectionLost || state.connectionState == ConnectionState.ERROR ->
                CompanionScreen.RECOVERY
            else -> CompanionScreen.SETUP
        }

        fun enterSetup() {
            settingsOpen = false
            showSetup = true
            requestedMethod = null
        }
        fun requestCheck(method: SetupTransport = state.setupTransport) {
            settingsOpen = false
            showSetup = false
            requestedMethod = method
            onAction(XiaScreenAction.Retry)
        }
        fun openSettings(origin: FocusTarget) {
            settingsOrigin = origin
            settingsOpen = true
        }
        fun closeSettings() {
            settingsOpen = false
            restoreFocus = settingsOrigin
        }
        fun openTroubleshooting() {
            sheet = CompanionSheet.TROUBLESHOOTING
        }
        fun closeSheet() {
            restoreFocus = when (sheet) {
                CompanionSheet.DIAGNOSTICS -> FocusTarget.DIAGNOSTICS
                CompanionSheet.TROUBLESHOOTING -> FocusTarget.TROUBLESHOOTING
                CompanionSheet.MANUAL_PAIRING, null -> null
            }
            sheet = null
        }

        if (restoreFocus != null) {
            LaunchedEffect(restoreFocus, screen) {
                if (inputModeManager.inputMode == InputMode.Keyboard) {
                    val target = when (restoreFocus) {
                        FocusTarget.APP_BAR_SETTINGS -> settingsFocus
                        FocusTarget.CONNECTION_SETTINGS -> if (screen == CompanionScreen.STREAM) connectionSettingsFocus else settingsFocus
                        FocusTarget.DIAGNOSTICS -> if (screen == CompanionScreen.STREAM) diagnosticsFocus else settingsFocus
                        FocusTarget.TROUBLESHOOTING -> when (screen) {
                            CompanionScreen.SETTINGS -> settingsHelpFocus
                            CompanionScreen.SETUP -> setupHelpFocus
                            else -> settingsFocus
                        }
                        null -> null
                    }
                    target?.requestFocus()
                }
                restoreFocus = null
            }
        }

        BackHandler(
            enabled = sheet == null && (settingsOpen ||
                screen == CompanionScreen.CHECKING ||
                screen == CompanionScreen.RECOVERY ||
                screen == CompanionScreen.DISCONNECTED),
        ) {
            if (settingsOpen) closeSettings() else enterSetup()
        }

        val savedScreens = rememberSaveableStateHolder()
        Scaffold(
            modifier = modifier.fillMaxSize(),
            containerColor = colors.background,
            contentColor = colors.foreground,
            contentWindowInsets = WindowInsets.safeDrawing,
            topBar = {
                XiaAppBar(
                    settingsOpen = settingsOpen,
                    focusRequester = settingsFocus,
                    onSettings = { openSettings(FocusTarget.APP_BAR_SETTINGS) },
                    onBack = ::closeSettings,
                )
            },
        ) { padding ->
            Box(Modifier.fillMaxSize().padding(padding).consumeWindowInsets(padding)) {
                savedScreens.SaveableStateProvider(screen.name) {
                    when (screen) {
                        CompanionScreen.SETUP -> SetupScreen(
                            transport = state.setupTransport,
                            liveWifi = state.liveWifi,
                            pairedPcs = state.pairedPcs,
                            selectedPcId = state.selectedPcId,
                            pairingState = state.pairingState,
                            includeAudio = state.includeAudio,
                            allowUsbNetworkFallback = state.allowUsbNetworkFallback,
                            localNetworkDenied = state.localNetworkDenied,
                            directStatusDetail = state.directStatusDetail,
                            onSelect = { onAction(XiaScreenAction.SelectTransport(it)) },
                            onCheck = { requestCheck() },
                            onStartSharing = onStartSharing,
                            onScanQr = onScanQr,
                            onManualPair = { sheet = CompanionSheet.MANUAL_PAIRING },
                            onCancelPairing = { onAction(XiaScreenAction.CancelPairing) },
                            onSelectPc = { onAction(XiaScreenAction.SelectPairedPc(it)) },
                            onForgetPc = { onAction(XiaScreenAction.ForgetPc(it)) },
                            onIncludeAudio = { onAction(XiaScreenAction.SetIncludeAudio(it)) },
                            onUsbNetworkFallback = { onAction(XiaScreenAction.SetUsbNetworkFallback(it)) },
                            onRequestLocalNetwork = onRequestLocalNetworkPermission,
                            onOpenAppSettings = onOpenAppSettings,
                            onTroubleshoot = ::openTroubleshooting,
                            troubleshootingFocus = setupHelpFocus,
                        )
                        CompanionScreen.CHECKING -> CheckingScreen(
                            transport = requestedMethod ?: state.observedTransport ?: state.setupTransport,
                            observedTransport = state.observedTransport,
                            applying = state.updating,
                            connection = state.connectionState,
                            isChecking = state.isChecking,
                            onCheck = { requestCheck(requestedMethod ?: state.observedTransport ?: state.setupTransport) },
                            onViewCurrent = { requestedMethod = null },
                            onSetup = ::enterSetup,
                            detail = state.directStatusDetail,
                            onStartSharing = if (!state.advancedAdbMode && !state.directActive && state.selectedPc != null) {
                                onStartSharing
                            } else {
                                null
                            },
                        )
                        CompanionScreen.RECOVERY -> RecoveryScreen(
                            transport = recoveryMethod,
                            issue = state.issue,
                            hadConnection = believesConnectionLost,
                            onRetry = { requestCheck(recoveryMethod) },
                            onSetup = ::enterSetup,
                            detail = state.directStatusDetail,
                        )
                        CompanionScreen.DISCONNECTED -> DisconnectedScreen(
                            transport = state.disconnectedTransport ?: lastObservedTransport ?: state.setupTransport,
                            onSetup = ::enterSetup,
                        )
                        CompanionScreen.STREAM -> StreamScreen(
                            transport = state.observedTransport,
                            metrics = state.metrics,
                            controls = state.controls,
                            updating = state.updating,
                            updateFailed = state.updateFailed,
                            onChange = { onAction(XiaScreenAction.ChangeStream(it)) },
                            isDisconnecting = state.isDisconnecting,
                            disconnectError = state.disconnectError,
                            diagnosticsFocus = diagnosticsFocus,
                            settingsFocus = connectionSettingsFocus,
                            onDisconnect = { onAction(XiaScreenAction.Disconnect) },
                            onDiagnostics = { sheet = CompanionSheet.DIAGNOSTICS },
                            onSettings = { openSettings(FocusTarget.CONNECTION_SETTINGS) },
                            directActive = state.directActive,
                        )
                        CompanionScreen.SETTINGS -> SettingsScreen(
                            theme = state.themePreference,
                            pairedPcs = state.pairedPcs,
                            advancedAdbMode = state.advancedAdbMode,
                            onTheme = { onAction(XiaScreenAction.SelectTheme(it)) },
                            onSetupTransport = {
                                onAction(XiaScreenAction.SelectTransport(it))
                                enterSetup()
                            },
                            onForgetPc = { onAction(XiaScreenAction.ForgetPc(it)) },
                            onForgetAll = { onAction(XiaScreenAction.ForgetAllPcs) },
                            onAdvancedAdbMode = { onAction(XiaScreenAction.SetAdvancedAdbMode(it)) },
                            onTroubleshoot = ::openTroubleshooting,
                            troubleshootingFocus = settingsHelpFocus,
                        )
                    }
                }
            }
        }

        when (sheet) {
            CompanionSheet.DIAGNOSTICS -> DiagnosticsSheet(if (connected) state.metrics else null, ::closeSheet)
            CompanionSheet.TROUBLESHOOTING -> TroubleshootingSheet(
                transport = state.setupTransport,
                onDismiss = ::closeSheet,
                onCheck = {
                    sheet = null
                    requestCheck()
                },
            )
            CompanionSheet.MANUAL_PAIRING -> ManualPairingSheet(
                onDismiss = ::closeSheet,
                onSubmit = { inv, remember ->
                    sheet = null
                    onAction(XiaScreenAction.PairWithInvitation(inv, remember))
                },
            )
            null -> Unit
        }
    }
}

@Composable
private fun XiaAppBar(
    settingsOpen: Boolean,
    focusRequester: FocusRequester,
    onSettings: () -> Unit,
    onBack: () -> Unit,
) {
    val colors = LocalXiaColors.current
    Column(
        Modifier.fillMaxWidth()
            .windowInsetsPadding(WindowInsets.safeDrawing.only(WindowInsetsSides.Top + WindowInsetsSides.Horizontal)),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        Row(
            Modifier.widthIn(max = XiaContentWidth).fillMaxWidth().defaultMinSize(minHeight = 58.dp)
                .padding(start = if (settingsOpen) 0.dp else 16.dp, end = 16.dp, top = 4.dp, bottom = 4.dp),
            horizontalArrangement = Arrangement.spacedBy(10.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            if (settingsOpen) {
                XiaIconButton(R.drawable.ic_xia_arrow_left, stringResource(R.string.go_back), onBack)
            } else {
                Box(Modifier.size(34.dp).background(colors.primary, XiaControlShape), contentAlignment = Alignment.Center) {
                    XiaIcon(R.drawable.ic_xia_brand, 22.dp, colors.onPrimary)
                }
            }
            Text(
                stringResource(if (settingsOpen) R.string.settings else R.string.app_name),
                Modifier.weight(1f),
                style = MaterialTheme.typography.titleLarge,
            )
            if (!settingsOpen) {
                XiaIconButton(R.drawable.ic_xia_settings, stringResource(R.string.settings), onSettings,
                    modifier = Modifier.focusRequester(focusRequester))
            }
        }
        XiaDivider()
    }
}

@Composable
internal fun XiaScreenLayout(
    actions: (@Composable ColumnScope.() -> Unit)? = null,
    content: @Composable ColumnScope.() -> Unit,
) {
    BoxWithConstraints(Modifier.fillMaxSize(), contentAlignment = Alignment.TopCenter) {
        val availableHeight = maxHeight
        Column(
            Modifier.widthIn(max = XiaContentWidth).fillMaxWidth()
                .verticalScroll(rememberScrollState()).heightIn(min = availableHeight)
                .padding(start = 16.dp, end = 16.dp, top = 20.dp, bottom = 8.dp),
        ) {
            Column(verticalArrangement = Arrangement.spacedBy(16.dp), content = content)
            if (actions != null) {
                Spacer(Modifier.height(20.dp))
                Spacer(Modifier.weight(1f))
                Column(verticalArrangement = Arrangement.spacedBy(4.dp), content = actions)
            }
        }
    }
}

@Composable
internal fun XiaHeading(title: String, description: String) {
    val colors = LocalXiaColors.current
    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
        Text(title, Modifier.semantics { heading() }, style = MaterialTheme.typography.headlineSmall)
        Text(description, color = colors.muted, style = MaterialTheme.typography.bodyLarge)
    }
}
