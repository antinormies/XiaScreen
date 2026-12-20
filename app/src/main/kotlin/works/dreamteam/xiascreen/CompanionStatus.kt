package works.dreamteam.xiascreen

import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.longOrNull

internal const val XIASCREEN_APP_ID = "works.dreamteam.xiascreen"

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
)

internal sealed interface StatusRead {
    data class Received(val status: CompanionStatus) : StatusRead
    data class Failed(val issue: ConnectionIssue) : StatusRead
}

internal fun interface CompanionStatusSource {
    suspend fun read(): StatusRead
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
    )
}

private fun JsonObject.requiredString(key: String): String {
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

private fun JsonObject.requiredInt(key: String): Int {
    val value = requiredCounter(key)
    require(value <= Int.MAX_VALUE)
    return value.toInt()
}
