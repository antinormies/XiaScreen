package works.dreamteam.xiascreen

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class ConnectionMonitorTest {
    private val monitor = ConnectionMonitor()

    @Test
    fun usesActualElapsedTimeAndReportsZeroForAFreshUnchangedCount() {
        assertNull(update(frames = 40L, millis = 1_000L).metrics!!.incomingFps)

        val firstRate = update(frames = 130L, millis = 2_500L).metrics!!
        assertEquals(60.0, firstRate.incomingFps!!, 0.001)
        assertEquals(listOf(FpsSample(2_500L, 60.0)), firstRate.fpsHistory)
        assertEquals(0.0, update(frames = 130L, millis = 3_500L).metrics!!.incomingFps!!, 0.001)
    }

    @Test
    fun dropsHistoryOnSessionChangeCounterResetAndStaleInterval() {
        update(40L, 1_000L)
        update(100L, 2_000L)
        assertFreshBaseline(update(200L, 3_000L, sessionId = "replacement"))
        assertFreshBaseline(update(5L, 4_000L, sessionId = "replacement"))
        assertFreshBaseline(update(90L, 9_000L, sessionId = "replacement"))
        assertFreshBaseline(update(100L, 9_000L, sessionId = "replacement"))
        assertEquals(60.0, update(160L, 10_000L, sessionId = "replacement").metrics!!.incomingFps!!, 0.001)
    }

    @Test
    fun dropsOldAndExcessHistory() {
        for (sample in 0L..30L) {
            update(sample * 60L, sample * 1_000L)
        }

        val latest = update(31L * 60L, 31_000L).metrics!!
        assertEquals(13, latest.fpsHistory.size)
        assertEquals(19_000L, latest.fpsHistory.first().elapsedRealtimeMillis)
    }

    @Test
    fun distinguishesUnavailableLostInvalidAndIdleConnections() {
        val unreachable = StatusRead.Failed(ConnectionIssue.UNREACHABLE)
        assertEquals(ConnectionState.UNAVAILABLE, monitor.update(unreachable, 0L).connectionState)

        update(40L, 1_000L)
        update(100L, 2_000L)
        val lost = monitor.update(unreachable, 3_000L)
        assertEquals(ConnectionState.RECONNECTING, lost.connectionState)
        assertNull(lost.metrics)
        assertNull(lost.observedTransport)
        assertEquals(ConnectionIssue.UNREACHABLE, lost.issue)
        assertFreshBaseline(update(100L, 4_000L))

        val invalid = monitor.update(StatusRead.Failed(ConnectionIssue.INVALID_RESPONSE), 5_000L)
        assertEquals(ConnectionState.ERROR, invalid.connectionState)
        assertNull(invalid.metrics)

        val idle = monitor.update(StatusRead.Received(status.copy(state = ConnectionState.IDLE)), 6_000L)
        assertEquals(ConnectionState.IDLE, idle.connectionState)
        assertNull(idle.metrics)
        assertEquals(ConnectionState.UNAVAILABLE, monitor.update(unreachable, 7_000L).connectionState)
    }

    @Test
    fun waitsForFirstVideoBeforeShowingLive() {
        val reportedLive = update(frames = 0L, millis = 1_000L)
        assertEquals(ConnectionState.CONNECTING, reportedLive.connectionState)
        assertNull(reportedLive.metrics)

        val withVideo = update(frames = 1L, millis = 2_000L)
        assertEquals(ConnectionState.STREAMING, withVideo.connectionState)
        assertFreshBaseline(withVideo)
    }

    private fun assertFreshBaseline(state: CompanionUiState) {
        val metrics = state.metrics!!
        assertNull(metrics.incomingFps)
        assertTrue(metrics.fpsHistory.isEmpty())
    }

    private fun update(frames: Long, millis: Long, sessionId: String = "first") =
        monitor.update(StatusRead.Received(status.copy(videoFrames = frames, sessionId = sessionId)), millis)

    private val status = CompanionStatus(
        sessionId = "first",
        state = ConnectionState.STREAMING,
        transport = SetupTransport.USB,
        width = 1080,
        height = 1920,
        videoCodec = "h264",
        audioCodec = "opus",
        videoFrames = 0,
        videoBytes = 0,
        audioPackets = 0,
        audioBytes = 0,
        clients = 1,
    )
}
