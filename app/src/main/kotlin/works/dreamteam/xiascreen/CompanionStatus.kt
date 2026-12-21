package works.dreamteam.xiascreen

import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.longOrNull

internal const val XIASCREEN_APP_ID = "works.dreamteam.xiascreen"
internal const val XIASCREEN_SESSION_HEADER = "X-XiaScreen-Session"
internal const val MAX_SESSION_ID_LENGTH = 128

internal fun isValidSessionId(sessionId: String): Boolean =
    sessionId.isNotEmpty() &&
        sessionId.length <= MAX_SESSION_ID_LENGTH &&
        sessionId.all { ch -> ch.code in 0x21..0x7E }

internal data class CompanionStatus(
    val sessionId: String,
    val state: ConnectionState,
    val transport: SetupTransport?,
    val width: Int,
    val height: Int,
    val videoCodec: String?,
    val audioCodec: String?,
    val videoFrames: Long,
    val videoBytes: Long,
    val audioPackets: Long,
    val audioBytes: Long,
    val clients: Int,
    val controls: StreamControls? = null,
)

internal sealed interface StatusRead {
    data class Received(val status: CompanionStatus) : StatusRead
    data class Failed(val issue: ConnectionIssue) : StatusRead
}

internal fun interface CompanionStatusSource {
    suspend fun read(): StatusRead
}

internal sealed interface DisconnectResult {
    data object Disconnected : DisconnectResult
    data object NotActive : DisconnectResult
    data object Unsupported : DisconnectResult
    data class Failed(val issue: ConnectionIssue) : DisconnectResult
}

internal fun interface CompanionDisconnectSource {
    suspend fun disconnect(sessionId: String): DisconnectResult
}

internal fun parseDisconnectResponse(payload: String) {
    val json = Json.parseToJsonElement(payload) as? JsonObject
        ?: throw IllegalArgumentException("Expected a disconnect response object")
    require(json.requiredBoolean("ok"))
    require(json.requiredBoolean("disconnected"))
}

internal fun parseCompanionStatus(payload: String): CompanionStatus {
    val json = Json.parseToJsonElement(payload) as? JsonObject
        ?: throw IllegalArgumentException("Expected a status object")
    require(json.requiredString("appId") == XIASCREEN_APP_ID)

    val state = when (json.requiredString("state")) {
        "idle" -> ConnectionState.IDLE
        "connecting" -> ConnectionState.CONNECTING
        "streaming" -> ConnectionState.STREAMING
        "reconnecting" -> ConnectionState.RECONNECTING
        else -> throw IllegalArgumentException("Unknown connection state")
    }
    val transport = when (json.requiredString("transport")) {
        "" -> null
        "usb" -> SetupTransport.USB
        "wifi" -> SetupTransport.WIFI
        else -> throw IllegalArgumentException("Unknown transport")
    }
    val sessionId = json.requiredString("sessionId")
    require(sessionId.isEmpty() || isValidSessionId(sessionId))
    require(state != ConnectionState.STREAMING || sessionId.isNotBlank())

    return CompanionStatus(
        sessionId = sessionId,
        state = state,
        transport = transport,
        width = json.requiredInt("width"),
        height = json.requiredInt("height"),
        videoCodec = json.requiredString("videoCodec").takeIf { it == "h264" || it == "h265" },
        audioCodec = json.requiredString("audioCodec").takeIf { it == "opus" || it == "disabled" },
        videoFrames = json.requiredCounter("videoFrames"),
        videoBytes = json.requiredCounter("videoBytes"),
        audioPackets = json.requiredCounter("audioPackets"),
        audioBytes = json.requiredCounter("audioBytes"),
        clients = json.requiredInt("clients"),
        // Older bridges have no controls. Invalid optional controls must not break diagnostics.
        controls = (json["controls"] as? JsonObject)?.let {
            runCatching { it.parseControls(transport) }.getOrNull()
        },
    )
}

internal fun JsonObject.requiredString(key: String): String {
    val value = this[key] as? JsonPrimitive
    require(value != null && value.isString)
    return value.content
}

private fun JsonObject.requiredCounter(key: String): Long {
    val primitive = this[key] as? JsonPrimitive
    val number = primitive?.takeUnless { it.isString }?.longOrNull
    require(number != null && number >= 0)
    return number
}

internal fun JsonObject.requiredBoolean(key: String): Boolean {
    val primitive = this[key] as? JsonPrimitive
    val value = primitive?.takeUnless { it.isString }?.booleanOrNull
    require(value != null)
    return value
}

internal fun JsonObject.requiredInt(key: String): Int {
    val value = requiredCounter(key)
    require(value <= Int.MAX_VALUE)
    return value.toInt()
}
