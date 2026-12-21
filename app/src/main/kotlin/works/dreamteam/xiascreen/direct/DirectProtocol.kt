package works.dreamteam.xiascreen.direct

import java.io.DataInputStream
import java.io.EOFException
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.net.URLDecoder
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.security.MessageDigest
import java.util.Locale

internal const val DIRECT_PROTOCOL_VERSION: Byte = 1
internal const val DIRECT_FRAME_HEADER_BYTES = 8
internal const val DIRECT_MAX_CONTROL_BYTES = 64 * 1024
internal const val DIRECT_MAX_MEDIA_BYTES = 16 * 1024 * 1024

internal const val DIRECT_TYPE_CONTROL_JSON: Byte = 0x01
internal const val DIRECT_TYPE_VIDEO_CONFIG: Byte = 0x02
internal const val DIRECT_TYPE_VIDEO_PACKET: Byte = 0x03
internal const val DIRECT_TYPE_AUDIO_CONFIG: Byte = 0x04
internal const val DIRECT_TYPE_AUDIO_PACKET: Byte = 0x05

internal const val DIRECT_FLAG_KEYFRAME: Short = 1

internal const val CODEC_FOURCC_DISABLED: Int = 0x00000000
internal const val CODEC_FOURCC_H264: Int = 0x68323634
internal const val CODEC_FOURCC_H265: Int = 0x68323635
internal const val CODEC_FOURCC_OPUS: Int = 0x6F707573

enum class DirectRoute(val wireName: String) {
    WIFI("wifi"),
    USB_AOA("usb_aoa"),
    USB_NET("usb_net"),
}

data class PairingInvitation(
    val host: String,
    val port: Int,
    val certSha256Hex: String,
    val token: String,
    val pcName: String,
) {
    val shortFingerprint: String get() = formatShortFingerprint(certSha256Hex)
}

internal data class DirectFrame(
    val type: Byte,
    val flags: Short,
    val payload: ByteArray,
)

internal fun isValidSha256Hex(value: String): Boolean =
    value.length == 64 && value.all { ch -> ch in '0'..'9' || ch in 'a'..'f' || ch in 'A'..'F' }

internal fun hexToBytes(hex: String): ByteArray {
    require(hex.length % 2 == 0)
    return ByteArray(hex.length / 2) { i ->
        val hi = Character.digit(hex[i * 2], 16)
        val lo = Character.digit(hex[i * 2 + 1], 16)
        require(hi >= 0 && lo >= 0) { "Invalid hex character" }
        ((hi shl 4) or lo).toByte()
    }
}

internal fun bytesToLowerHex(bytes: ByteArray): String {
    val hexChars = "0123456789abcdef"
    val out = CharArray(bytes.size * 2)
    for (i in bytes.indices) {
        val v = bytes[i].toInt() and 0xFF
        out[i * 2] = hexChars[v ushr 4]
        out[i * 2 + 1] = hexChars[v and 0x0F]
    }
    return String(out)
}

internal fun formatShortFingerprint(sha256Hex: String): String {
    val upper = sha256Hex.take(16).uppercase(Locale.US)
    return upper.chunked(4).joinToString("-")
}

// Deterministic 6-digit mutual SAS code matching C++ compute_verify_code() byte-for-byte.
internal fun computeVerifyCode(
    pcCertSha256Hex: String,
    deviceId: String,
    clientNonce: String,
    inviteToken: String,
): String {
    val loweredFp = pcCertSha256Hex.lowercase(Locale.US)
    val input = "xiascreen-sas-v1:$loweredFp:$deviceId:$clientNonce:$inviteToken"
    val digest = MessageDigest.getInstance("SHA-256").digest(input.toByteArray(Charsets.UTF_8))
    val value = ((digest[0].toLong() and 0xFFL) shl 24) or
        ((digest[1].toLong() and 0xFFL) shl 16) or
        ((digest[2].toLong() and 0xFFL) shl 8) or
        (digest[3].toLong() and 0xFFL)
    val code = (value and 0xFFFFFFFFL) % 1_000_000L
    return String.format(Locale.US, "%03d-%03d", code / 1_000L, code % 1_000L)
}

internal fun parsePairingUri(raw: String): PairingInvitation? {
    val trimmed = raw.trim()
    val prefix = "xiascreen://pair/v1?"
    if (!trimmed.startsWith(prefix)) return null
    val query = trimmed.removePrefix(prefix)
    val params = mutableMapOf<String, String>()
    for (pair in query.split('&')) {
        val eq = pair.indexOf('=')
        if (eq <= 0) continue
        val key = pair.substring(0, eq)
        val rawVal = pair.substring(eq + 1)
        val decoded = runCatching { URLDecoder.decode(rawVal, "UTF-8") }.getOrNull() ?: return null
        params[key] = decoded
    }
    val host = params["h"]?.trim().orEmpty()
    val port = params["p"]?.toIntOrNull() ?: return null
    val fp = params["fp"]?.trim()?.lowercase(Locale.US).orEmpty()
    val token = params["t"]?.trim().orEmpty()
    val pcName = params["n"]?.trim()?.take(64).orEmpty().ifEmpty { "XiaScreen PC" }

    if (host.isEmpty() || host.length > 253 || host.any { it <= ' ' || it == '\u007F' }) return null
    if (port !in 1..65535) return null
    if (!isValidSha256Hex(fp)) return null
    if (token.length < 8 || token.length > 128 || token.any { it <= ' ' }) return null

    return PairingInvitation(
        host = host,
        port = port,
        certSha256Hex = fp,
        token = token,
        pcName = pcName,
    )
}

internal fun writeDirectFrame(
    output: OutputStream,
    type: Byte,
    flags: Short,
    payload: ByteArray,
    offset: Int = 0,
    length: Int = payload.size,
) {
    val header = ByteBuffer.allocate(DIRECT_FRAME_HEADER_BYTES).order(ByteOrder.BIG_ENDIAN)
        .put(DIRECT_PROTOCOL_VERSION)
        .put(type)
        .putShort(flags)
        .putInt(length)
        .array()
    output.write(header)
    if (length > 0) {
        output.write(payload, offset, length)
    }
    output.flush()
}

internal fun writeControlJson(output: OutputStream, json: String) {
    val bytes = json.toByteArray(Charsets.UTF_8)
    require(bytes.size <= DIRECT_MAX_CONTROL_BYTES) { "Control payload exceeds limit" }
    writeDirectFrame(output, DIRECT_TYPE_CONTROL_JSON, 0, bytes)
}

internal fun writeVideoConfig(
    output: OutputStream,
    codecFourCc: Int,
    width: Int,
    height: Int,
    csd: ByteArray,
) {
    val buf = ByteBuffer.allocate(12 + csd.size).order(ByteOrder.BIG_ENDIAN)
        .putInt(codecFourCc)
        .putInt(width)
        .putInt(height)
        .put(csd)
        .array()
    writeDirectFrame(output, DIRECT_TYPE_VIDEO_CONFIG, 0, buf)
}

internal fun writeVideoPacket(
    output: OutputStream,
    ptsUs: Long,
    isKeyframe: Boolean,
    data: ByteArray,
    offset: Int = 0,
    length: Int = data.size,
) {
    val buf = ByteBuffer.allocate(8 + length).order(ByteOrder.BIG_ENDIAN)
        .putLong(ptsUs)
        .put(data, offset, length)
        .array()
    val flags: Short = if (isKeyframe) DIRECT_FLAG_KEYFRAME else 0
    writeDirectFrame(output, DIRECT_TYPE_VIDEO_PACKET, flags, buf)
}

internal fun writeAudioConfig(output: OutputStream, codecFourCc: Int, csd: ByteArray) {
    val buf = ByteBuffer.allocate(4 + csd.size).order(ByteOrder.BIG_ENDIAN)
        .putInt(codecFourCc)
        .put(csd)
        .array()
    writeDirectFrame(output, DIRECT_TYPE_AUDIO_CONFIG, 0, buf)
}

internal fun writeAudioPacket(
    output: OutputStream,
    ptsUs: Long,
    data: ByteArray,
    offset: Int = 0,
    length: Int = data.size,
) {
    val buf = ByteBuffer.allocate(8 + length).order(ByteOrder.BIG_ENDIAN)
        .putLong(ptsUs)
        .put(data, offset, length)
        .array()
    writeDirectFrame(output, DIRECT_TYPE_AUDIO_PACKET, 0, buf)
}

internal fun readDirectFrame(input: InputStream): DirectFrame? {
    val dis = DataInputStream(input)
    val header = ByteArray(DIRECT_FRAME_HEADER_BYTES)
    try {
        dis.readFully(header)
    } catch (_: EOFException) {
        return null
    }
    val bb = ByteBuffer.wrap(header).order(ByteOrder.BIG_ENDIAN)
    val version = bb.get()
    val type = bb.get()
    val flags = bb.short
    val length = bb.int
    if (version != DIRECT_PROTOCOL_VERSION) {
        throw IOException("Unsupported direct protocol version: $version")
    }
    val maxLen = if (type == DIRECT_TYPE_CONTROL_JSON) DIRECT_MAX_CONTROL_BYTES else DIRECT_MAX_MEDIA_BYTES
    if (length < 0 || length > maxLen) {
        throw IOException("Direct frame length out of bounds: $length")
    }
    val payload = ByteArray(length)
    if (length > 0) {
        dis.readFully(payload)
    }
    return DirectFrame(type, flags, payload)
}
