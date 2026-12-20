package works.dreamteam.xiascreen

import android.content.Context
import androidx.datastore.core.DataStore
import androidx.datastore.core.handlers.ReplaceFileCorruptionHandler
import androidx.datastore.preferences.core.Preferences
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
)

internal class CompanionPreferences(private val store: DataStore<Preferences>) {
    val selections: Flow<SavedPreferences> = store.data
        .catch { if (it is IOException) emit(emptyPreferences()) else throw it }
        .map {
            SavedPreferences(
                theme = it[THEME]?.let { name -> ThemePreference.entries.find { it.name == name } }
                    ?: ThemePreference.SYSTEM,
                transport = it[TRANSPORT]?.let { name -> SetupTransport.entries.find { it.name == name } }
                    ?: SetupTransport.USB,
            )
        }

    suspend fun setTheme(theme: ThemePreference) {
        store.edit { it[THEME] = theme.name }
    }

    suspend fun setTransport(transport: SetupTransport) {
        store.edit { it[TRANSPORT] = transport.name }
    }

    private companion object {
        val THEME = stringPreferencesKey("theme")
        val TRANSPORT = stringPreferencesKey("setup_transport")
    }
}
