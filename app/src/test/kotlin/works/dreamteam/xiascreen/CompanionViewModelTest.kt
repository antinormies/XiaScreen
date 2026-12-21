package works.dreamteam.xiascreen

import androidx.datastore.core.DataStore
import androidx.datastore.preferences.core.Preferences
import androidx.datastore.preferences.core.emptyPreferences
import androidx.lifecycle.viewModelScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.cancel
import kotlinx.coroutines.cancelAndJoin
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.test.StandardTestDispatcher
import kotlinx.coroutines.test.advanceTimeBy
import kotlinx.coroutines.test.resetMain
import kotlinx.coroutines.test.runCurrent
import kotlinx.coroutines.test.runTest
import kotlinx.coroutines.test.setMain
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

@OptIn(ExperimentalCoroutinesApi::class)
class CompanionViewModelTest {
    @Test
    fun pollsWhileStartedAndClearsLiveStateAndSamplingBaselineOnStop() = runTest {
        Dispatchers.setMain(StandardTestDispatcher(testScheduler))
        var reads = 0L
        val source = CompanionStatusSource {
            reads += 1
            StatusRead.Received(stream.copy(videoFrames = reads * 60))
        }
        val viewModel = viewModel(source) { testScheduler.currentTime }

        try {
            val firstVisit = backgroundScope.launch { viewModel.monitorConnection() }
            runCurrent()
            assertEquals(ConnectionState.STREAMING, viewModel.state.value.connectionState)
            assertNull(viewModel.state.value.metrics!!.incomingFps)

            advanceTimeBy(1_000)
            runCurrent()
            assertEquals(60.0, viewModel.state.value.metrics!!.incomingFps!!, 0.001)
            firstVisit.cancelAndJoin()
            assertNull(viewModel.state.value.metrics)
            assertEquals(ConnectionState.UNAVAILABLE, viewModel.state.value.connectionState)

            advanceTimeBy(10_000)
            assertEquals(2L, reads)

            val secondVisit = backgroundScope.launch { viewModel.monitorConnection() }
            runCurrent()
            assertEquals(3L, reads)
            assertNull(viewModel.state.value.metrics!!.incomingFps)
            secondVisit.cancelAndJoin()
        } finally {
            viewModel.viewModelScope.cancel()
            Dispatchers.resetMain()
        }
    }

    @Test
    fun retryCancelsAnInFlightReadAndNeverPublishesItsOldResult() = runTest {
        Dispatchers.setMain(StandardTestDispatcher(testScheduler))
        var reads = 0
        var cancelledReads = 0
        val source = CompanionStatusSource {
            reads += 1
            if (reads == 1) {
                try {
                    delay(1_000)
                } finally {
                    cancelledReads += 1
                }
                StatusRead.Received(stream)
            } else {
                delay(100)
                StatusRead.Failed(ConnectionIssue.TIMEOUT)
            }
        }
        val viewModel = viewModel(source) { testScheduler.currentTime }

        try {
            val visit = backgroundScope.launch { viewModel.monitorConnection() }
            runCurrent()
            assertFalse(viewModel.state.value.isChecking)

            viewModel.onAction(XiaScreenAction.Retry)
            assertTrue(viewModel.state.value.isChecking)
            runCurrent()
            assertEquals(2, reads)
            assertEquals(1, cancelledReads)

            advanceTimeBy(100)
            runCurrent()
            assertFalse(viewModel.state.value.isChecking)
            assertNull(viewModel.state.value.metrics)
            assertEquals(ConnectionIssue.TIMEOUT, viewModel.state.value.issue)

            visit.cancelAndJoin()
        } finally {
            viewModel.viewModelScope.cancel()
            Dispatchers.resetMain()
        }
    }

    @Test
    fun settingsAreStoredAndRestoredIndependentlyOfConnection() = runTest {
        Dispatchers.setMain(StandardTestDispatcher(testScheduler))
        val store = MemoryPreferences()
        val source = CompanionStatusSource { StatusRead.Received(stream) }
        val original = CompanionViewModel(source, CompanionPreferences(store)) { testScheduler.currentTime }
        var recreated: CompanionViewModel? = null

        try {
            val visit = backgroundScope.launch { original.monitorConnection() }
            runCurrent()
            original.onAction(XiaScreenAction.SelectTheme(ThemePreference.DARK))
            original.onAction(XiaScreenAction.SelectTransport(SetupTransport.WIFI))
            runCurrent()

            assertEquals(SetupTransport.USB, original.state.value.observedTransport)
            assertEquals(SetupTransport.WIFI, original.state.value.setupTransport)
            assertEquals(ThemePreference.DARK, original.state.value.themePreference)
            visit.cancelAndJoin()
            original.viewModelScope.cancel()

            val newModel = CompanionViewModel(source, CompanionPreferences(store)) { testScheduler.currentTime }
            recreated = newModel
            runCurrent()
            assertEquals(ThemePreference.DARK, newModel.state.value.themePreference)
            assertEquals(SetupTransport.WIFI, newModel.state.value.setupTransport)
            assertNull(newModel.state.value.observedTransport)
        } finally {
            original.viewModelScope.cancel()
            recreated?.viewModelScope?.cancel()
            Dispatchers.resetMain()
        }
    }

    @Test
    fun disconnectStopsSessionHandlesDoubleTapsAndStaysDisconnectedUntilNewSessionOrRetry() = runTest {
        Dispatchers.setMain(StandardTestDispatcher(testScheduler))
        var statusRead: StatusRead = StatusRead.Received(stream)
        val disconnectCalls = mutableListOf<String>()
        val source = CompanionStatusSource { statusRead }
        val disconnectSource = CompanionDisconnectSource { sessionId ->
            disconnectCalls.add(sessionId)
            delay(200)
            DisconnectResult.Disconnected
        }
        val viewModel = viewModel(source, disconnectSource) { testScheduler.currentTime }

        try {
            val visit = backgroundScope.launch { viewModel.monitorConnection() }
            runCurrent()
            assertEquals(ConnectionState.STREAMING, viewModel.state.value.connectionState)

            // Double-tap while pending sends only one disconnect request.
            viewModel.onAction(XiaScreenAction.Disconnect)
            viewModel.onAction(XiaScreenAction.Disconnect)
            assertTrue(viewModel.state.value.isDisconnecting)

            advanceTimeBy(200)
            runCurrent()
            assertEquals(listOf("test-session"), disconnectCalls)
            assertFalse(viewModel.state.value.isDisconnecting)
            assertTrue(viewModel.state.value.disconnectedByUser)
            assertEquals(SetupTransport.USB, viewModel.state.value.disconnectedTransport)
            assertEquals(ConnectionState.IDLE, viewModel.state.value.connectionState)
            assertNull(viewModel.state.value.metrics)

            // Subsequent UNREACHABLE poll after PC removes reverse mapping stays Disconnected (not "connection lost").
            statusRead = StatusRead.Failed(ConnectionIssue.UNREACHABLE)
            advanceTimeBy(1_000)
            runCurrent()
            assertTrue(viewModel.state.value.disconnectedByUser)
            assertNull(viewModel.state.value.issue)

            // Acknowledged disconnected state survives onStop/resume while the ViewModel is alive.
            visit.cancelAndJoin()
            assertTrue(viewModel.state.value.disconnectedByUser)
            assertEquals(SetupTransport.USB, viewModel.state.value.disconnectedTransport)
            assertEquals(ConnectionState.IDLE, viewModel.state.value.connectionState)

            val resumedVisit = backgroundScope.launch { viewModel.monitorConnection() }
            runCurrent()
            assertTrue(viewModel.state.value.disconnectedByUser)

            // A stale poll carrying the old sessionId is ignored even after resume.
            statusRead = StatusRead.Received(stream)
            advanceTimeBy(1_000)
            runCurrent()
            assertTrue(viewModel.state.value.disconnectedByUser)

            // A genuinely new live session resumes streaming cleanly.
            statusRead = StatusRead.Received(stream.copy(sessionId = "new-session", transport = SetupTransport.WIFI))
            advanceTimeBy(1_000)
            runCurrent()
            assertFalse(viewModel.state.value.disconnectedByUser)
            assertEquals(ConnectionState.STREAMING, viewModel.state.value.connectionState)
            assertEquals(SetupTransport.WIFI, viewModel.state.value.observedTransport)

            resumedVisit.cancelAndJoin()
        } finally {
            viewModel.viewModelScope.cancel()
            Dispatchers.resetMain()
        }
    }

    @Test
    fun disconnectFailureAndOlderBridgeNeverFakeDisconnect() = runTest {
        Dispatchers.setMain(StandardTestDispatcher(testScheduler))
        var nextDisconnectResult: DisconnectResult = DisconnectResult.Unsupported
        val source = CompanionStatusSource { StatusRead.Received(stream) }
        val disconnectSource = CompanionDisconnectSource { nextDisconnectResult }
        val viewModel = viewModel(source, disconnectSource) { testScheduler.currentTime }

        try {
            val visit = backgroundScope.launch { viewModel.monitorConnection() }
            runCurrent()
            assertEquals(ConnectionState.STREAMING, viewModel.state.value.connectionState)

            // Older bridge (404/405) keeps live state and reports UNSUPPORTED truthfully.
            viewModel.onAction(XiaScreenAction.Disconnect)
            runCurrent()
            assertEquals(ConnectionState.STREAMING, viewModel.state.value.connectionState)
            assertFalse(viewModel.state.value.disconnectedByUser)
            assertEquals(DisconnectError.UNSUPPORTED, viewModel.state.value.disconnectError)

            // Timeout failure keeps live state and reports TIMEOUT truthfully.
            nextDisconnectResult = DisconnectResult.Failed(ConnectionIssue.TIMEOUT)
            viewModel.onAction(XiaScreenAction.Disconnect)
            runCurrent()
            assertEquals(ConnectionState.STREAMING, viewModel.state.value.connectionState)
            assertFalse(viewModel.state.value.disconnectedByUser)
            assertEquals(DisconnectError.TIMEOUT, viewModel.state.value.disconnectError)

            visit.cancelAndJoin()
        } finally {
            viewModel.viewModelScope.cancel()
            Dispatchers.resetMain()
        }
    }

    @Test
    fun disconnectConflictRefreshesAndReportsSessionChangeTruthfully() = runTest {
        Dispatchers.setMain(StandardTestDispatcher(testScheduler))
        var currentStatus = stream
        val source = CompanionStatusSource { StatusRead.Received(currentStatus) }
        val disconnectSource = CompanionDisconnectSource {
            currentStatus = stream.copy(sessionId = "replacement-session")
            DisconnectResult.NotActive
        }
        val viewModel = viewModel(source, disconnectSource) { testScheduler.currentTime }

        try {
            val visit = backgroundScope.launch { viewModel.monitorConnection() }
            runCurrent()
            assertEquals(ConnectionState.STREAMING, viewModel.state.value.connectionState)

            viewModel.onAction(XiaScreenAction.Disconnect)
            runCurrent()
            assertEquals(ConnectionState.STREAMING, viewModel.state.value.connectionState)
            assertFalse(viewModel.state.value.disconnectedByUser)
            assertEquals(DisconnectError.SESSION_CHANGED, viewModel.state.value.disconnectError)

            visit.cancelAndJoin()
        } finally {
            viewModel.viewModelScope.cancel()
            Dispatchers.resetMain()
        }
    }

    @Test
    fun changesAreSessionBoundAndWaitForConfirmedFrames() = runTest {
        Dispatchers.setMain(StandardTestDispatcher(testScheduler))
        val controls = StreamControls(
            1080, 2436, 1920, 60, StreamSelection(VideoQuality.HD, 30),
            listOf(VideoQuality.AUTO, VideoQuality.NATIVE, VideoQuality.HD), listOf(24, 30), ControlChange.READY,
        )
        val target = StreamSelection(VideoQuality.NATIVE, 30)
        var status = stream.copy(controls = controls)
        val requests = mutableListOf<Pair<String, StreamSelection>>()
        val viewModel = CompanionViewModel(
            CompanionStatusSource { StatusRead.Received(status) },
            CompanionPreferences(MemoryPreferences()),
            controlSource = StreamControlSource { id, selection ->
                requests += id to selection
                delay(1_200)
                status = stream.copy(
                    sessionId = "new", videoFrames = 0,
                    controls = controls.copy(selected = selection, change = ControlChange.APPLYING),
                )
                UpdateResult.ACCEPTED
            },
        ) { testScheduler.currentTime }
        try {
            val visit = backgroundScope.launch { viewModel.monitorConnection() }
            runCurrent()
            viewModel.onAction(XiaScreenAction.ChangeStream(StreamSelection(VideoQuality.UHD, 30)))
            repeat(2) { viewModel.onAction(XiaScreenAction.ChangeStream(target)) }
            viewModel.onAction(XiaScreenAction.Disconnect)
            advanceTimeBy(1_100)
            assertEquals(listOf("test-session" to target), requests)
            assertEquals(controls.selected, viewModel.state.value.controls?.selected)
            assertTrue(viewModel.state.value.updating)
            advanceTimeBy(200)
            assertTrue(viewModel.state.value.updating)
            assertNull(viewModel.state.value.controls)
            status = status.copy(videoFrames = 10, controls = controls.copy(selected = target))
            advanceTimeBy(1_000)
            assertEquals(target, viewModel.state.value.controls?.selected)
            assertFalse(viewModel.state.value.updating)
            status = stream.copy(controls = controls.copy(change = ControlChange.RESTORED))
            advanceTimeBy(1_000)
            assertTrue(viewModel.state.value.updateFailed)
            assertEquals(controls.selected, viewModel.state.value.controls?.selected)
            visit.cancelAndJoin()
        } finally {
            viewModel.viewModelScope.cancel()
            Dispatchers.resetMain()
        }
    }

    @Test
    fun rejectedChangeLeavesLiveSettingsAndClearsOnHandoff() = runTest {
        Dispatchers.setMain(StandardTestDispatcher(testScheduler))
        val controls = StreamControls(
            1080, 2436, 1920, 60, StreamSelection(),
            listOf(VideoQuality.AUTO, VideoQuality.HD), listOf(24, 30), ControlChange.READY,
        )
        var status = stream.copy(controls = controls)
        var updates = 0
        val viewModel = CompanionViewModel(
            CompanionStatusSource { StatusRead.Received(status) },
            CompanionPreferences(MemoryPreferences()),
            controlSource = StreamControlSource { _, _ ->
                updates++
                UpdateResult.UNSUPPORTED
            },
        ) { testScheduler.currentTime }
        try {
            val visit = backgroundScope.launch { viewModel.monitorConnection() }
            runCurrent()
            viewModel.onAction(XiaScreenAction.ChangeStream(StreamSelection(VideoQuality.HD)))
            runCurrent()
            assertEquals(controls.selected, viewModel.state.value.controls?.selected)
            assertTrue(viewModel.state.value.updateFailed)
            assertFalse(viewModel.state.value.updating)
            status = status.copy(sessionId = "wifi", transport = SetupTransport.WIFI)
            advanceTimeBy(1_001)
            assertFalse(viewModel.state.value.updateFailed)
            assertEquals(1, updates)
            visit.cancelAndJoin()
        } finally {
            viewModel.viewModelScope.cancel()
            Dispatchers.resetMain()
        }
    }

    private fun viewModel(
        source: CompanionStatusSource,
        disconnectSource: CompanionDisconnectSource = CompanionDisconnectSource { DisconnectResult.Unsupported },
        time: () -> Long,
    ) = CompanionViewModel(source, CompanionPreferences(MemoryPreferences()), disconnectSource, elapsedMillis = time)

    private class MemoryPreferences : DataStore<Preferences> {
        override val data = MutableStateFlow(emptyPreferences())

        override suspend fun updateData(transform: suspend (t: Preferences) -> Preferences): Preferences {
            val updated = transform(data.value)
            data.value = updated
            return updated
        }
    }

    private val stream = CompanionStatus(
        sessionId = "test-session",
        state = ConnectionState.STREAMING,
        transport = SetupTransport.USB,
        width = 1080,
        height = 1920,
        videoCodec = "h264",
        audioCodec = "disabled",
        videoFrames = 60,
        videoBytes = 1234,
        audioPackets = 0,
        audioBytes = 0,
        clients = 1,
    )
}
