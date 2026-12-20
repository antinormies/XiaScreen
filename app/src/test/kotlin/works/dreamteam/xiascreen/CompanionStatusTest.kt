package works.dreamteam.xiascreen

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Test

class CompanionStatusTest {
    @Test
    fun parsesStreamingCountersAndDisabledAudio() {
        val status = parseCompanionStatus(streamingPayload)

        assertEquals(ConnectionState.STREAMING, status.state)
        assertEquals(SetupTransport.WIFI, status.transport)
        assertEquals("test-session", status.sessionId)
        assertEquals(1080, status.width)
        assertEquals(1920, status.height)
        assertEquals(12345678901L, status.videoBytes)
        assertEquals("h265", status.videoCodec)
        assertEquals("disabled", status.audioCodec)
    }

    @Test
    fun permitsUnavailableStreamMetadataWhileIdle() {
        val idle = streamingPayload
            .replace("test-session", "")
            .replace("streaming", "idle")
            .replace("wifi", "")
            .replace("h265", "")
            .replace("disabled", "")
        val status = parseCompanionStatus(idle)

        assertEquals(ConnectionState.IDLE, status.state)
        assertNull(status.transport)
        assertNull(status.videoCodec)
        assertNull(status.audioCodec)
    }

    @Test
    fun rejectsMismatchedIdentityAndMissingSession() {
        assertInvalid(streamingPayload.replace(XIASCREEN_APP_ID, "invalid.example"))
        assertInvalid(streamingPayload.replace("test-session", ""))
    }

    @Test
    fun rejectsMissingWrongTypeAndOutOfRangeNumbers() {
        assertInvalid(streamingPayload.replace("\"clients\":2,", ""))
        assertInvalid(streamingPayload.replace("12345678901", "\"12345678901\""))
        assertInvalid(streamingPayload.replace("12345678901", "-1"))
        assertInvalid(streamingPayload.replace("12345678901", "1.5"))
        assertInvalid(streamingPayload.replace("1080", "2147483648"))
    }

    @Test
    fun rejectsInvalidAndUnexpectedResponses() {
        assertInvalid("<html>another service</html>")
        assertInvalid("[]")
        assertInvalid(streamingPayload.replace("streaming", "unexpected"))
        assertInvalid(streamingPayload.replace("wifi", "cellular"))
        assertInvalid(streamingPayload + " extra")
    }

    private fun assertInvalid(payload: String) {
        assertThrows(IllegalArgumentException::class.java) { parseCompanionStatus(payload) }
    }

    private val streamingPayload = """
        {
            "appId": "$XIASCREEN_APP_ID",
            "sessionId": "test-session",
            "state": "streaming",
            "transport": "wifi",
            "width": 1080,
            "height": 1920,
            "videoCodec": "h265",
            "audioCodec": "disabled",
            "videoFrames":60,
            "videoBytes":12345678901,
            "audioPackets":0,
            "audioBytes":0,
            "clients":2,
            "futureField": "ignored"
        }
    """.trimIndent()
}
