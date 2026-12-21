package works.dreamteam.xiascreen.direct

import android.hardware.usb.UsbAccessory
import android.hardware.usb.UsbManager
import android.net.Network
import java.io.Closeable
import java.io.IOException
import java.net.SocketTimeoutException
import java.security.SecureRandom
import java.util.concurrent.atomic.AtomicReference
import javax.net.SocketFactory
import javax.net.ssl.SSLException
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineDispatcher
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.awaitCancellation
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.longOrNull
import kotlinx.serialization.json.put
import works.dreamteam.xiascreen.ConnectionIssue

internal sealed interface PairOutcome {
    data class Paired(val pc: PairedPc) : PairOutcome
    data class Failed(val reason: String) : PairOutcome
}

internal sealed interface ProbeOutcome {
    data class Reachable(val pcName: String, val busy: Boolean) : ProbeOutcome
    data class Failed(val issue: ConnectionIssue, val reason: String) : ProbeOutcome
}

internal data class AuthenticatedDirectSession(
    val channel: TlsStreamChannel,
    val sessionId: String,
    val pcName: String,
    val preferredVideoCodec: String,
    val maxSizeCeiling: Int,
    val maxFpsCeiling: Int,
)

internal data class ReceiverStatsAck(
    val sessionId: String,
    val state: String,
    val width: Int = 0,
    val height: Int = 0,
    val videoFrames: Long,
    val videoBytes: Long,
    val audioPackets: Long,
    val audioBytes: Long,
    val clients: Int,
)

internal sealed interface ServerControlEvent {
    data class Stats(val ack: ReceiverStatsAck) : ServerControlEvent
    data object RequestKeyframe : ServerControlEvent
    data class Disconnect(val reason: String) : ServerControlEvent
    data class Pong(val tsUs: Long) : ServerControlEvent
}

internal object DirectClient {
    internal fun describeError(e: Throwable, fallback: String): String =
        e.message?.takeIf { it.isNotBlank() } ?: "${e.javaClass.simpleName}: $fallback"

    // Runs blocking network/USB I/O on ioDispatcher while immediately closing any tracked
    // in-flight socket/channel on coroutine cancellation (without waiting for blocking read/connect timeouts).
    private suspend fun <T> withCancellationClose(
        ioDispatcher: CoroutineDispatcher,
        block: suspend (track: (Closeable) -> Unit, untrack: () -> Unit, job: Job?) -> T,
    ): T = withContext(ioDispatcher) {
        val job = currentCoroutineContext()[Job]
        val tracked = AtomicReference<Closeable?>(null)
        val watcher = launch(Dispatchers.Unconfined) {
            try {
                awaitCancellation()
            } finally {
                runCatching { tracked.getAndSet(null)?.close() }
            }
        }
        try {
            block(
                { res ->
                    tracked.set(res)
                    if (job?.isCancelled == true) {
                        runCatching { tracked.getAndSet(null)?.close() }
                    }
                },
                { tracked.set(null) },
                job,
            )
        } finally {
            val remaining = tracked.getAndSet(null)
            watcher.cancel()
            runCatching { remaining?.close() }
        }
    }

    // Transport-agnostic pinned TLS 1.3 pairing protocol (works identically over Wi-Fi, USB AOA, and USB net).
    suspend fun pairOverChannel(
        channel: TlsStreamChannel,
        invitation: PairingInvitation,
        deviceId: String,
        deviceName: String,
        remember: Boolean,
        route: DirectRoute,
        onVerifyCodeReady: (String) -> Unit = {},
        ioDispatcher: CoroutineDispatcher = Dispatchers.IO,
    ): PairOutcome = withCancellationClose(ioDispatcher) { track, _, job ->
        track(channel)
        val nonceBytes = ByteArray(16).also { SecureRandom().nextBytes(it) }
        val clientNonce = bytesToLowerHex(nonceBytes)
        val expectedVerifyCode = computeVerifyCode(
            invitation.certSha256Hex,
            deviceId,
            clientNonce,
            invitation.token,
        )

        try {
            val requestJson = buildJsonObject {
                put("type", "pair_request")
                put("deviceId", deviceId)
                put("deviceName", deviceName)
                put("inviteToken", invitation.token)
                put("clientNonce", clientNonce)
                put("remember", remember)
            }.toString()
            synchronized(channel.writeLock) {
                writeControlJson(channel.output, requestJson)
            }

            val firstFrame = readDirectFrame(channel.input)
                ?: return@withCancellationClose PairOutcome.Failed("PC closed the pairing connection")
            if (firstFrame.type != DIRECT_TYPE_CONTROL_JSON) {
                return@withCancellationClose PairOutcome.Failed("Unexpected response from PC during pairing")
            }
            var obj = parseJsonObject(firstFrame.payload)
                ?: return@withCancellationClose PairOutcome.Failed("Malformed pairing response from PC")

            if (obj.str("type") == "pair_challenge") {
                val pcVerifyCode = obj.str("verifyCode").orEmpty()
                if (pcVerifyCode != expectedVerifyCode) {
                    return@withCancellationClose PairOutcome.Failed("Verification code mismatch — pairing aborted")
                }
                onVerifyCodeReady(expectedVerifyCode)

                val resultFrame = readDirectFrame(channel.input)
                    ?: return@withCancellationClose PairOutcome.Failed("PC closed connection before confirming pairing")
                if (resultFrame.type != DIRECT_TYPE_CONTROL_JSON) {
                    return@withCancellationClose PairOutcome.Failed("Unexpected frame after pairing challenge")
                }
                obj = parseJsonObject(resultFrame.payload)
                    ?: return@withCancellationClose PairOutcome.Failed("Malformed pairing confirmation from PC")
            }

            if (obj.str("type") != "pair_result") {
                return@withCancellationClose PairOutcome.Failed("Unexpected pairing message: ${obj.str("type")}")
            }
            val approved = obj.bool("approved") ?: false
            if (!approved) {
                return@withCancellationClose PairOutcome.Failed(obj.str("error") ?: "Pairing rejected on PC")
            }
            val pcId = obj.str("pcId")?.takeIf { it.isNotBlank() } ?: invitation.certSha256Hex.take(16)
            val pcName = obj.str("pcName")?.takeIf { it.isNotBlank() } ?: invitation.pcName
            val deviceToken = obj.str("deviceToken")?.takeIf { it.isNotBlank() }
                ?: return@withCancellationClose PairOutcome.Failed("PC approved without issuing a session token")

            PairOutcome.Paired(
                PairedPc(
                    pcId = pcId,
                    pcName = pcName,
                    host = invitation.host,
                    port = invitation.port,
                    certSha256Hex = invitation.certSha256Hex,
                    deviceToken = deviceToken,
                    remembered = remember,
                    lastRoute = route,
                ),
            )
        } catch (ce: CancellationException) {
            throw ce
        } catch (e: Exception) {
            if (job?.isCancelled == true) {
                throw CancellationException("Pairing cancelled", e)
            }
            PairOutcome.Failed(describeError(e, "TLS pairing failed"))
        } finally {
            runCatching { channel.close() }
        }
    }

    // Strict Wi-Fi pairing bound exclusively to the active Wi-Fi Network.
    suspend fun pairOverWifi(
        invitation: PairingInvitation,
        deviceId: String,
        deviceName: String,
        remember: Boolean,
        wifiNetwork: Network,
        onVerifyCodeReady: (String) -> Unit = {},
        ioDispatcher: CoroutineDispatcher = Dispatchers.IO,
    ): PairOutcome = pairWithSocketFactory(
        invitation = invitation,
        deviceId = deviceId,
        deviceName = deviceName,
        remember = remember,
        socketFactory = wifiNetwork.socketFactory,
        route = DirectRoute.WIFI,
        onVerifyCodeReady = onVerifyCodeReady,
        ioDispatcher = ioDispatcher,
    )

    // First-time USB AOA pairing directly over the granted USB accessory — zero Wi-Fi or ADB required.
    suspend fun pairOverUsbAoa(
        usbManager: UsbManager,
        accessory: UsbAccessory,
        invitation: PairingInvitation,
        deviceId: String,
        deviceName: String,
        remember: Boolean,
        onVerifyCodeReady: (String) -> Unit = {},
        ioDispatcher: CoroutineDispatcher = Dispatchers.IO,
    ): PairOutcome = withContext(ioDispatcher) {
        val channel = try {
            UsbAccessoryTransport.openPinnedTlsChannel(
                usbManager = usbManager,
                accessory = accessory,
                expectedCertSha256Hex = invitation.certSha256Hex,
                expectedPcId = null,
            )
        } catch (ce: CancellationException) {
            throw ce
        } catch (e: Exception) {
            return@withContext PairOutcome.Failed(
                describeError(e, "Could not open pinned TLS channel over USB accessory"),
            )
        }
        pairOverChannel(
            channel = channel,
            invitation = invitation,
            deviceId = deviceId,
            deviceName = deviceName,
            remember = remember,
            route = DirectRoute.USB_AOA,
            onVerifyCodeReady = onVerifyCodeReady,
            ioDispatcher = ioDispatcher,
        )
    }

    // Strict opt-in USB tethering network pairing bound exclusively to the verified USB Network.
    suspend fun pairOverUsbNet(
        invitation: PairingInvitation,
        deviceId: String,
        deviceName: String,
        remember: Boolean,
        usbNetwork: Network,
        onVerifyCodeReady: (String) -> Unit = {},
        ioDispatcher: CoroutineDispatcher = Dispatchers.IO,
    ): PairOutcome = pairWithSocketFactory(
        invitation = invitation,
        deviceId = deviceId,
        deviceName = deviceName,
        remember = remember,
        socketFactory = usbNetwork.socketFactory,
        route = DirectRoute.USB_NET,
        onVerifyCodeReady = onVerifyCodeReady,
        ioDispatcher = ioDispatcher,
    )

    // Requires an explicit SocketFactory so callers cannot silently fall back to an unrelated default route.
    suspend fun pairWithSocketFactory(
        invitation: PairingInvitation,
        deviceId: String,
        deviceName: String,
        remember: Boolean,
        socketFactory: SocketFactory,
        route: DirectRoute = DirectRoute.WIFI,
        onVerifyCodeReady: (String) -> Unit = {},
        ioDispatcher: CoroutineDispatcher = Dispatchers.IO,
    ): PairOutcome {
        var openError: PairOutcome.Failed? = null
        val channel = withCancellationClose(ioDispatcher) { track, untrack, job ->
            try {
                // Allow up to 65 seconds read timeout while user confirms the 6-digit code on the PC.
                val opened = connectPinnedTls13Tcp(
                    host = invitation.host,
                    port = invitation.port,
                    expectedSha256Hex = invitation.certSha256Hex,
                    socketFactory = socketFactory,
                    connectTimeoutMs = 5_000,
                    readTimeoutMs = 65_000,
                    onSocketCreated = track,
                )
                untrack()
                opened
            } catch (ce: CancellationException) {
                throw ce
            } catch (e: Exception) {
                if (job?.isCancelled == true) {
                    throw CancellationException("Pairing cancelled", e)
                }
                openError = PairOutcome.Failed(describeError(e, "TLS connection failed"))
                null
            }
        }
        if (channel == null) {
            return openError ?: PairOutcome.Failed("TLS connection failed")
        }
        return pairOverChannel(
            channel = channel,
            invitation = invitation,
            deviceId = deviceId,
            deviceName = deviceName,
            remember = remember,
            route = route,
            onVerifyCodeReady = onVerifyCodeReady,
            ioDispatcher = ioDispatcher,
        )
    }

    // Runs blocking channel setup, TLS handshake, probe exchange, and resource cleanup completely on ioDispatcher.
    // Cancellation immediately closes any in-flight raw socket or channel and propagates CancellationException.
    suspend fun probeRouteOnIo(
        pc: PairedPc,
        deviceId: String,
        route: DirectRoute,
        routeLabel: String,
        ioDispatcher: CoroutineDispatcher = Dispatchers.IO,
        openChannel: (onResourceCreated: (Closeable) -> Unit) -> TlsStreamChannel,
    ): ProbeOutcome = withCancellationClose(ioDispatcher) { track, _, job ->
        var channel: TlsStreamChannel? = null
        try {
            channel = openChannel(track)
            track(channel)
            if (job?.isCancelled == true) {
                throw CancellationException("Reachability probe cancelled")
            }
            probePairedPcBlocking(channel, pc, deviceId, route)
        } catch (ce: CancellationException) {
            throw ce
        } catch (e: SocketTimeoutException) {
            if (job?.isCancelled == true) {
                throw CancellationException("Reachability probe cancelled", e)
            }
            ProbeOutcome.Failed(
                ConnectionIssue.TIMEOUT,
                "Timed out reaching ${pc.pcName} over $routeLabel (${describeError(e, "timeout")}).",
            )
        } catch (e: SSLException) {
            if (job?.isCancelled == true) {
                throw CancellationException("Reachability probe cancelled", e)
            }
            ProbeOutcome.Failed(
                ConnectionIssue.UNREACHABLE,
                "${pc.pcName} failed pinned TLS verification over $routeLabel (${describeError(e, "certificate mismatch")}). Re-pair if you reset your PC identity.",
            )
        } catch (e: Exception) {
            if (job?.isCancelled == true) {
                throw CancellationException("Reachability probe cancelled", e)
            }
            ProbeOutcome.Failed(
                ConnectionIssue.UNREACHABLE,
                "Could not reach ${pc.pcName} over $routeLabel (${describeError(e, "connection failed")}).",
            )
        } finally {
            runCatching { channel?.close() }
        }
    }

    // Lightweight authenticated reachability check ("Check connection" in consumer no-ADB mode).
    suspend fun probePairedPc(
        channel: TlsStreamChannel,
        pc: PairedPc,
        deviceId: String,
        route: DirectRoute,
        ioDispatcher: CoroutineDispatcher = Dispatchers.IO,
    ): ProbeOutcome = withCancellationClose(ioDispatcher) { track, _, job ->
        track(channel)
        try {
            probePairedPcBlocking(channel, pc, deviceId, route)
        } catch (ce: CancellationException) {
            throw ce
        } catch (e: SocketTimeoutException) {
            if (job?.isCancelled == true) {
                throw CancellationException("Probe cancelled", e)
            }
            ProbeOutcome.Failed(ConnectionIssue.TIMEOUT, describeError(e, "Timed out waiting for PC"))
        } catch (e: Exception) {
            if (job?.isCancelled == true) {
                throw CancellationException("Probe cancelled", e)
            }
            ProbeOutcome.Failed(ConnectionIssue.UNREACHABLE, describeError(e, "Could not reach paired PC"))
        } finally {
            runCatching { channel.close() }
        }
    }

    private fun probePairedPcBlocking(
        channel: TlsStreamChannel,
        pc: PairedPc,
        deviceId: String,
        route: DirectRoute,
    ): ProbeOutcome {
        val probeJson = buildJsonObject {
            put("type", "probe_request")
            put("deviceId", deviceId)
            put("deviceToken", pc.deviceToken)
            put("transport", route.wireName)
        }.toString()
        synchronized(channel.writeLock) {
            writeControlJson(channel.output, probeJson)
        }
        val frame = readDirectFrame(channel.input)
            ?: return ProbeOutcome.Failed(
                ConnectionIssue.UNREACHABLE,
                "PC closed connection during reachability check",
            )
        if (frame.type != DIRECT_TYPE_CONTROL_JSON) {
            return ProbeOutcome.Failed(
                ConnectionIssue.INVALID_RESPONSE,
                "Unexpected response frame from PC",
            )
        }
        val obj = parseJsonObject(frame.payload)
            ?: return ProbeOutcome.Failed(
                ConnectionIssue.INVALID_RESPONSE,
                "Malformed reachability response from PC",
            )
        if (obj.str("type") != "probe_result") {
            return ProbeOutcome.Failed(
                ConnectionIssue.INVALID_RESPONSE,
                "Unexpected reply type from PC",
            )
        }
        if (obj.bool("ok") != true) {
            return ProbeOutcome.Failed(
                ConnectionIssue.UNREACHABLE,
                obj.str("error") ?: "PC rejected pairing credentials or route",
            )
        }
        return ProbeOutcome.Reachable(
            pcName = obj.str("pcName")?.takeIf { it.isNotBlank() } ?: pc.pcName,
            busy = obj.bool("busy") ?: false,
        )
    }

    suspend fun authenticateChannel(
        channel: TlsStreamChannel,
        pc: PairedPc,
        deviceId: String,
        route: DirectRoute,
        ioDispatcher: CoroutineDispatcher = Dispatchers.IO,
    ): AuthenticatedDirectSession = withCancellationClose(ioDispatcher) { track, untrack, job ->
        track(channel)
        try {
            val authJson = buildJsonObject {
                put("type", "auth_request")
                put("deviceId", deviceId)
                put("deviceToken", pc.deviceToken)
                put("transport", route.wireName)
            }.toString()
            synchronized(channel.writeLock) {
                writeControlJson(channel.output, authJson)
            }
            val frame = readDirectFrame(channel.input)
                ?: throw IOException("PC closed connection during authentication")
            if (frame.type != DIRECT_TYPE_CONTROL_JSON) {
                throw IOException("Unexpected frame during authentication")
            }
            val obj = parseJsonObject(frame.payload)
                ?: throw IOException("Malformed authentication response")
            if (obj.str("type") != "auth_result") {
                throw IOException("Unexpected auth reply type")
            }
            if (obj.bool("ok") != true) {
                throw IOException(obj.str("error") ?: "Authentication rejected by PC")
            }
            val sessionId = obj.str("sessionId")?.takeIf { it.isNotBlank() }
                ?: throw IOException("Missing session ID from PC")
            untrack()
            AuthenticatedDirectSession(
                channel = channel,
                sessionId = sessionId,
                pcName = obj.str("pcName") ?: pc.pcName,
                preferredVideoCodec = obj.str("preferredVideoCodec")?.takeIf { it == "h264" || it == "h265" } ?: "h264",
                maxSizeCeiling = obj.int("maxSize") ?: 0,
                maxFpsCeiling = obj.int("maxFps") ?: 0,
            )
        } catch (ce: CancellationException) {
            throw ce
        } catch (e: Exception) {
            if (job?.isCancelled == true) {
                throw CancellationException("Authentication cancelled", e)
            }
            throw e
        }
    }

    fun parseServerControlEvent(payload: ByteArray): ServerControlEvent? {
        val obj = parseJsonObject(payload) ?: return null
        return when (obj.str("type")) {
            "stats_ack" -> ServerControlEvent.Stats(
                ReceiverStatsAck(
                    sessionId = obj.str("sessionId").orEmpty(),
                    state = obj.str("state").orEmpty(),
                    width = obj.int("width") ?: 0,
                    height = obj.int("height") ?: 0,
                    videoFrames = obj.long("videoFrames") ?: 0L,
                    videoBytes = obj.long("videoBytes") ?: 0L,
                    audioPackets = obj.long("audioPackets") ?: 0L,
                    audioBytes = obj.long("audioBytes") ?: 0L,
                    clients = obj.int("clients") ?: 0,
                ),
            )
            "request_keyframe" -> ServerControlEvent.RequestKeyframe
            "disconnect" -> ServerControlEvent.Disconnect(obj.str("reason").orEmpty())
            "pong" -> ServerControlEvent.Pong(obj.long("tsUs") ?: 0L)
            else -> null
        }
    }

    private fun parseJsonObject(bytes: ByteArray): JsonObject? =
        runCatching { Json.parseToJsonElement(bytes.toString(Charsets.UTF_8)) as? JsonObject }.getOrNull()

    private fun JsonObject.str(key: String): String? =
        (this[key] as? JsonPrimitive)?.takeIf { it.isString }?.content

    private fun JsonObject.bool(key: String): Boolean? =
        (this[key] as? JsonPrimitive)?.takeUnless { it.isString }?.booleanOrNull

    private fun JsonObject.int(key: String): Int? =
        (this[key] as? JsonPrimitive)?.takeUnless { it.isString }?.intOrNull

    private fun JsonObject.long(key: String): Long? =
        (this[key] as? JsonPrimitive)?.takeUnless { it.isString }?.longOrNull
}
