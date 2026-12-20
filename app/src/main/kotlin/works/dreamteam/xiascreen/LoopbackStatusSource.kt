package works.dreamteam.xiascreen

import java.io.IOException
import java.io.InterruptedIOException
import java.net.Proxy
import java.util.concurrent.TimeUnit
import kotlin.coroutines.resume
import kotlinx.coroutines.suspendCancellableCoroutine
import okhttp3.Call
import okhttp3.Callback
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.Response

internal class LoopbackStatusSource : CompanionStatusSource {
    private val client = OkHttpClient.Builder()
        .proxy(Proxy.NO_PROXY)
        .followRedirects(false)
        .followSslRedirects(false)
        .retryOnConnectionFailure(false)
        .callTimeout(1_500, TimeUnit.MILLISECONDS)
        .connectTimeout(750, TimeUnit.MILLISECONDS)
        .readTimeout(1_000, TimeUnit.MILLISECONDS)
        .build()

    private val request = Request.Builder()
        .url("http://127.0.0.1:18765/status")
        .header("Accept", "application/json")
        .build()

    override suspend fun read(): StatusRead = suspendCancellableCoroutine { continuation ->
        val call = client.newCall(request)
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

    private fun readStatus(response: Response): StatusRead {
        if (response.code != 200) {
            return StatusRead.Failed(ConnectionIssue.INVALID_RESPONSE)
        }

        val source = response.body.source()
        if (source.request(MAX_RESPONSE_BYTES + 1)) {
            return StatusRead.Failed(ConnectionIssue.INVALID_RESPONSE)
        }
        return StatusRead.Received(parseCompanionStatus(source.readUtf8()))
    }

    private fun IOException.connectionIssue(): ConnectionIssue =
        if (this is InterruptedIOException) ConnectionIssue.TIMEOUT else ConnectionIssue.UNREACHABLE

    private companion object {
        const val MAX_RESPONSE_BYTES = 8_192L
    }
}
