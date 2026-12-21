package works.dreamteam.xiascreen.direct

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.hardware.display.DisplayManager
import android.hardware.display.VirtualDisplay
import android.hardware.usb.UsbManager
import android.media.MediaFormat
import android.media.projection.MediaProjection
import android.media.projection.MediaProjectionManager
import android.net.Network
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.SystemClock
import androidx.core.app.NotificationCompat
import androidx.core.app.ServiceCompat
import java.io.Closeable
import java.io.IOException
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import works.dreamteam.xiascreen.ConnectionIssue
import works.dreamteam.xiascreen.ConnectionState
import works.dreamteam.xiascreen.ControlChange
import works.dreamteam.xiascreen.FpsSample
import works.dreamteam.xiascreen.MainActivity
import works.dreamteam.xiascreen.PhoneEncoder
import works.dreamteam.xiascreen.R
import works.dreamteam.xiascreen.StreamControls
import works.dreamteam.xiascreen.StreamMetrics
import works.dreamteam.xiascreen.StreamSelection
import works.dreamteam.xiascreen.VideoQuality
import works.dreamteam.xiascreen.WifiLink
import works.dreamteam.xiascreen.WifiMonitor

// Private foreground service owning MediaProjection, one VirtualDisplay, hardware MediaCodec
// surface encoding, optional AudioPlaybackCapture Opus encoding, and the pinned TLS 1.3 transport.
internal class ScreenShareService : Service() {
    private data class CachedVideoConfig(
        val codecFourCc: Int,
        val width: Int,
        val height: Int,
        val csd: ByteArray,
    )

    private data class CachedAudioConfig(
        val codecFourCc: Int,
        val head: ByteArray,
    )

    private val serviceScope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private val phoneEncoder = PhoneEncoder()
    private val stopping = AtomicBoolean(false)
    private val activeAttempt = AtomicLong(0L)
    private val transportGeneration = AtomicLong(0L)
    private val sendPaused = AtomicBoolean(false)
    private val awaitingKeyframeAfterResume = AtomicBoolean(false)
    private val encoderTokenCounter = AtomicLong(0L)
    private val activeEncoderToken = AtomicLong(0L)
    private val lastKeyframeRequestMs = AtomicLong(0L)
    private val reconfigureMutex = Mutex()

    private lateinit var wifiMonitor: WifiMonitor
    private lateinit var usbNetworkDetector: UsbNetworkDetector

    private var mediaProjection: MediaProjection? = null
    private var virtualDisplay: VirtualDisplay? = null
    private var videoEncoder: VideoStreamEncoder? = null
    private var audioCapture: PlaybackAudioCapture? = null

    @Volatile
    private var connectingResource: Closeable? = null
    @Volatile
    private var connectingChannel: TlsStreamChannel? = null
    @Volatile
    private var activeChannel: TlsStreamChannel? = null
    @Volatile
    private var boundWifiNetwork: Network? = null
    @Volatile
    private var activePeer: PairedPc? = null
    @Volatile
    private var activeRoute: DirectRoute? = null
    @Volatile
    private var activeDeviceId: String = ""
    @Volatile
    private var activeSessionId: String? = null
    @Volatile
    private var activeVideoCodec: String = "h264"
    @Volatile
    private var activeAudioCodec: String = "disabled"
    @Volatile
    private var pcMaxSizeCeiling: Int = 0
    @Volatile
    private var pcMaxFpsCeiling: Int = 0
    @Volatile
    private var sourceWidth: Int = 1080
    @Volatile
    private var sourceHeight: Int = 1920
    @Volatile
    private var displayDpi: Int = 320
    @Volatile
    private var currentSelection: StreamSelection = StreamSelection(VideoQuality.AUTO, 0)
    @Volatile
    private var currentWifi: WifiLink? = null
    @Volatile
    private var currentChange: ControlChange = ControlChange.READY
    @Volatile
    private var currentState: ConnectionState = ConnectionState.CONNECTING
    @Volatile
    private var currentIssue: ConnectionIssue? = null
    @Volatile
    private var includeAudio: Boolean = true
    @Volatile
    private var latestVideoConfig: CachedVideoConfig? = null
    @Volatile
    private var latestAudioConfig: CachedAudioConfig? = null

    private data class PendingAckConfirmation(
        val expectedWidth: Int,
        val expectedHeight: Int,
        val baselineFrames: Long,
        val deferred: CompletableDeferred<Boolean>,
    )

    private var lastAckFrames = 0L
    private var lastAckMillis = 0L
    @Volatile
    private var pendingAckConfirm: PendingAckConfirmation? = null
    private var fpsHistory: List<FpsSample> = emptyList()
    private var lastMetrics: StreamMetrics? = null
    private var sessionJob: Job? = null
    private var wifiObserveJob: Job? = null

    private val projectionCallback = object : MediaProjection.Callback() {
        override fun onStop() {
            // Consent revoked or stopped from system UI -> tear down immediately.
            stopSharingAndFinish("Screen sharing stopped")
        }

        override fun onCapturedContentResize(width: Int, height: Int) {
            if (width <= 0 || height <= 0 || stopping.get()) return
            serviceScope.launch {
                if (width != sourceWidth || height != sourceHeight) {
                    sourceWidth = width
                    sourceHeight = height
                    reconfigureEncoderPreservingDisplay(currentSelection, rollbackOnFailure = false)
                }
            }
        }

        override fun onCapturedContentVisibilityChanged(isVisible: Boolean) {
            // Pause frame transmission while captured single-app content is not visible.
            sendPaused.set(!isVisible)
            if (isVisible && !stopping.get()) {
                awaitingKeyframeAfterResume.set(true)
                videoEncoder?.requestKeyFrame()
            }
        }
    }

    override fun onCreate() {
        super.onCreate()
        wifiMonitor = WifiMonitor(applicationContext)
        usbNetworkDetector = UsbNetworkDetector(applicationContext)
        ensureNotificationChannel()
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP_SHARING -> {
                stopSharingAndFinish("Stopped by user")
                return START_NOT_STICKY
            }
            ACTION_START_SHARING -> {
                val attemptId = intent.getLongExtra(EXTRA_ATTEMPT_ID, -1L)
                val request = DirectSessionBridge.consumePendingStart(attemptId)
                if (request == null) {
                    stopSelf()
                    return START_NOT_STICKY
                }

                // Android 14+ requires entering foreground with mediaProjection type BEFORE getMediaProjection().
                try {
                    ServiceCompat.startForeground(
                        this,
                        NOTIFICATION_ID,
                        buildSharingNotification(request.peer.pcName, request.route),
                        ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION,
                    )
                } catch (_: Exception) {
                    DirectSessionBridge.resetToIdle("Foreground screen sharing permission unavailable")
                    stopSelf()
                    return START_NOT_STICKY
                }

                startCaptureSession(request)
                return START_NOT_STICKY
            }
            else -> {
                stopSelf()
                return START_NOT_STICKY
            }
        }
    }

    override fun onDestroy() {
        // Preserve specific failure details already published by stopSharingAndFinish().
        if (!stopping.get()) {
            teardownAllAsync("Service stopped")
        }
        serviceScope.cancel()
        super.onDestroy()
    }

    private fun startCaptureSession(req: DirectSessionBridge.PendingStartRequest) {
        teardownCaptureResourcesAsync(sendStopMessage = false)
        stopping.set(false)
        activeAttempt.set(req.attemptId)
        val initialGen = transportGeneration.incrementAndGet()
        activePeer = req.peer
        activeRoute = req.route
        activeDeviceId = req.deviceId
        includeAudio = req.includeAudio
        pendingAckConfirm?.deferred?.complete(false)
        pendingAckConfirm = null
        boundWifiNetwork = null
        latestVideoConfig = null
        latestAudioConfig = null
        awaitingKeyframeAfterResume.set(false)
        currentSelection = StreamSelection(VideoQuality.AUTO, 0)
        currentChange = ControlChange.READY
        currentIssue = null
        currentState = ConnectionState.CONNECTING
        lastAckFrames = 0L
        lastAckMillis = 0L
        fpsHistory = emptyList()
        lastMetrics = null

        val (w, h, dpi) = DirectSessionBridge.queryDisplayMetrics(applicationContext)
        sourceWidth = w
        sourceHeight = h
        displayDpi = dpi
        currentWifi = if (req.route == DirectRoute.WIFI) wifiMonitor.read() else null

        val mpm = getSystemService(MediaProjectionManager::class.java)
        val projection = runCatching { mpm?.getMediaProjection(req.resultCode, req.resultData) }.getOrNull()
        if (projection == null) {
            stopSharingAndFinish("Could not start screen sharing — please approve capture again")
            return
        }
        mediaProjection = projection
        projection.registerCallback(projectionCallback, Handler(Looper.getMainLooper()))

        DirectSessionBridge.registerHandlers(
            onQualityChange = { selection ->
                submitQualityChange(selection)
            },
            onRetryRoute = { route, peer ->
                // Only reconnect if the same authorized projection and peer remain valid.
                if (stopping.get() || mediaProjection == null || activePeer?.pcId != peer.pcId || activeRoute != route) {
                    false
                } else {
                    val nextGen = transportGeneration.incrementAndGet()
                    cancelActiveTransportIo()
                    sessionJob = serviceScope.launch {
                        runTransportLoop(req.attemptId, nextGen, peer, route)
                    }
                    true
                }
            },
        )

        publishSnapshot("Connecting to ${req.peer.pcName}…")

        wifiObserveJob?.cancel()
        if (req.route == DirectRoute.WIFI) {
            wifiObserveJob = serviceScope.launch {
                wifiMonitor.observe().collect {
                    // Always query the bound Wi-Fi network (never another interface).
                    currentWifi = readBoundWifiLink()
                    if (!stopping.get() && activeAttempt.get() == req.attemptId) {
                        publishSnapshot()
                    }
                }
            }
        }

        sessionJob = serviceScope.launch {
            runTransportLoop(req.attemptId, initialGen, req.peer, req.route)
        }
    }

    private fun readBoundWifiLink(): WifiLink {
        val targetNet = boundWifiNetwork ?: wifiMonitor.active()
        return wifiMonitor.read(targetNet)
    }

    private fun isCurrentTransport(attemptId: Long, generation: Long): Boolean =
        !stopping.get() &&
            activeAttempt.get() == attemptId &&
            transportGeneration.get() == generation &&
            mediaProjection != null

    private suspend fun runTransportLoop(
        attemptId: Long,
        generation: Long,
        peer: PairedPc,
        route: DirectRoute,
    ) {
        var firstConnect = true
        var reconnectDeadlineMs: Long? = null

        while (isCurrentTransport(attemptId, generation)) {
            var localChannel: TlsStreamChannel? = null
            try {
                sendPaused.set(true)
                localChannel = openRouteChannel(peer, route)
                connectingResource = null
                connectingChannel = localChannel
                if (!isCurrentTransport(attemptId, generation)) {
                    closeChannelQuietly(localChannel)
                    connectingChannel = null
                    return
                }

                val auth = DirectClient.authenticateChannel(localChannel, peer, activeDeviceId, route)
                connectingChannel = null
                if (!isCurrentTransport(attemptId, generation)) {
                    closeChannelQuietly(auth.channel)
                    return
                }

                activeChannel = auth.channel
                activeSessionId = auth.sessionId
                activeVideoCodec = auth.preferredVideoCodec
                pcMaxSizeCeiling = auth.maxSizeCeiling
                pcMaxFpsCeiling = auth.maxFpsCeiling
                currentIssue = null
                reconnectDeadlineMs = null // Reset retry window on every successful connect.

                sendSessionInfo(auth.channel)

                if (virtualDisplay == null) {
                    createSingleVirtualDisplayAndEncoder()
                    startOptionalAudio()
                } else {
                    // Resuming on a fresh PC session with the existing authorized VirtualDisplay:
                    // re-send video + audio configs and gate delta frames until a fresh keyframe arrives.
                    awaitingKeyframeAfterResume.set(true)
                    latestVideoConfig?.let { vc ->
                        sendVideoConfigToChannel(auth.channel, vc)
                    }
                    val ac = latestAudioConfig
                    if (ac != null) {
                        sendAudioConfigToChannel(auth.channel, ac.codecFourCc, ac.head)
                    } else if (!includeAudio) {
                        sendAudioConfigToChannel(auth.channel, CODEC_FOURCC_DISABLED, ByteArray(0))
                    }
                    videoEncoder?.requestKeyFrame()
                }

                sendPaused.set(false)
                firstConnect = false
                publishSnapshot("Connected to ${auth.pcName}")

                // Read PC control messages (stats_ack, request_keyframe, disconnect) until EOF.
                readServerLoop(attemptId, generation, auth.channel, auth.sessionId)
            } catch (ce: CancellationException) {
                val raw = connectingResource
                connectingResource = null
                runCatching { raw?.close() }
                if (connectingChannel === localChannel) {
                    connectingChannel = null
                }
                if (localChannel != null && activeChannel !== localChannel) {
                    closeChannelQuietly(localChannel)
                }
                throw ce
            } catch (e: Exception) {
                val raw = connectingResource
                connectingResource = null
                runCatching { raw?.close() }
                if (connectingChannel === localChannel) {
                    connectingChannel = null
                }
                if (localChannel != null && activeChannel !== localChannel) {
                    closeChannelQuietly(localChannel)
                }
                if (!isCurrentTransport(attemptId, generation)) return

                detachAndCloseActiveChannel()
                sendPaused.set(true)

                if (firstConnect) {
                    currentState = ConnectionState.ERROR
                    currentIssue = ConnectionIssue.UNREACHABLE
                    val reason = DirectClient.describeError(e, "Could not reach paired PC")
                    publishSnapshot(reason)
                    stopSharingAndFinish(reason)
                    return
                }

                // Start the bounded reconnect window ONLY when a live session is interrupted.
                val now = SystemClock.elapsedRealtime()
                val deadline = reconnectDeadlineMs ?: (now + RECONNECT_WINDOW_MS).also {
                    reconnectDeadlineMs = it
                }
                currentState = ConnectionState.RECONNECTING
                currentIssue = ConnectionIssue.UNREACHABLE
                publishSnapshot("Connection interrupted — reconnecting to ${peer.pcName}…")
                if (now >= deadline) {
                    stopSharingAndFinish("Connection timed out — tap Start sharing to begin a new session")
                    return
                }
                delay(1_500L)
            }
        }
    }

    // Opens ONLY the explicitly selected route on Dispatchers.IO, strictly pinning the selected PC certificate.
    // Never silently substitutes Wi-Fi during a USB cable retry!
    private suspend fun openRouteChannel(peer: PairedPc, route: DirectRoute): TlsStreamChannel =
        withContext(Dispatchers.IO) {
            when (route) {
                DirectRoute.WIFI -> {
                    if (!DirectPermissions.hasLocalNetworkPermission(applicationContext)) {
                        throw IOException("Local network permission required for Wi-Fi sharing")
                    }
                    val wifiNet = wifiMonitor.active()
                        ?: throw IOException("Wi-Fi is not connected")
                    boundWifiNetwork = wifiNet
                    currentWifi = wifiMonitor.read(wifiNet)
                    connectPinnedTls13Tcp(
                        host = peer.host,
                        port = peer.port,
                        expectedSha256Hex = peer.certSha256Hex,
                        socketFactory = wifiNet.socketFactory,
                        connectTimeoutMs = 5_000,
                        readTimeoutMs = 15_000,
                        onSocketCreated = { connectingResource = it },
                    )
                }
                DirectRoute.USB_AOA -> {
                    val usbManager = getSystemService(UsbManager::class.java)
                        ?: throw IOException("USB accessory service unavailable")
                    // Android Q+: match manufacturer/model only before permission; verify serial strictly after grant.
                    val accessory = UsbAccessoryTransport.findMatchingAccessory(usbManager)
                        ?: throw IOException("XiaScreen USB accessory not attached")
                    UsbAccessoryTransport.openPinnedTlsChannel(
                        usbManager = usbManager,
                        accessory = accessory,
                        expectedCertSha256Hex = peer.certSha256Hex,
                        expectedPcId = peer.pcId,
                    )
                }
                DirectRoute.USB_NET -> {
                    if (!DirectPermissions.hasLocalNetworkPermission(applicationContext)) {
                        throw IOException("Local network permission required for USB network sharing")
                    }
                    val usbNet = usbNetworkDetector.findVerifiedUsbNetwork(peer.host)
                        ?: throw IOException("No verified USB network found (Wi-Fi will not be substituted)")
                    connectPinnedTls13Tcp(
                        host = peer.host,
                        port = peer.port,
                        expectedSha256Hex = peer.certSha256Hex,
                        socketFactory = usbNet.socketFactory,
                        connectTimeoutMs = 5_000,
                        readTimeoutMs = 15_000,
                        onSocketCreated = { connectingResource = it },
                    )
                }
            }
        }

    private fun createSingleVirtualDisplayAndEncoder() {
        val projection = mediaProjection ?: throw IOException("MediaProjection revoked")
        val token = encoderTokenCounter.incrementAndGet()
        val enc = createEncoderForSelection(
            selection = currentSelection,
            encoderToken = token,
            firstFrameSignal = null,
            abortWholeSessionOnError = true,
        )
        val vd = try {
            projection.createVirtualDisplay(
                "XiaScreen-Direct",
                enc.alignedWidth,
                enc.alignedHeight,
                displayDpi,
                DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR,
                enc.inputSurface,
                null,
                null,
            ) ?: throw IOException("Failed to create VirtualDisplay")
        } catch (e: Exception) {
            runCatching { enc.stop() }
            throw e
        }
        activeEncoderToken.set(token)
        virtualDisplay = vd
        videoEncoder = enc
        enc.start()
    }

    private fun startOptionalAudio() {
        val projection = mediaProjection ?: return
        if (!includeAudio) {
            activeAudioCodec = "disabled"
            val cfg = CachedAudioConfig(CODEC_FOURCC_DISABLED, ByteArray(0))
            latestAudioConfig = cfg
            sendAudioConfig(cfg.codecFourCc, cfg.head)
            return
        }
        val capture = PlaybackAudioCapture(
            context = applicationContext,
            projection = projection,
            onAudioConfig = { codecFourCc, head ->
                activeAudioCodec = if (codecFourCc == CODEC_FOURCC_OPUS) "opus" else "disabled"
                latestAudioConfig = CachedAudioConfig(codecFourCc, head.copyOf())
                sendAudioConfig(codecFourCc, head)
            },
            onAudioPacket = { ptsUs, payload ->
                if (!sendPaused.get()) {
                    val ch = activeChannel ?: return@PlaybackAudioCapture
                    runCatching {
                        synchronized(ch.writeLock) {
                            writeAudioPacket(ch.output, ptsUs, payload)
                        }
                    }
                }
            },
        )
        audioCapture = capture
        if (!capture.start()) {
            activeAudioCodec = "disabled"
            audioCapture = null
            val cfg = CachedAudioConfig(CODEC_FOURCC_DISABLED, ByteArray(0))
            latestAudioConfig = cfg
            sendAudioConfig(cfg.codecFourCc, cfg.head)
        }
    }

    private fun submitQualityChange(selection: StreamSelection): Boolean {
        val route = activeRoute ?: return false
        if (stopping.get() || virtualDisplay == null || currentChange == ControlChange.APPLYING) return false

        // Recheck live Wi-Fi link of the BOUND network right at submission time.
        val freshWifi = if (route == DirectRoute.WIFI) readBoundWifiLink().also { currentWifi = it } else null
        val controls = buildCurrentControls()
        if (!controls.allowsWithFreshLink(selection, freshWifi)) {
            currentChange = ControlChange.RESTORED
            publishSnapshot("Selected quality exceeds current Wi-Fi limit")
            return false
        }

        serviceScope.launch {
            reconfigureEncoderPreservingDisplay(selection, rollbackOnFailure = true)
        }
        return true
    }

    // Reconfigures encoder and resizes the EXISTING VirtualDisplay while keeping the old working encoder
    // alive until fresh video arrives from the new encoder; rolls back cleanly without leaks or duplicates.
    private suspend fun reconfigureEncoderPreservingDisplay(
        selection: StreamSelection,
        rollbackOnFailure: Boolean,
    ) = reconfigureMutex.withLock {
        val vd = virtualDisplay ?: return@withLock
        if (stopping.get()) return@withLock

        val previousSelection = currentSelection
        val previousEncoder = videoEncoder
        val previousToken = activeEncoderToken.get()
        val previousVideoConfig = latestVideoConfig

        currentChange = ControlChange.APPLYING
        publishSnapshot("Applying stream settings…")

        val nextToken = encoderTokenCounter.incrementAndGet()
        val firstFrameSignal = CompletableDeferred<Boolean>()
        var nextEncoder: VideoStreamEncoder? = null

        try {
            nextEncoder = createEncoderForSelection(
                selection = selection,
                encoderToken = nextToken,
                firstFrameSignal = firstFrameSignal,
                abortWholeSessionOnError = !rollbackOnFailure,
            )
            nextEncoder.start()
        } catch (_: Exception) {
            runCatching { nextEncoder?.stop() }
            if (rollbackOnFailure) {
                currentSelection = previousSelection
                currentChange = ControlChange.RESTORED
                publishSnapshot("Restored previous stream settings")
            } else {
                stopSharingAndFinish("Video encoder reconfiguration failed")
            }
            return@withLock
        }

        // Gate old encoder output so no duplicate/interleaved frames are sent during the swap.
        val confirm = PendingAckConfirmation(
            expectedWidth = nextEncoder.alignedWidth,
            expectedHeight = nextEncoder.alignedHeight,
            baselineFrames = lastAckFrames,
            deferred = CompletableDeferred(),
        )
        pendingAckConfirm = confirm
        activeEncoderToken.set(nextToken)
        val swapped = runCatching {
            vd.resize(nextEncoder.alignedWidth, nextEncoder.alignedHeight, displayDpi)
            vd.surface = nextEncoder.inputSurface
            nextEncoder.requestKeyFrame()
            true
        }.getOrDefault(false)

        val firstFrameSent = swapped &&
            (withTimeoutOrNull(CONFIG_CONFIRM_TIMEOUT_MS) { firstFrameSignal.await() } == true)

        val confirmedFreshVideo = if (firstFrameSent && !stopping.get()) {
            withTimeoutOrNull(CONFIG_CONFIRM_TIMEOUT_MS) { confirm.deferred.await() } == true
        } else {
            false
        }
        if (pendingAckConfirm === confirm) {
            pendingAckConfirm = null
        }

        if (confirmedFreshVideo && !stopping.get()) {
            videoEncoder = nextEncoder
            currentSelection = selection
            currentChange = ControlChange.READY
            publishSnapshot()
            // Old encoder is released only AFTER the new encoder delivered fresh video.
            runCatching { previousEncoder?.stop() }
            return@withLock
        }

        // Roll back to the still-alive previous encoder and release the failed new encoder.
        runCatching { nextEncoder.stop() }
        if (rollbackOnFailure && previousEncoder != null && !stopping.get()) {
            activeEncoderToken.set(previousToken)
            awaitingKeyframeAfterResume.set(true)
            runCatching {
                vd.resize(previousEncoder.alignedWidth, previousEncoder.alignedHeight, displayDpi)
                vd.surface = previousEncoder.inputSurface
                previousVideoConfig?.let { prevCfg ->
                    latestVideoConfig = prevCfg
                    activeChannel?.let { ch -> sendVideoConfigToChannel(ch, prevCfg) }
                }
                previousEncoder.requestKeyFrame()
            }
            currentSelection = previousSelection
            currentChange = ControlChange.RESTORED
            publishSnapshot("Restored previous stream settings")
        } else if (!stopping.get()) {
            stopSharingAndFinish("Video encoder reconfiguration failed")
        }
    }

    private fun createEncoderForSelection(
        selection: StreamSelection,
        encoderToken: Long,
        firstFrameSignal: CompletableDeferred<Boolean>?,
        abortWholeSessionOnError: Boolean,
    ): VideoStreamEncoder {
        val route = activeRoute ?: DirectRoute.WIFI
        val controls = buildCurrentControls()
        val (targetW, targetH) = controls.target(selection.quality)
        val fps = selection.fps.takeIf { it > 0 } ?: controls.autoFps.coerceAtLeast(24)
        val isH265 = activeVideoCodec == "h265"
        val mime = if (isH265) MediaFormat.MIMETYPE_VIDEO_HEVC else MediaFormat.MIMETYPE_VIDEO_AVC
        val fourCc = if (isH265) CODEC_FOURCC_H265 else CODEC_FOURCC_H264
        val bitrate = VideoStreamEncoder.recommendedBitrateBps(minOf(targetW, targetH), fps, route)

        val seenFirstKeyframe = AtomicBoolean(false)
        return VideoStreamEncoder(
            config = VideoEncoderConfig(mime, fourCc, targetW, targetH, fps, bitrate),
            onConfigPacket = { w, h, csd ->
                if (activeEncoderToken.get() != encoderToken) return@VideoStreamEncoder
                val cfg = CachedVideoConfig(fourCc, w, h, csd.copyOf())
                latestVideoConfig = cfg
                val ch = activeChannel ?: return@VideoStreamEncoder
                sendVideoConfigToChannel(ch, cfg)
            },
            onEncodedFrame = { ptsUs, isKey, data ->
                if (activeEncoderToken.get() != encoderToken) return@VideoStreamEncoder
                val needKey = awaitingKeyframeAfterResume.get() || !seenFirstKeyframe.get()
                if (needKey) {
                    if (!isKey) {
                        val now = SystemClock.elapsedRealtime()
                        val prev = lastKeyframeRequestMs.get()
                        if (now - prev >= 250L && lastKeyframeRequestMs.compareAndSet(prev, now)) {
                            videoEncoder?.requestKeyFrame()
                        }
                        return@VideoStreamEncoder
                    }
                    seenFirstKeyframe.set(true)
                    awaitingKeyframeAfterResume.set(false)
                }
                if (!sendPaused.get()) {
                    val ch = activeChannel ?: return@VideoStreamEncoder
                    val sent = runCatching {
                        synchronized(ch.writeLock) {
                            writeVideoPacket(ch.output, ptsUs, isKey, data)
                        }
                        true
                    }.getOrDefault(false)
                    if (sent) {
                        firstFrameSignal?.complete(true)
                    }
                }
            },
            onError = { err ->
                if (firstFrameSignal != null && !firstFrameSignal.isCompleted) {
                    firstFrameSignal.complete(false)
                    if (!abortWholeSessionOnError) return@VideoStreamEncoder
                }
                if (!stopping.get() && activeEncoderToken.get() == encoderToken) {
                    stopSharingAndFinish(err)
                }
            },
        )
    }

    private fun sendVideoConfigToChannel(ch: TlsStreamChannel, cfg: CachedVideoConfig) {
        runCatching {
            synchronized(ch.writeLock) {
                writeVideoConfig(ch.output, cfg.codecFourCc, cfg.width, cfg.height, cfg.csd)
            }
        }
    }

    private fun sendAudioConfig(codecFourCc: Int, head: ByteArray) {
        val ch = activeChannel ?: return
        sendAudioConfigToChannel(ch, codecFourCc, head)
    }

    private fun sendAudioConfigToChannel(ch: TlsStreamChannel, codecFourCc: Int, head: ByteArray) {
        runCatching {
            synchronized(ch.writeLock) {
                writeAudioConfig(ch.output, codecFourCc, head)
            }
        }
    }

    private fun sendSessionInfo(channel: TlsStreamChannel) {
        val infoJson = buildJsonObject {
            put("type", "session_info")
            put("deviceName", Build.MODEL.orEmpty().ifBlank { "Android Phone" })
            put("sourceWidth", sourceWidth)
            put("sourceHeight", sourceHeight)
            put("videoCodec", activeVideoCodec)
            put("audioCodec", activeAudioCodec)
        }.toString()
        synchronized(channel.writeLock) {
            writeControlJson(channel.output, infoJson)
        }
    }

    private fun readServerLoop(
        attemptId: Long,
        generation: Long,
        channel: TlsStreamChannel,
        sessionId: String,
    ) {
        while (isCurrentTransport(attemptId, generation)) {
            val frame = readDirectFrame(channel.input) ?: throw IOException("PC disconnected")
            if (frame.type != DIRECT_TYPE_CONTROL_JSON) continue
            when (val event = DirectClient.parseServerControlEvent(frame.payload)) {
                is ServerControlEvent.RequestKeyframe -> videoEncoder?.requestKeyFrame()
                is ServerControlEvent.Disconnect -> {
                    stopSharingAndFinish(event.reason.ifBlank { "Stopped from PC" })
                    return
                }
                is ServerControlEvent.Stats -> {
                    if (event.ack.sessionId != sessionId) continue
                    val now = SystemClock.elapsedRealtime()
                    var fps: Double? = null
                    if (lastAckMillis > 0L && event.ack.videoFrames >= lastAckFrames) {
                        val dt = now - lastAckMillis
                        if (dt in 300L..3_000L) {
                            fps = (event.ack.videoFrames - lastAckFrames) * 1_000.0 / dt
                        }
                    }
                    lastAckFrames = event.ack.videoFrames
                    lastAckMillis = now
                    if (fps != null) {
                        fpsHistory = (fpsHistory + FpsSample(now, fps))
                            .filter { now - it.elapsedRealtimeMillis <= 12_000L }
                            .takeLast(13)
                    }
                    if (event.ack.videoFrames > 0L) {
                        currentState = ConnectionState.STREAMING
                    }
                    pendingAckConfirm?.let { pending ->
                        val dimsMatch = (event.ack.width == 0 && event.ack.height == 0) ||
                            (event.ack.width == pending.expectedWidth && event.ack.height == pending.expectedHeight)
                        if (dimsMatch && event.ack.videoFrames > pending.baselineFrames) {
                            pending.deferred.complete(true)
                        }
                    }
                    val enc = videoEncoder
                    lastMetrics = StreamMetrics(
                        width = enc?.alignedWidth ?: sourceWidth,
                        height = enc?.alignedHeight ?: sourceHeight,
                        incomingFps = fps,
                        fpsHistory = fpsHistory,
                        videoCodec = activeVideoCodec,
                        audioCodec = activeAudioCodec,
                        videoFrames = event.ack.videoFrames,
                        videoBytes = event.ack.videoBytes,
                        audioPackets = event.ack.audioPackets,
                        audioBytes = event.ack.audioBytes,
                        clients = event.ack.clients,
                    )
                    publishSnapshot()
                }
                is ServerControlEvent.Pong, null -> Unit
            }
        }
    }

    private fun buildCurrentControls(): StreamControls =
        DirectSessionBridge.buildControlsForDisplay(
            context = applicationContext,
            encoder = phoneEncoder,
            route = activeRoute ?: DirectRoute.WIFI,
            videoCodec = activeVideoCodec,
            sourceWidth = sourceWidth,
            sourceHeight = sourceHeight,
            selected = currentSelection,
            wifi = currentWifi,
            maxSizeCeiling = pcMaxSizeCeiling,
            maxFpsCeiling = pcMaxFpsCeiling,
            change = currentChange,
        )

    private fun publishSnapshot(detail: String? = null) {
        val controls = if (currentState == ConnectionState.STREAMING) buildCurrentControls() else null
        DirectSessionBridge.publish(
            DirectSessionSnapshot(
                active = !stopping.get(),
                state = currentState,
                route = activeRoute,
                peer = activePeer,
                sessionId = activeSessionId,
                issue = currentIssue,
                statusDetail = detail,
                metrics = if (currentState == ConnectionState.STREAMING) lastMetrics else null,
                controls = controls,
                updating = currentChange == ControlChange.APPLYING,
                updateFailed = currentChange == ControlChange.RESTORED,
                includeAudio = includeAudio,
            ),
        )
    }

    private fun closeChannelQuietly(ch: TlsStreamChannel?) {
        if (ch == null) return
        runCatching { ch.close() }
    }

    private fun detachAndCloseActiveChannel() {
        val ch = activeChannel
        activeChannel = null
        closeChannelQuietly(ch)
    }

    // Cancels active transport coroutine and closes BOTH pre-auth and active channels asynchronously.
    private fun cancelActiveTransportIo() {
        sendPaused.set(true)
        sessionJob?.cancel()
        sessionJob = null
        val rawRes = connectingResource
        connectingResource = null
        val connCh = connectingChannel
        connectingChannel = null
        val actCh = activeChannel
        activeChannel = null
        if (rawRes != null || connCh != null || actCh != null) {
            Thread({
                runCatching { rawRes?.close() }
                closeChannelQuietly(connCh)
                if (actCh !== connCh) closeChannelQuietly(actCh)
            }, "XiaScreen-CloseIo").apply {
                isDaemon = true
                start()
            }
        }
    }

    // Detaches all capture & transport handles synchronously (non-blocking for UI thread)
    // and performs potentially blocking socket/codec teardown on a dedicated daemon thread.
    // On explicit Stop (sendStopMessage=true), sends best-effort stop_session off the UI thread
    // with a 250ms failsafe close so the PC immediately revokes session-only trust without risking UI stalls.
    private fun teardownCaptureResourcesAsync(sendStopMessage: Boolean = true) {
        sendPaused.set(true)
        activeEncoderToken.incrementAndGet()
        sessionJob?.cancel()
        sessionJob = null
        wifiObserveJob?.cancel()
        wifiObserveJob = null

        val rawRes = connectingResource
        connectingResource = null
        val connCh = connectingChannel
        connectingChannel = null
        val actCh = activeChannel
        activeChannel = null
        val audio = audioCapture
        audioCapture = null
        val enc = videoEncoder
        videoEncoder = null
        val vd = virtualDisplay
        virtualDisplay = null
        val proj = mediaProjection
        mediaProjection = null
        activeSessionId = null
        pendingAckConfirm?.deferred?.complete(false)
        pendingAckConfirm = null
        boundWifiNetwork = null
        latestVideoConfig = null
        latestAudioConfig = null

        if (rawRes != null || connCh != null || actCh != null || audio != null || enc != null || vd != null || proj != null) {
            Thread({
                runCatching { rawRes?.close() }
                closeChannelQuietly(connCh)
                if (actCh != null && actCh !== connCh) {
                    if (sendStopMessage) {
                        val closeDone = AtomicBoolean(false)
                        val failsafe = Thread({
                            runCatching { Thread.sleep(250L) }
                            if (closeDone.compareAndSet(false, true)) {
                                closeChannelQuietly(actCh)
                            }
                        }, "XiaScreen-StopCloseGuard").apply {
                            isDaemon = true
                            start()
                        }
                        runCatching {
                            synchronized(actCh.writeLock) {
                                writeControlJson(actCh.output, """{"type":"stop_session"}""")
                            }
                        }
                        if (closeDone.compareAndSet(false, true)) {
                            closeChannelQuietly(actCh)
                        }
                        failsafe.interrupt()
                    } else {
                        closeChannelQuietly(actCh)
                    }
                }
                runCatching { audio?.stop() }
                runCatching { enc?.stop() }
                runCatching { vd?.release() }
                if (proj != null) {
                    runCatching { proj.unregisterCallback(projectionCallback) }
                    runCatching { proj.stop() }
                }
            }, "XiaScreen-Teardown").apply {
                isDaemon = true
                start()
            }
        }
    }

    private fun teardownAllAsync(detail: String): Boolean {
        if (!stopping.compareAndSet(false, true)) return false
        activeAttempt.incrementAndGet()
        transportGeneration.incrementAndGet()
        DirectSessionBridge.clearHandlers()
        teardownCaptureResourcesAsync()
        activePeer = null
        activeRoute = null
        DirectSessionBridge.resetToIdle(detail)
        return true
    }

    private fun stopSharingAndFinish(detail: String) {
        teardownAllAsync(detail)
        runCatching { ServiceCompat.stopForeground(this, ServiceCompat.STOP_FOREGROUND_REMOVE) }
        stopSelf()
    }

    private fun ensureNotificationChannel() {
        val nm = getSystemService(NotificationManager::class.java) ?: return
        val channel = NotificationChannel(
            CHANNEL_ID,
            getString(R.string.share_notification_channel),
            NotificationManager.IMPORTANCE_LOW,
        ).apply {
            description = getString(R.string.share_notification_channel_desc)
            setShowBadge(false)
        }
        nm.createNotificationChannel(channel)
    }

    private fun buildSharingNotification(pcName: String, route: DirectRoute): Notification {
        val openIntent = Intent(this, MainActivity::class.java).apply {
            flags = Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP
        }
        val openPending = PendingIntent.getActivity(
            this,
            1,
            openIntent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        val stopIntent = Intent(this, ScreenShareService::class.java).apply {
            action = ACTION_STOP_SHARING
        }
        val stopPending = PendingIntent.getService(
            this,
            2,
            stopIntent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        val routeText = if (route == DirectRoute.WIFI) getString(R.string.wifi) else getString(R.string.usb_short)
        return NotificationCompat.Builder(this, CHANNEL_ID)
            .setSmallIcon(R.drawable.ic_xia_brand)
            .setContentTitle(getString(R.string.share_notification_title, pcName))
            .setContentText(getString(R.string.share_notification_text, routeText))
            .setOngoing(true)
            .setCategory(NotificationCompat.CATEGORY_SERVICE)
            .setPriority(NotificationCompat.PRIORITY_LOW)
            .setContentIntent(openPending)
            .addAction(
                R.drawable.ic_xia_close,
                getString(R.string.stop_sharing),
                stopPending,
            )
            .build()
    }

    companion object {
        const val ACTION_START_SHARING = "works.dreamteam.xiascreen.action.START_SHARING"
        const val ACTION_STOP_SHARING = "works.dreamteam.xiascreen.action.STOP_SHARING"
        const val EXTRA_ATTEMPT_ID = "attempt_id"
        private const val CHANNEL_ID = "xiascreen_sharing"
        private const val NOTIFICATION_ID = 18766
        private const val RECONNECT_WINDOW_MS = 10_000L
        private const val CONFIG_CONFIRM_TIMEOUT_MS = 3_000L

        fun startIntent(context: Context, attemptId: Long): Intent =
            Intent(context, ScreenShareService::class.java).apply {
                action = ACTION_START_SHARING
                putExtra(EXTRA_ATTEMPT_ID, attemptId)
            }

        fun stopIntent(context: Context): Intent =
            Intent(context, ScreenShareService::class.java).apply {
                action = ACTION_STOP_SHARING
            }
    }
}
