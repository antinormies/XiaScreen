package works.dreamteam.xiascreen

import android.os.SystemClock
import androidx.lifecycle.ViewModel
import androidx.lifecycle.viewModelScope
import java.io.IOException
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.delay
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.collectLatest
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch

internal class CompanionViewModel(
    private val statusSource: CompanionStatusSource,
    private val preferences: CompanionPreferences,
    private val elapsedMillis: () -> Long = SystemClock::elapsedRealtime,
) : ViewModel() {
    private val screen = MutableStateFlow(CompanionUiState())
    private val retryRequest = MutableStateFlow(0L)

    val state = screen.asStateFlow()

    init {
        viewModelScope.launch {
            preferences.selections.collect { selection ->
                screen.update { it.copy(setupTransport = selection.transport, themePreference = selection.theme) }
            }
        }
    }

    fun onAction(action: XiaScreenAction) {
        when (action) {
            is XiaScreenAction.SelectTransport -> savePreference { preferences.setTransport(action.transport) }
            is XiaScreenAction.SelectTheme -> savePreference { preferences.setTheme(action.theme) }
            XiaScreenAction.Retry -> {
                screen.update { it.copy(isChecking = true) }
                retryRequest.update { it + 1 }
            }
        }
    }

    // Called once while the activity is STARTED, and cancelled when it is stopped.
    suspend fun monitorConnection() {
        val monitor = ConnectionMonitor()
        try {
            retryRequest.collectLatest { request ->
                while (true) {
                    val started = elapsedMillis()
                    val read = statusSource.read()
                    currentCoroutineContext().ensureActive()
                    if (retryRequest.value != request) return@collectLatest
                    val finished = elapsedMillis()
                    publishStatus(monitor.update(read, finished))
                    delay((POLL_INTERVAL_MILLIS - (finished - started)).coerceAtLeast(0))
                }
            }
        } finally {
            publishStatus(CompanionUiState())
        }
    }

    private fun publishStatus(status: CompanionUiState) {
        screen.update {
            status.copy(setupTransport = it.setupTransport, themePreference = it.themePreference)
        }
    }

    private fun savePreference(write: suspend () -> Unit) {
        viewModelScope.launch {
            try {
                write()
            } catch (_: IOException) {
                // DataStore retains the last successfully written preferences.
            }
        }
    }

    private companion object {
        const val POLL_INTERVAL_MILLIS = 1_000L
    }
}
