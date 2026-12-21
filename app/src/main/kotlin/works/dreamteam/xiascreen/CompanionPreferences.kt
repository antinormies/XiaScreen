package works.dreamteam.xiascreen

import android.content.Context
import androidx.datastore.core.DataStore
import androidx.datastore.core.handlers.ReplaceFileCorruptionHandler
import androidx.datastore.preferences.core.Preferences
import androidx.datastore.preferences.core.booleanPreferencesKey
import androidx.datastore.preferences.core.edit
import androidx.datastore.preferences.core.emptyPreferences
import androidx.datastore.preferences.core.stringPreferencesKey
import androidx.datastore.preferences.preferencesDataStore
import java.io.IOException
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.catch
import kotlinx.coroutines.flow.map

internal val Context.companionPreferencesStore by preferencesDataStore(
    name = "companion_preferences",
    corruptionHandler = ReplaceFileCorruptionHandler { emptyPreferences() },
)

internal data class SavedPreferences(
    val theme: ThemePreference = ThemePreference.SYSTEM,
    val transport: SetupTransport = SetupTransport.USB,
    val includeAudio: Boolean = true,
    val allowUsbNetworkFallback: Boolean = false,
    val advancedAdbMode: Boolean = false,
    val selectedPcId: String? = null,
)

internal class CompanionPreferences(private val store: DataStore<Preferences>) {
    val selections: Flow<SavedPreferences> = store.data
        .catch { if (it is IOException) emit(emptyPreferences()) else throw it }
        .map {
            SavedPreferences(
                theme = it[THEME]?.let { name -> ThemePreference.entries.find { pref -> pref.name == name } }
                    ?: ThemePreference.SYSTEM,
                transport = it[TRANSPORT]?.let { name -> SetupTransport.entries.find { pref -> pref.name == name } }
                    ?: SetupTransport.USB,
                includeAudio = it[INCLUDE_AUDIO] ?: true,
                allowUsbNetworkFallback = it[USB_NET_FALLBACK] ?: false,
                advancedAdbMode = it[ADVANCED_ADB] ?: false,
                selectedPcId = it[SELECTED_PC_ID],
            )
        }

    suspend fun setTheme(theme: ThemePreference) {
        store.edit { it[THEME] = theme.name }
    }

    suspend fun setTransport(transport: SetupTransport) {
        store.edit { it[TRANSPORT] = transport.name }
    }

    suspend fun setIncludeAudio(enabled: Boolean) {
        store.edit { it[INCLUDE_AUDIO] = enabled }
    }

    suspend fun setAllowUsbNetworkFallback(enabled: Boolean) {
        store.edit { it[USB_NET_FALLBACK] = enabled }
    }

    suspend fun setAdvancedAdbMode(enabled: Boolean) {
        store.edit { it[ADVANCED_ADB] = enabled }
    }

    suspend fun setSelectedPcId(pcId: String?) {
        store.edit {
            if (pcId == null) it.remove(SELECTED_PC_ID) else it[SELECTED_PC_ID] = pcId
        }
    }

    private companion object {
        val THEME = stringPreferencesKey("theme")
        val TRANSPORT = stringPreferencesKey("setup_transport")
        val INCLUDE_AUDIO = booleanPreferencesKey("include_audio")
        val USB_NET_FALLBACK = booleanPreferencesKey("usb_net_fallback")
        val ADVANCED_ADB = booleanPreferencesKey("advanced_adb_mode")
        val SELECTED_PC_ID = stringPreferencesKey("selected_pc_id")
    }
}
