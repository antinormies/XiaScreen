package works.dreamteam.xiascreen

import java.io.IOException
import java.io.InterruptedIOException
import java.net.Proxy
import java.util.concurrent.TimeUnit
import kotlin.coroutines.resume
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import okhttp3.Call
import okhttp3.Callback
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.RequestBody.Companion.toRequestBody
import okhttp3.Response

internal class LoopbackStatusSource(private val wifi: WifiMonitor? = null) : CompanionStatusSource, CompanionDisconnectSource, StreamControlSource {
    private val encoder = PhoneEncoder()
    private val statusClient = OkHttpClient.Builder()
        .proxy(Proxy.NO_PROXY)
        .followRedirects(false)
        .followSslRedirects(false)
        .retryOnConnectionFailure(false)
        .callTimeout(1_500, TimeUnit.MILLISECONDS)
        .connectTimeout(750, TimeUnit.MILLISECONDS)
        .readTimeout(1_000, TimeUnit.MILLISECONDS)
        .build()

    private val disconnectClient = statusClient.newBuilder()
        .callTimeout(5_000, TimeUnit.MILLISECONDS)
        .connectTimeout(1_000, TimeUnit.MILLISECONDS)
        .readTimeout(4_000, TimeUnit.MILLISECONDS)
        .build()

    private val statusRequest = Request.Builder()
        .url("http://127.0.0.1:18765/status")
        .header("Accept", "application/json")
        .build()

    override suspend fun read(): StatusRead = suspendCancellableCoroutine { continuation ->
        val call = statusClient.newCall(statusRequest)
        continuation.invokeOnCancellation { call.cancel() }
        call.enqueue(object : Callback {
            override fun onFailure(call: Call, e: IOException) {
                continuation.resume(StatusRead.Failed(e.connectionIssue()))
            }

            override fun onResponse(call: Call, response: Response) {
                val result = try {
                    response.use { readStatus(it) }
                } catch (e: IOException) {
                    StatusRead.Failed(e.connectionIssue())
                } catch (_: IllegalArgumentException) {
                    StatusRead.Failed(ConnectionIssue.INVALID_RESPONSE)
                }
                continuation.resume(result)
            }
        })
    }

    override suspend fun disconnect(sessionId: String): DisconnectResult {
        if (sessionId.isBlank()) {
            return DisconnectResult.NotActive
        }
        if (!isValidSessionId(sessionId)) {
            return DisconnectResult.Failed(ConnectionIssue.INVALID_RESPONSE)
        }
        val request = Request.Builder()
            .url("http://127.0.0.1:18765/disconnect")
            .post(ByteArray(0).toRequestBody(null))
            .header("Accept", "application/json")
            .header(XIASCREEN_SESSION_HEADER, sessionId)
            .build()

        return suspendCancellableCoroutine { continuation ->
            val call = disconnectClient.newCall(request)
            continuation.invokeOnCancellation { call.cancel() }
            call.enqueue(object : Callback {
                override fun onFailure(call: Call, e: IOException) {
                    continuation.resume(DisconnectResult.Failed(e.connectionIssue()))
                }

                override fun onResponse(call: Call, response: Response) {
                    val result = try {
                        response.use { readDisconnect(it) }
                    } catch (e: IOException) {
                        DisconnectResult.Failed(e.connectionIssue())
                    } catch (_: IllegalArgumentException) {
                        DisconnectResult.Failed(ConnectionIssue.INVALID_RESPONSE)
                    }
                    continuation.resume(result)
                }
            })
        }
    }

    override suspend fun update(sessionId: String, selection: StreamSelection): UpdateResult {
        if (!isValidSessionId(sessionId)) return UpdateResult.STALE
        val request = Request.Builder()
            .url("http://127.0.0.1:18765/quality")
            .post(ByteArray(0).toRequestBody(null))
            .header(XIASCREEN_SESSION_HEADER, sessionId)
            .header("X-XiaScreen-Quality", selection.quality.wire)
            .header("X-XiaScreen-Fps", selection.fps.toString())
            .build()
        return suspendCancellableCoroutine { continuation ->
            val call = disconnectClient.newCall(request)
            continuation.invokeOnCancellation { call.cancel() }
            call.enqueue(object : Callback {
                override fun onFailure(call: Call, e: IOException) {
                    continuation.resume(UpdateResult.FAILED)
                }

                override fun onResponse(call: Call, response: Response) {
                    val result = runCatching {
                        response.use {
                            when (it.code) {
                                409 -> UpdateResult.STALE
                                404, 405, 422 -> UpdateResult.UNSUPPORTED
                                202 -> {
                                    val source = it.body.source()
                                    require(!source.request(MAX_RESPONSE_BYTES + 1))
                                    val json = Json.parseToJsonElement(source.readUtf8()) as JsonObject
                                    require(json.requiredBoolean("ok") && json.requiredBoolean("accepted"))
                                    UpdateResult.ACCEPTED
                                }
                                else -> UpdateResult.FAILED
                            }
                        }
                    }.getOrDefault(UpdateResult.FAILED)
                    continuation.resume(result)
                }
            })
        }
    }

    private fun readStatus(response: Response): StatusRead {
        if (response.code != 200) {
            return StatusRead.Failed(ConnectionIssue.INVALID_RESPONSE)
        }

        val source = response.body.source()
        if (source.request(MAX_RESPONSE_BYTES + 1)) {
            return StatusRead.Failed(ConnectionIssue.INVALID_RESPONSE)
        }
        val status = parseCompanionStatus(source.readUtf8())
        val link = if (status.transport == SetupTransport.WIFI) wifi?.read() ?: WifiLink() else null
        val controls = status.controls?.let { encoder.filter(it.copy(wifi = link), status.videoCodec) }
        return StatusRead.Received(status.copy(controls = controls))
    }

    private fun readDisconnect(response: Response): DisconnectResult {
        return when (response.code) {
            200 -> {
                val source = response.body.source()
                if (source.request(MAX_RESPONSE_BYTES + 1)) {
                    DisconnectResult.Failed(ConnectionIssue.INVALID_RESPONSE)
                } else {
                    parseDisconnectResponse(source.readUtf8())
                    DisconnectResult.Disconnected
                }
            }
            409 -> DisconnectResult.NotActive
            404, 405 -> DisconnectResult.Unsupported
            else -> DisconnectResult.Failed(ConnectionIssue.INVALID_RESPONSE)
        }
    }

    private fun IOException.connectionIssue(): ConnectionIssue =
        if (this is InterruptedIOException) ConnectionIssue.TIMEOUT else ConnectionIssue.UNREACHABLE

    private companion object {
        const val MAX_RESPONSE_BYTES = 8_192L
    }
}
