package works.dreamteam.xiascreen.direct

import java.io.Closeable
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.net.InetSocketAddress
import java.security.MessageDigest
import java.security.SecureRandom
import java.security.cert.CertificateException
import java.security.cert.X509Certificate
import java.util.Locale
import javax.net.SocketFactory
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLEngine
import javax.net.ssl.SSLEngineResult
import javax.net.ssl.SSLPeerUnverifiedException
import javax.net.ssl.SSLSocket
import javax.net.ssl.X509TrustManager
import java.nio.ByteBuffer

// Strictly pinned X.509 TrustManager: accepts ONLY the exact SHA-256 certificate fingerprint
// obtained from the PC QR invitation or saved paired PC. Never trusts arbitrary certificates.
internal class PinnedCertificateTrustManager(
    expectedSha256Hex: String,
) : X509TrustManager {
    private val expectedDigest: ByteArray

    init {
        require(isValidSha256Hex(expectedSha256Hex)) {
            "Pinned certificate SHA-256 must be 64 hex characters"
        }
        expectedDigest = hexToBytes(expectedSha256Hex.lowercase(Locale.US))
    }

    override fun checkClientTrusted(chain: Array<out X509Certificate>?, authType: String?) {
        throw CertificateException("Client certificate authentication not expected")
    }

    override fun checkServerTrusted(chain: Array<out X509Certificate>?, authType: String?) {
        if (chain.isNullOrEmpty()) {
            throw CertificateException("Server presented no certificate")
        }
        val leaf = chain[0]
        leaf.checkValidity()
        val actualDigest = MessageDigest.getInstance("SHA-256").digest(leaf.encoded)
        if (!MessageDigest.isEqual(actualDigest, expectedDigest)) {
            throw CertificateException("Pinned PC certificate fingerprint mismatch")
        }
    }

    override fun getAcceptedIssuers(): Array<X509Certificate> = emptyArray()
}

internal fun createPinnedTls13Context(expectedSha256Hex: String): SSLContext {
    val trustManager = PinnedCertificateTrustManager(expectedSha256Hex)
    return SSLContext.getInstance("TLSv1.3").apply {
        init(null, arrayOf(trustManager), SecureRandom())
    }
}

internal interface TlsStreamChannel : Closeable {
    val input: InputStream
    val output: OutputStream
    val writeLock: Any
}

internal class TcpPinnedTlsChannel(
    private val socket: SSLSocket,
) : TlsStreamChannel {
    override val input: InputStream = socket.inputStream
    override val output: OutputStream = socket.outputStream
    override val writeLock: Any = Any()

    override fun close() {
        runCatching { socket.close() }
    }
}

internal fun connectPinnedTls13Tcp(
    host: String,
    port: Int,
    expectedSha256Hex: String,
    socketFactory: SocketFactory = SocketFactory.getDefault(),
    connectTimeoutMs: Int = 5_000,
    readTimeoutMs: Int = 10_000,
    onSocketCreated: (Closeable) -> Unit = {},
): TlsStreamChannel {
    require(isValidSha256Hex(expectedSha256Hex)) { "Invalid pinned certificate fingerprint" }
    val expectedBytes = hexToBytes(expectedSha256Hex.lowercase(Locale.US))
    val sslContext = createPinnedTls13Context(expectedSha256Hex)

    val rawSocket = socketFactory.createSocket()
    onSocketCreated(rawSocket)
    try {
        rawSocket.tcpNoDelay = true
        rawSocket.connect(InetSocketAddress(host, port), connectTimeoutMs)
        rawSocket.soTimeout = readTimeoutMs

        val sslSocket = sslContext.socketFactory.createSocket(rawSocket, host, port, true) as SSLSocket
        sslSocket.enabledProtocols = arrayOf("TLSv1.3")
        sslSocket.useClientMode = true
        sslSocket.startHandshake()

        // Re-verify TLS 1.3 protocol and pinned leaf certificate post-handshake.
        val session = sslSocket.session
        if (session.protocol != "TLSv1.3") {
            sslSocket.close()
            throw IOException("Expected TLSv1.3, negotiated ${session.protocol}")
        }
        val peerCert = session.peerCertificates.firstOrNull() as? X509Certificate
            ?: throw SSLPeerUnverifiedException("Missing peer X.509 certificate")
        val actualDigest = MessageDigest.getInstance("SHA-256").digest(peerCert.encoded)
        if (!MessageDigest.isEqual(actualDigest, expectedBytes)) {
            sslSocket.close()
            throw SSLPeerUnverifiedException("Post-handshake pinned certificate mismatch")
        }

        return TcpPinnedTlsChannel(sslSocket)
    } catch (e: Exception) {
        runCatching { rawSocket.close() }
        throw e
    }
}

// Transport-agnostic TLS 1.3 client channel using SSLEngine over any raw InputStream/OutputStream
// (used for USB AOA bulk streams so USB traffic has identical TLS 1.3 + cert pinning security).
internal class StreamEngineTlsChannel(
    private val rawIn: InputStream,
    private val rawOut: OutputStream,
    expectedSha256Hex: String,
    private val onClose: () -> Unit = {},
) : TlsStreamChannel {
    private val expectedBytes = hexToBytes(expectedSha256Hex.lowercase(Locale.US))
    private val sslContext = createPinnedTls13Context(expectedSha256Hex)
    private val engine: SSLEngine = sslContext.createSSLEngine().apply {
        useClientMode = true
        enabledProtocols = arrayOf("TLSv1.3")
    }
    private val engineLock = Any()
    private val netInBuf = ByteBuffer.allocate(maxOf(engine.session.packetBufferSize, 32_768))
    private val netOutBuf = ByteBuffer.allocate(maxOf(engine.session.packetBufferSize, 32_768))
    private var appInBuf = ByteBuffer.allocate(maxOf(engine.session.applicationBufferSize, 32_768)).apply { flip() }
    @Volatile
    private var closed = false

    override val writeLock: Any = Any()

    init {
        engine.beginHandshake()
        runHandshake()
        val session = engine.session
        if (session.protocol != "TLSv1.3") {
            close()
            throw IOException("Expected TLSv1.3 over USB stream, got ${session.protocol}")
        }
        val peerCert = session.peerCertificates.firstOrNull() as? X509Certificate
            ?: throw SSLPeerUnverifiedException("Missing peer X.509 certificate")
        val actualDigest = MessageDigest.getInstance("SHA-256").digest(peerCert.encoded)
        if (!MessageDigest.isEqual(actualDigest, expectedBytes)) {
            close()
            throw SSLPeerUnverifiedException("Pinned PC certificate mismatch on USB stream")
        }
    }

    private fun runHandshake() {
        val emptyApp = ByteBuffer.allocate(0)
        val scratchApp = ByteBuffer.allocate(maxOf(engine.session.applicationBufferSize, 32_768))
        while (engine.handshakeStatus != SSLEngineResult.HandshakeStatus.FINISHED &&
            engine.handshakeStatus != SSLEngineResult.HandshakeStatus.NOT_HANDSHAKING
        ) {
            when (engine.handshakeStatus) {
                SSLEngineResult.HandshakeStatus.NEED_WRAP -> {
                    netOutBuf.clear()
                    val res = engine.wrap(emptyApp, netOutBuf)
                    if (res.status == SSLEngineResult.Status.CLOSED) throw IOException("TLS closed during handshake")
                    netOutBuf.flip()
                    if (netOutBuf.hasRemaining()) {
                        val bytes = ByteArray(netOutBuf.remaining())
                        netOutBuf.get(bytes)
                        rawOut.write(bytes)
                        rawOut.flush()
                    }
                }
                SSLEngineResult.HandshakeStatus.NEED_UNWRAP -> {
                    netInBuf.flip()
                    scratchApp.clear()
                    val res = engine.unwrap(netInBuf, scratchApp)
                    netInBuf.compact()
                    when (res.status) {
                        SSLEngineResult.Status.BUFFER_UNDERFLOW -> {
                            val readBuf = ByteArray(netInBuf.remaining().coerceAtMost(16_384))
                            val n = rawIn.read(readBuf)
                            if (n < 0) throw IOException("EOF during TLS handshake")
                            netInBuf.put(readBuf, 0, n)
                        }
                        SSLEngineResult.Status.CLOSED -> throw IOException("Peer closed during TLS handshake")
                        else -> Unit
                    }
                }
                SSLEngineResult.HandshakeStatus.NEED_TASK -> {
                    while (true) {
                        val task = engine.delegatedTask ?: break
                        task.run()
                    }
                }
                else -> break
            }
        }
    }

    private fun fillAppIn(): Boolean {
        while (!appInBuf.hasRemaining()) {
            val out = ByteBuffer.allocate(maxOf(engine.session.applicationBufferSize, 32_768))
            var status: SSLEngineResult.Status
            synchronized(engineLock) {
                netInBuf.flip()
                val res = engine.unwrap(netInBuf, out)
                netInBuf.compact()
                status = res.status
                if (res.handshakeStatus == SSLEngineResult.HandshakeStatus.NEED_TASK) {
                    while (true) {
                        val task = engine.delegatedTask ?: break
                        task.run()
                    }
                } else if (res.handshakeStatus == SSLEngineResult.HandshakeStatus.NEED_WRAP) {
                    netOutBuf.clear()
                    engine.wrap(ByteBuffer.allocate(0), netOutBuf)
                    netOutBuf.flip()
                    if (netOutBuf.hasRemaining()) {
                        val bytes = ByteArray(netOutBuf.remaining())
                        netOutBuf.get(bytes)
                        rawOut.write(bytes)
                        rawOut.flush()
                    }
                }
            }
            if (out.position() > 0) {
                out.flip()
                appInBuf = out
                return true
            }
            when (status) {
                SSLEngineResult.Status.CLOSED -> return false
                SSLEngineResult.Status.BUFFER_UNDERFLOW -> {
                    val tmp = ByteArray(16_384)
                    val n = rawIn.read(tmp)
                    if (n < 0) return false
                    synchronized(engineLock) {
                        netInBuf.put(tmp, 0, n)
                    }
                }
                else -> Unit
            }
        }
        return true
    }

    override val input: InputStream = object : InputStream() {
        override fun read(): Int {
            val one = ByteArray(1)
            val n = read(one, 0, 1)
            return if (n <= 0) -1 else one[0].toInt() and 0xFF
        }

        override fun read(b: ByteArray, off: Int, len: Int): Int {
            if (len == 0) return 0
            if (!fillAppIn()) return -1
            val take = minOf(len, appInBuf.remaining())
            appInBuf.get(b, off, take)
            return take
        }
    }

    override val output: OutputStream = object : OutputStream() {
        override fun write(b: Int) = write(byteArrayOf(b.toByte()), 0, 1)

        override fun write(b: ByteArray, off: Int, len: Int) {
            if (closed) throw IOException("TLS channel closed")
            val src = ByteBuffer.wrap(b, off, len)
            synchronized(engineLock) {
                while (src.hasRemaining()) {
                    netOutBuf.clear()
                    val res = engine.wrap(src, netOutBuf)
                    if (res.status == SSLEngineResult.Status.CLOSED) throw IOException("TLS channel closed")
                    netOutBuf.flip()
                    if (netOutBuf.hasRemaining()) {
                        val encrypted = ByteArray(netOutBuf.remaining())
                        netOutBuf.get(encrypted)
                        rawOut.write(encrypted)
                    }
                }
            }
        }

        override fun flush() {
            synchronized(engineLock) { rawOut.flush() }
        }
    }

    override fun close() {
        if (closed) return
        closed = true
        runCatching {
            synchronized(engineLock) {
                engine.closeOutbound()
                netOutBuf.clear()
                engine.wrap(ByteBuffer.allocate(0), netOutBuf)
                netOutBuf.flip()
                if (netOutBuf.hasRemaining()) {
                    val bytes = ByteArray(netOutBuf.remaining())
                    netOutBuf.get(bytes)
                    rawOut.write(bytes)
                    rawOut.flush()
                }
            }
        }
        runCatching { rawIn.close() }
        runCatching { rawOut.close() }
        runCatching { onClose() }
    }
}
