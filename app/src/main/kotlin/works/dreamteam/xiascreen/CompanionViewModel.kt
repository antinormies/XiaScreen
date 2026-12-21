package works.dreamteam.xiascreen

import android.os.Build
import android.os.SystemClock
import androidx.lifecycle.ViewModel
import androidx.lifecycle.viewModelScope
import java.io.IOException
import kotlinx.coroutines.Job
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.delay
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.collectLatest
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import works.dreamteam.xiascreen.direct.DirectRoute
import works.dreamteam.xiascreen.direct.DirectSessionSnapshot
import works.dreamteam.xiascreen.direct.PairOutcome
import works.dreamteam.xiascreen.direct.PairedPc
import works.dreamteam.xiascreen.direct.PairedPcStore
import works.dreamteam.xiascreen.direct.PairingInvitation

internal fun interface DirectPairRunner {
    suspend fun pair(
        invitation: PairingInvitation,
        route: DirectRoute,
        deviceId: String,
        deviceName: String,
        remember: Boolean,
        onVerifyCode: (String) -> Unit,
    ): PairOutcome
}

internal sealed interface DirectCheckOutcome {
    data class Ready(val transport: SetupTransport, val detail: String) : DirectCheckOutcome
    data class Failed(val issue: ConnectionIssue, val detail: String) : DirectCheckOutcome
}

internal fun interface DirectReachabilityChecker {
    suspend fun check(
        transport: SetupTransport,
        peer: PairedPc?,
        deviceId: String,
        allowUsbNetworkFallback: Boolean,
    ): DirectCheckOutcome
}

internal class CompanionViewModel(
    private val statusSource: CompanionStatusSource,
    private val preferences: CompanionPreferences,
    private val disconnectSource: CompanionDisconnectSource = CompanionDisconnectSource { DisconnectResult.Unsupported },
    private val controlSource: StreamControlSource = StreamControlSource { _, _ -> UpdateResult.UNSUPPORTED },
    private val wifiReader: WifiLinkReader? = null,
    private val wifiFlow: Flow<WifiLink>? = null,
    private val pairedPcStore: PairedPcStore? = null,
    private val pairRunner: DirectPairRunner? = null,
    private val directSessionFlow: StateFlow<DirectSessionSnapshot>? = null,
    private val directControlApplier: ((StreamSelection) -> Boolean)? = null,
    private val directStopper: (() -> Unit)? = null,
    private val directReachabilityChecker: DirectReachabilityChecker? = null,
    private val elapsedMillis: () -> Long = SystemClock::elapsedRealtime,
) : ViewModel() {
    private val screen = MutableStateFlow(CompanionUiState())
    private val retryRequest = MutableStateFlow(0L)
    private var monitor = ConnectionMonitor()
    private var updateJob: Job? = null
    private var pairingJob: Job? = null
    private var directCheckJob: Job? = null
    private var failedUpdateSession: String? = null
    private var disconnectJob: Job? = null
    private var activeSessionId: String? = null
    private var disconnectingSessionId: String? = null
    private var disconnectedSessionId: String? = null
    private var pendingSessionChangedFor: String? = null

    // Track user-chosen transport explicitly so late initial DataStore emissions cannot clobber a tap.
    private var userSelectedTransport: SetupTransport? = null

    // When pairedPcStore == null (legacy/unit-test constructor), ADB polling stays active by default.
    private val consumerDirectManaged: Boolean = pairedPcStore != null

    val state = screen.asStateFlow()

    init {
        viewModelScope.launch {
            preferences.selections.collect { selection ->
                val resolvedTransport = userSelectedTransport ?: selection.transport
                if (selection.transport == userSelectedTransport) {
                    userSelectedTransport = null
                }
                screen.update {
                    it.copy(
                        setupTransport = resolvedTransport,
                        themePreference = selection.theme,
                        includeAudio = selection.includeAudio,
                        allowUsbNetworkFallback = selection.allowUsbNetworkFallback,
                        advancedAdbMode = selection.advancedAdbMode,
                        selectedPcId = selection.selectedPcId,
                    )
                }
                if (consumerDirectManaged) {
                    retryRequest.update { it + 1 }
                }
            }
        }
        if (wifiFlow != null) {
            viewModelScope.launch {
                wifiFlow.collect { link ->
                    screen.update { current ->
                        // During direct streaming ScreenShareService rebuilds full controls from the bound network;
                        // in ADB mode re-gate existing controls immediately so degraded links cannot stay stale.
                        val updatedControls = if (!current.directActive && current.controls?.wifi != null) {
                            current.controls.withUpdatedWifi(link)
                        } else {
                            current.controls
                        }
                        current.copy(liveWifi = link, controls = updatedControls)
                    }
                }
            }
        }
        if (pairedPcStore != null) {
            viewModelScope.launch {
                pairedPcStore.pairedPcs.collect { pcs ->
                    screen.update { current ->
                        val validSelected = current.selectedPcId?.takeIf { id -> pcs.any { it.pcId == id } }
                            ?: pcs.firstOrNull()?.pcId
                        current.copy(pairedPcs = pcs, selectedPcId = validSelected)
                    }
                }
            }
        }
        if (directSessionFlow != null) {
            viewModelScope.launch {
                directSessionFlow.collect { snap ->
                    applyDirectSnapshot(snap)
                }
            }
        }
    }

    fun setLocalNetworkDenied(denied: Boolean) {
        screen.update { it.copy(localNetworkDenied = denied) }
    }

    fun reportPairingError(message: String) {
        screen.update { it.copy(pairingState = PairingUiState.Error(message)) }
    }

    fun onAction(action: XiaScreenAction) {
        when (action) {
            is XiaScreenAction.SelectTransport -> {
                userSelectedTransport = action.transport
                directCheckJob?.cancel()
                directCheckJob = null
                screen.update { current ->
                    val resetIdle = consumerDirectManaged && !current.directActive && !current.advancedAdbMode
                    current.copy(
                        setupTransport = action.transport,
                        isChecking = if (resetIdle) false else current.isChecking,
                        connectionState = if (resetIdle) ConnectionState.UNAVAILABLE else current.connectionState,
                        observedTransport = if (resetIdle) null else current.observedTransport,
                        issue = if (resetIdle) null else current.issue,
                        directStatusDetail = null,
                        localNetworkDenied = false,
                        pairingState = if (current.pairingState is PairingUiState.Error) {
                            PairingUiState.Idle
                        } else {
                            current.pairingState
                        },
                    )
                }
                savePreference { preferences.setTransport(action.transport) }
            }
            is XiaScreenAction.ChangeStream -> changeStream(action.selection)
            is XiaScreenAction.SelectTheme -> savePreference { preferences.setTheme(action.theme) }
            is XiaScreenAction.PairWithInvitation -> startPairing(action.invitation, action.remember, action.route)
            XiaScreenAction.CancelPairing -> {
                pairingJob?.cancel()
                pairingJob = null
                screen.update { it.copy(pairingState = PairingUiState.Idle) }
            }
            is XiaScreenAction.SelectPairedPc -> {
                screen.update { it.copy(selectedPcId = action.pcId, directStatusDetail = null) }
                savePreference { preferences.setSelectedPcId(action.pcId) }
            }
            is XiaScreenAction.ForgetPc -> {
                viewModelScope.launch {
                    val activePeer = directSessionFlow?.value?.peer
                    if (activePeer?.pcId == action.pcId) {
                        stopDirectShare()
                    }
                    pairedPcStore?.forget(action.pcId)
                }
            }
            XiaScreenAction.ForgetAllPcs -> {
                viewModelScope.launch {
                    if (screen.value.directActive) {
                        stopDirectShare()
                    }
                    pairedPcStore?.forgetAll()
                    preferences.setSelectedPcId(null)
                }
            }
            is XiaScreenAction.SetIncludeAudio -> {
                screen.update { it.copy(includeAudio = action.enabled) }
                savePreference { preferences.setIncludeAudio(action.enabled) }
            }
            is XiaScreenAction.SetUsbNetworkFallback -> {
                screen.update { it.copy(allowUsbNetworkFallback = action.enabled) }
                savePreference { preferences.setAllowUsbNetworkFallback(action.enabled) }
            }
            is XiaScreenAction.SetAdvancedAdbMode -> {
                directCheckJob?.cancel()
                directCheckJob = null
                screen.update {
                    it.copy(
                        advancedAdbMode = action.enabled,
                        isChecking = false,
                        issue = null,
                        directStatusDetail = null,
                    )
                }
                savePreference { preferences.setAdvancedAdbMode(action.enabled) }
            }
            XiaScreenAction.StopDirectShare -> stopDirectShare()
            XiaScreenAction.Retry -> {
                if (screen.value.directActive) {
                    return
                }
                disconnectJob?.cancel()
                disconnectJob = null
                disconnectingSessionId = null
                disconnectedSessionId = null
                pendingSessionChangedFor = null

                if (consumerDirectManaged && !screen.value.advancedAdbMode) {
                    runDirectReachabilityCheck()
                    return
                }

                screen.update {
                    it.copy(
                        isChecking = true,
                        isDisconnecting = false,
                        disconnectError = null,
                        disconnectedByUser = false,
                        disconnectedTransport = null,
                    )
                }
                retryRequest.update { it + 1 }
            }
            XiaScreenAction.Disconnect -> {
                if (screen.value.directActive) {
                    stopDirectShare()
                } else {
                    requestDisconnect()
                }
            }
        }
    }

    private fun runDirectReachabilityCheck() {
        val store = pairedPcStore ?: return
        val current = screen.value
        val transport = current.setupTransport
        val peer = current.selectedPc
        val allowUsbNet = current.allowUsbNetworkFallback

        directCheckJob?.cancel()
        screen.update {
            it.copy(
                isChecking = true,
                connectionState = ConnectionState.UNAVAILABLE,
                observedTransport = null,
                issue = null,
                directStatusDetail = null,
                isDisconnecting = false,
                disconnectError = null,
                disconnectedByUser = false,
                disconnectedTransport = null,
            )
        }
        directCheckJob = viewModelScope.launch {
            val deviceId = store.getOrCreateDeviceId()
            val outcome = directReachabilityChecker?.check(transport, peer, deviceId, allowUsbNet)
                ?: DirectCheckOutcome.Failed(
                    ConnectionIssue.UNREACHABLE,
                    "Pair your PC first using QR code or manual code.",
                )
            currentCoroutineContext().ensureActive()
            if (screen.value.directActive || screen.value.advancedAdbMode) return@launch
            when (outcome) {
                is DirectCheckOutcome.Ready -> screen.update {
                    it.copy(
                        isChecking = false,
                        connectionState = ConnectionState.IDLE,
                        observedTransport = outcome.transport,
                        issue = null,
                        directStatusDetail = outcome.detail,
                    )
                }
                is DirectCheckOutcome.Failed -> screen.update {
                    it.copy(
                        isChecking = false,
                        connectionState = ConnectionState.UNAVAILABLE,
                        observedTransport = null,
                        issue = outcome.issue,
                        directStatusDetail = outcome.detail,
                    )
                }
            }
        }
    }

    private fun stopDirectShare() {
        val transport = screen.value.observedTransport ?: screen.value.setupTransport
        pairedPcStore?.clearSessionOnly()
        directStopper?.invoke()
        screen.update {
            it.copy(
                directActive = false,
                connectionState = ConnectionState.IDLE,
                observedTransport = null,
                metrics = null,
                controls = null,
                updating = false,
                updateFailed = false,
                disconnectedByUser = true,
                disconnectedTransport = transport,
            )
        }
    }

    private fun startPairing(invitation: PairingInvitation, remember: Boolean, explicitRoute: DirectRoute?) {
        val store = pairedPcStore ?: return
        val runner = pairRunner ?: run {
            screen.update { it.copy(pairingState = PairingUiState.Error("Pairing transport unavailable")) }
            return
        }
        val route = explicitRoute ?: if (screen.value.setupTransport == SetupTransport.WIFI) {
            DirectRoute.WIFI
        } else {
            DirectRoute.USB_AOA
        }

        pairingJob?.cancel()
        screen.update {
            it.copy(
                pairingState = PairingUiState.Connecting(invitation.pcName),
                localNetworkDenied = false,
                directStatusDetail = null,
            )
        }
        pairingJob = viewModelScope.launch {
            val deviceId = store.getOrCreateDeviceId()
            val deviceName = runCatching { Build.MODEL }.getOrNull().orEmpty().ifBlank { "Android Phone" }
            val outcome = runner.pair(invitation, route, deviceId, deviceName, remember) { code ->
                screen.update { it.copy(pairingState = PairingUiState.ConfirmCode(invitation.pcName, code)) }
            }
            currentCoroutineContext().ensureActive()
            when (outcome) {
                is PairOutcome.Paired -> {
                    store.save(outcome.pc)
                    preferences.setSelectedPcId(outcome.pc.pcId)
                    screen.update {
                        it.copy(
                            pairingState = PairingUiState.Idle,
                            selectedPcId = outcome.pc.pcId,
                            directStatusDetail = null,
                        )
                    }
                }
                is PairOutcome.Failed -> {
                    screen.update { it.copy(pairingState = PairingUiState.Error(outcome.reason)) }
                }
            }
        }
    }

    private fun applyDirectSnapshot(snap: DirectSessionSnapshot) {
        if (!snap.active) {
            if (screen.value.directActive) {
                pairedPcStore?.clearSessionOnly()
                screen.update {
                    it.copy(
                        directActive = false,
                        directRoute = null,
                        directStatusDetail = snap.statusDetail,
                        connectionState = ConnectionState.IDLE,
                        observedTransport = null,
                        metrics = null,
                        controls = null,
                        updating = false,
                        updateFailed = false,
                        issue = snap.issue,
                    )
                }
            } else if (snap.statusDetail != null) {
                screen.update { it.copy(directStatusDetail = snap.statusDetail) }
            }
            return
        }

        directCheckJob?.cancel()
        directCheckJob = null
        screen.update {
            it.copy(
                directActive = true,
                directRoute = snap.route,
                directStatusDetail = snap.statusDetail,
                connectionState = snap.state,
                observedTransport = snap.transport,
                issue = snap.issue,
                isChecking = false,
                metrics = snap.metrics,
                controls = snap.controls,
                updating = snap.updating,
                updateFailed = snap.updateFailed,
                disconnectedByUser = false,
                disconnectError = null,
            )
        }
    }

    private fun changeStream(selection: StreamSelection) {
        val current = screen.value
        val controls = current.controls ?: return
        if (current.connectionState != ConnectionState.STREAMING || current.updating ||
            current.isDisconnecting || current.isChecking || selection == controls.selected
        ) return

        // Recheck live Wi-Fi link right at submission time to prevent stale-state bypasses.
        val freshWifi = if (controls.wifi != null) wifiReader?.read() ?: current.liveWifi else null
        if (!controls.allowsWithFreshLink(selection, freshWifi)) {
            screen.update {
                it.copy(
                    liveWifi = freshWifi ?: it.liveWifi,
                    controls = if (freshWifi != null) controls.withUpdatedWifi(freshWifi) else controls,
                    updateFailed = true,
                )
            }
            return
        }

        if (current.directActive) {
            val accepted = directControlApplier?.invoke(selection) ?: false
            if (!accepted) {
                screen.update { it.copy(updateFailed = true) }
            }
            return
        }

        val sessionId = activeSessionId ?: return
        screen.update { it.copy(updating = true, updateFailed = false) }
        failedUpdateSession = null
        updateJob = viewModelScope.launch {
            val result = controlSource.update(sessionId, selection)
            currentCoroutineContext().ensureActive()
            if (result != UpdateResult.ACCEPTED) failedUpdateSession = sessionId
            // Cancel older polls. Only a fresh status can confirm the active settings.
            retryRequest.update { it + 1 }
        }
    }

    private fun requestDisconnect() {
        val current = screen.value
        val targetSessionId = activeSessionId
        if (current.updating || current.isDisconnecting || disconnectJob?.isActive == true) {
            return
        }
        if (current.connectionState != ConnectionState.STREAMING || targetSessionId.isNullOrBlank()) {
            return
        }

        val targetTransport = current.observedTransport
        disconnectingSessionId = targetSessionId
        pendingSessionChangedFor = null
        screen.update { it.copy(isDisconnecting = true, disconnectError = null) }

        disconnectJob = viewModelScope.launch {
            val result = disconnectSource.disconnect(targetSessionId)
            if (disconnectingSessionId != targetSessionId) {
                return@launch
            }
            disconnectingSessionId = null
            disconnectJob = null

            when (result) {
                DisconnectResult.Disconnected -> {
                    disconnectedSessionId = targetSessionId
                    activeSessionId = null
                    monitor.reset()
                    screen.update {
                        it.copy(
                            connectionState = ConnectionState.IDLE,
                            issue = null,
                            isChecking = false,
                            observedTransport = null,
                            metrics = null,
                            controls = null,
                            updating = false,
                            updateFailed = false,
                            isDisconnecting = false,
                            disconnectError = null,
                            disconnectedByUser = true,
                            disconnectedTransport = targetTransport ?: it.setupTransport,
                        )
                    }
                }
                DisconnectResult.NotActive -> {
                    pendingSessionChangedFor = targetSessionId
                    screen.update { it.copy(isDisconnecting = false, disconnectError = null) }
                    retryRequest.update { it + 1 }
                }
                DisconnectResult.Unsupported -> {
                    screen.update {
                        it.copy(
                            isDisconnecting = false,
                            disconnectError = if (it.connectionState == ConnectionState.STREAMING) {
                                DisconnectError.UNSUPPORTED
                            } else {
                                null
                            },
                        )
                    }
                }
                is DisconnectResult.Failed -> {
                    val error = when (result.issue) {
                        ConnectionIssue.TIMEOUT -> DisconnectError.TIMEOUT
                        ConnectionIssue.UNREACHABLE -> DisconnectError.UNREACHABLE
                        ConnectionIssue.INVALID_RESPONSE -> DisconnectError.INVALID_RESPONSE
                    }
                    screen.update {
                        it.copy(
                            isDisconnecting = false,
                            disconnectError = if (it.connectionState == ConnectionState.STREAMING) {
                                error
                            } else {
                                null
                            },
                        )
                    }
                }
            }
        }
    }

    // Called once while the activity is STARTED, and cancelled when it is stopped.
    suspend fun monitorConnection() {
        monitor = ConnectionMonitor()
        try {
            retryRequest.collectLatest { request ->
                while (true) {
                    if (screen.value.directActive || (consumerDirectManaged && !screen.value.advancedAdbMode)) {
                        // In default consumer no-ADB mode, refresh local Wi-Fi telemetry without polling ADB loopback.
                        wifiReader?.read()?.let { fresh ->
                            screen.update { it.copy(liveWifi = fresh) }
                        }
                        delay(POLL_INTERVAL_MILLIS)
                        continue
                    }
                    val started = elapsedMillis()
                    val read = statusSource.read()
                    currentCoroutineContext().ensureActive()
                    if (retryRequest.value != request) return@collectLatest
                    val finished = elapsedMillis()
                    handleStatusRead(read, finished)
                    delay((POLL_INTERVAL_MILLIS - (finished - started)).coerceAtLeast(0))
                }
            }
        } finally {
            updateJob?.cancel()
            updateJob = null
            directCheckJob?.cancel()
            directCheckJob = null
            failedUpdateSession = null
            disconnectJob?.cancel()
            disconnectJob = null
            disconnectingSessionId = null
            activeSessionId = null
            pendingSessionChangedFor = null
            monitor.reset()
            val current = screen.value
            if (!current.directActive) {
                if (current.disconnectedByUser) {
                    publishStatus(
                        CompanionUiState(
                            connectionState = ConnectionState.IDLE,
                            disconnectedByUser = true,
                            disconnectedTransport = current.disconnectedTransport,
                        ),
                    )
                } else {
                    disconnectedSessionId = null
                    publishStatus(CompanionUiState())
                }
            }
        }
    }

    private fun handleStatusRead(read: StatusRead, millis: Long) {
        if (screen.value.directActive) return
        // Reads started before a control response may still describe the previous stream.
        if (disconnectingSessionId != null || updateJob?.isActive == true) {
            return
        }

        val current = screen.value
        if (current.disconnectedByUser) {
            if (read is StatusRead.Received) {
                val status = read.status
                val isNewLiveSession = status.state == ConnectionState.STREAMING &&
                    status.videoFrames > 0L &&
                    status.sessionId.isNotBlank() &&
                    status.sessionId != disconnectedSessionId
                if (isNewLiveSession) {
                    disconnectedSessionId = null
                    val next = monitor.update(read, millis)
                    activeSessionId = monitor.currentSessionId
                    publishStatus(next)
                }
            }
            return
        }

        // Ignore a late poll carrying the already-disconnected session ID.
        if (read is StatusRead.Received &&
            disconnectedSessionId != null &&
            read.status.sessionId == disconnectedSessionId &&
            read.status.state == ConnectionState.STREAMING
        ) {
            return
        }

        val previousSessionId = activeSessionId
        val next = monitor.update(read, millis)
        val newSessionId = monitor.currentSessionId
        activeSessionId = newSessionId

        val sessionChangedNotice = pendingSessionChangedFor?.let { staleId ->
            pendingSessionChangedFor = null
            if (next.connectionState == ConnectionState.STREAMING &&
                newSessionId != null &&
                newSessionId != staleId
            ) {
                DisconnectError.SESSION_CHANGED
            } else {
                null
            }
        }

        val retainedError = when {
            sessionChangedNotice != null -> sessionChangedNotice
            next.connectionState == ConnectionState.STREAMING && newSessionId == previousSessionId ->
                current.disconnectError
            else -> null
        }

        if (failedUpdateSession != newSessionId) failedUpdateSession = null
        publishStatus(next.copy(
            disconnectError = retainedError,
            updateFailed = next.updateFailed || failedUpdateSession != null,
        ))
    }

    private fun publishStatus(status: CompanionUiState) {
        screen.update {
            status.copy(
                setupTransport = it.setupTransport,
                themePreference = it.themePreference,
                liveWifi = it.liveWifi,
                pairedPcs = it.pairedPcs,
                selectedPcId = it.selectedPcId,
                pairingState = it.pairingState,
                includeAudio = it.includeAudio,
                allowUsbNetworkFallback = it.allowUsbNetworkFallback,
                advancedAdbMode = it.advancedAdbMode,
                directActive = it.directActive,
                directRoute = it.directRoute,
                directStatusDetail = it.directStatusDetail,
                localNetworkDenied = it.localNetworkDenied,
            )
        }
    }

    private fun savePreference(write: suspend () -> Unit) {
        viewModelScope.launch {
            try {
                write()
            } catch (_: IOException) {
                // DataStore retains the last successfully written preferences.
            }
        }
    }

    private companion object {
        const val POLL_INTERVAL_MILLIS = 1_000L
    }
}
