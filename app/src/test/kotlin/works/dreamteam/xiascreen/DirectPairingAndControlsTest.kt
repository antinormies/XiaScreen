package works.dreamteam.xiascreen

import androidx.datastore.core.DataStore
import androidx.datastore.preferences.core.Preferences
import androidx.datastore.preferences.core.edit
import androidx.datastore.preferences.core.emptyPreferences
import androidx.lifecycle.viewModelScope
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.Closeable
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.io.PipedInputStream
import java.io.PipedOutputStream
import java.net.InetAddress
import java.net.Socket
import java.security.cert.CertificateException
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference
import javax.net.SocketFactory
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.asCoroutineDispatcher
import kotlinx.coroutines.async
import kotlinx.coroutines.cancel
import kotlinx.coroutines.cancelAndJoin
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.test.StandardTestDispatcher
import kotlinx.coroutines.test.advanceTimeBy
import kotlinx.coroutines.test.resetMain
import kotlinx.coroutines.test.runCurrent
import kotlinx.coroutines.test.runTest
import kotlinx.coroutines.test.setMain
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import works.dreamteam.xiascreen.direct.CODEC_FOURCC_H264
import works.dreamteam.xiascreen.direct.CODEC_FOURCC_OPUS
import works.dreamteam.xiascreen.direct.DIRECT_FLAG_KEYFRAME
import works.dreamteam.xiascreen.direct.DIRECT_TYPE_AUDIO_CONFIG
import works.dreamteam.xiascreen.direct.DIRECT_TYPE_AUDIO_PACKET
import works.dreamteam.xiascreen.direct.DIRECT_TYPE_CONTROL_JSON
import works.dreamteam.xiascreen.direct.DIRECT_TYPE_VIDEO_CONFIG
import works.dreamteam.xiascreen.direct.DIRECT_TYPE_VIDEO_PACKET
import works.dreamteam.xiascreen.direct.DirectClient
import works.dreamteam.xiascreen.direct.DirectRoute
import works.dreamteam.xiascreen.direct.DirectSessionSnapshot
import works.dreamteam.xiascreen.direct.InMemoryAesGcmSecretBox
import works.dreamteam.xiascreen.direct.PairOutcome
import works.dreamteam.xiascreen.direct.PairedPc
import works.dreamteam.xiascreen.direct.PairedPcStore
import works.dreamteam.xiascreen.direct.PinnedCertificateTrustManager
import works.dreamteam.xiascreen.direct.PlaybackAudioCapture
import works.dreamteam.xiascreen.direct.ProbeOutcome
import works.dreamteam.xiascreen.direct.SurfaceEncoderCandidate
import works.dreamteam.xiascreen.direct.TlsStreamChannel
import works.dreamteam.xiascreen.direct.UsbNetworkDetector
import works.dreamteam.xiascreen.direct.VideoStreamEncoder
import works.dreamteam.xiascreen.direct.computeVerifyCode
import works.dreamteam.xiascreen.direct.formatShortFingerprint
import works.dreamteam.xiascreen.direct.parsePairingUri
import works.dreamteam.xiascreen.direct.readDirectFrame
import works.dreamteam.xiascreen.direct.writeAudioConfig
import works.dreamteam.xiascreen.direct.writeAudioPacket
import works.dreamteam.xiascreen.direct.writeControlJson
import works.dreamteam.xiascreen.direct.writeVideoConfig
import works.dreamteam.xiascreen.direct.writeVideoPacket

@OptIn(ExperimentalCoroutinesApi::class)
class DirectPairingAndControlsTest {
    private val sampleFp = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

    @Test
    fun parsesValidPairingUriAndRejectsMalformedOrUnsafeInputs() {
        val uri = "xiascreen://pair/v1?h=192.168.1.42&p=18766&fp=$sampleFp&t=secretToken12345&n=Dani%20Linux"
        val parsed = parsePairingUri(uri)
        assertNotNull(parsed)
        assertEquals("192.168.1.42", parsed!!.host)
        assertEquals(18766, parsed.port)
        assertEquals(sampleFp, parsed.certSha256Hex)
        assertEquals("secretToken12345", parsed.token)
        assertEquals("Dani Linux", parsed.pcName)
        assertEquals("0123-4567-89AB-CDEF", formatShortFingerprint(parsed.certSha256Hex))

        // Reject invalid schemes, fingerprints, ports, whitespace hosts, and short tokens.
        assertNull(parsePairingUri("http://192.168.1.42:18766"))
        assertNull(parsePairingUri("xiascreen://pair/v1?h=192.168.1.42&p=18766&fp=short&t=secretToken12345"))
        assertNull(parsePairingUri("xiascreen://pair/v1?h=192.168.1.42&p=70000&fp=$sampleFp&t=secretToken12345"))
        assertNull(parsePairingUri("xiascreen://pair/v1?h=bad%20host&p=18766&fp=$sampleFp&t=secretToken12345"))
        assertNull(parsePairingUri("xiascreen://pair/v1?h=192.168.1.42&p=18766&fp=$sampleFp&t=short"))
    }

    @Test
    fun verifyCodeIsDeterministicAndSensitiveToAllInputs() {
        val code1 = computeVerifyCode(sampleFp, "and-1", "nonce-abc", "tok-12345678")
        val code2 = computeVerifyCode(sampleFp.uppercase(), "and-1", "nonce-abc", "tok-12345678")
        val codeDiff = computeVerifyCode(sampleFp, "and-1", "nonce-xyz", "tok-12345678")
        assertEquals(code1, code2)
        assertEquals(7, code1.length)
        assertEquals('-', code1[3])
        assertFalse(code1 == codeDiff)
    }

    @Test
    fun directProtocolRoundTripsControlVideoAndAudioFramesAndRejectsBadHeaders() {
        val out = ByteArrayOutputStream()
        writeControlJson(out, """{"type":"ping","tsUs":7}""")
        writeVideoConfig(out, CODEC_FOURCC_H264, 1920, 1080, byteArrayOf(0, 0, 0, 1, 0x67))
        writeVideoPacket(out, 16667L, true, byteArrayOf(0, 0, 0, 1, 0x65))
        val head = PlaybackAudioCapture.buildStandardOpusHead()
        writeAudioConfig(out, CODEC_FOURCC_OPUS, head)
        writeAudioPacket(out, 20000L, byteArrayOf(0xF8.toByte(), 1, 2))

        val input = ByteArrayInputStream(out.toByteArray())
        val f1 = readDirectFrame(input)!!
        assertEquals(DIRECT_TYPE_CONTROL_JSON, f1.type)
        assertEquals("""{"type":"ping","tsUs":7}""", f1.payload.toString(Charsets.UTF_8))

        val f2 = readDirectFrame(input)!!
        assertEquals(DIRECT_TYPE_VIDEO_CONFIG, f2.type)
        assertEquals(17, f2.payload.size)

        val f3 = readDirectFrame(input)!!
        assertEquals(DIRECT_TYPE_VIDEO_PACKET, f3.type)
        assertEquals(DIRECT_FLAG_KEYFRAME, f3.flags)

        val f4 = readDirectFrame(input)!!
        assertEquals(DIRECT_TYPE_AUDIO_CONFIG, f4.type)
        assertEquals(23, f4.payload.size)

        val f5 = readDirectFrame(input)!!
        assertEquals(DIRECT_TYPE_AUDIO_PACKET, f5.type)
        assertNull(readDirectFrame(input))

        // Invalid protocol version throws IOException.
        assertThrows(IOException::class.java) {
            readDirectFrame(ByteArrayInputStream(byteArrayOf(99, 1, 0, 0, 0, 0, 0, 0)))
        }
    }

    @Test
    fun pinnedTrustManagerRejectsInvalidPinAndEmptyChain() {
        assertThrows(IllegalArgumentException::class.java) { PinnedCertificateTrustManager("not-a-pin") }
        val tm = PinnedCertificateTrustManager(sampleFp)
        assertThrows(CertificateException::class.java) { tm.checkServerTrusted(emptyArray(), "ECDHE_ECDSA") }
        assertThrows(CertificateException::class.java) { tm.checkClientTrusted(emptyArray(), "ECDHE_ECDSA") }
        assertEquals(0, tm.acceptedIssuers.size)
    }

    @Test
    fun opusHeadBuilderAndAndroidWrapperExtractorProduceStandard19ByteHeader() {
        val standard = PlaybackAudioCapture.buildStandardOpusHead(2, 48_000)
        assertEquals(19, standard.size)
        assertEquals("OpusHead", standard.copyOfRange(0, 8).toString(Charsets.US_ASCII))
        assertEquals(2, standard[9].toInt())

        val wrapped = "AOPUSHDR".toByteArray() + byteArrayOf(19, 0, 0, 0, 0, 0, 0, 0) + standard + byteArrayOf(0, 1, 2)
        val extracted = PlaybackAudioCapture.extractOpusHead(wrapped)
        assertNotNull(extracted)
        assertArrayEquals(standard, extracted)
    }

    @Test
    fun pairedPcStoreEncryptsCredentialsAndPreventsSessionOnlyResurrection() = runTest {
        val dataStore = MemoryDataStore()
        val secretBox = InMemoryAesGcmSecretBox()
        val store = PairedPcStore(dataStore, secretBox)
        val deviceId = store.getOrCreateDeviceId()
        assertTrue(deviceId.startsWith("and-"))
        assertEquals(deviceId, store.getOrCreateDeviceId())

        val persistent = PairedPc("pc-1", "Home Linux", "192.168.1.10", 18766, sampleFp, "super-secret-tok-a", remembered = true)
        val sessionOnly = PairedPc("pc-2", "Guest Laptop", "192.168.1.11", 18766, sampleFp, "temp-tok-b", remembered = false)
        store.save(persistent)
        store.save(sessionOnly)
        assertEquals(2, store.pairedPcs.first().size)

        // Stored DataStore value must be encrypted (v1:...) and MUST NEVER contain plaintext deviceToken or pcName.
        val rawStored = dataStore.data.value[PairedPcStore.PAIRED_ENCRYPTED]
        assertNotNull(rawStored)
        assertTrue(rawStored!!.startsWith("v1:"))
        assertFalse(rawStored.contains("super-secret-tok-a"))
        assertFalse(rawStored.contains("Home Linux"))
        assertFalse(rawStored.contains("temp-tok-b"))

        // Session-only PC clears cleanly without touching persistent trust.
        store.clearSessionOnly()
        assertEquals(listOf("pc-1"), store.pairedPcs.first().map { it.pcId })

        // Reloading with the same key recovers the remembered PC.
        val reloaded = PairedPcStore(dataStore, secretBox)
        assertEquals(listOf("pc-1"), reloaded.pairedPcs.first().map { it.pcId })
        assertEquals("super-secret-tok-a", reloaded.pairedPcs.first().first().deviceToken)

        // Replacing a remembered PC with session-only MUST erase the persistent copy (no resurrection after clear/reload!).
        reloaded.save(persistent.copy(deviceToken = "ephemeral-tok-c", remembered = false))
        assertEquals("ephemeral-tok-c", reloaded.pairedPcs.first().single().deviceToken)
        assertFalse(reloaded.pairedPcs.first().single().remembered)
        reloaded.clearSessionOnly()
        assertTrue(reloaded.pairedPcs.first().isEmpty())
        val afterRestart = PairedPcStore(dataStore, secretBox)
        assertTrue(afterRestart.pairedPcs.first().isEmpty())

        // Tampered ciphertext fails closed cleanly.
        afterRestart.save(persistent)
        dataStore.edit { prefs ->
            prefs[PairedPcStore.PAIRED_ENCRYPTED] = "v1:AAAA:tampered"
        }
        assertTrue(PairedPcStore(dataStore, secretBox).pairedPcs.first().isEmpty())
    }

    @Test
    fun usbNetworkDetectorRejectsPlainEthernetAndAcceptsVerifiedUsbOnly() {
        // Plain Ethernet (eth0 without TRANSPORT_USB) must be rejected.
        assertFalse(
            UsbNetworkDetector.isVerifiedUsbNetwork(
                hasWifi = false,
                hasCellular = false,
                hasUsbTransport = false,
                interfaceName = "eth0",
                hasLocalIpv4 = true,
            ),
        )
        // Wi-Fi and cellular are always rejected even if interface name looks unusual.
        assertFalse(UsbNetworkDetector.isVerifiedUsbNetwork(true, false, true, "usb0", true))
        assertFalse(UsbNetworkDetector.isVerifiedUsbNetwork(false, true, true, "usb0", true))
        // Missing local IPv4 is rejected.
        assertFalse(UsbNetworkDetector.isVerifiedUsbNetwork(false, false, true, "usb0", false))

        // Verified TRANSPORT_USB or usb*/rndis*/ncm* with private/link-local IPv4 is accepted.
        assertTrue(UsbNetworkDetector.isVerifiedUsbNetwork(false, false, true, "eth1", true))
        assertTrue(UsbNetworkDetector.isVerifiedUsbNetwork(false, false, false, "usb0", true))
        assertTrue(UsbNetworkDetector.isVerifiedUsbNetwork(false, false, false, "rndis0", true))
        assertTrue(UsbNetworkDetector.isVerifiedUsbNetwork(false, false, false, "ncm0", true))

        // Target host validation accepts private/link-local IPv4 only.
        assertTrue(UsbNetworkDetector.isPrivateOrLinkLocalIpv4("192.168.42.10"))
        assertTrue(UsbNetworkDetector.isPrivateOrLinkLocalIpv4("10.0.0.2"))
        assertTrue(UsbNetworkDetector.isPrivateOrLinkLocalIpv4("172.16.5.1"))
        assertTrue(UsbNetworkDetector.isPrivateOrLinkLocalIpv4("169.254.1.2"))
        assertFalse(UsbNetworkDetector.isPrivateOrLinkLocalIpv4("8.8.8.8"))
        assertFalse(UsbNetworkDetector.isPrivateOrLinkLocalIpv4("172.32.0.1"))
        assertFalse(UsbNetworkDetector.isPrivateOrLinkLocalIpv4("example.com"))
    }

    @Test
    fun surfaceEncoderSelectionPrefersCapableHardwareAndCapsRepeatRate() {
        val candidates = listOf(
            SurfaceEncoderCandidate("c2.sw.avc", isSoftwareOnly = true, alignment = 16) { w, h, f ->
                w <= 3840 && h <= 3840 && f <= 60.0
            },
            SurfaceEncoderCandidate("c2.hw.low", isSoftwareOnly = false, alignment = 16) { w, h, f ->
                w <= 1920 && h <= 1920 && f <= 30.0
            },
            SurfaceEncoderCandidate("c2.hw.high", isSoftwareOnly = false, alignment = 8) { w, h, f ->
                w <= 3840 && h <= 3840 && f <= 60.0
            },
        )
        // Picks hardware encoder supporting 1440x2560 @ 60 (skips software and weak hardware).
        val (name1, align1) = VideoStreamEncoder.selectSurfaceEncoderCandidate(candidates, 1440, 2560, 60)
        assertEquals("c2.hw.high", name1)
        assertEquals(8, align1)

        // If no hardware encoder supports 2160p @ 60, falls back to software encoder that does.
        val limitedHw = listOf(candidates[0], candidates[1])
        val (name2, _) = VideoStreamEncoder.selectSurfaceEncoderCandidate(limitedHw, 2160, 3840, 60)
        assertEquals("c2.sw.avc", name2)

        // Repeat-frame interval never exceeds the target FPS cap and stays gentle.
        assertEquals(200_000L, VideoStreamEncoder.computeRepeatFrameAfterUs(60))
        assertEquals(200_000L, VideoStreamEncoder.computeRepeatFrameAfterUs(24))
        assertEquals(1_000_000L, VideoStreamEncoder.computeRepeatFrameAfterUs(1))
    }

    @Test
    fun directClientPairsOverUsbAoaChannelAndProbesReachability() = runTest {
        val inv = parsePairingUri("xiascreen://pair/v1?h=127.0.0.1&p=18766&fp=$sampleFp&t=aoaInviteTok99&n=UsbWorkstation")!!
        val c2sIn = PipedInputStream(65_536)
        val c2sOut = PipedOutputStream(c2sIn)
        val s2cIn = PipedInputStream(65_536)
        val s2cOut = PipedOutputStream(s2cIn)

        val channel = object : TlsStreamChannel {
            override val input: InputStream = s2cIn
            override val output: OutputStream = c2sOut
            override val writeLock: Any = Any()
            override fun close() {
                runCatching { c2sOut.close() }
                runCatching { s2cIn.close() }
            }
        }

        var observedCode: String? = null
        val clientTask = async(Dispatchers.IO) {
            DirectClient.pairOverChannel(
                channel = channel,
                invitation = inv,
                deviceId = "and-aoa-test",
                deviceName = "Pixel Test",
                remember = false,
                route = DirectRoute.USB_AOA,
                onVerifyCodeReady = { observedCode = it },
            )
        }

        // Mock PC side responding over the AOA TLS pipe.
        val reqFrame = readDirectFrame(c2sIn)!!
        val reqObj = Json.parseToJsonElement(reqFrame.payload.toString(Charsets.UTF_8)) as JsonObject
        val nonce = (reqObj["clientNonce"] as JsonPrimitive).content
        val expectedSas = computeVerifyCode(sampleFp, "and-aoa-test", nonce, "aoaInviteTok99")
        writeControlJson(
            s2cOut,
            """{"type":"pair_challenge","pcId":"pc-usb-1","pcName":"UsbWorkstation","verifyCode":"$expectedSas","pendingApproval":true}""",
        )
        writeControlJson(
            s2cOut,
            """{"type":"pair_result","approved":true,"pcId":"pc-usb-1","pcName":"UsbWorkstation","deviceToken":"aoa-issued-tok"}""",
        )

        val outcome = clientTask.await()
        assertTrue(outcome is PairOutcome.Paired)
        val paired = (outcome as PairOutcome.Paired).pc
        assertEquals(DirectRoute.USB_AOA, paired.lastRoute)
        assertEquals(expectedSas, observedCode)
        assertEquals("aoa-issued-tok", paired.deviceToken)
        assertFalse(paired.remembered)

        // Probe reachability test (ok=true).
        val pC2sIn = PipedInputStream(4096)
        val pC2sOut = PipedOutputStream(pC2sIn)
        val pS2cIn = PipedInputStream(4096)
        val pS2cOut = PipedOutputStream(pS2cIn)
        val probeChan = object : TlsStreamChannel {
            override val input: InputStream = pS2cIn
            override val output: OutputStream = pC2sOut
            override val writeLock: Any = Any()
            override fun close() {
                runCatching { pC2sOut.close() }
                runCatching { pS2cIn.close() }
            }
        }
        val probeTask = async(Dispatchers.IO) {
            DirectClient.probePairedPc(probeChan, paired, "and-aoa-test", DirectRoute.USB_AOA)
        }
        val probeReq = readDirectFrame(pC2sIn)!!
        assertTrue(probeReq.payload.toString(Charsets.UTF_8).contains(""""type":"probe_request""""))
        assertTrue(probeReq.payload.toString(Charsets.UTF_8).contains(""""transport":"usb_aoa""""))
        writeControlJson(pS2cOut, """{"type":"probe_result","ok":true,"pcName":"UsbWorkstation","busy":false}""")
        val probeRes = probeTask.await()
        assertTrue(probeRes is ProbeOutcome.Reachable)
        assertEquals("UsbWorkstation", (probeRes as ProbeOutcome.Reachable).pcName)
    }

    @Test
    fun probeRouteAndPairingRunOffMainThreadCloseOnCancelAndSurfaceNullMessageErrors() {
        val mainExec = Executors.newSingleThreadExecutor { r -> Thread(r, "FakeMainThread") }
        val ioExec = Executors.newSingleThreadExecutor { r -> Thread(r, "FakeIoThread") }
        val mainDispatcher = mainExec.asCoroutineDispatcher()
        val ioDispatcher = ioExec.asCoroutineDispatcher()
        val peer = PairedPc("pc-1", "TestPC", "192.168.1.20", 18766, sampleFp, "tok-1", remembered = false)

        try {
            // 1. Both blocking channel open and probe I/O MUST execute on ioDispatcher, never on Main.
            runBlocking(mainDispatcher) {
                val openThread = AtomicReference<String>("")
                val closed = AtomicBoolean(false)
                val c2sIn = PipedInputStream(4096)
                val c2sOut = PipedOutputStream(c2sIn)
                val s2cIn = PipedInputStream(4096)
                val s2cOut = PipedOutputStream(s2cIn)
                val responder = Thread({
                    readDirectFrame(c2sIn)
                    writeControlJson(s2cOut, """{"type":"probe_result","ok":true,"pcName":"TestPC","busy":false}""")
                }, "MockProbeServer").apply { start() }

                val outcome = DirectClient.probeRouteOnIo(
                    pc = peer,
                    deviceId = "and-main-check",
                    route = DirectRoute.WIFI,
                    routeLabel = "Wi-Fi",
                    ioDispatcher = ioDispatcher,
                ) { onResource ->
                    openThread.set(Thread.currentThread().name)
                    val ch = object : TlsStreamChannel {
                        override val input: InputStream = s2cIn
                        override val output: OutputStream = c2sOut
                        override val writeLock: Any = Any()
                        override fun close() {
                            closed.set(true)
                            runCatching { c2sOut.close() }
                            runCatching { s2cIn.close() }
                        }
                    }
                    onResource(ch)
                    ch
                }
                responder.join(2_000)
                assertTrue("Expected IO thread, got ${openThread.get()}", openThread.get().startsWith("FakeIoThread"))
                assertFalse(openThread.get().startsWith("FakeMainThread"))
                assertTrue(outcome is ProbeOutcome.Reachable)
                assertTrue(closed.get())
            }

            // 2. Null-message exception during open surfaces its exception class name cleanly.
            runBlocking(mainDispatcher) {
                val outcome = DirectClient.probeRouteOnIo(
                    pc = peer,
                    deviceId = "and-main-check",
                    route = DirectRoute.WIFI,
                    routeLabel = "Wi-Fi",
                    ioDispatcher = ioDispatcher,
                ) {
                    throw IOException() // deliberately null message
                }
                assertTrue(outcome is ProbeOutcome.Failed)
                val reason = (outcome as ProbeOutcome.Failed).reason
                assertTrue("Expected exception class name in '$reason'", reason.contains("IOException"))
            }

            // 3. Coroutine cancellation closes an in-flight resource immediately and propagates CancellationException.
            runBlocking(mainDispatcher) {
                val enteredOpen = CompletableDeferred<Unit>()
                val resourceClosed = CountDownLatch(1)
                var sawCancellation = false
                val job = launch {
                    try {
                        DirectClient.probeRouteOnIo(
                            pc = peer,
                            deviceId = "and-main-check",
                            route = DirectRoute.WIFI,
                            routeLabel = "Wi-Fi",
                            ioDispatcher = ioDispatcher,
                        ) { onResource ->
                            val raw = Closeable { resourceClosed.countDown() }
                            onResource(raw)
                            enteredOpen.complete(Unit)
                            assertTrue(resourceClosed.await(2, TimeUnit.SECONDS))
                            throw IOException("Socket closed by cancellation")
                        }
                    } catch (_: CancellationException) {
                        sawCancellation = true
                    }
                }
                enteredOpen.await()
                job.cancelAndJoin()
                assertEquals(0L, resourceClosed.count)
                assertTrue(sawCancellation)
            }

            // 4. pairWithSocketFactory also runs socket creation strictly on ioDispatcher, never Main.
            runBlocking(mainDispatcher) {
                val socketThread = AtomicReference<String>("")
                val inv = parsePairingUri("xiascreen://pair/v1?h=127.0.0.1&p=18766&fp=$sampleFp&t=pairTok12345&n=TestPC")!!
                val factory = object : SocketFactory() {
                    override fun createSocket(): Socket {
                        socketThread.set(Thread.currentThread().name)
                        throw IOException("refused")
                    }
                    override fun createSocket(host: String?, port: Int) = createSocket()
                    override fun createSocket(host: String?, port: Int, localHost: InetAddress?, localPort: Int) = createSocket()
                    override fun createSocket(host: InetAddress?, port: Int) = createSocket()
                    override fun createSocket(address: InetAddress?, port: Int, localAddress: InetAddress?, localPort: Int) = createSocket()
                }
                val res = DirectClient.pairWithSocketFactory(
                    invitation = inv,
                    deviceId = "and-main-check",
                    deviceName = "Phone",
                    remember = false,
                    socketFactory = factory,
                    route = DirectRoute.WIFI,
                    ioDispatcher = ioDispatcher,
                )
                assertTrue("Expected IO thread, got ${socketThread.get()}", socketThread.get().startsWith("FakeIoThread"))
                assertFalse(socketThread.get().startsWith("FakeMainThread"))
                assertTrue(res is PairOutcome.Failed)
                assertTrue((res as PairOutcome.Failed).reason.contains("refused"))
            }
        } finally {
            mainDispatcher.close()
            ioDispatcher.close()
            mainExec.shutdownNow()
            ioExec.shutdownNow()
        }
    }

    @Test
    fun consumerModeChecksConnectionWithoutAdbPairsByRouteAndRechecksLiveWifi() = runTest {
        Dispatchers.setMain(StandardTestDispatcher(testScheduler))
        var adbReads = 0
        var liveWifi = WifiLink(5180, 6, -52, 240) // Strong 5 GHz initially
        val directFlow = MutableStateFlow(DirectSessionSnapshot())
        var appliedSelection: StreamSelection? = null
        var stoppedDirect = false
        var pairedRouteSeen: DirectRoute? = null
        var checkedRouteSeen: SetupTransport? = null
        var checkedPeerSeen: PairedPc? = null
        var nextCheckOutcome: DirectCheckOutcome = DirectCheckOutcome.Failed(
            ConnectionIssue.UNREACHABLE,
            "No PC is paired yet.",
        )

        val pcStore = PairedPcStore(MemoryDataStore(), InMemoryAesGcmSecretBox())
        val viewModel = CompanionViewModel(
            statusSource = CompanionStatusSource {
                adbReads += 1
                StatusRead.Failed(ConnectionIssue.UNREACHABLE)
            },
            preferences = CompanionPreferences(MemoryDataStore()),
            wifiReader = WifiLinkReader { liveWifi },
            pairedPcStore = pcStore,
            pairRunner = DirectPairRunner { inv, route, _, _, remember, onCode ->
                pairedRouteSeen = route
                onCode("654-321")
                PairOutcome.Paired(
                    PairedPc("pc-99", inv.pcName, inv.host, inv.port, inv.certSha256Hex, "tok-secret", remember, route),
                )
            },
            directSessionFlow = directFlow,
            directControlApplier = { sel ->
                appliedSelection = sel
                true
            },
            directStopper = {
                stoppedDirect = true
                directFlow.value = DirectSessionSnapshot()
            },
            directReachabilityChecker = DirectReachabilityChecker { transport, peer, _, _ ->
                checkedRouteSeen = transport
                checkedPeerSeen = peer
                nextCheckOutcome
            },
            elapsedMillis = { testScheduler.currentTime },
        )

        try {
            val monitorJob = backgroundScope.launch { viewModel.monitorConnection() }
            runCurrent()
            advanceTimeBy(2_500)
            runCurrent()
            // Default consumer mode (advancedAdbMode=false) must NOT poll ADB loopback.
            assertEquals(0, adbReads)
            assertEquals(liveWifi, viewModel.state.value.liveWifi)

            // Consumer "Check connection" when NOT paired immediately surfaces a specific not-paired failure.
            viewModel.onAction(XiaScreenAction.SelectTransport(SetupTransport.WIFI))
            viewModel.onAction(XiaScreenAction.Retry)
            runCurrent()
            assertEquals(0, adbReads)
            assertEquals(SetupTransport.WIFI, checkedRouteSeen)
            assertNull(checkedPeerSeen)
            assertFalse(viewModel.state.value.isChecking)
            assertEquals(ConnectionIssue.UNREACHABLE, viewModel.state.value.issue)
            assertEquals("No PC is paired yet.", viewModel.state.value.directStatusDetail)

            // Pair a PC over Wi-Fi with explicit opt-in remember=true.
            val inv = parsePairingUri("xiascreen://pair/v1?h=192.168.1.50&p=18766&fp=$sampleFp&t=inviteToken99&n=StudioPC")!!
            viewModel.onAction(XiaScreenAction.PairWithInvitation(inv, remember = true, route = DirectRoute.WIFI))
            runCurrent()
            assertEquals(DirectRoute.WIFI, pairedRouteSeen)
            assertEquals(1, viewModel.state.value.pairedPcs.size)
            assertEquals("pc-99", viewModel.state.value.selectedPc?.pcId)

            // Consumer "Check connection" probes the selected paired PC & route without touching ADB loopback.
            nextCheckOutcome = DirectCheckOutcome.Ready(SetupTransport.WIFI, "StudioPC reachable")
            viewModel.onAction(XiaScreenAction.Retry)
            runCurrent()
            assertEquals(0, adbReads)
            assertEquals(SetupTransport.WIFI, checkedRouteSeen)
            assertEquals("pc-99", checkedPeerSeen?.pcId)
            assertFalse(viewModel.state.value.isChecking)
            assertEquals(ConnectionState.IDLE, viewModel.state.value.connectionState)
            assertEquals(SetupTransport.WIFI, viewModel.state.value.observedTransport)
            assertEquals("StudioPC reachable", viewModel.state.value.directStatusDetail)

            // Failed reachability check reports actionable recovery issue without hanging in Checking state.
            nextCheckOutcome = DirectCheckOutcome.Failed(ConnectionIssue.UNREACHABLE, "PC offline")
            viewModel.onAction(XiaScreenAction.Retry)
            runCurrent()
            assertEquals(0, adbReads)
            assertFalse(viewModel.state.value.isChecking)
            assertEquals(ConnectionIssue.UNREACHABLE, viewModel.state.value.issue)
            assertEquals("PC offline", viewModel.state.value.directStatusDetail)

            // Switching transport clears stale errors/status from the previous method.
            viewModel.onAction(XiaScreenAction.SelectTransport(SetupTransport.USB))
            runCurrent()
            assertNull(viewModel.state.value.issue)
            assertNull(viewModel.state.value.directStatusDetail)
            assertNull(viewModel.state.value.observedTransport)

            // Simulate live direct Wi-Fi streaming with strong 5 GHz controls allowing 2K 60.
            val controls = StreamControls(
                sourceWidth = 1440,
                sourceHeight = 3200,
                autoSize = 1920,
                autoFps = 60,
                selected = StreamSelection(VideoQuality.FHD, 60),
                qualities = listOf(VideoQuality.AUTO, VideoQuality.LOW, VideoQuality.SD, VideoQuality.HD, VideoQuality.FHD, VideoQuality.QHD),
                rates = listOf(24, 30, 60),
                change = ControlChange.READY,
                wifi = liveWifi,
            ).supportedBy { _, _, _ -> true }
            assertTrue(controls.allows(StreamSelection(VideoQuality.QHD, 60)))

            directFlow.value = DirectSessionSnapshot(
                active = true,
                state = ConnectionState.STREAMING,
                route = DirectRoute.WIFI,
                peer = viewModel.state.value.selectedPc,
                sessionId = "direct-1",
                controls = controls,
            )
            runCurrent()

            // Before user taps 2K 60, live Wi-Fi degrades to 2.4 GHz!
            liveWifi = WifiLink(2437, 6, -55, 180)
            viewModel.onAction(XiaScreenAction.ChangeStream(StreamSelection(VideoQuality.QHD, 60)))
            runCurrent()
            // Must reject at submission time without applying 2K 60!
            assertNull(appliedSelection)
            assertTrue(viewModel.state.value.updateFailed)
            assertEquals(WifiBand.GHZ_24, viewModel.state.value.controls?.wifi?.band)
            assertFalse(viewModel.state.value.controls!!.qualities.contains(VideoQuality.QHD))

            // Forgetting the active PC stops direct sharing and removes the PC.
            viewModel.onAction(XiaScreenAction.ForgetPc("pc-99"))
            runCurrent()
            assertTrue(stoppedDirect)
            assertTrue(viewModel.state.value.pairedPcs.isEmpty())

            // Enabling Advanced ADB mode explicitly activates ADB loopback polling.
            viewModel.onAction(XiaScreenAction.SetAdvancedAdbMode(true))
            advanceTimeBy(1_500)
            runCurrent()
            assertTrue(adbReads > 0)

            monitorJob.cancelAndJoin()
        } finally {
            viewModel.viewModelScope.cancel()
            Dispatchers.resetMain()
        }
    }

    private class MemoryDataStore : DataStore<Preferences> {
        override val data = MutableStateFlow(emptyPreferences())
        override suspend fun updateData(transform: suspend (t: Preferences) -> Preferences): Preferences {
            val updated = transform(data.value)
            data.value = updated
            return updated
        }
    }
}
