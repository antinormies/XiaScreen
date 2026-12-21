package works.dreamteam.xiascreen

internal class ConnectionMonitor {
    private data class FrameCount(val sessionId: String, val frames: Long, val millis: Long)

    private var wasConnected = false
    private var previousFrames: FrameCount? = null
    private var fpsHistory = emptyList<FpsSample>()

    var currentSessionId: String? = null
        private set

    fun reset() {
        wasConnected = false
        currentSessionId = null
        resetSamples()
    }

    fun update(read: StatusRead, millis: Long): CompanionUiState = when (read) {
        is StatusRead.Received -> {
            val status = read.status
            val state = if (status.state == ConnectionState.STREAMING && status.videoFrames == 0L) {
                ConnectionState.CONNECTING
            } else {
                status.state
            }
            wasConnected = state != ConnectionState.IDLE
            currentSessionId = if (state == ConnectionState.STREAMING) status.sessionId else null
            val metrics = if (state == ConnectionState.STREAMING) {
                streamMetrics(status, millis)
            } else {
                resetSamples()
                null
            }
            CompanionUiState(
                connectionState = state,
                observedTransport = status.transport,
                metrics = metrics,
                controls = status.controls.takeIf { state == ConnectionState.STREAMING },
                updating = status.controls?.change == ControlChange.APPLYING,
                updateFailed = status.controls?.change == ControlChange.RESTORED,
            )
        }
        is StatusRead.Failed -> {
            currentSessionId = null
            resetSamples()
            val state = when {
                read.issue == ConnectionIssue.INVALID_RESPONSE -> ConnectionState.ERROR
                wasConnected -> ConnectionState.RECONNECTING
                else -> ConnectionState.UNAVAILABLE
            }
            CompanionUiState(connectionState = state, issue = read.issue)
        }
    }

    private fun streamMetrics(status: CompanionStatus, millis: Long): StreamMetrics {
        val previous = previousFrames
        var incomingFps: Double? = null
        if (previous != null && previous.sessionId == status.sessionId && status.videoFrames >= previous.frames) {
            val elapsed = millis - previous.millis
            if (elapsed in MIN_SAMPLE_MILLIS..MAX_SAMPLE_MILLIS) {
                incomingFps = (status.videoFrames - previous.frames) * 1_000.0 / elapsed
            }
        }

        if (incomingFps == null) {
            resetSamples()
        } else {
            fpsHistory = (fpsHistory + FpsSample(millis, incomingFps))
                .filter { millis - it.elapsedRealtimeMillis <= HISTORY_WINDOW_MILLIS }
                .takeLast(MAX_HISTORY_SAMPLES)
        }
        previousFrames = FrameCount(status.sessionId, status.videoFrames, millis)

        val hasGeometry = status.width > 0 && status.height > 0
        return StreamMetrics(
            width = status.width.takeIf { hasGeometry },
            height = status.height.takeIf { hasGeometry },
            incomingFps = incomingFps,
            fpsHistory = fpsHistory,
            videoCodec = status.videoCodec,
            audioCodec = status.audioCodec,
            videoFrames = status.videoFrames,
            videoBytes = status.videoBytes,
            audioPackets = status.audioPackets,
            audioBytes = status.audioBytes,
            clients = status.clients,
        )
    }

    private fun resetSamples() {
        previousFrames = null
        fpsHistory = emptyList()
    }

    private companion object {
        const val MIN_SAMPLE_MILLIS = 500L
        const val MAX_SAMPLE_MILLIS = 2_500L
        const val HISTORY_WINDOW_MILLIS = 12_000L
        const val MAX_HISTORY_SAMPLES = 13
    }
}
