package works.dreamteam.xiascreen

import works.dreamteam.xiascreen.direct.DirectRoute
import works.dreamteam.xiascreen.direct.PairedPc
import works.dreamteam.xiascreen.direct.PairingInvitation

enum class SetupTransport { USB, WIFI }

enum class ThemePreference { SYSTEM, LIGHT, DARK }

enum class ConnectionState { UNAVAILABLE, IDLE, CONNECTING, STREAMING, RECONNECTING, ERROR }

enum class ConnectionIssue { UNREACHABLE, TIMEOUT, INVALID_RESPONSE }

enum class DisconnectError { UNSUPPORTED, UNREACHABLE, TIMEOUT, INVALID_RESPONSE, SESSION_CHANGED }

sealed interface PairingUiState {
    data object Idle : PairingUiState
    data class Connecting(val pcName: String) : PairingUiState
    data class ConfirmCode(val pcName: String, val verifyCode: String) : PairingUiState
    data class Error(val message: String) : PairingUiState
}

data class FpsSample(val elapsedRealtimeMillis: Long, val fps: Double)

data class StreamMetrics(
    val width: Int?,
    val height: Int?,
    val incomingFps: Double?,
    val fpsHistory: List<FpsSample>,
    val videoCodec: String?,
    val audioCodec: String?,
    val videoFrames: Long,
    val videoBytes: Long,
    val audioPackets: Long,
    val audioBytes: Long,
    val clients: Int,
)

data class CompanionUiState(
    val setupTransport: SetupTransport = SetupTransport.USB,
    val themePreference: ThemePreference = ThemePreference.SYSTEM,
    val connectionState: ConnectionState = ConnectionState.UNAVAILABLE,
    val issue: ConnectionIssue? = null,
    val isChecking: Boolean = false,
    val observedTransport: SetupTransport? = null,
    val metrics: StreamMetrics? = null,
    val controls: StreamControls? = null,
    val updating: Boolean = false,
    val updateFailed: Boolean = false,
    val isDisconnecting: Boolean = false,
    val disconnectError: DisconnectError? = null,
    val disconnectedByUser: Boolean = false,
    val disconnectedTransport: SetupTransport? = null,
    val liveWifi: WifiLink = WifiLink(),
    val pairedPcs: List<PairedPc> = emptyList(),
    val selectedPcId: String? = null,
    val pairingState: PairingUiState = PairingUiState.Idle,
    val includeAudio: Boolean = true,
    val allowUsbNetworkFallback: Boolean = false,
    val advancedAdbMode: Boolean = false,
    val directActive: Boolean = false,
    val directRoute: DirectRoute? = null,
    val directStatusDetail: String? = null,
    val localNetworkDenied: Boolean = false,
) {
    val selectedPc: PairedPc?
        get() = pairedPcs.firstOrNull { it.pcId == selectedPcId } ?: pairedPcs.firstOrNull()
}

sealed interface XiaScreenAction {
    data class SelectTransport(val transport: SetupTransport) : XiaScreenAction
    data class SelectTheme(val theme: ThemePreference) : XiaScreenAction
    data class ChangeStream(val selection: StreamSelection) : XiaScreenAction
    data object Retry : XiaScreenAction
    data object Disconnect : XiaScreenAction
    data class PairWithInvitation(
        val invitation: PairingInvitation,
        val remember: Boolean,
        val route: DirectRoute? = null,
    ) : XiaScreenAction
    data object CancelPairing : XiaScreenAction
    data class SelectPairedPc(val pcId: String) : XiaScreenAction
    data class ForgetPc(val pcId: String) : XiaScreenAction
    data object ForgetAllPcs : XiaScreenAction
    data class SetIncludeAudio(val enabled: Boolean) : XiaScreenAction
    data class SetUsbNetworkFallback(val enabled: Boolean) : XiaScreenAction
    data class SetAdvancedAdbMode(val enabled: Boolean) : XiaScreenAction
    data object StopDirectShare : XiaScreenAction
}
