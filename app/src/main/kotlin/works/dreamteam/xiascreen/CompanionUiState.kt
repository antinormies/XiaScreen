package works.dreamteam.xiascreen

enum class SetupTransport { USB, WIFI }

enum class ThemePreference { SYSTEM, LIGHT, DARK }

enum class ConnectionState { UNAVAILABLE, IDLE, CONNECTING, STREAMING, RECONNECTING, ERROR }

enum class ConnectionIssue { UNREACHABLE, TIMEOUT, INVALID_RESPONSE }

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
)

sealed interface XiaScreenAction {
    data class SelectTransport(val transport: SetupTransport) : XiaScreenAction
    data class SelectTheme(val theme: ThemePreference) : XiaScreenAction
    data object Retry : XiaScreenAction
}
