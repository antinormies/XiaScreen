package works.dreamteam.xiascreen.direct

import android.content.Context
import androidx.datastore.core.DataStore
import androidx.datastore.core.handlers.ReplaceFileCorruptionHandler
import androidx.datastore.preferences.core.Preferences
import androidx.datastore.preferences.core.edit
import androidx.datastore.preferences.core.emptyPreferences
import androidx.datastore.preferences.core.stringPreferencesKey
import androidx.datastore.preferences.preferencesDataStore
import java.io.IOException
import java.security.SecureRandom
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.catch
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.map
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.buildJsonArray
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.put

internal val Context.pairedPcDataStore by preferencesDataStore(
    name = "xiascreen_paired_pcs",
    corruptionHandler = ReplaceFileCorruptionHandler { emptyPreferences() },
)

data class PairedPc(
    val pcId: String,
    val pcName: String,
    val host: String,
    val port: Int,
    val certSha256Hex: String,
    val deviceToken: String,
    val remembered: Boolean,
    val lastRoute: DirectRoute = DirectRoute.WIFI,
) {
    val shortFingerprint: String get() = formatShortFingerprint(certSha256Hex)
}

internal class PairedPcStore(
    private val store: DataStore<Preferences>,
    private val secretBox: SecretBox = AndroidKeystoreSecretBox(),
) {
    private val ephemeralPcs = MutableStateFlow<List<PairedPc>>(emptyList())

    private val persistentPcs: Flow<List<PairedPc>> = store.data
        .catch { if (it is IOException) emit(emptyPreferences()) else throw it }
        .map { prefs -> readEncryptedList(prefs) }

    val pairedPcs: Flow<List<PairedPc>> = combine(persistentPcs, ephemeralPcs) { saved, temp ->
        val byId = LinkedHashMap<String, PairedPc>()
        saved.forEach { byId[it.pcId] = it }
        temp.forEach { byId[it.pcId] = it }
        byId.values.toList()
    }

    suspend fun getOrCreateDeviceId(): String {
        val existing = store.data
            .catch { if (it is IOException) emit(emptyPreferences()) else throw it }
            .first()[DEVICE_ID]
        if (!existing.isNullOrBlank()) return existing
        val randomBytes = ByteArray(16).also { SecureRandom().nextBytes(it) }
        val generated = "and-${bytesToLowerHex(randomBytes)}"
        store.edit { it[DEVICE_ID] = generated }
        return generated
    }

    suspend fun save(pc: PairedPc) {
        if (pc.remembered) {
            ephemeralPcs.value = ephemeralPcs.value.filterNot { it.pcId == pc.pcId }
            store.edit { prefs ->
                val current = readEncryptedList(prefs).filterNot { it.pcId == pc.pcId } + pc
                writeEncryptedList(prefs, current)
            }
        } else {
            // Session-only trust stays strictly in memory AND removes any prior persistent copy
            // so a replaced remembered entry can never resurrect on restart.
            ephemeralPcs.value = ephemeralPcs.value.filterNot { it.pcId == pc.pcId } + pc
            store.edit { prefs ->
                val existing = readEncryptedList(prefs)
                if (existing.any { it.pcId == pc.pcId }) {
                    writeEncryptedList(prefs, existing.filterNot { it.pcId == pc.pcId })
                } else {
                    prefs.remove(LEGACY_PLAIN_JSON)
                }
            }
        }
    }

    suspend fun forget(pcId: String) {
        ephemeralPcs.value = ephemeralPcs.value.filterNot { it.pcId == pcId }
        store.edit { prefs ->
            val updated = readEncryptedList(prefs).filterNot { it.pcId == pcId }
            writeEncryptedList(prefs, updated)
        }
    }

    suspend fun forgetAll() {
        ephemeralPcs.value = emptyList()
        store.edit { prefs ->
            prefs.remove(PAIRED_ENCRYPTED)
            prefs.remove(LEGACY_PLAIN_JSON)
        }
    }

    fun clearSessionOnly() {
        ephemeralPcs.value = emptyList()
    }

    fun clearSessionOnly(pcId: String) {
        ephemeralPcs.value = ephemeralPcs.value.filterNot { it.pcId == pcId }
    }

    private fun readEncryptedList(prefs: Preferences): List<PairedPc> {
        val enc = prefs[PAIRED_ENCRYPTED] ?: return emptyList()
        val plaintext = secretBox.decrypt(enc) ?: return emptyList()
        return parsePairedList(plaintext)
    }

    private fun writeEncryptedList(prefs: androidx.datastore.preferences.core.MutablePreferences, list: List<PairedPc>) {
        prefs.remove(LEGACY_PLAIN_JSON)
        val persistent = list.filter { it.remembered }
        if (persistent.isEmpty()) {
            prefs.remove(PAIRED_ENCRYPTED)
        } else {
            prefs[PAIRED_ENCRYPTED] = secretBox.encrypt(serializePairedList(persistent))
        }
    }

    companion object {
        private val DEVICE_ID = stringPreferencesKey("device_id")
        private val LEGACY_PLAIN_JSON = stringPreferencesKey("paired_pcs_json")
        internal val PAIRED_ENCRYPTED = stringPreferencesKey("paired_pcs_enc_v1")

        internal fun serializePairedList(list: List<PairedPc>): String = buildJsonArray {
            list.filter { it.remembered }.forEach { pc ->
                add(buildJsonObject {
                    put("pcId", pc.pcId)
                    put("pcName", pc.pcName)
                    put("host", pc.host)
                    put("port", pc.port)
                    put("certSha256Hex", pc.certSha256Hex)
                    put("deviceToken", pc.deviceToken)
                    put("lastRoute", pc.lastRoute.wireName)
                })
            }
        }.toString()

        internal fun parsePairedList(raw: String): List<PairedPc> {
            if (raw.isBlank()) return emptyList()
            val array = runCatching { Json.parseToJsonElement(raw) as? JsonArray }.getOrNull() ?: return emptyList()
            return array.mapNotNull { elem ->
                val obj = elem as? JsonObject ?: return@mapNotNull null
                fun str(k: String) = (obj[k] as? JsonPrimitive)?.takeIf { it.isString }?.content
                val pcId = str("pcId")?.takeIf { it.isNotBlank() } ?: return@mapNotNull null
                val pcName = str("pcName")?.takeIf { it.isNotBlank() } ?: "XiaScreen PC"
                val host = str("host")?.takeIf { it.isNotBlank() } ?: return@mapNotNull null
                val port = (obj["port"] as? JsonPrimitive)?.intOrNull?.takeIf { it in 1..65535 } ?: return@mapNotNull null
                val fp = str("certSha256Hex")?.takeIf { isValidSha256Hex(it) } ?: return@mapNotNull null
                val token = str("deviceToken")?.takeIf { it.isNotBlank() } ?: return@mapNotNull null
                val route = DirectRoute.entries.find { it.wireName == str("lastRoute") } ?: DirectRoute.WIFI
                PairedPc(pcId, pcName, host, port, fp, token, remembered = true, lastRoute = route)
            }
        }
    }
}
