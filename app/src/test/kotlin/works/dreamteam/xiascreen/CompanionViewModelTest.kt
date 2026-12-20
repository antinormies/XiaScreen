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

    private fun viewModel(source: CompanionStatusSource, time: () -> Long) =
        CompanionViewModel(source, CompanionPreferences(MemoryPreferences()), time)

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
