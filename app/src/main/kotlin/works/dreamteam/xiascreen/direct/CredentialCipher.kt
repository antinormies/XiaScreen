package works.dreamteam.xiascreen.direct

import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import java.security.KeyStore
import java.security.SecureRandom
import java.util.Base64
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

internal interface SecretBox {
    fun encrypt(plaintext: String): String
    fun decrypt(ciphertext: String): String?
}

// Hardware-backed Android Keystore AES-256-GCM encryption for saved pairing credentials.
internal class AndroidKeystoreSecretBox(
    private val keyAlias: String = DEFAULT_KEY_ALIAS,
) : SecretBox {
    @Synchronized
    private fun getOrCreateKey(): SecretKey {
        val ks = KeyStore.getInstance(ANDROID_KEYSTORE).apply { load(null) }
        val existing = ks.getKey(keyAlias, null) as? SecretKey
        if (existing != null) return existing

        val generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, ANDROID_KEYSTORE)
        val spec = KeyGenParameterSpec.Builder(
            keyAlias,
            KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT,
        )
            .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
            .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
            .setKeySize(256)
            .setRandomizedEncryptionRequired(true)
            .build()
        generator.init(spec)
        return generator.generateKey()
    }

    override fun encrypt(plaintext: String): String {
        val cipher = Cipher.getInstance(TRANSFORMATION)
        cipher.init(Cipher.ENCRYPT_MODE, getOrCreateKey())
        val iv = cipher.iv
        val encrypted = cipher.doFinal(plaintext.toByteArray(Charsets.UTF_8))
        return formatPayload(iv, encrypted)
    }

    override fun decrypt(ciphertext: String): String? {
        val (iv, body) = parsePayload(ciphertext) ?: return null
        return runCatching {
            val cipher = Cipher.getInstance(TRANSFORMATION)
            cipher.init(Cipher.DECRYPT_MODE, getOrCreateKey(), GCMParameterSpec(GCM_TAG_BITS, iv))
            cipher.doFinal(body).toString(Charsets.UTF_8)
        }.getOrNull()
    }

    companion object {
        private const val ANDROID_KEYSTORE = "AndroidKeyStore"
        private const val DEFAULT_KEY_ALIAS = "works.dreamteam.xiascreen.paired_pc_key_v1"
        private const val TRANSFORMATION = "AES/GCM/NoPadding"
        private const val GCM_TAG_BITS = 128
        private const val VERSION_PREFIX = "v1:"

        internal fun formatPayload(iv: ByteArray, body: ByteArray): String {
            val enc = Base64.getEncoder()
            return "$VERSION_PREFIX${enc.encodeToString(iv)}:${enc.encodeToString(body)}"
        }

        internal fun parsePayload(raw: String): Pair<ByteArray, ByteArray>? {
            if (!raw.startsWith(VERSION_PREFIX)) return null
            val parts = raw.removePrefix(VERSION_PREFIX).split(':')
            if (parts.size != 2) return null
            return runCatching {
                val dec = Base64.getDecoder()
                val iv = dec.decode(parts[0])
                val body = dec.decode(parts[1])
                if (iv.size != 12 || body.size < 16) return null
                iv to body
            }.getOrNull()
        }
    }
}

// Pure JVM AES-256-GCM SecretBox used in unit tests where AndroidKeyStore is unavailable.
internal class InMemoryAesGcmSecretBox(
    keyBytes: ByteArray = ByteArray(32).also { SecureRandom().nextBytes(it) },
) : SecretBox {
    private val key = SecretKeySpec(keyBytes.copyOf(32), "AES")
    private val rng = SecureRandom()

    override fun encrypt(plaintext: String): String {
        val iv = ByteArray(12).also { rng.nextBytes(it) }
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.ENCRYPT_MODE, key, GCMParameterSpec(128, iv))
        val body = cipher.doFinal(plaintext.toByteArray(Charsets.UTF_8))
        return AndroidKeystoreSecretBox.formatPayload(iv, body)
    }

    override fun decrypt(ciphertext: String): String? {
        val (iv, body) = AndroidKeystoreSecretBox.parsePayload(ciphertext) ?: return null
        return runCatching {
            val cipher = Cipher.getInstance("AES/GCM/NoPadding")
            cipher.init(Cipher.DECRYPT_MODE, key, GCMParameterSpec(128, iv))
            cipher.doFinal(body).toString(Charsets.UTF_8)
        }.getOrNull()
    }
}
